#include "electricity_client.h"

#include <HTTPClient.h>
#include <WiFi.h>
#include <cJSON.h>
#include <mbedtls/md5.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/semphr.h>
#include <sys/time.h>
#include <time.h>

#include "sm3.h"
#include "silent_serial.h"
#include "uECC.h"

#if __has_include("local_config.h")
#include "local_config.h"
#endif

#ifndef ELECTRICITY_ACCOUNT_ID
#define ELECTRICITY_ACCOUNT_ID ""
#endif

#ifndef ELECTRICITY_PASSWORD_MD5
#define ELECTRICITY_PASSWORD_MD5 ""
#endif

namespace {

constexpr char kApiBase[] =
    "http://zwhqbsd.whu.edu.cn/ICBS_V2_Server";
constexpr char kAccountId[] = ELECTRICITY_ACCOUNT_ID;
constexpr char kPasswordMd5[] = ELECTRICITY_PASSWORD_MD5;
constexpr char kSystemId[] = "1";
constexpr char kPublicKeyHex[] =
    "b238b7d42c87a25e1a4eaddca81e8f33fd95773ccd471408e4195db62aa4085"
    "f6e0a3b695cad8d60acece1af348f534b7f72d312f2966b144248c9c590c930fc";

QueueHandle_t result_queue = nullptr;
volatile bool fetch_running = false;
QueueHandle_t location_result_queue = nullptr;
volatile bool location_running = false;
QueueHandle_t payment_result_queue = nullptr;
QueueHandle_t payment_status_queue = nullptr;
volatile bool payment_running = false;
volatile uint32_t payment_generation = 0;
SemaphoreHandle_t school_api_mutex = nullptr;
char selected_room_id[32] = "";

void release_location_result(ElectricityLocationResult *result) {
  if (result == nullptr) return;
  if (result->items != nullptr) {
    heap_caps_free(result->items);
    result->items = nullptr;
  }
  delete result;
}

void clear_location_result_queue() {
  if (location_result_queue == nullptr) return;
  ElectricityLocationResult *stale = nullptr;
  while (xQueueReceive(location_result_queue, &stale, 0) == pdTRUE) {
    release_location_result(stale);
    stale = nullptr;
  }
}

ElectricityLocationItem *allocate_location_items(size_t count) {
  if (count == 0) return nullptr;
  auto *items = static_cast<ElectricityLocationItem *>(heap_caps_calloc(
      count, sizeof(ElectricityLocationItem),
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (items == nullptr) {
    items = static_cast<ElectricityLocationItem *>(heap_caps_calloc(
        count, sizeof(ElectricityLocationItem), MALLOC_CAP_8BIT));
  }
  return items;
}

enum class PaymentPhase : uint8_t {
  kIdle,
  kCreatingOrder,
  kWaitingForChannel,
  kConfirmingSchool,
};

volatile PaymentPhase payment_phase = PaymentPhase::kIdle;

bool payment_phase_allows_fetch() {
  return payment_phase == PaymentPhase::kIdle ||
         payment_phase == PaymentPhase::kWaitingForChannel;
}

void lock_school_api() {
  if (school_api_mutex != nullptr) {
    xSemaphoreTake(school_api_mutex, portMAX_DELAY);
  }
}

void unlock_school_api() {
  if (school_api_mutex != nullptr) xSemaphoreGive(school_api_mutex);
}

struct PaymentRequest {
  ElectricityPaymentMethod method;
  uint32_t amount_cents;
  uint32_t generation;
  bool recovery_only;
  bool one_shot;
  bool channel_confirmed;
  uint64_t created_at;
  float balance_before_yuan;
  char room_id[32];
  char order_id[40];
};

struct PaymentSession {
  ElectricityPaymentMethod method;
  uint32_t amount_cents;
  uint32_t generation;
  uint64_t created_at;
  float balance_before_yuan = NAN;
  String room_id;
  String meter_id;
  String order_id;
  String qr_text;
  String channel_query_url;
  String channel_referer;
  bool channel_confirmed = false;
  uint32_t channel_observation_hash = 0;
  bool channel_observation_seen = false;
  CookieJar cookies;
};

struct LocationRequest {
  ElectricityLocationLevel level;
  char parent_id[32];
  int16_t floor;
};

int random_bytes(uint8_t *destination, unsigned size) {
  esp_fill_random(destination, size);
  // uECC key generation performs long scalar multiplication on CPU0. The RNG
  // callback is a safe point to let IDLE0 feed the task watchdog.
  delay(1);
  return 1;
}

int hex_nibble(char value) {
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  if (value >= 'A' && value <= 'F') return value - 'A' + 10;
  return -1;
}

bool hex_to_bytes(const char *hex, uint8_t *output, size_t output_size) {
  for (size_t i = 0; i < output_size; ++i) {
    const int high = hex_nibble(hex[i * 2]);
    const int low = hex_nibble(hex[i * 2 + 1]);
    if (high < 0 || low < 0) return false;
    output[i] = static_cast<uint8_t>((high << 4) | low);
  }
  return true;
}

String bytes_to_hex(const uint8_t *data, size_t length) {
  static constexpr char kHex[] = "0123456789abcdef";
  String result;
  result.reserve(length * 2);
  for (size_t i = 0; i < length; ++i) {
    result += kHex[data[i] >> 4];
    result += kHex[data[i] & 0x0F];
  }
  return result;
}

bool sm2_encrypt(const String &message, String *cipher_hex, String *error) {
  uint8_t server_public_key[64];
  if (!hex_to_bytes(kPublicKeyHex, server_public_key,
                    sizeof(server_public_key))) {
    *error = "invalid embedded public key";
    return false;
  }

  uECC_set_rng(random_bytes);
  const uECC_Curve curve = uECC_secp256r1();
  uint8_t ephemeral_public[64];
  uint8_t ephemeral_private[32];
  uint8_t shared_point[64];
  if (!uECC_make_key(ephemeral_public, ephemeral_private, curve) ||
      !uECC_shared_point(server_public_key, ephemeral_private, shared_point,
                         curve)) {
    *error = "SM2 point multiplication failed";
    return false;
  }
  delay(1);

  const size_t message_size = message.length();
  std::unique_ptr<uint8_t[]> encrypted(new uint8_t[message_size]);
  bool all_zero = true;
  uint32_t counter = 1;
  size_t offset = 0;
  while (offset < message_size) {
    uint8_t kdf_input[68];
    memcpy(kdf_input, shared_point, 64);
    kdf_input[64] = counter >> 24;
    kdf_input[65] = counter >> 16;
    kdf_input[66] = counter >> 8;
    kdf_input[67] = counter;
    uint8_t block[32];
    sm3_hash(kdf_input, sizeof(kdf_input), block);
    const size_t chunk = min<size_t>(32, message_size - offset);
    for (size_t i = 0; i < chunk; ++i) {
      if (block[i] != 0) all_zero = false;
      encrypted[offset + i] =
          static_cast<uint8_t>(message[offset + i]) ^ block[i];
    }
    offset += chunk;
    ++counter;
  }
  if (all_zero) {
    *error = "SM2 KDF returned zero";
    return false;
  }

  uint8_t integrity[32];
  Sm3Context hash;
  sm3_init(&hash);
  sm3_update(&hash, shared_point, 32);
  sm3_update(&hash, reinterpret_cast<const uint8_t *>(message.c_str()),
             message_size);
  sm3_update(&hash, shared_point + 32, 32);
  sm3_finish(&hash, integrity);

  cipher_hex->reserve((64 + 32 + message_size) * 2);
  *cipher_hex = bytes_to_hex(ephemeral_public, sizeof(ephemeral_public));
  *cipher_hex += bytes_to_hex(integrity, sizeof(integrity));
  *cipher_hex += bytes_to_hex(encrypted.get(), message_size);
  return true;
}

bool sm3_self_test(String *error) {
  static constexpr uint8_t kExpected[32] = {
      0x66, 0xc7, 0xf0, 0xf4, 0x62, 0xee, 0xed, 0xd9,
      0xd1, 0xf2, 0xd4, 0x6b, 0xdc, 0x10, 0xe4, 0xe2,
      0x41, 0x67, 0xc4, 0x87, 0x5c, 0xf2, 0xf7, 0xa2,
      0x29, 0x7d, 0xa0, 0x2b, 0x8f, 0x4b, 0xa8, 0xe0};
  uint8_t actual[32];
  sm3_hash(reinterpret_cast<const uint8_t *>("abc"), 3, actual);
  if (memcmp(actual, kExpected, sizeof(actual)) != 0) {
    *error = "SM3 self-test failed";
    return false;
  }
  return true;
}

String json_text(cJSON *object, const char *name) {
  cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
  if (cJSON_IsString(item) && item->valuestring != nullptr) {
    return item->valuestring;
  }
  return String();
}

double json_number(cJSON *object, const char *name, double fallback = 0) {
  cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
  if (cJSON_IsNumber(item)) return item->valuedouble;
  if (cJSON_IsString(item) && item->valuestring != nullptr) {
    return strtod(item->valuestring, nullptr);
  }
  return fallback;
}

String md5_hex(const String &text) {
  uint8_t digest[16];
  mbedtls_md5(reinterpret_cast<const unsigned char *>(text.c_str()),
              text.length(), digest);
  return bytes_to_hex(digest, sizeof(digest));
}

String url_encode(const String &input) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  String output;
  output.reserve(input.length() * 2);
  for (size_t i = 0; i < input.length(); ++i) {
    const uint8_t ch = static_cast<uint8_t>(input[i]);
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
        ch == '~') {
      output += static_cast<char>(ch);
    } else {
      output += '%';
      output += kHex[ch >> 4];
      output += kHex[ch & 0x0F];
    }
  }
  return output;
}

String url_decode(const String &input) {
  String output;
  output.reserve(input.length());
  for (size_t i = 0; i < input.length(); ++i) {
    if (input[i] == '%' && i + 2 < input.length()) {
      const int high = hex_nibble(input[i + 1]);
      const int low = hex_nibble(input[i + 2]);
      if (high >= 0 && low >= 0) {
        output += static_cast<char>((high << 4) | low);
        i += 2;
        continue;
      }
    }
    output += input[i] == '+' ? ' ' : input[i];
  }
  return output;
}

String html_decode(String value) {
  value.replace("&lt;", "<");
  value.replace("&gt;", ">");
  value.replace("&quot;", "\"");
  value.replace("&#39;", "'");
  value.replace("&amp;", "&");
  return value;
}

String html_attribute(const String &html, const String &name) {
  const String needles[] = {name + "=\"", name + "='"};
  for (const String &needle : needles) {
    const int start = html.indexOf(needle);
    if (start < 0) continue;
    const char quote = needle[needle.length() - 1];
    const int value_start = start + needle.length();
    const int end = html.indexOf(quote, value_start);
    if (end > value_start) return html_decode(html.substring(value_start, end));
  }
  return String();
}

String form_input_value(const String &html, const String &input_name) {
  int cursor = 0;
  while (true) {
    const int start = html.indexOf("<input", cursor);
    if (start < 0) return String();
    const int end = html.indexOf('>', start);
    if (end < 0) return String();
    const String tag = html.substring(start, end + 1);
    if (html_attribute(tag, "name") == input_name ||
        html_attribute(tag, "id") == input_name) {
      return html_attribute(tag, "value");
    }
    cursor = end + 1;
  }
}

String find_form(const String &html, const String &action_marker = "") {
  int cursor = 0;
  while (true) {
    const int start = html.indexOf("<form", cursor);
    if (start < 0) return String();
    const int open_end = html.indexOf('>', start);
    if (open_end < 0) return String();
    const int close = html.indexOf("</form>", open_end + 1);
    if (close < 0) return String();
    const String form = html.substring(start, close + 7);
    const String opening_tag = html.substring(start, open_end + 1);
    String action = html_attribute(opening_tag, "action");
    if (action_marker.isEmpty() || action.indexOf(action_marker) >= 0) {
      return form;
    }
    cursor = close + 7;
  }
}

void append_form_field(String *body, const String &name, const String &value) {
  if (name.isEmpty()) return;
  if (!body->isEmpty()) *body += '&';
  *body += url_encode(name) + "=" + url_encode(value);
}

String build_form_body(const String &html, const String &override_name = "",
                       const String &override_value = "") {
  String body;
  int cursor = 0;
  while (true) {
    const int start = html.indexOf("<input", cursor);
    if (start < 0) break;
    const int end = html.indexOf('>', start);
    if (end < 0) break;
    const String tag = html.substring(start, end + 1);
    String type = html_attribute(tag, "type");
    type.toLowerCase();
    const String name = html_attribute(tag, "name");
    const String value = html_attribute(tag, "value");
    if (!name.isEmpty() && name != override_name && type != "submit" &&
        type != "button" && type != "file" && type != "radio" &&
        type != "checkbox" && type != "image" && type != "reset") {
      append_form_field(&body, name, value);
    }
    cursor = end + 1;
  }
  if (!override_name.isEmpty()) {
    append_form_field(&body, override_name, override_value);
  }
  return body;
}

String absolute_url(const String &base, const String &location) {
  if (location.startsWith("http://") || location.startsWith("https://")) {
    return location;
  }
  const int scheme = base.indexOf("://");
  const int path = scheme < 0 ? -1 : base.indexOf('/', scheme + 3);
  const String origin = path < 0 ? base : base.substring(0, path);
  if (location.startsWith("/")) return origin + location;
  const int last_slash = base.lastIndexOf('/');
  return (last_slash < 0 ? base + "/" : base.substring(0, last_slash + 1)) +
         location;
}

String url_without_fragment(String value) {
  const int fragment = value.indexOf('#');
  if (fragment >= 0) value.remove(fragment);
  return value;
}

struct UrlScope {
  bool secure = false;
  String host;
  String path = "/";
};

UrlScope url_scope(const String &url) {
  UrlScope scope;
  const int scheme_end = url.indexOf("://");
  if (scheme_end < 0) return scope;
  scope.secure = url.startsWith("https://");
  const int authority_start = scheme_end + 3;
  int path_start = url.indexOf('/', authority_start);
  const String authority = path_start < 0
                               ? url.substring(authority_start)
                               : url.substring(authority_start, path_start);
  const int port = authority.indexOf(':');
  scope.host = port < 0 ? authority : authority.substring(0, port);
  scope.host.toLowerCase();
  if (path_start >= 0) {
    int query = url.indexOf('?', path_start);
    scope.path = query < 0 ? url.substring(path_start)
                           : url.substring(path_start, query);
    if (scope.path.isEmpty()) scope.path = "/";
  }
  return scope;
}

bool cookie_domain_matches(const String &host, String domain) {
  domain.toLowerCase();
  if (domain.startsWith(".")) domain.remove(0, 1);
  return host == domain || host.endsWith("." + domain);
}

bool cookie_is_expired(const Cookie &cookie) {
  const time_t now = time(nullptr);
  if (cookie.max_age.valid && cookie.max_age.duration <= 0) return true;
  if (cookie.max_age.valid &&
      cookie.date + cookie.max_age.duration < now) return true;
  return !cookie.max_age.valid && cookie.expires.valid &&
         cookie.expires.date < now;
}

String cookie_header_for_url(const CookieJar &cookies, const String &url,
                             size_t *sent_count = nullptr) {
  const UrlScope scope = url_scope(url);
  String header;
  size_t count = 0;
  for (const Cookie &cookie : cookies) {
    const String path = cookie.path.isEmpty() ? "/" : cookie.path;
    if (cookie_is_expired(cookie) ||
        !cookie_domain_matches(scope.host, cookie.domain) ||
        !scope.path.startsWith(path) || (cookie.secure && !scope.secure)) {
      continue;
    }
    if (!header.isEmpty()) header += "; ";
    header += cookie.name + "=" + cookie.value;
    ++count;
  }
  if (sent_count != nullptr) *sent_count = count;
  return header;
}

void merge_response_cookies(CookieJar *destination,
                            const CookieJar &response) {
  if (destination == nullptr) return;
  for (const Cookie &incoming : response) {
    bool found = false;
    for (auto existing = destination->begin();
         existing != destination->end();) {
      if (existing->name == incoming.name &&
          existing->domain == incoming.domain &&
          existing->path == incoming.path) {
        found = true;
        if (cookie_is_expired(incoming)) {
          existing = destination->erase(existing);
        } else {
          *existing = incoming;
          ++existing;
        }
      } else {
        ++existing;
      }
    }
    if (!found && !cookie_is_expired(incoming)) {
      destination->push_back(incoming);
    }
  }
}

bool http_request(const String &url, const char *method, const String &body,
                  const String &content_type, const String &token,
                  String *payload, String *final_url, String *error,
                   CookieJar *cookies = nullptr, bool follow_redirects = true,
                   bool read_response_body = true,
                   const String &referer = "", bool ajax = false,
                   int *status_code = nullptr) {
  HTTPClient http;
  CookieJar response_cookies;
  const char *header_keys[] = {"Location", "Set-Cookie"};
  http.collectHeaders(header_keys, 2);
  http.setConnectTimeout(10000);
  http.setTimeout(18000);
  http.setFollowRedirects(follow_redirects ? HTTPC_STRICT_FOLLOW_REDIRECTS
                                           : HTTPC_DISABLE_FOLLOW_REDIRECTS);
  // Arduino-ESP32 2.0.17's CookieJar drops a replacement cookie when two
  // applications on the same host use the same name (notably JSESSIONID).
  // Send the persistent jar manually and let an empty per-response jar collect
  // Set-Cookie values, then merge them correctly by domain + path + name.
  if (cookies != nullptr) http.setCookieJar(&response_cookies);
  if (!http.begin(url)) {
    *error = "HTTP initialization failed";
    return false;
  }
  http.addHeader("User-Agent", "Mozilla/5.0 ESP32-4848S040");
  http.addHeader("Accept-Encoding", "identity");
  if (ajax) {
    http.addHeader("Accept", "application/json, text/javascript, */*; q=0.01");
    http.addHeader("X-Requested-With", "XMLHttpRequest");
  }
  if (cookies != nullptr) {
    const String cookie_header = cookie_header_for_url(*cookies, url);
    if (!cookie_header.isEmpty()) http.addHeader("Cookie", cookie_header);
  }
  if (!referer.isEmpty()) http.addHeader("Referer", referer);
  if (!content_type.isEmpty()) http.addHeader("Content-Type", content_type);
  if (!token.isEmpty()) http.addHeader("Authorization", "Bearer " + token);
  int status = 0;
  if (strcmp(method, "POST") == 0) {
    status = http.POST(reinterpret_cast<uint8_t *>(
                           const_cast<char *>(body.c_str())),
                       body.length());
  } else {
    status = http.GET();
  }
  const String redirect_location = http.getLocation();
  if (read_response_body && status > 0) {
    *payload = http.getString();
  } else {
    // The AxinPay channel selector is currently more than 100 KiB. Its form
    // fields are fixed, so retaining that page only risks exhausting ESP32
    // heap. Response headers (including the session cookie) are already
    // available at this point.
    payload->clear();
  }
  *final_url = redirect_location.isEmpty()
                   ? url
                   : absolute_url(url, redirect_location);
  *final_url = url_without_fragment(*final_url);
  if (status_code != nullptr) *status_code = status;
  http.end();
  merge_response_cookies(cookies, response_cookies);
  if (status < 200 || status >= 400) {
    *error = "HTTP " + String(status) + " (" +
             HTTPClient::errorToString(status) + ") at " + url;
    return false;
  }
  if (!follow_redirects && status >= 300 && status < 400 &&
      redirect_location.isEmpty()) {
    *error = "payment gateway redirect has no Location";
    return false;
  }
  return true;
}

bool http_request_manual_redirects(
    const String &initial_url, const char *initial_method,
    const String &initial_body, const String &content_type, String *payload,
    String *final_url, String *error, CookieJar *cookies,
    const String &referer = "", uint8_t max_hops = 6) {
  String current_url = initial_url;
  String current_method = initial_method;
  String current_body = initial_body;
  String current_referer = referer;
  for (uint8_t hop = 0; hop <= max_hops; ++hop) {
    HTTPClient http;
    CookieJar response_cookies;
    const char *header_keys[] = {"Location", "Set-Cookie"};
    http.collectHeaders(header_keys, 2);
    http.setConnectTimeout(15000);
    http.setTimeout(25000);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    if (cookies != nullptr) http.setCookieJar(&response_cookies);
    if (!http.begin(current_url)) {
      *error = "HTTP initialization failed at " + current_url;
      return false;
    }
    http.addHeader(
        "User-Agent",
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
        "Chrome/124.0 Safari/537.36");
    http.addHeader("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
    http.addHeader("Accept-Encoding", "identity");
    http.addHeader("Connection", "close");
    if (!current_referer.isEmpty()) http.addHeader("Referer", current_referer);
    if (cookies != nullptr) {
      const String cookie_header = cookie_header_for_url(*cookies, current_url);
      if (!cookie_header.isEmpty()) http.addHeader("Cookie", cookie_header);
    }
    int status = 0;
    if (current_method == "POST") {
      http.addHeader("Content-Type", content_type);
      status = http.POST(reinterpret_cast<uint8_t *>(
                             const_cast<char *>(current_body.c_str())),
                         current_body.length());
    } else {
      status = http.GET();
    }
    const String location = http.getLocation();
    Serial.printf("[payment-http] hop=%u status=%d url=%s location=%s\n",
                  hop, status, current_url.c_str(), location.c_str());
    if (status < 0) {
      *error = "HTTP " + String(status) + " (" +
               HTTPClient::errorToString(status) + ") at " + current_url;
      http.end();
      merge_response_cookies(cookies, response_cookies);
      return false;
    }
    if (status >= 300 && status < 400) {
      if (location.isEmpty()) {
        *error = "payment redirect has no Location at " + current_url;
        http.end();
        merge_response_cookies(cookies, response_cookies);
        return false;
      }
      const String next_url = url_without_fragment(
          absolute_url(current_url, html_decode(location)));
      const bool keep_post = status == HTTP_CODE_TEMPORARY_REDIRECT ||
                             status == HTTP_CODE_PERMANENT_REDIRECT;
      current_referer = current_url;
      current_url = next_url;
      if (!keep_post) {
        current_method = "GET";
        current_body.clear();
      }
      http.end();
      merge_response_cookies(cookies, response_cookies);
      delay(30);
      continue;
    }
    if (status < 200 || status >= 300) {
      *error = "HTTP " + String(status) + " at " + current_url;
      http.end();
      merge_response_cookies(cookies, response_cookies);
      return false;
    }
    *payload = http.getString();
    *final_url = current_url;
    http.end();
    merge_response_cookies(cookies, response_cookies);
    return true;
  }
  *error = "too many payment gateway redirects";
  return false;
}

bool extract_qr_text(const String &html, const String &url, String *qr_text) {
  const String prefixes[] = {"weixin://wxpay/", "https://qr.alipay.com/",
                             "http://qr.alipay.com/"};
  const String *direct_sources[] = {&html, &url};
  for (const String *source : direct_sources) {
    for (const String &prefix : prefixes) {
      const int start = source->indexOf(prefix);
      if (start < 0) continue;
      int end = start;
      while (end < static_cast<int>(source->length())) {
        const char ch = (*source)[end];
        if (ch == '\"' || ch == '\'' || ch == '<' || ch == '>' ||
            ch == ' ' || ch == '\r' || ch == '\n') {
          break;
        }
        ++end;
      }
      *qr_text = html_decode(source->substring(start, end));
      return !qr_text->isEmpty();
    }
  }

  const String qr_input = form_input_value(html, "qrCode");
  if (qr_input.startsWith("https://qr.alipay.com/") ||
      qr_input.startsWith("http://qr.alipay.com/")) {
    *qr_text = qr_input;
    return true;
  }

  // Encoded/escaped payment strings occur on some WeChat variants. Limit the
  // decoded copy to small pages so a large Alipay cashier page cannot exhaust
  // the ESP32's internal heap.
  if (html.length() <= 32768) {
    String decoded_html = html;
    decoded_html.replace("\\/", "/");
    decoded_html.replace("\\u0026", "&");
    decoded_html.replace("\\x3a", ":");
    decoded_html.replace("\\x2f", "/");
    decoded_html = html_decode(url_decode(decoded_html));
    for (const String &prefix : prefixes) {
      const int start = decoded_html.indexOf(prefix);
      if (start < 0) continue;
      int end = start;
      while (end < static_cast<int>(decoded_html.length())) {
        const char ch = decoded_html[end];
        if (ch == '\"' || ch == '\'' || ch == '<' || ch == '>' ||
            ch == ' ' || ch == '\r' || ch == '\n') {
          break;
        }
        ++end;
      }
      *qr_text = html_decode(decoded_html.substring(start, end));
      return !qr_text->isEmpty();
    }
  }
  return false;
}

bool extract_alipay_cashier_url(const String &html, const String &url,
                                String *qr_text) {
  const String marker = "payOrderId=";
  const String hosts[] = {"https://excashier.alipay.com/",
                          "https://cashier.alipay.com/",
                          "https://mclient.alipay.com/",
                          "https://mapi.alipay.com/",
                          "https://qr.alipay.com/",
                          "alipays://platformapi/startapp?"};
  const String *sources[] = {&url, &html};
  for (const String *source : sources) {
    for (const String &host : hosts) {
      const int start = source->indexOf(host);
      if (start < 0) continue;
      int end = start;
      while (end < static_cast<int>(source->length())) {
        const char ch = (*source)[end];
        if (ch == '\"' || ch == '\'' || ch == '<' || ch == '>' ||
            ch == ' ' || ch == '\r' || ch == '\n') {
          break;
        }
        ++end;
      }
      const String candidate = html_decode(source->substring(start, end));
      if (candidate.indexOf(marker) >= 0 ||
          host.indexOf("qr.alipay") >= 0) {
        *qr_text = candidate;
        return true;
      }
    }
  }
  return false;
}

bool use_alipay_result(const String &payload, const String &current_url,
                       PaymentSession *session) {
  if (extract_qr_text(payload, current_url, &session->qr_text)) {
    session->channel_query_url = form_input_value(payload, "qrLoopCheckURL");
    session->channel_referer = current_url;
    return true;
  }

  String cashier_url;
  if (!extract_alipay_cashier_url(payload, current_url, &cashier_url)) {
    return false;
  }
  session->qr_text = cashier_url;
  session->channel_referer = cashier_url;
  session->channel_query_url = form_input_value(payload, "qrLoopCheckURL");
  if (session->channel_query_url.isEmpty() &&
      cashier_url.indexOf("payOrderId=") >= 0) {
    session->channel_query_url = cashier_url;
    session->channel_query_url.replace("/standard/auth.htm?",
                                       "/standard/queryQRStatus.json?");
    const int fragment = session->channel_query_url.indexOf('#');
    if (fragment >= 0) session->channel_query_url.remove(fragment);
  }
  return true;
}

void debug_payment_page(const char *stage, const String &url,
                        const String &payload) {
  Serial.printf("[payment-debug] %s url=%s bytes=%u\n", stage, url.c_str(),
                static_cast<unsigned>(payload.length()));
  int cursor = 0;
  uint8_t form_index = 0;
  while (form_index < 6) {
    const int start = payload.indexOf("<form", cursor);
    if (start < 0) break;
    const int end = payload.indexOf('>', start);
    if (end < 0) break;
    const String tag = payload.substring(start, end + 1);
    Serial.printf("[payment-debug] form[%u] action=%s method=%s\n", form_index,
                  html_attribute(tag, "action").c_str(),
                  html_attribute(tag, "method").c_str());
    cursor = end + 1;
    ++form_index;
  }
  cursor = 0;
  uint8_t input_index = 0;
  while (input_index < 24) {
    const int start = payload.indexOf("<input", cursor);
    if (start < 0) break;
    const int end = payload.indexOf('>', start);
    if (end < 0) break;
    const String tag = payload.substring(start, end + 1);
    Serial.printf("[payment-debug] input[%u] type=%s name=%s\n",
                  input_index, html_attribute(tag, "type").c_str(),
                  html_attribute(tag, "name").c_str());
    cursor = end + 1;
    ++input_index;
  }
  Serial.printf(
      "[payment-debug] markers wechat=%d alipay-qr=%d cashier=%d autoform=%d\n",
      payload.indexOf("weixin://wxpay/") >= 0,
      payload.indexOf("qr.alipay.com/") >= 0,
      payload.indexOf("payOrderId=") >= 0,
      payload.indexOf(".submit()") >= 0);
}

bool api_get(const String &path, const String &query, const String &token,
             cJSON **root_out, cJSON **data_out, String *error) {
  HTTPClient http;
  String url = String(kApiBase) + path;
  if (!query.isEmpty()) url += "?" + query;
  http.setConnectTimeout(8000);
  http.setTimeout(12000);
  http.useHTTP10(true);
  if (!http.begin(url)) {
    *error = "HTTP initialization failed";
    return false;
  }
  if (!token.isEmpty()) {
    http.addHeader("Authorization", "Bearer " + token);
  }
  const int status = http.GET();
  const String payload = http.getString();
  http.end();
  if (status != HTTP_CODE_OK) {
    *error = "HTTP " + String(status) + " at " + path;
    return false;
  }
  cJSON *root = cJSON_Parse(payload.c_str());
  if (root == nullptr) {
    *error = "invalid JSON at " + path;
    return false;
  }
  if (json_number(root, "Code", -1) != 0) {
    *error = "API Code error at " + path;
    cJSON_Delete(root);
    return false;
  }
  cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "Data");
  if (!cJSON_IsObject(data) || json_number(data, "Result", -1) != 0) {
    *error = "business error at " + path + ": " + json_text(data, "Msg");
    cJSON_Delete(root);
    return false;
  }
  *root_out = root;
  *data_out = data;
  return true;
}

int month_number(const char *month) {
  static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  for (int i = 0; i < 12; ++i) {
    if (strncmp(month, months[i], 3) == 0) return i + 1;
  }
  return 0;
}

int64_t days_from_civil(int year, unsigned month, unsigned day) {
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const unsigned doy =
      (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int>(doe) - 719468;
}

time_t parse_http_date(const String &date) {
  char weekday[4] = {};
  char month[4] = {};
  int day = 0, year = 0, hour = 0, minute = 0, second = 0;
  if (sscanf(date.c_str(), "%3s, %d %3s %d %d:%d:%d GMT", weekday, &day,
             month, &year, &hour, &minute, &second) != 7) {
    return 0;
  }
  const int month_value = month_number(month);
  if (month_value == 0) return 0;
  return days_from_civil(year, month_value, day) * 86400LL + hour * 3600 +
         minute * 60 + second;
}

time_t fetch_server_time() {
  HTTPClient http;
  const char *headers[] = {"Date"};
  http.collectHeaders(headers, 1);
  http.setConnectTimeout(8000);
  http.setTimeout(8000);
  if (!http.begin(String(kApiBase) + "/v3/XINTF/GetAreaInfo")) return 0;
  http.GET();
  const String date = http.header("Date");
  http.end();
  return parse_http_date(date);
}

bool ensure_clock(String *error) {
  time_t now = time(nullptr);
  if (now > 1700000000) return true;
  configTime(0, 0, "ntp.aliyun.com", "ntp1.aliyun.com", "pool.ntp.org");
  const uint32_t started = millis();
  while (millis() - started < 8000) {
    now = time(nullptr);
    if (now > 1700000000) return true;
    delay(250);
  }
  now = fetch_server_time();
  if (now <= 1700000000) {
    *error = "unable to synchronize clock";
    return false;
  }
  timeval value = {now, 0};
  settimeofday(&value, nullptr);
  return true;
}

String local_date(time_t value) {
  value += 8 * 3600;
  tm parts{};
  gmtime_r(&value, &parts);
  char buffer[16];
  strftime(buffer, sizeof(buffer), "%Y-%m-%d", &parts);
  return buffer;
}

String local_datetime(time_t value) {
  value += 8 * 3600;
  tm parts{};
  gmtime_r(&value, &parts);
  char buffer[32];
  strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &parts);
  return buffer;
}

bool login(String *token, String *error) {
  if (kAccountId[0] == '\0' || kPasswordMd5[0] == '\0') {
    *error = "electricity API credentials are not configured";
    return false;
  }
  if (!sm3_self_test(error)) return false;
  for (uint8_t attempt = 0; attempt < 3; ++attempt) {
    const uint32_t timestamp = static_cast<uint32_t>(time(nullptr));
    const String plain = String("p1=") + kAccountId + "&p2=" + kPasswordMd5 +
                         "&p3=" + kSystemId + "&t=" + String(timestamp);
    String signature;
    if (!sm2_encrypt(plain, &signature, error)) return false;
    const String query = plain + "&s=" + signature;
    cJSON *root = nullptr;
    cJSON *data = nullptr;
    if (api_get("/v3/XINTFLg/SpecialSignIn", query, "", &root, &data,
                error)) {
      *token = json_text(data, "access_Jwt");
      cJSON_Delete(root);
      if (token->isEmpty()) {
        *error = "login response has no JWT";
        return false;
      }
      return true;
    }
    if (error->indexOf("HTTP 429") < 0 || attempt == 2) return false;
    const uint32_t backoff_ms = 2500UL * (attempt + 1);
    Serial.printf("[school-api] rate limited, retrying in %lu ms\n",
                  static_cast<unsigned long>(backoff_ms));
    vTaskDelay(pdMS_TO_TICKS(backoff_ms));
  }
  return false;
}

bool query_locations(const LocationRequest &request,
                     ElectricityLocationResult *output, String *error) {
  if (WiFi.status() != WL_CONNECTED) {
    *error = "WiFi is not connected";
    return false;
  }
  if (!ensure_clock(error)) return false;

  String token;
  if (!login(&token, error)) return false;

  String path;
  String query;
  const char *array_name = nullptr;
  const char *id_name = nullptr;
  const char *label_name = nullptr;
  switch (request.level) {
    case ElectricityLocationLevel::kAreas:
      path = "/v3/XINTF/GetAreaInfo";
      array_name = "areaInfoList";
      id_name = "AreaID";
      label_name = "AreaName";
      break;
    case ElectricityLocationLevel::kBuildings:
      if (request.parent_id[0] == '\0') {
        *error = "area id is missing";
        return false;
      }
      path = "/v3/XINTF/GetArchitectureInfo";
      query = "AreaID=" + url_encode(request.parent_id);
      array_name = "architectureInfoList";
      id_name = "ArchitectureID";
      label_name = "ArchitectureName";
      break;
    case ElectricityLocationLevel::kRooms:
      if (request.parent_id[0] == '\0') {
        *error = "building id is missing";
        return false;
      }
      path = "/v3/XINTF/GetRoomInfo";
      query = "ArchitectureID=" + url_encode(request.parent_id) +
              "&Floor=" + String(request.floor);
      array_name = "roomInfoList";
      id_name = "RoomNo";
      label_name = "RoomName";
      break;
  }

  cJSON *root = nullptr;
  cJSON *data = nullptr;
  if (!api_get(path, query, token, &root, &data, error)) return false;
  cJSON *items = cJSON_GetObjectItemCaseSensitive(data, array_name);
  if (!cJSON_IsArray(items)) {
    *error = "location response has no option list";
    cJSON_Delete(root);
    return false;
  }

  output->level = request.level;
  output->count = 0;
  const int response_count = cJSON_GetArraySize(items);
  if (response_count <= 0) {
    *error = "location query returned no options";
    cJSON_Delete(root);
    return false;
  }
  output->items = allocate_location_items(
      static_cast<size_t>(response_count));
  if (output->items == nullptr) {
    *error = "not enough memory for location options";
    cJSON_Delete(root);
    return false;
  }
  cJSON *entry = nullptr;
  cJSON_ArrayForEach(entry, items) {
    if (!cJSON_IsObject(entry)) continue;
    // The official student-room page only exposes areas whose showindex is 0.
    if (request.level == ElectricityLocationLevel::kAreas &&
        static_cast<int>(json_number(entry, "showindex", 0)) != 0) {
      continue;
    }
    const String id = json_text(entry, id_name);
    const String label = json_text(entry, label_name);
    if (id.isEmpty() || label.isEmpty()) continue;
    ElectricityLocationItem &item = output->items[output->count++];
    strlcpy(item.id, id.c_str(), sizeof(item.id));
    strlcpy(item.label, label.c_str(), sizeof(item.label));
    if (request.level == ElectricityLocationLevel::kBuildings) {
      item.floor_begin = static_cast<int16_t>(
          json_number(entry, "ArchitectureBegin", 1));
      item.floor_count = static_cast<int16_t>(
          json_number(entry, "ArchitectureStorys", 0));
    }
  }
  cJSON_Delete(root);
  if (output->count == 0) {
    *error = "location query returned no options";
    heap_caps_free(output->items);
    output->items = nullptr;
    return false;
  }
  return true;
}

cJSON *select_electric_meter(cJSON *data) {
  cJSON *meter_list = cJSON_GetObjectItemCaseSensitive(data, "meterList");
  if (!cJSON_IsArray(meter_list)) return nullptr;
  cJSON *fallback = cJSON_GetArrayItem(meter_list, 0);
  cJSON *meter = nullptr;
  cJSON_ArrayForEach(meter, meter_list) {
    const String state = json_text(meter, "state");
    const String type = json_text(meter, "conType");
    if (state.indexOf("电表") >= 0 || type.indexOf("电") >= 0) return meter;
  }
  return cJSON_IsObject(fallback) ? fallback : nullptr;
}

bool get_room_meter(const String &room_id, const String &token,
                    cJSON **root, cJSON **data, String *meter_id,
                    String *style, String *error) {
  if (!api_get("/v3/XINTF/GetRoomMeterInfo",
               "RoomID=" + url_encode(room_id), token, root, data, error)) {
    return false;
  }
  cJSON *meter = select_electric_meter(*data);
  *meter_id = cJSON_IsObject(meter) ? json_text(meter, "meterId") : "";
  if (style != nullptr) {
    *style = cJSON_IsObject(meter) ? json_text(meter, "style") : "";
    if (style->isEmpty() && cJSON_IsObject(meter)) {
      *style = String(static_cast<int>(json_number(meter, "style", -1)));
    }
  }
  if (meter_id->isEmpty()) {
    *error = "room has no electricity meter";
    cJSON_Delete(*root);
    *root = nullptr;
    *data = nullptr;
    return false;
  }
  return true;
}

bool query_electricity(const String &room_id, ElectricityData *output,
                       String *error) {
  if (WiFi.status() != WL_CONNECTED) {
    *error = "WiFi is not connected";
    return false;
  }
  if (!ensure_clock(error)) return false;

  String token;
  if (!login(&token, error)) return false;

  cJSON *root = nullptr;
  cJSON *data = nullptr;
  String meter_id;
  if (!get_room_meter(room_id, token, &root, &data, &meter_id, nullptr,
                      error)) {
    return false;
  }
  cJSON *room_info = cJSON_GetObjectItemCaseSensitive(data, "roomInfo");
  output->arrears_yuan = json_number(room_info, "SumOtherFee", 0);
  cJSON_Delete(root);

  if (!api_get("/v3/XINTF/GetReserve", "MeterID=" + url_encode(meter_id),
               token, &root, &data, error)) {
    return false;
  }
  output->balance_yuan = json_number(data, "remainPower", NAN);
  const String last_read = json_text(data, "readTime");
  strlcpy(output->last_read, last_read.c_str(), sizeof(output->last_read));
  cJSON_Delete(root);

  const time_t now = time(nullptr);
  const String yesterday = local_date(now - 86400);
  const String day_query = "MeterID=" + url_encode(meter_id) +
                           "&startDate=" + yesterday + "&endDate=" +
                           yesterday;
  if (!api_get("/v3/XINTF/GetMeterDayValue", day_query, token, &root, &data,
               error)) {
    return false;
  }
  cJSON *day_values = cJSON_GetObjectItemCaseSensitive(data, "DayValues");
  cJSON *day_entry = cJSON_IsArray(day_values)
                         ? cJSON_GetArrayItem(day_values, 0)
                         : nullptr;
  output->yesterday_kwh = cJSON_IsObject(day_entry)
                              ? json_number(day_entry, "dayValue", NAN)
                              : NAN;
  cJSON_Delete(root);

  const String fetched = local_datetime(time(nullptr));
  strlcpy(output->fetched_at, fetched.c_str(), sizeof(output->fetched_at));
  return !isnan(output->balance_yuan);
}

String json_string_field(const String &json, const char *name) {
  cJSON *root = cJSON_Parse(json.c_str());
  if (root == nullptr) return "";
  const String value = json_text(root, name);
  cJSON_Delete(root);
  return value;
}

String extract_order_id(const String &text) {
  const char *markers[] = {"\\\"channelOrderNo\\\":\\\"",
                           "&quot;channelOrderNo&quot;:&quot;",
                           "\"channelOrderNo\":\"",
                           "\\\"out_trade_no\\\":\\\"",
                           "&quot;out_trade_no&quot;:&quot;",
                           "\"out_trade_no\":\""};
  for (const char *marker : markers) {
    const int start = text.indexOf(marker);
    if (start < 0) continue;
    const int value_start = start + strlen(marker);
    int end = value_start;
    while (end < static_cast<int>(text.length())) {
      const char ch = text[end];
      if (ch == '"' || ch == '&' || ch == '\\' || ch == '<' || ch == '}') {
        break;
      }
      ++end;
    }
    const String value = text.substring(value_start, end);
    if (value.startsWith("A20")) return value;
  }
  return "";
}

String order_timestamp_key(const String &order_id) {
  // AxinPay order IDs and school journal IDs use different prefixes and
  // lengths; both are deliberately parsed as opaque strings.
  // Their first 14 digits after the optional 'A' identify the same second.
  int start = order_id.startsWith("A") ? 1 : 0;
  if (order_id.length() < static_cast<unsigned>(start + 14)) return "";
  const String key = order_id.substring(start, start + 14);
  for (size_t i = 0; i < key.length(); ++i) {
    if (key[i] < '0' || key[i] > '9') return "";
  }
  return key;
}

uint32_t extract_payment_amount_cents(const String &text) {
  const char *markers[] = {"\\\"orderAmount\\\":\\\"",
                           "&quot;orderAmount&quot;:&quot;",
                           "\"orderAmount\":\"",
                           "\\\"total_amount\\\":\\\"",
                           "&quot;total_amount&quot;:&quot;",
                           "\"total_amount\":\"",
                           "var payAmt = '"};
  for (const char *marker : markers) {
    const int start = text.indexOf(marker);
    if (start < 0) continue;
    const int value_start = start + strlen(marker);
    int end = value_start;
    while (end < static_cast<int>(text.length()) &&
           ((text[end] >= '0' && text[end] <= '9') || text[end] == '.')) {
      ++end;
    }
    const double yuan = strtod(text.substring(value_start, end).c_str(), nullptr);
    if (yuan >= 0.01 && yuan <= 100000.0) {
      return static_cast<uint32_t>(llround(yuan * 100.0));
    }
  }
  return 0;
}

void update_payment_session_details(PaymentSession *session,
                                    const String &payload) {
  if (session->order_id.isEmpty()) session->order_id = extract_order_id(payload);
  const uint32_t actual_cents = extract_payment_amount_cents(payload);
  if (actual_cents >= 1) session->amount_cents = actual_cents;
}

void emit_payment_status(const PaymentSession &session,
                         ElectricityPaymentState state,
                         const String &message) {
  if (payment_status_queue == nullptr ||
      session.generation != payment_generation) {
    return;
  }
  ElectricityPaymentStatus status{};
  status.state = state;
  status.method = session.method;
  status.amount_cents = session.amount_cents;
  status.created_at = session.created_at;
  strlcpy(status.order_id, session.order_id.c_str(), sizeof(status.order_id));
  strlcpy(status.message, message.c_str(), sizeof(status.message));
  xQueueOverwrite(payment_status_queue, &status);
}

bool request_payment_qr(const PaymentRequest &request, PaymentSession *session,
                        String *error) {
  if (WiFi.status() != WL_CONNECTED) {
    *error = "WiFi is not connected";
    return false;
  }
  if (request.amount_cents < 1) {
    *error = "payment amount is below 0.01 yuan";
    return false;
  }
  if (!ensure_clock(error)) return false;

  session->method = request.method;
  session->amount_cents = request.amount_cents;
  session->generation = request.generation;
  session->created_at = static_cast<uint64_t>(time(nullptr));
  session->room_id = request.room_id;

  String token;
  if (!login(&token, error)) return false;

  cJSON *root = nullptr;
  cJSON *data = nullptr;
  String meter_id;
  String style;
  if (!get_room_meter(session->room_id, token, &root, &data, &meter_id,
                      &style, error)) {
    return false;
  }
  session->meter_id = meter_id;
  cJSON_Delete(root);

  if (!api_get("/v3/XINTF/GetReserve", "MeterID=" + meter_id, token, &root,
               &data, error)) {
    return false;
  }
  session->balance_before_yuan = json_number(data, "remainPower", NAN);
  String last_read_time = json_text(data, "LastQueryDate");
  if (last_read_time.isEmpty()) last_read_time = json_text(data, "readTime");
  cJSON_Delete(root);

  // 0X is the school's unified AxinPay gateway. The channel is deliberately
  // selected only after this order is created, so the UI's 60-second cache is
  // an order cache rather than a per-channel throttle.
  const String account_password_md5 = kPasswordMd5;
  const String sign_plain =
      "MeterID=" + meter_id + "&Money=" + String(request.amount_cents) +
      "&LN=" + kAccountId + "&LP=" + account_password_md5 +
      "&Flag=0X&Style=" + style + "&LastReadTime=" + last_read_time +
      "&StudentId=&StudentPwd=";
  const String sign = md5_hex(sign_plain);
  const String query_prefix =
      "MeterID=" + url_encode(meter_id) +
      "&Money=" + String(request.amount_cents) + "&LN=" + kAccountId +
      "&LP=" + account_password_md5 + "&Flag=0X&Style=" +
      url_encode(style) + "&LastReadTime=" + url_encode(last_read_time) +
      "&WxCode=&openid=&repeatPay=";
  const String query_suffix =
      "&StudentId=&StudentPwd=&sign=" + sign;

  String payload;
  String current_url;
  int result_code = -1;
  String business_code;
  String message;
  bool continued_previous_order = false;
  for (uint8_t attempt = 0; attempt < 2; ++attempt) {
    // The official web client first asks for a new order (repeatPay=true). If
    // the school reports code 428 it repeats the exact request with
    // repeatPay=false, which means "continue the unfinished order" rather
    // than create a second order.
    const String query = query_prefix +
                         (attempt == 0 ? "true" : "false") + query_suffix;
    if (!http_request(String(kApiBase) +
                          "/v3/XINTFLg/SetPowerByStudentID_XL3?" + query,
                      "POST", "{}", "application/json", token, &payload,
                      &current_url, error)) {
      return false;
    }

    root = cJSON_Parse(payload.c_str());
    if (root == nullptr) {
      *error = "school payment endpoint returned invalid JSON";
      return false;
    }
    data = cJSON_GetObjectItemCaseSensitive(root, "Data");
    result_code = static_cast<int>(json_number(data, "Result", -1));
    business_code = json_text(data, "Code");
    message = json_text(data, "Msg");
    cJSON_Delete(root);
    if (business_code != "428") break;
    continued_previous_order = true;
  }
  if (business_code == "428") {
    *error = "school refused to continue the unfinished order";
    return false;
  }
  if (continued_previous_order) {
    Serial.println("[payment] continuing the school's unfinished order");
  }
  if (result_code != 0 || message.isEmpty()) {
    *error = "school rejected payment order: " + message;
    return false;
  }

  const int first_pipe = message.indexOf('|');
  const int second_pipe = first_pipe < 0 ? -1 : message.indexOf('|', first_pipe + 1);
  const int third_pipe = second_pipe < 0 ? -1 : message.indexOf('|', second_pipe + 1);
  if (first_pipe < 0 || second_pipe < 0 || third_pipe < 0) {
    if (extract_qr_text(message, current_url, &session->qr_text)) return true;
    *error = "AxinPay form is missing URL/json/signature";
    return false;
  }
  const String gateway_url = message.substring(first_pipe + 1, second_pipe);
  const String gateway_json = message.substring(second_pipe + 1, third_pipe);
  const String gateway_signature = message.substring(third_pipe + 1);
  const String gateway_body = "json=" + url_encode(gateway_json) +
                              "&signature=" + url_encode(gateway_signature);
  session->order_id = extract_order_id(gateway_json);
  if (continued_previous_order) {
    const uint32_t existing_cents = extract_payment_amount_cents(gateway_json);
    if (existing_cents >= 1) session->amount_cents = existing_cents;
  }
  if (!http_request(gateway_url, "POST", gateway_body,
                    "application/x-www-form-urlencoded", "", &payload,
                    &current_url, error, &session->cookies, true, false)) {
    return false;
  }

  // The saved and live AxinPay pages use this stable endpoint and these fixed
  // fields. We intentionally do not parse the 100+ KiB selector page; the
  // order is bound to the session cookie established by the request above.
  const String action = "http://pay.whu.edu.cn/paycenter/payGateway_web";
  const String channel = request.method == ElectricityPaymentMethod::kWechat
                             ? "WxPay"
                             : "AliPay";
  String channel_body = "payChannel=" + channel +
                        "&buyer=&isAllowBill=1&valueAddedTaxType=";
  if (!http_request(action, "POST", channel_body,
                    "application/x-www-form-urlencoded", "", &payload,
                    &current_url, error, &session->cookies)) {
    return false;
  }
  update_payment_session_details(session, payload);
  if (request.method == ElectricityPaymentMethod::kAlipay &&
      use_alipay_result(payload, current_url, session)) {
    if (session->channel_query_url.isEmpty()) {
      *error = "Alipay QR page has no status endpoint";
      return false;
    }
    return true;
  }
  if (request.method == ElectricityPaymentMethod::kWechat &&
      extract_qr_text(payload, current_url, &session->qr_text)) {
    // The gateway page itself uses this relative endpoint. Deriving it from
    // the final payment-page URL preserves the exact scheme, host and path of
    // the session which created the QR code.
    session->channel_query_url = absolute_url(current_url, "inn/doQuery");
    session->channel_referer = current_url;
    return true;
  }

  // Both channels first return an auto-submit form. We must replay that form
  // before the real payment page (and its QR text) exists.
  String next_form = find_form(payload);
  uint8_t form_hops = 0;
  while (!next_form.isEmpty() && form_hops < 3) {
    const String opening_tag =
        next_form.substring(0, next_form.indexOf('>') + 1);
    String next_action = html_attribute(opening_tag, "action");
    if (next_action.isEmpty() || next_action.startsWith("javascript:")) break;
    next_action = absolute_url(current_url, next_action);
    const String next_body = build_form_body(next_form);
    const String previous_url = current_url;
    const bool alipay_openapi =
        next_action.indexOf("openapi.alipay.com/gateway.do") >= 0;
    const bool request_ok =
        alipay_openapi
            ? http_request_manual_redirects(
                  next_action, "POST", next_body,
                  "application/x-www-form-urlencoded", &payload, &current_url,
                  error, &session->cookies, previous_url)
            : http_request(next_action, "POST", next_body,
                           "application/x-www-form-urlencoded", "", &payload,
                           &current_url, error, &session->cookies, true, true,
                           previous_url);
    if (!request_ok) {
      return false;
    }
    update_payment_session_details(session, payload);
    if (request.method == ElectricityPaymentMethod::kAlipay &&
        use_alipay_result(payload, current_url, session)) {
      if (session->channel_query_url.isEmpty()) {
        *error = "Alipay QR page has no status endpoint";
        return false;
      }
      return true;
    }
    if (request.method == ElectricityPaymentMethod::kWechat &&
        extract_qr_text(payload, current_url, &session->qr_text)) {
      session->channel_query_url = absolute_url(current_url, "inn/doQuery");
      session->channel_referer = current_url;
      return true;
    }
    next_form = find_form(payload);
    ++form_hops;
  }
  debug_payment_page(request.method == ElectricityPaymentMethod::kWechat
                         ? "wechat-result"
                         : "alipay-result",
                     current_url, payload);

  *error = request.method == ElectricityPaymentMethod::kWechat
               ? "WeChat gateway returned no QR text"
               : "Alipay gateway returned no QR text";
  return false;
}

time_t parse_local_datetime(const String &value) {
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  int parsed = sscanf(value.c_str(), "%d-%d-%d %d:%d:%d", &year, &month,
                      &day, &hour, &minute, &second);
  if (parsed < 5) {
    parsed = sscanf(value.c_str(), "%d/%d/%d %d:%d:%d", &year, &month, &day,
                    &hour, &minute, &second);
  }
  if (parsed < 5) return 0;
  return static_cast<time_t>(days_from_civil(year, month, day) * 86400LL +
                             hour * 3600 + minute * 60 + second - 8 * 3600);
}

bool school_order_credited(const PaymentSession &session, const String &token,
                           bool *credited, String *description,
                           String *error) {
  *credited = false;
  const String room_id = session.room_id.isEmpty()
                             ? String(selected_room_id)
                             : session.room_id;
  String meter_id = session.meter_id;
  if (meter_id.isEmpty()) {
    cJSON *meter_root = nullptr;
    cJSON *meter_data = nullptr;
    if (!get_room_meter(room_id, token, &meter_root, &meter_data, &meter_id,
                        nullptr, error)) {
      return false;
    }
    cJSON_Delete(meter_root);
  }
  const time_t created = session.created_at > 1700000000ULL
                             ? static_cast<time_t>(session.created_at)
                             : time(nullptr) - 86400;
  const String query =
      "RoomID=" + url_encode(room_id) + "&StudentId=&MeterID=" +
      url_encode(meter_id) + "&startdate=" + local_date(created - 86400) +
      "&enddate=" + local_date(time(nullptr) + 86400);
  cJSON *root = nullptr;
  cJSON *data = nullptr;
  if (!api_get("/v3/XINTF/GetRoomOrderHistory", query, token, &root, &data,
               error)) {
    return false;
  }
  cJSON *orders = cJSON_GetObjectItemCaseSensitive(data, "orderInfoList");
  if (cJSON_IsArray(orders)) {
    cJSON *order = nullptr;
    cJSON_ArrayForEach(order, orders) {
      const String order_id = json_text(order, "orderId");
      const String order_journal = json_text(order, "orderTranJnl");
      const String order_flag = json_text(order, "orderFlag");
      const String order_time = json_text(order, "orderTime");
      const String order_state = json_text(order, "orderState");
      const bool unsuccessful = order_state.indexOf("失败") >= 0 ||
                                order_state.indexOf("未支付") >= 0 ||
                                order_state.indexOf("待支付") >= 0 ||
                                order_state.indexOf("取消") >= 0 ||
                                order_state.indexOf("关闭") >= 0;
      if (unsuccessful) continue;
      const uint32_t cents = static_cast<uint32_t>(
          llround(json_number(order, "orderMoney", -1) * 100.0));
      const bool exact_match =
          !session.order_id.isEmpty() &&
          (order_id == session.order_id ||
           order_journal == session.order_id ||
           order_flag == session.order_id ||
           order_id.indexOf(session.order_id) >= 0 ||
           order_journal.indexOf(session.order_id) >= 0 ||
           (!order_timestamp_key(session.order_id).isEmpty() &&
            (order_timestamp_key(order_id) ==
                 order_timestamp_key(session.order_id) ||
             order_timestamp_key(order_journal) ==
                 order_timestamp_key(session.order_id))));
      if (cents == session.amount_cents) {
        const time_t recorded = parse_local_datetime(order_time);
        Serial.printf(
            "[payment-school] candidate id=%s journal=%s cents=%lu time=%s "
            "state=%s parsed=%lld exact=%d\n",
            order_id.c_str(), order_journal.c_str(),
            static_cast<unsigned long>(cents), order_time.c_str(),
            order_state.c_str(), static_cast<long long>(recorded),
            exact_match);
      }
      if (!exact_match || cents != session.amount_cents) continue;
      *credited = true;
      *description = order_state.isEmpty() ? "school payment record found"
                                            : order_state;
      break;
    }
  }
  cJSON_Delete(root);
  return true;
}

enum class ChannelPollResult : uint8_t { kPending, kPaid, kExpired, kError };

uint32_t observation_hash(const String &value) {
  uint32_t hash = 2166136261UL;
  for (size_t i = 0; i < value.length(); ++i) {
    hash ^= static_cast<uint8_t>(value[i]);
    hash *= 16777619UL;
  }
  return hash;
}

bool should_log_channel_observation(PaymentSession *session,
                                    const String &payload) {
  const uint32_t hash = observation_hash(payload);
  if (session->channel_observation_seen &&
      session->channel_observation_hash == hash) {
    return false;
  }
  session->channel_observation_seen = true;
  session->channel_observation_hash = hash;
  return true;
}

ChannelPollResult poll_channel(PaymentSession *session, String *message) {
  if (session->channel_query_url.isEmpty()) {
    *message = "payment channel has no status endpoint";
    return ChannelPollResult::kError;
  }
  String payload;
  String final_url;
  String error;
  int http_status = 0;
  const bool wechat = session->method == ElectricityPaymentMethod::kWechat;
  String query_url = session->channel_query_url;
  if (!wechat) {
    // Alipay's own qrcodeModule uses jQuery ajax(cache:false), which appends a
    // unique `_` query parameter on every status request.
    query_url += query_url.indexOf('?') >= 0 ? "&_=" : "?_=";
    query_url += String(millis());
  }
  if (!http_request(query_url, wechat ? "POST" : "GET", "",
                    wechat ? "application/x-www-form-urlencoded; charset=UTF-8"
                           : "",
                    "",
                    &payload, &final_url, &error, &session->cookies, true, true,
                    session->channel_referer, true, &http_status)) {
    *message = error;
    return ChannelPollResult::kError;
  }
  if (wechat) {
    cJSON *root = cJSON_Parse(payload.c_str());
    if (root == nullptr) {
      if (should_log_channel_observation(session, payload)) {
        size_t sent_cookies = 0;
        cookie_header_for_url(session->cookies, session->channel_query_url,
                              &sent_cookies);
        Serial.printf(
            "[payment-channel] wechat http=%d bytes=%u cookies=%u jar=%u "
            "response=empty-or-non-json\n",
            http_status, static_cast<unsigned>(payload.length()),
            static_cast<unsigned>(sent_cookies),
            static_cast<unsigned>(session->cookies.size()));
      }
      return ChannelPollResult::kPending;
    }
    const String signed_json = json_text(root, "json");
    const String gateway_url = json_text(root, "url");
    cJSON_Delete(root);
    if (signed_json.isEmpty()) {
      if (should_log_channel_observation(session, payload)) {
        Serial.printf("[payment-channel] wechat bytes=%u signed-json=missing\n",
                      static_cast<unsigned>(payload.length()));
      }
      return ChannelPollResult::kPending;
    }
    cJSON *transaction = cJSON_Parse(signed_json.c_str());
    if (transaction == nullptr) {
      if (should_log_channel_observation(session, payload)) {
        Serial.printf("[payment-channel] wechat bytes=%u signed-json=invalid\n",
                      static_cast<unsigned>(payload.length()));
      }
      return ChannelPollResult::kPending;
    }
    const String response_code = json_text(transaction, "resp_code");
    const String transaction_status = json_text(transaction, "transStatus");
    const String transaction_message = json_text(transaction, "transMsg");
    cJSON_Delete(transaction);
    if (should_log_channel_observation(session, payload)) {
      Serial.printf(
          "[payment-channel] wechat bytes=%u resp=%s trans=%s return=%u\n",
          static_cast<unsigned>(payload.length()), response_code.c_str(),
          transaction_status.c_str(), gateway_url.isEmpty() ? 0U : 1U);
    }
    if (response_code == "00" && transaction_status == "00") {
      *message = transaction_message.isEmpty() ? "success" : transaction_message;
      return ChannelPollResult::kPaid;
    }
    return ChannelPollResult::kPending;
  }

  String qr_status;
  String alipay_qr_status;
  String status;
  String barcode_status;
  String redirect_url;
  cJSON *root = cJSON_Parse(payload.c_str());
  if (root != nullptr) {
    cJSON *alipay_status_item =
        cJSON_GetObjectItemCaseSensitive(root, "qrStatus");
    if (cJSON_IsString(alipay_status_item) &&
        alipay_status_item->valuestring != nullptr) {
      alipay_qr_status = alipay_status_item->valuestring;
    } else if (cJSON_IsNumber(alipay_status_item)) {
      alipay_qr_status = String(alipay_status_item->valueint);
    }
    qr_status = json_text(root, "qrCodeStatus");
    status = json_text(root, "status");
    barcode_status = json_text(root, "barcodeStatus");
    redirect_url = json_text(root, "redirectUrl");
    cJSON_Delete(root);
  }
  String normalized = payload;
  normalized.toUpperCase();
  String qr_status_upper = qr_status;
  String status_upper = status;
  String barcode_status_upper = barcode_status;
  String redirect_upper = redirect_url;
  qr_status_upper.toUpperCase();
  status_upper.toUpperCase();
  barcode_status_upper.toUpperCase();
  redirect_upper.toUpperCase();
  if (should_log_channel_observation(session, payload)) {
    const char *redirect_kind = redirect_upper.indexOf("CASHIERRETURN.HTM") >= 0
                                    ? "success-return"
                                : redirect_upper.indexOf("ERROR") >= 0
                                    ? "error"
                                    : redirect_url.isEmpty() ? "none" : "other";
    Serial.printf(
        "[payment-channel] alipay http=%d bytes=%u qrStatus=%s qr=%s "
        "status=%s barcode=%s redirect=%s\n",
        http_status, static_cast<unsigned>(payload.length()),
        alipay_qr_status.c_str(), qr_status.c_str(), status.c_str(),
        barcode_status.c_str(), redirect_kind);
  }
  if (alipay_qr_status == "0" ||
      normalized.indexOf("TRADE_SUCCESS") >= 0 ||
      qr_status_upper == "SUCCESS" || status_upper == "SUCCESS" ||
      barcode_status_upper == "CONFIRMED" ||
      redirect_upper.indexOf("CASHIERRETURN.HTM") >= 0) {
    *message = "Alipay confirmed payment";
    return ChannelPollResult::kPaid;
  }
  if (payload.indexOf("二维码已经过期") >= 0 ||
      normalized.indexOf("EXPIRED") >= 0 ||
      qr_status_upper == "EXPIRED" || qr_status_upper == "CLOSED" ||
      barcode_status_upper == "TIMEOUT" ||
      normalized.indexOf("PAYORDER_NOT_EXIST") >= 0 ||
      normalized.indexOf("ERRORCODE=") >= 0) {
    *message = "payment QR expired";
    return ChannelPollResult::kExpired;
  }
  if (payload.indexOf("RefererCheckFailed") >= 0) {
    *message = "Alipay rejected status Referer";
    return ChannelPollResult::kError;
  }
  return ChannelPollResult::kPending;
}

constexpr uint32_t kChannelLifetimeMs = 30UL * 60UL * 1000UL;
constexpr uint32_t kSchoolConfirmationLifetimeMs = 30UL * 60UL * 1000UL;

uint32_t channel_poll_interval(uint32_t elapsed_ms) {
  if (elapsed_ms < 2UL * 60UL * 1000UL) return 5000;
  if (elapsed_ms < 10UL * 60UL * 1000UL) return 10000;
  return 30000;
}

uint32_t school_poll_interval(uint32_t elapsed_ms) {
  if (elapsed_ms < 2UL * 60UL * 1000UL) return 10000;
  if (elapsed_ms < 10UL * 60UL * 1000UL) return 30000;
  return 2UL * 60UL * 1000UL;
}

uint32_t error_backoff(uint8_t consecutive_errors, uint32_t maximum_ms) {
  const uint8_t shift =
      min<uint8_t>(consecutive_errors > 0 ? consecutive_errors - 1 : 0, 4);
  return min<uint32_t>(5000UL << shift, maximum_ms);
}

bool wait_for_payment_channel(PaymentSession *session) {
  Serial.printf("[payment-state] channel-only order=%s cents=%lu\n",
                session->order_id.c_str(),
                static_cast<unsigned long>(session->amount_cents));
  const uint32_t phase_started = millis();
  uint32_t next_poll_at = phase_started;
  uint8_t consecutive_errors = 0;
  bool warning_visible = false;
  while (session->generation == payment_generation) {
    const uint32_t now_ms = millis();
    const uint32_t elapsed = now_ms - phase_started;
    if (elapsed >= kChannelLifetimeMs) {
      emit_payment_status(*session, ElectricityPaymentState::kExpired,
                          "payment channel confirmation timed out");
      return false;
    }
    if (WiFi.status() != WL_CONNECTED ||
        static_cast<int32_t>(now_ms - next_poll_at) < 0) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    String message;
    const ChannelPollResult result = poll_channel(session, &message);
    if (result == ChannelPollResult::kPaid) {
      Serial.printf("[payment-state] channel-paid order=%s\n",
                    session->order_id.c_str());
      emit_payment_status(*session, ElectricityPaymentState::kChannelPaid,
                          "payment channel confirmed; waiting for school credit");
      session->channel_confirmed = true;
      return true;
    }
    if (result == ChannelPollResult::kExpired) {
      emit_payment_status(*session, ElectricityPaymentState::kExpired,
                          "payment QR expired");
      return false;
    }
    if (result == ChannelPollResult::kError) {
      consecutive_errors = min<uint8_t>(consecutive_errors + 1, 8);
      if (consecutive_errors >= 3 && !warning_visible) {
        emit_payment_status(*session, ElectricityPaymentState::kQueryWarning,
                            message);
        warning_visible = true;
      }
      next_poll_at = millis() + error_backoff(consecutive_errors, 60000);
    } else {
      consecutive_errors = 0;
      if (warning_visible) {
        emit_payment_status(*session,
                            ElectricityPaymentState::kWaitingForPayment,
                            "payment channel query recovered");
        warning_visible = false;
      }
      next_poll_at = millis() + channel_poll_interval(elapsed);
    }
  }
  return false;
}

bool confirm_school_credit(PaymentSession *session, bool one_shot) {
  Serial.printf("[payment-state] school-only order=%s one-shot=%u\n",
                session->order_id.c_str(), one_shot ? 1U : 0U);
  const uint32_t phase_started = millis();
  uint32_t next_poll_at = phase_started;
  uint8_t consecutive_errors = 0;
  bool warning_visible = false;
  String token;
  while (session->generation == payment_generation) {
    const uint32_t now_ms = millis();
    const uint32_t elapsed = now_ms - phase_started;
    if (one_shot && elapsed >= 60000) {
      emit_payment_status(*session,
                          session->channel_confirmed
                              ? ElectricityPaymentState::kConfirmationPaused
                              : ElectricityPaymentState::kVerificationPaused,
                          "manual school confirmation timed out");
      return false;
    }
    if (!one_shot && elapsed >= kSchoolConfirmationLifetimeMs) {
      Serial.printf("[payment-state] school-confirmation-paused order=%s\n",
                    session->order_id.c_str());
      emit_payment_status(*session,
                          ElectricityPaymentState::kConfirmationPaused,
                          "automatic school confirmation paused after 30 minutes");
      return false;
    }
    if (WiFi.status() != WL_CONNECTED ||
        static_cast<int32_t>(now_ms - next_poll_at) < 0) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    String error;
    if (token.isEmpty() && !login(&token, &error)) {
      consecutive_errors = min<uint8_t>(consecutive_errors + 1, 8);
      if (one_shot) {
        emit_payment_status(*session,
                            session->channel_confirmed
                                ? ElectricityPaymentState::kConfirmationPaused
                                : ElectricityPaymentState::kVerificationPaused,
                            error);
        return false;
      }
      if (consecutive_errors >= 3 && !warning_visible) {
        emit_payment_status(*session, ElectricityPaymentState::kQueryWarning,
                            error);
        warning_visible = true;
      }
      next_poll_at = millis() + error_backoff(consecutive_errors, 5UL * 60UL * 1000UL);
      continue;
    }

    bool credited = false;
    String description;
    const bool query_ok = school_order_credited(
        *session, token, &credited, &description, &error);
    if (query_ok && credited) {
      Serial.printf("[payment-state] school-credited order=%s state=%s\n",
                    session->order_id.c_str(), description.c_str());
      emit_payment_status(*session, ElectricityPaymentState::kCredited,
                          description);
      return true;
    }
    if (!query_ok) {
      // The JWT may have expired or the network may have failed. Discard it so
      // the next bounded attempt performs exactly one fresh login.
      token = "";
      consecutive_errors = min<uint8_t>(consecutive_errors + 1, 8);
      if (one_shot) {
        emit_payment_status(*session,
                            session->channel_confirmed
                                ? ElectricityPaymentState::kConfirmationPaused
                                : ElectricityPaymentState::kVerificationPaused,
                            error);
        return false;
      }
      if (consecutive_errors >= 3 && !warning_visible) {
        emit_payment_status(*session, ElectricityPaymentState::kQueryWarning,
                            error);
        warning_visible = true;
      }
      next_poll_at = millis() + error_backoff(consecutive_errors, 5UL * 60UL * 1000UL);
      continue;
    }

    consecutive_errors = 0;
    if (warning_visible) {
      emit_payment_status(*session, ElectricityPaymentState::kChannelPaid,
                          "school confirmation query recovered");
      warning_visible = false;
    }
    if (one_shot) {
      emit_payment_status(*session,
                          session->channel_confirmed
                              ? ElectricityPaymentState::kConfirmationPaused
                              : ElectricityPaymentState::kVerificationPaused,
                          session->channel_confirmed
                              ? "school has not reported this order as credited yet"
                              : "exact school record not found; payment remains unconfirmed");
      return false;
    }
    next_poll_at = millis() + school_poll_interval(elapsed);
  }
  return false;
}

void monitor_payment(PaymentSession *session, bool recovery_only,
                     bool one_shot) {
  // Strict serial chain: no school request is issued until the payment channel
  // has explicitly confirmed receipt. A reboot recovery is allowed to start at
  // the school phase only when the persisted UI stage was already ChannelPaid.
  if (!recovery_only && !wait_for_payment_channel(session)) return;
  if (session->generation != payment_generation) return;
  confirm_school_credit(session, one_shot);
}

void fetch_task(void *) {
  ElectricityResult result{};
  String error;
  // electricity_start_fetch() claims the school API before this task is
  // created. This closes the small race where channel confirmation could
  // otherwise acquire it between the UI click and this task starting.
  result.success =
      query_electricity(String(selected_room_id), &result.data, &error);
  unlock_school_api();
  if (!result.success) {
    strlcpy(result.error, error.c_str(), sizeof(result.error));
  }
  xQueueOverwrite(result_queue, &result);
  fetch_running = false;
  vTaskDelete(nullptr);
}

void location_task(void *parameter) {
  const LocationRequest request = *static_cast<LocationRequest *>(parameter);
  delete static_cast<LocationRequest *>(parameter);
  auto *result = new ElectricityLocationResult{};
  result->level = request.level;
  String error;
  result->success = query_locations(request, result, &error);
  unlock_school_api();
  if (!result->success) {
    strlcpy(result->error, error.c_str(), sizeof(result->error));
  }
  // Make the next cascade step startable before publishing this result to
  // the UI task.
  location_running = false;
  if (xQueueOverwrite(location_result_queue, &result) != pdTRUE) {
    release_location_result(result);
  }
  vTaskDelete(nullptr);
}

void payment_task(void *parameter) {
  const PaymentRequest request = *static_cast<PaymentRequest *>(parameter);
  delete static_cast<PaymentRequest *>(parameter);
  PaymentSession session{};
  session.method = request.method;
  session.amount_cents = request.amount_cents;
  session.generation = request.generation;
  session.created_at = request.created_at;
  session.balance_before_yuan = request.balance_before_yuan;
  session.room_id = request.room_id;
  session.order_id = request.order_id;
  session.channel_confirmed = request.channel_confirmed;

  if (request.recovery_only) {
    payment_phase = PaymentPhase::kConfirmingSchool;
    lock_school_api();
    monitor_payment(&session, true, request.one_shot);
    unlock_school_api();
    payment_phase = PaymentPhase::kIdle;
    payment_running = false;
    vTaskDelete(nullptr);
    return;
  }

  ElectricityPaymentResult result{};
  result.method = request.method;
  result.amount_cents = request.amount_cents;
  String error;
  lock_school_api();
  result.success = request_payment_qr(request, &session, &error);
  unlock_school_api();
  if (result.success) {
    result.amount_cents = session.amount_cents;
    result.created_at = session.created_at;
    result.balance_before_yuan = session.balance_before_yuan;
    strlcpy(result.qr_text, session.qr_text.c_str(), sizeof(result.qr_text));
    strlcpy(result.order_id, session.order_id.c_str(), sizeof(result.order_id));
  } else {
    strlcpy(result.error, error.c_str(), sizeof(result.error));
  }
  if (request.generation == payment_generation) {
    xQueueOverwrite(payment_result_queue, &result);
  }
  if (result.success && session.generation == payment_generation) {
    payment_phase = PaymentPhase::kWaitingForChannel;
    emit_payment_status(session, ElectricityPaymentState::kWaitingForPayment,
                        "waiting for payment");
    if (wait_for_payment_channel(&session) &&
        session.generation == payment_generation) {
      // A refresh that started while the QR was waiting may still own the
      // school API. Wait for that single bounded query to finish, then keep
      // the complete credit-confirmation phase serial.
      payment_phase = PaymentPhase::kConfirmingSchool;
      lock_school_api();
      if (session.generation == payment_generation) {
        confirm_school_credit(&session, false);
      }
      unlock_school_api();
    }
  }
  payment_phase = PaymentPhase::kIdle;
  payment_running = false;
  vTaskDelete(nullptr);
}

}  // namespace

