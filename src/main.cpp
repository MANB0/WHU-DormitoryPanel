#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <ir_Coolix.h>
#include <ir_Midea.h>
#include <lvgl.h>
#include <extra/libs/qrcode/lv_qrcode.h>
#include <math.h>

#include "electricity_client.h"
#include "panel_records.h"
#include "refresh_plan.h"
#include "room_lists.h"
#include "silent_serial.h"
#include "touch_panel.h"
#include "wifi_recovery.h"

LV_FONT_DECLARE(ui_font_cn_16);

namespace {

constexpr uint16_t kScreenWidth = 480;
constexpr uint16_t kScreenHeight = 480;
constexpr uint8_t kBacklightPin = 38;
constexpr uint8_t kIrTransmitPin = 43;
constexpr uint8_t kMaxNetworks = 20;
constexpr uint32_t kPaymentQrLifetimeSeconds = 30UL * 60UL;

// Unified dark theme. Keep surfaces slightly blue instead of pure black so
// cards, fields and pressed states remain distinguishable on the IPS panel.
constexpr uint32_t kThemeBackground = 0x0F172A;
constexpr uint32_t kThemeSurface = 0x1B2336;
constexpr uint32_t kThemeSurfaceAlt = 0x1E293B;
constexpr uint32_t kThemePressed = 0x334155;
constexpr uint32_t kThemeBorder = 0x475569;
constexpr uint32_t kThemeText = 0xF8FAFC;
constexpr uint32_t kThemeTextMuted = 0xCBD5E1;
constexpr uint32_t kThemeTextSubtle = 0x94A3B8;
constexpr uint32_t kThemeAccent = 0x0284C7;
constexpr uint32_t kThemeAccentPressed = 0x0369A1;
constexpr uint32_t kThemeInfo = 0x7DD3FC;
constexpr uint32_t kThemeSuccess = 0x4ADE80;
constexpr uint32_t kThemeWarning = 0xFBBF24;
constexpr uint32_t kThemeDanger = 0xF87171;

Arduino_ESP32RGBPanel *rgb_bus = new Arduino_ESP32RGBPanel(
    39, 48, 47,              // CS, SCK, SDA (ST7701 command bus)
    18, 17, 16, 21,          // DE, VSYNC, HSYNC, PCLK
    11, 12, 13, 14, 0,       // R0..R4
    8, 20, 3, 46, 9, 10,     // G0..G5
    4, 5, 6, 7, 15);         // B0..B4

Arduino_ST7701_RGBPanel *display = new Arduino_ST7701_RGBPanel(
    rgb_bus, GFX_NOT_DEFINED, 0, true, kScreenWidth, kScreenHeight,
    st7701_type1_init_operations, sizeof(st7701_type1_init_operations), true,
    10, 8, 50,               // Horizontal front porch, pulse, back porch
    10, 8, 20);              // Vertical front porch, pulse, back porch

lv_disp_draw_buf_t draw_buffer;
lv_disp_drv_t display_driver;

lv_obj_t *main_screen = nullptr;
lv_obj_t *aircon_screen = nullptr;
lv_obj_t *aircon_model_screen = nullptr;
lv_obj_t *electricity_screen = nullptr;
lv_obj_t *electricity_room_screen = nullptr;
lv_obj_t *settings_screen = nullptr;

lv_obj_t *main_wifi_chip = nullptr;
lv_obj_t *settings_wifi_chip = nullptr;
lv_obj_t *network_dropdown = nullptr;
lv_obj_t *password_input = nullptr;
lv_obj_t *keyboard = nullptr;
lv_obj_t *scan_button = nullptr;
lv_obj_t *connect_button = nullptr;
lv_obj_t *wifi_status_panel = nullptr;
lv_obj_t *wifi_status_label = nullptr;
lv_obj_t *home_balance_value = nullptr;
lv_obj_t *home_usage_value = nullptr;
lv_obj_t *home_power_hint = nullptr;
lv_obj_t *balance_status_label = nullptr;
lv_obj_t *electricity_balance_value = nullptr;
lv_obj_t *electricity_usage_value = nullptr;
lv_obj_t *electricity_arrears_value = nullptr;
lv_obj_t *electricity_refresh_time_label = nullptr;
lv_obj_t *electricity_refresh_button = nullptr;
lv_obj_t *payment_amount_input = nullptr;
lv_obj_t *payment_keyboard = nullptr;
lv_obj_t *wechat_pay_button = nullptr;
lv_obj_t *alipay_pay_button = nullptr;
lv_obj_t *payment_status_label = nullptr;
lv_obj_t *payment_qr_overlay = nullptr;
lv_obj_t *payment_qr_object = nullptr;
lv_obj_t *payment_qr_title = nullptr;
lv_obj_t *payment_qr_hint = nullptr;
lv_obj_t *payment_form_view = nullptr;
lv_obj_t *payment_order_view = nullptr;
lv_obj_t *payment_order_title = nullptr;
lv_obj_t *payment_order_state = nullptr;
PaymentIssue payment_issue = PaymentIssue::kNone;
lv_obj_t *payment_order_hint = nullptr;
lv_obj_t *payment_view_qr_button = nullptr;
lv_obj_t *payment_new_order_button = nullptr;
lv_obj_t *payment_confirm_overlay = nullptr;
lv_obj_t *payment_confirm_text = nullptr;
lv_obj_t *payment_confirm_title = nullptr;
lv_obj_t *payment_confirm_button = nullptr;
lv_obj_t *main_aircon_status_label = nullptr;
lv_obj_t *main_aircon_on_button = nullptr;
lv_obj_t *main_aircon_off_button = nullptr;
lv_obj_t *aircon_pairing_view = nullptr;
lv_obj_t *aircon_unpaired_view = nullptr;
lv_obj_t *aircon_control_view = nullptr;
lv_obj_t *aircon_pairing_profile_label = nullptr;
lv_obj_t *aircon_pairing_status_label = nullptr;
lv_obj_t *aircon_pairing_confirm_button = nullptr;
lv_obj_t *aircon_control_profile_label = nullptr;
lv_obj_t *aircon_control_state_label = nullptr;
lv_obj_t *aircon_power_on_button = nullptr;
lv_obj_t *aircon_power_off_button = nullptr;
lv_obj_t *aircon_mode_buttons[4]{};
lv_obj_t *aircon_temperature_label = nullptr;
lv_obj_t *room_area_dropdown = nullptr;
lv_obj_t *room_building_dropdown = nullptr;
lv_obj_t *room_floor_dropdown = nullptr;
lv_obj_t *room_number_dropdown = nullptr;
lv_obj_t *room_save_button = nullptr;
lv_obj_t *room_status_label = nullptr;
lv_obj_t *electricity_room_button = nullptr;
lv_obj_t *usage_button = nullptr;

namespace usage_view {
void balance(float yuan, bool fresh);
void reset_room();
void payment_changed();
}

enum class AirconProfile : uint8_t {
  kNone = 0,
  kMidea = 1,
  kCoolix = 2,
};

enum class AirconMode : uint8_t {
  kCool = 0,
  kHeat = 1,
  kFan = 2,
  kDry = 3,
};

AirconProfile aircon_profile = AirconProfile::kNone;
AirconProfile aircon_pairing_profile = AirconProfile::kMidea;
AirconMode aircon_mode = AirconMode::kCool;
bool aircon_power = false;
uint8_t aircon_temperature = 26;
bool aircon_pairing_test_sent = false;
bool temperature_pending = false;
uint32_t temperature_changed_at = 0;

IRMideaAC midea_aircon(kIrTransmitPin);
IRCoolixAC coolix_aircon(kIrTransmitPin);

String scanned_ssids[kMaxNetworks];
uint8_t scanned_count = 0;
bool scan_running = false;
bool scan_start_pending = false;
uint32_t scan_started_at = 0;

WifiRecovery wifi_recovery;
String pending_ssid;
String pending_password;
bool save_pending_credentials = false;
String saved_ssid;
String saved_password;
String password_ssid;
bool wifi_saved_to_flash = true;

bool wifi_ready() {
  return wifi_recovery.connected() && WiFi.status() == WL_CONNECTED;
}

bool touch_was_pressed = false;
bool keyboard_dismiss_requested = false;
bool payment_keyboard_dismiss_requested = false;
RefreshPlan electricity_refresh;
bool electricity_display_has_data = false;
bool room_screen_open = false;
rooms::Requests room_requests;
rooms::Cache<1> areas;
rooms::Cache<3> buildings;
rooms::Cache<6> floors;
uint32_t cached_payment_amount_cents = 0;
ElectricityPaymentMethod cached_payment_method =
    ElectricityPaymentMethod::kWechat;
String cached_payment_qr;
ElectricityPaymentMethod pending_payment_method =
    ElectricityPaymentMethod::kWechat;
uint32_t pending_payment_amount_cents = 0;
uint64_t cached_payment_created_at = 0;
float cached_payment_balance_before_yuan = NAN;
String cached_payment_order_id;
String cached_payment_room_id;
uint32_t payment_qr_received_ms = 0;
bool payment_qr_encoded = false;
bool payment_storage_failed = false;
bool payment_check_pending = false;
bool payment_recovery_pending = false;
bool cached_payment_channel_confirmed = false;
panel_records::PaidFollowUp paid_follow_up;
bool payment_cancel_pending = false;
uint32_t payment_last_ui_tick_ms = 0;

struct ElectricityRoomConfig {
  String area_name;
  String area_id;
  String building_name;
  String building_id;
  int16_t floor = 3;
  String room_name;
  String room_id;

