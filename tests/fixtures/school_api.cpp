#include <cassert>
#include <ctime>
#include <string>
#include <cstring>
#include <cstdio>
#include <vector>
#include <algorithm>
#include "cJSON.h"
#include "electricity_read_policy.h"
#include "usage_parse.h"
#ifdef NDEBUG
#error Require assertions
#endif
struct String : std::string {
  String() {}
  String(const char *s) : std::string(s) {}
  String(const std::string &s) : std::string(s) {}
  explicit String(int i) : std::string(std::to_string(i)) {}
  explicit String(uint32_t i) : std::string(std::to_string(i)) {}
  bool isEmpty() const { return empty(); }
  void toLowerCase() {
    for (char &c : *this)
      if (c >= 'A' && c <= 'Z') c += 32;
  }
  int indexOf(const char *s) const {
    auto i = find(s);
    return i == npos ? -1 : int(i);
  }
  bool reserve(size_t n) {
    std::string::reserve(n);
    return true;
  }
};
struct {
  template <class... T>
  void printf(T...) {}
} Serial;
void strlcpy(char *dst, const char *s, size_t n) { snprintf(dst, n, "%s", s); }
const char kAccountId[] = "test-only", kPasswordMd5[] = "test-only",
           kSystemId[] = "1";
const char kApiBase[] = "http://fake.invalid";
bool sm3_self_test(String *) { return true; }
bool sm2_encrypt(String, String *out, String *) {
  *out = "dummy";
  return true;
}
static uint32_t tick = UINT32_MAX - 100;
uint32_t millis() { return tick; }
void vTaskDelay(uint32_t n) { tick += n; }
#define pdMS_TO_TICKS(x) (x)
String local_date(time_t) { return "2001-01-01"; }
String local_datetime(time_t) { return "2001-01-02 00:00:00"; }
bool ensure_clock(String *, bool) { return true; }
String url_encode(String s) { return s; }
auto allocate_location_items(size_t n) -> ElectricityLocationItem * {
  return new ElectricityLocationItem[n]{};
}
void heap_caps_free(ElectricityLocationItem *i) { delete[] i; }
enum { WL_CONNECTED = 3, HTTP_CODE_OK = 200 };
struct Radio {
  int status() { return online ? 3 : 1; }
  unsigned localIP() { return ip; }
  bool online = true;
  unsigned ip = 1;
} WiFi;
class WiFiClient {
 public:
  virtual int available() { return 1; }
  virtual uint8_t connected() { return 1; }
};
class StreamString : public String {
 public:
  virtual size_t write(const uint8_t *b, size_t n) {
    append((const char *)b, n);
    return n;
  }
};
struct Response {
  const char *path;
  int status;
  String body;
  uint32_t delay;
};
std::vector<Response> wire;
unsigned passed = 0, logins = 0;
void respond(const char *p, int code, String s = "", uint32_t ms = 0) {
  wire.push_back({p, code, s, ms});
}
void ok(const char *p, const char *s) {
  respond(p, 200, String("{\"Code\":0,\"Data\":{\"Result\":0,") + s + "}}");
}
struct HTTPClient {
  String url, auth;
  Response current{};
  void setConnectTimeout(int) {}
  void setTimeout(int) {}
  void useHTTP10(bool) {}
  void end() {}
  bool begin(WiFiClient &, const String &u) {
    url = u;
    return true;
  }
  bool begin(const String &) {
    assert(false);
    return false;
  }
  void addHeader(const char *, String t) { auth = t; }
  int GET() {
    assert(!wire.empty());
    current = wire.front();
    wire.erase(wire.begin());
    if (url.indexOf(current.path) < 0) {
      printf("unexpected call, expected %s\n", current.path);
      abort();
    }
    if (url.indexOf("SpecialSignIn") >= 0) {
      ++logins;
      assert(auth.empty());
    } else
      assert(auth == "Bearer test");
    ++passed;
    return current.status;
  }
  int getSize() { return int(current.body.size()); }
  int writeToStream(StreamString *out) {
    tick += current.delay;
    return int(
        out->write((const uint8_t *)current.body.data(), current.body.size()));
  }
  String getString() {
    assert(false);
    return "";
  }
};
#include "core.inc"
void signin() { ok("SpecialSignIn", R"("access_Jwt":"test")"); }
void meter() {
  ok("GetRoomMeterInfo",
     R"("meterList":[{"meterId":"x1","conType":"电"}],"roomInfo":{"SumOtherFee":"2.35"})");
}
void balance() {
  ok("GetReserve", R"("remainPower":"17.25","readTime":"2001-01-01")");
}
void daily() { ok("GetMeterDayValue", R"("DayValues":[{"dayValue":"2.5"}])"); }
ElectricityData val{};
void run(bool want, ElectricityError reason = ElectricityError::kNone) {
  val = {};
  ReadContext ctx;
  String error;
  bool got = query_electricity("A", &val, &error, &ctx);
  assert(wire.empty() && got == want);
  if (!got) {
    assert(ctx.reason == reason);
    return;
  }
  assert(val.balance_yuan == 17.25f && val.arrears_yuan == 2.35f);
}
int main() {
  using E = ElectricityError;
  signin();
  meter();
  balance();
  daily();
  run(true);
  assert(val.yesterday_kwh == 2.5f);
  meter();
  balance();
  respond("GetMeterDayValue", 503);
  run(true);
  assert(isnan(val.yesterday_kwh));
  meter();
  respond("GetReserve", 401);
  signin();
  balance();
  daily();
  run(true);
  assert(logins == 2);
  meter();
  respond("GetReserve", 200, "<html>bad gateway</html>");
  balance();
  daily();
  run(true);
  meter();
  respond("GetReserve", 200, "{}", 7501);
  balance();
  daily();
  run(true);
  meter();
  ok("GetReserve", R"("remainPower":"bad")");
  run(false, E::kInvalidBalance);
  meter();
  respond("GetReserve", 500);
  respond("GetReserve", 503);
  run(false, E::kNetwork);
  meter();
  balance();
  ok("GetMeterDayValue", R"("DayValues":[])");
  run(true);
  assert(isnan(val.yesterday_kwh));
  tick += 300001;
  respond("SpecialSignIn", 429);
  respond("SpecialSignIn", 429);
  run(false, E::kRateLimited);
  signin();
  meter();
  balance();
  daily();
  run(true);
  assert(logins == 5);
  WiFi.ip = 2;
  signin();
  meter();
  balance();
  daily();
  run(true);
  assert(logins == 6);
  WiFi.online = false;
  run(false, E::kNetwork);
  WiFi.online = true;
  LocationRequest req{};
  ElectricityLocationResult list{};
  String err;
  using Level = ElectricityLocationLevel;
  auto get = [&](Level lv) {
    ReadContext ctx;
    req.level = lv;
    list = {};
    assert(query_locations(req, &list, &err, &ctx));
    assert(list.count == 1);
    delete[] list.items;
  };
  ok("GetAreaInfo",
     R"("areaInfoList":[{"showindex":0,"AreaID":"1","AreaName":"A"},{"showindex":1,"AreaID":"2","AreaName":"B"}])");
  get(Level::kAreas);
  strcpy(req.parent_id, "1");
  ok("GetArchitectureInfo",
     R"("architectureInfoList":[{"ArchitectureID":"B","ArchitectureName":"B","ArchitectureStorys":3,"ArchitectureBegin":1}])");
  get(Level::kBuildings);
  req.floor = 1;
  strcpy(req.parent_id, "B");
  ok("GetRoomInfo",
     R"("roomInfoList":[{"RoomNo":"001","RoomName":"101"},{"RoomNo":"bad","RoomName":"A\nB"}])");
  get(Level::kRooms);
  cJSON *root = nullptr, *data = nullptr;
  String meter_id;
  ok("GetRoomMeterInfo", R"("meterList":[{"meterId":"water","conType":"水"}])");
  assert(!get_room_meter("A", "test", &root, &data, &meter_id, nullptr, &err));
  ok("GetRoomMeterInfo", R"("meterList":[{"meterId":"M1","conType":"电"},{"meterId":"M2","state":"电表"}])");
  assert(!get_room_meter("A", "test", &root, &data, &meter_id, nullptr, &err));
  respond("GetRoomMeterInfo", 200, R"({"Code":0,"Data":{"Result":0}})", 8000);
  assert(!get_room_meter("A", "test", &root, &data, &meter_id, nullptr, &err));
  respond("GetReserve", 200, R"({"Code":"bad","Data":{"Result":"0"}})");
  assert(!api_get("GetReserve", "", "test", &root, &data, &err));
  respond("GetReserve", 200, R"({"Code":0,"Data":{"Result":0}}extra)");
  assert(!api_get("GetReserve", "", "test", &root, &data, &err));
  assert(wire.empty() && logins == 6);
  // Inconsistent identifiers must not seed a statistics request.
  meter();
  ok("GetReserve", R"("meterId":"different","remainPower":"17.25")");
  daily();
  run(true);
  assert(!latest_usage.room[0]);
  // A valid school response may label the meter only in meterType.
  ok("GetRoomMeterInfo",
     R"("meterList":[{"meterId":"x1","meterType":"电表","conType":"预付费"}],"roomInfo":{"SumOtherFee":"2.35"})");
  balance();
  daily();
  run(true);
  ok("GetRoomMeterInfo",
     R"("meterList":[{"meterId":"w1","meterType":"电子水表"},{"meterId":"x1","meterType":"电"}])");
  assert(get_room_meter("A", "test", &root, &data, &meter_id, nullptr, &err));
  assert(meter_id == "x1");
  cJSON_Delete(root);
  ok("GetRoomMeterInfo", R"("meterList":[{"meterId":"x1","meterType":"电表"},{"meterId":"x2","conType":"电"}])");
  ReadContext ambiguous;
  assert(!get_room_meter("A", "test", &root, &data, &meter_id, nullptr, &err, &ambiguous));
  assert(ambiguous.reason == E::kMeterUnresolved);
  assert(wire.empty() && logins == 6);

  // One statistics call per request, without borrowing or renewing a live
  // login. Midnight in Beijing is still the preceding UTC calendar date.
  const int64_t midnight = 1767283200;  // 2026-01-02 00:00:00 UTC+8
  const UsageSnapshot snapshot = latest_usage;
  assert(!strcmp(snapshot.room, "A") && !strcmp(snapshot.meter, "x1"));
  read_session.token = "different-session";
  tick += electricity_read::kSessionMs + 1;
  const char *series = "GetMeterDayValue?MeterID=x1&startDate=2025-12-03&endDate=2026-01-01";
  const char *history = "GetRoomOrderHistory?RoomID=A&StudentId=&MeterID=x1&startdate=2025-12-04&enddate=2026-01-02";
  UsageResult usage_result{};
  assert(query_usage(snapshot, midnight, &usage_result, [] { return true; }) == E::kOther);
  ok(series, R"("roomId":"B","DayValues":[{"curDayTime":"2026-01-01","dayValue":"2.30","dw":"度"}])");
  assert(query_usage(snapshot, midnight, &usage_result) == E::kInvalidData);
  ok(series, R"("DayValues":[{"curDayTime":"2026-01-01","dayValue":"2.30","dayUseMeony":"1.23","dw":"度"}])");
  assert(query_usage(snapshot, midnight, &usage_result) == E::kNone);
  assert(usage_result.series.days[29].centi_kwh == 230);
  usage_result.history = true;
  ok(history, R"("orderInfoList":[])");
  assert(query_usage(snapshot, midnight, &usage_result) == E::kNone);
  assert(usage_result.orders.count == 0);
  assert(!usage_result.orders.prior.as_of && wire.empty());

  UsageSnapshot card = snapshot;
  card.lookback = true;
  const int32_t today = usage::beijing_day(midnight);
  const char *older = "GetRoomOrderHistory?RoomID=A&StudentId=&MeterID=x1&startdate=2025-09-05&enddate=2025-12-03";
  const char *earlier = "GetMeterDayValue?MeterID=x1&startDate=2025-10-05&endDate=2025-12-02";
  const char *empty = R"("orderInfoList":[])";
  const char *prior_orders = R"("orderInfoList":[
    {"orderTime":"2025-09-05","orderState":"成功","orderMoney":"5.00"},
    {"orderTime":"2025-10-04 18:27","orderState":"成功","orderMoney":"8.90"},
    {"orderTime":"2025-12-02","orderState":"未到账","orderMoney":"9.99"},
    {"orderTime":"2025-12-03","roomId":"B","orderState":"成功","orderMoney":"1"},
    {"orderTime":"2025-12-04","orderState":"成功","orderMoney":"8"}
  ])";
  ok(history, R"("orderInfoList":[{"orderTime":"2025-12-04","orderState":"成功","orderMoney":1}])");
  assert(query_usage(card, midnight, &usage_result) == E::kNone);
  auto &prior = usage_result.orders.prior;
  assert(usage_result.orders.count == 1 && !prior.as_of && wire.empty());
  ok(history, empty);
  ok(older, empty);
  assert(query_usage(card, midnight, &usage_result) == E::kNone);
  assert(!usage_result.orders.count && prior.as_of == today && !prior.last.day);
  ok(history, empty);
  ok(older, R"("orderInfoList":[{"orderTime":"2025-12-02","orderState":"成功","orderMoney":2}])");
  assert(query_usage(card, midnight, &usage_result) == E::kNone);
  assert(prior.last.day == today - 31 && !prior.earlier.count && wire.empty());
  ok(history, empty);
  ok(older, prior_orders);
  ok(earlier, R"("DayValues":[
    {"curDayTime":"2025-10-04","dayValue":99,"dayUseMeony":50},
    {"curDayTime":"2025-10-05","dayValue":1,"dayUseMeony":"0.58"},
    {"curDayTime":"2025-10-31","dayValue":5,"dayUseMeony":3},
    {"curDayTime":"2025-10-31","dayValue":5,"dayUseMeony":3},
    {"curDayTime":"2025-11-02","dayValue":2},
    {"curDayTime":"2025-11-03","dayValue":3,"dayUseMeony":1},
    {"curDayTime":"2025-12-02","dayValue":4,"dayUseMeony":2},
    {"curDayTime":"2025-12-03","dayValue":99,"dayUseMeony":50}
  ])");
  assert(query_usage(card, midnight, &usage_result) == E::kNone);
  assert(!usage_result.orders.count && prior.as_of == today && prior.last.day == today - 90);
  assert(prior.last.minute == 1107 && prior.last.cents == 890);
  assert(prior.earlier.count == 4 && prior.earlier.centi_kwh == 1000);
  assert(prior.earlier.fee_count == 3 && prior.earlier.cents == 358);
  ok(history, empty);
  ok(older, prior_orders);
  respond(earlier, 200, std::string(65537, ' '));
  assert(query_usage(card, midnight, &usage_result) == E::kNone);
  assert(!usage_result.orders.count && prior.last.cents == 890 && !prior.earlier.count);
  ok(history, empty);
  respond(older, 429);
  assert(query_usage(card, midnight, &usage_result) == E::kNone);
  assert(!usage_result.orders.count && !prior.as_of && wire.empty());
  query_prior_credit(card, today, &prior, [] { return true; });
  assert(!prior.as_of && wire.empty());
  respond(history, 429);
  assert(query_usage(card, midnight, &usage_result) == E::kRateLimited && wire.empty());
  respond(history, 401);
  assert(query_usage(snapshot, midnight, &usage_result) == E::kAuthentication);
  respond(history, 429);
  assert(query_usage(snapshot, midnight, &usage_result) == E::kRateLimited);
  respond(history, 200, "{}", 7001);
  assert(query_usage(snapshot, midnight, &usage_result) == E::kNetwork);
  respond(history, 200, std::string(65537, ' '));
  assert(query_usage(snapshot, midnight, &usage_result) == E::kOther);
  assert(query_usage(snapshot, 0, &usage_result) == E::kInvalidData);
  ++WiFi.ip;
  assert(query_usage(snapshot, midnight, &usage_result) == E::kNetwork);
  assert(wire.empty() && logins == 6 && read_session.token == "different-session");
  printf(
      "PASS: %u simulated requests; auth renewal, 429, HTML/timeout, optional "
      "usage, AP loss, cascade, independent statistics\n",
      passed);
}
