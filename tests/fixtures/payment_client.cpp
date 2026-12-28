// Run the actual payment worker, receipt matching and queue handoff on a host.
// All HTTP, time, signing, task scheduling and room input are deterministic.
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <ctime>
#include <new>
#include <string>
#include <vector>
#include "cJSON.h"
#include "payment_guard.h"
#include "electricity_read_policy.h"
using std::min;
using Method = ElectricityPaymentMethod;
using State = ElectricityPaymentState;
using Result = ElectricityPaymentResult;
using Status = ElectricityPaymentStatus;

struct String : std::string {
  String() {}
  String(const char *s) : std::string(s) {}
  String(const std::string &s) : std::string(s) {}
  explicit String(int i) : std::string(std::to_string(i)) {}
  explicit String(uint32_t i) : std::string(std::to_string(i)) {}
  bool isEmpty() const { return empty(); }
  bool startsWith(const String &s) const { return find(s) == 0; }
  bool endsWith(const String &s) const {
    return size() >= s.size() && compare(size()-s.size(), s.size(), s) == 0;
  }
  template<typename T> int indexOf(T s, int begin = 0) const {
    const size_t i = find(s, begin);
    return i == npos ? -1 : int(i);
  }
  String substring(int i, int j) const { return substr(i, j-i); }
  String substring(int i) const { return substr(i); }
  void toUpperCase() { for (char &c : *this) if (c >= 'a' && c <= 'z') c -= 32; }
};
struct { template<class... T> void printf(T...) {} } Serial;
void strlcpy(char *dst, const char *s, size_t n) { snprintf(dst, n, "%s", s); }
enum { WL_CONNECTED = 3, pdTRUE = 1, pdPASS = 1 };
struct { bool online = true; int status() const { return online ? WL_CONNECTED : 0; } } WiFi;
enum class PaymentPhase { kIdle, kCreatingOrder, kWaitingForChannel, kConfirmingSchool };
std::atomic<PaymentPhase> payment_phase{PaymentPhase::kIdle};
std::atomic<bool> payment_running{false}, payment_posted{false};
std::atomic<uint32_t> payment_generation{0}, payment_post_ms{0};
bool payment_result_pending = false, fetch_running = false, location_running = false;
char selected_room_id[32] = "R1";
bool school_api_mutex = true, locked = false;
void lock_school_api() { assert(!locked); locked = true; }
void unlock_school_api() { assert(locked); locked = false; }
uint32_t tick = UINT32_MAX - 500;
uint32_t millis() { return tick; }
void vTaskDelay(uint32_t dt) { tick += dt; }
void vTaskDelete(void *) {}
#define pdMS_TO_TICKS(x) (x)
int xTaskCreatePinnedToCore(void (*task)(void *), const char *, int, void *data,
                            int, void *, int) {
  task(data);
  assert(!locked);
  return pdPASS;
}
template<typename T> struct Mailbox { T value{}; bool full = false; };
Mailbox<Result> result_mail;
Mailbox<Status> status_mail;
Mailbox<Result> *payment_result_queue = &result_mail;
Mailbox<Status> *payment_status_queue = &status_mail;
std::vector<State> seen;
void track(const Status &s) { seen.push_back(s.state); }
void track(const Result &) {}
template<typename T> void xQueueReset(Mailbox<T> *q) { q->full = false; }
template<typename T> void xQueueOverwrite(Mailbox<T> *q, T *data) {
  q->value = *data; q->full = true; track(*data);
}
template<typename T> int xQueuePeek(Mailbox<T> *q, T *data, int) {
  if (!q->full) return 0;
  *data = q->value;
  return 1;
}
template<typename T> int xQueueReceive(Mailbox<T> *q, T *data, int) {
  if (!xQueuePeek(q, data, 0)) return 0;
  q->full = false;
  return 1;
}