void electricity_client_begin() {
  if (result_queue == nullptr) {
    result_queue = xQueueCreate(1, sizeof(ElectricityResult));
  }
  if (payment_result_queue == nullptr) {
    payment_result_queue = xQueueCreate(1, sizeof(ElectricityPaymentResult));
  }
  if (payment_status_queue == nullptr) {
    payment_status_queue = xQueueCreate(1, sizeof(ElectricityPaymentStatus));
  }
  if (location_result_queue == nullptr) {
    location_result_queue =
        xQueueCreate(1, sizeof(ElectricityLocationResult *));
  }
  if (school_api_mutex == nullptr) {
    // A binary semaphore deliberately has no task ownership. The UI task
    // reserves the school API before spawning fetch_task(), and fetch_task()
    // releases it when the request finishes.
    school_api_mutex = xSemaphoreCreateBinary();
    if (school_api_mutex != nullptr) xSemaphoreGive(school_api_mutex);
  }
}

bool electricity_can_change_room() {
  return !fetch_running && !location_running && !payment_running &&
         payment_phase == PaymentPhase::kIdle;
}

bool electricity_set_room_id(const char *room_id) {
  if (room_id == nullptr || *room_id == '\0' ||
      !electricity_can_change_room()) {
    return false;
  }
  strlcpy(selected_room_id, room_id, sizeof(selected_room_id));
  if (result_queue != nullptr) xQueueReset(result_queue);
  return true;
}

