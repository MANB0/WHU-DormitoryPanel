#include "sm3.h"

#include <cstring>

namespace {

uint32_t rotate_left(uint32_t value, uint8_t bits) {
  bits &= 31;
  return bits == 0 ? value : (value << bits) | (value >> (32 - bits));
}

uint32_t p0(uint32_t value) {
  return value ^ rotate_left(value, 9) ^ rotate_left(value, 17);
}

uint32_t p1(uint32_t value) {
  return value ^ rotate_left(value, 15) ^ rotate_left(value, 23);
}

uint32_t load_be32(const uint8_t *data) {
  return (static_cast<uint32_t>(data[0]) << 24) |
         (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) | data[3];
}

void store_be32(uint8_t *output, uint32_t value) {
  output[0] = value >> 24;
  output[1] = value >> 16;
  output[2] = value >> 8;
  output[3] = value;
}

void compress(Sm3Context *context, const uint8_t block[64]) {
  uint32_t words[68];
  uint32_t expanded[64];
  for (int i = 0; i < 16; ++i) {
    words[i] = load_be32(block + i * 4);
  }
  for (int i = 16; i < 68; ++i) {
    words[i] = p1(words[i - 16] ^ words[i - 9] ^
                  rotate_left(words[i - 3], 15)) ^
               rotate_left(words[i - 13], 7) ^ words[i - 6];
  }
  for (int i = 0; i < 64; ++i) {
    expanded[i] = words[i] ^ words[i + 4];
  }

  uint32_t a = context->state[0];
  uint32_t b = context->state[1];
  uint32_t c = context->state[2];
  uint32_t d = context->state[3];
  uint32_t e = context->state[4];
  uint32_t f = context->state[5];
  uint32_t g = context->state[6];
  uint32_t h = context->state[7];

  for (int j = 0; j < 64; ++j) {
    const uint32_t constant = j < 16 ? 0x79CC4519U : 0x7A879D8AU;
    const uint32_t ss1 = rotate_left(
        rotate_left(a, 12) + e + rotate_left(constant, j), 7);
    const uint32_t ss2 = ss1 ^ rotate_left(a, 12);
    const uint32_t ff = j < 16 ? (a ^ b ^ c)
                               : ((a & b) | (a & c) | (b & c));
    const uint32_t gg = j < 16 ? (e ^ f ^ g)
                               : ((e & f) | ((~e) & g));
    const uint32_t tt1 = ff + d + ss2 + expanded[j];
    const uint32_t tt2 = gg + h + ss1 + words[j];
    d = c;
    c = rotate_left(b, 9);
    b = a;
    a = tt1;
    h = g;
    g = rotate_left(f, 19);
    f = e;
    e = p0(tt2);
  }

  context->state[0] ^= a;
  context->state[1] ^= b;
  context->state[2] ^= c;
  context->state[3] ^= d;
  context->state[4] ^= e;
  context->state[5] ^= f;
  context->state[6] ^= g;
  context->state[7] ^= h;
}

}  // namespace

void sm3_init(Sm3Context *context) {
  static constexpr uint32_t kInitialState[8] = {
      0x7380166FU, 0x4914B2B9U, 0x172442D7U, 0xDA8A0600U,
      0xA96F30BCU, 0x163138AAU, 0xE38DEE4DU, 0xB0FB0E4EU};
  memcpy(context->state, kInitialState, sizeof(kInitialState));
  context->total_bytes = 0;
  context->buffer_size = 0;
}

void sm3_update(Sm3Context *context, const uint8_t *data, size_t length) {
  context->total_bytes += length;
  while (length > 0) {
    const size_t available = 64 - context->buffer_size;
    const size_t chunk = length < available ? length : available;
    memcpy(context->buffer + context->buffer_size, data, chunk);
    context->buffer_size += chunk;
    data += chunk;
    length -= chunk;
    if (context->buffer_size == 64) {
      compress(context, context->buffer);
      context->buffer_size = 0;
    }
  }
}

void sm3_finish(Sm3Context *context, uint8_t digest[32]) {
  const uint64_t bit_length = context->total_bytes * 8;
  context->buffer[context->buffer_size++] = 0x80;
  if (context->buffer_size > 56) {
    memset(context->buffer + context->buffer_size, 0,
           64 - context->buffer_size);
    compress(context, context->buffer);
    context->buffer_size = 0;
  }
  memset(context->buffer + context->buffer_size, 0, 56 - context->buffer_size);
  for (int i = 0; i < 8; ++i) {
    context->buffer[63 - i] = bit_length >> (i * 8);
  }
  compress(context, context->buffer);
  for (int i = 0; i < 8; ++i) {
    store_be32(digest + i * 4, context->state[i]);
  }
}

void sm3_hash(const uint8_t *data, size_t length, uint8_t digest[32]) {
  Sm3Context context;
  sm3_init(&context);
  sm3_update(&context, data, length);
  sm3_finish(&context, digest);
}