  ElectricityRoomConfig() = default;
  ElectricityRoomConfig(const char *area, const char *area_identifier,
                        const char *building,
                        const char *building_identifier, int16_t floor_value,
                        const char *room, const char *room_identifier)
      : area_name(area),
        area_id(area_identifier),
        building_name(building),
        building_id(building_identifier),
        floor(floor_value),
        room_name(room),
        room_id(room_identifier) {}
};

ElectricityRoomConfig electricity_room{
    "请选择", "", "请选择", "", 0, "请选择房间", ""};
ElectricityRoomConfig pending_room = electricity_room;
ElectricityLocationItem *room_area_items = nullptr;
ElectricityLocationItem *room_building_items = nullptr;
ElectricityLocationItem *room_number_items = nullptr;
uint16_t room_area_count = 0;
uint16_t room_building_count = 0;
uint16_t room_number_count = 0;
int16_t room_floor_values[32]{};
uint8_t room_floor_count = 0;

enum class LocalPaymentStage : uint8_t {
  kNone,
  kRequesting,
  kWaiting,
  kChannelPaid,
  kCredited,
  kExpired,
  kWarning,
  kRecovering,
  kConfirmationPaused,
  kInterrupted,
  kUncertain,
};

LocalPaymentStage local_payment_stage = LocalPaymentStage::kNone;
enum class PaymentDialog : uint8_t { kNone, kSubmit, kStop };
PaymentDialog payment_dialog = PaymentDialog::kNone;
LocalPaymentStage payment_dialog_stage = LocalPaymentStage::kNone;
String payment_dialog_room;

lv_color_t color(uint32_t hex) { return lv_color_hex(hex); }

void keyboard_event(lv_event_t *event);
void payment_keyboard_event(lv_event_t *event);
void payment_view_qr_event(lv_event_t *event);
void payment_new_order_event(lv_event_t *event);
void payment_confirm_event(lv_event_t *event);
void payment_confirm_cancel_event(lv_event_t *event);
void hide_keyboard();
void set_button_enabled(lv_obj_t *button, bool enabled);
void set_button_text(lv_obj_t *button, const char *text);
void set_payment_status(const char *text, uint32_t foreground);
void render_payment_view();
void reset_order_ui();
bool clear_persisted_payment_order();
void render_aircon_view();
void poll_room_location();

const char *aircon_profile_name(AirconProfile profile) {
  switch (profile) {
    case AirconProfile::kMidea:
      return "美的标准（RG57/RG66）";
    case AirconProfile::kCoolix:
      return "Coolix（RG52/RG51）";
    default:
      return "尚未匹配";
  }
}

const char *aircon_mode_name(AirconMode mode) {
  switch (mode) {
    case AirconMode::kCool:
      return "制冷";
    case AirconMode::kHeat:
      return "制热";
    case AirconMode::kFan:
      return "送风";
    case AirconMode::kDry:
      return "除湿";
  }
  return "制冷";
}

void load_aircon_settings() {
  Preferences preferences;
  if (!preferences.begin("aircon", true)) return;
  uint8_t state[4]{};
  if (preferences.isKey("state_v1") &&
      preferences.getBytes("state_v1", state, sizeof(state)) == sizeof(state) &&
      state[0] >= static_cast<uint8_t>(AirconProfile::kMidea) &&
      state[0] <= static_cast<uint8_t>(AirconProfile::kCoolix) &&
      state[1] <= static_cast<uint8_t>(AirconMode::kDry) &&
      state[2] >= 17 && state[2] <= 30 && state[3] <= 1) {
    aircon_profile = static_cast<AirconProfile>(state[0]);
    aircon_mode = static_cast<AirconMode>(state[1]);
    aircon_temperature = state[2];
    aircon_power = state[3] != 0;
    preferences.end();
    return;
  }
  // Read the previous firmware's individual keys without writing at boot.
  const uint8_t stored_profile = preferences.getUChar("profile", 0);
  if (stored_profile >= static_cast<uint8_t>(AirconProfile::kMidea) &&
      stored_profile <= static_cast<uint8_t>(AirconProfile::kCoolix)) {
    aircon_profile = static_cast<AirconProfile>(stored_profile);
  }
  aircon_power = preferences.getBool("power", false);
  aircon_temperature =
      constrain(preferences.getUChar("temp", 26), uint8_t{17}, uint8_t{30});
  const uint8_t stored_mode = preferences.getUChar("mode", 0);
  if (stored_mode <= static_cast<uint8_t>(AirconMode::kDry)) {
    aircon_mode = static_cast<AirconMode>(stored_mode);
  }
  preferences.end();
}

bool save_aircon_settings(AirconProfile profile, AirconMode mode,
                          uint8_t temperature, bool power) {
  // One NVS update keeps the profile and the command together.
  const uint8_t state[] = {static_cast<uint8_t>(profile), static_cast<uint8_t>(mode),
                           temperature, static_cast<uint8_t>(power)};
  Preferences preferences;
  if (!preferences.begin("aircon", false)) return false;
  const bool ok = preferences.putBytes("state_v1", state, sizeof(state)) == sizeof(state);
  preferences.end();
  return ok;
}

template <class T>
bool read_record(Preferences &prefs, const char *key, T *record) {
  return prefs.getBytesLength(key) == sizeof(T) &&
         prefs.getBytes(key, record, sizeof(T)) == sizeof(T);
}

template <class T>
bool store_record(const char *ns, const char *key, const T &record) {
  Preferences prefs;
  if (!prefs.begin(ns, false)) return false;
  const bool saved = prefs.putBytes(key, &record, sizeof(record)) == sizeof(record);
  prefs.end();
  return saved;
}

void load_electricity_room_settings() {
  Preferences prefs;
  if (!prefs.begin("room", true)) return;
  panel_records::Room room{};
  if (prefs.isKey("selection1")) {
    if (!read_record(prefs, "selection1", &room)) return;
  } else if (prefs.getBool("complete", true)) {
    // Fallback for the old separate keys. A failed upgrade never replaces
    // the last valid selection with a partially written set of fields.
    if (!panel_records::copy(room.area, prefs.getString("area", "").c_str()) ||
        !panel_records::copy(room.area_id, prefs.getString("area_id", "").c_str()) ||
        !panel_records::copy(room.building, prefs.getString("building", "").c_str()) ||
        !panel_records::copy(room.building_id, prefs.getString("build_id", "").c_str()) ||
        !panel_records::copy(room.name, prefs.getString("room", "").c_str()) ||
        !panel_records::copy(room.id, prefs.getString("room_id", "").c_str())) return;
    room.floor = prefs.getInt("floor", 0);
  }
  prefs.end();
  if (!room.valid()) return;
  electricity_room = ElectricityRoomConfig(room.area, room.area_id, room.building,
      room.building_id, room.floor, room.name, room.id);
  pending_room = electricity_room;
}

bool save_electricity_room_settings() {
  panel_records::Room room{};
  room.floor = pending_room.floor;
  return panel_records::copy(room.area, pending_room.area_name.c_str()) &&
         panel_records::copy(room.area_id, pending_room.area_id.c_str()) &&
         panel_records::copy(room.building, pending_room.building_name.c_str()) &&
         panel_records::copy(room.building_id, pending_room.building_id.c_str()) &&
         panel_records::copy(room.name, pending_room.room_name.c_str()) &&
         panel_records::copy(room.id, pending_room.room_id.c_str()) &&
         room.valid() && store_record("room", "selection1", room);
}

void refresh_electricity_room_button() {
  if (electricity_room_button == nullptr) return;
  char label[64];
  if (electricity_room.room_id.isEmpty() || electricity_room.room_name.length() > 10) {
    strlcpy(label, "房间设置", sizeof(label));
  } else {
    snprintf(label, sizeof(label), "%s · 设置",
             electricity_room.room_name.c_str());
  }
  set_button_text(electricity_room_button, label);
}

uint8_t midea_mode(AirconMode mode) {
  switch (mode) {
    case AirconMode::kHeat:
      return kMideaACHeat;
    case AirconMode::kFan:
      return kMideaACFan;
    case AirconMode::kDry:
      return kMideaACDry;
    case AirconMode::kCool:
    default:
      return kMideaACCool;
  }
}

uint8_t coolix_mode(AirconMode mode) {
  switch (mode) {
    case AirconMode::kHeat:
      return kCoolixHeat;
    case AirconMode::kFan:
      return kCoolixFan;
    case AirconMode::kDry:
      return kCoolixDry;
    case AirconMode::kCool:
    default:
      return kCoolixCool;
  }
}

void send_aircon_state(AirconProfile profile, AirconMode mode,
                        uint8_t temperature, bool power) {
  if (profile == AirconProfile::kMidea) {
    midea_aircon.stateReset();
    midea_aircon.setUseCelsius(true);
    midea_aircon.setMode(midea_mode(mode));
    midea_aircon.setTemp(temperature, true);
    midea_aircon.setFan(kMideaACFanAuto);
    midea_aircon.setPower(power);
    midea_aircon.send();
  } else if (profile == AirconProfile::kCoolix) {
    coolix_aircon.stateReset();
    coolix_aircon.setMode(coolix_mode(mode));
    coolix_aircon.setTemp(temperature);
    coolix_aircon.setFan(mode == AirconMode::kDry
                             ? kCoolixFanAuto0
                             : kCoolixFanAuto);
    coolix_aircon.setPower(power);
    coolix_aircon.send();
  }
}

void send_current_aircon_command() {
  temperature_pending = false;
  send_aircon_state(aircon_profile, aircon_mode, aircon_temperature, aircon_power);
  save_aircon_settings(aircon_profile, aircon_mode, aircon_temperature, aircon_power);
}

void initialize_aircon_ir() {
  // Serial is intentionally replaced by SilentSerialSink before this point,
  // so UART0 never claims GPIO43 in the application firmware.
  pinMode(kIrTransmitPin, OUTPUT);
  digitalWrite(kIrTransmitPin, LOW);
  midea_aircon.begin();
  coolix_aircon.begin();
  digitalWrite(kIrTransmitPin, LOW);
}

void set_electricity_refresh_text(const char *text) {
  set_button_text(electricity_refresh_button, text);
}

// These short, fixed messages are all present in the bundled LVGL font.
// Do not expose server responses, school identifiers or tokens on the panel.
const char *query_error_text(ElectricityError reason) {
  switch (reason) {
    case ElectricityError::kUnconfigured: return "未配置账号";
    case ElectricityError::kAuthentication: return "账号校验失败";
    case ElectricityError::kNetwork: return "网络失败";
    case ElectricityError::kInvalidData: return "数据无效";
    case ElectricityError::kMeterUnresolved: return "电表未确认";
    case ElectricityError::kInvalidBalance: return "余额无效";
    case ElectricityError::kRateLimited: return "稍后重试";
    default: return "查询失败";
  }
}

void set_balance_status(const char *message, bool warning) {
  lv_label_set_text(balance_status_label, message);
  lv_obj_set_style_text_color(balance_status_label,
                              color(warning ? kThemeWarning : kThemeSuccess),
                              LV_PART_MAIN);
  lv_label_set_text(home_power_hint,
                    warning && electricity_display_has_data
                        ? "旧数据 · 查看详情" : "查看电费详情");
  lv_obj_set_style_text_color(home_power_hint,
                              color(warning ? kThemeWarning : kThemeInfo),
                              LV_PART_MAIN);
}

void show_electricity_data(const ElectricityData &data) {
  char value[48];
  snprintf(value, sizeof(value), "%.2f", data.balance_yuan);
  lv_label_set_text(home_balance_value, value);
  // Reserve space on the right for the estimate, including large balances.
  const size_t digits = strlen(value);
  lv_obj_set_style_text_font(electricity_balance_value,
      digits <= 7 ? &lv_font_montserrat_20 :
      digits <= 8 ? &lv_font_montserrat_16 : &lv_font_montserrat_14, LV_PART_MAIN);
  lv_label_set_text(electricity_balance_value, value);
  if (isfinite(data.yesterday_kwh)) {
    snprintf(value, sizeof(value), "昨日用量\n%.2f 度", data.yesterday_kwh);
    lv_label_set_text(home_usage_value, value);
    snprintf(value, sizeof(value), "%.2f", data.yesterday_kwh);
    lv_label_set_text(electricity_usage_value, value);
  } else {
    lv_label_set_text(home_usage_value, "昨日用量\n--.-- 度");
    lv_label_set_text(electricity_usage_value, "--.--");
  }
  if (isfinite(data.arrears_yuan)) {
    snprintf(value, sizeof(value), "%.2f", data.arrears_yuan);
    lv_label_set_text(electricity_arrears_value, value);
  } else {
    lv_label_set_text(electricity_arrears_value, "--.--");
  }
  // Use the timestamp paired with this balance, including when restoring NVS.
  // A legacy reading or an unsynchronised clock has no usable refresh time.
  const char *stamp = data.fetched_at;
  const bool has_time = strlen(stamp) == 19 && strncmp(stamp, "2023-", 5) >= 0;
  lv_label_set_text(electricity_refresh_time_label, has_time ? stamp : "--");
  electricity_display_has_data = true;
}

void load_cached_electricity() {
  if (electricity_room.room_id.isEmpty()) return;
  Preferences prefs;
  if (!prefs.begin("electricity", true)) return;
  panel_records::Reading last{};
  if (prefs.isKey("reading1")) {
    if (!read_record(prefs, "reading1", &last)) return;
  } else if (prefs.getBool("valid", false)) {
    if (!panel_records::copy(last.room, prefs.getString("room_id", "").c_str())) return;
    last.value.balance_yuan = prefs.getFloat("balance", NAN);
    last.value.yesterday_kwh = prefs.getFloat("usage", NAN);
    last.value.arrears_yuan = prefs.getFloat("arrears", NAN);
  }
  prefs.end();
  if (!last.valid(electricity_room.room_id.c_str())) return;
  show_electricity_data(last.value);
  usage_view::balance(last.value.balance_yuan, false);
  set_balance_status("旧数据", true);
}

void load_cached_payment_order() {
  Preferences prefs;
  if (!prefs.begin("payment", true)) return;
  panel_records::Order record{};
  if (!prefs.isKey("pending1")) {
    // Legacy orders lack a room ID. Never attach them to a new room.
    if (!prefs.getBool("valid", false)) return;
    const uint8_t stage = prefs.getUChar("stage", 0);
    if (!stage || stage == static_cast<uint8_t>(LocalPaymentStage::kCredited) ||
        stage == static_cast<uint8_t>(LocalPaymentStage::kExpired)) return;
    local_payment_stage = LocalPaymentStage::kUncertain;
  } else if (!read_record(prefs, "pending1", &record) ||
             !record.matches_room(electricity_room.room_id.c_str())) {
    local_payment_stage = LocalPaymentStage::kUncertain;
  } else {
    cached_payment_room_id = record.room;
    cached_payment_amount_cents = record.cents;
    cached_payment_method = record.method;
    cached_payment_created_at = record.created_at;
    cached_payment_balance_before_yuan = record.previous_balance;
    if (!record.verifiable(electricity_room.room_id.c_str())) {
      local_payment_stage = LocalPaymentStage::kUncertain;
    } else {
      cached_payment_order_id = record.id;
      cached_payment_channel_confirmed =
          record.progress == panel_records::Progress::kChannelPaid;
      // A paid order gets one bounded read after Wi-Fi returns. No automatic
      // resubmission, no QR/cookie replay and no resumption of channel polling.
      payment_recovery_pending = cached_payment_channel_confirmed;
      local_payment_stage = payment_recovery_pending
          ? LocalPaymentStage::kConfirmationPaused : LocalPaymentStage::kInterrupted;
    }
  }
  prefs.end();
  render_payment_view();
}

void apply_electricity_data(const ElectricityData &data) {
  show_electricity_data(data);
  usage_view::balance(data.balance_yuan, true);
  if (cached_payment_channel_confirmed && !payment_recovery_pending &&
      local_payment_stage == LocalPaymentStage::kConfirmationPaused &&
      cached_payment_room_id == electricity_room.room_id && !electricity_refresh.superseded()) {
    paid_follow_up.observe(cached_payment_balance_before_yuan,
                           data.balance_yuan, cached_payment_amount_cents);
    render_payment_view();
  }
  panel_records::Reading last{};
  last.value = data;
  const bool saved = panel_records::copy(last.room, electricity_room.room_id.c_str()) &&
                     last.valid(electricity_room.room_id.c_str()) &&
                     store_record("electricity", "reading1", last);
  set_balance_status(saved ? "" : "未保存", !saved);
}

void invalidate_electricity_cache() {
  usage_view::reset_room();
  // A completed order or a partially entered amount belongs to the old room.
  reset_order_ui();
  lv_textarea_set_text(payment_amount_input, "");
  set_payment_status("", kThemeTextMuted);
  set_button_enabled(electricity_refresh_button, true);
  Preferences preferences;
  if (preferences.begin("electricity", false)) {
    preferences.clear();
    preferences.end();
  }
  electricity_display_has_data = false;
  electricity_refresh.clear();
  set_balance_status("", false);
  if (home_balance_value != nullptr) lv_label_set_text(home_balance_value, "--.--");
  if (home_usage_value != nullptr) {
    lv_label_set_text(home_usage_value, "昨日用量\n--.-- 度");
  }
  if (electricity_balance_value != nullptr) {
    lv_label_set_text(electricity_balance_value, "--.--");
  }
  if (electricity_usage_value != nullptr) {
    lv_label_set_text(electricity_usage_value, "--.--");
  }
  if (electricity_arrears_value != nullptr) {
    lv_label_set_text(electricity_arrears_value, "--.--");
  }
  if (electricity_refresh_time_label != nullptr) {
    lv_label_set_text(electricity_refresh_time_label, "--");
  }
}

void queue_refresh_after_wifi() {
  if (!electricity_room.room_id.isEmpty()) electricity_refresh.connected(millis());
}

void request_electricity_refresh() {
  if (electricity_room.room_id.isEmpty()) {
    set_electricity_refresh_text("设置房间");
    return;
  }
  electricity_refresh.request(millis());
  if (!wifi_ready()) {
    set_electricity_refresh_text("请联网");
  } else if (!electricity_can_start_fetch() || electricity_refresh.limited(millis())) {
    set_electricity_refresh_text("稍后刷新");
  }
}

void poll_electricity() {
  ElectricityResult result{};
  const uint32_t now = millis();
  if (electricity_take_result(&result)) {
    set_button_enabled(electricity_refresh_button, true);
    if (result.success && isfinite(result.data.balance_yuan)) {
      apply_electricity_data(result.data);
      if (!wifi_ready()) set_balance_status("离线数据", true);
      electricity_refresh.success(now);
      set_electricity_refresh_text("刷新");
    } else {
      electricity_refresh.failure(now, result.reason == ElectricityError::kRateLimited,
                                  result.reason == ElectricityError::kUnconfigured ||
                                  result.reason == ElectricityError::kAuthentication);
      set_balance_status(query_error_text(result.reason), true);
      set_electricity_refresh_text("重试");
    }
  }

  // Give the cascade priority, but don't suspend the saved room indefinitely
  // when the user leaves the settings page open.
  const bool editing = room_screen_open && (room_requests.pending ||
      room_requests.active || now - room_requests.selected_at < 60000UL);
  if (!electricity_refresh.due(now) || electricity_room.room_id.isEmpty() ||
      editing || payment_recovery_pending || !wifi_ready() ||
      !electricity_can_start_fetch()) return;
  if (!electricity_start_fetch()) {
    electricity_refresh.failure(now);
    set_balance_status("稍后重试", true);
    set_electricity_refresh_text("重试");
    return;
  }
  electricity_refresh.started();
  set_button_enabled(electricity_refresh_button, false);
  set_electricity_refresh_text("查询中");
}

void set_label_font(lv_obj_t *object) {
  lv_obj_set_style_text_font(object, &ui_font_cn_16, LV_PART_MAIN);
}

void set_button_enabled(lv_obj_t *button, bool enabled) {
  if (button == nullptr) {
    return;
  }
  if (enabled) {
    lv_obj_clear_state(button, LV_STATE_DISABLED);
  } else {
    lv_obj_add_state(button, LV_STATE_DISABLED);
  }
}

void set_payment_status(const char *text, uint32_t foreground) {
  if (payment_status_label == nullptr) return;
  lv_label_set_text(payment_status_label, text);
  // Give the actions more room while there is no warning to read.
  for (auto *button : {wechat_pay_button, alipay_pay_button}) {
    lv_obj_set_y(button, *text ? 78 : 70);
    lv_obj_set_height(button, *text ? 46 : 50);
  }
  uint32_t dark_foreground = kThemeTextMuted;
  if (foreground == 0xDC2626 || foreground == 0x991B1B) {
    dark_foreground = kThemeDanger;
  } else if (foreground == 0x0369A1 || foreground == 0x075985) {
    dark_foreground = kThemeInfo;
  } else if (foreground == 0x166534) {
    dark_foreground = kThemeSuccess;
  } else if (foreground == 0xB45309 || foreground == 0x92400E) {
    dark_foreground = kThemeWarning;
  }
  lv_obj_set_style_text_color(payment_status_label, color(dark_foreground),
                              LV_PART_MAIN);
}

bool payment_keyboard_is_visible() {
  return payment_keyboard != nullptr &&
         !lv_obj_has_flag(payment_keyboard, LV_OBJ_FLAG_HIDDEN);
}

// Keep the statistics and the amount visible above the numeric keypad.
// Only the secondary data row moves out of the way. Order height is fixed.
void layout_electricity() {
  if (!payment_form_view || !usage_button) return;
  const bool editing = payment_keyboard_is_visible();
  auto *arrears = lv_obj_get_parent(electricity_arrears_value);
  auto *refresh = lv_obj_get_parent(electricity_refresh_time_label);
  if (editing == lv_obj_has_flag(arrears, LV_OBJ_FLAG_HIDDEN)) return;
  for (auto *row : {arrears, refresh}) {
    if (editing) lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(row, LV_OBJ_FLAG_HIDDEN);
  }
  if (editing) lv_obj_clear_flag(usage_button, LV_OBJ_FLAG_CLICKABLE);
  else lv_obj_add_flag(usage_button, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_y(usage_button, editing ? 142 : 216);
  lv_obj_set_y(lv_obj_get_parent(payment_form_view), editing ? 258 : 332);
}

void hide_payment_keyboard() {
  if (payment_keyboard != nullptr) {
    lv_obj_add_flag(payment_keyboard, LV_OBJ_FLAG_HIDDEN);
  }
  if (payment_amount_input != nullptr) {
    lv_obj_clear_state(payment_amount_input, LV_STATE_FOCUSED);
  }
  layout_electricity();
}

void show_payment_keyboard() {
  hide_keyboard();
  if (payment_keyboard == nullptr) {
    payment_keyboard = lv_keyboard_create(lv_layer_top());
    // Only expose keys that are valid for unsigned decimal amounts.
    static const char *keys[] = {
        "1", "2", "3", LV_SYMBOL_KEYBOARD, "\n",
        "4", "5", "6", LV_SYMBOL_OK, "\n",
        "7", "8", "9", LV_SYMBOL_BACKSPACE, "\n",
        "0", ".", LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, ""};
    static const lv_btnmatrix_ctrl_t controls[] = {
        1, 1, 1, LV_KEYBOARD_CTRL_BTN_FLAGS | 2,
        1, 1, 1, LV_KEYBOARD_CTRL_BTN_FLAGS | 2,
        1, 1, 1, 2, 2, 1, 1, 1};
    lv_keyboard_set_map(payment_keyboard, LV_KEYBOARD_MODE_NUMBER, keys, controls);
    lv_keyboard_set_mode(payment_keyboard, LV_KEYBOARD_MODE_NUMBER);
    lv_obj_set_size(payment_keyboard, 480, 160);
    lv_obj_align(payment_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(payment_keyboard, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_opa(payment_keyboard, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(payment_keyboard, color(kThemeBackground),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_color(payment_keyboard, color(kThemeSurfaceAlt),
                              LV_PART_ITEMS);
    lv_obj_set_style_bg_color(payment_keyboard, color(kThemePressed),
                              LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(payment_keyboard, color(kThemeText),
                                LV_PART_ITEMS);
    lv_obj_set_style_text_font(payment_keyboard, &lv_font_montserrat_16,
                               LV_PART_ITEMS);
    lv_obj_add_event_cb(payment_keyboard, payment_keyboard_event, LV_EVENT_ALL,
                        nullptr);
  }
  lv_keyboard_set_textarea(payment_keyboard, payment_amount_input);
  lv_obj_clear_flag(payment_keyboard, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(payment_keyboard);
  layout_electricity();
}

uint32_t payment_amount_cents() {
  return payment_amount_input
      ? payment_guard::amount_cents(lv_textarea_get_text(payment_amount_input)) : 0;
}

const char *payment_method_name(ElectricityPaymentMethod method) {
  return method == ElectricityPaymentMethod::kWechat ? "微信支付" : "支付宝";
}

bool payment_order_is_active() {
  return local_payment_stage != LocalPaymentStage::kNone &&
         local_payment_stage != LocalPaymentStage::kCredited &&
         local_payment_stage != LocalPaymentStage::kExpired;
}

void set_button_text(lv_obj_t *button, const char *text) {
  if (button == nullptr || lv_obj_get_child_cnt(button) == 0) return;
  lv_obj_t *label = lv_obj_get_child(button, 0);
  if (label != nullptr) lv_label_set_text(label, text);
}

uint32_t payment_qr_remaining_seconds() {
  const time_t now = time(nullptr);
  if (now < 1700000000) return 0;
  return panel_records::seconds_left(cached_payment_created_at, now,
      payment_qr_received_ms, millis(), kPaymentQrLifetimeSeconds);
}

bool clear_persisted_payment_order() {
  Preferences prefs;
  if (!prefs.begin("payment", false)) return false;
  const bool ok = prefs.clear();
  prefs.end();
  return ok;
}

bool persist_payment_order() {
  panel_records::Order record{};
  record.created_at = cached_payment_created_at;
  record.cents = cached_payment_amount_cents;
  record.previous_balance = cached_payment_balance_before_yuan;
  record.method = cached_payment_method;
  if (!panel_records::copy(record.room, cached_payment_room_id.c_str()) ||
      !record.matches_room(electricity_room.room_id.c_str())) return false;
  record.progress = panel_records::Progress::kUncertain;
  if (payment_guard::valid_order(cached_payment_order_id.c_str()) &&
      panel_records::copy(record.id, cached_payment_order_id.c_str())) {
    record.progress = cached_payment_channel_confirmed
        ? panel_records::Progress::kChannelPaid : panel_records::Progress::kPending;
  }
  return store_record("payment", "pending1", record);
}

bool payment_qr_available() {
  return (local_payment_stage == LocalPaymentStage::kWaiting ||
          local_payment_stage == LocalPaymentStage::kWarning) &&
         !cached_payment_channel_confirmed && !cached_payment_qr.isEmpty() &&
         cached_payment_room_id == electricity_room.room_id &&
         payment_qr_remaining_seconds() != 0;
}

void render_payment_view() {
  if (!payment_form_view || !payment_order_view) return;
  layout_electricity();
  using Stage = LocalPaymentStage;
  const Stage stage = local_payment_stage;
  if (stage == Stage::kNone) {
    lv_obj_clear_flag(payment_form_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(payment_order_view, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  lv_obj_add_flag(payment_form_view, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(payment_order_view, LV_OBJ_FLAG_HIDDEN);
  const bool paid = cached_payment_channel_confirmed;
  const bool paused = stage == Stage::kConfirmationPaused ||
                      stage == Stage::kInterrupted;
  const bool can_check = paused && !payment_check_pending && !payment_recovery_pending;
  char title[128];
  if (stage == Stage::kUncertain) {
    strlcpy(title, "请核对原订单", sizeof(title));
  } else {
    snprintf(title, sizeof(title), "%s  ¥%.2f · %s",
             payment_method_name(cached_payment_method),
             cached_payment_amount_cents / 100.0, electricity_room.room_name.c_str());
  }
  lv_label_set_text(payment_order_title, title);
  const char *state = "";
  const char *hint = "";
  uint32_t state_color = kThemeInfo;
  switch (stage) {
    case Stage::kRequesting:
      state = "正在申请支付二维码…";
      hint = "请稍候，请勿重复点击";
      break;
    case Stage::kWaiting:
      state = "等待扫码付款";
      hint = "关闭二维码后仍会查询支付状态";
      break;
    case Stage::kChannelPaid:
    case Stage::kRecovering:
      state = "支付成功，正在核对学校记录";
      hint = "请勿重复支付";
      state_color = kThemeInfo;
      break;
    case Stage::kCredited:
      state = "缴费成功，电费已到账";
      hint = "请查看最新余额与刷新时间";
      state_color = kThemeSuccess;
      break;
    case Stage::kExpired:
      state = "二维码已过期";
      hint = "已支付请先核对订单";
      state_color = kThemeTextSubtle;
      break;
    case Stage::kWarning:
      state = paid ? "已支付，到账查询稍后重试" : "支付查询稍后重试";
      hint = "请勿重复支付";
      state_color = kThemeWarning;
      break;
    case Stage::kConfirmationPaused:
      if (paid_follow_up.balance_increased) {
        state = "已支付，余额已增加";
        hint = "增加金额相符，到账以学校记录为准";
        state_color = kThemeInfo;
      } else {
        state = "支付成功，学校到账待核对";
        hint = payment_recovery_pending ? "联网后自动核验原订单" :
            paid_follow_up.pending() ? "稍后自动复查，请勿重复支付" :
            "请在学校平台核对，请勿重复支付";
        state_color = kThemeWarning;
      }
      break;
    case Stage::kInterrupted:
      state = payment_check_pending ? "正在核验原订单…" : "支付中断，尚未确认到账";
      hint = "仅核验原订单，请勿重复支付";
      state_color = kThemeWarning;
      break;
    case Stage::kUncertain:
      state = "原订单状态尚未确认";
      hint = "请先在学校平台核对，请勿重复支付";
      state_color = kThemeWarning;
      break;
    case Stage::kNone: return;
  }
  lv_label_set_text(payment_order_state, state);
  lv_obj_set_style_text_color(payment_order_state, color(state_color), LV_PART_MAIN);
  if (stage == Stage::kUncertain) {
    if (payment_issue == PaymentIssue::kUnfinished)
      hint = "学校有未完成订单，请先核对";
    else if (payment_issue == PaymentIssue::kGateway)
      hint = "网关信息未通过校验，请先核对原订单";
  } else if (stage == Stage::kInterrupted && !payment_check_pending &&
             payment_issue == PaymentIssue::kQr) {
    hint = "取码失败，请核验原订单，勿重复缴费";
  }
  lv_label_set_text(payment_order_hint, payment_storage_failed ?
                    "订单保存失败，请在学校平台核对" : hint);
  set_button_text(payment_view_qr_button,
      paused ? (payment_check_pending ? "正在核验…" : "核验原订单") :
      paid ? "已支付" : "查看二维码");
  set_button_text(payment_new_order_button,
      stage == Stage::kUncertain || stage == Stage::kConfirmationPaused
          ? "核对后关闭" : payment_order_is_active() ? "停止查询" : "新建缴费");
  set_button_enabled(payment_view_qr_button, can_check || payment_qr_available());
  set_button_enabled(payment_new_order_button,
                     stage != Stage::kRequesting && stage != Stage::kRecovering &&
                     !payment_check_pending);
}

void close_payment_qr_overlay() {
  if (payment_qr_overlay) lv_obj_add_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);
}

void update_payment_countdown() {
  const uint32_t seconds = payment_qr_remaining_seconds();
  char value[64];
  snprintf(value, sizeof(value), "剩余 %02lu:%02lu",
           static_cast<unsigned long>(seconds / 60),
           static_cast<unsigned long>(seconds % 60));
  lv_label_set_text(payment_qr_hint, value);
}

void show_payment_qr_overlay() {
  if (!payment_qr_available() || !payment_qr_object || !payment_qr_overlay ||
      lv_scr_act() != electricity_screen) return;
  if (!payment_qr_encoded) {
    // Encoding and redrawing the full QR canvas is expensive. Do it once
    // for each new payload, never for a countdown or a repeated poll result.
    if (lv_qrcode_update(payment_qr_object, cached_payment_qr.c_str(),
                         cached_payment_qr.length()) != LV_RES_OK) {
      lv_label_set_text(payment_order_hint, "二维码生成失败，请核对原订单");
      return;
    }
    payment_qr_encoded = true;
  }
  char title[64];
  snprintf(title, sizeof(title), "%s  ¥%.2f",
           payment_method_name(cached_payment_method),
           cached_payment_amount_cents / 100.0);
  lv_label_set_text(payment_qr_title, title);
  update_payment_countdown();
  lv_obj_clear_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(payment_qr_overlay);
}

void set_payment_busy(bool busy) {
  set_button_enabled(wechat_pay_button, !busy);
  set_button_enabled(alipay_pay_button, !busy);
}

void dismiss_payment_dialog() {
  payment_dialog = PaymentDialog::kNone;
  payment_dialog_room = "";
  if (payment_confirm_overlay) lv_obj_add_flag(payment_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
}

void reset_order_ui() {
  close_payment_qr_overlay();
  dismiss_payment_dialog();
  cached_payment_qr = "";
  cached_payment_order_id = "";
  cached_payment_room_id = "";
  cached_payment_amount_cents = 0;
  cached_payment_created_at = 0;
  cached_payment_balance_before_yuan = NAN;
  cached_payment_channel_confirmed = false;
  paid_follow_up = {};
  payment_recovery_pending = false;
  payment_check_pending = false;
  payment_qr_encoded = false;
  payment_storage_failed = false;
  local_payment_stage = LocalPaymentStage::kNone;
  payment_issue = PaymentIssue::kNone;
  render_payment_view();
}

bool ready_to_pay(uint32_t cents) {
  if (payment_cancel_pending || electricity_is_payment_running() ||
      local_payment_stage != LocalPaymentStage::kNone) return false;
  if (electricity_room.room_id.isEmpty()) {
    set_payment_status("请先设置房间", 0xDC2626);
    return false;
  }
  if (!payment_guard::valid_amount(cents)) {
    set_payment_status("请输入有效金额 0.01 - 100000.00 元", 0xDC2626);
    return false;
  }
  if (!wifi_ready()) {
    set_payment_status("请先连接 WiFi", 0xDC2626);
    return false;
  }
  const uint32_t wait = electricity_payment_cooldown_seconds();
  if (wait) {
    char text[96];
    snprintf(text, sizeof(text), "请勿重复申请，%lu s 后重试",
             static_cast<unsigned long>(wait));
    set_payment_status(text, 0xB45309);
    return false;
  }
  if (electricity_is_fetching() || electricity_is_location_querying()) {
    set_payment_status("查询中，请稍后重试", 0xB45309);
    return false;
  }
  return true;
}

void request_payment(ElectricityPaymentMethod method, uint32_t cents) {
  if (!ready_to_pay(cents)) return;
  cached_payment_method = method;
  cached_payment_amount_cents = cents;
  cached_payment_room_id = electricity_room.room_id;
  // Record the attempt before the worker can submit. A reset at any later
  // point leaves a warning rather than a second automatic order.
  if (!persist_payment_order()) {
    reset_order_ui();
    set_payment_status("订单保存失败，未申请支付", 0xDC2626);
    return;
  }
  if (!electricity_start_payment(method, cents)) {
    clear_persisted_payment_order();
    reset_order_ui();
    set_payment_status("平台正忙，请稍后重试", 0xDC2626);
    return;
  }
  local_payment_stage = LocalPaymentStage::kRequesting;
  set_payment_busy(true);
  render_payment_view();
}

// Only show bounded local messages. Server text can include identifiers.
const char *payment_failure(PaymentIssue issue) {
  switch (issue) {
    case PaymentIssue::kNetwork: return "网络异常，请检查 WiFi";
    case PaymentIssue::kClock: return "时间未同步，请稍后重试";
    case PaymentIssue::kLogin: return "学校登录失败，请先刷新电费";
    case PaymentIssue::kMeter: return "电表未确认，请检查房间";
    case PaymentIssue::kStyle: return "电表计费类型无效，未提交";
    case PaymentIssue::kBalance: return "余额查询失败，未提交";
    case PaymentIssue::kReadTime: return "缺少抄表时间，未提交";
    case PaymentIssue::kParameters: return "缴费参数无效，未提交";
    case PaymentIssue::kRateLimited: return "请求频繁，请稍后重试";
    default: return "缴费准备失败，未提交";
  }
}

void receive_payment(const ElectricityPaymentResult &result) {
  if (local_payment_stage != LocalPaymentStage::kRequesting) return;
  set_payment_busy(false);
  payment_issue = result.issue;
  if (!result.success && !result.order_uncertain) {
    clear_persisted_payment_order();
    reset_order_ui();
    set_payment_status(payment_failure(result.issue), 0xDC2626);
    return;
  }
  if (cached_payment_room_id != result.room_id ||
      result.method != cached_payment_method || result.amount_cents != cached_payment_amount_cents ||
      !payment_guard::valid_order(result.order_id) || result.created_at <= 1700000000ULL) {
    // Keep the pre-submit warning. Do not disclose server HTML or identifiers.
    electricity_cancel_payment_monitor();
    local_payment_stage = LocalPaymentStage::kUncertain;
    render_payment_view();
    return;
  }
  cached_payment_created_at = result.created_at;
  cached_payment_balance_before_yuan = result.balance_before_yuan;
  cached_payment_order_id = result.order_id;
  // Creation succeeded but obtaining the QR may have timed out. Preserve
  // the validated order for an explicit, read-only verification.
  if (!result.success || !result.qr_text[0]) {
    electricity_cancel_payment_monitor();
    local_payment_stage = LocalPaymentStage::kInterrupted;
    payment_storage_failed = !persist_payment_order();
    render_payment_view();
    return;
  }
  cached_payment_qr = result.qr_text;
  payment_qr_received_ms = millis();
  payment_qr_encoded = false;
  local_payment_stage = LocalPaymentStage::kWaiting;
  payment_storage_failed = !persist_payment_order();
  render_payment_view();
  show_payment_qr_overlay();
}

void receive_payment_status(const ElectricityPaymentStatus &status) {
  using Stage = LocalPaymentStage;
  using State = ElectricityPaymentState;
  if (!payment_order_is_active() || cached_payment_order_id.isEmpty() ||
      cached_payment_room_id != status.room_id ||
      cached_payment_room_id != electricity_room.room_id ||
      cached_payment_order_id != status.order_id ||
      status.method != cached_payment_method ||
      status.amount_cents != cached_payment_amount_cents ||
      status.created_at != cached_payment_created_at) return;
  const Stage previous = local_payment_stage;
  const bool paid_before = cached_payment_channel_confirmed;
  const bool checking = payment_check_pending;
  payment_check_pending = false;
  cached_payment_channel_confirmed |= status.channel_confirmed;
  switch (status.state) {
    case State::kCredited:
      cached_payment_channel_confirmed = true;
      local_payment_stage = Stage::kCredited;
      break;
    case State::kChannelPaid:
      cached_payment_channel_confirmed = true;
      local_payment_stage = Stage::kChannelPaid;
      break;
    case State::kConfirmationPaused:
      cached_payment_channel_confirmed = true;
      local_payment_stage = Stage::kConfirmationPaused;
      break;
    case State::kVerificationPaused:
      local_payment_stage = cached_payment_channel_confirmed ?
          Stage::kConfirmationPaused : Stage::kInterrupted;
      break;
    case State::kExpired:
      local_payment_stage = cached_payment_channel_confirmed ?
          Stage::kConfirmationPaused : Stage::kExpired;
      break;
    case State::kWaitingForPayment:
      if (!cached_payment_channel_confirmed) local_payment_stage = Stage::kWaiting;
      break;
    case State::kQueryWarning:
      // A warning is emitted while the worker is still retrying. Only a
      // terminal pause should offer a manual check.
      local_payment_stage = Stage::kWarning;
      break;
  }
  // The worker queue is a single slot. Its final result may arrive before
  // the UI consumes kChannelPaid. Always schedule a fresh read on completion.
  if (local_payment_stage == Stage::kCredited ||
      local_payment_stage == Stage::kConfirmationPaused) {
    paid_follow_up.checked_at = millis();
    usage_view::payment_changed();
    electricity_refresh.after_credit(millis());
  }
  if (previous == local_payment_stage && paid_before == cached_payment_channel_confirmed &&
      !checking) return;
  if (!payment_qr_available()) {
    close_payment_qr_overlay();
    cached_payment_qr = "";
    payment_qr_encoded = false;
  }
  if (!payment_order_is_active()) {
    payment_storage_failed = !clear_persisted_payment_order();
  } else if (!paid_before && cached_payment_channel_confirmed) {
    payment_storage_failed = !persist_payment_order();
  }
  if (payment_dialog_stage != local_payment_stage) dismiss_payment_dialog();
  render_payment_view();
}

void poll_payment() {
  if (payment_cancel_pending && !electricity_is_payment_running()) {
    payment_cancel_pending = false;
    set_payment_busy(false);
    set_payment_status("已停止查询，请先核对原订单", 0xB45309);
  }
  ElectricityPaymentResult result{};
  if (electricity_take_payment_result(&result)) receive_payment(result);
  ElectricityPaymentStatus status{};
  if (electricity_take_payment_status(&status)) receive_payment_status(status);

  const uint32_t now = millis();
  // Only the UI schedules later checks. No payment task or school API lock
  // is retained while waiting. Balance refreshes have priority over retries.
  const bool retry = paid_follow_up.due(now) &&
      electricity_refresh.idle_for(now, 1000) && !electricity_refresh.limited(now);
  if (local_payment_stage == LocalPaymentStage::kConfirmationPaused &&
      cached_payment_channel_confirmed && (payment_recovery_pending || retry) &&
      payment_dialog == PaymentDialog::kNone && !payment_check_pending &&
      !payment_cancel_pending && wifi_ready() && !electricity_is_payment_running() &&
      !electricity_is_fetching() && !electricity_is_location_querying()) {
    const bool restoring = payment_recovery_pending;
    payment_recovery_pending = false;
    if (!restoring) ++paid_follow_up.retries;
    paid_follow_up.checked_at = now;
    if (electricity_start_payment_recovery(
          cached_payment_method, cached_payment_amount_cents, cached_payment_created_at,
          cached_payment_order_id.c_str(), cached_payment_room_id.c_str(),
          cached_payment_balance_before_yuan)) {
      payment_check_pending = true;
      local_payment_stage = LocalPaymentStage::kRecovering;
    } else {
      electricity_refresh.request(now);
    }
    render_payment_view();
  }
  if (now - payment_last_ui_tick_ms < 1000) return;
  payment_last_ui_tick_ms = now;
  if (!cached_payment_qr.isEmpty() && !payment_qr_available()) {
    // Hide a stale code even when the network request polling it is stuck.
    close_payment_qr_overlay();
    cached_payment_qr = "";
    payment_qr_encoded = false;
    render_payment_view();
    lv_label_set_text(payment_order_hint, "二维码已过期，请核对原订单");
  } else if (payment_qr_overlay && !lv_obj_has_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN)) {
    update_payment_countdown();
  }
}

void style_chip(lv_obj_t *chip, const char *text, uint32_t foreground,
                uint32_t background) {
  if (chip == nullptr) {
    return;
  }
  lv_label_set_text(chip, text);
  lv_obj_set_style_text_color(chip, color(foreground), LV_PART_MAIN);
  lv_obj_set_style_bg_color(chip, color(background), LV_PART_MAIN);
}

void refresh_wifi_indicators() {
  lv_obj_t *chips[] = {main_wifi_chip, settings_wifi_chip};
  const bool connected = wifi_ready();
  for (lv_obj_t *chip : chips) {
    if (connected) {
      style_chip(chip, "WiFi 在线", kThemeSuccess, 0x14532D);
    } else if (wifi_recovery.connecting()) {
      style_chip(chip, "正在连接", kThemeInfo, 0x0C4A6E);
    } else {
      style_chip(chip, "WiFi 离线", kThemeTextMuted, kThemePressed);
    }
  }
}

void set_wifi_status(const String &text, uint32_t foreground,
                     uint32_t background) {
  uint32_t dark_foreground = kThemeTextMuted;
  uint32_t dark_background = kThemeSurfaceAlt;
  if (foreground == 0x991B1B) {
    dark_foreground = kThemeDanger;
    dark_background = 0x451A1A;
  } else if (foreground == 0x075985) {
    dark_foreground = kThemeInfo;
    dark_background = 0x0C4A6E;
  } else if (foreground == 0x166534) {
    dark_foreground = kThemeSuccess;
    dark_background = 0x14532D;
  } else if (foreground == 0x92400E) {
    dark_foreground = kThemeWarning;
    dark_background = 0x422006;
  }
  if (wifi_status_label != nullptr) {
    lv_label_set_text(wifi_status_label, text.c_str());
    lv_obj_set_style_text_color(wifi_status_label, color(dark_foreground),
                                LV_PART_MAIN);
  }
  if (wifi_status_panel != nullptr) {
    lv_obj_set_style_bg_color(wifi_status_panel, color(dark_background),
                              LV_PART_MAIN);
  }
}

void refresh_wifi_controls() {
  // Manual actions can interrupt background retries. Freeze the form only
  // while a requested scan or a manual connection is actually in progress.
  const bool editable = !scan_running && !save_pending_credentials;
  set_button_enabled(scan_button, editable);
  set_button_enabled(network_dropdown, editable && scanned_count);
  set_button_enabled(password_input, editable && scanned_count);
  set_button_enabled(connect_button, editable && scanned_count);
}

bool keyboard_is_visible() {
  return keyboard != nullptr &&
         !lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
}

void hide_keyboard() {
  if (keyboard != nullptr) {
    lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
  }
  if (password_input != nullptr) {
    lv_obj_clear_state(password_input, LV_STATE_FOCUSED);
  }
}

void show_keyboard() {
  if (scan_running || save_pending_credentials || !scanned_count) return;
  keyboard_dismiss_requested = false;
  // Recreating a previously hidden keyboard avoids stale layout state in the
  // vendor LVGL 8.3 snapshot. The top layer keeps it fixed at the bottom while
  // the settings page stays fixed underneath it.
  if (keyboard != nullptr && lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN)) {
    lv_obj_del(keyboard);
    keyboard = nullptr;
  }

  if (keyboard == nullptr) {
    keyboard = lv_keyboard_create(lv_layer_top());
    lv_obj_set_size(keyboard, 480, 222);
    lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(keyboard, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_opa(keyboard, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(keyboard, color(kThemeBackground), LV_PART_MAIN);
    lv_obj_set_style_text_font(keyboard, &lv_font_montserrat_16, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(keyboard, color(kThemeSurfaceAlt), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(keyboard, color(kThemePressed),
                              LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(keyboard, color(kThemeText), LV_PART_ITEMS);
    lv_keyboard_set_textarea(keyboard, password_input);
    lv_obj_add_event_cb(keyboard, keyboard_event, LV_EVENT_ALL, nullptr);
  }

  lv_keyboard_set_textarea(keyboard, password_input);
  lv_obj_clear_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(keyboard);
  lv_obj_update_layout(keyboard);
  lv_obj_invalidate(keyboard);
}

String sanitized_ssid(String value) {
  value.replace("\r", " ");
  value.replace("\n", " ");
  return value;
}

int find_scanned_ssid(const String &ssid) {
  for (uint8_t i = 0; i < scanned_count; ++i) {
    if (scanned_ssids[i] == ssid) {
      return i;
    }
  }
  return -1;
}

void update_password_field(bool reset = false) {
  const uint16_t selected = lv_dropdown_get_selected(network_dropdown);
  const String ssid = selected < scanned_count ? scanned_ssids[selected] : String();
  if (reset || password_ssid != ssid) {
    lv_textarea_set_text(password_input, "");
    password_ssid = ssid;
  }
  // Never preload the stored secret into LVGL. A blank field reuses it
  // only when the exact original SSID is selected.
  const bool reuse = !ssid.isEmpty() && ssid == saved_ssid &&
                     !saved_password.isEmpty();
  lv_textarea_set_placeholder_text(
      password_input,
      reuse ? (wifi_saved_to_flash ? "已保存密码，留空使用" : "留空使用当前密码")
            : "输入密码；开放网络可留空");
}

void network_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED) {
    hide_keyboard();
    update_password_field();
  }
}

void set_dropdown_to_saved_network() {
  if (saved_ssid.isEmpty()) {
    lv_dropdown_set_options(network_dropdown, "请先扫描附近网络");
    scanned_count = 0;
    return;
  }

  scanned_ssids[0] = saved_ssid;
  scanned_count = 1;
  const String display_name = sanitized_ssid(saved_ssid);
  lv_dropdown_set_options(network_dropdown, display_name.c_str());
  lv_dropdown_set_selected(network_dropdown, 0);
  update_password_field(true);
}

// Both values must commit together; separate putString calls can leave the
// previous password paired with a new SSID after a power loss.
struct WifiNetworkV1 {
  char ssid[33];
  char password[65];
};

bool save_wifi_credentials() {
  WifiNetworkV1 network{};
  if (saved_ssid.isEmpty() || saved_ssid.length() >= sizeof(network.ssid) ||
      saved_password.length() >= sizeof(network.password)) return false;
  memcpy(network.ssid, saved_ssid.c_str(), saved_ssid.length());
  memcpy(network.password, saved_password.c_str(), saved_password.length());
  Preferences preferences;
  if (!preferences.begin("wifi_config", false)) return false;
  const bool stored =
      preferences.putBytes("network_v1", &network, sizeof(network)) == sizeof(network);
  preferences.end();
  return stored;
}

void load_wifi_credentials() {
  Preferences preferences;
  if (!preferences.begin("wifi_config", true)) {
    return;
  }
  WifiNetworkV1 network{};
  if (preferences.isKey("network_v1") &&
      preferences.getBytes("network_v1", &network, sizeof(network)) == sizeof(network) &&
      network.ssid[0] && !network.ssid[sizeof(network.ssid) - 1] &&
      !network.password[sizeof(network.password) - 1]) {
    saved_ssid = network.ssid;
    saved_password = network.password;
  } else {
    // Upgrades read the legacy keys without rewriting flash at boot.
    saved_ssid = preferences.getString("ssid", "");
    saved_password = preferences.getString("password", "");
  }
  preferences.end();
}

void show_connected_network() {
  // A failed manual join may have fallen back to the saved network while
  // the form still shows the network that the user is trying to configure.
  const String network = "已连接  " + sanitized_ssid(saved_ssid);
  if (wifi_saved_to_flash) {
    set_wifi_status(network + "\nIP: " + WiFi.localIP().toString(), 0x166534,
                    0xDCFCE7);
  } else {
    set_wifi_status(network + "\n保存失败，请重试", 0x92400E, 0xFEF3C7);
  }
}

void start_connection(const String &ssid, const String &password,
                      bool save_credentials) {
  if (scan_running || save_pending_credentials) return;
  if (ssid.isEmpty()) {
    set_wifi_status("请选择一个 WiFi 网络", 0x991B1B, 0xFEE2E2);
    return;
  }
  if (ssid.length() > 32 || password.length() > 64) {
    set_wifi_status("请检查网络和密码", 0x991B1B, 0xFEE2E2);
    return;
  }

  if (save_credentials) {
    hide_keyboard();
    if (wifi_ready() && ssid == saved_ssid && password == saved_password) {
      if (!wifi_saved_to_flash) wifi_saved_to_flash = save_wifi_credentials();
      update_password_field(true);
      show_connected_network();
      return;
    }
    if (electricity_display_has_data) set_balance_status("离线数据", true);
  }
  pending_ssid = ssid;
  pending_password = password;
  save_pending_credentials = save_credentials;
  // After a radio reset allow STA_START / disconnect events to settle
  // before begin() can inspect a previous connection's status.
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  wifi_recovery.start(millis(), save_credentials);

  refresh_wifi_indicators();
  refresh_wifi_controls();
  set_wifi_status("正在连接  " + sanitized_ssid(pending_ssid), 0x075985, 0xE0F2FE);
}

void connect_selected_network() {
  if (scanned_count == 0) {
    set_wifi_status("请先扫描并选择 WiFi", 0x991B1B, 0xFEE2E2);
    return;
  }

  const uint16_t selected = lv_dropdown_get_selected(network_dropdown);
  if (selected >= scanned_count || password_ssid != scanned_ssids[selected]) {
    update_password_field(true);
    set_wifi_status("请重新选择网络", 0x92400E, 0xFEF3C7);
    return;
  }
  const String &ssid = scanned_ssids[selected];
  const char *entered = lv_textarea_get_text(password_input);
  if (!entered) return;
  const bool reuse = !*entered && ssid == saved_ssid;
  start_connection(ssid, reuse ? saved_password.c_str() : entered, true);
}

void start_scan() {
  if (scan_running || save_pending_credentials) return;

  hide_keyboard();
  if (lv_dropdown_is_open(network_dropdown)) lv_dropdown_close(network_dropdown);
  if (wifi_recovery.connecting()) {
    WiFi.disconnect(false, false);
    wifi_recovery.pause_for_scan(millis());
    refresh_wifi_indicators();
  }
  // Let the disconnect settle before requesting a scan, without delay().
  scan_running = true;
  scan_start_pending = true;
  scan_started_at = millis();
  refresh_wifi_controls();
  set_wifi_status("正在扫描附近 WiFi…", 0x075985, 0xE0F2FE);
}

void finish_scan(int network_count) {
  scan_running = false;
  scanned_count = 0;
  String options;

  // Keep a hidden or temporarily unavailable saved network selectable.
  if (!saved_ssid.isEmpty()) {
    scanned_ssids[scanned_count++] = saved_ssid;
    options = sanitized_ssid(saved_ssid);
  }

  for (int i = 0; i < network_count && scanned_count < kMaxNetworks; ++i) {
    const String ssid = WiFi.SSID(i);
    if (ssid.isEmpty() || find_scanned_ssid(ssid) >= 0) {
      continue;
    }
    scanned_ssids[scanned_count] = ssid;
    if (!options.isEmpty()) {
      options += '\n';
    }
    options += sanitized_ssid(ssid);
    ++scanned_count;
  }

  if (scanned_count == 0) {
    lv_dropdown_set_options(network_dropdown, "未发现 WiFi 网络");
    set_wifi_status("未发现网络，请靠近路由器重试", 0x92400E, 0xFEF3C7);
  } else {
    lv_dropdown_set_options(network_dropdown, options.c_str());
    const int previous = find_scanned_ssid(password_ssid);
    lv_dropdown_set_selected(network_dropdown, previous < 0 ? 0 : previous);
    set_wifi_status("扫描完成，请选择网络并输入密码", 0x334155, 0xE8ECF1);
  }

  update_password_field();
  WiFi.scanDelete();
  refresh_wifi_controls();
}

bool station_matches(const String &ssid) {
  // The driver's status can outlast a lost association. Verify the actual
  // AP without allocating an Arduino String for every poll.
  wifi_ap_record_t ap{};
  if (ssid.isEmpty() || esp_wifi_sta_get_ap_info(&ap) != ESP_OK ||
      ssid != reinterpret_cast<const char *>(ap.ssid)) {
    return false;
  }
  const uint32_t ip = static_cast<uint32_t>(WiFi.localIP());
  return ip != 0 && ip != UINT32_MAX;
}

void poll_wifi() {
  static uint32_t last_poll = 0;
  const uint32_t now = millis();
  if (now - last_poll < 200) return;
  last_poll = now;

  if (scan_start_pending) {
    if (now - scan_started_at < 150) return;
    scan_start_pending = false;
    WiFi.mode(WIFI_STA);
    WiFi.scanDelete();
    if (WiFi.scanNetworks(true, true) == WIFI_SCAN_FAILED) {
      scan_running = false;
      refresh_wifi_controls();
      set_wifi_status("扫描启动失败，请重试", 0x991B1B, 0xFEE2E2);
    }
  } else if (scan_running) {
    const int result = WiFi.scanComplete();
    if (result >= 0) {
      finish_scan(result);
    } else if (result == WIFI_SCAN_FAILED ||
               now - scan_started_at >= WifiRecovery::kScanTimeoutMs) {
      scan_running = false;
      esp_wifi_scan_stop();
      WiFi.scanDelete();
      refresh_wifi_controls();
      set_wifi_status("扫描超时，请重试", 0x991B1B, 0xFEE2E2);
    }
  }

  const bool linked = WiFi.status() == WL_CONNECTED;
  const String &expected = wifi_recovery.connecting() ? pending_ssid : saved_ssid;
  using Action = WifiRecovery::Action;
  const Action action = wifi_recovery.poll(
      now, linked, linked && station_matches(expected), scan_running,
      !saved_ssid.isEmpty());
  switch (action) {
    case Action::kNone:
      return;
    case Action::kRetry:
      start_connection(saved_ssid, saved_password, false);
      return;
    case Action::kJoin:
      // begin() starts an asynchronous join. Its return value can still
      // reflect the last attempt, so use the same deadline through DHCP.
      WiFi.begin(pending_ssid.c_str(), pending_password.c_str());
      return;
    case Action::kOnline: {
      if (save_pending_credentials) {
        if (!wifi_saved_to_flash || saved_ssid != pending_ssid ||
            saved_password != pending_password) {
          saved_ssid = pending_ssid;
          saved_password = pending_password;
          wifi_saved_to_flash = save_wifi_credentials();
        }
        save_pending_credentials = false;
        update_password_field(true);
      }
      pending_password = "";
      if (!scan_running) show_connected_network();
      queue_refresh_after_wifi();
      break;
    }
    case Action::kLost:
      if (electricity_display_has_data) set_balance_status("离线数据", true);
      if (!scan_running) {
        set_wifi_status("WiFi 离线，将自动重连", 0x92400E, 0xFEF3C7);
      }
      break;
    case Action::kTimeout:
    case Action::kResetRadio:
      save_pending_credentials = false;
      pending_password = "";
      WiFi.disconnect(false, false);
      if (action == Action::kResetRadio) WiFi.mode(WIFI_OFF);
      if (saved_ssid.isEmpty()) {
        set_wifi_status("连接失败，请检查密码后重试", 0x991B1B, 0xFEE2E2);
      } else {
        set_wifi_status("连接失败，将重连已保存网络", 0x92400E, 0xFEF3C7);
      }
      break;
  }
  refresh_wifi_indicators();
  refresh_wifi_controls();
}

void display_flush(lv_disp_drv_t *driver, const lv_area_t *area,
                   lv_color_t *pixels) {
  const uint32_t width = area->x2 - area->x1 + 1;
  const uint32_t height = area->y2 - area->y1 + 1;
  display->draw16bitRGBBitmap(area->x1, area->y1,
                              reinterpret_cast<uint16_t *>(&pixels->full),
                              width, height);
  lv_disp_flush_ready(driver);
}

void touch_read(lv_indev_drv_t *, lv_indev_data_t *data) {
  int16_t x = 0;
  int16_t y = 0;
  if (touch_panel::read(x, y)) {
    data->state = LV_INDEV_STATE_PR;
    data->point.x = x;
    data->point.y = y;

    if (!touch_was_pressed && keyboard_is_visible()) {
      const lv_area_t &password_area = password_input->coords;
      const lv_area_t &keyboard_area = keyboard->coords;
      const bool in_password = x >= password_area.x1 && x <= password_area.x2 &&
                               y >= password_area.y1 && y <= password_area.y2;
      const bool in_keyboard = x >= keyboard_area.x1 && x <= keyboard_area.x2 &&
                               y >= keyboard_area.y1 && y <= keyboard_area.y2;
      keyboard_dismiss_requested = !in_password && !in_keyboard;
    }
    if (!touch_was_pressed && payment_keyboard_is_visible()) {
      const lv_area_t &amount_area = payment_amount_input->coords;
      const lv_area_t &payment_keyboard_area = payment_keyboard->coords;
      const bool in_amount = x >= amount_area.x1 && x <= amount_area.x2 &&
                             y >= amount_area.y1 && y <= amount_area.y2;
      const bool in_payment_keyboard =
          x >= payment_keyboard_area.x1 && x <= payment_keyboard_area.x2 &&
          y >= payment_keyboard_area.y1 && y <= payment_keyboard_area.y2;
      payment_keyboard_dismiss_requested =
          !in_amount && !in_payment_keyboard;
    }
    touch_was_pressed = true;
  } else {
    data->state = LV_INDEV_STATE_REL;
    touch_was_pressed = false;
  }
}

lv_obj_t *make_label(lv_obj_t *parent, const char *text, int16_t x, int16_t y) {
  lv_obj_t *label = lv_label_create(parent);
  lv_label_set_text(label, text);
  set_label_font(label);
  lv_obj_set_style_text_color(label, color(kThemeTextMuted), LV_PART_MAIN);
  lv_obj_set_pos(label, x, y);
  return label;
}

lv_obj_t *make_button(lv_obj_t *parent, const char *text, int16_t x, int16_t y,
                      int16_t width, int16_t height, bool primary) {
  lv_obj_t *button = lv_btn_create(parent);
  lv_obj_set_pos(button, x, y);
  lv_obj_set_size(button, width, height);
  lv_obj_set_style_radius(button, 12, LV_PART_MAIN);
  lv_obj_set_style_bg_color(button,
                            color(primary ? kThemeAccent : kThemeSurfaceAlt),
                            LV_PART_MAIN);
  lv_obj_set_style_bg_color(
      button, color(primary ? kThemeAccentPressed : kThemePressed),
                            LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_border_width(button, primary ? 0 : 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(button, color(kThemeBorder), LV_PART_MAIN);
  lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN);

  lv_obj_t *label = lv_label_create(button);
  lv_label_set_text(label, text);
  set_label_font(label);
  lv_obj_set_style_text_color(label, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_center(label);
  return button;
}

void style_selectable_button(lv_obj_t *button) {
  if (button == nullptr) return;
  lv_obj_set_style_bg_color(button, color(kThemeAccent),
                            LV_PART_MAIN | LV_STATE_CHECKED);
  lv_obj_set_style_bg_color(
      button, color(kThemeAccentPressed),
      LV_PART_MAIN | LV_STATE_CHECKED | LV_STATE_PRESSED);
  lv_obj_set_style_border_width(button, 0,
                                LV_PART_MAIN | LV_STATE_CHECKED);
}

lv_obj_t *make_panel(lv_obj_t *parent, int16_t x, int16_t y, int16_t width,
                     int16_t height, uint32_t background) {
  lv_obj_t *panel = lv_obj_create(parent);
  lv_obj_set_pos(panel, x, y);
  lv_obj_set_size(panel, width, height);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_radius(panel, 14, LV_PART_MAIN);
  lv_obj_set_style_border_width(panel, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_color(panel, color(background), LV_PART_MAIN);
  lv_obj_set_style_pad_all(panel, 0, LV_PART_MAIN);
  return panel;
}

lv_obj_t *make_chip(lv_obj_t *parent, const char *text, int16_t x, int16_t y,
                    int16_t width) {
  lv_obj_t *chip = lv_label_create(parent);
  lv_label_set_text(chip, text);
  set_label_font(chip);
  lv_obj_set_size(chip, width, 44);
  lv_obj_set_pos(chip, x, y);
  lv_obj_set_style_radius(chip, 22, LV_PART_MAIN);
  lv_obj_set_style_text_align(chip, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_pad_top(chip, 12, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, LV_PART_MAIN);
  return chip;
}

void load_screen(lv_obj_t *screen) {
  room_screen_open = screen == electricity_room_screen;
  if (!room_screen_open) room_requests.cancel();
  hide_keyboard();
  hide_payment_keyboard();
  close_payment_qr_overlay();
  lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_ON, 180, 0, false);
}

void show_main_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    load_screen(main_screen);
  }
}

void show_aircon_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    load_screen(aircon_screen);
  }
}

void show_aircon_model_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  if (temperature_pending) send_current_aircon_command();
  aircon_pairing_profile = aircon_profile == AirconProfile::kNone
                               ? AirconProfile::kMidea
                               : aircon_profile;
  aircon_pairing_test_sent = false;
  render_aircon_view();
  load_screen(aircon_model_screen);
}

void show_electricity_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    load_screen(electricity_screen);
  }
}

void show_electricity_room_event(lv_event_t *event);

void show_settings_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    refresh_wifi_indicators();
    load_screen(settings_screen);
  }
}

void refresh_electricity_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    if (electricity_room.room_id.isEmpty()) {
      show_electricity_room_event(event);
      return;
    }
    request_electricity_refresh();
  }
}

void render_aircon_view() {
  const bool paired = aircon_profile != AirconProfile::kNone;
  if (aircon_unpaired_view != nullptr) {
    if (paired) {
      lv_obj_add_flag(aircon_unpaired_view, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_clear_flag(aircon_unpaired_view, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (aircon_control_view != nullptr) {
    if (paired) {
      lv_obj_clear_flag(aircon_control_view, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(aircon_control_view, LV_OBJ_FLAG_HIDDEN);
    }
  }

  if (aircon_pairing_profile_label != nullptr) {
    char text[96];
    snprintf(text, sizeof(text), "方案 %u/2\n%s",
             aircon_pairing_profile == AirconProfile::kMidea ? 1U : 2U,
             aircon_profile_name(aircon_pairing_profile));
    lv_label_set_text(aircon_pairing_profile_label, text);
  }
  if (aircon_pairing_status_label != nullptr) {
    lv_label_set_text(
        aircon_pairing_status_label,
        aircon_pairing_test_sent ? "测试已发送，请观察空调是否响应"
                                 : "准备发送：制冷 26°C · 自动风");
  }
  set_button_enabled(aircon_pairing_confirm_button,
                     aircon_pairing_test_sent);
  set_button_enabled(main_aircon_on_button, paired);
  set_button_enabled(main_aircon_off_button, paired);
  set_button_enabled(aircon_power_on_button, paired);
  set_button_enabled(aircon_power_off_button, paired);
  for (lv_obj_t *button : aircon_mode_buttons) {
    set_button_enabled(button, paired);
  }

  if (!paired) {
    if (main_aircon_status_label != nullptr) {
      lv_label_set_text(main_aircon_status_label,
                        "尚未匹配\n进入详情设置");
    }
    return;
  }

  if (main_aircon_status_label != nullptr) {
    char state[64];
    snprintf(state, sizeof(state), "%s\n%s · %u°C",
             aircon_power ? "已开启" : "已关闭",
             aircon_mode_name(aircon_mode), aircon_temperature);
    lv_label_set_text(main_aircon_status_label, state);
  }
  if (aircon_control_profile_label != nullptr) {
    lv_label_set_text(aircon_control_profile_label,
                      aircon_profile_name(aircon_profile));
  }
  if (aircon_control_state_label != nullptr) {
    char state[80];
    snprintf(state, sizeof(state), "%s · %s · %u°C · 自动风",
             aircon_power ? "已开启" : "已关闭", aircon_mode_name(aircon_mode),
             aircon_temperature);
    lv_label_set_text(aircon_control_state_label, state);
  }
  auto set_selected = [](lv_obj_t *button, bool selected) {
    if (button == nullptr) return;
    if (selected) {
      lv_obj_add_state(button, LV_STATE_CHECKED);
    } else {
      lv_obj_clear_state(button, LV_STATE_CHECKED);
    }
  };
  set_selected(main_aircon_on_button, aircon_power);
  set_selected(main_aircon_off_button, !aircon_power);
  set_selected(aircon_power_on_button, aircon_power);
  set_selected(aircon_power_off_button, !aircon_power);
  for (uint8_t i = 0; i < 4; ++i) {
    set_selected(aircon_mode_buttons[i],
                 i == static_cast<uint8_t>(aircon_mode));
  }
  if (aircon_temperature_label != nullptr) {
    char temperature[16];
    snprintf(temperature, sizeof(temperature), "%u°C", aircon_temperature);
    lv_label_set_text(aircon_temperature_label, temperature);
  }
}

void aircon_pair_test_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  // A test is a separate command. Leaving without confirmation must not
  // alter the previously selected remote's mode, target or power state.
  send_aircon_state(aircon_pairing_profile, AirconMode::kCool, 26, true);
  aircon_pairing_test_sent = true;
  render_aircon_view();
}

void aircon_pair_next_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  aircon_pairing_profile =
      aircon_pairing_profile == AirconProfile::kMidea
          ? AirconProfile::kCoolix
          : AirconProfile::kMidea;
  aircon_pairing_test_sent = false;
  render_aircon_view();
}

void aircon_pair_confirm_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      !aircon_pairing_test_sent) {
    return;
  }
  if (!save_aircon_settings(aircon_pairing_profile, AirconMode::kCool, 26, true)) {
    lv_label_set_text(aircon_pairing_status_label, "保存失败，请重试");
    return;
  }
  aircon_profile = aircon_pairing_profile;
  aircon_power = true;
  aircon_mode = AirconMode::kCool;
  aircon_temperature = 26;
  render_aircon_view();
  load_screen(aircon_screen);
}

void aircon_repair_event(lv_event_t *event) {
  show_aircon_model_event(event);
}

void aircon_power_command_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      aircon_profile == AirconProfile::kNone) {
    return;
  }
  // Home-card controls are children of a clickable navigation card. Keep a
  // direct power command from also opening the full remote page.
  lv_event_stop_bubbling(event);
  aircon_power = reinterpret_cast<uintptr_t>(
                     lv_event_get_user_data(event)) != 0;
  send_current_aircon_command();
  render_aircon_view();
}

void aircon_mode_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      aircon_profile == AirconProfile::kNone) {
    return;
  }
  aircon_mode = static_cast<AirconMode>(
      reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  aircon_power = true;
  send_current_aircon_command();
  render_aircon_view();
}

void aircon_temperature_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      aircon_profile == AirconProfile::kNone) {
    return;
  }
  const int8_t delta = static_cast<int8_t>(reinterpret_cast<intptr_t>(
      lv_event_get_user_data(event)));
  const uint8_t target = static_cast<uint8_t>(
      constrain(static_cast<int>(aircon_temperature) + delta, 17, 30));
  if (target == aircon_temperature) return;
  // Update the display immediately. A burst of taps needs only one full
  // infrared frame and flash write; power and mode commands still send now.
  aircon_temperature = target;
  temperature_pending = true;
  temperature_changed_at = millis();
  render_aircon_view();
}

void set_room_status(const char *text, uint32_t text_color = kThemeTextMuted) {
  if (room_status_label == nullptr) return;
  lv_label_set_text(room_status_label, text);
  lv_obj_set_style_text_color(room_status_label, color(text_color),
                              LV_PART_MAIN);
}

void set_room_save_enabled(bool enabled) {
  set_button_enabled(room_save_button, enabled);
}

using RoomLevel = ElectricityLocationLevel;

uint64_t room_clock_ms() {
  return static_cast<uint64_t>(esp_timer_get_time()) / 1000;
}

void reset_dropdown(lv_obj_t *dropdown, const char *text) {
  if (lv_dropdown_is_open(dropdown)) lv_dropdown_close(dropdown);
  lv_dropdown_set_options(dropdown, text);
  lv_obj_add_state(dropdown, LV_STATE_DISABLED);
}

void clear_numbers() {
  room_requests.cancel();
  room_number_items = nullptr;
  room_number_count = 0;
  pending_room.room_name = "";
  pending_room.room_id = "";
  reset_dropdown(room_number_dropdown, "请先选择楼层");
  set_room_save_enabled(false);
}

void clear_floors() {
  clear_numbers();
  room_floor_count = 0;
  pending_room.floor = 0;
  reset_dropdown(room_floor_dropdown, "请先选择建筑");
}

void clear_buildings() {
  clear_floors();
  room_building_items = nullptr;
  room_building_count = 0;
  pending_room.building_name = "";
  pending_room.building_id = "";
  reset_dropdown(room_building_dropdown, "请先选择区域");
}

// Offset by one to keep "请选择" available. Never select the first real
// room just because a stored ID disappeared from the school's list.
uint16_t fill_location_dropdown(lv_obj_t *dropdown,
                                const ElectricityLocationResult &list,
                                const String &id) {
  constexpr char prompt[] = "请选择";
  size_t length = sizeof(prompt) - 1;
  for (uint16_t i = 0; i < list.count; ++i) length += 1 + strlen(list.items[i].label);
  char *options = rooms::dropdown_text(list.level);
  if (length > rooms::kTextLimit || !options) {
    set_room_status("读取失败，请稍后刷新", kThemeDanger);
    return UINT16_MAX;
  }
  if (lv_dropdown_is_open(dropdown)) lv_dropdown_close(dropdown);
  memcpy(options, prompt, sizeof(prompt));
  char *cursor = options + sizeof(prompt) - 1;
  for (uint16_t i = 0; i < list.count; ++i) {
    *cursor++ = '\n';
    const size_t len = strlen(list.items[i].label);
    memcpy(cursor, list.items[i].label, len);
    cursor += len;
  }
  *cursor = '\0';
  const uint16_t selected = rooms::selection(list.items, list.count, id.c_str());
  lv_dropdown_set_options_static(dropdown, options);
  lv_dropdown_set_selected(dropdown, selected);
  lv_obj_clear_state(dropdown, LV_STATE_DISABLED);
  return selected;
}

void queue_room_list(RoomLevel level, const char *parent = "", int16_t floor = 0,
                     uint32_t delay_ms = 0) {
  set_room_save_enabled(false);
  rooms::Key key;
  if (!key.set(level, parent, floor)) {
    room_requests.cancel();
    set_room_status("请完整选择区域、建筑、楼层和房间", kThemeWarning);
    return;
  }
  room_requests.select(key, millis(), delay_ms);
  set_room_status("正在读取水电平台选项…", kThemeInfo);
}

void request_rooms_for_selected_floor(bool user_action) {
  reset_dropdown(room_number_dropdown, "正在读取房间…");
  queue_room_list(RoomLevel::kRooms, pending_room.building_id.c_str(),
                  pending_room.floor, user_action ? 180 : 0);
}

void build_floor_options(uint16_t index) {
  room_floor_count = 0;
  const auto &building = room_building_items[index];
  int32_t floor = building.floor_begin;
  String options = "请选择";
  uint8_t selected = 0;
  for (int i = 0; i < building.floor_count && room_floor_count < 32; ++i) {
    if (floor == 0) floor = 1;
    if (floor > INT16_MAX) break;
    room_floor_values[room_floor_count++] = static_cast<int16_t>(floor);
    options += '\n';
    options += String(floor);
    if (floor == pending_room.floor) selected = room_floor_count;
    ++floor;
  }
  if (!room_floor_count) {
    reset_dropdown(room_floor_dropdown, "暂无楼层");
    set_room_status("暂无楼层，请切换建筑", kThemeWarning);
    return;
  }
  lv_dropdown_set_options(room_floor_dropdown, options.c_str());
  lv_dropdown_set_selected(room_floor_dropdown, selected);
  lv_obj_clear_state(room_floor_dropdown, LV_STATE_DISABLED);
  if (selected) {
    request_rooms_for_selected_floor(false);
  } else {
    clear_numbers();
    pending_room.floor = 0;
    set_room_status("请选择楼层", kThemeInfo);
  }
}

void room_area_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || !room_area_count) return;
  const uint16_t selected = lv_dropdown_get_selected(room_area_dropdown);
  if (selected > room_area_count) return;
  clear_buildings();
  if (!selected) {
    pending_room.area_id = "";
    pending_room.area_name = "";
    set_room_status("请选择区域", kThemeInfo);
    return;
  }
  pending_room.area_id = room_area_items[selected - 1].id;
  pending_room.area_name = room_area_items[selected - 1].label;
  reset_dropdown(room_building_dropdown, "正在读取建筑…");
  queue_room_list(RoomLevel::kBuildings, pending_room.area_id.c_str(), 0, 180);
}