bool electricity_start_location_query(ElectricityLocationLevel level,
                                      const char *parent_id, int16_t floor) {
  if (location_running || fetch_running || payment_running ||
      payment_phase != PaymentPhase::kIdle ||
      location_result_queue == nullptr || school_api_mutex == nullptr ||
      WiFi.status() != WL_CONNECTED) {
    return false;
  }
  if ((level == ElectricityLocationLevel::kBuildings ||
       level == ElectricityLocationLevel::kRooms) &&
      (parent_id == nullptr || *parent_id == '\0')) {
    return false;
  }
  if (xSemaphoreTake(school_api_mutex, 0) != pdTRUE) return false;
  auto *request = new LocationRequest{};
  request->level = level;
  request->floor = floor;
  strlcpy(request->parent_id, parent_id == nullptr ? "" : parent_id,
          sizeof(request->parent_id));
  clear_location_result_queue();
  location_running = true;
  if (xTaskCreatePinnedToCore(location_task, "room_options", 16384, request, 1,
                              nullptr, 0) != pdPASS) {
    location_running = false;
    delete request;
    unlock_school_api();
    return false;
  }
  return true;
}

bool electricity_is_location_querying() { return location_running; }

bool electricity_take_location_result(ElectricityLocationResult **result) {
  if (result == nullptr) return false;
  return location_result_queue != nullptr &&
         xQueueReceive(location_result_queue, result, 0) == pdTRUE;
}

