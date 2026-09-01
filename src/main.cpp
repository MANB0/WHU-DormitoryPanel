#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <ir_Coolix.h>
#include <ir_Midea.h>
#include <lvgl.h>
#include <extra/libs/qrcode/lv_qrcode.h>
#include <math.h>

#include "electricity_client.h"
#include "silent_serial.h"
#include "touch_panel.h"

LV_FONT_DECLARE(ui_font_cn_16);

namespace {

constexpr uint16_t kScreenWidth = 480;
constexpr uint16_t kScreenHeight = 480;
constexpr uint8_t kBacklightPin = 38;
constexpr uint8_t kIrTransmitPin = 43;
constexpr uint8_t kMaxNetworks = 20;
constexpr uint32_t kConnectTimeoutMs = 20000;
constexpr uint32_t kElectricityRefreshIntervalMs = 30UL * 60UL * 1000UL;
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
lv_obj_t *electricity_balance_value = nullptr;
lv_obj_t *electricity_usage_value = nullptr;
lv_obj_t *electricity_arrears_value = nullptr;
lv_obj_t *electricity_meter_label = nullptr;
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
lv_obj_t *payment_qr_result = nullptr;
lv_obj_t *payment_form_view = nullptr;
lv_obj_t *payment_order_view = nullptr;
lv_obj_t *payment_order_title = nullptr;
lv_obj_t *payment_order_state = nullptr;
lv_obj_t *payment_order_steps = nullptr;
lv_obj_t *payment_order_hint = nullptr;
lv_obj_t *payment_view_qr_button = nullptr;
lv_obj_t *payment_new_order_button = nullptr;
lv_obj_t *payment_confirm_overlay = nullptr;
lv_obj_t *payment_confirm_text = nullptr;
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

IRMideaAC midea_aircon(kIrTransmitPin);
IRCoolixAC coolix_aircon(kIrTransmitPin);

String scanned_ssids[kMaxNetworks];
uint8_t scanned_count = 0;
bool scan_running = false;
uint32_t scan_started_at = 0;

enum class ConnectionState : uint8_t {
  kIdle,
  kConnecting,
  kConnected,
  kFailed,
};

ConnectionState connection_state = ConnectionState::kIdle;
uint32_t connection_started_at = 0;
String pending_ssid;
String pending_password;
bool save_pending_credentials = false;
String saved_ssid;
String saved_password;
bool wifi_was_connected = false;

bool touch_was_pressed = false;
bool keyboard_dismiss_requested = false;
bool payment_keyboard_dismiss_requested = false;
bool electricity_refresh_pending = false;
bool electricity_has_live_data = false;
uint32_t electricity_last_success_ms = 0;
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
bool payment_recovery_pending = false;
bool cached_payment_channel_confirmed = false;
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
};

LocalPaymentStage local_payment_stage = LocalPaymentStage::kNone;
LocalPaymentStage payment_stage_before_new_request = LocalPaymentStage::kNone;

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
void render_payment_view();
void clear_persisted_payment_order();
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

void save_aircon_settings() {
  Preferences preferences;
  if (!preferences.begin("aircon", false)) return;
  preferences.putUChar("profile", static_cast<uint8_t>(aircon_profile));
  preferences.putBool("power", aircon_power);
  preferences.putUChar("temp", aircon_temperature);
  preferences.putUChar("mode", static_cast<uint8_t>(aircon_mode));
  preferences.end();
}

void load_electricity_room_settings() {
  Preferences preferences;
  if (!preferences.begin("room", true)) return;
  electricity_room.area_name =
      preferences.getString("area", electricity_room.area_name);
  electricity_room.area_id = preferences.getString("area_id", "");
  electricity_room.building_name =
      preferences.getString("building", electricity_room.building_name);
  electricity_room.building_id = preferences.getString("build_id", "");
  electricity_room.floor =
      static_cast<int16_t>(preferences.getInt("floor", electricity_room.floor));
  electricity_room.room_name =
      preferences.getString("room", electricity_room.room_name);
  electricity_room.room_id =
      preferences.getString("room_id", electricity_room.room_id);
  preferences.end();
  pending_room = electricity_room;
}

void save_electricity_room_settings() {
  Preferences preferences;
  if (!preferences.begin("room", false)) return;
  preferences.putString("area", electricity_room.area_name);
  preferences.putString("area_id", electricity_room.area_id);
  preferences.putString("building", electricity_room.building_name);
  preferences.putString("build_id", electricity_room.building_id);
  preferences.putInt("floor", electricity_room.floor);
  preferences.putString("room", electricity_room.room_name);
  preferences.putString("room_id", electricity_room.room_id);
  preferences.end();
}

