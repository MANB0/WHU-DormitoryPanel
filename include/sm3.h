#pragma once

#include <stddef.h>
#include <stdint.h>

struct Sm3Context {
  uint32_t state[8];
  uint64_t total_bytes;
  uint8_t buffer[64];
  size_t buffer_size;
};

void sm3_init(Sm3Context *context);
void sm3_update(Sm3Context *context, const uint8_t *data, size_t length);
void sm3_finish(Sm3Context *context, uint8_t digest[32]);
void sm3_hash(const uint8_t *data, size_t length, uint8_t digest[32]);