void room_building_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || !room_building_count) return;
  const uint16_t selected = lv_dropdown_get_selected(room_building_dropdown);
  if (selected > room_building_count) return;
  clear_floors();
  if (!selected) {
    pending_room.building_id = "";
    pending_room.building_name = "";
    set_room_status("请选择建筑", kThemeInfo);
    return;
  }
  pending_room.building_id = room_building_items[selected - 1].id;
  pending_room.building_name = room_building_items[selected - 1].label;
  build_floor_options(selected - 1);
}

void room_floor_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || !room_floor_count) return;
  const uint16_t selected = lv_dropdown_get_selected(room_floor_dropdown);
  if (selected > room_floor_count) return;
  clear_numbers();
  if (!selected) {
    pending_room.floor = 0;
    set_room_status("请选择楼层", kThemeInfo);
    return;
  }
  pending_room.floor = room_floor_values[selected - 1];
  request_rooms_for_selected_floor(true);
}

void select_room_number(uint16_t selected) {
  if (selected > room_number_count) return;
  if (!selected) {
    pending_room.room_id = "";
    pending_room.room_name = "";
    set_room_save_enabled(false);
    set_room_status("请选择房间", kThemeInfo);
    return;
  }
  pending_room.room_id = room_number_items[selected - 1].id;
  pending_room.room_name = room_number_items[selected - 1].label;
  set_room_status("选项已就绪，点击保存并查询", kThemeSuccess);
  set_room_save_enabled(true);
}