void refresh_electricity_room_button() {
  if (electricity_room_button == nullptr) return;
  char label[64];
  snprintf(label, sizeof(label), "%s · 设置",
           electricity_room.room_name.c_str());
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

void send_aircon_state(AirconProfile profile) {
  if (profile == AirconProfile::kMidea) {
    midea_aircon.stateReset();
    midea_aircon.setUseCelsius(true);
    midea_aircon.setMode(midea_mode(aircon_mode));
    midea_aircon.setTemp(aircon_temperature, true);
    midea_aircon.setFan(kMideaACFanAuto);
    midea_aircon.setPower(aircon_power);
    midea_aircon.send();
  } else if (profile == AirconProfile::kCoolix) {
    coolix_aircon.stateReset();
    coolix_aircon.setMode(coolix_mode(aircon_mode));
    coolix_aircon.setTemp(aircon_temperature);
    coolix_aircon.setFan(aircon_mode == AirconMode::kDry
                             ? kCoolixFanAuto0
                             : kCoolixFanAuto);
    coolix_aircon.setPower(aircon_power);
    coolix_aircon.send();
  }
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

void load_cached_electricity() {
  Preferences preferences;
  if (!preferences.begin("electricity", true)) return;
  if (!preferences.getBool("valid", false)) {
    preferences.end();
    return;
  }
  const String cached_room_id = preferences.getString("room_id", "");
  if (cached_room_id != electricity_room.room_id) {
    preferences.end();
    return;
  }
  ElectricityData data{};
  data.balance_yuan = preferences.getFloat("balance", 0);
  data.yesterday_kwh = preferences.getFloat("usage", 0);
  data.arrears_yuan = preferences.getFloat("arrears", 0);
  const String last_read = preferences.getString("last_read", "--");
  const String fetched = preferences.getString("fetched", "--");
  strlcpy(data.last_read, last_read.c_str(), sizeof(data.last_read));
  strlcpy(data.fetched_at, fetched.c_str(), sizeof(data.fetched_at));
  preferences.end();

  char value[32];
  snprintf(value, sizeof(value), "%.2f", data.balance_yuan);
  lv_label_set_text(home_balance_value, value);
  lv_label_set_text(electricity_balance_value, value);
  snprintf(value, sizeof(value), "昨日用量\n%.2f 度", data.yesterday_kwh);
  lv_label_set_text(home_usage_value, value);
  snprintf(value, sizeof(value), "%.2f", data.yesterday_kwh);
  lv_label_set_text(electricity_usage_value, value);
  snprintf(value, sizeof(value), "%.2f", data.arrears_yuan);
  lv_label_set_text(electricity_arrears_value, value);
  snprintf(value, sizeof(value), "%s", data.last_read);
  lv_label_set_text(electricity_meter_label, value);
}

void load_cached_payment_order() {
  Preferences preferences;
  if (!preferences.begin("payment", false)) return;
  const bool discarded_order = preferences.getBool("valid", false);
  // Payment-channel cookies and sessions are intentionally RAM-only. On every
  // boot, discard any unfinished UI order instead of presenting a recovery or
  // verification path that cannot reliably reconstruct the original session.
  preferences.clear();
  preferences.end();

  local_payment_stage = LocalPaymentStage::kNone;
  cached_payment_amount_cents = 0;
  cached_payment_created_at = 0;
  cached_payment_balance_before_yuan = NAN;
  cached_payment_order_id = "";
  cached_payment_qr = "";
  cached_payment_channel_confirmed = false;
  payment_recovery_pending = false;
  render_payment_view();
  Serial.println(discarded_order
                     ? "[payment-restore] discarded persisted order"
                     : "[payment-restore] no persisted order");
}

void apply_electricity_data(const ElectricityData &data) {
  char value[64];
  snprintf(value, sizeof(value), "%.2f", data.balance_yuan);
  lv_label_set_text(home_balance_value, value);
  lv_label_set_text(electricity_balance_value, value);
  snprintf(value, sizeof(value), "昨日用量\n%.2f 度", data.yesterday_kwh);
  lv_label_set_text(home_usage_value, value);
  snprintf(value, sizeof(value), "%.2f", data.yesterday_kwh);
  lv_label_set_text(electricity_usage_value, value);
  snprintf(value, sizeof(value), "%.2f", data.arrears_yuan);
  lv_label_set_text(electricity_arrears_value, value);
  snprintf(value, sizeof(value), "%s", data.last_read);
  lv_label_set_text(electricity_meter_label, value);
  Preferences preferences;
  if (preferences.begin("electricity", false)) {
    preferences.putBool("valid", true);
    preferences.putFloat("balance", data.balance_yuan);
    preferences.putFloat("usage", data.yesterday_kwh);
    preferences.putFloat("arrears", data.arrears_yuan);
    preferences.putString("last_read", data.last_read);
    preferences.putString("fetched", data.fetched_at);
    preferences.putString("room_id", electricity_room.room_id);
    preferences.end();
  }
  electricity_has_live_data = true;
  electricity_last_success_ms = millis();
}

void invalidate_electricity_cache() {
  Preferences preferences;
  if (preferences.begin("electricity", false)) {
    preferences.clear();
    preferences.end();
  }
  electricity_has_live_data = false;
  electricity_last_success_ms = 0;
  electricity_refresh_pending = false;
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
  if (electricity_meter_label != nullptr) {
    lv_label_set_text(electricity_meter_label, "--");
  }
}

void request_electricity_refresh() {
  if (electricity_is_fetching()) return;
  if (electricity_room.room_id.isEmpty()) {
    set_electricity_refresh_text("设置房间");
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    set_electricity_refresh_text("请联网");
    return;
  }
  if (!electricity_can_start_fetch()) {
    set_electricity_refresh_text("稍后刷新");
    return;
  }
  if (!electricity_start_fetch()) {
    set_electricity_refresh_text("重试");
    return;
  }
  set_button_enabled(electricity_refresh_button, false);
  set_electricity_refresh_text("查询中");
  Serial.println("[electricity] fetch started");
}

void poll_electricity() {
  ElectricityResult result{};
  if (electricity_take_result(&result)) {
    set_button_enabled(electricity_refresh_button, true);
    set_electricity_refresh_text(result.success ? "刷新" : "重试");
    if (result.success) {
      apply_electricity_data(result.data);
      Serial.printf("[electricity] balance=%.2f usage=%.2f arrears=%.2f read=%s\n",
                    result.data.balance_yuan, result.data.yesterday_kwh,
                    result.data.arrears_yuan, result.data.last_read);
    } else {
      Serial.printf("[electricity] failed: %s\n", result.error);
    }
  }

  if (electricity_refresh_pending && WiFi.status() == WL_CONNECTED &&
      electricity_can_start_fetch() &&
      !payment_recovery_pending) {
    electricity_refresh_pending = false;
    request_electricity_refresh();
  } else if (electricity_has_live_data && WiFi.status() == WL_CONNECTED &&
             electricity_can_start_fetch() &&
             millis() - electricity_last_success_ms >=
                 kElectricityRefreshIntervalMs) {
    request_electricity_refresh();
  }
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

void hide_payment_keyboard() {
  if (payment_keyboard != nullptr) {
    lv_obj_add_flag(payment_keyboard, LV_OBJ_FLAG_HIDDEN);
  }
  if (payment_amount_input != nullptr) {
    lv_obj_clear_state(payment_amount_input, LV_STATE_FOCUSED);
  }
}

void show_payment_keyboard() {
  hide_keyboard();
  if (payment_keyboard == nullptr) {
    payment_keyboard = lv_keyboard_create(lv_layer_top());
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
}

uint32_t payment_amount_cents() {
  if (payment_amount_input == nullptr) return 0;
  const char *text = lv_textarea_get_text(payment_amount_input);
  if (text == nullptr || *text == '\0') return 0;
  char *end = nullptr;
  const double value = strtod(text, &end);
  if (end == text || *end != '\0' || !isfinite(value) || value < 0.01 ||
      value > 100000.0) {
    return 0;
  }
  return static_cast<uint32_t>(llround(value * 100.0));
}

const char *payment_method_name(ElectricityPaymentMethod method) {
  return method == ElectricityPaymentMethod::kWechat ? "微信" : "支付宝";
}

bool payment_order_is_active() {
  return local_payment_stage == LocalPaymentStage::kRequesting ||
         local_payment_stage == LocalPaymentStage::kWaiting ||
         local_payment_stage == LocalPaymentStage::kChannelPaid ||
         local_payment_stage == LocalPaymentStage::kWarning ||
         local_payment_stage == LocalPaymentStage::kRecovering;
}

void set_button_text(lv_obj_t *button, const char *text) {
  if (button == nullptr || lv_obj_get_child_cnt(button) == 0) return;
  lv_obj_t *label = lv_obj_get_child(button, 0);
  if (label != nullptr) lv_label_set_text(label, text);
}

uint32_t payment_qr_remaining_seconds() {
  if (cached_payment_created_at == 0) return 0;
  const time_t now = time(nullptr);
  if (now <= 1700000000) return kPaymentQrLifetimeSeconds;
  const uint64_t elapsed = static_cast<uint64_t>(now) -
                           cached_payment_created_at;
  return elapsed >= kPaymentQrLifetimeSeconds
             ? 0
             : static_cast<uint32_t>(kPaymentQrLifetimeSeconds - elapsed);
}

void persist_payment_order() {
  Preferences preferences;
  if (!preferences.begin("payment", false)) return;
  preferences.putBool("valid", local_payment_stage != LocalPaymentStage::kNone);
  preferences.putUChar("schema", 4);
  preferences.putUChar("stage", static_cast<uint8_t>(local_payment_stage));
  preferences.putUChar("method", static_cast<uint8_t>(cached_payment_method));
  preferences.putUInt("amount", cached_payment_amount_cents);
  preferences.putULong64("created", cached_payment_created_at);
  preferences.putFloat("balance", cached_payment_balance_before_yuan);
  preferences.putString("order", cached_payment_order_id);
  preferences.putBool("channel_paid", cached_payment_channel_confirmed);
  preferences.end();
}

void clear_persisted_payment_order() {
  Preferences preferences;
  if (!preferences.begin("payment", false)) return;
  preferences.clear();
  preferences.end();
}

void render_payment_view() {
  if (payment_form_view == nullptr || payment_order_view == nullptr) return;
  const bool show_order = local_payment_stage != LocalPaymentStage::kNone;
  if (show_order) {
    lv_obj_add_flag(payment_form_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(payment_order_view, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_clear_flag(payment_form_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(payment_order_view, LV_OBJ_FLAG_HIDDEN);
    return;
  }

  const ElectricityPaymentMethod display_method =
      local_payment_stage == LocalPaymentStage::kRequesting
          ? pending_payment_method
          : cached_payment_method;
  const uint32_t display_amount =
      local_payment_stage == LocalPaymentStage::kRequesting
          ? pending_payment_amount_cents
          : cached_payment_amount_cents;
  const char *title_suffix =
      local_payment_stage == LocalPaymentStage::kCredited
          ? " · 已到账"
          : (local_payment_stage == LocalPaymentStage::kChannelPaid
                 ? " · 已支付"
                 : "");
  char title[80];
  snprintf(title, sizeof(title), "%s支付  ¥%.2f%s",
           payment_method_name(display_method), display_amount / 100.0f,
           title_suffix);
  lv_label_set_text(payment_order_title, title);
  const char *state = "等待扫码付款";
  const char *steps =
      "#4ADE80 ● 订单创建#  #4ADE80 ─#  "
      "#7DD3FC ○ 支付确认#  #CBD5E1 ─#  "
      "#94A3B8 ○ 电费到账#";
  const char *hint = "关闭二维码不会停止后台查询";
  uint32_t state_color = kThemeInfo;
  switch (local_payment_stage) {
    case LocalPaymentStage::kRequesting:
      state = "正在创建订单与支付二维码…";
      steps =
          "#7DD3FC ● 订单创建#  #CBD5E1 ─#  "
          "#94A3B8 ○ 支付确认#  #CBD5E1 ─#  "
          "#94A3B8 ○ 电费到账#";
      hint = "请稍候，不要重复点击";
      break;
    case LocalPaymentStage::kWaiting:
      state = "等待扫码付款";
      break;
    case LocalPaymentStage::kChannelPaid:
      state = "支付成功，等待电费入账";
      steps =
          "#4ADE80 ● 订单创建#  #4ADE80 ─#  "
          "#4ADE80 ● 支付确认#  #FBBF24 ─#  "
          "#FBBF24 ○ 电费到账#";
      hint = "请勿重复支付，学校入账可能稍有延迟";
      state_color = kThemeWarning;
      break;
    case LocalPaymentStage::kCredited:
      state = "缴费成功，电费已到账";
      steps =
          "#4ADE80 ● 订单创建#  #4ADE80 ─#  "
          "#4ADE80 ● 支付确认#  #4ADE80 ─#  "
          "#4ADE80 ● 电费到账#";
      hint = "电费数据已自动刷新";
      state_color = kThemeSuccess;
      break;
    case LocalPaymentStage::kExpired:
      state = "订单或二维码已过期";
      steps =
          "#4ADE80 ● 订单创建#  #CBD5E1 ─#  "
          "#94A3B8 ○ 支付确认#  #CBD5E1 ─#  "
          "#94A3B8 ○ 电费到账#";
      hint = "可以新建缴费订单";
      state_color = kThemeTextSubtle;
      break;
    case LocalPaymentStage::kWarning:
      state = "状态查询暂时失败，正在重试";
      steps = cached_payment_channel_confirmed
                  ? "#4ADE80 ● 订单创建#  #4ADE80 ─#  "
                    "#4ADE80 ● 支付确认#  #FBBF24 ─#  "
                    "#FBBF24 ○ 电费到账#"
                  : "#4ADE80 ● 订单创建#  #FBBF24 ─#  "
                    "#FBBF24 ○ 支付确认#  #CBD5E1 ─#  "
                    "#94A3B8 ○ 电费到账#";
      hint = cached_payment_channel_confirmed
                 ? "已支付；学校查询失败，正在退避重试"
                 : "支付查询失败，正在退避重试";
      state_color = kThemeWarning;
      break;
    case LocalPaymentStage::kRecovering:
      state = "已支付，正在恢复到账确认";
      steps =
          "#4ADE80 ● 订单创建#  #4ADE80 ─#  "
          "#4ADE80 ● 支付确认#  #7DD3FC ─#  "
          "#7DD3FC ○ 电费到账#";
      hint = "仅查询学校订单，不会重新请求支付渠道";
      state_color = kThemeInfo;
      break;
    case LocalPaymentStage::kConfirmationPaused:
      state = "已支付，自动到账确认已暂停";
      steps =
          "#4ADE80 ● 订单创建#  #4ADE80 ─#  "
          "#4ADE80 ● 支付确认#  #94A3B8 ─#  "
          "#94A3B8 ○ 电费到账#";
      hint = "可手动确认到账，或稍后新建缴费";
      state_color = kThemeTextSubtle;
      break;
    case LocalPaymentStage::kInterrupted:
      state = electricity_is_payment_running()
                  ? "正在核验这笔中断订单…"
                  : "支付会话已中断，支付尚未确认";
      steps =
          "#4ADE80 ● 订单创建#  #CBD5E1 ─#  "
          "#94A3B8 ○ 支付确认#  #CBD5E1 ─#  "
          "#94A3B8 ○ 电费到账#";
      hint = electricity_is_payment_running()
                 ? "仅核对这一订单号；查不到不会标记为已支付"
                 : "固件更新丢失了渠道会话，可主动核验一次";
      state_color = electricity_is_payment_running() ? kThemeInfo
                                                     : kThemeTextSubtle;
      break;
    case LocalPaymentStage::kNone:
      break;
  }
  lv_label_set_text(payment_order_state, state);
  lv_obj_set_style_text_color(payment_order_state, color(state_color),
                              LV_PART_MAIN);
  lv_label_set_text(payment_order_steps, steps);
  lv_label_set_text(payment_order_hint, hint);
  const bool confirmation_paused =
      local_payment_stage == LocalPaymentStage::kConfirmationPaused ||
      (local_payment_stage == LocalPaymentStage::kWarning &&
       cached_payment_channel_confirmed &&
       !electricity_is_payment_running());
  const bool interrupted = local_payment_stage == LocalPaymentStage::kInterrupted;
  set_button_text(payment_view_qr_button,
                  interrupted
                      ? (electricity_is_payment_running() ? "正在核验…"
                                                          : "核验这笔订单")
                      : (confirmation_paused ? "手动确认到账" : "查看二维码"));
  set_button_text(payment_new_order_button, "新建缴费");
  set_button_enabled(payment_view_qr_button,
                     (interrupted && !electricity_is_payment_running()) ||
                         confirmation_paused ||
                         (!cached_payment_qr.isEmpty() &&
                          local_payment_stage == LocalPaymentStage::kWaiting));
  set_button_enabled(payment_new_order_button,
                     local_payment_stage != LocalPaymentStage::kRequesting);
  lv_obj_invalidate(payment_order_view);
}

void restore_payment_stage_after_warning() {
  local_payment_stage = cached_payment_channel_confirmed
                            ? LocalPaymentStage::kChannelPaid
                            : LocalPaymentStage::kWaiting;
}

void close_payment_qr_overlay() {
  if (payment_qr_overlay != nullptr) {
    lv_obj_add_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);
  }
}

void show_payment_qr_overlay() {
  if (cached_payment_qr.isEmpty() || payment_qr_overlay == nullptr ||
      payment_qr_object == nullptr) {
    return;
  }
  const bool wechat =
      cached_payment_method == ElectricityPaymentMethod::kWechat;
  char title[64];
  snprintf(title, sizeof(title), "%s支付  ¥%.2f",
           wechat ? "微信" : "支付宝",
           cached_payment_amount_cents / 100.0f);
  lv_label_set_text(payment_qr_title, title);
  if (local_payment_stage == LocalPaymentStage::kChannelPaid ||
      local_payment_stage == LocalPaymentStage::kCredited ||
      local_payment_stage == LocalPaymentStage::kExpired) {
    lv_obj_add_flag(payment_qr_object, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(payment_qr_result, LV_OBJ_FLAG_HIDDEN);
    if (local_payment_stage == LocalPaymentStage::kChannelPaid) {
      lv_label_set_text(payment_qr_title, "支付成功");
      lv_label_set_text(payment_qr_result,
                        "支付渠道已确认收款\n\n正在等待电费系统入账\n请勿重复支付");
      lv_label_set_text(payment_qr_hint, "关闭后仍会在后台继续确认");
    } else if (local_payment_stage == LocalPaymentStage::kCredited) {
      lv_label_set_text(payment_qr_title, "缴费已到账");
      char result[96];
      snprintf(result, sizeof(result),
               "本次缴费  ¥%.2f\n\n学校电费记录已确认\n正在刷新余额",
               cached_payment_amount_cents / 100.0f);
      lv_label_set_text(payment_qr_result, result);
      lv_label_set_text(payment_qr_hint, "点击卡片外部完成");
    } else {
      lv_label_set_text(payment_qr_title, "订单已过期");
      lv_label_set_text(payment_qr_result,
                        "当前二维码已失效\n\n请关闭后新建缴费订单");
      lv_label_set_text(payment_qr_hint, "点击卡片外部关闭");
    }
    lv_obj_clear_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(payment_qr_overlay);
    return;
  }
  lv_obj_clear_flag(payment_qr_object, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(payment_qr_result, LV_OBJ_FLAG_HIDDEN);
  const uint32_t remaining = payment_qr_remaining_seconds();
  char hint[96];
  snprintf(hint, sizeof(hint),
           "请使用手机扫码支付\n剩余 %02lu:%02lu · 点击卡片外可关闭",
           static_cast<unsigned long>(remaining / 60),
           static_cast<unsigned long>(remaining % 60));
  lv_label_set_text(payment_qr_hint, hint);
  if (lv_qrcode_update(payment_qr_object, cached_payment_qr.c_str(),
                       cached_payment_qr.length()) != LV_RES_OK) {
    set_payment_status("二维码生成失败，请稍后重试", 0xDC2626);
    return;
  }
  lv_obj_clear_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(payment_qr_overlay);
}

void set_payment_busy(bool busy) {
  set_button_enabled(wechat_pay_button, !busy);
  set_button_enabled(alipay_pay_button, !busy);
}

void request_payment(ElectricityPaymentMethod method) {
  hide_payment_keyboard();
  const uint32_t cents = payment_amount_cents();
  if (cents < 1) {
    set_payment_status("缴费金额不能少于 0.01 元", 0xDC2626);
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    set_payment_status("请先连接 WiFi 后再申请支付二维码", 0xDC2626);
    return;
  }
  electricity_cancel_payment_monitor();
  payment_recovery_pending = false;
  pending_payment_method = method;
  pending_payment_amount_cents = cents;
  if (!electricity_start_payment(method, cents)) {
    set_payment_status("无法启动支付请求，请稍后重试", 0xDC2626);
    return;
  }
  local_payment_stage = LocalPaymentStage::kRequesting;
  render_payment_view();
  set_payment_busy(true);
  set_payment_status("正在向学校与安心付申请二维码…", 0x0369A1);
  Serial.printf("[payment] requesting %s QR for %lu cents\n",
                method == ElectricityPaymentMethod::kWechat ? "WeChat"
                                                             : "Alipay",
                static_cast<unsigned long>(cents));
}

void poll_payment() {
  if (payment_cancel_pending && !electricity_is_payment_running()) {
    payment_cancel_pending = false;
    set_payment_busy(false);
    set_payment_status("旧订单监控已停止，可以发起新的缴费", 0x64748B);
  }

  ElectricityPaymentResult result{};
  if (electricity_take_payment_result(&result)) {
    set_payment_busy(false);
    if (!result.success) {
      payment_recovery_pending = false;
      if (payment_stage_before_new_request == LocalPaymentStage::kCredited) {
        local_payment_stage = LocalPaymentStage::kCredited;
      } else if (cached_payment_channel_confirmed &&
                 cached_payment_amount_cents >= 1 &&
                 !cached_payment_order_id.isEmpty()) {
        local_payment_stage = LocalPaymentStage::kConfirmationPaused;
      } else if (cached_payment_amount_cents >= 1 &&
                 cached_payment_created_at > 0) {
        local_payment_stage = LocalPaymentStage::kExpired;
      } else {
        local_payment_stage = LocalPaymentStage::kNone;
      }
      persist_payment_order();
      render_payment_view();
      String status = "申请二维码失败 · ";
      status += result.error;
      set_payment_status(status.c_str(), 0xDC2626);
      Serial.printf("[payment] failed: %s\n", result.error);
    } else {
      cached_payment_method = result.method;
      cached_payment_amount_cents = result.amount_cents;
      cached_payment_created_at = result.created_at;
      cached_payment_balance_before_yuan = result.balance_before_yuan;
      cached_payment_order_id = result.order_id;
      cached_payment_qr = result.qr_text;
      cached_payment_channel_confirmed = false;
      payment_recovery_pending = false;
      payment_stage_before_new_request = LocalPaymentStage::kNone;
      local_payment_stage = LocalPaymentStage::kWaiting;
      persist_payment_order();
      render_payment_view();
      show_payment_qr_overlay();
      Serial.printf("[payment] order=%s QR length=%u\n",
                    cached_payment_order_id.c_str(),
                    static_cast<unsigned>(cached_payment_qr.length()));
    }
  }

  ElectricityPaymentStatus payment_status{};
  if (electricity_take_payment_status(&payment_status)) {
    if (payment_status.amount_cents != cached_payment_amount_cents ||
        payment_status.method != cached_payment_method ||
        payment_status.created_at != cached_payment_created_at ||
        (!cached_payment_order_id.isEmpty() &&
         strcmp(payment_status.order_id,
                cached_payment_order_id.c_str()) != 0)) {
      Serial.printf("[payment] ignored stale status order=%s created=%llu\n",
                    payment_status.order_id,
                    static_cast<unsigned long long>(payment_status.created_at));
      return;
    }
    const bool overlay_was_visible = payment_qr_overlay != nullptr &&
        !lv_obj_has_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN);
    if (payment_status.state == ElectricityPaymentState::kWaitingForPayment) {
      if (local_payment_stage == LocalPaymentStage::kWarning) {
        restore_payment_stage_after_warning();
      } else {
        local_payment_stage = LocalPaymentStage::kWaiting;
      }
    } else if (payment_status.state ==
               ElectricityPaymentState::kChannelPaid) {
      local_payment_stage = LocalPaymentStage::kChannelPaid;
      cached_payment_channel_confirmed = true;
      close_payment_qr_overlay();
    } else if (payment_status.state == ElectricityPaymentState::kCredited) {
      local_payment_stage = LocalPaymentStage::kCredited;
      cached_payment_channel_confirmed = true;
      close_payment_qr_overlay();
      // Restore an unfinished payment first. Both tasks log in to the same
      // school API; starting them together triggers its HTTP 429 limiter.
      if (!payment_recovery_pending) electricity_refresh_pending = true;
    } else if (payment_status.state == ElectricityPaymentState::kExpired) {
      local_payment_stage = LocalPaymentStage::kExpired;
    } else if (payment_status.state ==
               ElectricityPaymentState::kConfirmationPaused) {
      local_payment_stage = LocalPaymentStage::kConfirmationPaused;
      cached_payment_channel_confirmed = true;
    } else if (payment_status.state ==
               ElectricityPaymentState::kVerificationPaused) {
      local_payment_stage = LocalPaymentStage::kInterrupted;
      cached_payment_channel_confirmed = false;
    } else {
      local_payment_stage = LocalPaymentStage::kWarning;
    }
    persist_payment_order();
    render_payment_view();
    if (overlay_was_visible &&
        payment_status.state != ElectricityPaymentState::kChannelPaid &&
        payment_status.state != ElectricityPaymentState::kCredited) {
      show_payment_qr_overlay();
    }
    Serial.printf("[payment] status=%u message=%s\n",
                  static_cast<unsigned>(payment_status.state),
                  payment_status.message);
  }

  if (payment_recovery_pending && WiFi.status() == WL_CONNECTED &&
      !electricity_is_payment_running()) {
    payment_recovery_pending = false;
    if (!electricity_start_payment_recovery(
            cached_payment_method, cached_payment_amount_cents,
            cached_payment_created_at, cached_payment_order_id.c_str(),
            cached_payment_balance_before_yuan)) {
      payment_recovery_pending = true;
    }
  }

  if (millis() - payment_last_ui_tick_ms >= 1000) {
    payment_last_ui_tick_ms = millis();
    if (payment_qr_overlay != nullptr &&
        !lv_obj_has_flag(payment_qr_overlay, LV_OBJ_FLAG_HIDDEN) &&
        local_payment_stage == LocalPaymentStage::kWaiting) {
      show_payment_qr_overlay();
    }
    if (local_payment_stage == LocalPaymentStage::kConfirmationPaused &&
        !electricity_is_payment_running()) {
      render_payment_view();
    }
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
  const bool connected = WiFi.status() == WL_CONNECTED;
  for (lv_obj_t *chip : chips) {
    if (connected) {
      style_chip(chip, "WiFi 在线", kThemeSuccess, 0x14532D);
    } else if (connection_state == ConnectionState::kConnecting) {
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

void set_wifi_busy(bool busy) {
  set_button_enabled(scan_button, !busy && !scan_running);
  set_button_enabled(connect_button, !busy);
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
}

void save_wifi_credentials() {
  Preferences preferences;
  if (!preferences.begin("wifi_config", false)) {
    Serial.println("[wifi] failed to open NVS namespace");
    return;
  }
  preferences.putString("ssid", pending_ssid);
  preferences.putString("password", pending_password);
  preferences.end();
  saved_ssid = pending_ssid;
  saved_password = pending_password;
  Serial.println("[wifi] credentials stored in NVS");
}

void load_wifi_credentials() {
  Preferences preferences;
  if (!preferences.begin("wifi_config", true)) {
    return;
  }
  saved_ssid = preferences.getString("ssid", "");
  saved_password = preferences.getString("password", "");
  preferences.end();
}

void start_connection(const String &ssid, const String &password,
                      bool save_credentials) {
  if (ssid.isEmpty()) {
    set_wifi_status("请选择一个 WiFi 网络", 0x991B1B, 0xFEE2E2);
    return;
  }

  hide_keyboard();
  pending_ssid = ssid;
  pending_password = password;
  save_pending_credentials = save_credentials;
  connection_state = ConnectionState::kConnecting;
  connection_started_at = millis();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.disconnect(false, false);
  WiFi.begin(pending_ssid.c_str(), pending_password.c_str());

  refresh_wifi_indicators();
  set_wifi_status("正在连接  " + pending_ssid, 0x075985, 0xE0F2FE);
  set_wifi_busy(true);
  Serial.printf("[wifi] connecting to '%s'\n", pending_ssid.c_str());
}

void connect_selected_network() {
  if (scanned_count == 0) {
    set_wifi_status("请先扫描并选择 WiFi", 0x991B1B, 0xFEE2E2);
    return;
  }

  uint16_t selected = lv_dropdown_get_selected(network_dropdown);
  if (selected >= scanned_count) {
    selected = 0;
  }
  start_connection(scanned_ssids[selected], lv_textarea_get_text(password_input),
                   true);
}

void start_scan() {
  if (scan_running) {
    return;
  }

  hide_keyboard();
  WiFi.mode(WIFI_STA);
  WiFi.scanDelete();
  const int result = WiFi.scanNetworks(true, true);
  if (result == WIFI_SCAN_FAILED) {
    set_wifi_status("扫描启动失败，请重试", 0x991B1B, 0xFEE2E2);
    return;
  }

  scan_running = true;
  scan_started_at = millis();
  set_button_enabled(scan_button, false);
  set_wifi_status("正在扫描附近 WiFi…", 0x075985, 0xE0F2FE);
  Serial.println("[wifi] asynchronous scan started");
}

void finish_scan(int network_count) {
  scan_running = false;
  scanned_count = 0;
  String options;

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
    const int saved_index = find_scanned_ssid(saved_ssid);
    if (saved_index >= 0) {
      lv_dropdown_set_selected(network_dropdown, saved_index);
    }
    set_wifi_status("扫描完成，请选择网络并输入密码", 0x334155, 0xE8ECF1);
  }

  WiFi.scanDelete();
  set_button_enabled(scan_button, true);
  set_button_enabled(connect_button, true);
  Serial.printf("[wifi] scan complete: %u unique networks\n", scanned_count);
}

void poll_wifi() {
  if (scan_running) {
    const int result = WiFi.scanComplete();
    if (result >= 0) {
      finish_scan(result);
    } else if (result == WIFI_SCAN_FAILED ||
               millis() - scan_started_at > 20000) {
      scan_running = false;
      WiFi.scanDelete();
      set_button_enabled(scan_button, true);
      set_wifi_status("扫描超时，请重试", 0x991B1B, 0xFEE2E2);
    }
  }

  if (connection_state == ConnectionState::kConnecting) {
    if (WiFi.status() == WL_CONNECTED) {
      connection_state = ConnectionState::kConnected;
      if (save_pending_credentials) {
        save_wifi_credentials();
      }
      save_pending_credentials = false;
      set_wifi_status("连接成功  IP: " + WiFi.localIP().toString(), 0x166534,
                      0xDCFCE7);
      set_wifi_busy(false);
      Serial.printf("[wifi] connected, IP=%s RSSI=%d dBm\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
      electricity_refresh_pending = true;
    } else if (millis() - connection_started_at >= kConnectTimeoutMs) {
      connection_state = ConnectionState::kFailed;
      save_pending_credentials = false;
      WiFi.disconnect(false, false);
      set_wifi_status("连接失败，请检查密码后重试", 0x991B1B, 0xFEE2E2);
      set_wifi_busy(false);
      Serial.println("[wifi] connection timed out");
    }
  }

  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifi_was_connected) {
    wifi_was_connected = connected;
    refresh_wifi_indicators();
  }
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
    if (!electricity_has_live_data && WiFi.status() == WL_CONNECTED &&
        !electricity_is_fetching()) {
      electricity_refresh_pending = true;
    }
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
  aircon_power = true;
  aircon_mode = AirconMode::kCool;
  aircon_temperature = 26;
  send_aircon_state(aircon_pairing_profile);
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
  aircon_profile = aircon_pairing_profile;
  aircon_power = true;
  aircon_mode = AirconMode::kCool;
  aircon_temperature = 26;
  save_aircon_settings();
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
  send_aircon_state(aircon_profile);
  save_aircon_settings();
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
  send_aircon_state(aircon_profile);
  save_aircon_settings();
  render_aircon_view();
}

void aircon_temperature_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED ||
      aircon_profile == AirconProfile::kNone) {
    return;
  }
  const int8_t delta = static_cast<int8_t>(reinterpret_cast<intptr_t>(
      lv_event_get_user_data(event)));
  aircon_temperature = static_cast<uint8_t>(
      constrain(static_cast<int>(aircon_temperature) + delta, 17, 30));
  send_aircon_state(aircon_profile);
  save_aircon_settings();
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

String location_options(const ElectricityLocationItem *items, uint16_t count) {
  String options;
  size_t length = 0;
  for (uint16_t i = 0; i < count; ++i) {
    length += strlen(items[i].label) + (i == 0 ? 0 : 1);
  }
  options.reserve(length + 1);
  for (uint16_t i = 0; i < count; ++i) {
    if (i != 0) options += '\n';
    options += items[i].label;
  }
  return options;
}

uint16_t find_location_item(const ElectricityLocationItem *items,
                            uint16_t count, const String &id,
                            const String &label) {
  for (uint16_t i = 0; i < count; ++i) {
    if ((!id.isEmpty() && id == items[i].id) ||
        (!label.isEmpty() && label == items[i].label)) {
      return i;
    }
  }
  return 0;
}

void set_location_dropdown(lv_obj_t *dropdown,
                           const ElectricityLocationItem *items,
                           uint16_t count, uint16_t selected) {
  if (dropdown == nullptr) return;
  if (count == 0) {
    lv_dropdown_set_options(dropdown, "暂无选项");
    lv_obj_add_state(dropdown, LV_STATE_DISABLED);
    return;
  }
  const String options = location_options(items, count);
  lv_dropdown_set_options(dropdown, options.c_str());
  lv_dropdown_set_selected(dropdown, selected < count ? selected : count - 1);
  lv_obj_clear_state(dropdown, LV_STATE_DISABLED);
}

void lock_room_dropdowns(bool locked) {
  lv_obj_t *dropdowns[] = {room_area_dropdown, room_building_dropdown,
                           room_floor_dropdown, room_number_dropdown};
  for (lv_obj_t *dropdown : dropdowns) {
    if (dropdown == nullptr) continue;
    if (locked) {
      lv_obj_add_state(dropdown, LV_STATE_DISABLED);
    } else {
      lv_obj_clear_state(dropdown, LV_STATE_DISABLED);
    }
  }
}

bool start_room_location_query(ElectricityLocationLevel level,
                               const char *parent_id = nullptr,
                               int16_t floor = 0) {
  if (WiFi.status() != WL_CONNECTED) {
    set_room_status("请先在网络设置中连接 WiFi", kThemeWarning);
    set_room_save_enabled(false);
    return false;
  }
  if (!electricity_start_location_query(level, parent_id, floor)) {
    set_room_status(electricity_is_payment_running()
                        ? "缴费任务进行中，暂不能更换房间"
                        : "平台正忙，请稍后重试",
                    kThemeWarning);
    set_room_save_enabled(false);
    return false;
  }
  lock_room_dropdowns(true);
  set_room_status("正在读取水电平台选项…", kThemeInfo);
  set_room_save_enabled(false);
  return true;
}

void build_floor_options(uint16_t building_index) {
  room_floor_count = 0;
  if (building_index >= room_building_count) return;
  int16_t floor = room_building_items[building_index].floor_begin;
  const int16_t count = room_building_items[building_index].floor_count;
  String options;
  for (int16_t i = 0; i < count && room_floor_count < 32; ++i) {
    if (floor == 0) floor = 1;
    room_floor_values[room_floor_count++] = floor;
    if (!options.isEmpty()) options += '\n';
    options += String(floor);
    ++floor;
  }
  if (room_floor_count == 0) {
    lv_dropdown_set_options(room_floor_dropdown, "暂无楼层");
    lv_obj_add_state(room_floor_dropdown, LV_STATE_DISABLED);
    return;
  }
  lv_dropdown_set_options(room_floor_dropdown, options.c_str());
  uint8_t selected = 0;
  for (uint8_t i = 0; i < room_floor_count; ++i) {
    if (room_floor_values[i] == pending_room.floor) {
      selected = i;
      break;
    }
  }
  pending_room.floor = room_floor_values[selected];
  lv_dropdown_set_selected(room_floor_dropdown, selected);
  lv_obj_clear_state(room_floor_dropdown, LV_STATE_DISABLED);
}

void request_rooms_for_selected_floor() {
  if (pending_room.building_id.isEmpty() || room_floor_count == 0) return;
  room_number_count = 0;
  lv_dropdown_set_options(room_number_dropdown, "正在读取房间…");
  lv_obj_add_state(room_number_dropdown, LV_STATE_DISABLED);
  start_room_location_query(ElectricityLocationLevel::kRooms,
                            pending_room.building_id.c_str(),
                            pending_room.floor);
}

void room_area_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED ||
      room_area_count == 0) {
    return;
  }
  const uint16_t index = lv_dropdown_get_selected(room_area_dropdown);
  if (index >= room_area_count) return;
  pending_room.area_id = room_area_items[index].id;
  pending_room.area_name = room_area_items[index].label;
  pending_room.building_id = "";
  pending_room.building_name = "";
  pending_room.room_id = "";
  pending_room.room_name = "";
  lv_dropdown_set_options(room_building_dropdown, "正在读取建筑…");
  lv_obj_add_state(room_building_dropdown, LV_STATE_DISABLED);
  lv_dropdown_set_options(room_floor_dropdown, "请先选择建筑");
  lv_obj_add_state(room_floor_dropdown, LV_STATE_DISABLED);
  lv_dropdown_set_options(room_number_dropdown, "请先选择楼层");
  lv_obj_add_state(room_number_dropdown, LV_STATE_DISABLED);
  start_room_location_query(ElectricityLocationLevel::kBuildings,
                            pending_room.area_id.c_str());
}

void room_building_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED ||
      room_building_count == 0) {
    return;
  }
  const uint16_t index = lv_dropdown_get_selected(room_building_dropdown);
  if (index >= room_building_count) return;
  pending_room.building_id = room_building_items[index].id;
  pending_room.building_name = room_building_items[index].label;
  pending_room.room_id = "";
  pending_room.room_name = "";
  build_floor_options(index);
  request_rooms_for_selected_floor();
}

void room_floor_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED ||
      room_floor_count == 0) {
    return;
  }
  const uint16_t index = lv_dropdown_get_selected(room_floor_dropdown);
  if (index >= room_floor_count) return;
  pending_room.floor = room_floor_values[index];
  pending_room.room_id = "";
  pending_room.room_name = "";
  request_rooms_for_selected_floor();
}

void room_number_changed_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED ||
      room_number_count == 0) {
    return;
  }
  const uint16_t index = lv_dropdown_get_selected(room_number_dropdown);
  if (index >= room_number_count) return;
  pending_room.room_id = room_number_items[index].id;
  pending_room.room_name = room_number_items[index].label;
  set_room_status("选项已就绪，点击保存并查询", kThemeSuccess);
  set_room_save_enabled(true);
}

void show_electricity_room_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  pending_room = electricity_room;
  room_area_count = 0;
  room_building_count = 0;
  room_number_count = 0;
  room_floor_count = 0;
  lv_dropdown_set_options(room_area_dropdown, pending_room.area_name.c_str());
  lv_dropdown_set_options(room_building_dropdown,
                          pending_room.building_name.c_str());
  lv_dropdown_set_options(room_floor_dropdown,
                          String(pending_room.floor).c_str());
  lv_dropdown_set_options(room_number_dropdown,
                          pending_room.room_name.c_str());
  load_screen(electricity_room_screen);
  start_room_location_query(ElectricityLocationLevel::kAreas);
}