using CookieJar = std::vector<int>;
constexpr char kAccountId[] = "test", kPasswordMd5[] = "dummy";
constexpr char kApiBase[] = "http://test.invalid";
enum class Scenario {
  kPay, kConflict, kTimeout, kMismatch, kBadEndpoint, kCancel,
  kClock, kLogin, kLimited, kHttpLimited, kNetwork, kNoStyle, kOtherRoom, kOtherMeter,
  kNoBalance, kNoReadTime, kNoSignature,
};
Scenario scenario;
String md5_hex(const String &plain) {
  assert(plain.indexOf("&Style=-1&LastReadTime=test&") >= 0);
  return scenario == Scenario::kNoSignature ? "" : std::string(32, '0');
}
bool read_online() { return true; }
String local_date(time_t) { return "2026-01-01"; }
bool ensure_clock(String *) { return scenario != Scenario::kClock; }
String url_encode(String s) { return s; }
bool login(String *token, String *error) {
  assert(locked);
  if (scenario == Scenario::kLimited) { *error = "API 429"; return false; }
  *token = "fake";
  return scenario != Scenario::kLogin;
}
bool get_room_meter(String room, String, cJSON **root, cJSON **data,
                    String *meter, String *style, String *) {
  assert(locked && room == "R1");
  *root = *data = cJSON_Parse(scenario == Scenario::kOtherRoom ?
      R"({"RoomID":"R2"})" : R"({"RoomID":"R1"})");
  *meter = "M1";
  if (style) *style = scenario == Scenario::kNoStyle ? "" : "-1";
  return true;
}
String history;
unsigned posts = 0, reads = 0;
bool api_get(String path, String query, String, cJSON **root, cJSON **data, String *error) {
  assert(locked);
  if (path.endsWith("GetReserve")) {
    if (scenario == Scenario::kHttpLimited || scenario == Scenario::kNetwork) {
      *error = scenario == Scenario::kHttpLimited ? "HTTP 429 at test" : "HTTP -11 at test";
      return false;
    }
    *root = *data = cJSON_Parse(R"({"remainPower":"22.00","readTime":"test"})");
    if (scenario == Scenario::kOtherMeter) cJSON_AddStringToObject(*data, "meterId", "M2");
    if (scenario == Scenario::kNoBalance) cJSON_DeleteItemFromObject(*data, "remainPower");
    if (scenario == Scenario::kNoReadTime) cJSON_DeleteItemFromObject(*data, "readTime");
  } else {
    assert(path.endsWith("GetRoomOrderHistory") && query.indexOf("RoomID=R1") >= 0);
    ++reads;
    *root = *data = cJSON_Parse(history.c_str());
  }
  return *data != nullptr;
}
struct PaymentSession;
bool use_alipay_result(const String &, const String &, PaymentSession *);
bool extract_qr_text(String s, String, String *out) { *out = s; return !s.empty(); }
String cookie_header_for_url(CookieJar &, String, size_t *) { return ""; }
String absolute_url(String, String next) { return next; }
String find_form(String) { return ""; }
String html_attribute(String, String) { return ""; }
String build_form_body(String) { return ""; }
void debug_payment_page(const char *, String, String) {}
template<class... T> bool http_request_manual_redirects(T...) { abort(); }
bool payment_status_origin(const String &url, const String &referer) {
  return scenario != Scenario::kBadEndpoint && !url.empty() && !referer.empty();
}
bool http_request(String url, String method, String body, String, String token,
                  String *payload, String *final_url, String *, CookieJar * = nullptr,
                  bool = true, bool = true, String = "", bool ajax = false,
                  int *status = nullptr) {
  if (!token.empty()) {
    ++posts;
    assert(locked && method == "POST" && url.indexOf("Money=1230&") >= 0);
    assert(url.indexOf("&Style=-1&LastReadTime=test&") >= 0);
    assert(url.indexOf("repeatPay=true") >= 0);
    if (scenario == Scenario::kTimeout) return false;
    if (scenario == Scenario::kCancel) electricity_cancel_payment_monitor();
    if (scenario == Scenario::kConflict) {
      *payload = R"({"Code":0,"Data":{"Code":"428","Result":0,"Msg":"pending"}})";
      return true;
    }
    *payload = R"({"Code":0,"Data":{"Result":0,"Msg":"x|mock|{\"channelOrderNo\":\"A20260101010101001\",\"orderAmount\":\"12.30\"}|fake"}})";
    if (scenario == Scenario::kMismatch) payload->replace(payload->find("12.30"), 5, "10.00");
  } else if (ajax) {
    assert(!locked && status);
    *status = 200;
    *payload = method == "POST" ?
        R"({"json":"{\"resp_code\":\"00\",\"transStatus\":\"00\"}"})" :
        R"({"tradeStatus":"TRADE_SUCCESS"})";
  } else if (url == "mock") {
    assert(locked);
    *final_url = "https://pay.whu.edu.cn/test";
  } else {
    assert(locked && url.endsWith("payGateway_web"));
    *payload = body.indexOf("WxPay") >= 0 ? "weixin://wxpay/mock" :
                                           "https://qr.alipay.com/mock";
    *final_url = "mock-channel";
  }
  return true;
}
time_t clock_fixture(void *) { return 1780000000; }
#define time clock_fixture
#include "payment.inc"
#undef time
bool use_alipay_result(const String &payload, const String &, PaymentSession *session) {
  session->qr_text = payload;
  session->channel_referer = "mock-cashier";
  session->channel_query_url = "mock-alipay";
  return true;
}