void room_number_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || !room_number_count) return;
  select_room_number(lv_dropdown_get_selected(room_number_dropdown));
}

// Called only for a matching key. The parent remains interactive while
// downloading children, and no LVGL object is ever touched by a worker.
void display_room_list(ElectricityLocationResult &list) {
  if (list.level == RoomLevel::kAreas) {
    room_area_items = list.items;
    room_area_count = list.count;
    const uint16_t selected = fill_location_dropdown(room_area_dropdown, list,
                                                     pending_room.area_id);
    if (selected == UINT16_MAX) return;
    if (!selected) {
      clear_buildings();
      pending_room.area_id = "";
      pending_room.area_name = "";
      set_room_status("请选择区域", kThemeInfo);
      return;
    }
    pending_room.area_name = list.items[selected - 1].label;
    queue_room_list(RoomLevel::kBuildings, pending_room.area_id.c_str());
  } else if (list.level == RoomLevel::kBuildings) {
    room_building_items = list.items;
    room_building_count = list.count;
    const uint16_t selected = fill_location_dropdown(room_building_dropdown, list,
                                                     pending_room.building_id);
    if (selected == UINT16_MAX) return;
    if (!selected) {
      clear_floors();
      pending_room.building_id = "";
      pending_room.building_name = "";
      set_room_status("请选择建筑", kThemeInfo);
      return;
    }
    pending_room.building_name = list.items[selected - 1].label;
    build_floor_options(selected - 1);
  } else {
    room_number_items = list.items;
    room_number_count = list.count;
    select_room_number(fill_location_dropdown(room_number_dropdown, list,
                                              pending_room.room_id));
  }
}