void save_electricity_room_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  if (pending_room.room_id.isEmpty()) {
    set_room_status("请完整选择区域、建筑、楼层和房间", kThemeWarning);
    return;
  }
  if (payment_order_is_active() || electricity_is_payment_running()) {
    set_room_status("当前缴费订单未结束，不能切换房间", kThemeWarning);
    return;
  }
  if (!electricity_set_room_id(pending_room.room_id.c_str())) {
    set_room_status("查询任务尚未结束，请稍后再保存", kThemeWarning);
    return;
  }
  electricity_room = pending_room;
  save_electricity_room_settings();
  refresh_electricity_room_button();
  invalidate_electricity_cache();
  if (WiFi.status() == WL_CONNECTED) electricity_refresh_pending = true;
  load_screen(electricity_screen);
}

void replace_location_items(ElectricityLocationItem **destination,
                            uint16_t *destination_count,
                            ElectricityLocationResult *result) {
  if (*destination != nullptr) heap_caps_free(*destination);
  *destination = result->items;
  *destination_count = result->count;
  result->items = nullptr;
  result->count = 0;
}

void poll_room_location() {
  ElectricityLocationResult *result = nullptr;
  if (!electricity_take_location_result(&result) || result == nullptr) return;
  if (!result->success) {
    lock_room_dropdowns(false);
    set_room_status("平台选项读取失败，请返回后重试", kThemeDanger);
    set_room_save_enabled(false);
    electricity_release_location_result(result);
    return;
  }

  if (result->level == ElectricityLocationLevel::kAreas) {
    replace_location_items(&room_area_items, &room_area_count, result);
    const uint16_t selected = find_location_item(
        room_area_items, room_area_count, pending_room.area_id,
        pending_room.area_name);
    set_location_dropdown(room_area_dropdown, room_area_items, room_area_count,
                          selected);
    pending_room.area_id = room_area_items[selected].id;
    pending_room.area_name = room_area_items[selected].label;
    lv_dropdown_set_options(room_building_dropdown, "正在读取建筑…");
    lv_obj_add_state(room_building_dropdown, LV_STATE_DISABLED);
    electricity_release_location_result(result);
    start_room_location_query(ElectricityLocationLevel::kBuildings,
                              pending_room.area_id.c_str());
    return;
  }

  if (result->level == ElectricityLocationLevel::kBuildings) {
    replace_location_items(&room_building_items, &room_building_count, result);
    const uint16_t selected = find_location_item(
        room_building_items, room_building_count, pending_room.building_id,
        pending_room.building_name);
    set_location_dropdown(room_building_dropdown, room_building_items,
                          room_building_count, selected);
    pending_room.building_id = room_building_items[selected].id;
    pending_room.building_name = room_building_items[selected].label;
    build_floor_options(selected);
    electricity_release_location_result(result);
    request_rooms_for_selected_floor();
    return;
  }

  replace_location_items(&room_number_items, &room_number_count, result);
  const uint16_t selected = find_location_item(
      room_number_items, room_number_count, pending_room.room_id,
      pending_room.room_name);
  set_location_dropdown(room_number_dropdown, room_number_items,
                        room_number_count, selected);
  pending_room.room_id = room_number_items[selected].id;
  pending_room.room_name = room_number_items[selected].label;
  electricity_release_location_result(result);
  lock_room_dropdowns(false);
  set_room_status("选项已就绪，点击保存并查询", kThemeSuccess);
  set_room_save_enabled(true);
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
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_CLICKED || code == LV_EVENT_FOCUSED) {
    show_payment_keyboard();
  }
}

