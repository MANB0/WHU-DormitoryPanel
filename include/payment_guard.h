#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "electricity_client.h"

namespace payment_guard {

constexpr uint32_t kMaxCents = 10000000UL;
constexpr uint32_t kCooldownMs = 60000UL;

inline bool valid_method(ElectricityPaymentMethod method) {
  return method == ElectricityPaymentMethod::kWechat ||
         method == ElectricityPaymentMethod::kAlipay;
}

inline bool valid_amount(uint32_t cents) {
  return cents > 0 && cents <= kMaxCents;
}

// No floating-point rounding of user input. Empty fields, signs, exponents,
// extra decimal places, zero and overflow all fail closed.
inline uint32_t amount_cents(const char *text) {
  if (!text || *text < '0' || *text > '9') return 0;
  uint32_t yuan = 0;
  while (*text >= '0' && *text <= '9') {
    yuan = yuan * 10 + (*text++ - '0');
    if (yuan > kMaxCents / 100) return 0;
  }
  uint32_t cents = yuan * 100;
  if (*text == '.') {
    ++text;
    if (*text < '0' || *text > '9') return 0;
    cents += (*text++ - '0') * 10;
    if (*text >= '0' && *text <= '9') cents += *text++ - '0';
  }
  return !*text && valid_amount(cents) ? cents : 0;
}

inline uint32_t numeric_cents(double yuan) {
  if (!isfinite(yuan) || yuan < 0.01 || yuan > kMaxCents / 100) return 0;
  const double scaled = yuan * 100;
  const double cents = round(scaled);
  return fabs(scaled - cents) < 0.000001 ? uint32_t(cents) : 0;
}

inline bool equal(const char *a, const char *b) {
  return a && b && strcmp(a, b) == 0;
}

inline bool valid_order(const char *id) {
  if (!id || strncmp(id, "A20", 3) || !id[3]) return false;
  for (size_t i = 3; i < sizeof(ElectricityPaymentResult::order_id); ++i) {
    const char c = id[i];
    if (!c) return true;
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
          (c >= 'A' && c <= 'Z') || c == '-' || c == '_')) return false;
  }
  return false;
}

inline bool current(uint32_t generation, uint32_t active, const char *room,
                    const char *selected) {
  return generation != 0 && generation == active && room && *room &&
         equal(room, selected);
}

inline uint32_t cooldown_seconds(uint32_t now, uint32_t started) {
  const uint32_t elapsed = now - started;
  return elapsed >= kCooldownMs ? 0 : (kCooldownMs - elapsed + 999) / 1000;
}

// No automatic repeatPay=false fallback. 428 refers to a different,
// unfinished transaction that was not confirmed on this screen.
inline bool can_continue(double code, double result, bool unfinished,
                         const char *message) {
  return code == 0 && result == 0 && !unfinished && message && *message;
}

// The gateway supplies JSON directly or quotes it inside HTML/JavaScript.
// Conflicting repetitions fail, even if the first match looks correct.
struct OrderFields {
  char id[sizeof(ElectricityPaymentResult::order_id)]{};
  uint32_t cents = 0;

  bool check(const char *text, const char *key, const char *quote,
             bool amount) {
    const size_t q = strlen(quote);
    const char *p = text;
    while ((p = strstr(p, key))) {
      const bool opening = size_t(p - text) >= q && !memcmp(p - q, quote, q);
      p += strlen(key);
      if (!opening || strncmp(p, quote, q)) continue;
      p += q;
      while (*p == ' ' || *p == '\t') ++p;
      if (*p != ':') continue;
      ++p;
      while (*p == ' ' || *p == '\t') ++p;
      const bool quoted = !strncmp(p, quote, q);
      if (quoted) p += q;
      const char *start = p;
      if (quoted) {
        p = strstr(p, quote);
        if (!p) return false;
      } else {
        if (!amount) return false;
        while ((*p >= '0' && *p <= '9') || *p == '.') ++p;
        if (!*p || !strchr(",} \t\r\n", *p)) return false;
      }
      char value[sizeof(id)]{};
      if (p == start || size_t(p - start) >= sizeof(value)) return false;
      memcpy(value, start, p - start);
      if (amount) {
        const uint32_t parsed = amount_cents(value);
        if (!parsed || (cents && cents != parsed)) return false;
        cents = parsed;
      } else {
        if (!valid_order(value) || (*id && !equal(id, value))) return false;
        strcpy(id, value);
      }
    }
    return true;
  }