void begin_room_edit(bool refresh) {
  room_requests.cancel();
  set_room_save_enabled(false);
  room_area_count = room_building_count = room_number_count = room_floor_count = 0;
  room_area_items = room_building_items = room_number_items = nullptr;
  if (refresh) {
    areas.clear();
    buildings.clear();
    floors.clear();
  } else {
    pending_room = electricity_room;
  }
  reset_dropdown(room_area_dropdown, pending_room.area_id.isEmpty()
                     ? "请选择区域" : pending_room.area_name.c_str());
  reset_dropdown(room_building_dropdown, pending_room.building_id.isEmpty()
                     ? "请先选择区域" : pending_room.building_name.c_str());
  reset_dropdown(room_floor_dropdown, pending_room.floor
                     ? String(pending_room.floor).c_str() : "请先选择建筑");
  reset_dropdown(room_number_dropdown, pending_room.room_id.isEmpty()
                     ? "请先选择楼层" : pending_room.room_name.c_str());
  queue_room_list(RoomLevel::kAreas);
}

void show_electricity_room_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  load_screen(electricity_room_screen);
  begin_room_edit(false);
}

void reload_room_options_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED && !room_requests.pending) {
    if (!wifi_ready()) {
      set_room_status("请联网后刷新", kThemeWarning);
      return;
    }
    // A failed child download shouldn't force every parent to be downloaded
    // again. A refresh of a complete selection still bypasses the whole cache.
    if (room_floor_count && pending_room.floor && !room_number_count) {
      request_rooms_for_selected_floor(false);
    } else if (room_area_count && !pending_room.area_id.isEmpty() &&
               !room_building_count) {
      queue_room_list(RoomLevel::kBuildings, pending_room.area_id.c_str());
    } else {
      begin_room_edit(true);
    }
  }
}