void payment_keyboard_event(lv_event_t *event) {
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
    hide_payment_keyboard();
  }
}

void payment_method_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  const auto method = static_cast<ElectricityPaymentMethod>(
      reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  request_payment(method);
}

void start_new_payment_form() {
  const bool was_running = electricity_is_payment_running();
  payment_stage_before_new_request = local_payment_stage;
  electricity_cancel_payment_monitor();
  payment_recovery_pending = false;
  payment_cancel_pending = was_running;
  local_payment_stage = LocalPaymentStage::kNone;
  if (payment_amount_input != nullptr) lv_textarea_set_text(payment_amount_input, "");
  render_payment_view();
  set_payment_busy(was_running);
  set_payment_status(was_running
                         ? "正在停止旧订单监控，请稍候…"
                         : "输入金额后选择支付方式；未完成订单将继续缴费",
                     0x64748B);
}

void payment_view_qr_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  if (local_payment_stage == LocalPaymentStage::kInterrupted) {
    if (WiFi.status() != WL_CONNECTED) {
      set_electricity_refresh_text("请联网");
      return;
    }
    if (!electricity_start_interrupted_payment_verification(
            cached_payment_method, cached_payment_amount_cents,
            cached_payment_created_at, cached_payment_order_id.c_str(),
            cached_payment_balance_before_yuan)) {
      set_electricity_refresh_text("稍后刷新");
    }
    render_payment_view();
    return;
  }
  if (local_payment_stage == LocalPaymentStage::kConfirmationPaused ||
      (local_payment_stage == LocalPaymentStage::kWarning &&
       cached_payment_channel_confirmed &&
       !electricity_is_payment_running())) {
    if (WiFi.status() != WL_CONNECTED) {
      set_electricity_refresh_text("请联网");
      return;
    }
    local_payment_stage = LocalPaymentStage::kRecovering;
    render_payment_view();
    if (!electricity_start_payment_recovery(
            cached_payment_method, cached_payment_amount_cents,
            cached_payment_created_at, cached_payment_order_id.c_str(),
            cached_payment_balance_before_yuan, true)) {
      local_payment_stage = LocalPaymentStage::kConfirmationPaused;
      render_payment_view();
    }
    return;
  }
  show_payment_qr_overlay();
}

