// Host-only 480x480 panel. Real screen builders, event callbacks, rendering,
// persistence logic, scheduler and QR encoder. No socket, UART or hardware.
#include <map>
#include <cstring>
#include <ctime>
#include "lvgl.h"
#include "panel_records.h"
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
  void replace(const char *from, const char *to) {
    for (size_t p = 0; (p = find(from, p)) != npos; p += strlen(to))
      std::string::replace(p, strlen(from), to);
  }
};
uint64_t now = 1000;
extern "C" uint32_t millis() { return now; }
int64_t esp_timer_get_time() { return now * 1000; }
enum {
  ESP_OK = 0,
  WL_CONNECTED = 3,
  WIFI_STA = 1,
  WIFI_OFF = 0,
  WIFI_SCAN_FAILED = -2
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

template <typename T>
T constrain(T n, T lo, T hi) { return std::max(lo, std::min(n, hi)); }
size_t strlcpy(char *dst, const char *src, size_t n) {
  if (n) snprintf(dst, n, "%s", src);
  return strlen(src);
}
using Store = std::map<std::string, std::string>;
std::map<std::string, Store> flash;
bool writable = true;
struct Preferences {
  Store *data;
  bool begin(const char *ns, bool ro) {
    if (ro && !flash.count(ns)) return false;
    data = &flash[ns];
    return true;
  }
  void end() {}
  bool isKey(const char *k) { return data->count(k); }
  bool clear() { if (writable) data->clear(); return writable; }
  int getInt(const char *, int d) { return d; }
  float getFloat(const char *, float d) { return d; }
  bool getBool(const char *, bool d) { return d; }
  uint8_t getUChar(const char *, uint8_t d) { return d; }
  String getString(const char *, const char *d) { return d; }
  size_t getBytesLength(const char *k) { return isKey(k) ? data->at(k).size() : 0; }
  size_t getBytes(const char *k, void *dst, size_t n) {
    if (!isKey(k) || getBytesLength(k) != n) return 0;
    memcpy(dst, data->at(k).data(), n);
    return n;
  }
  size_t putBytes(const char *k, const void *src, size_t n) {
    if (!writable) return 0;
    (*data)[k].assign(static_cast<const char *>(src), n);
    return n;
  }
};

using Method = ElectricityPaymentMethod;
using State = ElectricityPaymentState;
using Level = ElectricityLocationLevel;
struct Backend {
  int lists = 0, fetches = 0, orders = 0, recoveries = 0, checks = 0;
  std::string room;
  bool fetching = false, paying = false, querying = false;
  bool balance_ready = false, qr_ready = false, status_ready = false;
  ElectricityLocationResult list{};
  ElectricityResult balance{};
  ElectricityPaymentResult qr{};
  ElectricityPaymentStatus status{};
} api;
struct StatisticsBackend {
  int calls = 0;
  bool running = false, ready = false;
  UsageResult result{};
} stats;
ElectricityError electricity_start_usage(bool history) {
  assert(!stats.running && !stats.ready && !api.paying && !api.fetching && !api.querying);
  stats.result = {};
  strlcpy(stats.result.room, api.room.c_str(), sizeof(stats.result.room));
  stats.result.history = history;
  ++stats.calls;
  stats.running = true;
  return ElectricityError::kNone;
}
bool electricity_usage_running() { return stats.running; }
bool electricity_take_usage(UsageResult *out) {
  if (!stats.ready) return false;
  *out = stats.result;
  stats.ready = false;
  return true;
}
bool electricity_is_fetching() { return api.fetching; }
bool electricity_is_location_querying() { return api.querying; }
bool electricity_is_payment_running() { return api.paying; }
bool electricity_can_start_fetch() { return !api.fetching && !api.querying; }
bool electricity_can_change_room() { return electricity_can_start_fetch() && !api.paying; }
bool electricity_set_room_id(const char *s) {
  api.room = s;
  api.balance_ready = false;  // As with xQueueReset on a room change.
  return true;
}
bool electricity_start_location_query(Level level, const char *parent, int16_t floor) {
  assert(!api.querying);
  ++api.lists;
  api.querying = true;
  api.list = {};
  api.list.success = true;
  api.list.level = level;
  api.list.count = level == Level::kRooms ? 2 : 1;
  auto *item = api.list.items = static_cast<ElectricityLocationItem *>(
      calloc(api.list.count, sizeof(ElectricityLocationItem)));
  if (level == Level::kAreas) {
    strcpy(item->id, "A1"); strcpy(item->label, "A");
  } else if (level == Level::kBuildings) {
    assert(!strcmp(parent, "A1"));
    strcpy(item->id, "B1"); strcpy(item->label, "B");
    item->floor_begin = 3; item->floor_count = 2;
  } else {
    assert(!strcmp(parent, "B1") && floor == 3);
    strcpy(item->id, "TEST301"); strcpy(item->label, "301");
    strcpy(item[1].id, "TEST302"); strcpy(item[1].label, "302");
  }
  return true;
}
bool electricity_take_location_result(ElectricityLocationResult **r) {
  if (!api.querying) return false;
  api.querying = false;
  *r = new ElectricityLocationResult(api.list);
  return true;
}
void electricity_release_location_result(ElectricityLocationResult *p) {
  if (p) { free(p->items); delete p; }
}
bool electricity_start_fetch() {
  assert(electricity_can_start_fetch());
  ++api.fetches;
  api.fetching = true;
  return true;
}
bool electricity_take_result(ElectricityResult *r) {
  if (!api.balance_ready) return false;
  api.balance_ready = api.fetching = false;
  *r = api.balance;
  return true;
}
uint32_t electricity_payment_cooldown_seconds() { return 0; }
bool electricity_start_payment(Method method, uint32_t cents) {
  assert(api.room == "TEST301" && !api.paying && cents == 1234);
  assert(flash["payment"].count("pending1"));
  ++api.orders;
  api.paying = true;
  api.qr = {};
  api.qr.method = method;
  api.qr.amount_cents = cents;
  api.qr.created_at = time(nullptr);
  strcpy(api.qr.room_id, api.room.c_str());
  snprintf(api.qr.order_id, sizeof(api.qr.order_id), "A202601TEST%06d", api.orders);
  strcpy(api.qr.qr_text, "TEST-ONLY-NO-TRANSACTION");
  api.qr.success = true;
  return true;
}
bool electricity_take_payment_result(ElectricityPaymentResult *r) {
  if (!api.qr_ready) return false;
  *r = api.qr;
  api.qr_ready = false;
  return true;
}
bool electricity_take_payment_status(ElectricityPaymentStatus *r) {
  if (!api.status_ready) return false;
  *r = api.status;
  api.status_ready = false;
  return true;
}
void electricity_cancel_payment_monitor() { api.paying = false; }
bool electricity_start_payment_recovery(Method m, uint32_t c, uint64_t created,
     const char *id, const char *room, float) {
  assert(!api.paying && m == api.qr.method && c == 1234);
  assert(created == api.qr.created_at && !strcmp(id, api.qr.order_id) && api.room == room);
  ++api.recoveries;
  return api.paying = true;
}
bool electricity_start_interrupted_payment_verification(Method m, uint32_t c, uint64_t created,
     const char *id, const char *room, float) {
  assert(!api.paying && m == api.qr.method && c == 1234);
  assert(created == api.qr.created_at && !strcmp(id, api.qr.order_id) && api.room == room);
  ++api.checks;
  return api.paying = true;
}
int encodes = 0;
lv_res_t encode(lv_obj_t *obj, const void *s, uint32_t n) {
  ++encodes;
  return lv_qrcode_update(obj, s, n);
}
namespace touch_panel {
lv_point_t point;
bool down;
bool read(int16_t &x, int16_t &y) { x = point.x; y = point.y; return down; }
}
#define lv_qrcode_update encode
#include "ui.inc"
#undef lv_qrcode_update

static lv_color_t frame[480][480];
void flush(lv_disp_drv_t *d, const lv_area_t *a, lv_color_t *pixels) {
  for (int y = a->y1; y <= a->y2; ++y)
    for (int x = a->x1; x <= a->x2; ++x) frame[y][x] = *pixels++;
  lv_disp_flush_ready(d);
}
void screen(const char *name = nullptr) {
  for (int i = 0; i < 8; ++i) { now += 40; lv_timer_handler(); }
  lv_refr_now(nullptr);
  assert(lv_mem_test() == LV_RES_OK);
  if (!name) return;
  FILE *f = fopen((std::string(name) + ".rgb").c_str(), "wb");
  assert(f);
  for (auto &row : frame) for (lv_color_t pixel : row) {
    lv_color32_t c;
    c.full = lv_color_to32(pixel);
    fputc(c.ch.red, f); fputc(c.ch.green, f); fputc(c.ch.blue, f);
  }
  fclose(f);
}
void setup_panel() {
  lv_init();
  static lv_color_t buf[480 * 80];
  static lv_disp_draw_buf_t draw;
  static lv_disp_drv_t driver;
  lv_disp_draw_buf_init(&draw, buf, nullptr, 480 * 80);
  lv_disp_drv_init(&driver);
  driver.hor_res = driver.ver_res = 480;
  driver.draw_buf = &draw;
  driver.flush_cb = flush;
  auto *display = lv_disp_drv_register(&driver);
  lv_disp_set_theme(display, lv_theme_default_init(display, color(kThemeAccent),
                                     color(kThemeSuccess), true, &ui_font_cn_16));
  static lv_indev_drv_t input;
  lv_indev_drv_init(&input);
  input.type = LV_INDEV_TYPE_POINTER;
  input.read_cb = touch_read;
  lv_indev_drv_register(&input);
  create_ui();
  lv_scr_load(main_screen);
  screen("home");
}
using Stage = LocalPaymentStage;

void tap(int16_t x, int16_t y) {
  touch_panel::point = {x, y};
  for (bool down : {true, false}) {
    touch_panel::down = down;
    now += 50;
    lv_timer_handler();
    if (keyboard_dismiss_requested) {
      keyboard_dismiss_requested = false;
      hide_keyboard();
    }
    if (payment_keyboard_dismiss_requested) {
      payment_keyboard_dismiss_requested = false;
      hide_payment_keyboard();
    }
  }
  screen();
}
void tap(lv_obj_t *o) {
  lv_obj_update_layout(o);
  const lv_area_t &a = o->coords;
  assert(!lv_obj_has_state(o, LV_STATE_DISABLED) && lv_obj_is_visible(o));
  tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
}
void select_first(lv_obj_t *o) {
  assert(!lv_obj_has_state(o, LV_STATE_DISABLED));
  lv_dropdown_set_selected(o, 1);
  lv_event_send(o, LV_EVENT_VALUE_CHANGED, nullptr);
}
void lists() {
  now += 250;
  for (int i = 0; i < 4; ++i) poll_room_location();
}
void online() {
  tap(409, 37);
  assert(lv_scr_act() == settings_screen);
  tap(scan_button);
  WiFi.visible[0] = "Panel-Test";
  WiFi.scan_result = 1;
  now += 300; poll_wifi();
  now += 300; poll_wifi();
  assert(scanned_count == 1);
  tap(password_input);
  screen("typing");
  assert(keyboard_is_visible());
  lv_textarea_set_text(password_input, "sample-only");
  lv_event_send(keyboard, LV_EVENT_READY, nullptr);
  now += 300; poll_wifi();
  WiFi.up = true;
  now += 300; poll_wifi();
  assert(wifi_ready() && saved_ssid == "Panel-Test");
  assert(!*lv_textarea_get_text(password_input));
  screen("network");
  tap(55, 39);
  assert(lv_scr_act() == main_screen);
  puts("Wi-Fi scan, on-screen keyboard, save and password field reset: PASS");
}
void aircon() {
  tap(110, 170);
  assert(lv_scr_act() == aircon_screen);
  tap(399, 37);
  assert(lv_scr_act() == aircon_model_screen);
  tap(225, 256);
  screen("pairing");
  assert(aircon_pairing_test_sent && aircon_profile == AirconProfile::kNone);
  tap(aircon_pairing_confirm_button);
  assert(lv_scr_act() == aircon_screen && aircon_power);
  screen("remote");
  tap(60, 34);
  tap(main_aircon_off_button);
  assert(lv_scr_act() == main_screen && !aircon_power);
  puts("IR pairing, confirmation and direct power control: PASS");
}
const char fetched[] = "2026-01-02 18:38:58";
void balance(float yuan, const char *timestamp = fetched) {
  poll_electricity();
  assert(api.fetching);
  api.balance = {};
  api.balance.success = true;
  api.balance.data.balance_yuan = yuan;
  api.balance.data.yesterday_kwh = 1.23;
  strcpy(api.balance.data.last_read, "2026-01-01 12:30");
  strlcpy(api.balance.data.fetched_at, timestamp, sizeof(api.balance.data.fetched_at));
  api.balance_ready = true;
  poll_electricity();
}
void select_room() {
  tap(340, 250);
  assert(lv_scr_act() == electricity_screen);
  tap(electricity_room_button);
  assert(room_screen_open);
  lists();
  tap(room_area_dropdown);
  assert(lv_dropdown_is_open(room_area_dropdown));
  lv_dropdown_close(room_area_dropdown);
  select_first(room_area_dropdown);
  lists();
  select_first(room_building_dropdown);
  select_first(room_floor_dropdown);
  lists();
  select_first(room_number_dropdown);
  assert(api.lists == 3);
  screen("room");
  tap(room_save_button);
  assert(api.room == "TEST301" && !room_screen_open);
  balance(36.50f);
  screen("balance");
  tap(49, 32);
  screen("dashboard");
  tap(345, 184);
  tap(electricity_room_button);
  lists();
  assert(api.lists == 3 && pending_room.room_id == "TEST301");
  tap(64, 37);
  assert(lv_scr_act() == electricity_screen);
  puts("Cold room selection: 3 reads; warm reopen: 0 reads");
  tap(electricity_room_button);
  lists();
  now += RefreshPlan::kRegularMs;
  poll_electricity();
  assert(api.fetching);
  // A completed response in the UI mailbox must survive saving the same
  // room between two consecutive passes of poll_electricity().
  api.fetching = false;
  api.balance_ready = true;
  tap(room_save_button);
  assert(api.balance_ready);
  poll_electricity();
  assert(!api.fetching && !api.balance_ready);
  tap(electricity_refresh_button);
  balance(36.50f);
  puts("Refresh while idle in settings and late result during same-room save: PASS");
}
void refresh_time() {
  auto *stamp = electricity_refresh_time_label;
  assert(!strcmp(lv_label_get_text(stamp), fetched));
  assert(!*lv_label_get_text(balance_status_label));
  tap(electricity_refresh_button);
  poll_electricity();
  assert(api.fetching);
  api.balance = {};
  api.balance.reason = ElectricityError::kNetwork;
  api.balance_ready = true;
  poll_electricity();
  screen("refresh-error");
  assert(!strcmp(lv_label_get_text(stamp), fetched));
  assert(!strcmp(lv_label_get_text(balance_status_label), "网络失败"));

  // Same balance and school readTime, different local retrieval time.
  const char updated[] = "2026-01-02 19:08:58";
  tap(electricity_refresh_button);
  balance(36.50f, updated);
  screen("electricity");
  assert(lv_obj_is_visible(stamp) && !strcmp(lv_label_get_text(stamp), updated));
  assert(!*lv_label_get_text(balance_status_label));
  auto *card = lv_obj_get_parent(stamp);
  auto *heading = lv_obj_get_child(card, 0);
  assert(!strcmp(lv_label_get_text(heading), "刷新时间"));
  for (char32_t ch : U"刷新时间") {
    if (!ch) break;
    lv_font_glyph_dsc_t glyph{};
    assert(lv_font_get_glyph_dsc(lv_obj_get_style_text_font(heading, LV_PART_MAIN),
                                 &glyph, ch, 0) && !glyph.is_placeholder);
  }
  const auto *font = lv_obj_get_style_text_font(stamp, LV_PART_MAIN);
  const auto spacing = lv_obj_get_style_text_letter_space(stamp, LV_PART_MAIN);
  assert(lv_txt_get_width(updated, strlen(updated), font, spacing, LV_TEXT_FLAG_NONE)
         <= lv_obj_get_content_width(stamp));
  assert(stamp->coords.x2 <= card->coords.x2 && stamp->coords.y2 <= card->coords.y2);

  // Restore from flash, including a pre-timestamp record with only last_read.
  lv_label_set_text(stamp, "--");
  load_cached_electricity();
  assert(!strcmp(lv_label_get_text(stamp), updated));
  assert(!strcmp(lv_label_get_text(balance_status_label), "旧数据"));
  panel_records::Reading old{};
  strcpy(old.room, api.room.c_str());
  old.value = api.balance.data;
  memset(old.value.fetched_at, 0, sizeof(old.value.fetched_at));
  assert(store_record("electricity", "reading1", old));
  load_cached_electricity();
  assert(!strcmp(lv_label_get_text(stamp), "--"));
  tap(electricity_refresh_button);
  balance(36.50f, "1970-01-01 08:00:00");
  assert(!strcmp(lv_label_get_text(stamp), "--"));

  // Saving another room must clear the previous timestamp before querying.
  tap(electricity_refresh_button);
  balance(36.50f);
  for (int choice : {2, 1}) {
    assert(!strcmp(lv_label_get_text(stamp), fetched));
    tap(electricity_room_button);
    lists();
    lv_dropdown_set_selected(room_number_dropdown, choice);
    lv_event_send(room_number_dropdown, LV_EVENT_VALUE_CHANGED, nullptr);
    tap(room_save_button);
    assert(api.room == (choice == 2 ? "TEST302" : "TEST301"));
    assert(!strcmp(lv_label_get_text(stamp), "--"));
    balance(36.50f);
  }
  puts("Refresh time, status, glyphs, layout, cache, unsynced clock and room change: PASS");
}

void deliver_stats(bool success = true) {
  assert(stats.running);
  stats.result.success = success;
  stats.result.reason = success ? ElectricityError::kNone : ElectricityError::kNetwork;
  stats.running = false;
  stats.ready = true;
  usage_view::poll();
  screen();
  assert(!stats.ready);
}

void daily_sample() {
  assert(!stats.result.history);
  auto &s = stats.result.series;
  s.end_day = usage::beijing_day(time(nullptr)) - 1;
  int pattern[] = {352, 586, 401, 245, 522, 374, 497, 279, 409, 518};
  for (int i = 0; i < usage::kDays; ++i) {
    const int kwh = pattern[i % 10] + (i * 37) % 99;
    s.days[i] = {kwh, (kwh * 58 + 50) / 100};
  }
}

void statistics() {
  namespace page = usage_view;
  assert(stats.calls == 0);
  int reads = api.fetches;
  const int orders = api.orders;
  // Entering electricity loads data without constructing the chart screen.
  assert(lv_scr_act() == electricity_screen && !page::screen);
  assert(usage_button->coords.y2 < payment_amount_input->coords.y1);
  assert(payment_amount_input->coords.y2 < wechat_pay_button->coords.y1);
  assert(wechat_pay_button->coords.y2 < 468 && alipay_pay_button->coords.y2 < 468);
  tap(payment_amount_input);
  page::poll();
  assert(lv_obj_is_visible(usage_button) && payment_keyboard_is_visible());
  assert(usage_button->coords.y2 < payment_amount_input->coords.y1);
  assert(lv_obj_get_height(lv_obj_get_parent(payment_form_view)) == 136);
  assert(payment_amount_input->coords.y2 < payment_keyboard->coords.y1);
  assert(stats.calls == 0);
  tap(370, 380);
  assert(lv_obj_is_visible(usage_button));
  page::poll();
  assert(stats.running && !stats.result.history && !page::screen);
  screen("card-loading");
  tap(43, 234);
  assert(lv_scr_act() == page::screen);
  page::poll();
  assert(stats.calls == 1 && stats.running && !stats.result.history);
  screen("usage-loading");
  daily_sample();
  deliver_stats();
  screen("usage-week");
  assert(page::current() && page::state.span == 7);
  tap(page::month);
  assert(page::state.span == 30);
  tap(150, 205);
  assert(page::state.selected == 6);
  screen("usage-month");
  tap(page::next);
  assert(page::state.selected == 7);
  touch_panel::down = true;
  for (int x = 75; x <= 440; x += 5) {
    touch_panel::point = {int16_t(x), 193};
    now += 50;
    lv_timer_handler();
    assert(page::state.selected == (x - page::kPlotLeft) * 30 / page::kPlotWidth);
  }
  touch_panel::down = false;
  screen();
  tap(150, 205);
  tap(page::week);
  assert(page::state.selected == 29);
  tap(page::prev);
  assert(page::state.selected == 28);
  tap(page::back);
  assert(lv_scr_act() == electricity_screen && api.fetches == reads);
  page::poll();
  assert(stats.calls == 2 && stats.result.history);
  auto &log = stats.result.orders;
  log.end_day = usage::beijing_day(time(nullptr));
  log.count = 6;
  for (int i = 0; i < 6; ++i) {
    auto &order = log.orders[i];
    order.day = log.end_day - 6 - i * 45;
    order.minute = 580 + i * 143;
    order.cents = 1000 + 500 * (i % 3);
  }
  deliver_stats();
  assert(page::remaining_days() > 0 && page::daily_current() && page::history_current());
  auto month = usage::month_stats(page::state.daily.data, log.end_day);
  if (usage::month_days(log.end_day)) assert(month.avg_kwh > 0 && month.avg_fee > 0);
  assert(!api.orders && stats.calls == 2 && api.fetches == reads);
  char day[11], stamp[32];
  usage::date_text(log.end_day, day);
  snprintf(stamp, sizeof(stamp), "%s 18:38:58", day);
  lv_label_set_text(electricity_refresh_time_label, stamp);
  screen("card");
  auto backup = page::state.orders;
  page::state.orders.orders[0].day = log.end_day;
  page::state.dirty = true;
  page::poll();
  screen("card-recent");
  auto &record = page::state.orders;
  record.count = 1;
  record.orders[0] = {log.end_day - 141, 12345, 720};
  page::state.dirty = true;
  page::poll();
  screen("card-older");
  record = backup;
  page::state.dirty = true;
  page::poll();
  assert(!stats.running);
  tap(440, 296);
  page::poll();
  assert(lv_scr_act() == page::screen && stats.calls == 2 && !stats.running);
  tap(page::toggle);
  page::poll();
  assert(stats.calls == 2 && page::state.history);
  screen("usage-orders");
  tap(page::next);
  assert(page::state.page == 1);
  tap(page::prev);
  assert(page::state.page == 0);
  tap(page::toggle);
  page::poll();
  assert(!page::state.history && stats.calls == 2 && api.fetches == reads);
  now += 6000;
  page::poll();
  tap(page::update);
  page::poll();
  assert(stats.running && !stats.result.history);
  // A scheduled balance read must start while an optional GET is still in flight.
  now += RefreshPlan::kRegularMs;
  poll_electricity();
  ++reads;
  assert(stats.running && api.fetching && api.fetches == reads);
  balance(36.50f);
  deliver_stats(false);
  assert(page::current() && !*lv_label_get_text(balance_status_label));
  screen("usage-error");
  tap(page::back);
  page::reset_room();
  page::balance(36.50f, true);
  tap(usage_button);
  page::poll();
  assert(page::current() && stats.calls == 3);
  assert(page::state.orders.count == 0);
  lv_mem_monitor_t before{}, after{};
  for (int i = 0; i <= 50; ++i) {
    tap(page::month);
    tap(148, 205);
    tap(page::week);
    tap(page::back);
    tap(usage_button);
    page::poll();
    if (!i) lv_mem_monitor(&before);
  }
  lv_mem_monitor(&after);
  assert(before.free_size == after.free_size && stats.calls == 3 && api.fetches == reads);
  printf("50 statistics reopen cycles and drag: PASS. LVGL free %u / %u bytes.\n",
         unsigned(before.free_size), unsigned(after.free_size));
  WiFi.up = false;
  now += 1100;
  page::poll();
  assert(!page::state.online && page::has_data() && !stats.running);
  screen("usage-offline");
  WiFi.up = true;
  now += 1100;
  page::poll();
  assert(page::state.online && stats.calls == 3);
  page::state.daily.data.days[29] = {-1, -1};
  lv_obj_invalidate(page::screen);
  screen("usage-partial");
  tap(page::back);
  tap(usage_button);
  tap(page::toggle);
  page::poll();
  assert(stats.running);
  stats.result.orders.end_day = usage::beijing_day(time(nullptr));
  deliver_stats();
  assert(page::current() && page::state.orders.count == 0);
  screen("usage-empty");
  page::payment_changed();
  assert(!page::current());
  now += 6000;
  page::poll();
  tap(page::update);
  page::poll();
  assert(stats.running && stats.result.history);
  stats.result.orders.end_day = usage::beijing_day(time(nullptr));
  stats.result.orders.count = 1;
  tap(page::back);
  const auto original = electricity_room.room_id;
  electricity_room.room_id = "TEST302";
  page::reset_room();
  deliver_stats();
  assert(page::state.orders.count == 0 && !page::has_data());
  electricity_room.room_id = original;
  page::reset_room();
  assert(lv_scr_act() == electricity_screen && api.orders == orders);
  // The card alone must finish both reads. A hidden card must not start work.
  const int initial = stats.calls;
  page::balance(36.50f, true);
  page::state.restored = true;
  page::poll();
  assert(stats.running && !stats.result.history);
  daily_sample();
  deliver_stats();
  assert(stats.running && stats.result.history);
  stats.result.orders = backup;
  deliver_stats();
  assert(page::history_current() && page::daily_current() && !stats.running);
  for (int i = 0; i < 20; ++i) page::poll();
  assert(stats.calls == initial + 2 && api.orders == orders && api.fetches == reads);
  page::balance(48.50f, true);
  now += 6000;
  tap(payment_amount_input);
  page::poll();
  assert(!stats.running && !page::history_current());
  tap(370, 380);
  page::poll();
  assert(stats.running && stats.result.history);
  deliver_stats(false);
  now += 6000;
  for (int i = 0; i < 20; ++i) page::poll();
  assert(!stats.running && stats.calls == initial + 3);
  assert(!page::history_current());
  page::balance(36.50f, true);
  page::poll();
  assert(stats.running && stats.result.history);
  stats.result.orders = backup;
  deliver_stats();
  assert(page::history_current());
  printf("Card auto-load, cache, keypad, external credit and retry guards: PASS.\n");
  lv_mem_monitor_t report{};
  lv_mem_monitor(&report);
  printf("Usage scope, range, touch, history, disk cache, failure, priority: PASS, LVGL free %u bytes.\n",
         unsigned(report.free_size));
}
void status(State state, bool wrong_room = false) {
  auto &s = api.status;
  s = {};
  s.state = state;
  s.method = api.qr.method;
  s.created_at = api.qr.created_at;
  s.amount_cents = api.qr.amount_cents;
  strcpy(s.order_id, api.qr.order_id);
  strcpy(s.room_id, wrong_room ? "OTHER" : api.qr.room_id);
  if (!wrong_room && (state == State::kCredited || state == State::kExpired ||
      state == State::kConfirmationPaused || state == State::kVerificationPaused))
    api.paying = false;
  api.status_ready = true;
  poll_payment();
}
void restart_session() {
  const int orders = api.orders;
  api.paying = false;
  reset_order_ui();
  set_payment_busy(false);
  electricity_room = {};
  load_electricity_room_settings();
  assert(electricity_room.room_id == api.room);
  electricity_display_has_data = false;
  load_cached_electricity();
  assert(electricity_display_has_data);
  load_cached_payment_order();
  assert(cached_payment_qr.empty() && !payment_qr_available());
  assert(api.orders == orders);
}
void type_amount() {
  tap(payment_amount_input);
  assert(payment_keyboard_is_visible());
  assert(lv_obj_is_visible(usage_button) && payment_amount_input->coords.y2 < 320);
  screen("keypad");
  for (lv_point_t key : {lv_point_t{48, 340}, {145, 340}, {242, 455}, {243, 340}, {48, 380}})
    tap(key.x, key.y);
  tap(370, 380);
  assert(payment_amount_cents() == 1234 && !payment_keyboard_is_visible());
  assert(lv_obj_is_visible(usage_button));
  screen("amount-entered");
}
void submit(lv_obj_t *method) {
  const int before = api.orders;
  lv_textarea_set_text(payment_amount_input, "12.34");
  tap(method);
  assert(payment_dialog == PaymentDialog::kSubmit && api.orders == before);
  tap(payment_confirm_button);
  assert(api.orders == before + 1 && local_payment_stage == Stage::kRequesting);
}
void qr() {
  api.qr_ready = true;
  poll_payment();
  screen();
  assert(payment_qr_available() && lv_obj_is_visible(payment_qr_overlay));
  const auto &record = flash["payment"]["pending1"];
  assert(record.find(api.qr.qr_text) == std::string::npos);
}
void first_payment() {
  type_amount();
  tap(wechat_pay_button);
  assert(payment_dialog == PaymentDialog::kSubmit && api.orders == 0);
  screen("confirm");
  tap(133, 340);
  assert(payment_dialog == PaymentDialog::kNone && api.orders == 0);
  writable = false;
  tap(wechat_pay_button);
  tap(payment_confirm_button);
  assert(api.orders == 0 && local_payment_stage == Stage::kNone);
  screen("payment-error");
  assert(payment_status_label->coords.y2 < wechat_pay_button->coords.y1);
  writable = true;
  submit(wechat_pay_button);
  screen("requesting");
  assert(lv_obj_is_visible(usage_button) && payment_order_view->coords.y1 == 333);
  qr();
  screen("qr");
  // The rendered test symbol needs a white quiet zone on a dark screen.
  assert(frame[65][240].full == lv_color_white().full);
  assert(frame[230][70].full == lv_color_white().full);
  for (int i = 0; i < 60; ++i) {
    now += 1000;
    status(State::kWaitingForPayment);
    lv_timer_handler();
  }
  assert(encodes == 1);
  tap(340, 440);
  assert(!lv_obj_is_visible(payment_qr_overlay));
  screen("waiting");
  assert(lv_obj_is_visible(usage_button) && payment_order_view->coords.y1 == 333);
  assert(lv_obj_get_height(lv_obj_get_parent(payment_order_view)) == 136);
  assert(payment_order_hint->coords.y2 < payment_view_qr_button->coords.y1);
  tap(payment_view_qr_button);
  assert(encodes == 1 && lv_obj_is_visible(payment_qr_overlay));
  status(State::kCredited, true);
  assert(local_payment_stage == Stage::kWaiting);
  status(State::kChannelPaid);
  assert(!lv_obj_is_visible(payment_qr_overlay) && cached_payment_channel_confirmed);
  status(State::kQueryWarning);
  assert(local_payment_stage == Stage::kWarning && !payment_qr_available());
  assert(lv_obj_has_state(payment_view_qr_button, LV_STATE_DISABLED));
  WiFi.up = false;
  now += 250; poll_wifi();
  assert(!wifi_ready());
  restart_session();
  poll_payment();
  screen("offline");
  assert(payment_recovery_pending && !api.recoveries);
  WiFi.up = true;
  now += 250; poll_wifi();
  poll_payment(); poll_payment();
  assert(api.recoveries == 1 && api.orders == 1 && local_payment_stage == Stage::kRecovering);
  status(State::kCredited);
  balance(48.84f);
  assert(flash["payment"].empty() && local_payment_stage == Stage::kCredited);
  screen("credited");
  assert(lv_obj_is_visible(usage_button) && payment_order_view->coords.y1 == 333);
  tap(payment_new_order_button);
  assert(local_payment_stage == Stage::kNone);
  puts("WeChat: cancel, failed save, QR, 60 countdowns + reopen (1 encode), paid, offline, state reload, one read, credit: PASS");
}
void interrupted() {
  submit(alipay_pay_button);
  qr();
  restart_session();
  poll_payment();
  assert(local_payment_stage == Stage::kInterrupted && !api.checks && !api.paying);
  tap(payment_view_qr_button);
  assert(api.checks == 1 && !cached_payment_channel_confirmed);
  status(State::kVerificationPaused);
  assert(local_payment_stage == Stage::kInterrupted);
  tap(payment_view_qr_button);
  assert(api.checks == 2);
  status(State::kCredited);
  assert(local_payment_stage == Stage::kCredited && api.orders == 2);
  balance(61.18f);
  tap(payment_new_order_button);
  submit(wechat_pay_button);
  // Connection lost after the POST, before receiving an order identifier.
  api.qr.success = false;
  api.qr.order_uncertain = true;
  api.qr.order_id[0] = 0;
  api.qr_ready = true;
  poll_payment();
  assert(local_payment_stage == Stage::kUncertain);
  restart_session();
  poll_payment();
  assert(local_payment_stage == Stage::kUncertain && api.orders == 3);
  screen("uncertain");
  tap(payment_new_order_button);
  assert(payment_dialog == PaymentDialog::kStop && !flash["payment"].empty());
  screen("stop");
  tap(payment_confirm_button);
  assert(flash["payment"].empty() && local_payment_stage == Stage::kNone);
  submit(alipay_pay_button);
  api.qr.success = false;
  api.qr.issue = PaymentIssue::kQr;
  api.qr.order_uncertain = true;
  api.qr_ready = true;
  poll_payment();
  assert(local_payment_stage == Stage::kInterrupted && !payment_qr_available());
  screen("qr-error");
  assert(lv_obj_is_visible(usage_button) && strstr(lv_label_get_text(payment_order_hint), "取码失败"));
  tap(payment_view_qr_button);
  status(State::kCredited);
  balance(73.52f);
  tap(payment_new_order_button);
  assert(api.orders == 4);
  puts("Alipay, interrupted session, explicit verification, failure before/after order ID and manual dismissal: PASS");
}
void rejected_before_submission() {
  submit(wechat_pay_button);
  api.paying = false;
  api.qr = {};
  api.qr.issue = PaymentIssue::kStyle;
  api.qr_ready = true;
  poll_payment();
  screen("preflight-error");
  assert(local_payment_stage == Stage::kNone && !payment_qr_available());
  assert(lv_obj_is_visible(usage_button) && flash["payment"].empty());
  assert(strstr(lv_label_get_text(payment_status_label), "未提交"));
  assert(payment_status_label->coords.y2 < wechat_pay_button->coords.y1);
}
void paid_without_exact_school_id() {
  // The single-slot status queue can deliver the pause before the UI sees
  // kChannelPaid. Do not depend on seeing the intermediate event.
  const int before = api.orders, restored = api.recoveries;
  submit(wechat_pay_button);
  api.qr.balance_before_yuan = 73.52f;
  qr();
  status(State::kConfirmationPaused);
  assert(!payment_qr_available() && cached_payment_channel_confirmed);
  assert(!flash["payment"].empty() && !api.paying);
  balance(73.52f);
  assert(!paid_follow_up.balance_increased);
  screen("paid-awaiting-balance");
  assert(usage_view::can_read(now));
  now = paid_follow_up.checked_at + 14999;
  poll_payment();
  assert(api.recoveries == restored);
  now++;
  poll_payment();
  assert(api.recoveries == restored + 1 && local_payment_stage == Stage::kRecovering);
  status(State::kConfirmationPaused);
  balance(74.52f); // A different amount does not match this payment.
  assert(!paid_follow_up.balance_increased);
  restart_session();
  assert(payment_recovery_pending && !paid_follow_up.balance_increased);
  poll_payment();
  assert(api.recoveries == restored + 2 && local_payment_stage == Stage::kRecovering);
  status(State::kConfirmationPaused);
  balance(85.86f);
  assert(paid_follow_up.balance_increased);
  assert(local_payment_stage == Stage::kConfirmationPaused && !flash["payment"].empty());
  assert(strstr(lv_label_get_text(payment_order_state), "余额已增加"));
  assert(!strstr(lv_label_get_text(payment_order_state), "已到账"));
  now += 180000;
  poll_payment();
  assert(!api.paying && api.recoveries == restored + 2 && api.orders == before + 1);
  usage_view::poll();
  assert(stats.running && stats.result.history);
  stats.result.orders.end_day = usage::beijing_day(time(nullptr));
  stats.result.orders.count = 1;
  stats.result.orders.orders[0] = {stats.result.orders.end_day, 1234, 830};
  deliver_stats();
  screen("paid-balance");
  assert(payment_order_hint->coords.y2 < payment_view_qr_button->coords.y1);
  tap(payment_new_order_button);
  assert(payment_dialog == PaymentDialog::kStop && !flash["payment"].empty());
  screen("paid-review");
  tap(payment_confirm_button);
  assert(local_payment_stage == Stage::kNone && flash["payment"].empty());
  assert(api.orders == before + 1);
  puts("Paid without exact school ID: bounded verification, fresh balance, history, recovery and explicit dismissal: PASS");
}
void cycles() {
  lv_mem_monitor_t used{};
  uint32_t free_after_warmup = 0;
  for (int i = 0; i < 50; ++i) {
    submit(i % 2 ? alipay_pay_button : wechat_pay_button);
    qr();
    now += 1801000;
    poll_payment();
    assert(!payment_qr_available() && !lv_obj_is_visible(payment_qr_overlay));
    status(State::kExpired);
    tap(payment_new_order_button);
    assert(local_payment_stage == Stage::kNone);
    lv_mem_monitor(&used);
    if (i == 4) free_after_warmup = used.free_size;
  }
  assert(used.free_size + 256 >= free_after_warmup);
  printf("50 expiry cycles: PASS. LVGL free after warmup / at end: %u / %u bytes.\n",
      free_after_warmup, used.free_size);
}
void week() {
  const int orders = api.orders, fetches = api.fetches;
  for (int i = 0; i < 7 * 48; ++i) {
    now += RefreshPlan::kRegularMs;
    if (i % 48 == 0) {
      WiFi.up = false;
      poll_wifi(); poll_electricity();
      assert(!wifi_ready() && !api.fetching);
      now += 2200; poll_wifi();
      now += 250; poll_wifi();
      WiFi.up = true;
      now += 250; poll_wifi();
      assert(wifi_ready());
    }
    balance(36.5f);
    poll_electricity();
    assert(!api.fetching && api.orders == orders);
    screen();
  }
  assert(api.fetches == fetches + 336);
  puts("Seven simulated days: 7 disconnects, 336 scheduled reads, zero duplicate orders: PASS");
}
int main() {
  setbuf(stdout, nullptr);
  setup_panel();
  online();
  aircon();
  select_room();
  refresh_time();
  statistics();
  first_payment();
  interrupted();
  rejected_before_submission();
  paid_without_exact_school_id();
  cycles();
  week();
}