  bool scan(const char *text) {
    if (!text) return false;
    const char *quotes[] = {"\"", "\\\"", "&quot;"};
    for (const char *q : quotes) {
      if (!check(text, "channelOrderNo", q, false) ||
          !check(text, "out_trade_no", q, false) ||
          !check(text, "orderAmount", q, true) ||
          !check(text, "total_amount", q, true)) return false;
    }
    const char *marker = "var payAmt = '";
    const char *p = text;
    while ((p = strstr(p, marker))) {
      p += strlen(marker);
      const char *end = strchr(p, '\'');
      char value[24]{};
      if (!end || size_t(end - p) >= sizeof(value)) return false;
      memcpy(value, p, end - p);
      const uint32_t parsed = amount_cents(value);
      if (!parsed || (cents && cents != parsed)) return false;
      cents = parsed;
      p = end + 1;
    }
    return true;
  }

  bool matches(const char *order, uint32_t requested, bool require_both) const {
    return valid_amount(requested) &&
           (!require_both || (*id && cents)) &&
           (!*id || !order || equal(id, order)) &&
           (!cents || cents == requested);
  }
};

inline bool credited_state(const char *state) {
  return equal(state, "已到账") || equal(state, "到账成功") ||
         equal(state, "充值成功") || equal(state, "已充值") ||
         equal(state, "交易成功") || equal(state, "缴费成功") ||
         equal(state, "成功") || equal(state, "已完成") ||
         equal(state, "CREDITED") || equal(state, "SUCCESS");
}

inline bool credited(const char *expected, uint32_t requested,
                     const char *id, const char *journal, const char *flag,
                     uint32_t paid, const char *state) {
  if (!valid_order(expected) || !valid_amount(requested) || paid != requested ||
      !(equal(expected, id) || equal(expected, journal) || equal(expected, flag))) {
    return false;
  }
  // An empty/unknown status, a pending order, a refund or a timestamp shared
  // by two transactions is never evidence that this exact order was credited.
  return credited_state(state);
}

enum class Channel : uint8_t { kPending, kPaid, kExpired, kError };

inline Channel wechat_state(const char *response, const char *transaction) {
  return equal(response, "00") && equal(transaction, "00")
             ? Channel::kPaid : Channel::kPending;
}

inline Channel alipay_state(const char *qr, const char *code,
                            const char *trade, const char *barcode) {
  if (equal(qr, "EXPIRED") || equal(code, "EXPIRED") ||
      equal(code, "CLOSED") || equal(trade, "TRADE_CLOSED") ||
      equal(trade, "EXPIRED") || equal(barcode, "TIMEOUT")) {
    return Channel::kExpired;
  }
  if (equal(trade, "WAIT_BUYER_PAY") || equal(trade, "FAILED") ||
      equal(code, "FAILED") || equal(barcode, "FAILED")) {
    return Channel::kPending;
  }
  if (equal(qr, "0") || equal(code, "SUCCESS") ||
      equal(trade, "TRADE_SUCCESS") || equal(barcode, "CONFIRMED")) {
    return Channel::kPaid;
  }
  return Channel::kPending;
}

inline bool valid_qr(ElectricityPaymentMethod method, const char *text) {
  if (!text || !valid_method(method)) return false;
  size_t n = 0;
  for (; n < sizeof(ElectricityPaymentResult::qr_text) && text[n]; ++n) {
    const unsigned char c = text[n];
    if (c <= 32 || c >= 127 || c == '"' || c == '\'' || c == '<' ||
        c == '>' || c == '\\') return false;
  }
  if (n == sizeof(ElectricityPaymentResult::qr_text)) return false;
  if (method == ElectricityPaymentMethod::kWechat) {
    return strncmp(text, "weixin://wxpay/", 15) == 0 && n > 15;
  }
  const char *prefixes[] = {"https://qr.alipay.com/", "http://qr.alipay.com/",
                            "https://excashier.alipay.com/",
                            "https://cashier.alipay.com/",
                            "https://mclient.alipay.com/",
                            "https://mapi.alipay.com/",
                            "alipays://platformapi/startapp?"};
  for (const char *prefix : prefixes) {
    const size_t size = strlen(prefix);
    if (n > size && strncmp(text, prefix, size) == 0) return true;
  }
  return false;
}

}  // namespace payment_guard
