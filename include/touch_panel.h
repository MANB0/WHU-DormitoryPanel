#pragma once

#include <stdint.h>
#ifdef ARDUINO
#include <Arduino.h>
#include <Wire.h>
#endif

namespace touch_panel {

constexpr uint8_t kSda = 19;
constexpr uint8_t kScl = 45;
constexpr int16_t kWidth = 480;
constexpr int16_t kHeight = 480;
constexpr uint16_t kPointInfoRegister = 0x814E;

// GT911 clears its ready flag between reports. A missing report is not
// a finger lift: otherwise one press can produce several LVGL clicks.
class Contact {
 public:
  bool sample(const uint8_t *frame, uint32_t now, int16_t &x, int16_t &y) {
    if (frame && (frame[0] & 0x80)) {
      const uint8_t count = frame[0] & 0x0F;
      if (!count) {
        pressed_ = false;
      } else if (count <= 5) {
        // The display already uses the controller's unmirrored coordinates.
        const uint16_t px = frame[2] | (uint16_t(frame[3]) << 8);
        const uint16_t py = frame[4] | (uint16_t(frame[5]) << 8);
        if (px < kWidth && py < kHeight) {
          x_ = px;
          y_ = py;
          pressed_ = true;
          last_point_ = now;
        }
      }
    }
    // Bound a lost release or I2C error to a few input polls, including
    // across millis() wrap. A valid zero-contact frame releases immediately.
    if (now - last_point_ >= 80) pressed_ = false;
    x = x_;
    y = y_;
    return pressed_;
  }

 private:
  int16_t x_ = 0;
  int16_t y_ = 0;
  uint32_t last_point_ = 0;
  bool pressed_ = false;
};

#ifdef ARDUINO

inline uint8_t &address() {
  static uint8_t value = 0x5D;
  return value;
}

inline bool probe(uint8_t candidate) {
  Wire.beginTransmission(candidate);
  return Wire.endTransmission() == 0;
}

inline bool detect() {
  if (probe(0x5D)) {
    address() = 0x5D;
    return true;
  }
  if (probe(0x14)) {
    address() = 0x14;
    return true;
  }
  return false;
}

inline bool begin() {
  if (!Wire.begin(kSda, kScl)) return false;
  Wire.setClock(400000);
  Wire.setTimeOut(15);
  return detect();
}

inline bool read_register(uint16_t reg, uint8_t *buffer, size_t size) {
  Wire.beginTransmission(address());
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  if (Wire.endTransmission(false) != 0) {
    return false;
  }

  const size_t received = Wire.requestFrom(address(), static_cast<uint8_t>(size),
                                           static_cast<uint8_t>(true));
  if (received != size) {
    return false;
  }
  for (size_t i = 0; i < size; ++i) {
    buffer[i] = Wire.read();
  }
  return true;
}

inline void clear_status() {
  Wire.beginTransmission(address());
  Wire.write(static_cast<uint8_t>(kPointInfoRegister >> 8));
  Wire.write(static_cast<uint8_t>(kPointInfoRegister & 0xFF));
  Wire.write(0);
  Wire.endTransmission();
}

inline bool read(int16_t &x, int16_t &y) {
  static Contact contact;
  static uint8_t failures = 0;
  static uint32_t last_failure = 0;
  const uint32_t now = millis();
  if (failures >= 3) {
    if (now - last_failure < 500) return contact.sample(nullptr, now, x, y);
    last_failure = now;
    if (!detect()) return contact.sample(nullptr, now, x, y);
    failures = 0;
  }

  // Status, tracking ID, X and Y occupy consecutive registers. One read
  // obtains a consistent point without a second I2C round-trip per press.
  uint8_t frame[6]{};
  if (!read_register(kPointInfoRegister, frame, sizeof(frame))) {
    ++failures;
    last_failure = now;
    return contact.sample(nullptr, now, x, y);
  }
  failures = 0;
  if (frame[0] & 0x80) clear_status();
  return contact.sample(frame, now, x, y);
}
#endif  // ARDUINO

}  // namespace touch_panel
