#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <string>
#include <algorithm>
#include "room_lists.h"
#include "refresh_plan.h"
#include "wifi_recovery.h"
#ifdef NDEBUG
#error Assertions are required
#endif
struct String : std::string {
  String() {}
  String(const char *s) : std::string(s) {}
  String(std::string s) : std::string(s) {}
  explicit String(int i) : std::string(std::to_string(i)) {}
  bool isEmpty() const { return empty(); }
  bool reserve(size_t n) {
    std::string::reserve(n);
    return true;
  }
};
struct lv_obj_t {
  String text;
  unsigned index = 0;
  bool disabled = false;
};
#define WIDGET(x)     \
  lv_obj_t x##_value; \
  lv_obj_t *x = &x##_value;
WIDGET(room_area_dropdown)
WIDGET(room_building_dropdown) WIDGET(room_floor_dropdown)
    WIDGET(room_number_dropdown) WIDGET(room_save_button)
        WIDGET(room_status_label) WIDGET(electricity_room_screen)
            WIDGET(electricity_screen) WIDGET(electricity_refresh_button)
                WIDGET(balance_status_label) WIDGET(home_power_hint)
                    WIDGET(connect_button) WIDGET(scan_button) enum {
                      LV_PART_MAIN,
                      LV_STATE_DISABLED,
                      LV_SCR_LOAD_ANIM_FADE_ON,
                      LV_EVENT_VALUE_CHANGED,
                      LV_EVENT_CLICKED,
                      kThemeWarning,
                      kThemeSuccess,
                      kThemeInfo,
                      kThemeDanger,
                      kThemeTextMuted
                    };
using lv_event_t = int;
lv_event_t click = LV_EVENT_CLICKED, changed = LV_EVENT_VALUE_CHANGED;
int lv_event_get_code(lv_event_t *e) { return *e; }
void lv_dropdown_set_options(lv_obj_t *w, const char *v) {
  w->text = v;
  w->index = 0;
}
void lv_dropdown_set_options_static(lv_obj_t *w, const char *v) {
  lv_dropdown_set_options(w, v);
}
void lv_dropdown_set_selected(lv_obj_t *w, unsigned i) {
  assert(i <= std::count(w->text.begin(), w->text.end(), '\n'));
  w->index = i;
}
unsigned lv_dropdown_get_selected(lv_obj_t *w) { return w->index; }
void lv_obj_add_state(lv_obj_t *w, int) { w->disabled = true; }
void lv_obj_clear_state(lv_obj_t *w, int) { w->disabled = false; }
void lv_label_set_text(lv_obj_t *w, const char *s) { w->text = s; }
void lv_obj_set_style_text_color(lv_obj_t *, int, int) {}
int color(int n) { return n; }
void set_button_enabled(lv_obj_t *w, bool b) { w->disabled = !b; }
void set_button_text(lv_obj_t *w, const char *s) { w->text = s; }
void hide_keyboard() {}
void hide_payment_keyboard() {}
void close_payment_qr_overlay() {}
void lv_scr_load_anim(lv_obj_t *, int, int, int, bool) {}

