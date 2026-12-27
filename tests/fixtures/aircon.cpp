// Exercise the production handlers, clock and profile storage without driving
// a pin. The fake transmitters record command arguments, not pulse timings.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {
template <class T>
T constrain(T x, T low, T high) {
  return x < low ? low : (x > high ? high : x);
}

uint32_t now;
uint32_t millis() { return now; }

// A previous installation has a Midea profile set to 21 degrees, heat, off.
struct Storage {
  uint8_t bytes[4]{};
  int writes = 0;
  bool fail = false;
} store;

struct Preferences {
  bool begin(const char *name, bool) { return !strcmp(name, "aircon"); }
  void end() {}
  bool isKey(const char *key) {
    return !strcmp(key, "state_v1") && store.writes != 0;
  }
  uint8_t getUChar(const char *key, uint8_t fallback) {
    if (!strcmp(key, "temp")) return 21;
    if (!strcmp(key, "mode") || !strcmp(key, "profile")) return 1;
    return fallback;
  }
  bool getBool(const char *, bool) { return false; }
  size_t putBytes(const char *key, const void *data, size_t size) {
    assert(!strcmp(key, "state_v1") && size == sizeof(store.bytes));
    if (store.fail) return 0;
    memcpy(store.bytes, data, size);
    ++store.writes;
    return size;
  }
  size_t getBytes(const char *key, void *data, size_t size) {
    assert(isKey(key) && size == sizeof(store.bytes));
    memcpy(data, store.bytes, size);
    return size;
  }
};

enum {
  kMideaACHeat, kMideaACFan, kMideaACDry, kMideaACCool, kMideaACFanAuto,
  kCoolixHeat, kCoolixFan, kCoolixDry, kCoolixCool, kCoolixFanAuto0, kCoolixFanAuto
};
struct Transmitter {
  int sent = 0, mode = -1, temperature = -1, fan = -1;
  bool power = false;
  void stateReset() { mode = temperature = fan = -1; }
  void setUseCelsius(bool enabled) { assert(enabled); }
  void setMode(int value) { mode = value; }
  void setTemp(int value, bool celsius = true) {
    assert(celsius);
    temperature = value;
  }
  void setFan(int value) { fan = value; }
  void setPower(bool value) { power = value; }
  void send() {
    assert(mode >= 0 && fan >= 0 && temperature >= 17 && temperature <= 30);
    ++sent;
  }
} midea_aircon, coolix_aircon;

enum { LV_EVENT_CLICKED, aircon_model_screen, aircon_screen, aircon_pairing_status_label };
using lv_event_t = intptr_t;
int lv_event_get_code(lv_event_t *) { return LV_EVENT_CLICKED; }
void *lv_event_get_user_data(lv_event_t *event) {
  return reinterpret_cast<void *>(*event);
}
bool stopped;
void lv_event_stop_bubbling(lv_event_t *) { stopped = true; }
void lv_label_set_text(int, const char *) {}
void render_aircon_view() {}
int screen;
void load_screen(int next) { screen = next; }

#include "aircon.inc"

void tick(uint32_t elapsed) {
  now += elapsed;
#include "aircon_tick.inc"
}

lv_event_t plus = 1, minus = -1, on = 1, off = 0, click = 0;

void reset() {
  store = Storage{};
  midea_aircon = coolix_aircon = Transmitter{};
  now = 0;
  stopped = temperature_pending = aircon_pairing_test_sent = false;
  screen = aircon_screen;
  load_aircon_settings();
  assert(aircon_profile == AirconProfile::kMidea && !aircon_power);
  assert(aircon_temperature == 21 && aircon_mode == AirconMode::kHeat);
  assert(!store.writes);
}

void coalesced_temperature() {
  reset();
  now = UINT32_MAX - 300;
  aircon_temperature_event(&plus);
  tick(130);
  aircon_temperature_event(&plus);
  tick(179);
  assert(!midea_aircon.sent && !store.writes && aircon_temperature == 23);
  tick(1);
  assert(midea_aircon.sent == 1 && store.writes == 1 && !temperature_pending);
  assert(midea_aircon.mode == kMideaACHeat && midea_aircon.temperature == 23);

  // A power command carries the latest target and consumes its queued send.
  aircon_temperature_event(&minus);
  aircon_power_command_event(&on);
  tick(200);
  assert(stopped && midea_aircon.power && midea_aircon.temperature == 22);
  assert(midea_aircon.sent == 2);
  aircon_power_command_event(&on);
  assert(midea_aircon.sent == 3);  // An intentional retransmit is allowed.
  aircon_power_command_event(&off);
  assert(midea_aircon.sent == 4 && !midea_aircon.power);
}

void isolated_pairing() {
  reset();
  aircon_temperature_event(&plus);
  aircon_repair_event(&click);
  assert(!temperature_pending && midea_aircon.sent == 1 && store.writes == 1);
  aircon_pair_test_event(&click);
  aircon_pair_next_event(&click);
  aircon_pair_confirm_event(&click);  // This candidate has not been tested.
  assert(!aircon_pairing_test_sent && screen == aircon_model_screen);
  aircon_pair_test_event(&click);
  assert(coolix_aircon.sent == 1 && coolix_aircon.mode == kCoolixCool);
  assert(coolix_aircon.temperature == 26 && coolix_aircon.power);
  assert(!aircon_power && aircon_temperature == 22 && store.writes == 1);

  store.fail = true;
  aircon_pair_confirm_event(&click);
  assert(aircon_profile == AirconProfile::kMidea && screen == aircon_model_screen);
  assert(aircon_mode == AirconMode::kHeat && store.writes == 1);
  store.fail = false;
  aircon_pair_confirm_event(&click);
  assert(screen == aircon_screen && store.writes == 2);
  aircon_profile = AirconProfile::kNone;
  aircon_temperature = 17;
  aircon_power = false;
  load_aircon_settings();
  assert(aircon_profile == AirconProfile::kCoolix && aircon_power);
  assert(aircon_temperature == 26 && aircon_mode == AirconMode::kCool);
}

void mode_and_limits() {
  reset();
  aircon_profile = AirconProfile::kCoolix;
  lv_event_t dry = static_cast<intptr_t>(AirconMode::kDry);
  aircon_mode_event(&dry);
  assert(coolix_aircon.power && coolix_aircon.mode == kCoolixDry);
  assert(coolix_aircon.fan == kCoolixFanAuto0);
  for (int i = 0; i < 12; ++i) aircon_temperature_event(&plus);
  tick(180);
  assert(coolix_aircon.temperature == 30 && coolix_aircon.sent == 2);
  aircon_temperature_event(&plus);
  tick(180);
  assert(coolix_aircon.sent == 2);
  for (int i = 0; i < 15; ++i) aircon_temperature_event(&minus);
  tick(180);
  assert(coolix_aircon.temperature == 17 && coolix_aircon.sent == 3);
  assert(!midea_aircon.sent);
}
}  // namespace

int main() {
  coalesced_temperature();
  isolated_pairing();
  mode_and_limits();
  puts("PASS IR debounce, overrides, pairing isolation, storage and limits");
}
