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
#include "usage_parse.h"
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
  kPay, kConflict, kRootConflict, kResultConflict, kOtherOrderRoom,
  kTimeout, kBadEndpoint, kCancel,
  kClock, kLogin, kLimited, kHttpLimited, kNetwork, kNoStyle, kOtherRoom, kOtherMeter,
  kOtherRoomInfo, kNoBalance, kNoReadTime, kNoSignature,
};
Scenario scenario;
// The signed object, channel response and next form response can contribute
// different fields. A null final page means the channel already contains a QR.
struct Checkout {
  const char *signed_json;
  const char *channel;
  const char *final_page;
};
const char kBoth[] = R"({"channelOrderNo":"A20260101010101001","orderAmount":"12.30"})";
const char kOrder[] = R"({"out_trade_no":"A20260101010101001"})";
const char kAmount[] = R"({"total_amount":12.30})";
const char kOtherOrder[] = R"({"channelOrderNo":"A20260101010101002"})";
const char kOtherAmount[] = R"({"orderAmount":"10.00"})";
const char kWechatQr[] = "weixin://wxpay/mock";
const char kAlipayQr[] = "https://qr.alipay.com/mock";
const char kForm[] = R"(<form action="mock-cashier"></form>)";
const Checkout direct{kBoth, "", nullptr};
Checkout checkout = direct;
String channel_qr;
unsigned form_posts = 0;
String md5_hex(const String &plain) {
  assert(plain.indexOf("&Style=-1&LastReadTime=test&") >= 0);
  return scenario == Scenario::kNoSignature ? "" : std::string(32, '0');
}
struct ReadContext { bool optional = false; };
bool read_online() { return WiFi.status() == WL_CONNECTED; }
String local_date(time_t) { return "2026-01-01"; }
bool ensure_clock(String *, bool = false) { return scenario != Scenario::kClock; }
String url_encode(String s) { return s; }
bool login(String *token, String *error, ReadContext *read = nullptr) {
  assert(locked && read_online() && (!read || read->optional));
  if (scenario == Scenario::kLimited) { *error = "API 429"; return false; }
  *token = "fake";
  return scenario != Scenario::kLogin;
}
bool get_room_meter(String room, String, cJSON **root, cJSON **data,
                    String *meter, String *style, String *, ReadContext *read = nullptr) {
  assert(locked && room == "R1");
  if (!style) assert(read && read->optional);
  *root = *data = cJSON_Parse(scenario == Scenario::kOtherRoom ?
      R"({"RoomID":"R2"})" : R"({"RoomID":"R1"})");
  if (scenario == Scenario::kOtherRoomInfo)
    cJSON_AddItemToObject(*data, "roomInfo", cJSON_Parse(R"({"roomID":"R2"})"));
  *meter = "M1";
  if (style) *style = scenario == Scenario::kNoStyle ? "" : "-1";
  return true;
}
String history;
bool disconnect_on_pay = false;
unsigned posts = 0, reads = 0;
bool api_get(String path, String query, String, cJSON **root, cJSON **data,
             String *error, ReadContext *read = nullptr) {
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
    assert(read && read->optional && query.indexOf("MeterID=M1") >= 0);
    ++reads;
    if (history.isEmpty()) return false;
    *root = cJSON_Parse(history.c_str());
    assert(*root);
    *data = cJSON_GetObjectItemCaseSensitive(*root, "Data");
    if (!*data) *data = *root;
  }
  return *data != nullptr;
}
struct PaymentSession;
bool use_alipay_result(const String &, const String &, PaymentSession *);
bool extract_qr_text(String s, String, String *out) {
  if (!s.endsWith(kWechatQr)) return false;
  *out = kWechatQr;
  return true;
}
String cookie_header_for_url(CookieJar &, String, size_t *) { return ""; }
String absolute_url(String, String next) { return next; }
String find_form(String s) { return s.endsWith(kForm) ? kForm : ""; }
String html_attribute(String tag, String name) {
  assert(tag == R"(<form action="mock-cashier">)" && name == "action");
  return "mock-cashier";
}
String build_form_body(String form) { assert(form == kForm); return "step=2"; }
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
    if (scenario == Scenario::kRootConflict) {
      *payload = R"({"Code":428})";
      return true;
    }
    if (scenario == Scenario::kResultConflict) {
      *payload = R"({"Code":0,"Data":{"Result":"428","Msg":"pending"}})";
      return true;
    }
    String message = String("x|mock|") + checkout.signed_json + "|fake";
    cJSON *msg = cJSON_CreateString(message.c_str());
    char *quoted = cJSON_PrintUnformatted(msg);
    *payload = R"({"Code":0,"Data":{"Result":0,)";
    if (scenario == Scenario::kOtherOrderRoom) *payload += R"("RoomId":"R2",)";
    *payload += String(R"("Msg":)") + quoted + "}}";
    cJSON_free(quoted);
    cJSON_Delete(msg);
  } else if (ajax) {
    assert(!locked && status);
    if (disconnect_on_pay) WiFi.online = false;
    *status = 200;
    *payload = method == "POST" ?
        R"({"json":"{\"resp_code\":\"00\",\"transStatus\":\"00\"}"})" :
        R"({"tradeStatus":"TRADE_SUCCESS"})";
  } else if (url == "mock") {
    assert(locked && method == "POST");
    assert(scenario == Scenario::kPay || scenario == Scenario::kBadEndpoint);
    assert(body == String("json=") + checkout.signed_json + "&signature=fake");
    payload->clear();
    *final_url = "https://pay.whu.edu.cn/test";
  } else if (url == "mock-cashier") {
    assert(locked && method == "POST" && body == "step=2" && checkout.final_page);
    ++form_posts;
    *payload = String(checkout.final_page) + "\n" + channel_qr;
    *final_url = "mock-cashier";
  } else {
    assert(locked && method == "POST" && url.endsWith("payGateway_web"));
    channel_qr = body.indexOf("WxPay") >= 0 ? kWechatQr : kAlipayQr;
    *payload = String(checkout.channel) + "\n";
    *payload += checkout.final_page ? kForm : channel_qr.c_str();
    *final_url = "mock-channel";
  }
  return true;
}
time_t clock_fixture(void *) { return 1780000000; }
#define time clock_fixture
#include "payment.inc"
#undef time
bool use_alipay_result(const String &payload, const String &, PaymentSession *session) {
  if (!payload.endsWith(kAlipayQr)) return false;
  session->qr_text = kAlipayQr;
  session->channel_referer = "mock-cashier";
  session->channel_query_url = "mock-alipay";
  return true;
}