// Control the radio and clock from the fixture, never touch the network.
WIDGET(network_dropdown)
WIDGET(password_input)
String password_hint;
bool lv_dropdown_is_open(lv_obj_t *) { return false; }
void lv_dropdown_close(lv_obj_t *) {}
void lv_textarea_set_text(lv_obj_t *w, const char *text) { w->text = text; }
const char *lv_textarea_get_text(lv_obj_t *w) { return w->text.c_str(); }
void lv_textarea_set_placeholder_text(lv_obj_t *, const char *s) {
  password_hint = s;
}
uint64_t now = 1000;
uint32_t millis() { return now; }
int64_t esp_timer_get_time() { return now * 1000; }
enum {
  ESP_OK = 0,
  WL_CONNECTED = 3,
  WIFI_STA = 1,
  WIFI_OFF = 0,
  WIFI_SCAN_FAILED = -2,
  kMaxNetworks = 20
};
struct IP {
  uint32_t n = 1;
  operator uint32_t() const { return n; }
  String toString() { return "192.0.2.1"; }
};
struct wifi_ap_record_t {
  unsigned char ssid[33];
};
struct Radio {
  bool up = false;
  IP ip;
  String ap;
  String password, visible[5];
  int scan_result = -1;
  int joins = 0, resets = 0;
  int status() { return up ? WL_CONNECTED : 0; }
  void mode(int m) {
    if (m == WIFI_OFF) {
      ++resets;
      up = false;
    }
  }
  void disconnect(bool off, bool erase) {
    assert(!off && !erase);
    up = false;
  }
  void begin(const char *s, const char *p) {
    ap = s;
    password = p;
    ++joins;
  }
  int scanNetworks(bool async, bool) {
    assert(async);
    return -1;
  }
  int scanComplete() { return scan_result; }
  String SSID(int i) { return visible[i]; }
  void scanDelete() {}
  IP localIP() { return ip; }
} WiFi;
bool missing_ap = false;
int esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap) {
  if (missing_ap) return 1;
  strcpy((char *)ap->ssid, WiFi.ap.c_str());
  return ESP_OK;
}
void esp_wifi_scan_stop() {}
void refresh_wifi_indicators() {}
void set_wifi_status(const String &, int, int) {}
String sanitized_ssid(String s) { return s; }
int wifi_writes = 0;
bool wifi_store_ok = true;
std::string network_record;
struct Preferences {
  bool begin(const char *, bool) { return true; }
  void end() {}
  bool isKey(const char *) { return !network_record.empty(); }
  String getString(const char *key, const char *) {
    return !strcmp(key, "ssid") ? "fixture" : "previous";
  }
  size_t getBytes(const char *, void *dst, size_t size) {
    if (network_record.size() != size) return 0;
    memcpy(dst, network_record.data(), size);
    return size;
  }
  size_t putBytes(const char *, const void *src, size_t size) {
    if (!wifi_store_ok) return 0;
    ++wifi_writes;
    network_record.assign(static_cast<const char *>(src), size);
    return size;
  }
};

// Fake the asynchronous worker, preserving exclusive ownership and transfers.
using L = ElectricityLocationLevel;
using I = ElectricityLocationItem;
using R = ElectricityLocationResult;
R *reply = nullptr;
rooms::Key flight;
int queries = 0, released = 0, created = 0, saved = 0, invalidations = 0,
    fetches = 0;
bool paying = false, busy = false, fetching = false,
     payment_recovery_pending = false;
bool has_balance = false, valid_balance = false;
String applied_room;
bool electricity_start_location_query(L l, const char *parent, int16_t floor) {
  assert(!busy && !paying && !fetching && !reply);
  assert(flight.set(l, parent, floor));
  busy = true;
  ++queries;
  return true;
}
bool electricity_take_location_result(R **r) {
  if (!reply) return false;
  *r = reply;
  reply = nullptr;
  busy = false;
  return true;
}
void electricity_release_location_result(R *r) {
  if (r) {
    ++released;
    delete[] r->items;
    delete r;
  }
}
bool electricity_is_location_querying() { return busy; }
bool electricity_is_fetching() { return fetching; }
bool electricity_is_payment_running() { return paying; }
bool electricity_can_change_room() { return !busy && !fetching && !paying; }
bool payment_order_is_active() { return paying; }
bool electricity_set_room_id(const char *id) {
  if (!electricity_can_change_room()) return false;
  applied_room = id;
  return true;
}
bool room_store_ok = true;
bool save_electricity_room_settings() {
  if (!room_store_ok) return false;
  ++saved;
  return true;
}
void refresh_electricity_room_button() {}
void invalidate_electricity_cache() { ++invalidations; }
bool electricity_can_start_fetch() { return !paying && !busy && !fetching; }
bool electricity_start_fetch() {
  assert(electricity_can_start_fetch());
  ++fetches;
  fetching = true;
  return true;
}
bool electricity_take_result(ElectricityResult *r) {
  if (!has_balance) return false;
  *r = {};
  r->success = valid_balance;
  r->reason =
      valid_balance ? ElectricityError::kNone : ElectricityError::kNetwork;
  fetching = false;
  has_balance = false;
  return true;
}
void apply_electricity_data(const ElectricityData &);
#include "actual.inc"
void apply_electricity_data(const ElectricityData &) {
  electricity_display_has_data = true;
  set_balance_status("已更新", false);
}

