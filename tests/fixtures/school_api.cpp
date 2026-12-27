#include <cassert>
#include <ctime>
#include <string>
#include <cstring>
#include <cstdio>
#include <vector>
#include <algorithm>
#include "cJSON.h"
#include "electricity_read_policy.h"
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
  printf(
      "PASS: %u simulated requests; auth renewal, 429, HTML/timeout, optional "
      "usage, AP loss, cascade\n",
      passed);
}
