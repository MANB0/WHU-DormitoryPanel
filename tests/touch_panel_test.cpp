#include <assert.h>
#include <stdio.h>

#include "../include/touch_panel.h"

int main() {
  touch_panel::Contact touch;
  int16_t x = 0, y = 0;
  const uint8_t down[] = {0x81, 3, 0xDF, 1, 0x2C, 1};
  const uint8_t idle[] = {0, 0, 0, 0, 0, 0};
  const uint8_t up[] = {0x80, 0, 0, 0, 0, 0};
  const uint8_t invalid[] = {0x81, 0, 0xFF, 0xFF, 3, 0};
  const uint8_t origin[] = {0x81, 1, 0, 0, 0, 0};
  assert(!touch.sample(invalid, 0, x, y));
  assert(touch.sample(down, 20, x, y) && x == 479 && y == 300);
  assert(touch.sample(idle, 50, x, y));
  assert(touch.sample(invalid, 75, x, y) && x == 479 && y == 300);
  assert(!touch.sample(up, 76, x, y));
  assert(!touch.sample(idle, 77, x, y));
  assert(touch.sample(origin, 80, x, y) && x == 0 && y == 0);
  assert(!touch.sample(up, 82, x, y));
  const uint32_t start = UINT32_MAX - 40;
  assert(touch.sample(down, start, x, y));
  assert(touch.sample(nullptr, start + 79, x, y));
  assert(!touch.sample(nullptr, start + 80, x, y));
  puts("GT911 contact continuity, release and timeout: PASS");
}