void electricity_release_location_result(ElectricityLocationResult *result) {
  release_location_result(result);
}

bool electricity_start_fetch() {
  if (fetch_running || location_running || !payment_phase_allows_fetch() ||
      result_queue == nullptr || school_api_mutex == nullptr ||
      WiFi.status() != WL_CONNECTED) {
    return false;
  }
  // Claim synchronously. During QR waiting this normally succeeds at once;
  // during order creation or school credit confirmation it fails without
  // starting a task or building up a second request in the background.
  if (xSemaphoreTake(school_api_mutex, 0) != pdTRUE) {
    return false;
  }
  fetch_running = true;
  if (xTaskCreatePinnedToCore(fetch_task, "electricity", 16384, nullptr, 1,
                              nullptr, 0) != pdPASS) {
    fetch_running = false;
    unlock_school_api();
    return false;
  }
  return true;
}

bool electricity_is_fetching() { return fetch_running; }

bool electricity_can_start_fetch() {
  return !fetch_running && !location_running && payment_phase_allows_fetch() &&
         WiFi.status() == WL_CONNECTED;
}

bool electricity_take_result(ElectricityResult *result) {
  return result_queue != nullptr && xQueueReceive(result_queue, result, 0) == pdTRUE;
}

bool electricity_start_payment(ElectricityPaymentMethod method,
                               uint32_t amount_cents) {
  if (payment_running || fetch_running || location_running ||
      payment_result_queue == nullptr || amount_cents < 1 ||
      WiFi.status() != WL_CONNECTED) {
    return false;
  }
  const uint32_t generation = ++payment_generation;
  auto *request = new PaymentRequest{};
  request->method = method;
  request->amount_cents = amount_cents;
  request->generation = generation;
  request->recovery_only = false;
  request->one_shot = false;
  request->channel_confirmed = false;
  strlcpy(request->room_id, selected_room_id, sizeof(request->room_id));
  xQueueReset(payment_result_queue);
  if (payment_status_queue != nullptr) xQueueReset(payment_status_queue);
  payment_running = true;
  payment_phase = PaymentPhase::kCreatingOrder;
  if (xTaskCreatePinnedToCore(payment_task, "electricity_pay", 24576, request,
                              1, nullptr, 0) != pdPASS) {
    payment_running = false;
    payment_phase = PaymentPhase::kIdle;
    delete request;
    return false;
  }
  return true;
}

