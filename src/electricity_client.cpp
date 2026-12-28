#include "electricity_client.h"
#include "electricity_read_policy.h"
#include "payment_transport.h"
#include "payment_guard.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <StreamString.h>
#include <WiFi.h>
#include <atomic>
#include <new>
#include <utility>
#include <cJSON.h>
#include "usage_parse.h"
#include <mbedtls/md5.h>
#include <esp_heap_caps.h>
#include <esp_tls.h>
#include <http_parser.h>
#include <esp_system.h>
#include <freertos/semphr.h>
#include <sys/time.h>
#include <time.h>

#include "sm3.h"
#include "uECC.h"

// Arduino's WiFiClientSecure ships another esp_crt_bundle.h on the include
// path. Use the ESP-IDF API backed by the SDK's embedded Mozilla bundle.
extern "C" esp_err_t esp_crt_bundle_attach(void *conf);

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
std::atomic<bool> fetch_running{false};
QueueHandle_t location_result_queue = nullptr;
std::atomic<bool> location_running{false};
QueueHandle_t payment_result_queue = nullptr;
QueueHandle_t payment_status_queue = nullptr;
std::atomic<bool> payment_running{false};
std::atomic<uint32_t> payment_generation{0};
std::atomic<uint32_t> payment_post_ms{0};
std::atomic<bool> payment_posted{false};
// Only the UI thread starts, cancels and drains payments. The worker may
// publish a status between two UI polls; never deliver it ahead of its QR.
bool payment_result_pending = false;
SemaphoreHandle_t school_api_mutex = nullptr;
char selected_room_id[32] = "";

// Only accessed while holding school_api_mutex. A payment uses its own login
// and may invalidate the previous school token, so never share one with it.
struct ReadSession {
  String token;
  uint32_t issued = 0;
  uint32_t ip = 0;
} read_session;

// Published by the balance worker before fetch_running becomes false. The UI
// copies it only while that worker is idle. Neither the statistics task nor
// payment code touches the live read session through this copy.
struct UsageSnapshot {
  char room[32]{};
  char meter[64]{};
  uint32_t ip = 0;
  uint32_t revision = 0;
  String token;
} latest_usage;

