#pragma once

#include <Arduino.h>
#include <Wire.h>

namespace touch_panel {

constexpr uint8_t kSda = 19;
constexpr uint8_t kScl = 45;
constexpr int16_t kWidth = 480;
constexpr int16_t kHeight = 480;
constexpr uint16_t kPointInfoRegister = 0x814E;
constexpr uint16_t kFirstPointRegister = 0x814F;

inline uint8_t &address() {
  static uint8_t value = 0x5D;
  return value;
}

inline bool probe(uint8_t candidate) {
  Wire.beginTransmission(candidate);
  return Wire.endTransmission() == 0;
}

inline bool begin() {
  Wire.begin(kSda, kScl);
  Wire.setClock(400000);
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
  uint8_t status = 0;
  if (!read_register(kPointInfoRegister, &status, 1)) {
    return false;
  }

  const uint8_t touch_count = status & 0x0F;
  if ((status & 0x80) == 0 || touch_count == 0) {
    if ((status & 0x80) != 0) {
      clear_status();
    }
    return false;
  }

  uint8_t point[7] = {};
  const bool valid = read_register(kFirstPointRegister, point, sizeof(point));
  clear_status();
  if (!valid) {
    return false;
  }

  const uint16_t raw_x = point[1] | (static_cast<uint16_t>(point[2]) << 8);
  const uint16_t raw_y = point[3] | (static_cast<uint16_t>(point[4]) << 8);

  // The vendor demo mirrors coordinates inside its GT911 driver and mirrors
  // them a second time while mapping to LVGL. Those two operations cancel.
  // Our driver feeds LVGL directly, so the panel's raw coordinates are the
  // correct orientation for the current display configuration.
  x = constrain(static_cast<int16_t>(raw_x), 0, kWidth - 1);
  y = constrain(static_cast<int16_t>(raw_y), 0, kHeight - 1);
  return true;
}

}  // namespace touch_panel