bool electricity_is_payment_running() { return payment_running; }

bool electricity_take_payment_result(ElectricityPaymentResult *result) {
  return payment_result_queue != nullptr &&
         xQueueReceive(payment_result_queue, result, 0) == pdTRUE;
}

bool electricity_take_payment_status(ElectricityPaymentStatus *status) {
  return payment_status_queue != nullptr &&
         xQueueReceive(payment_status_queue, status, 0) == pdTRUE;
}

void electricity_cancel_payment_monitor() { ++payment_generation; }

bool electricity_start_payment_recovery(ElectricityPaymentMethod method,
                                        uint32_t amount_cents,
                                        uint64_t created_at,
                                        const char *order_id,
                                        float balance_before_yuan,
                                        bool one_shot) {
  if (payment_running || fetch_running || location_running ||
      payment_status_queue == nullptr || amount_cents < 1 ||
      created_at == 0 || order_id == nullptr || *order_id == '\0' ||
      WiFi.status() != WL_CONNECTED) {
    return false;
  }
  const uint32_t generation = ++payment_generation;
  auto *request = new PaymentRequest{};
  request->method = method;
  request->amount_cents = amount_cents;
  request->generation = generation;
  request->recovery_only = true;
  request->one_shot = one_shot;
  request->channel_confirmed = true;
  request->created_at = created_at;
  request->balance_before_yuan = balance_before_yuan;
  strlcpy(request->room_id, selected_room_id, sizeof(request->room_id));
  strlcpy(request->order_id, order_id == nullptr ? "" : order_id,
          sizeof(request->order_id));
  xQueueReset(payment_status_queue);
  payment_running = true;
  payment_phase = PaymentPhase::kConfirmingSchool;
  if (xTaskCreatePinnedToCore(payment_task, "electricity_recover", 24576,
                              request, 1, nullptr, 0) != pdPASS) {
    payment_running = false;
    payment_phase = PaymentPhase::kIdle;
    delete request;
    return false;
  }
  return true;
}