void remember_usage_source(const String &room, const String &meter) {
  latest_usage.room[0] = 0;
  if (!electricity_read::option_fits(room.c_str(), sizeof(latest_usage.room)) ||
      !electricity_read::option_fits(meter.c_str(), sizeof(latest_usage.meter)) ||
      read_session.token.isEmpty() || !read_session.ip) return;
  latest_usage.token = read_session.token;
  if (latest_usage.token != read_session.token) return;
  latest_usage.ip = read_session.ip;
  if (!++latest_usage.revision) ++latest_usage.revision;
  strlcpy(latest_usage.meter, meter.c_str(), sizeof(latest_usage.meter));
  strlcpy(latest_usage.room, room.c_str(), sizeof(latest_usage.room));
}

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
  // Lists can outlive the worker in the UI cache. Never let a large response
  // consume the internal heap needed for Wi-Fi and the next worker's stack.
  if (count == 0 || count > electricity_read::kMaxOptions) return nullptr;
  auto *items = static_cast<ElectricityLocationItem *>(heap_caps_calloc(
      count, sizeof(ElectricityLocationItem),
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (items == nullptr && count <= 32) {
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

std::atomic<PaymentPhase> payment_phase{PaymentPhase::kIdle};

bool payment_phase_allows_fetch() {
  const PaymentPhase phase = payment_phase.load();
  return phase == PaymentPhase::kIdle ||
         phase == PaymentPhase::kWaitingForChannel;
}

void lock_school_api() {
  if (school_api_mutex != nullptr) {
    xSemaphoreTake(school_api_mutex, portMAX_DELAY);
    read_session.token = "";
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
  bool post_started = false;
  CookieJar cookies;
};

struct LocationRequest {
  ElectricityLocationLevel level;
  char parent_id[32];
  int16_t floor;
  ElectricityLocationResult *result;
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

bool append_form_field(String *body, const String &name, const String &value) {
  const size_t limit = payment_transport::kPostLimit;
  if (name.isEmpty() ||
      !payment_transport::within(body->length(), name.length() + value.length() + 1,
                                 limit)) return false;
  const String key = url_encode(name);
  const String data = url_encode(value);
  if (key.length() < name.length() || data.length() < value.length() ||
      !payment_transport::within(body->length(), key.length() + data.length() +
                                 (body->isEmpty() ? 1 : 2), limit)) return false;
  return (body->isEmpty() || body->concat('&')) && body->concat(key) &&
         body->concat('=') && body->concat(data);
}

String build_form_body(const String &html, const String &override_name = "",
                       const String &override_value = "") {
  String body;
  int cursor = 0;
  while (true) {
    const int start = html.indexOf("<input", cursor);
    if (start < 0) break;
    const int end = html.indexOf('>', start);
    if (end < 0) return {};
    const String tag = html.substring(start, end + 1);
    String type = html_attribute(tag, "type");
    type.toLowerCase();
    const String name = html_attribute(tag, "name");
    const String value = html_attribute(tag, "value");
    if (!name.isEmpty() && name != override_name && type != "submit" &&
        type != "button" && type != "file" && type != "radio" &&
        type != "checkbox" && type != "image" && type != "reset") {
      if (!append_form_field(&body, name, value)) return {};
    }
    cursor = end + 1;
  }
  if (!override_name.isEmpty() &&
      !append_form_field(&body, override_name, override_value)) return {};
  return body;
}

namespace net = payment_transport;
time_t parse_http_date(const String &date);

String url_without_fragment(String value) {
  const int hash = value.indexOf('#');
  if (hash >= 0) value.remove(hash);
  return value;
}

bool payment_origin(const String &url, net::Origin &out) {
  return net::parse(url.c_str(), url.length(), out);
}

String absolute_url(const String &base, const String &location) {
  net::Origin source;
  if (!payment_origin(base, source) || location.length() > net::kUrlLimit)
    return {};
  String target = url_without_fragment(location);
  if (target.isEmpty()) return {};
  if (target.startsWith("//"))
    return String(source.secure ? "https:" : "http:") + target;
  const int colon = target.indexOf(':');
  if (colon >= 0 && size_t(colon) < strcspn(target.c_str(), "/?"))
    return target;  // Only a validated HTTP(S) URL can ever reach a socket.
  const String origin = base.substring(0, source.authority_end);
  if (target.startsWith("/")) return origin + target;
  String path = base.substring(source.authority_end);
  const int query = path.indexOf('?');
  if (query >= 0) path.remove(query);
  if (path.isEmpty()) path = "/";
  if (target.startsWith("?")) return origin + path + target;
  path.remove(path.lastIndexOf('/') + 1);
  while (target.startsWith("./") || target.startsWith("../")) {
    if (target.startsWith("../") && path.length() > 1) {
      path.remove(path.length() - 1);
      path.remove(path.lastIndexOf('/') + 1);
    }
    target.remove(0, target.indexOf('/') + 1);
  }
  return origin + path + target;
}

String payment_path(const String &url, const net::Origin &origin) {
  const int query = url.indexOf('?', origin.authority_end);
  String path = url.substring(origin.authority_end,
                              query < 0 ? url.length() : query);
  return path.isEmpty() ? String("/") : path;
}

bool payment_status_origin(const String &url, const String &referer) {
  net::Origin from, to;
  const String base = url_without_fragment(referer);
  const String resolved = absolute_url(base, url);
  return payment_origin(base, from) && payment_origin(resolved, to) &&
         net::valid_hop(from, to);
}

bool cookie_is_expired(const Cookie &cookie) {
  const time_t now = time(nullptr);
  if (cookie.max_age.valid) {
    return cookie.max_age.duration <= 0 ||
           difftime(now, cookie.date) >= cookie.max_age.duration;
  }
  return cookie.expires.valid && cookie.expires.date <= now;
}

bool store_payment_cookie(CookieJar &jar, const net::Origin &origin,
                          const String &path, const String &line) {
  // Keep host-only cookies host-only. Arduino 2.0.17's CookieJar infers a
  // parent domain and can drop a second JSESSIONID on a different path.
  if (line.length() > net::kCookieLimit) return false;
  int end = line.indexOf(';');
  if (end < 0) end = line.length();
  const int equal = line.indexOf('=');
  if (equal <= 0 || equal >= end) return true;
  Cookie cookie{};
  cookie.name = line.substring(0, equal);
  cookie.name.trim();
  if (cookie.name.isEmpty() || strpbrk(cookie.name.c_str(), " ,;=\t")) return true;
  cookie.value = line.substring(equal + 1, end);
  cookie.host = origin.host;
  cookie.date = time(nullptr);
  const int last = path.lastIndexOf('/');
  cookie.path = last > 0 ? path.substring(0, last) : String("/");
  while (end < int(line.length())) {
    const int start = end + 1;
    end = line.indexOf(';', start);
    if (end < 0) end = line.length();
    const String attr = line.substring(start, end);
    const int pos = attr.indexOf('=');
    String key = pos < 0 ? attr : attr.substring(0, pos);
    String value = pos < 0 ? String() : attr.substring(pos + 1);
    key.trim();
    key.toLowerCase();
    value.trim();
    if (key == "secure") {
      if (!origin.secure) return true;
      cookie.secure = true;
    } else if (key == "domain") {
      value.toLowerCase();
      if (value.startsWith(".")) value.remove(0, 1);
      if (!net::domain_matches(origin.host, value.c_str())) return true;
      // Narrow WHU-wide cookies to the gateway. Never forward them to the API.
      if (origin.site != net::Site::Gateway) {
        if (net::site_for(value.c_str()) != origin.site) return true;
        cookie.domain = value;
      }
    } else if (key == "path" && value.startsWith("/")) {
      cookie.path = value;
    } else if (key == "max-age" && !value.isEmpty()) {
      char *tail = nullptr;
      const long age = strtol(value.c_str(), &tail, 10);
      if (tail && !*tail) {
        cookie.max_age.valid = true;
        cookie.max_age.duration = age;
      }
    } else if (key == "expires") {
      value.replace("-", " ");
      cookie.expires.date = parse_http_date(value);
      cookie.expires.valid = cookie.expires.date != 0 ||
                             value.indexOf("1970") >= 0;
    }
  }
  if (cookie.name.startsWith("__Secure-") && !cookie.secure) return true;
  if (cookie.name.startsWith("__Host-") &&
      (!cookie.secure || cookie.path != "/" || !cookie.domain.isEmpty()))
    return true;
  const String &domain = cookie.domain.isEmpty() ? cookie.host : cookie.domain;
  for (auto it = jar.begin(); it != jar.end();) {
    if (cookie_is_expired(*it)) {
      it = jar.erase(it);
      continue;
    }
    if (it->name == cookie.name && it->path == cookie.path &&
        (it->domain.isEmpty() ? it->host : it->domain) == domain) {
      if (it->secure && !origin.secure) return true;
      it = jar.erase(it);
    } else {
      ++it;
    }
  }
  if (cookie_is_expired(cookie)) return true;
  if (jar.size() >= net::kJarLimit) return false;
  auto at = jar.begin();
  while (at != jar.end() && at->path.length() >= cookie.path.length()) ++at;
  jar.insert(at, std::move(cookie));  // More specific paths go first.
  return true;
}

String cookie_header_for_url(const CookieJar &cookies, const String &url,
                             size_t *sent_count = nullptr, bool *ok = nullptr) {
  if (ok) *ok = false;
  if (sent_count) *sent_count = 0;
  net::Origin origin;
  if (!payment_origin(url, origin)) return {};
  const String path = payment_path(url, origin);
  String result;
  for (const Cookie &c : cookies) {
    if (cookie_is_expired(c) ||
        !net::cookie_applies(origin, c.host.c_str(), c.domain.c_str(),
                             path.c_str(), c.path.c_str(), c.secure)) continue;
    if (!net::within(result.length(), c.name.length() + c.value.length() + 3,
                     net::kCookieHeaderLimit) ||
        (!result.isEmpty() && !result.concat("; ")) ||
        !result.concat(c.name) || !result.concat('=') || !result.concat(c.value))
      return {};
    if (sent_count) ++*sent_count;
  }
  if (ok) *ok = true;
  return result;
}

// ESP-IDF 4.4's HTTP client dispatches partial header values at a network
// buffer boundary. Feed its underlying HTTP parser directly so Set-Cookie
// and Location can arrive split over any number of TLS records.
struct PaymentReply {
  const net::Origin &origin;
  const String &path;
  CookieJar *cookies;
  String &body;
  const size_t limit;
  String name, value, location;
  size_t header_bytes = 0;
  bool in_value = false, headers_done = false, done = false;
  int status = 0;

  PaymentReply(const net::Origin &origin, const String &path, CookieJar *jar,
               String &body, size_t limit)
      : origin(origin), path(path), cookies(jar), body(body), limit(limit) {}

  bool finish_header() {
    if (headers_done) return true;  // Ignore trailers.
    value.trim();
    if (!net::safe_text(value.c_str(), value.length(), net::kUrlLimit)) return false;
    if (name.equalsIgnoreCase("Set-Cookie") && cookies) {
      if (!store_payment_cookie(*cookies, origin, path, value)) return false;
    } else if (name.equalsIgnoreCase("Location")) {
      if (!location.isEmpty() || value.isEmpty()) return false;
      location = std::move(value);
    } else if (name.equalsIgnoreCase("Content-Encoding") && limit &&
               !value.equalsIgnoreCase("identity")) {
      return false;
    }
    name.clear();
    value.clear();
    in_value = false;
    return true;
  }

  static PaymentReply &get(http_parser *p) {
    return *static_cast<PaymentReply *>(p->data);
  }

  bool append_header(bool field, const char *data, size_t size) {
    if (!net::within(header_bytes, size, net::kHeaderLimit) ||
        memchr(data, 0, size)) return false;
    header_bytes += size;
    if (headers_done) return true;
    if (field && in_value && !finish_header()) return false;
    in_value = !field;
    String &dest = field ? name : value;
    return net::within(dest.length(), size, field ? 128 : net::kUrlLimit) &&
           dest.concat(data, size);
  }

  static int headers(http_parser *p) {
    auto &r = get(p);
    if (!r.finish_header() || r.headers_done) return -1;
    r.headers_done = true;
    r.status = p->status_code;
    if (!r.limit || r.status < 200 || r.status >= 300) {
      // The channel selector alone exceeds 100 KiB. Only its cookies matter.
      r.done = true;
      http_parser_pause(p, 1);
    } else if (p->content_length != UINT64_MAX &&
               (p->content_length > r.limit ||
                !r.body.reserve(static_cast<size_t>(p->content_length)))) {
      return -1;
    }
    return 0;
  }

  static int data(http_parser *p, const char *data, size_t n) {
    auto &r = get(p);
    return net::within(r.body.length(), n, r.limit) && !memchr(data, 0, n) &&
           r.body.concat(data, n) ? 0 : -1;
  }
};

struct PaymentConnection {
  esp_tls_t *socket = esp_tls_init();
  const uint32_t started = millis();
  ~PaymentConnection() {
    if (socket) esp_tls_conn_destroy(socket);
  }

  bool active() const {
    return millis() - started < 30000 && WiFi.status() == WL_CONNECTED;
  }

  bool send(const String &data) {
    size_t sent = 0;
    while (sent < data.length() && active()) {
      size_t n = data.length() - sent;
      if (n > 4096) n = 4096;
      const int written = esp_tls_conn_write(socket, data.c_str() + sent, n);
      if (written <= 0) return false;
      sent += written;
    }
    return sent == data.length();
  }

  bool receive(PaymentReply &reply) {
    http_parser parser{};
    http_parser_init(&parser, HTTP_RESPONSE);
    parser.data = &reply;
    http_parser_settings callbacks{};
    callbacks.on_header_field = [](http_parser *p, const char *s, size_t n) {
      return PaymentReply::get(p).append_header(true, s, n) ? 0 : -1;
    };
    callbacks.on_header_value = [](http_parser *p, const char *s, size_t n) {
      return PaymentReply::get(p).append_header(false, s, n) ? 0 : -1;
    };
    callbacks.on_headers_complete = PaymentReply::headers;
    callbacks.on_body = PaymentReply::data;
    callbacks.on_message_complete = [](http_parser *p) {
      PaymentReply::get(p).done = true;
      http_parser_pause(p, 1);
      return 0;
    };
    // WString::concat(ptr, length) also reads the byte following the slice.
    char buffer[1025];
    while (active()) {
      const int n = esp_tls_conn_read(socket, buffer, sizeof(buffer) - 1);
      if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
        delay(5);
        continue;
      }
      if (n < 0) return false;
      buffer[n] = 0;
      http_parser_execute(&parser, &callbacks, buffer, n);
      if (reply.done) return reply.headers_done;
      if (!n || HTTP_PARSER_ERRNO(&parser) != HPE_OK || parser.upgrade)
        return false;
    }
    return false;
  }
};

bool http_request(const String &url, const char *method, const String &body,
                  const String &content_type, const String &token,
                  String *payload, String *final_url, String *error,
                  CookieJar *cookies = nullptr, bool follow_redirects = true,
                  bool read_response_body = true, const String &referer = "",
                  bool ajax = false, int *status_code = nullptr,
                  bool desktop = false, unsigned max_hops = net::kRedirectLimit) {
  payload->clear();
  final_url->clear();
  if (status_code) *status_code = 0;
  bool post = !strcmp(method, "POST");
  const bool order = !token.isEmpty();
  if ((!post && strcmp(method, "GET")) || body.length() > net::kPostLimit ||
      (post && !ajax && body.isEmpty()) ||
      !net::safe_text(token.c_str(), token.length(), net::kCookieLimit) ||
      !net::safe_text(content_type.c_str(), content_type.length(), 128)) {
    *error = "unsafe or incomplete payment request";
    return false;
  }
  String current = url_without_fragment(url);
  String previous = url_without_fragment(referer);
  if (ajax) current = absolute_url(previous, current);
  const uint32_t started = millis();
  for (unsigned hop = 0; hop <= max_hops && hop <= net::kRedirectLimit; ++hop) {
    net::Origin target, source;
    if (!payment_origin(current, target) ||
        (order && (!post || current != url || !current.startsWith(String(kApiBase) +
            "/v3/XINTFLg/SetPowerByStudentID_XL3?"))) ||
        (!read_response_body && target.site != net::Site::Gateway) ||
        (!order && (target.site == net::Site::School ||
          (previous.isEmpty() && target.site != net::Site::Gateway))) ||
        (!previous.isEmpty() && (!payment_origin(previous, source) ||
          !net::valid_hop(source, target)))) {
      *error = "untrusted payment address";
      return false;
    }
    if (WiFi.status() != WL_CONNECTED || millis() - started >= 60000) {
      *error = "payment connection unavailable or timed out";
      return false;
    }
    const String path = payment_path(current, target);
    const size_t limit = !read_response_body ? 0 :
                         (order || ajax ? net::kJsonLimit : net::kPageLimit);
    PaymentReply reply(target, path, cookies, *payload, limit);
    {
      String request;
      bool ok = request.reserve(512 + current.length()) &&
                request.concat(post ? "POST " : "GET ");
      if (current[target.authority_end] != '/') ok &= request.concat('/');
      ok &= request.concat(current.c_str() + target.authority_end);
      ok &= request.concat(" HTTP/1.1\r\nHost: ");
      ok &= request.concat(target.host);
      ok &= request.concat("\r\nConnection: close\r\nAccept-Encoding: identity\r\n");
      auto header = [&](const char *name, const String &value) {
        return !value.isEmpty() && request.concat(name) &&
               request.concat(": ") && request.concat(value) &&
               request.concat("\r\n");
      };
      ok &= header("User-Agent", desktop ?
          "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
          "Chrome/124.0 Safari/537.36" : "Mozilla/5.0 ESP32-4848S040");
      if (ajax) {
        ok &= header("Accept", "application/json, text/javascript, */*; q=0.01");
        ok &= header("X-Requested-With", "XMLHttpRequest");
      } else if (desktop) {
        ok &= header("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
      }
      if (cookies && !order) {
        bool valid = false;
        String value = cookie_header_for_url(*cookies, current, nullptr, &valid);
        ok &= valid;
        if (!value.isEmpty()) ok &= header("Cookie", value);
      }
      // Only same-origin requests may see the cashier path and order query.
      if (!previous.isEmpty()) {
        if (target.same_origin(source)) ok &= header("Referer", previous);
        else ok &= header("Referer", previous.substring(0, source.authority_end) + "/");
      }
      if (order) {
        ok &= request.concat("Authorization: Bearer ") &&
              request.concat(token) && request.concat("\r\n");
      }
      if (post) {
        ok &= header("Content-Type", content_type);
        ok &= header("Content-Length", String(body.length()));
      }
      if (!ok || !request.concat("\r\n") || request.length() > net::kHeaderLimit) {
        *error = "payment request headers too large";
        return false;
      }

      esp_tls_cfg_t config{};
      config.timeout_ms = desktop ? 15000 : 10000;
      config.is_plain_tcp = !target.secure;
      if (target.secure) config.crt_bundle_attach = esp_crt_bundle_attach;
      PaymentConnection conn;
      if (!conn.socket || esp_tls_conn_new_sync(target.host, strlen(target.host),
              target.secure ? 443 : 80, &config, conn.socket) != 1) {
        *error = target.secure ? "payment TLS connection failed"
                               : "payment connection failed";
        return false;
      }
      if (!conn.send(request) || (post && !conn.send(body))) {
        *error = "payment send incomplete";
        return false;
      }
      if (!conn.receive(reply)) {
        payload->clear();
        *error = "incomplete, invalid or oversized payment response";
        return false;
      }
    }  // Release socket and TLS allocations before any redirect or HTML parsing.
    if (status_code) *status_code = reply.status;
    if (reply.status >= 200 && reply.status < 300 && reply.status != 206) {
      *final_url = order ? String(kApiBase) : current;
      return !final_url->isEmpty();
    }
    if (reply.status < 300 || reply.status >= 400) {
      *error = "payment HTTP " + String(reply.status);
      return false;
    }
    if (!follow_redirects || !net::redirect_to_get(reply.status, post, order) ||
        reply.location.isEmpty()) {
      *error = "payment redirect refused";
      return false;
    }
    String next = absolute_url(current, html_decode(reply.location));
    if (next.isEmpty() || next == current) {
      *error = "invalid payment redirect";
      return false;
    }
    previous = std::move(current);
    current = std::move(next);
    post = false;
  }
  *error = "too many payment gateway redirects";
  return false;
}

bool http_request_manual_redirects(
    const String &initial_url, const char *initial_method,
    const String &initial_body, const String &content_type, String *payload,
    String *final_url, String *error, CookieJar *cookies,
    const String &referer = "", uint8_t max_hops = net::kRedirectLimit) {
  return http_request(initial_url, initial_method, initial_body, content_type,
                      "", payload, final_url, error, cookies, true, true,
                      referer, false, nullptr, true, max_hops);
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

double read_number(cJSON *object, const char *name, double fallback = NAN) {
  cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
  if (cJSON_IsNumber(item) && isfinite(item->valuedouble) &&
      fabs(item->valuedouble) <= FLT_MAX) return item->valuedouble;
  return cJSON_IsString(item)
             ? electricity_read::decimal(item->valuestring, fallback)
             : fallback;
}

bool read_online() {
  return WiFi.status() == WL_CONNECTED && uint32_t(WiFi.localIP()) != 0;
}

struct ReadContext {
  ElectricityError reason = ElectricityError::kOther;
  electricity_read::RetryBudget budget{millis()};
  bool reused = false;
  bool optional = false;
  bool statistics = false;
  bool (*cancelled)() = nullptr;
};

// Arduino-ESP32 2.0.17's writeToStreamDataBlock() polls connected() and
// available() indefinitely if a peer stalls after the headers. Bound that
// loop while keeping HTTPClient's handling of chunked and fixed responses.
class ReadSocket final : public WiFiClient {
 public:
  void start_body(uint32_t timeout_ms, bool (*cancelled)() = nullptr) {
    started_ = millis();
    timeout_ = timeout_ms;
    cancelled_ = cancelled;
  }
  bool expired() const {
    return timeout_ && (millis() - started_ >= timeout_ ||
                        WiFi.status() != WL_CONNECTED ||
                        (cancelled_ && cancelled_()));
  }
  int available() override { return expired() ? 0 : WiFiClient::available(); }
  uint8_t connected() override { return expired() ? 0 : WiFiClient::connected(); }

 private:
  uint32_t started_ = 0;
  uint32_t timeout_ = 0;
  bool (*cancelled_)() = nullptr;
};

class ReadBody final : public StreamString {
 public:
  explicit ReadBody(size_t limit) : limit_(limit) {}
  using StreamString::write;
  size_t write(const uint8_t *buffer, size_t size) override {
    if (size > limit_ - length() ||
        memchr(buffer, 0, size)) return 0;
    return StreamString::write(buffer, size);
  }

 private:
  const size_t limit_;
};

bool read_body(HTTPClient &http, ReadSocket &socket, String *body,
               ReadContext *read) {
  const int length = http.getSize();
  const size_t limit = read->statistics ? 64UL * 1024 : electricity_read::kMaxBodyBytes;
  ReadBody buffer(limit);
  if (length > static_cast<int>(limit) ||
      (length > 0 && !buffer.reserve(length + 1))) {
    read->reason = ElectricityError::kOther;
    return false;
  }
  if (!read->statistics) socket.start_body(read->optional ? 2500 : 7500);
  const int bytes = http.writeToStream(&buffer);
  if (socket.expired() || bytes <= 0 || size_t(bytes) != buffer.length() ||
      (length >= 0 && length != bytes)) {
    read->reason = ElectricityError::kNetwork;
    return false;
  }
  *body = std::move(static_cast<String &>(buffer));
  return true;
}

// The payment path passes no ReadContext. In particular, this low-level
// transport never repeats payments, order creation or verification requests.
bool api_get(const String &path, const String &query, const String &token,
             cJSON **root_out, cJSON **data_out, String *error,
             ReadContext *read = nullptr) {
  ReadSocket socket;  // HTTPClient borrows this socket for plain HTTP.
  HTTPClient http;
  String url = String(kApiBase) + path;
  if (!query.isEmpty()) url += "?" + query;
  if (read) read->reason = ElectricityError::kOther;
  http.setConnectTimeout(read ? (read->optional ? 2000 : 4500) : 8000);
  http.setTimeout(read ? (read->optional ? 2500 : 7500) : 12000);
  http.useHTTP10(true);
  if (!http.begin(socket, url)) {
    *error = "HTTP initialization failed";
    return false;
  }
  if (!token.isEmpty()) {
    http.addHeader("Authorization", "Bearer " + token);
  }
  // Also bound a slow header or trickling body on optional statistics. Normal
  // balance, location and payment calls keep their existing timeout policy.
  if (read && read->statistics) {
    if (read->cancelled && read->cancelled()) return false;
    socket.start_body(7000, read->cancelled);
  }
  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    http.end();
    if (read) read->reason = electricity_read::http_error(status);
    *error = "HTTP " + String(status) + " at " + path;
    return false;
  }
  String payload;
  // Bound the GETs used by payment preparation and history checks as well.
  // A local context provides only diagnostics and never adds a retry.
  ReadContext diagnostics;
  if (!read_body(http, socket, &payload, read ? read : &diagnostics)) {
    http.end();
    *error = "incomplete response at " + path;
    return false;
  }
  http.end();
  if (read && read->cancelled && read->cancelled()) return false;
  cJSON *root = cJSON_ParseWithOpts(payload.c_str(), nullptr, true);
  if (read && read->cancelled && read->cancelled()) {
    cJSON_Delete(root);
    return false;
  }
  if (root == nullptr) {
    if (read) read->reason = ElectricityError::kInvalidData;
    *error = "invalid JSON at " + path;
    return false;
  }
  const double code = read_number(root, "Code");
  if (code != 0) {
    if (read) {
      read->reason = !isfinite(code) ? ElectricityError::kInvalidData
                     : code == 429 ? ElectricityError::kRateLimited
                     : code == 401 || code == 403 || token.isEmpty()
                         ? ElectricityError::kAuthentication
                         : ElectricityError::kOther;
    }
    *error = code == 429 ? String("API 429") : "API Code error at " + path;
    cJSON_Delete(root);
    return false;
  }
  cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "Data");
  const double result = read_number(data, "Result");
  if (!cJSON_IsObject(data) || result != 0) {
    if (read) {
      String message = json_text(data, "Msg");
      message.toLowerCase();
      const bool auth = token.isEmpty() || result == 401 || result == 403 ||
                        message.indexOf("token") >= 0 ||
                        message.indexOf("登录") >= 0 ||
                        message.indexOf("令牌") >= 0;
      read->reason = !isfinite(result) ? ElectricityError::kInvalidData
                     : result == 429 ? ElectricityError::kRateLimited
                     : auth ? ElectricityError::kAuthentication
                            : ElectricityError::kOther;
    }
    *error = result == 429 ? String("API 429") : "business error at " + path;
    cJSON_Delete(root);
    return false;
  }
  if (read) read->reason = ElectricityError::kNone;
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

time_t fetch_server_time(bool quick) {
  HTTPClient http;
  const char *headers[] = {"Date"};
  http.collectHeaders(headers, 1);
  http.setConnectTimeout(quick ? 3500 : 8000);
  http.setTimeout(quick ? 3500 : 8000);
  if (!http.begin(String(kApiBase) + "/v3/XINTF/GetAreaInfo")) return 0;
  http.GET();
  const String date = http.header("Date");
  http.end();
  return parse_http_date(date);
}

bool ensure_clock(String *error, bool quick = false) {
  time_t now = time(nullptr);
  if (now > 1700000000) return true;
  configTime(0, 0, "ntp.aliyun.com", "ntp1.aliyun.com", "pool.ntp.org");
  const uint32_t started = millis();
  while (millis() - started < (quick ? 1500UL : 8000UL)) {
    now = time(nullptr);
    if (now > 1700000000) return true;
    delay(250);
  }
  now = fetch_server_time(quick);
  if (time(nullptr) > 1700000000) return true;  // SNTP won the race.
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

bool login(String *token, String *error, ReadContext *read = nullptr) {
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
                error, read)) {
      *token = json_text(data, "access_Jwt");
      cJSON_Delete(root);
      if (token->isEmpty()) {
        if (read) read->reason = ElectricityError::kInvalidData;
        *error = "login response has no JWT";
        return false;
      }
      return true;
    }
    // Read-only operations have a shared retry budget in read_get().
    if (read || error->indexOf("HTTP 429") < 0 || attempt == 2) return false;
    const uint32_t backoff_ms = 2500UL * (attempt + 1);
    vTaskDelay(pdMS_TO_TICKS(backoff_ms));
  }
  return false;
}

bool prepare_read(ReadContext *read, String *error) {
  if (kAccountId[0] == '\0' || kPasswordMd5[0] == '\0') {
    read->reason = ElectricityError::kUnconfigured;
    *error = "electricity API credentials are not configured";
    return false;
  }
  read->reason = ElectricityError::kNetwork;
  if (!read_online()) {
    *error = "WiFi is not connected";
    return false;
  }
  if (!ensure_clock(error, true)) return false;
  read->reused = !read_session.token.isEmpty() &&
                 electricity_read::session_valid(
                     millis(), read_session.issued, uint32_t(WiFi.localIP()),
                     read_session.ip);
  if (!read->reused) read_session.token = "";
  read->reason = ElectricityError::kOther;
  return true;
}

bool read_get(const String &path, const String &query, cJSON **root,
              cJSON **data, String *error, ReadContext *read) {
  using electricity_read::Action;
  while (read_online()) {
    if (read_session.ip != uint32_t(WiFi.localIP())) {
      read_session.token = "";
      read->reused = false;
    }
    if (read_session.token.isEmpty()) {
      if (read->optional) return false;
      read->reason = ElectricityError::kOther;
      if (login(&read_session.token, error, read)) {
        read_session.issued = millis();
        read_session.ip = uint32_t(WiFi.localIP());
      }
    }
    if (!read_session.token.isEmpty() &&
        api_get(path, query, read_session.token, root, data, error, read)) {
      return true;
    }
    if (read->reason == ElectricityError::kAuthentication) {
      read_session.token = "";
    }
    if (read->optional) return false;
    const Action action = read->budget.next(read->reason, read->reused,
                                            read_online(), millis());
    if (action == Action::kStop) return false;
    if (action == Action::kRenew) {
      read->reused = false;
    } else {
      vTaskDelay(pdMS_TO_TICKS(action == Action::kBackoff ? 2500 : 450));
    }
  }
  *error = "WiFi is not connected";
  read->reason = ElectricityError::kNetwork;
  return false;
}

bool query_locations(const LocationRequest &request,
                     ElectricityLocationResult *output, String *error,
                     ReadContext *read) {
  if (!prepare_read(read, error)) return false;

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
  if (!read_get(path, query, &root, &data, error, read)) return false;
  read->reason = ElectricityError::kInvalidData;
  cJSON *items = cJSON_GetObjectItemCaseSensitive(data, array_name);
  if (!cJSON_IsArray(items)) {
    *error = "location response has no option list";
    cJSON_Delete(root);
    return false;
  }

  output->level = request.level;
  output->count = 0;
  const int response_count = cJSON_GetArraySize(items);
  if (response_count <= 0 || response_count > electricity_read::kMaxOptions) {
    *error = "location list outside size bounds";
    cJSON_Delete(root);
    return false;
  }
  output->items = allocate_location_items(
      static_cast<size_t>(response_count));
  if (output->items == nullptr) {
    read->reason = ElectricityError::kOther;
    *error = "not enough memory for location options";
    cJSON_Delete(root);
    return false;
  }
  cJSON *entry = nullptr;
  cJSON_ArrayForEach(entry, items) {
    if (!cJSON_IsObject(entry)) continue;
    // The official student-room page only exposes areas whose showindex is 0.
    if (request.level == ElectricityLocationLevel::kAreas &&
        read_number(entry, "showindex", 0) != 0) {
      continue;
    }
    const String id = json_text(entry, id_name);
    const String label = json_text(entry, label_name);
    ElectricityLocationItem &item = output->items[output->count];
    if (!electricity_read::option_fits(id.c_str(), sizeof(item.id)) ||
        !electricity_read::option_fits(label.c_str(), sizeof(item.label))) {
      continue;
    }
    if (request.level == ElectricityLocationLevel::kBuildings) {
      const double first = read_number(entry, "ArchitectureBegin", 1);
      const double count = read_number(entry, "ArchitectureStorys", 0);
      if (first < INT16_MIN || first > INT16_MAX || trunc(first) != first ||
          count < 0 || count > INT16_MAX || trunc(count) != count ||
          first + count + 1 > INT16_MAX) continue;
      item.floor_begin = static_cast<int16_t>(first);
      item.floor_count = static_cast<int16_t>(count);
    }
    strlcpy(item.id, id.c_str(), sizeof(item.id));
    strlcpy(item.label, label.c_str(), sizeof(item.label));
    ++output->count;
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
  cJSON *selected = nullptr;
  cJSON *meter = nullptr;
  cJSON_ArrayForEach(meter, meter_list) {
    const String state = json_text(meter, "state");
    // Some school responses omit state and put the billing method in
    // conType. meterType then carries the only electricity designation.
    const String type = json_text(meter, "meterType");
    const String usage = json_text(meter, "conType");
    if (type.indexOf("水") >= 0 || usage.indexOf("水") >= 0 ||
        state.indexOf("水表") >= 0) continue;
    if (type.indexOf("电") < 0 && usage.indexOf("电") < 0 &&
        state.indexOf("电表") < 0) continue;
    // No meter selector exists. Never guess between two different meters
    // or use the first entry when a room exposes only non-electric meters.
    if (selected) return nullptr;
    selected = meter;
  }
  return selected;
}

bool get_room_meter(const String &room_id, const String &token,
                    cJSON **root, cJSON **data, String *meter_id,
                    String *style, String *error, ReadContext *read = nullptr) {
  const String path = "/v3/XINTF/GetRoomMeterInfo";
  const String query = "RoomID=" + url_encode(room_id);
  const bool ok = read ? read_get(path, query, root, data, error, read)
                       : api_get(path, query, token, root, data, error);
  if (!ok) return false;
  cJSON *meter = select_electric_meter(*data);
  *meter_id = cJSON_IsObject(meter) ? json_text(meter, "meterId") : "";
  if (style != nullptr) {
    // The school explicitly returns -1 on some electricity meters. Never
    // manufacture that value from a missing or malformed field.
    *style = "";
    const auto *field = cJSON_GetObjectItemCaseSensitive(meter, "style");
    if (cJSON_IsNumber(field)) {
      const double n = field->valuedouble;
      if (n >= -1 && n <= INT32_MAX && n == trunc(n))
        *style = String(static_cast<int>(n));
    } else if (cJSON_IsString(field) && field->valuestring) {
      const char *p = field->valuestring;
      if (!strcmp(p, "-1")) {
        *style = "-1";
      } else if (*p) {
        int64_t n = 0;
        while (*p >= '0' && *p <= '9' && n <= INT32_MAX)
          n = n * 10 + (*p++ - '0');
        if (!*p && n <= INT32_MAX) *style = String(static_cast<int>(n));
      }
    }
  }
  if (meter_id->isEmpty()) {
    if (read) read->reason = ElectricityError::kMeterUnresolved;
    *error = "room has no unique electricity meter";
    cJSON_Delete(*root);
    *root = nullptr;
    *data = nullptr;
    return false;
  }
  return true;
}

bool query_electricity(const String &room_id, ElectricityData *output,
                       String *error, ReadContext *read) {
  if (!prepare_read(read, error)) return false;

  cJSON *root = nullptr;
  cJSON *data = nullptr;
  String meter_id;
  if (!get_room_meter(room_id, "", &root, &data, &meter_id, nullptr,
                      error, read)) {
    return false;
  }
  cJSON *room_info = cJSON_GetObjectItemCaseSensitive(data, "roomInfo");
  const bool room_matches =
      usage::in_scope(data, room_id.c_str(), meter_id.c_str()) &&
      (!cJSON_IsObject(room_info) ||
       usage::in_scope(room_info, room_id.c_str(), meter_id.c_str()));
  output->arrears_yuan = read_number(room_info, "SumOtherFee");
  cJSON_Delete(root);

  if (!read_get("/v3/XINTF/GetReserve", "MeterID=" + url_encode(meter_id),
                &root, &data, error, read)) {
    return false;
  }
  output->balance_yuan = read_number(data, "remainPower");
  const bool meter_matches = usage::in_scope(data, room_id.c_str(), meter_id.c_str());
  String last_read = json_text(data, "readTime");
  if (last_read.isEmpty()) last_read = json_text(data, "LastQueryDate");
  strlcpy(output->last_read, last_read.c_str(), sizeof(output->last_read));
  cJSON_Delete(root);
  if (!isfinite(output->balance_yuan)) {
    read->reason = ElectricityError::kInvalidBalance;
    *error = "invalid balance in GetReserve";
    return false;
  }
  if (room_matches && meter_matches) remember_usage_source(room_id, meter_id);
  else latest_usage.room[0] = 0;

  // The balance is authoritative now. A missing or slow historical value
  // must neither discard it nor turn a missing day into a displayed zero.
  const time_t now = time(nullptr);
  const String fetched = local_datetime(now);
  strlcpy(output->fetched_at, fetched.c_str(), sizeof(output->fetched_at));
  output->yesterday_kwh = NAN;
  if (millis() - read->budget.started >= electricity_read::kRetryWindowMs) {
    return true;
  }
  const String yesterday = local_date(now - 86400);
  const String day_query = "MeterID=" + url_encode(meter_id) +
                           "&startDate=" + yesterday + "&endDate=" +
                           yesterday;
  read->optional = true;
  if (!read_get("/v3/XINTF/GetMeterDayValue", day_query, &root, &data,
                error, read)) return true;
  cJSON *day_values = cJSON_GetObjectItemCaseSensitive(data, "DayValues");
  cJSON *day_entry = cJSON_IsArray(day_values)
                         ? cJSON_GetArrayItem(day_values, 0)
                         : nullptr;
  output->yesterday_kwh = read_number(day_entry, "dayValue");
  cJSON_Delete(root);
  return true;
}

// One bounded request per data set. The card and history page use the same
// query, including older transactions even when there are recent payments.
ElectricityError query_usage(const UsageSnapshot &source, int64_t now,
                             UsageResult *out, bool (*cancelled)() = nullptr) {
  using Error = ElectricityError;
  const int32_t today = usage::beijing_day(now);
  if (today < 0) return Error::kInvalidData;
  const bool history = out->history;
  const int days = history ? usage::kLookbackDays : usage::kDays;
  const int32_t end = history ? today : today - 1;
  const int32_t start = end - days + 1;
  if (cancelled && cancelled()) return Error::kOther;
  if (!read_online() || source.ip != uint32_t(WiFi.localIP()))
    return Error::kNetwork;
  char first[11], last[11];
  usage::date_text(start, first);
  usage::date_text(end, last);
  String query;
  if (!query.reserve(384)) return Error::kOther;
  if (history) {
    query += "RoomID=";
    query += url_encode(source.room);
    query += "&StudentId=&";
  }
  query += "MeterID=";
  query += url_encode(source.meter);
  query += history ? "&startdate=" : "&startDate=";
  query += first;
  query += history ? "&enddate=" : "&endDate=";
  query += last;
  ReadContext read;
  read.optional = true;
  read.statistics = true;
  read.cancelled = cancelled;
  String error;
  const char *path = history ? "/v3/XINTF/GetRoomOrderHistory"
                             : "/v3/XINTF/GetMeterDayValue";
  cJSON *root = nullptr, *data = nullptr;
  if (!api_get(path, query, source.token, &root, &data, &error, &read))
    return read.reason;
  const bool ok = history
      ? usage::parse_history(data, end, source.room, source.meter, &out->orders, days)
      : usage::parse_series(data, end, &out->series, source.room, source.meter);
  cJSON_Delete(root);
  return ok ? Error::kNone : Error::kInvalidData;
}

bool payment_details_match(const PaymentSession &session,
                           const String &payload, String *error) {
  payment_guard::OrderFields fields;
  if (!fields.scan(payload.c_str()) ||
      !fields.matches(session.order_id.c_str(), session.amount_cents, false)) {
    *error = "gateway order or amount mismatch";
    return false;
  }
  return true;
}

uint32_t payment_value(cJSON *object, const char *key) {
  const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
  if (cJSON_IsNumber(item)) return payment_guard::numeric_cents(item->valuedouble);
  return cJSON_IsString(item) ? payment_guard::amount_cents(item->valuestring) : 0;
}

bool matching_field(cJSON *object, const char *key, const String &expected) {
  const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
  return !item || (cJSON_IsString(item) && item->valuestring &&
                   expected == item->valuestring);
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
  status.channel_confirmed = session.channel_confirmed ||
                             state == ElectricityPaymentState::kCredited;
  status.generation = session.generation;
  strlcpy(status.room_id, session.room_id.c_str(), sizeof(status.room_id));
  status.method = session.method;
  status.amount_cents = session.amount_cents;
  status.created_at = session.created_at;
  strlcpy(status.order_id, session.order_id.c_str(), sizeof(status.order_id));
  strlcpy(status.message, message.c_str(), sizeof(status.message));
  xQueueOverwrite(payment_status_queue, &status);
}

bool request_payment_qr(const PaymentRequest &request, PaymentSession *session,
                        String *error, PaymentIssue *issue) {
  *issue = PaymentIssue::kNetwork;
  if (!read_online()) {
    *error = "WiFi is not connected";
    return false;
  }
  *issue = PaymentIssue::kParameters;
  if (!payment_guard::valid_amount(request.amount_cents) ||
      !payment_guard::valid_method(request.method) ||
      !payment_guard::current(request.generation, payment_generation,
                              request.room_id, selected_room_id)) {
    *error = "invalid or cancelled payment request";
    return false;
  }
  *issue = PaymentIssue::kClock;
  if (!ensure_clock(error)) return false;

  session->method = request.method;
  session->amount_cents = request.amount_cents;
  session->generation = request.generation;
  session->created_at = static_cast<uint64_t>(time(nullptr));
  session->room_id = request.room_id;

  String token;
  *issue = PaymentIssue::kLogin;
  if (!login(&token, error)) return false;

  cJSON *root = nullptr;
  cJSON *data = nullptr;
  String meter_id;
  String style;
  *issue = PaymentIssue::kMeter;
  if (!get_room_meter(session->room_id, token, &root, &data, &meter_id,
                      &style, error)) {
    return false;
  }
  const auto in_scope = [&](const cJSON *object) {
    return usage::in_scope(object, session->room_id.c_str(), meter_id.c_str());
  };
  const auto *room_info = cJSON_GetObjectItemCaseSensitive(data, "roomInfo");
  const bool room_ok = in_scope(data) &&
      (!cJSON_IsObject(room_info) || in_scope(room_info));
  session->meter_id = meter_id;
  cJSON_Delete(root);
  if (!room_ok || !electricity_read::option_fits(meter_id.c_str(), 64) ||
      session->meter_id != meter_id ||
      request.generation != payment_generation) {
    *error = "invalid room or meter response";
    return false;
  }
  if (style.isEmpty()) {
    *issue = PaymentIssue::kStyle;
    *error = "invalid billing style";
    return false;
  }

  *issue = PaymentIssue::kBalance;
  if (!api_get("/v3/XINTF/GetReserve", "MeterID=" + url_encode(meter_id), token, &root,
               &data, error)) {
    return false;
  }
  session->balance_before_yuan = read_number(data, "remainPower");
  const bool meter_ok = in_scope(data);
  String last_read_time = json_text(data, "LastQueryDate");
  if (last_read_time.isEmpty()) last_read_time = json_text(data, "readTime");
  cJSON_Delete(root);
  if (!meter_ok || !isfinite(session->balance_before_yuan)) {
    if (!meter_ok) *issue = PaymentIssue::kMeter;
    *error = "invalid meter or balance";
    return false;
  }
  if (last_read_time.isEmpty()) {
    *issue = PaymentIssue::kReadTime;
    *error = "missing meter read time";
    return false;
  }

  // Both channels use the same school order endpoint, so the cooldown also
  // covers a user switching channels while an earlier POST may be in flight.
  *issue = PaymentIssue::kParameters;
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
  // The only real order submission. A timeout, invalid response or 428 may
  // mean an order already exists. Return control to the user, never replay.
  const String query = query_prefix + "true" + query_suffix;
  const String order_url = String(kApiBase) +
      "/v3/XINTFLg/SetPowerByStudentID_XL3?" + query;
  if (!read_online() || !payment_guard::current(request.generation,
          payment_generation, session->room_id.c_str(), selected_room_id) ||
      sign.length() != 32 || !order_url.endsWith(sign) ||
      query.length() != query_prefix.length() + 4 + query_suffix.length()) {
    *error = "order cancelled or incomplete request";
    return false;
  }
  session->post_started = true;
  *issue = PaymentIssue::kSubmissionUnknown;
  payment_post_ms = millis();
  payment_posted = true;
  if (!http_request(order_url, "POST", "{}", "application/json", token,
                    &payload, &current_url, error) ||
      request.generation != payment_generation) return false;
  root = cJSON_ParseWithOpts(payload.c_str(), nullptr, true);
  if (!root) {
    *error = "school payment endpoint returned invalid JSON";
    return false;
  }
  data = cJSON_GetObjectItemCaseSensitive(root, "Data");
  const bool unfinished = read_number(root, "Code") == 428 ||
      read_number(data, "Code") == 428 || read_number(data, "Result") == 428;
  const bool same_target = in_scope(data);
  const String message = json_text(data, "Msg");
  const bool accepted = payment_guard::can_continue(
      read_number(root, "Code"), read_number(data, "Result"), unfinished,
      message.c_str());
  cJSON_Delete(root);
  if (!accepted || !same_target) {
    if (unfinished) *issue = PaymentIssue::kUnfinished;
    else if (!same_target) *issue = PaymentIssue::kGateway;
    *error = unfinished ? "unfinished school order" : "school order not confirmed";
    return false;
  }

  *issue = PaymentIssue::kGateway;
  const int first_pipe = message.indexOf('|');
  const int second_pipe = first_pipe < 0 ? -1 : message.indexOf('|', first_pipe + 1);
  const int third_pipe = second_pipe < 0 ? -1 : message.indexOf('|', second_pipe + 1);
  if (first_pipe < 0 || second_pipe < 0 || third_pipe < 0) {
    *error = "AxinPay form is missing URL/json/signature";
    return false;
  }
  const String gateway_url = message.substring(first_pipe + 1, second_pipe);
  const String gateway_json = message.substring(second_pipe + 1, third_pipe);
  const String gateway_signature = message.substring(third_pipe + 1);
  const String gateway_body = "json=" + url_encode(gateway_json) +
                              "&signature=" + url_encode(gateway_signature);
  payment_guard::OrderFields fields;
  cJSON *gateway = cJSON_ParseWithOpts(gateway_json.c_str(), nullptr, true);
  const bool valid_gateway = in_scope(gateway);
  cJSON_Delete(gateway);
  // A signed cashier handoff may have neither channelOrderNo nor orderAmount.
  // Accumulate evidence only within this request and its private cookie jar.
  // A conflicting field invalidates the entire session, including recovery.
  auto observe = [&](const String &page) {
    if (!fields.scan(page.c_str()) ||
        !fields.matches(nullptr, request.amount_cents, false)) {
      session->order_id.clear();
      *issue = PaymentIssue::kGateway;
      *error = "inconsistent gateway order or amount";
      return false;
    }
    if (fields.matches(nullptr, request.amount_cents, true)) {
      session->order_id = fields.id;
      if (session->order_id != fields.id) return false;
    }
    return true;
  };
  if (!valid_gateway || gateway_url.isEmpty() || gateway_signature.isEmpty()) {
    *error = "invalid gateway handoff";
    return false;
  }
  if (!observe(gateway_json) || request.generation != payment_generation)
    return false;
  *issue = PaymentIssue::kQr;
  if (!http_request(gateway_url, "POST", gateway_body,
                    "application/x-www-form-urlencoded", "", &payload,
                    &current_url, error, &session->cookies, true, false)) {
    return false;
  }

  // The saved and live AxinPay pages use this stable endpoint and these fixed
  // fields. We intentionally do not parse the 100+ KiB selector page; the
  // order is bound to the session cookie established by the request above.
  const String action = current_url.startsWith("https://pay.whu.edu.cn/")
      ? "https://pay.whu.edu.cn/paycenter/payGateway_web"
      : "http://pay.whu.edu.cn/paycenter/payGateway_web";
  const String channel = request.method == ElectricityPaymentMethod::kWechat
                             ? "WxPay"
                             : "AliPay";
  String channel_body = "payChannel=" + channel +
                        "&buyer=&isAllowBill=1&valueAddedTaxType=";
  if (request.generation != payment_generation ||
      !http_request(action, "POST", channel_body,
                    "application/x-www-form-urlencoded", "", &payload,
                    &current_url, error, &session->cookies)) {
    return false;
  }
  // A channel page may carry a QR directly or submit a form first. Apply
  // identical checks to the initial page and every subsequent response.
  for (unsigned hop = 0; hop <= 3; ++hop) {
    if (request.generation != payment_generation || !observe(payload))
      return false;
    const bool wechat = request.method == ElectricityPaymentMethod::kWechat;
    const bool has_qr = wechat
        ? extract_qr_text(payload, current_url, &session->qr_text)
        : use_alipay_result(payload, current_url, session);
    if (has_qr) {
      // Never publish a payment link based on the requested amount alone.
      if (!payment_guard::current(request.generation, payment_generation,
                                  session->room_id.c_str(), selected_room_id) ||
          session->order_id.isEmpty() ||
          !fields.matches(session->order_id.c_str(), request.amount_cents, true)) {
        *issue = PaymentIssue::kGateway;
        *error = "unverified order or amount at QR page";
        return false;
      }
      if (wechat) {
        session->channel_query_url = absolute_url(current_url, "inn/doQuery");
        session->channel_referer = current_url;
      }
      if (session->channel_query_url.isEmpty()) {
        *error = "QR page has no status endpoint";
        return false;
      }
      return true;
    }
    if (hop == 3) break;
    const String next_form = find_form(payload);
    if (next_form.isEmpty()) break;
    const String opening_tag =
        next_form.substring(0, next_form.indexOf('>') + 1);
    String next_action = html_attribute(opening_tag, "action");
    if (next_action.isEmpty() || next_action.startsWith("javascript:")) break;
    next_action = absolute_url(current_url, next_action);
    const String next_body = build_form_body(next_form);
    const String previous_url = current_url;
    const bool alipay_openapi = !wechat &&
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
    if (!request_ok) return false;
  }
  *error = request.method == ElectricityPaymentMethod::kWechat
               ? "WeChat gateway returned no QR text"
               : "Alipay gateway returned no QR text";
  return false;
}

// A school-side record must identify this exact transaction.
bool school_order_credited(const PaymentSession &session, const String &token,
                           bool *credited, String *description,
                           String *error) {
  *credited = false;
  const String &room_id = session.room_id;
  if (!payment_guard::current(session.generation, payment_generation,
                              room_id.c_str(), selected_room_id) ||
      !payment_guard::valid_order(session.order_id.c_str())) {
    *error = "missing or stale payment identity";
    return false;
  }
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
  if (!cJSON_IsArray(orders)) {
    cJSON_Delete(root);
    *error = "missing school order list";
    return false;
  }
  cJSON *order = nullptr;
  cJSON_ArrayForEach(order, orders) {
    if (!matching_field(order, "roomId", room_id) ||
        !matching_field(order, "RoomID", room_id) ||
        !matching_field(order, "meterId", meter_id) ||
        !matching_field(order, "MeterID", meter_id)) continue;
    const String order_state = json_text(order, "orderState");
    if (!payment_guard::credited(session.order_id.c_str(), session.amount_cents,
            json_text(order, "orderId").c_str(),
            json_text(order, "orderTranJnl").c_str(),
            json_text(order, "orderFlag").c_str(),
            payment_value(order, "orderMoney"), order_state.c_str())) continue;
    *credited = true;
    *description = order_state;
    break;
  }
  cJSON_Delete(root);
  return true;
}

using ChannelPollResult = payment_guard::Channel;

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
  if (http_status != 200 ||
      !payment_details_match(*session, payload, message)) {
    *message = "channel status does not match payment";
    return ChannelPollResult::kError;
  }
  if (wechat) {
    if (payload.isEmpty()) return ChannelPollResult::kPending;
    cJSON *root = cJSON_ParseWithOpts(payload.c_str(), nullptr, true);
    if (!cJSON_IsObject(root)) {
      cJSON_Delete(root);
      return ChannelPollResult::kError;
    }
    const String signed_json = json_text(root, "json");
    cJSON_Delete(root);
    if (signed_json.isEmpty()) return ChannelPollResult::kPending;
    cJSON *transaction = cJSON_ParseWithOpts(signed_json.c_str(), nullptr, true);
    if (!cJSON_IsObject(transaction)) {
      cJSON_Delete(transaction);
      return ChannelPollResult::kError;
    }
    const String code = json_text(transaction, "resp_code");
    const String status = json_text(transaction, "transStatus");
    cJSON_Delete(transaction);
    return payment_guard::wechat_state(code.c_str(), status.c_str());
  }

  String qr_status;
  String alipay_qr_status;
  String status;
  String barcode_status;
  cJSON *root = cJSON_ParseWithOpts(payload.c_str(), nullptr, true);
  if (!cJSON_IsObject(root)) {
    cJSON_Delete(root);
    *message = "invalid Alipay status";
    return ChannelPollResult::kError;
  }
  {
    cJSON *alipay_status_item =
        cJSON_GetObjectItemCaseSensitive(root, "qrStatus");
    if (cJSON_IsString(alipay_status_item) &&
        alipay_status_item->valuestring != nullptr) {
      alipay_qr_status = alipay_status_item->valuestring;
    } else if (cJSON_IsNumber(alipay_status_item) &&
               alipay_status_item->valuedouble == alipay_status_item->valueint) {
      alipay_qr_status = String(alipay_status_item->valueint);
    }
    qr_status = json_text(root, "qrCodeStatus");
    status = json_text(root, "tradeStatus");
    if (status.isEmpty()) status = json_text(root, "trade_status");
    if (status.isEmpty()) status = json_text(root, "status");
    barcode_status = json_text(root, "barcodeStatus");
    cJSON_Delete(root);
  }
  qr_status.toUpperCase();
  status.toUpperCase();
  barcode_status.toUpperCase();
  const ChannelPollResult state = payment_guard::alipay_state(
      alipay_qr_status.c_str(), qr_status.c_str(), status.c_str(), barcode_status.c_str());
  if (state == ChannelPollResult::kPaid) {
    *message = "Alipay confirmed payment";
    return ChannelPollResult::kPaid;
  }
  if (state == ChannelPollResult::kExpired) {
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
  const uint32_t phase_started = millis();
  uint32_t next_poll_at = phase_started;
  uint8_t consecutive_errors = 0;
  bool warning_visible = false;
  while (session->generation == payment_generation) {
    const uint32_t now_ms = millis();
    const uint32_t elapsed = now_ms - phase_started;
    if (elapsed >= kChannelLifetimeMs) {
      // Losing contact is not proof of expiry. The user may have paid
      // from a phone while the panel was offline. Preserve the exact ID.
      emit_payment_status(*session, ElectricityPaymentState::kVerificationPaused,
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
    if (session->generation != payment_generation) return false;
    if (result == ChannelPollResult::kPaid) {
      session->channel_confirmed = true;
      emit_payment_status(*session, ElectricityPaymentState::kChannelPaid,
                          "payment channel confirmed; waiting for school credit");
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

// vTaskDelete(nullptr) does not unwind the C++ stack. Let each worker return
// normally first so strings, cookie jars and request buffers are released.
void run_fetch() {
  ElectricityResult result{};
  String error;
  ReadContext read;
  // electricity_start_fetch() claims the school API before this task is
  // created. This closes the small race where channel confirmation could
  // otherwise acquire it between the UI click and this task starting.
  result.success = query_electricity(String(selected_room_id), &result.data,
                                     &error, &read);
  unlock_school_api();
  if (!result.success) {
    result.reason = read.reason;
    strlcpy(result.error, error.c_str(), sizeof(result.error));
  }
  xQueueOverwrite(result_queue, &result);
}

void fetch_task(void *) {
  run_fetch();
  fetch_running = false;
  vTaskDelete(nullptr);
}

void run_location(void *parameter) {
  const LocationRequest request = *static_cast<LocationRequest *>(parameter);
  delete static_cast<LocationRequest *>(parameter);
  auto *result = request.result;
  result->level = request.level;
  String error;
  ReadContext read;
  result->success = query_locations(request, result, &error, &read);
  unlock_school_api();
  if (!result->success) {
    result->reason = read.reason;
    strlcpy(result->error, error.c_str(), sizeof(result->error));
  }
  if (xQueueSend(location_result_queue, &result, 0) != pdTRUE) {
    release_location_result(result);
  }
}

void location_task(void *parameter) {
  run_location(parameter);
  // Only expose the result once the next cascade step is startable. The UI
  // cannot launch a new request while this worker is still publishing.
  location_running = false;
  vTaskDelete(nullptr);
}

// Single mailbox. Only the UI starts requests and consumes replies. A room
// change can invalidate a request during I/O without waiting for the socket.
std::atomic<bool> usage_running{false};
std::atomic<uint32_t> usage_generation{0};
uint32_t usage_request_generation = 0;
uint32_t usage_request_revision = 0;
uint32_t usage_rejected_revision = 0;
bool usage_pending = false;
UsageResult usage_reply{};
constexpr uint32_t kUsageStackBytes = 12 * 1024;
std::atomic<TaskHandle_t> usage_worker{nullptr};

// Install the hooks once at startup, never while another task is parsing.
// Hundreds of small nodes in a monthly response would otherwise use internal
// RAM first. ESP-IDF free() accepts both ordinary and capability allocations.
void *json_allocate(size_t bytes) {
  if (usage_worker.load() == xTaskGetCurrentTaskHandle())
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return malloc(bytes);
}

bool usage_headroom(size_t extra) {
  // Tasks use internal RAM even on a PSRAM-equipped panel. Leave at least a
  // payment stack's contiguous space and some room for its network buffers.
  constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr size_t payment_stack = 24 * 1024;
  return heap_caps_get_free_size(caps) >= extra + payment_stack + 16 * 1024 &&
         heap_caps_get_largest_free_block(caps) >= payment_stack;
}

bool usage_preempted() {
  return usage_request_generation != usage_generation.load() ||
         payment_running || fetch_running || location_running;
}

void usage_task(void *parameter) {
  auto *source = static_cast<UsageSnapshot *>(parameter);
  usage_reply.reason = ElectricityError::kOther;
  if (!usage_preempted() && usage_headroom(0)) {
    usage_worker = xTaskGetCurrentTaskHandle();
    usage_reply.reason = query_usage(*source, time(nullptr), &usage_reply,
                                     usage_preempted);
    usage_worker = nullptr;
  }
  usage_reply.success = usage_reply.reason == ElectricityError::kNone;
  delete source;
  usage_running = false;
  vTaskDelete(nullptr);
}

void run_payment(void *parameter) {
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
    String error;
    if (session.generation == payment_generation &&
        (!ensure_clock(&error) || session.created_at > uint64_t(time(nullptr)) + 300)) {
      emit_payment_status(session,
          session.channel_confirmed ? ElectricityPaymentState::kConfirmationPaused
                                    : ElectricityPaymentState::kVerificationPaused,
          "clock unavailable for order verification");
    } else if (session.generation == payment_generation) {
      monitor_payment(&session, true, request.one_shot);
    }
    unlock_school_api();
    return;
  }

  ElectricityPaymentResult result{};
  result.generation = request.generation;
  strlcpy(result.room_id, request.room_id, sizeof(result.room_id));
  result.method = request.method;
  result.amount_cents = request.amount_cents;
  String error;
  lock_school_api();
  result.success = request.generation == payment_generation &&
                   request_payment_qr(request, &session, &error, &result.issue);
  unlock_school_api();
  if (result.success) {
    session.channel_query_url = absolute_url(session.channel_referer,
                                             session.channel_query_url);
  }
  if (result.success &&
      (!payment_guard::valid_order(session.order_id.c_str()) ||
       !payment_guard::valid_qr(request.method, session.qr_text.c_str()) ||
       session.channel_query_url.isEmpty() ||
       !payment_status_origin(session.channel_query_url, session.channel_referer) ||
       session.amount_cents != request.amount_cents ||
       session.room_id != request.room_id)) {
    result.success = false;
    error = "unverified order, amount or channel";
  }
  result.created_at = session.created_at;
  result.balance_before_yuan = session.balance_before_yuan;
  if (payment_guard::valid_order(session.order_id.c_str())) {
    strlcpy(result.order_id, session.order_id.c_str(), sizeof(result.order_id));
  }
  if (result.success) {
    result.issue = PaymentIssue::kNone;
    strlcpy(result.qr_text, session.qr_text.c_str(), sizeof(result.qr_text));
  } else {
    result.order_uncertain = session.post_started;
    // Never downgrade a possible submission to a retryable preparation error.
    if (!result.order_uncertain) {
      if (error.startsWith("HTTP 429") || error.startsWith("API 429")) {
        result.issue = PaymentIssue::kRateLimited;
      } else if (error.startsWith("HTTP 401") || error.startsWith("HTTP 403")) {
        result.issue = PaymentIssue::kLogin;
      } else if (!read_online() || error.startsWith("HTTP -") ||
                 error.startsWith("HTTP 5") || error.startsWith("HTTP 408") ||
                 error.startsWith("incomplete response")) {
        result.issue = PaymentIssue::kNetwork;
      }
    }
    strlcpy(result.error, result.order_uncertain
            ? "order status unknown; verify before paying again"
            : "could not prepare order", sizeof(result.error));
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
}

void payment_task(void *parameter) {
  run_payment(parameter);
  payment_phase = PaymentPhase::kIdle;
  payment_running = false;
  vTaskDelete(nullptr);
}

bool payment_handoff_pending() {
  if (payment_result_pending) return true;
  ElectricityPaymentStatus queued{};
  return payment_status_queue &&
         xQueuePeek(payment_status_queue, &queued, 0) == pdTRUE &&
         queued.generation == payment_generation;
}

}  // namespace

void electricity_client_begin() {
  if (result_queue == nullptr) {
    cJSON_Hooks hooks{json_allocate, free};
    cJSON_InitHooks(&hooks);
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
         payment_phase == PaymentPhase::kIdle && !payment_handoff_pending();
}

bool electricity_set_room_id(const char *room_id) {
  if (!electricity_read::option_fits(room_id, sizeof(selected_room_id)) ||
      !electricity_can_change_room()) {
    return false;
  }
  strlcpy(selected_room_id, room_id, sizeof(selected_room_id));
  ++usage_generation;
  latest_usage = UsageSnapshot{};
  usage_rejected_revision = 0;
  usage_pending = false;
  if (result_queue != nullptr) xQueueReset(result_queue);
  return true;
}

bool electricity_start_location_query(ElectricityLocationLevel level,
                                      const char *parent_id, int16_t floor) {
  if (location_running || fetch_running || payment_running ||
      payment_phase != PaymentPhase::kIdle ||
      location_result_queue == nullptr || school_api_mutex == nullptr ||
      !read_online()) {
    return false;
  }
  if ((level == ElectricityLocationLevel::kBuildings ||
       level == ElectricityLocationLevel::kRooms) &&
      !electricity_read::option_fits(parent_id,
                                     sizeof(LocationRequest::parent_id))) {
    return false;
  }
  if (xSemaphoreTake(school_api_mutex, 0) != pdTRUE) return false;
  auto *request = new (std::nothrow) LocationRequest{};
  if (request) request->result = new (std::nothrow) ElectricityLocationResult{};
  if (!request || !request->result) {
    delete request;
    unlock_school_api();
    return false;
  }
  request->level = level;
  request->floor = floor;
  strlcpy(request->parent_id, parent_id == nullptr ? "" : parent_id,
          sizeof(request->parent_id));
  clear_location_result_queue();
  location_running = true;
  if (xTaskCreatePinnedToCore(location_task, "room_options", 16384, request, 1,
                              nullptr, 0) != pdPASS) {
    location_running = false;
    delete request->result;
    delete request;
    unlock_school_api();
    return false;
  }
  return true;
}

bool electricity_is_location_querying() { return location_running; }

bool electricity_take_location_result(ElectricityLocationResult **result) {
  if (result == nullptr || location_running) return false;
  return location_result_queue != nullptr &&
         xQueueReceive(location_result_queue, result, 0) == pdTRUE;
}

void electricity_release_location_result(ElectricityLocationResult *result) {
  release_location_result(result);
}

bool electricity_start_fetch() {
  if (fetch_running || location_running || !payment_phase_allows_fetch() ||
      result_queue == nullptr || school_api_mutex == nullptr ||
      selected_room_id[0] == '\0' || !read_online()) {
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
         selected_room_id[0] != '\0' && read_online();
}

bool electricity_take_result(ElectricityResult *result) {
  return !fetch_running && result && result_queue &&
         xQueueReceive(result_queue, result, 0) == pdTRUE;
}

ElectricityError electricity_start_usage(bool history) {
  if (usage_running || usage_pending || !electricity_can_change_room())
    return ElectricityError::kOther;
  if (!read_online()) return ElectricityError::kNetwork;
  if (latest_usage.ip != uint32_t(WiFi.localIP()) ||
      !latest_usage.room[0] || strcmp(latest_usage.room, selected_room_id) ||
      latest_usage.revision == usage_rejected_revision ||
      latest_usage.token.isEmpty()) return ElectricityError::kAuthentication;
  if (!usage_headroom(kUsageStackBytes)) return ElectricityError::kOther;
  auto *source = new (std::nothrow) UsageSnapshot(latest_usage);
  if (!source || source->token != latest_usage.token) {
    delete source;
    return ElectricityError::kOther;
  }
  usage_reply = {};
  usage_reply.history = history;
  strlcpy(usage_reply.room, source->room, sizeof(usage_reply.room));
  usage_request_generation = usage_generation.load();
  usage_request_revision = source->revision;
  usage_running = true;
  if (xTaskCreatePinnedToCore(usage_task, "power_stats", kUsageStackBytes, source,
                              tskIDLE_PRIORITY, nullptr, 0) != pdPASS) {
    usage_running = false;
    delete source;
    return ElectricityError::kOther;
  }
  usage_pending = true;
  return ElectricityError::kNone;
}

bool electricity_usage_running() { return usage_running; }

bool electricity_take_usage(UsageResult *out) {
  if (!out || usage_running || !usage_pending) return false;
  usage_pending = false;
  if (usage_request_generation != usage_generation.load() ||
      strcmp(usage_reply.room, selected_room_id)) return false;
  // A late 401 must not invalidate a newer balance's token or cause an
  // implicit login on the next statistics tab.
  if (usage_reply.reason == ElectricityError::kAuthentication)
    usage_rejected_revision = usage_request_revision;
  *out = usage_reply;
  return true;
}

uint32_t electricity_payment_cooldown_seconds() {
  if (!payment_posted) return 0;
  const uint32_t remaining =
      payment_guard::cooldown_seconds(millis(), payment_post_ms.load());
  if (!remaining && !payment_running) payment_posted = false;
  return remaining;
}

namespace {
// Single UI producer. The previous worker must be done and its final status
// consumed (or explicitly cancelled) before another task may take ownership.
bool launch_payment(ElectricityPaymentMethod method, uint32_t amount_cents,
                    uint64_t created_at, const char *order_id,
                    const char *room_id, float balance_before_yuan,
                    bool recovery, bool one_shot, bool channel_confirmed) {
  if (!payment_guard::valid_method(method) ||
      !payment_guard::valid_amount(amount_cents) ||
      !electricity_read::option_fits(room_id, sizeof(selected_room_id)) ||
      strcmp(room_id, selected_room_id) != 0 ||
      !electricity_can_change_room() || !payment_status_queue ||
      !payment_result_queue || !school_api_mutex || !read_online()) return false;
  if (recovery) {
    if (!payment_guard::valid_order(order_id) || created_at <= 1700000000ULL ||
        (!channel_confirmed && !one_shot)) return false;
  } else if (electricity_payment_cooldown_seconds()) {
    return false;
  }
  auto *request = new (std::nothrow) PaymentRequest{};
  if (!request) return false;
  uint32_t generation = payment_generation.load() + 1;
  if (!generation) generation = 1;
  payment_generation = generation;
  request->method = method;
  request->amount_cents = amount_cents;
  request->generation = generation;
  request->recovery_only = recovery;
  request->one_shot = one_shot;
  request->channel_confirmed = channel_confirmed;
  request->created_at = created_at;
  request->balance_before_yuan = balance_before_yuan;
  strlcpy(request->room_id, room_id, sizeof(request->room_id));
  if (recovery) strlcpy(request->order_id, order_id, sizeof(request->order_id));
  xQueueReset(payment_result_queue);
  xQueueReset(payment_status_queue);
  payment_result_pending = !recovery;
  payment_running = true;
  payment_phase = recovery ? PaymentPhase::kConfirmingSchool
                           : PaymentPhase::kCreatingOrder;
  if (xTaskCreatePinnedToCore(payment_task, "electricity_pay", 24576, request,
                              1, nullptr, 0) != pdPASS) {
    payment_result_pending = false;
    payment_phase = PaymentPhase::kIdle;
    payment_running = false;
    delete request;
    return false;
  }
  return true;
}
}  // namespace

bool electricity_start_payment(ElectricityPaymentMethod method,
                               uint32_t amount_cents) {
  return launch_payment(method, amount_cents, 0, nullptr, selected_room_id,
                        NAN, false, false, false);
}

bool electricity_is_payment_running() { return payment_running; }

bool electricity_take_payment_result(ElectricityPaymentResult *result) {
  if (!result || !payment_result_pending || !payment_result_queue ||
      xQueueReceive(payment_result_queue, result, 0) != pdTRUE) return false;
  if (!payment_guard::current(result->generation, payment_generation,
                              result->room_id, selected_room_id)) return false;
  payment_result_pending = false;
  return true;
}

bool electricity_take_payment_status(ElectricityPaymentStatus *status) {
  if (!status || payment_result_pending || !payment_status_queue ||
      xQueueReceive(payment_status_queue, status, 0) != pdTRUE) return false;
  return payment_guard::current(status->generation, payment_generation,
                                status->room_id, selected_room_id);
}

void electricity_cancel_payment_monitor() {
  // A queue reset alone cannot stop a worker already publishing. Invalidate
  // its generation before draining; the receiver also checks that generation.
  payment_generation = payment_generation.load() + 1;
  payment_result_pending = false;
  if (payment_result_queue) xQueueReset(payment_result_queue);
  if (payment_status_queue) xQueueReset(payment_status_queue);
}

bool electricity_start_payment_recovery(ElectricityPaymentMethod method,
                                        uint32_t amount_cents,
                                        uint64_t created_at,
                                        const char *order_id,
                                        const char *room_id,
                                        float balance_before_yuan,
                                        bool one_shot) {
  return launch_payment(method, amount_cents, created_at, order_id, room_id,
                        balance_before_yuan, true, one_shot, true);
}

bool electricity_start_interrupted_payment_verification(
    ElectricityPaymentMethod method, uint32_t amount_cents,
    uint64_t created_at, const char *order_id, const char *room_id,
    float balance_before_yuan) {
  return launch_payment(method, amount_cents, created_at, order_id, room_id,
                        balance_before_yuan, true, true, false);
}