void save_electricity_room_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  if (room_requests.pending || !room_number_count || pending_room.room_id.isEmpty()) {
    set_room_status("请完整选择区域、建筑、楼层和房间", kThemeWarning);
    return;
  }
  if (payment_order_is_active() || electricity_is_payment_running()) {
    set_room_status("当前缴费订单未结束，不能切换房间", kThemeWarning);
    return;
  }
  if (!electricity_can_change_room()) {
    set_room_status("查询任务尚未结束，请稍后再保存", kThemeWarning);
    return;
  }
  const bool changed = electricity_room.room_id != pending_room.room_id ||
                       electricity_room.area_id != pending_room.area_id ||
                       electricity_room.building_id != pending_room.building_id ||
                       electricity_room.floor != pending_room.floor;
  const bool renamed = electricity_room.room_name != pending_room.room_name ||
                       electricity_room.area_name != pending_room.area_name ||
                       electricity_room.building_name != pending_room.building_name;
  // Setting the room clears any queued balance. An unchanged selection
  // must keep that result so the UI can complete its in-flight refresh.
  if (((changed || renamed) && !save_electricity_room_settings()) ||
      (changed && !electricity_set_room_id(pending_room.room_id.c_str()))) {
    set_room_status("保存失败，请重试", kThemeDanger);
    return;
  }
  electricity_room = pending_room;
  refresh_electricity_room_button();
  if (changed) invalidate_electricity_cache();
  load_screen(electricity_screen);
  request_electricity_refresh();
}

void poll_room_location() {
  static uint32_t limited_since = 0;
  static bool limited = false;
  if (limited && millis() - limited_since >= 120000UL) limited = false;

  ElectricityLocationResult *result = nullptr;
  if (electricity_take_location_result(&result)) {
    const bool current = room_requests.completed();
    if (result && result->reason == ElectricityError::kRateLimited) {
      limited_since = millis();
      limited = true;
    }
    if (!current || !room_screen_open) {
      electricity_release_location_result(result);
    } else if (!result || !result->success || !result->count || !result->items ||
               result->level != room_requests.flight.level) {
      set_room_status(query_error_text(result ? result->reason : ElectricityError::kOther),
                      kThemeWarning);
      set_room_save_enabled(false);
      electricity_release_location_result(result);
    } else {
      const auto &key = room_requests.flight;
      const uint64_t now = room_clock_ms();
      switch (key.level) {
        case RoomLevel::kAreas: areas.put(key, result, now); break;
        case RoomLevel::kBuildings: buildings.put(key, result, now); break;
        case RoomLevel::kRooms: floors.put(key, result, now); break;
      }
      display_room_list(*result);
    }
  }

  if (!room_screen_open || !room_requests.pending) return;
  const auto &key = room_requests.wanted;
  // A warm reopen can consume all three cached lists in consecutive UI ticks.
  // Cache hits don't need Wi-Fi or the API semaphore.
  const uint64_t now = room_clock_ms();
  ElectricityLocationResult *cached = nullptr;
  switch (key.level) {
    case RoomLevel::kAreas: cached = areas.find(key, now); break;
    case RoomLevel::kBuildings: cached = buildings.find(key, now); break;
    case RoomLevel::kRooms: cached = floors.find(key, now); break;
  }
  if (cached) {
    room_requests.cancel();
    display_room_list(*cached);
    return;
  }

  if (!room_requests.ready(millis())) return;
  if (limited || !wifi_ready() || electricity_is_payment_running()) {
    set_room_status(limited ? "平台正忙，请稍后刷新" :
                   !wifi_ready() ? "请联网后刷新" : "缴费任务进行中，暂不能更换房间",
                   kThemeWarning);
    room_requests.cancel();
    return;
  }
  // An already running balance fetch may finish while the panel is opening.
  // Keep the latest selection queued until it gives up the school API.
  if (electricity_is_fetching() || electricity_is_location_querying()) return;
  if (!electricity_start_location_query(key.level, key.parent, key.floor)) {
    room_requests.cancel();
    set_room_status("平台正忙，请稍后刷新", kThemeWarning);
    return;
  }
  room_requests.started();
}

void scan_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    start_scan();
  }
}

void connect_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    connect_selected_network();
  }
}

void password_event(lv_event_t *event) {
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_CLICKED || code == LV_EVENT_FOCUSED) {
    show_keyboard();
  } else if (code == LV_EVENT_DEFOCUSED && keyboard_is_visible()) {
    keyboard_dismiss_requested = true;
  }
}

void keyboard_event(lv_event_t *event) {
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_READY) {
    connect_selected_network();
  } else if (code == LV_EVENT_CANCEL) {
    hide_keyboard();
  }
}

void payment_amount_event(lv_event_t *event) {
  // Move the field only after release, never under a finger on focus.
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    show_payment_keyboard();
  }
}

void payment_keyboard_event(lv_event_t *event) {
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
    hide_payment_keyboard();
  }
}

void open_payment_dialog(PaymentDialog action, const char *title,
                         const char *body, const char *button) {
  payment_dialog = action;
  payment_dialog_stage = local_payment_stage;
  payment_dialog_room = electricity_room.room_id;
  lv_label_set_text(payment_confirm_title, title);
  lv_label_set_text(payment_confirm_text, body);
  set_button_text(payment_confirm_button, button);
  lv_obj_clear_flag(payment_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(payment_confirm_overlay);
}

void payment_method_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      payment_dialog != PaymentDialog::kNone) return;
  hide_payment_keyboard();
  const auto method = static_cast<ElectricityPaymentMethod>(
      reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  const uint32_t cents = payment_amount_cents();
  if (!payment_guard::valid_method(method) || !ready_to_pay(cents)) return;
  pending_payment_method = method;
  pending_payment_amount_cents = cents;
  char text[320];
  snprintf(text, sizeof(text), "%s  ¥%.2f\n房间  %s\n%s · %s\n请核对房间与金额",
           payment_method_name(method), cents / 100.0, electricity_room.room_name.c_str(),
           electricity_room.area_name.c_str(), electricity_room.building_name.c_str());
  open_payment_dialog(PaymentDialog::kSubmit, "确认缴费信息", text, "申请二维码");
}

void start_new_payment_form() {
  const bool was_running = electricity_is_payment_running();
  if (!clear_persisted_payment_order()) {
    lv_label_set_text(payment_order_hint, "订单保存失败，请稍后重试");
    return;
  }
  electricity_cancel_payment_monitor();
  payment_cancel_pending = was_running;
  reset_order_ui();
  if (payment_amount_input) lv_textarea_set_text(payment_amount_input, "");
  set_payment_busy(was_running);
  set_payment_status(was_running ? "正在停止旧订单查询…" : "",
                     0x64748B);
}

void payment_view_qr_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED || payment_check_pending) return;
  const bool interrupted = local_payment_stage == LocalPaymentStage::kInterrupted;
  if (!interrupted && local_payment_stage != LocalPaymentStage::kConfirmationPaused) {
    show_payment_qr_overlay();
    return;
  }
  if (!wifi_ready()) {
    lv_label_set_text(payment_order_hint, "请先连接 WiFi 后再核验");
    return;
  }
  const bool started = interrupted
    ? electricity_start_interrupted_payment_verification(
        cached_payment_method, cached_payment_amount_cents, cached_payment_created_at,
        cached_payment_order_id.c_str(), cached_payment_room_id.c_str(),
        cached_payment_balance_before_yuan)
    : electricity_start_payment_recovery(
        cached_payment_method, cached_payment_amount_cents, cached_payment_created_at,
        cached_payment_order_id.c_str(), cached_payment_room_id.c_str(),
        cached_payment_balance_before_yuan);
  if (!started) {
    lv_label_set_text(payment_order_hint, "平台正忙，请稍后核验");
    return;
  }
  payment_check_pending = true;
  if (!interrupted) local_payment_stage = LocalPaymentStage::kRecovering;
  render_payment_view();
}

void payment_new_order_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED || payment_check_pending ||
      local_payment_stage == LocalPaymentStage::kRequesting) return;
  if (payment_order_is_active()) {
    if (local_payment_stage == LocalPaymentStage::kConfirmationPaused) {
      open_payment_dialog(PaymentDialog::kStop, "已核对学校记录？",
          "关闭会清除本机待核验记录。\n请确认学校已收到这笔缴费。\n请勿重复支付。", "确认关闭");
    } else {
      open_payment_dialog(PaymentDialog::kStop, "停止查询原订单",
          "本机将停止查询，不再保留记录。\n不会取消学校订单或退款。\n请先核对原订单，请勿重复支付。",
          "确认停止");
    }
  } else {
    start_new_payment_form();
  }
}

void payment_confirm_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  const auto action = payment_dialog;
  const bool current = payment_dialog_stage == local_payment_stage &&
                       payment_dialog_room == electricity_room.room_id;
  dismiss_payment_dialog();
  if (!current) return;
  if (action == PaymentDialog::kStop) {
    start_new_payment_form();
  } else if (action == PaymentDialog::kSubmit &&
             pending_payment_amount_cents == payment_amount_cents()) {
    request_payment(pending_payment_method, pending_payment_amount_cents);
  }
}

void payment_confirm_cancel_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) dismiss_payment_dialog();
}

void payment_qr_overlay_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    close_payment_qr_overlay();
    render_payment_view();
  }
}

void payment_qr_card_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED ||
      lv_event_get_code(event) == LV_EVENT_PRESSED) {
    lv_event_stop_bubbling(event);
  }
}