int main() {
  const char *id = "A20260101010101001";
  history = R"({"orderInfoList":[{"roomId":"R1","meterId":"M1","orderId":"A20260101010101001","orderMoney":"12.30","orderState":"CREDITED"}]})";
  Status status{};
  Result result{};
  for (Method method : {Method::kWechat, Method::kAlipay}) {
    const unsigned before = posts;
    auto preflight = [&](Scenario s, PaymentIssue issue) {
      scenario = s;
      assert(electricity_start_payment(method, 1230));
      assert(electricity_take_payment_result(&result));
      assert(!result.success && !result.order_uncertain && result.issue == issue);
      assert(!result.order_id[0] && !result.qr_text[0] && posts == before);
    };
    preflight(Scenario::kClock, PaymentIssue::kClock);
    preflight(Scenario::kLogin, PaymentIssue::kLogin);
    preflight(Scenario::kLimited, PaymentIssue::kRateLimited);
    preflight(Scenario::kHttpLimited, PaymentIssue::kRateLimited);
    preflight(Scenario::kNetwork, PaymentIssue::kNetwork);
    preflight(Scenario::kNoStyle, PaymentIssue::kStyle);
    preflight(Scenario::kOtherRoom, PaymentIssue::kMeter);
    preflight(Scenario::kOtherMeter, PaymentIssue::kMeter);
    preflight(Scenario::kNoBalance, PaymentIssue::kBalance);
    preflight(Scenario::kNoReadTime, PaymentIssue::kReadTime);
    preflight(Scenario::kNoSignature, PaymentIssue::kParameters);
    scenario = Scenario::kPay;
    seen.clear();
    assert(electricity_start_payment(method, 1230));
    assert(!electricity_take_payment_status(&status));
    assert(!electricity_can_change_room());
    assert(electricity_take_payment_result(&result) && result.success);
    assert(result.issue == PaymentIssue::kNone && posts == before + 1);
    assert(!result.order_uncertain && strcmp(result.order_id, id) == 0);
    assert(electricity_take_payment_status(&status) && status.channel_confirmed);
    assert(status.state == State::kCredited && result.generation == status.generation);
    assert(seen == std::vector<State>({State::kWaitingForPayment,
                                       State::kChannelPaid, State::kCredited}));
    assert(!electricity_start_payment(method, 1230));
    tick += 60000;
  }
  assert(posts == 2 && reads == 2);
  auto unconfirmed = [&](Scenario s, PaymentIssue issue) {
    scenario = s;
    const unsigned before = posts;
    assert(electricity_start_payment(Method::kWechat, 1230));
    assert(electricity_take_payment_result(&result));
    assert(!result.success && result.order_uncertain && !result.qr_text[0]);
    assert(result.issue == issue);
    assert(posts == before + 1 && reads == 2);
    tick += 60000;
  };
  unconfirmed(Scenario::kConflict, PaymentIssue::kUnfinished);
  unconfirmed(Scenario::kTimeout, PaymentIssue::kSubmissionUnknown);
  unconfirmed(Scenario::kMismatch, PaymentIssue::kGateway);
  unconfirmed(Scenario::kBadEndpoint, PaymentIssue::kQr);
  scenario = Scenario::kCancel;
  assert(electricity_start_payment(Method::kWechat, 1230));
  assert(!electricity_take_payment_result(&result));
  assert(!electricity_take_payment_status(&status));
  assert(!electricity_start_payment_recovery(Method::kWechat, 1230, 1780000000,
                                             id, "R2", 22, true));
  history = R"({"orderInfoList":[{"roomId":"R2","orderId":"A20260101010101001","orderMoney":12.3,"orderState":"CREDITED"},{"orderId":"A20260101010101002","orderMoney":12.3,"orderState":"CREDITED"}]})";
  assert(electricity_start_interrupted_payment_verification(Method::kWechat,
          1230, 1780000000, id, "R1", 22));
  assert(electricity_take_payment_status(&status) && !status.channel_confirmed);
  assert(status.state == State::kVerificationPaused);
  assert(electricity_start_payment_recovery(Method::kWechat, 1230, 1780000000,
                                            id, "R1", 22, true));
  assert(electricity_take_payment_status(&status) && status.channel_confirmed);
  assert(status.state == State::kConfirmationPaused);
  assert(posts == 7 && reads == 4);
  PaymentSession session{};
  session.generation = payment_generation;
  session.room_id = "R1";
  session.order_id = id;
  WiFi.online = false;
  assert(!wait_for_payment_channel(&session));
  assert(electricity_take_payment_status(&status) && !status.channel_confirmed);
  assert(status.state == State::kVerificationPaused && !strcmp(status.order_id, id));
  assert(posts == 7 && reads == 4);
  puts("PASS: offline payment worker, both channels, one POST, cancel, recovery");
}