void payment_new_order_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  if (payment_order_is_active()) {
    char text[180];
    snprintf(text, sizeof(text),
             "当前订单仍未完成\n%s ¥%.2f\n\n学校只允许一个未完成订单；"
             "继续后会优先恢复原订单，而不是重复创建。",
             payment_method_name(cached_payment_method),
             cached_payment_amount_cents / 100.0f);
    lv_label_set_text(payment_confirm_text, text);
    lv_obj_clear_flag(payment_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(payment_confirm_overlay);
  } else {
    start_new_payment_form();
  }
}

void payment_confirm_event(lv_event_t *event) {
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  lv_obj_add_flag(payment_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
  start_new_payment_form();
}

void payment_confirm_cancel_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
    lv_obj_add_flag(payment_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
  }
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
  lv_obj_t *power_hint = make_label(power, "查看电费详情", 18, 338);
  lv_obj_set_style_text_color(power_hint, color(kThemeInfo), LV_PART_MAIN);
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

void create_electricity_screen() {
  electricity_screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(electricity_screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(electricity_screen, color(kThemeBackground),
                            LV_PART_MAIN);

  lv_obj_t *back = make_button(electricity_screen, "返回", 16, 12, 88, 44,
                               false);
  lv_obj_add_event_cb(back, show_main_event, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *title = make_label(electricity_screen, "宿舍电费", 116, 26);
  lv_obj_set_style_text_color(title, color(kThemeText), LV_PART_MAIN);
  electricity_room_button =
      make_button(electricity_screen, "307 · 设置", 256, 12, 120, 44, false);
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
  lv_obj_t *balance = make_panel(electricity_screen, 16, 68, 216, 66,
                                 kThemeSurface);
  style_data_card(balance);
  make_label(balance, "剩余电费", 12, 8);
  electricity_balance_value = lv_label_create(balance);
  lv_label_set_text(electricity_balance_value, "--.--");
  lv_obj_set_style_text_font(electricity_balance_value, &lv_font_montserrat_20,
                             LV_PART_MAIN);
  lv_obj_set_style_text_color(electricity_balance_value, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_set_pos(electricity_balance_value, 12, 33);
  lv_obj_t *balance_unit = make_label(balance, "元", 112, 39);
  lv_obj_set_style_text_color(balance_unit, color(kThemeTextMuted), LV_PART_MAIN);

  lv_obj_t *usage = make_panel(electricity_screen, 248, 68, 216, 66,
                               kThemeSurface);
  style_data_card(usage);
  make_label(usage, "昨日用量", 12, 8);
  electricity_usage_value = lv_label_create(usage);
  lv_label_set_text(electricity_usage_value, "--.--");
  lv_obj_set_style_text_font(electricity_usage_value, &lv_font_montserrat_20,
                             LV_PART_MAIN);
  lv_obj_set_style_text_color(electricity_usage_value, color(kThemeText),
                              LV_PART_MAIN);
  lv_obj_set_pos(electricity_usage_value, 12, 33);
  make_label(usage, "度", 112, 39);

  lv_obj_t *arrears = make_panel(electricity_screen, 16, 142, 216, 66,
                                 kThemeSurface);
  style_data_card(arrears);
  make_label(arrears, "历史欠费", 12, 8);
  electricity_arrears_value = lv_label_create(arrears);
  lv_label_set_text(electricity_arrears_value, "--.--");
  lv_obj_set_style_text_font(electricity_arrears_value, &lv_font_montserrat_20,
                             LV_PART_MAIN);
  lv_obj_set_style_text_color(electricity_arrears_value, color(kThemeSuccess),
                              LV_PART_MAIN);
  lv_obj_set_pos(electricity_arrears_value, 12, 33);
  make_label(arrears, "元", 112, 39);

  lv_obj_t *meter = make_panel(electricity_screen, 248, 142, 216, 66,
                               kThemeSurface);
  style_data_card(meter);
  make_label(meter, "最近抄表", 12, 8);
  electricity_meter_label = make_label(meter, "--", 12, 36);
  lv_obj_set_width(electricity_meter_label, 192);
  lv_label_set_long_mode(electricity_meter_label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(electricity_meter_label, color(kThemeText),
                              LV_PART_MAIN);

  lv_obj_t *payment_panel =
      make_panel(electricity_screen, 16, 216, 448, 252, kThemeSurface);
  lv_obj_set_style_border_width(payment_panel, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(payment_panel, color(kThemeBorder), LV_PART_MAIN);

  payment_form_view = lv_obj_create(payment_panel);
  lv_obj_set_pos(payment_form_view, 0, 0);
  lv_obj_set_size(payment_form_view, 446, 250);
  lv_obj_clear_flag(payment_form_view, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_opa(payment_form_view, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_form_view, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(payment_form_view, 0, LV_PART_MAIN);
  lv_obj_t *payment_title =
      make_label(payment_form_view, "电费缴费 · 金额（元）", 16, 14);
  lv_obj_set_style_text_color(payment_title, color(kThemeText), LV_PART_MAIN);
  payment_amount_input = lv_textarea_create(payment_form_view);
  lv_obj_set_pos(payment_amount_input, 16, 44);
  lv_obj_set_size(payment_amount_input, 416, 56);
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
      make_label(payment_form_view, "输入金额后选择支付方式", 16, 116);
  lv_obj_set_size(payment_status_label, 416, 20);
  lv_label_set_long_mode(payment_status_label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(payment_status_label, color(kThemeTextSubtle),
                              LV_PART_MAIN);

  wechat_pay_button =
      make_button(payment_form_view, "微信支付", 16, 178, 200, 56, true);
  lv_obj_set_style_bg_color(wechat_pay_button, color(0x07C160), LV_PART_MAIN);
  lv_obj_set_style_bg_color(wechat_pay_button, color(0x059B4C),
                            LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_add_event_cb(
      wechat_pay_button, payment_method_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(
          ElectricityPaymentMethod::kWechat)));

  alipay_pay_button =
      make_button(payment_form_view, "支付宝支付", 232, 178, 200, 56, true);
  lv_obj_set_style_bg_color(alipay_pay_button, color(0x1677FF), LV_PART_MAIN);
  lv_obj_set_style_bg_color(alipay_pay_button, color(0x0E5FCC),
                            LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_add_event_cb(
      alipay_pay_button, payment_method_event, LV_EVENT_CLICKED,
      reinterpret_cast<void *>(static_cast<uintptr_t>(
          ElectricityPaymentMethod::kAlipay)));

  payment_order_view = lv_obj_create(payment_panel);
  lv_obj_set_pos(payment_order_view, 0, 0);
  lv_obj_set_size(payment_order_view, 446, 250);
  lv_obj_clear_flag(payment_order_view, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_opa(payment_order_view, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_border_width(payment_order_view, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(payment_order_view, 0, LV_PART_MAIN);
  payment_order_title = make_label(payment_order_view, "当前缴费", 16, 16);
  lv_obj_set_style_text_color(payment_order_title, color(kThemeText),
                              LV_PART_MAIN);
  payment_order_state = make_label(payment_order_view, "等待扫码付款", 16, 52);
  lv_obj_set_width(payment_order_state, 416);
  payment_order_steps =
      make_label(payment_order_view,
                 "● 订单创建  ─  ○ 支付确认  ─  ○ 电费到账", 16, 88);
  lv_obj_set_width(payment_order_steps, 416);
  lv_label_set_recolor(payment_order_steps, true);
  lv_obj_set_style_text_color(payment_order_steps, color(kThemeTextMuted),
                              LV_PART_MAIN);
  payment_order_hint = make_label(payment_order_view,
                                  "关闭二维码不会停止后台查询", 16, 126);
  lv_obj_set_width(payment_order_hint, 416);
  lv_label_set_long_mode(payment_order_hint, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(payment_order_hint, color(kThemeTextSubtle),
                              LV_PART_MAIN);
  payment_view_qr_button =
      make_button(payment_order_view, "查看二维码", 16, 178, 200, 56, true);
  lv_obj_add_event_cb(payment_view_qr_button, payment_view_qr_event,
                      LV_EVENT_CLICKED, nullptr);
  payment_new_order_button =
      make_button(payment_order_view, "新建缴费", 232, 178, 200, 56, false);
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
  payment_qr_object =
      lv_qrcode_create(qr_card, 300, color(0x000000), color(0xFFFFFF));
  lv_obj_set_pos(payment_qr_object, 60, 58);
  payment_qr_result = make_label(qr_card, "", 40, 128);
  lv_obj_set_size(payment_qr_result, 340, 180);
  lv_obj_set_style_text_align(payment_qr_result, LV_TEXT_ALIGN_CENTER,
                              LV_PART_MAIN);
  lv_obj_set_style_text_line_space(payment_qr_result, 10, LV_PART_MAIN);
  lv_obj_set_style_text_color(payment_qr_result, color(kThemeText), LV_PART_MAIN);
  lv_obj_add_flag(payment_qr_result, LV_OBJ_FLAG_HIDDEN);
  payment_qr_hint = make_label(qr_card, "请使用手机扫码支付", 20, 377);
  lv_obj_set_width(payment_qr_hint, 380);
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
  make_label(confirm_card, "确认新建缴费", 20, 20);
  payment_confirm_text = make_label(confirm_card, "", 20, 60);
  lv_obj_set_width(payment_confirm_text, 376);
  lv_obj_set_style_text_line_space(payment_confirm_text, 7, LV_PART_MAIN);
  lv_obj_t *cancel = make_button(confirm_card, "取消", 20, 224, 176, 52, false);
  lv_obj_add_event_cb(cancel, payment_confirm_cancel_event, LV_EVENT_CLICKED,
                      nullptr);
  lv_obj_t *confirm =
      make_button(confirm_card, "继续缴费", 220, 224, 176, 52, true);
  lv_obj_add_event_cb(confirm, payment_confirm_event, LV_EVENT_CLICKED, nullptr);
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
  lv_obj_t *title = make_label(electricity_room_screen, "房间设置", 144, 29);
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

  scan_button =
      make_button(settings_screen, "重新扫描", 304, 111, 160, 54, false);
  lv_obj_add_event_cb(scan_button, scan_event, LV_EVENT_CLICKED, nullptr);

  make_label(settings_screen, "WiFi 密码", 16, 177);
  password_input = lv_textarea_create(settings_screen);
  lv_obj_set_pos(password_input, 16, 202);
  lv_obj_set_size(password_input, 448, 54);
  lv_textarea_set_one_line(password_input, true);
  lv_textarea_set_password_mode(password_input, true);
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
      settings_screen, "WiFi 仅用于获取实时电费数据", 16, 421);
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
  load_wifi_credentials();
  set_dropdown_to_saved_network();

  if (!saved_ssid.isEmpty()) {
    lv_textarea_set_text(password_input, saved_password.c_str());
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
  lv_timer_handler();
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