lv_obj_t *make_home_card(lv_obj_t *parent, const char *title, int16_t x,
                         uint32_t background, uint32_t pressed,
                         uint32_t foreground) {
  lv_obj_t *card = lv_btn_create(parent);
  lv_obj_set_pos(card, x, 76);
  lv_obj_set_size(card, 216, 388);
  lv_obj_set_style_radius(card, 18, LV_PART_MAIN);
  lv_obj_set_style_shadow_width(card, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(card, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_color(card, color(background), LV_PART_MAIN);
  lv_obj_set_style_bg_color(card, color(pressed),
                            LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_pad_all(card, 0, LV_PART_MAIN);

  lv_obj_t *title_label = make_label(card, title, 18, 22);
  lv_obj_set_style_text_color(title_label, color(foreground), LV_PART_MAIN);
  return card;
}

void create_main_screen() {
  main_screen = lv_scr_act();
  lv_obj_clear_flag(main_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(main_screen, color(kThemeBackground), LV_PART_MAIN);

  lv_obj_t *title = make_label(main_screen, "宿舍面板", 16, 27);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);
  main_wifi_chip = make_chip(main_screen, "WiFi 离线", 216, 14, 120);
  lv_obj_t *settings =
      make_button(main_screen, "网络设置", 352, 14, 112, 44, false);
  lv_obj_add_event_cb(settings, show_settings_event, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *aircon = make_home_card(main_screen, "空调遥控", 16,
                                    kThemeSurface, kThemePressed,
                                    kThemeTextMuted);
  lv_obj_t *aircon_hint = make_label(aircon, "详情", 154, 22);
  lv_obj_set_style_text_color(aircon_hint, color(kThemeInfo), LV_PART_MAIN);
  lv_obj_t *aircon_status =
      make_panel(aircon, 14, 70, 188, 164, kThemeSurface);
  lv_obj_set_style_bg_opa(aircon_status, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_add_event_cb(aircon_status, show_aircon_event, LV_EVENT_CLICKED,
                      nullptr);
  lv_obj_t *aircon_status_caption =
      make_label(aircon_status, "当前指令", 0, 22);
  lv_obj_set_width(aircon_status_caption, 188);
  lv_obj_set_style_text_align(aircon_status_caption, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(aircon_status_caption, color(kThemeTextMuted),
                              LV_PART_MAIN);
  main_aircon_status_label = make_label(
      aircon_status, "尚未匹配\n进入详情设置", 0, 68);
  lv_obj_set_width(main_aircon_status_label, 188);
  lv_obj_set_style_text_align(main_aircon_status_label, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(main_aircon_status_label, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_set_style_text_line_space(main_aircon_status_label, 12,
                                   LV_PART_MAIN);
  lv_obj_t *aircon_detail_hint =
      make_label(aircon, "点击空白处进入详细控制", 14, 244);
  lv_obj_set_width(aircon_detail_hint, 188);
  lv_obj_set_style_text_align(aircon_detail_hint, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(aircon_detail_hint, color(kThemeInfo),
                              LV_PART_MAIN);
  main_aircon_on_button =
      make_button(aircon, "开启\n空调", 12, 272, 92, 92, false);
  lv_obj_set_style_radius(main_aircon_on_button, 26, LV_PART_MAIN);
  style_selectable_button(main_aircon_on_button);
  lv_obj_add_event_cb(
      main_aircon_on_button, aircon_power_command_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(1)));
  main_aircon_off_button =
      make_button(aircon, "关闭\n空调", 112, 272, 92, 92, false);
  lv_obj_set_style_radius(main_aircon_off_button, 26, LV_PART_MAIN);
  style_selectable_button(main_aircon_off_button);
  lv_obj_add_event_cb(
      main_aircon_off_button, aircon_power_command_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(0)));
  lv_obj_add_event_cb(aircon, show_aircon_event, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *power = make_home_card(main_screen, "宿舍电费", 248,
                                   kThemeSurface, kThemePressed,
                                   kThemeTextMuted);
  home_balance_value = lv_label_create(power);
  lv_label_set_text(home_balance_value, "--.--");
  lv_obj_set_style_text_font(home_balance_value, &lv_font_montserrat_40,
                             LV_PART_MAIN);
  lv_obj_set_style_text_color(home_balance_value, color(kThemeText), LV_PART_MAIN);
  lv_obj_set_pos(home_balance_value, 18, 104);
  lv_obj_t *unit = make_label(power, "元", 18, 158);
  lv_obj_set_style_text_color(unit, color(kThemeTextMuted), LV_PART_MAIN);
  home_usage_value = make_label(power, "昨日用量\n--.-- 度", 18, 218);
  lv_obj_set_style_text_color(home_usage_value, color(kThemeTextMuted), LV_PART_MAIN);
  lv_obj_set_style_text_line_space(home_usage_value, 8, LV_PART_MAIN);
  home_power_hint = make_label(power, "查看电费详情", 18, 338);
  lv_obj_set_style_text_color(home_power_hint, color(kThemeInfo), LV_PART_MAIN);
  lv_obj_add_event_cb(power, show_electricity_event, LV_EVENT_CLICKED, nullptr);

  refresh_wifi_indicators();
}

void create_aircon_screen() {
  aircon_screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(aircon_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(aircon_screen, color(kThemeBackground), LV_PART_MAIN);

  lv_obj_t *back = make_button(aircon_screen, "返回", 16, 16, 104, 44, false);
  lv_obj_add_event_cb(back, show_main_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *title = make_label(aircon_screen, "空调遥控", 132, 29);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);
  lv_obj_t *model_settings =
      make_button(aircon_screen, "型号设置", 340, 16, 124, 44, false);
  lv_obj_add_event_cb(model_settings, show_aircon_model_event,
                      LV_EVENT_CLICKED, nullptr);

  aircon_unpaired_view = make_panel(aircon_screen, 16, 76, 448, 388,
                                    kThemeSurface);
  lv_obj_set_style_border_width(aircon_unpaired_view, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(aircon_unpaired_view, color(kThemeBorder),
                                LV_PART_MAIN);
  lv_obj_t *unpaired_ir = lv_label_create(aircon_unpaired_view);
  lv_label_set_text(unpaired_ir, "IR");
  lv_obj_set_style_text_font(unpaired_ir, &lv_font_montserrat_40,
                             LV_PART_MAIN);
  lv_obj_set_style_text_color(unpaired_ir, color(kThemeInfo), LV_PART_MAIN);
  lv_obj_set_pos(unpaired_ir, 194, 72);
  lv_obj_t *unpaired_title =
      make_label(aircon_unpaired_view, "尚未选择红外型号", 0, 150);
  lv_obj_set_width(unpaired_title, 448);
  lv_obj_set_style_text_align(unpaired_title, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(unpaired_title, color(kThemeText), LV_PART_MAIN);
  lv_obj_t *unpaired_hint =
      make_label(aircon_unpaired_view, "进入型号设置并逐个测试", 0, 192);
  lv_obj_set_width(unpaired_hint, 448);
  lv_obj_set_style_text_align(unpaired_hint, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_t *start_pairing = make_button(aircon_unpaired_view, "开始匹配", 64,
                                        264, 320, 60, true);
  lv_obj_add_event_cb(start_pairing, show_aircon_model_event, LV_EVENT_CLICKED,
                      nullptr);

  aircon_control_view = lv_obj_create(aircon_screen);
  lv_obj_set_pos(aircon_control_view, 16, 76);
  lv_obj_set_size(aircon_control_view, 448, 388);
  lv_obj_clear_flag(aircon_control_view, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_border_width(aircon_control_view, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(aircon_control_view, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_pad_all(aircon_control_view, 0, LV_PART_MAIN);

  lv_obj_t *control_status =
      make_panel(aircon_control_view, 0, 0, 448, 104, kThemeSurface);
  lv_obj_set_style_border_width(control_status, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(control_status, color(kThemeBorder),
                                LV_PART_MAIN);
  aircon_control_profile_label =
      make_label(control_status, "尚未匹配", 18, 18);
  lv_obj_set_width(aircon_control_profile_label, 412);
  lv_obj_set_style_text_color(aircon_control_profile_label, color(kThemeText),
                              LV_PART_MAIN);
  aircon_control_state_label =
      make_label(control_status, "已关闭 · 制冷 · 26°C", 18, 60);
  lv_obj_set_width(aircon_control_state_label, 412);
  lv_obj_set_style_text_color(aircon_control_state_label, color(kThemeInfo),
                              LV_PART_MAIN);
  aircon_power_on_button =
      make_button(aircon_control_view, "开启空调", 0, 120, 216, 56, false);
  style_selectable_button(aircon_power_on_button);
  lv_obj_add_event_cb(
      aircon_power_on_button, aircon_power_command_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(1)));
  aircon_power_off_button =
      make_button(aircon_control_view, "关闭空调", 232, 120, 216, 56, false);
  style_selectable_button(aircon_power_off_button);
  lv_obj_add_event_cb(
      aircon_power_off_button, aircon_power_command_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(0)));

  struct ModeButtonSpec {
    const char *label;
    AirconMode mode;
    int16_t x;
  };
  const ModeButtonSpec mode_buttons[] = {
      {"制冷", AirconMode::kCool, 0}, {"制热", AirconMode::kHeat, 112},
      {"送风", AirconMode::kFan, 224}, {"除湿", AirconMode::kDry, 336}};
  for (const auto &spec : mode_buttons) {
    lv_obj_t *button =
        make_button(aircon_control_view, spec.label, spec.x, 192, 104, 52,
                    false);
    style_selectable_button(button);
    aircon_mode_buttons[static_cast<uint8_t>(spec.mode)] = button;
    lv_obj_add_event_cb(
        button, aircon_mode_event, LV_EVENT_CLICKED,
        reinterpret_cast<void *>(static_cast<uintptr_t>(spec.mode)));
  }

  aircon_temperature_label = lv_label_create(aircon_control_view);
  lv_label_set_text(aircon_temperature_label, "26°C");
  lv_obj_set_style_text_font(aircon_temperature_label, &lv_font_montserrat_40,
                             LV_PART_MAIN);
  lv_obj_set_style_text_color(aircon_temperature_label, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_set_width(aircon_temperature_label, 160);
  lv_obj_set_style_text_align(aircon_temperature_label, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_pos(aircon_temperature_label, 144, 263);

  lv_obj_t *minus =
      make_button(aircon_control_view, "温度 -", 0, 312, 216, 68, false);
  lv_obj_add_event_cb(
      minus, aircon_temperature_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<intptr_t>(-1)));
  lv_obj_t *plus =
      make_button(aircon_control_view, "温度 +", 232, 312, 216, 68, false);
  lv_obj_add_event_cb(
      plus, aircon_temperature_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<intptr_t>(1)));

  render_aircon_view();
}

void create_aircon_model_screen() {
  aircon_model_screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(aircon_model_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(aircon_model_screen, color(kThemeBackground),
                            LV_PART_MAIN);

  lv_obj_t *back =
      make_button(aircon_model_screen, "返回", 16, 16, 104, 44, false);
  lv_obj_add_event_cb(back, show_aircon_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *title = make_label(aircon_model_screen, "红外型号设置", 144, 29);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);

  aircon_pairing_view = lv_obj_create(aircon_model_screen);
  lv_obj_set_pos(aircon_pairing_view, 16, 76);
  lv_obj_set_size(aircon_pairing_view, 448, 388);
  lv_obj_clear_flag(aircon_pairing_view, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_border_width(aircon_pairing_view, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(aircon_pairing_view, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_pad_all(aircon_pairing_view, 0, LV_PART_MAIN);

  lv_obj_t *pairing_status =
      make_panel(aircon_pairing_view, 0, 0, 448, 130, kThemeSurface);
  lv_obj_set_style_border_width(pairing_status, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(pairing_status, color(kThemeBorder),
                                LV_PART_MAIN);
  lv_obj_t *pairing_ir = lv_label_create(pairing_status);
  lv_label_set_text(pairing_ir, "IR");
  lv_obj_set_style_text_font(pairing_ir, &lv_font_montserrat_40, LV_PART_MAIN);
  lv_obj_set_style_text_color(pairing_ir, color(kThemeInfo), LV_PART_MAIN);
  lv_obj_set_pos(pairing_ir, 20, 30);
  aircon_pairing_profile_label =
      make_label(pairing_status, "方案 1/2", 96, 20);
  lv_obj_set_width(aircon_pairing_profile_label, 332);
  lv_obj_set_style_text_color(aircon_pairing_profile_label, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_set_style_text_line_space(aircon_pairing_profile_label, 5,
                                   LV_PART_MAIN);
  aircon_pairing_status_label =
      make_label(pairing_status, "准备发送：制冷 26°C · 自动风", 96, 88);
  lv_obj_set_width(aircon_pairing_status_label, 332);
  lv_obj_set_style_text_color(aircon_pairing_status_label, color(kThemeInfo),
                              LV_PART_MAIN);

  lv_obj_t *pair_test = make_button(aircon_pairing_view,
                                    "发送当前方案测试", 0, 148, 448, 60, true);
  lv_obj_add_event_cb(pair_test, aircon_pair_test_event, LV_EVENT_CLICKED,
                      nullptr);
  aircon_pairing_confirm_button = make_button(
      aircon_pairing_view, "有响应，保存", 0, 226, 216, 62, true);
  lv_obj_add_event_cb(aircon_pairing_confirm_button,
                      aircon_pair_confirm_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *pair_next = make_button(aircon_pairing_view, "无响应，下一个",
                                    232, 226, 216, 62, false);
  lv_obj_add_event_cb(pair_next, aircon_pair_next_event, LV_EVENT_CLICKED,
                      nullptr);
  lv_obj_t *pair_hint = make_label(
      aircon_pairing_view,
      "先将模块对准空调；测试会尝试开机并设置为制冷 26°C", 0, 320);
  lv_obj_set_width(pair_hint, 448);
  lv_obj_set_style_text_align(pair_hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(pair_hint, color(kThemeTextSubtle), LV_PART_MAIN);

  render_aircon_view();
}

#include "usage_view.h"

void create_electricity_screen() {
  electricity_screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(electricity_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(electricity_screen, color(kThemeBackground),
                            LV_PART_MAIN);

  lv_obj_t *back = make_button(electricity_screen, "返回", 16, 12, 88, 44,
                               false);
  lv_obj_add_event_cb(back, show_main_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *title = make_label(electricity_screen, "宿舍电费", 142, 24);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);
  electricity_room_button =
      make_button(electricity_screen, "房间设置", 248, 12, 128, 44, false);
  lv_obj_add_event_cb(electricity_room_button, show_electricity_room_event,
                      LV_EVENT_CLICKED, nullptr);
  electricity_refresh_button =
      make_button(electricity_screen, "刷新", 384, 12, 80, 44, false);
  lv_obj_add_event_cb(electricity_refresh_button, refresh_electricity_event,
                      LV_EVENT_CLICKED, nullptr);

  auto style_data_card = [](lv_obj_t *card) {
    lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(card, color(kThemeBorder), LV_PART_MAIN);
  };
  auto metric = [](lv_obj_t *card, const char *unit, uint32_t ink, int max_width) {
    auto *value = lv_label_create(card);
    lv_label_set_text(value, "--.--");
    lv_obj_set_style_text_font(value, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(value, color(ink), LV_PART_MAIN);
    lv_obj_set_style_max_width(value, max_width, LV_PART_MAIN);
    lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(value, 12, 33);
    auto *suffix = make_label(card, unit, 12, 36);
    lv_obj_set_style_text_color(suffix, color(kThemeTextMuted), LV_PART_MAIN);
    lv_obj_add_event_cb(value, [](lv_event_t *event) {
      auto *suffix = static_cast<lv_obj_t *>(lv_event_get_user_data(event));
      lv_obj_set_x(suffix, 12 + lv_obj_get_width(lv_event_get_target(event)) + 5);
    }, LV_EVENT_SIZE_CHANGED, suffix);
    return value;
  };
  lv_obj_t *balance = make_panel(electricity_screen, 16, 68, 216, 66,
                                 kThemeSurface);
  style_data_card(balance);
  make_label(balance, "剩余电费", 12, 8);
  balance_status_label = make_label(balance, "", 94, 8);
  lv_obj_set_width(balance_status_label, 110);
  lv_obj_set_style_text_align(balance_status_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
  electricity_balance_value = metric(balance, "元", kThemeText, 84);
  lv_obj_add_event_cb(balance, usage_view::draw_remaining, LV_EVENT_DRAW_MAIN, nullptr);

  lv_obj_t *usage = make_panel(electricity_screen, 248, 68, 216, 66,
                               kThemeSurface);
  style_data_card(usage);
  make_label(usage, "昨日用量", 12, 8);
  electricity_usage_value = metric(usage, "度", kThemeText, 168);

  lv_obj_t *arrears = make_panel(electricity_screen, 16, 142, 216, 66,
                                 kThemeSurface);
  style_data_card(arrears);
  make_label(arrears, "历史欠费", 12, 8);
  electricity_arrears_value = metric(arrears, "元", kThemeSuccess, 168);

  lv_obj_t *refresh = make_panel(electricity_screen, 248, 142, 216, 66,
                                 kThemeSurface);
  style_data_card(refresh);
  make_label(refresh, "刷新时间", 12, 8);
  electricity_refresh_time_label = make_label(refresh, "--", 12, 36);
  lv_obj_set_width(electricity_refresh_time_label, 192);
  lv_label_set_long_mode(electricity_refresh_time_label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(electricity_refresh_time_label, color(kThemeText),
                              LV_PART_MAIN);

  usage_button = make_panel(electricity_screen, 16, 216, 448, 108, kThemeSurface);
  style_data_card(usage_button);
  lv_obj_add_flag(usage_button, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(usage_button, color(kThemePressed), LV_STATE_PRESSED);
  lv_obj_add_event_cb(usage_button, usage_view::draw_summary, LV_EVENT_DRAW_MAIN, nullptr);
  lv_obj_add_event_cb(usage_button, usage_view::open, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *payment_panel =
      make_panel(electricity_screen, 16, 332, 448, 136, kThemeSurface);
  lv_obj_set_style_border_width(payment_panel, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(payment_panel, color(kThemeBorder), LV_PART_MAIN);

  payment_form_view = lv_obj_create(payment_panel);
  lv_obj_set_pos(payment_form_view, 0, 0);
  lv_obj_set_size(payment_form_view, 446, 134);
  lv_obj_clear_flag(payment_form_view, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_opa(payment_form_view, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_form_view, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(payment_form_view, 0, LV_PART_MAIN);
  lv_obj_t *payment_title =
      make_label(payment_form_view, "缴费金额", 16, 24);
  lv_obj_set_style_text_color(payment_title, color(kThemeText), LV_PART_MAIN);
  payment_amount_input = lv_textarea_create(payment_form_view);
  lv_obj_set_pos(payment_amount_input, 100, 12);
  lv_obj_set_size(payment_amount_input, 330, 44);
  lv_textarea_set_one_line(payment_amount_input, true);
  lv_textarea_set_accepted_chars(payment_amount_input, "0123456789.");
  lv_textarea_set_max_length(payment_amount_input, 9);
  lv_textarea_set_placeholder_text(payment_amount_input,
                                   "输入金额，最低 0.01 元");
  lv_obj_set_style_text_font(payment_amount_input, &ui_font_cn_16,
                             LV_PART_MAIN);
  lv_obj_set_style_radius(payment_amount_input, 12, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_amount_input, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(payment_amount_input, color(kThemeBorder),
                                LV_PART_MAIN);
  lv_obj_set_style_border_color(payment_amount_input, color(kThemeInfo),
                                LV_PART_MAIN | LV_STATE_FOCUSED);
  lv_obj_set_style_bg_color(payment_amount_input, color(kThemeSurfaceAlt),
                            LV_PART_MAIN);
  lv_obj_set_style_text_color(payment_amount_input, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(payment_amount_input, color(kThemeTextSubtle),
                              LV_PART_TEXTAREA_PLACEHOLDER);
  lv_obj_add_event_cb(payment_amount_input, payment_amount_event, LV_EVENT_ALL,
                      nullptr);

  payment_status_label =
      make_label(payment_form_view, "", 16, 56);
  lv_obj_set_size(payment_status_label, 416, 20);
  lv_label_set_long_mode(payment_status_label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(payment_status_label, color(kThemeTextSubtle),
                              LV_PART_MAIN);

  wechat_pay_button =
      make_button(payment_form_view, "微信支付", 16, 70, 198, 50, true);
  lv_obj_set_style_bg_color(wechat_pay_button, color(0x07C160), LV_PART_MAIN);
  lv_obj_set_style_bg_color(wechat_pay_button, color(0x059B4C),
                            LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_add_event_cb(
      wechat_pay_button, payment_method_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(
          ElectricityPaymentMethod::kWechat)));

  alipay_pay_button =
      make_button(payment_form_view, "支付宝", 232, 70, 198, 50, true);
  lv_obj_set_style_bg_color(alipay_pay_button, color(0x1677FF), LV_PART_MAIN);
  lv_obj_set_style_bg_color(alipay_pay_button, color(0x0E5FCC),
                            LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_add_event_cb(
      alipay_pay_button, payment_method_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(
          ElectricityPaymentMethod::kAlipay)));

  payment_order_view = lv_obj_create(payment_panel);
  lv_obj_set_pos(payment_order_view, 0, 0);
  lv_obj_set_size(payment_order_view, 446, 134);
  lv_obj_clear_flag(payment_order_view, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_opa(payment_order_view, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_order_view, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(payment_order_view, 0, LV_PART_MAIN);
  payment_order_title = make_label(payment_order_view, "当前缴费", 16, 7);
  lv_obj_set_size(payment_order_title, 414, 20);
  lv_label_set_long_mode(payment_order_title, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(payment_order_title, color(kThemeText), LV_PART_MAIN);
  payment_order_state = make_label(payment_order_view, "等待扫码付款", 16, 30);
  lv_obj_set_width(payment_order_state, 414);
  payment_order_hint = make_label(payment_order_view, "", 16, 53);
  lv_obj_set_width(payment_order_hint, 414);
  lv_label_set_long_mode(payment_order_hint, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(payment_order_hint, color(kThemeTextSubtle), LV_PART_MAIN);
  payment_view_qr_button =
      make_button(payment_order_view, "查看二维码", 16, 78, 198, 46, true);
  lv_obj_add_event_cb(payment_view_qr_button, payment_view_qr_event,
                      LV_EVENT_CLICKED, nullptr);
  payment_new_order_button =
      make_button(payment_order_view, "新建缴费", 232, 78, 198, 46, false);
  lv_obj_add_event_cb(payment_new_order_button, payment_new_order_event,
                      LV_EVENT_CLICKED, nullptr);
  lv_obj_add_flag(payment_order_view, LV_OBJ_FLAG_HIDDEN);

  payment_qr_overlay = lv_obj_create(lv_layer_top());
  lv_obj_set_pos(payment_qr_overlay, 0, 0);
  lv_obj_set_size(payment_qr_overlay, 480, 480);
  lv_obj_clear_flag(payment_qr_overlay, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(payment_qr_overlay, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_radius(payment_qr_overlay, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_qr_overlay, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(payment_qr_overlay, 0, LV_PART_MAIN);
  lv_obj_set_style_bg_color(payment_qr_overlay, color(0x020617), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(payment_qr_overlay, LV_OPA_60, LV_PART_MAIN);
  lv_obj_add_event_cb(payment_qr_overlay, payment_qr_overlay_event,
                      LV_EVENT_CLICKED, nullptr);

  lv_obj_t *qr_card = make_panel(payment_qr_overlay, 30, 12, 420, 456,
                                 kThemeSurface);
  lv_obj_set_style_border_width(qr_card, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(qr_card, color(kThemeBorder), LV_PART_MAIN);
  lv_obj_add_flag(qr_card, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(qr_card, payment_qr_card_event, LV_EVENT_ALL, nullptr);
  payment_qr_title = make_label(qr_card, "支付二维码", 20, 17);
  lv_obj_set_width(payment_qr_title, 380);
  lv_obj_set_style_text_align(payment_qr_title, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(payment_qr_title, color(kThemeText), LV_PART_MAIN);
  // LVGL only centers the symbol. Reserve a white quiet zone on every side,
  // even for version 1 (21 modules, 12 pixels each on this canvas).
  auto *paper = make_panel(qr_card, 34, 46, 352, 352, 0xFFFFFF);
  lv_obj_set_style_radius(paper, 0, LV_PART_MAIN);
  lv_obj_set_style_border_width(paper, 0, LV_PART_MAIN);
  payment_qr_object =
      lv_qrcode_create(paper, 256, color(0x000000), color(0xFFFFFF));
  lv_obj_center(payment_qr_object);
  payment_qr_hint = make_label(qr_card, "", 20, 417);
  lv_obj_set_width(payment_qr_hint, 192);
  auto *close_qr = make_button(qr_card, "关闭", 242, 404, 152, 44, false);
  lv_obj_add_event_cb(close_qr, payment_qr_overlay_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_set_style_text_align(payment_qr_hint, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_line_space(payment_qr_hint, 7, LV_PART_MAIN);
  lv_obj_set_style_text_color(payment_qr_hint, color(kThemeTextMuted), LV_PART_MAIN);
  lv_obj_add_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);

  payment_confirm_overlay = lv_obj_create(lv_layer_top());
  lv_obj_set_pos(payment_confirm_overlay, 0, 0);
  lv_obj_set_size(payment_confirm_overlay, 480, 480);
  lv_obj_clear_flag(payment_confirm_overlay, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(payment_confirm_overlay, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(payment_confirm_overlay, color(0x020617), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(payment_confirm_overlay, LV_OPA_60, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_confirm_overlay, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(payment_confirm_overlay, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(payment_confirm_overlay, 0, LV_PART_MAIN);
  lv_obj_t *confirm_card =
      make_panel(payment_confirm_overlay, 32, 92, 416, 296, kThemeSurface);
  lv_obj_set_style_border_width(confirm_card, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(confirm_card, color(kThemeBorder), LV_PART_MAIN);
  lv_obj_add_flag(confirm_card, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(confirm_card, payment_qr_card_event, LV_EVENT_ALL,
                      nullptr);
  payment_confirm_title = make_label(confirm_card, "确认缴费信息", 20, 20);
  payment_confirm_text = make_label(confirm_card, "", 20, 60);
  lv_obj_set_size(payment_confirm_text, 376, 152);
  lv_label_set_long_mode(payment_confirm_text, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_line_space(payment_confirm_text, 7, LV_PART_MAIN);
  lv_obj_t *cancel = make_button(confirm_card, "取消", 20, 224, 176, 52, false);
  lv_obj_add_event_cb(cancel, payment_confirm_cancel_event, LV_EVENT_CLICKED,
                      nullptr);
  payment_confirm_button =
      make_button(confirm_card, "申请二维码", 220, 224, 176, 52, true);
  lv_obj_add_event_cb(payment_confirm_button, payment_confirm_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_add_flag(payment_confirm_overlay, LV_OBJ_FLAG_HIDDEN);

  refresh_electricity_room_button();
}

void dropdown_ready_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_READY) return;
  lv_obj_t *list = lv_dropdown_get_list(lv_event_get_target(event));
  if (list == nullptr) return;
  // The expanded list is reparented to the screen and therefore does not
  // inherit the dropdown's Chinese font or dark theme.
  lv_obj_set_style_text_font(list, &ui_font_cn_16, LV_PART_MAIN);
  lv_obj_set_style_text_font(list, &ui_font_cn_16, LV_PART_SELECTED);
  lv_obj_set_style_text_color(list, color(kThemeText), LV_PART_MAIN);
  lv_obj_set_style_text_color(list, color(kThemeText), LV_PART_SELECTED);
  lv_obj_set_style_bg_color(list, color(kThemeSurfaceAlt), LV_PART_MAIN);
  lv_obj_set_style_bg_color(list, color(kThemeAccent), LV_PART_SELECTED);
  lv_obj_set_style_border_color(list, color(kThemeBorder), LV_PART_MAIN);
}

void style_dropdown_indicator(lv_obj_t *dropdown) {
  // LV_SYMBOL_DOWN belongs to LVGL's icon font, not the custom Chinese font.
  lv_obj_set_style_text_font(dropdown, LV_FONT_DEFAULT, LV_PART_INDICATOR);
  lv_obj_set_style_text_color(dropdown, color(kThemeTextMuted),
                              LV_PART_INDICATOR);
}

void style_room_dropdown(lv_obj_t *dropdown) {
  lv_obj_set_size(dropdown, 448, 48);
  lv_obj_set_style_radius(dropdown, 12, LV_PART_MAIN);
  lv_obj_set_style_border_width(dropdown, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(dropdown, color(kThemeBorder), LV_PART_MAIN);
  lv_obj_set_style_bg_color(dropdown, color(kThemeSurfaceAlt), LV_PART_MAIN);
  lv_obj_set_style_text_color(dropdown, color(kThemeText), LV_PART_MAIN);
  lv_obj_set_style_text_font(dropdown, &ui_font_cn_16, LV_PART_MAIN);
  style_dropdown_indicator(dropdown);
  lv_obj_set_style_pad_left(dropdown, 14, LV_PART_MAIN);
  lv_obj_set_style_pad_top(dropdown, 13, LV_PART_MAIN);
  lv_obj_add_event_cb(dropdown, dropdown_ready_event, LV_EVENT_READY,
                      nullptr);
}

void create_electricity_room_screen() {
  electricity_room_screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(electricity_room_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(electricity_room_screen, color(kThemeBackground),
                            LV_PART_MAIN);

  lv_obj_t *back =
      make_button(electricity_room_screen, "返回", 16, 16, 104, 44, false);
  lv_obj_add_event_cb(back, show_electricity_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *reload = make_button(electricity_room_screen, "刷新", 360, 16, 104, 44, false);
  lv_obj_add_event_cb(reload, reload_room_options_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *title = make_label(electricity_room_screen, "房间设置", 208, 29);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);

  room_status_label =
      make_label(electricity_room_screen, "联网后读取水电平台选项", 16, 70);
  lv_obj_set_size(room_status_label, 448, 20);
  lv_label_set_long_mode(room_status_label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_align(room_status_label, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);

  make_label(electricity_room_screen, "区域", 16, 96);
  room_area_dropdown = lv_dropdown_create(electricity_room_screen);
  lv_obj_set_pos(room_area_dropdown, 16, 118);
  style_room_dropdown(room_area_dropdown);
  lv_dropdown_set_options(room_area_dropdown, electricity_room.area_name.c_str());
  lv_obj_add_event_cb(room_area_dropdown, room_area_changed_event,
                      LV_EVENT_VALUE_CHANGED, nullptr);

  make_label(electricity_room_screen, "建筑", 16, 174);
  room_building_dropdown = lv_dropdown_create(electricity_room_screen);
  lv_obj_set_pos(room_building_dropdown, 16, 196);
  style_room_dropdown(room_building_dropdown);
  lv_dropdown_set_options(room_building_dropdown,
                          electricity_room.building_name.c_str());
  lv_obj_add_event_cb(room_building_dropdown, room_building_changed_event,
                      LV_EVENT_VALUE_CHANGED, nullptr);

  make_label(electricity_room_screen, "楼层/单元", 16, 252);
  room_floor_dropdown = lv_dropdown_create(electricity_room_screen);
  lv_obj_set_pos(room_floor_dropdown, 16, 274);
  style_room_dropdown(room_floor_dropdown);
  lv_dropdown_set_options(room_floor_dropdown,
                          String(electricity_room.floor).c_str());
  lv_obj_add_event_cb(room_floor_dropdown, room_floor_changed_event,
                      LV_EVENT_VALUE_CHANGED, nullptr);

  make_label(electricity_room_screen, "房间", 16, 330);
  room_number_dropdown = lv_dropdown_create(electricity_room_screen);
  lv_obj_set_pos(room_number_dropdown, 16, 352);
  style_room_dropdown(room_number_dropdown);
  lv_dropdown_set_options(room_number_dropdown,
                          electricity_room.room_name.c_str());
  lv_obj_add_event_cb(room_number_dropdown, room_number_changed_event,
                      LV_EVENT_VALUE_CHANGED, nullptr);

  room_save_button = make_button(electricity_room_screen, "保存并查询", 16,
                                 416, 448, 52, true);
  lv_obj_add_event_cb(room_save_button, save_electricity_room_event,
                      LV_EVENT_CLICKED, nullptr);
}

void create_settings_screen() {
  settings_screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(settings_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scrollbar_mode(settings_screen, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_style_bg_color(settings_screen, color(kThemeBackground),
                            LV_PART_MAIN);

  lv_obj_t *back =
      make_button(settings_screen, "返回", 16, 16, 104, 44, false);
  lv_obj_add_event_cb(back, show_main_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *title = make_label(settings_screen, "网络设置", 144, 29);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);
  settings_wifi_chip = make_chip(settings_screen, "WiFi 离线", 336, 16, 128);

  make_label(settings_screen, "选择 WiFi 网络", 16, 86);
  network_dropdown = lv_dropdown_create(settings_screen);
  lv_obj_set_pos(network_dropdown, 16, 111);
  lv_obj_set_size(network_dropdown, 276, 54);
  lv_dropdown_set_options(network_dropdown, "请先扫描附近网络");
  lv_obj_set_style_radius(network_dropdown, 12, LV_PART_MAIN);
  lv_obj_set_style_border_color(network_dropdown, color(kThemeBorder), LV_PART_MAIN);
  lv_obj_set_style_border_width(network_dropdown, 1, LV_PART_MAIN);
  lv_obj_set_style_bg_color(network_dropdown, color(kThemeSurfaceAlt), LV_PART_MAIN);
  lv_obj_set_style_text_font(network_dropdown, &ui_font_cn_16, LV_PART_MAIN);
  style_dropdown_indicator(network_dropdown);
  lv_obj_set_style_text_color(network_dropdown, color(kThemeText), LV_PART_MAIN);
  lv_obj_set_style_pad_left(network_dropdown, 14, LV_PART_MAIN);
  lv_obj_set_style_pad_top(network_dropdown, 16, LV_PART_MAIN);
  lv_obj_add_event_cb(network_dropdown, dropdown_ready_event, LV_EVENT_READY,
                      nullptr);
  lv_obj_add_event_cb(network_dropdown, network_changed_event,
                      LV_EVENT_VALUE_CHANGED, nullptr);

  scan_button =
      make_button(settings_screen, "重新扫描", 304, 111, 160, 54, false);
  lv_obj_add_event_cb(scan_button, scan_event, LV_EVENT_CLICKED, nullptr);

  make_label(settings_screen, "WiFi 密码", 16, 177);
  password_input = lv_textarea_create(settings_screen);
  lv_obj_set_pos(password_input, 16, 202);
  lv_obj_set_size(password_input, 448, 54);
  lv_textarea_set_one_line(password_input, true);
  lv_textarea_set_password_mode(password_input, true);
  lv_textarea_set_max_length(password_input, 64);
  lv_textarea_set_placeholder_text(password_input, "输入密码；开放网络可留空");
  lv_obj_set_style_text_font(password_input, &ui_font_cn_16, LV_PART_MAIN);
  lv_obj_set_style_radius(password_input, 12, LV_PART_MAIN);
  lv_obj_set_style_border_color(password_input, color(kThemeBorder), LV_PART_MAIN);
  lv_obj_set_style_border_color(password_input, color(kThemeInfo),
                                LV_PART_MAIN | LV_STATE_FOCUSED);
  lv_obj_set_style_border_width(password_input, 1, LV_PART_MAIN);
  lv_obj_set_style_bg_color(password_input, color(kThemeSurfaceAlt), LV_PART_MAIN);
  lv_obj_set_style_text_color(password_input, color(kThemeText), LV_PART_MAIN);
  lv_obj_set_style_text_color(password_input, color(kThemeTextSubtle),
                              LV_PART_TEXTAREA_PLACEHOLDER);
  lv_obj_add_event_cb(password_input, password_event, LV_EVENT_ALL, nullptr);

  wifi_status_panel =
      make_panel(settings_screen, 16, 272, 448, 58, kThemeSurfaceAlt);
  wifi_status_label = lv_label_create(wifi_status_panel);
  lv_label_set_text(wifi_status_label, "准备就绪，点击重新扫描");
  set_label_font(wifi_status_label);
  lv_obj_set_width(wifi_status_label, 416);
  lv_obj_set_style_text_align(wifi_status_label, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_color(wifi_status_label, color(kThemeTextMuted),
                              LV_PART_MAIN);
  lv_obj_center(wifi_status_label);

  connect_button =
      make_button(settings_screen, "连接并保存", 16, 346, 448, 58, true);
  lv_obj_add_event_cb(connect_button, connect_event, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *hint = make_label(
      settings_screen, "WiFi 用于电费查询与缴费", 16, 421);
  lv_obj_set_width(hint, 448);
  lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_color(hint, color(kThemeTextSubtle), LV_PART_MAIN);

  keyboard = nullptr;
  refresh_wifi_indicators();
}

void create_ui() {
  create_main_screen();
  create_aircon_screen();
  create_aircon_model_screen();
  create_electricity_screen();
  create_electricity_room_screen();
  create_settings_screen();
}

void initialize_display_and_touch() {
  Serial.printf("[touch] GT911 %s at 0x%02X\n",
                touch_panel::begin() ? "detected" : "not detected",
                touch_panel::address());

  display->begin(11000000);
  display->fillScreen(BLACK);

  ledcSetup(0, 600, 8);
  ledcAttachPin(kBacklightPin, 0);
  ledcWrite(0, 170);

  lv_init();
  auto *buffer = static_cast<lv_color_t *>(heap_caps_malloc(
      sizeof(lv_color_t) * kScreenWidth * 80,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (buffer == nullptr) {
    Serial.println("[display] LVGL buffer allocation failed");
    while (true) {
      delay(1000);
    }
  }

  lv_disp_draw_buf_init(&draw_buffer, buffer, nullptr, kScreenWidth * 80);
  lv_disp_drv_init(&display_driver);
  display_driver.hor_res = kScreenWidth;
  display_driver.ver_res = kScreenHeight;
  display_driver.flush_cb = display_flush;
  display_driver.draw_buf = &draw_buffer;
  lv_disp_t *registered_display = lv_disp_drv_register(&display_driver);
  lv_theme_t *dark_theme = lv_theme_default_init(
      registered_display, color(kThemeAccent), color(kThemeSuccess), true,
      &ui_font_cn_16);
  lv_disp_set_theme(registered_display, dark_theme);

  static lv_indev_drv_t input_driver;
  lv_indev_drv_init(&input_driver);
  input_driver.type = LV_INDEV_TYPE_POINTER;
  input_driver.read_cb = touch_read;
  lv_indev_drv_register(&input_driver);
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(250);
  Serial.println("\n[boot] Aircon and Electricity Panel");
  Serial.printf("[boot] free heap=%u, free PSRAM=%u\n", ESP.getFreeHeap(),
                ESP.getFreePsram());

  initialize_display_and_touch();
  initialize_aircon_ir();
  load_aircon_settings();
  load_electricity_room_settings();
  create_ui();
  electricity_client_begin();
  if (!electricity_room.room_id.isEmpty()) {
    electricity_set_room_id(electricity_room.room_id.c_str());
  }
  load_cached_electricity();
  load_cached_payment_order();
  // Keep station configuration in RAM and use the app's existing NVS
  // namespace for confirmed credentials. poll_wifi owns reconnect timing.
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  load_wifi_credentials();
  set_dropdown_to_saved_network();

  if (!saved_ssid.isEmpty()) {
    start_connection(saved_ssid, saved_password, false);
  } else {
    start_scan();
  }

  Serial.println("[boot] UI ready");
}

void loop() {
  poll_wifi();
  poll_payment();
  poll_electricity();
  poll_room_location();
  usage_view::poll();
  lv_timer_handler();
  if (temperature_pending && millis() - temperature_changed_at >= 180) {
    send_current_aircon_command();
  }
  if (keyboard_dismiss_requested) {
    keyboard_dismiss_requested = false;
    hide_keyboard();
  }
  if (payment_keyboard_dismiss_requested) {
    payment_keyboard_dismiss_requested = false;
    hide_payment_keyboard();
  }
  delay(5);
}