void choose(lv_obj_t *w, unsigned index, void (*cb)(lv_event_t *)) {
  assert(!w->disabled);
  lv_dropdown_set_selected(w, index);
  cb(&changed);
}
void poll(unsigned dt = 5) {
  now += dt;
  poll_room_location();
}
void radio(unsigned dt = 200) {
  now += dt;
  poll_wifi();
}
void deliver(std::initializer_list<I> data,
             ElectricityError err = ElectricityError::kNone) {
  assert(busy && !reply);
  ++created;
  reply = new R{};
  reply->level = flight.level;
  reply->reason = err;
  reply->success = err == ElectricityError::kNone;
  reply->count = data.size();
  reply->items = new I[data.size()];
  std::copy(data.begin(), data.end(), reply->items);
  poll();
}
void expect(L level, const char *parent = "", int floor = 0) {
  assert(busy && flight.level == level && strcmp(flight.parent, parent) == 0 &&
         flight.floor == floor);
}
void reopen() {
  show_electricity_room_event(&click);
  poll();
  poll();
  poll();
}
void cold() {
  load_wifi_credentials();
  set_dropdown_to_saved_network();
  assert(saved_ssid == "fixture" && saved_password == "previous");
  assert(password_input->text.empty());
  start_connection(saved_ssid, saved_password, false);
  radio();
  WiFi.up = true;
  radio();
  assert(wifi_ready());
  show_electricity_room_event(&click);
  poll();
  expect(L::kAreas);
  deliver({{"A", "Area one"}, {"B", "Area two"}});
  assert(!busy && room_area_dropdown->index == 0 &&
         room_building_dropdown->disabled && room_save_button->disabled);
  choose(room_area_dropdown, 2, room_area_changed_event);
  poll(120);
  choose(room_area_dropdown, 1, room_area_changed_event);
  poll(179);
  assert(!busy);
  poll(1);
  expect(L::kBuildings, "A");
  deliver({{"A1", "Hall one", -1, 4}, {"A2", "Hall two", 1, 3}});
  assert(!busy && room_floor_dropdown->disabled);
  choose(room_building_dropdown, 1, room_building_changed_event);
  assert(room_floor_dropdown->text == "请选择\n-1\n1\n2\n3");
  choose(room_floor_dropdown, 2, room_floor_changed_event);
  poll(180);
  expect(L::kRooms, "A1", 1);
  choose(room_floor_dropdown, 3, room_floor_changed_event);
  poll(180);
  const int old = released;
  deliver({{"stale", "101"}});
  expect(L::kRooms, "A1", 2);
  assert(released == old + 1 && room_save_button->disabled &&
         room_number_dropdown->disabled);
  deliver({{"A201", "201"}, {"A202", "202"}});
  assert(!busy && room_number_dropdown->index == 0 &&
         room_save_button->disabled);
  choose(room_number_dropdown, 2, room_number_changed_event);
  assert(!room_save_button->disabled && pending_room.room_id == "A202");
  paying = true;
  save_electricity_room_event(&click);
  assert(!saved && applied_room.empty());
  paying = false;
  room_store_ok = false;
  save_electricity_room_event(&click);
  assert(!saved && applied_room.empty() && room_screen_open && !invalidations);
  room_store_ok = true;
  save_electricity_room_event(&click);
  assert(saved == 1 && applied_room == "A202" && invalidations == 1 &&
         !room_screen_open);
  assert(electricity_refresh.due(millis()));
  poll_electricity();
  assert(fetching && fetches == 1);
  valid_balance = has_balance = true;
  poll_electricity();
  assert(!fetching);
  puts("PASS cold/debounce/floor race/save guard/initial refresh");
}
void warm() {
  int q = queries;
  reopen();
  assert(q == queries && room_number_dropdown->index == 2 &&
         !room_save_button->disabled);
  choose(room_floor_dropdown, 4, room_floor_changed_event);
  poll(190);
  expect(L::kRooms, "A1", 3);
  deliver({}, ElectricityError::kNetwork);
  assert(!room_floor_dropdown->disabled && room_save_button->disabled);
  reload_room_options_event(&click);
  poll();
  expect(L::kRooms, "A1", 3);
  load_screen(electricity_screen);
  const int old = released;
  deliver({{"late", "301"}});
  assert(released == old + 1 && !room_screen_open &&
         electricity_room.room_id == "A202");
  q = queries;
  reopen();
  assert(q == queries && room_number_dropdown->index == 2 &&
         !room_save_button->disabled);
  choose(room_area_dropdown, 2, room_area_changed_event);
  assert(room_building_dropdown->disabled && room_floor_dropdown->disabled &&
         room_number_dropdown->disabled && room_save_button->disabled);
  poll(180);
  expect(L::kBuildings, "B");
  choose(room_area_dropdown, 1, room_area_changed_event);
  poll();
  assert(!room_building_dropdown->disabled &&
         room_building_dropdown->index == 0);
  deliver({{"B1", "Unrelated", 1, 3}});
  assert(room_building_items[0].id == String("A1"));
  load_screen(electricity_screen);
  reopen();
  save_electricity_room_event(&click);
  assert(saved == 1 && invalidations == 1 && !room_screen_open);
  puts("PASS warm restore/late after exit/area race/cache save");
}
void recovery() {
  missing_ap = true;
  radio();
  assert(!wifi_ready() && balance_status_label->text == "离线数据");
  const int q = queries;
  reopen();
  assert(q == queries && pending_room.room_id == "A202");
  reload_room_options_event(&click);
  poll();
  assert(q == queries && !room_save_button->disabled &&
         pending_room.room_id == "A202");
  poll_electricity();
  assert(!fetching);
  missing_ap = false;
  WiFi.up = false;
  radio(2000);
  radio();
  assert(WiFi.joins == 2 && !wifi_writes);
  WiFi.up = true;
  WiFi.ip.n = 0;
  radio();
  assert(!wifi_ready());
  WiFi.ip.n = 1;
  radio();
  assert(wifi_ready());
  poll_electricity();
  assert(!fetching);
  load_screen(electricity_screen);
  poll_electricity();
  assert(fetches == 2 && fetching);
  show_electricity_room_event(&click);
  reload_room_options_event(&click);
  poll();
  poll();
  poll();
  reload_room_options_event(&click);
  poll();
  assert(!busy && room_requests.pending);
  valid_balance = false;
  has_balance = true;
  poll_electricity();
  poll();
  expect(L::kAreas);
  deliver({{"A", "Renamed"}});
  expect(L::kBuildings, "A");
  deliver({{"A1", "Updated", -1, 4}});
  expect(L::kRooms, "A1", 2);
  deliver({{"different-id", "202"}});
  assert(pending_room.room_id.empty() && room_save_button->disabled &&
         room_number_dropdown->index == 0);
  puts(
      "PASS link loss/DHCP/refresh priority/offline cached reopen/no label "
      "fallback");
}
void cooldown() {
  reload_room_options_event(&click);
  poll();
  expect(L::kAreas);
  deliver({}, ElectricityError::kRateLimited);
  assert(room_save_button->disabled);
  const int q = queries;
  reload_room_options_event(&click);
  poll();
  assert(q == queries && !room_requests.pending);
  poll(120000);
  reload_room_options_event(&click);
  poll();
  expect(L::kAreas);
  deliver({});
  assert(room_save_button->disabled && !room_requests.pending);
  areas.clear();
  buildings.clear();
  floors.clear();
  assert(released == created);
  puts("PASS rate limit/empty response/released all mock results");
}
void manual_failure() {
  load_screen(electricity_screen);
  start_connection("new", "", true);
  assert(connect_button->disabled && scan_button->disabled && !wifi_ready());
  radio();
  WiFi.up = true;
  WiFi.ap = "fixture";
  radio();
  assert(!wifi_ready() && !wifi_writes);
  radio(20000);
  assert(!wifi_ready() && !wifi_writes && !connect_button->disabled &&
         !scan_button->disabled);
  scan_running = true;
  scan_started_at = millis();
  refresh_wifi_controls();
  int previous = WiFi.joins;
  radio(2500);
  assert(scan_running && WiFi.joins == previous);
  start_connection("forbidden", "", true);
  assert(scan_running && !save_pending_credentials);
  radio(18000);
  assert(!scan_running && pending_ssid == "fixture");
  radio();
  assert(WiFi.joins == previous + 1 && WiFi.ap == "fixture");
  WiFi.up = true;
  radio();
  assert(wifi_ready() && !wifi_writes);
  poll_electricity();
  assert(fetching);
  int requests = fetches;
  WiFi.up = false;
  radio();
  WiFi.up = true;
  radio();
  assert(wifi_ready());
  has_balance = true;
  valid_balance = false;
  poll_electricity();
  assert(!fetching);
  radio(1999);
  poll_electricity();
  assert(!fetching);
  radio(1);
  poll_electricity();
  assert(fetches == requests + 1 && fetching);
  puts(
      "PASS wrong network rejected/retry waits for scan/late balance failure "
      "after restored link");
}
void wifi_ui() {
  const int joins = WiFi.joins;
  connect_selected_network();
  assert(wifi_ready() && WiFi.joins == joins && !wifi_writes);
  start_connection(saved_ssid, saved_password, false);
  WiFi.visible[0] = "new";
  WiFi.visible[1] = "fixture";
  WiFi.visible[2] = "new";
  WiFi.visible[3] = "guest";
  WiFi.scan_result = 4;
  start_scan();
  assert(scan_running && connect_button->disabled && password_input->disabled);
  radio();
  radio();
  assert(!scan_running && scanned_count == 3 && !scan_button->disabled);
  choose(network_dropdown, 1, network_changed_event);
  password_input->text = "new-test";
  std::swap(WiFi.visible[0], WiFi.visible[3]);
  WiFi.visible[2] = "";
  start_scan();
  radio();
  radio();
  assert(network_dropdown->index == 2 && password_input->text == "new-test");
  choose(network_dropdown, 1, network_changed_event);
  assert(password_input->text.empty());
  connect_selected_network();
  radio();
  assert(WiFi.ap == "guest" && WiFi.password.empty() && !wifi_writes);
  WiFi.up = true;
  radio();
  assert(wifi_writes == 1 && saved_ssid == "guest" && saved_password.empty());
  const auto previous = network_record;
  choose(network_dropdown, 2, network_changed_event);
  password_input->text = "new-test";
  connect_selected_network();
  radio();
  wifi_store_ok = false;
  WiFi.up = true;
  radio();
  assert(wifi_ready() && !wifi_saved_to_flash && network_record == previous);
  assert(password_input->text.empty());
  wifi_store_ok = true;
  connect_selected_network();
  assert(wifi_saved_to_flash && wifi_writes == 2 && wifi_ready());
  saved_ssid = saved_password = "";
  load_wifi_credentials();
  assert(saved_ssid == "new" && saved_password == "new-test");
  puts("PASS scan override/selection/password isolation/atomic Wi-Fi save");
}

int main() {
  setbuf(stdout, nullptr);
  cold();
  warm();
  recovery();
  cooldown();
  manual_failure();
  wifi_ui();
}