int main() {
  const char *id = "A20260101010101001";
  const char credited[] = R"({"orderInfoList":[{"roomId":"R1","meterId":"M1","orderId":"A20260101010101001","orderMoney":"12.30","orderState":"CREDITED"}]})";
  const char unverified[] = R"({"orderInfoList":[
    {"orderId":"A20260101010101001","orderMoney":"12.30","orderState":"已下发"},
    {"orderId":"school-20260101010101","orderMoney":"12.30","orderState":"已下发"},
    {"orderId":"A20260101010101002","orderMoney":12.3,"orderState":"CREDITED"},
    {"orderId":"A20260101010101001","orderMoney":11.3,"orderState":"CREDITED"},
    {"roomId":"R1","RoomId":"R2","orderId":"A20260101010101001","orderMoney":12.3,"orderState":"CREDITED"},
    {"meterID":"M2","orderId":"A20260101010101001","orderMoney":12.3,"orderState":"CREDITED"}
  ]})";
  history = credited;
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
    preflight(Scenario::kOtherRoomInfo, PaymentIssue::kMeter);
    preflight(Scenario::kOtherMeter, PaymentIssue::kMeter);
    preflight(Scenario::kNoBalance, PaymentIssue::kBalance);
    preflight(Scenario::kNoReadTime, PaymentIssue::kReadTime);
    preflight(Scenario::kNoSignature, PaymentIssue::kParameters);
    auto attempt = [&](Scenario s, Checkout pages, PaymentIssue expected) {
      scenario = s;
      checkout = pages;
      seen.clear();
      const unsigned orders = posts, previous_reads = reads, forms = form_posts;
      assert(electricity_start_payment(method, 1230));
      assert(!electricity_take_payment_status(&status));
      assert(!electricity_can_change_room());
      assert(electricity_take_payment_result(&result) && result.issue == expected);
      assert(result.method == method && result.amount_cents == 1230);
      if (expected == PaymentIssue::kNone) {
        assert(result.success && !result.order_uncertain && !strcmp(result.order_id, id));
        assert(!strcmp(result.qr_text, method == Method::kWechat ? kWechatQr : kAlipayQr));
        assert(form_posts == forms + (pages.final_page ? 1 : 0));
        assert(electricity_take_payment_status(&status) && status.channel_confirmed);
        assert(status.state == State::kCredited && result.generation == status.generation);
        assert(seen == std::vector<State>({State::kWaitingForPayment,
                                          State::kChannelPaid, State::kCredited}));
        assert(reads == previous_reads + 1);
      } else {
        assert(!result.success && result.order_uncertain && !result.qr_text[0]);
        if (expected == PaymentIssue::kGateway) assert(!result.order_id[0]);
        assert(seen.empty() && reads == previous_reads);
      }
      assert(!electricity_start_payment(method, 1230));
      assert(posts == orders + 1);
      tick += 60000;
    };
    auto accepted = [&](Checkout pages) { attempt(Scenario::kPay, pages, PaymentIssue::kNone); };
    auto rejected = [&](Checkout pages) { attempt(Scenario::kPay, pages, PaymentIssue::kGateway); };
    accepted(direct);
    accepted({"{}", kBoth, nullptr});
    // The school reference is not the channel's order ID. The next page
    // carries both verified fields in the form, and only the last has a QR.
    const char handoff[] = R"({"orderno":"school-reference","feename":"test"})";
    accepted({handoff, kBoth, ""});
    rejected({handoff, kAmount, ""});
    accepted({"{}", kOrder, "var payAmt = '12.30';"});
    accepted({"{}", kAmount, kOrder});
    accepted({kOrder, "", kAmount});
    accepted({kAmount, kOrder, nullptr});
    accepted({R"({"roomId":"R1","MeterID":"M1"})", kBoth, kOrder});

    // A syntactically valid QR cannot supply missing evidence, and a later
    // contradictory page must invalidate even a previously complete order.
    rejected({"{}", "", nullptr});
    rejected({"{}", kOrder, nullptr});
    rejected({"{}", "", kAmount});
    rejected({kOrder, "", ""});
    rejected({kOtherAmount, kOrder, nullptr});
    rejected({kBoth, kOtherOrder, nullptr});
    rejected({kBoth, "", kOtherAmount});
    rejected({"{}", kBoth, kOtherOrder});
    rejected({"{}", kBoth, kOtherAmount});
    rejected({R"({"RoomID":"R2"})", kBoth, nullptr});
    rejected({R"({"meterId":"M2"})", kBoth, nullptr});
    rejected({R"({"roomId":"R1","roomID":"R2"})", kBoth, nullptr});
    rejected({R"({"MeterID":"M1","MeterID":"M2"})", kBoth, nullptr});
    attempt(Scenario::kConflict, direct, PaymentIssue::kUnfinished);
    attempt(Scenario::kRootConflict, direct, PaymentIssue::kUnfinished);
    attempt(Scenario::kResultConflict, direct, PaymentIssue::kUnfinished);
    attempt(Scenario::kOtherOrderRoom, direct, PaymentIssue::kGateway);
    attempt(Scenario::kTimeout, direct, PaymentIssue::kSubmissionUnknown);
    attempt(Scenario::kBadEndpoint, direct, PaymentIssue::kQr);
  }
  // After the channel confirms, the worker gets at most one history read.
  // Even lost Wi-Fi or a failed GET must leave the balance API available.
  auto paid_but_unverified = [&](const char *reply, bool drop_wifi) {
    scenario = Scenario::kPay;
    checkout = direct;
    history = reply;
    disconnect_on_pay = drop_wifi;
    seen.clear();
    const unsigned orders = posts, checks = reads;
    const uint32_t start = millis();
    assert(electricity_start_payment(Method::kWechat, 1230));
    assert(electricity_take_payment_result(&result) && result.success);
    assert(electricity_take_payment_status(&status) && status.channel_confirmed);
    assert(status.state == State::kConfirmationPaused && !strcmp(status.order_id, id));
    assert(seen == std::vector<State>({State::kWaitingForPayment,
                                      State::kChannelPaid, State::kConfirmationPaused}));
    assert(posts == orders + 1 && reads == checks + (disconnect_on_pay ? 0 : 1));
    assert(millis() == start && !locked && electricity_can_change_room());
    WiFi.online = true;
    disconnect_on_pay = false;
    tick += 60000;
  };
  paid_but_unverified(unverified, false);
  paid_but_unverified("", false);
  paid_but_unverified(credited, true);

  const unsigned before_cancel = posts;
  scenario = Scenario::kCancel;
  assert(electricity_start_payment(Method::kWechat, 1230));
  assert(!electricity_take_payment_result(&result));
  assert(!electricity_take_payment_status(&status));
  assert(!electricity_start_payment_recovery(Method::kWechat, 1230, 1780000000,
                                             id, "R2", 22));
  scenario = Scenario::kPay;
  auto verify = [&](const String &reply, bool paid, State expected) {
    history = reply;
    const unsigned checks = reads;
    const uint32_t start = millis();
    assert(paid ? electricity_start_payment_recovery(Method::kWechat, 1230,
                      1780000000, id, "R1", 22)
                : electricity_start_interrupted_payment_verification(Method::kWechat,
                      1230, 1780000000, id, "R1", 22));
    assert(!electricity_take_payment_result(&result));
    assert(electricity_take_payment_status(&status) && status.state == expected);
    assert(status.channel_confirmed == (paid || expected == State::kCredited));
    assert(posts == before_cancel + 1 && reads == checks + 1);
    assert(millis() == start && !locked && electricity_can_change_room());
  };
  verify(unverified, false, State::kVerificationPaused);
  verify(unverified, true, State::kConfirmationPaused);
  verify("", false, State::kVerificationPaused);
  verify(String(R"({"RoomID":"R2","Data":)") + credited + "}",
         true, State::kConfirmationPaused);
  verify(R"({"Data":{"MeterID":"M2","orderInfoList":[
    {"orderId":"A20260101010101001","orderMoney":12.3,"orderState":"CREDITED"}
  ]}})", true, State::kConfirmationPaused);
  verify(credited, true, State::kCredited);
  const unsigned after_recovery = reads;
  PaymentSession session{};
  session.generation = payment_generation;
  session.room_id = "R1";
  session.order_id = id;
  WiFi.online = false;
  assert(!wait_for_payment_channel(&session));
  assert(electricity_take_payment_status(&status) && !status.channel_confirmed);
  assert(status.state == State::kVerificationPaused && !strcmp(status.order_id, id));
  assert(posts == before_cancel + 1 && reads == after_recovery);
  puts("PASS: both channels, one school POST, scoped single credit check, cancel, recovery");
}