bool electricity_start_interrupted_payment_verification(
    ElectricityPaymentMethod method, uint32_t amount_cents,
    uint64_t created_at, const char *order_id, float balance_before_yuan) {
  if (payment_running || fetch_running || location_running ||
      payment_status_queue == nullptr || amount_cents < 1 ||
      created_at == 0 || order_id == nullptr || *order_id == '\0' ||
      WiFi.status() != WL_CONNECTED) {
    return false;
  }
  const uint32_t generation = ++payment_generation;
  auto *request = new PaymentRequest{};
  request->method = method;
  request->amount_cents = amount_cents;
  request->generation = generation;
  request->recovery_only = true;
  request->one_shot = true;
  request->channel_confirmed = false;
  request->created_at = created_at;
  request->balance_before_yuan = balance_before_yuan;
  strlcpy(request->room_id, selected_room_id, sizeof(request->room_id));
  strlcpy(request->order_id, order_id, sizeof(request->order_id));
  xQueueReset(payment_status_queue);
  payment_running = true;
  payment_phase = PaymentPhase::kConfirmingSchool;
  if (xTaskCreatePinnedToCore(payment_task, "electricity_verify", 24576,
                              request, 1, nullptr, 0) != pdPASS) {
    payment_running = false;
    payment_phase = PaymentPhase::kIdle;
    delete request;
    return false;
  }
  return true;
}
