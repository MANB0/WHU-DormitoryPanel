#pragma once

#include <string.h>
#include <cJSON.h>

#include "usage_stats.h"
#include "payment_guard.h"

namespace usage {
namespace detail {

inline const cJSON *field(const cJSON *row, const char *key) {
  return cJSON_GetObjectItemCaseSensitive(row, key);
}
inline const char *text(const cJSON *item) {
  return cJSON_IsString(item) ? item->valuestring : nullptr;
}
inline bool digit(char c) { return c >= '0' && c <= '9'; }

// Both kWh and yuan arrive as decimal strings. Do not turn an empty, partial,
// negative or non-finite reading into a displayed zero.
inline int32_t hundredths(const cJSON *item) {
  if (cJSON_IsNumber(item)) {
    const double value = item->valuedouble * 100.0;
    if (!isfinite(value) || value < 0 || value > INT32_MAX + 0.000001 ||
        fabs(value - round(value)) > 0.000001) return -1;
    return int32_t(round(value));
  }
  const char *p = text(item);
  if (!p || !digit(*p)) return -1;
  int64_t whole = 0;
  while (digit(*p)) {
    whole = whole * 10 + (*p++ - '0');
    if (whole > INT32_MAX / 100) return -1;
  }
  int64_t result = whole * 100;
  if (*p == '.') {
    ++p;
    if (!digit(*p)) return -1;
    result += 10 * (*p++ - '0');
    if (digit(*p)) result += *p++ - '0';
  }
  return !*p && result <= INT32_MAX ? int32_t(result) : -1;
}

inline int digits(const char *&p, int n) {
  int value = 0;
  while (n--) {
    if (!digit(*p)) return -1;
    value = 10 * value + (*p++ - '0');
  }
  return value;
}
inline int date_part(const char *&p, bool variable_width) {
  return digits(p, variable_width && digit(*p) && !digit(p[1]) ? 1 : 2);
}

// Platform timestamps are already local. Strictly reject impossible civil
// dates rather than normalizing them into the adjacent day with mktime().
inline int32_t parse_day(const char *p, uint16_t *minute = nullptr,
                         int *second = nullptr) {
  if (!p) return -1;
  const int year = digits(p, 4);
  const char sep = *p;
  if (year < 0 || (sep != '-' && !(minute && sep == '/'))) return -1;
  ++p;
  const int month = date_part(p, minute != nullptr);
  if (month < 0 || *p != sep) return -1;
  ++p;
  const int day = calendar::day_number(year, month, date_part(p, minute != nullptr));
  if (day < 0) return -1;
  if (!minute) return *p ? -1 : day;
  *minute = 0xffff;
  if (second) *second = 0;
  if (!*p) return day;
  if (*p != ' ' && *p != 'T') return -1;
  ++p;
  const int h = date_part(p, true);
  if (h < 0 || h > 23 || *p != ':') return -1;
  ++p;
  const int m = digits(p, 2);
  if (m < 0 || m > 59) return -1;
  if (*p == ':') {
    ++p;
    const int s = digits(p, 2);
    if (s < 0 || s > 59) return -1;
    if (second) *second = s;
    if (*p == '.') {
      ++p;
      if (!digit(*p)) return -1;
      while (digit(*p)) ++p;
    }
  }
  if (*p) return -1;
  *minute = uint16_t(h * 60 + m);
  return day;
}

inline bool name_is(const char *key, const char *lower) {
  if (!key) return false;
  while (*key && *lower) {
    char c = *key++;
    if ('A' <= c && c <= 'Z') c += 'a' - 'A';
    if (c != *lower++) return false;
  }
  return *key == *lower;
}

inline bool same_id(const cJSON *item, const char *expected) {
  const char *value = text(item);
  if (value) return !strcmp(value, expected);
  if (!cJSON_IsNumber(item) || !digit(*expected) ||
      (*expected == '0' && expected[1])) return false;
  double number = 0;
  while (digit(*expected)) {
    number = number * 10 + (*expected++ - '0');
    if (number > 9007199254740991.0) return false;
  }
  return !*expected && number == item->valuedouble;
}

// Responses may omit identifiers on an already room/meter-scoped endpoint.
// If provided, every spelling of the identifiers must agree with the request.
inline bool in_scope(const cJSON *row, const char *room, const char *meter) {
  const cJSON *part = nullptr;
  cJSON_ArrayForEach(part, row) {
    if (name_is(part->string, "roomid") && !same_id(part, room)) return false;
    if (name_is(part->string, "meterid") && !same_id(part, meter)) return false;
  }
  return true;
}

// Borrow identifiers only while parsing. Neither storage nor UI receives
// identifiers, names or the original JSON object.
struct SortKey {
  int second;
  const cJSON *ids[2];
};
inline const cJSON *identifier(const cJSON *item) {
  if (cJSON_IsNumber(item)) {
    const double n = item->valuedouble;
    return n > 0 && n <= 9007199254740991.0 && n == floor(n) ? item : nullptr;
  }
  const char *s = text(item);
  if (!s) return nullptr;
  // A blank or all-zero journal is a placeholder shared by unrelated orders.
  for (; *s; ++s)
    if (*s != '0' && static_cast<unsigned char>(*s) > 32) return item;
  return nullptr;
}
inline bool same_identifier(const cJSON *a, const cJSON *b) {
  if (!a || !b) return false;
  return text(a) ? same_id(b, text(a)) :
         text(b) ? same_id(a, text(b)) : a->valuedouble == b->valuedouble;
}
inline bool duplicate(const Order &a, const SortKey &ka,
                      const Order &b, const SortKey &kb) {
  // Explicit, distinct order IDs take precedence over a reused journal.
  if (ka.ids[0] && kb.ids[0]) return same_identifier(ka.ids[0], kb.ids[0]);
  if (a.day != b.day || a.cents != b.cents) return false;
  bool has_id = false;
  for (const cJSON *i : ka.ids) {
    if (!i) continue;
    has_id = true;
    for (const cJSON *j : kb.ids) {
      if (same_identifier(i, j)) return true;
    }
  }
  // Without an identifier only coalesce indistinguishable anonymous rows.
  return !has_id && !kb.ids[0] && !kb.ids[1] && a.minute != 0xffff &&
         a.minute == b.minute && ka.second == kb.second;
}

// A dispatched top-up belongs in history. It cannot by itself confirm that
// a pending payment was credited. Keep payment_guard::credited() unchanged.
enum class HistoryState { kDisplay, kIgnore, kUnknown };
inline HistoryState history_state(const char *state) {
  if (!state) return HistoryState::kUnknown;
  if (!strcmp(state, "已下发") || payment_guard::credited_state(state))
    return HistoryState::kDisplay;
  static const char *const ignored[] = {
      "待支付", "未支付", "已取消", "已关闭", "已过期", "支付失败", "充值失败",
      "失败", "未到账", "退款", "退款中", "已退款", "充值成功后退款"};
  for (const auto *s : ignored)
    if (!strcmp(state, s)) return HistoryState::kIgnore;
  return HistoryState::kUnknown;
}
inline bool newer(const Order &a, const SortKey &ka,
                  const Order &b, const SortKey &kb) {
  if (a.day != b.day) return a.day > b.day;
  if (a.minute == b.minute) return ka.second > kb.second;
  return a.minute != 0xffff && (b.minute == 0xffff || a.minute > b.minute);
}

}  // namespace detail

// A balance snapshot must use the same scope validation as its graphs.
inline bool in_scope(const cJSON *row, const char *room, const char *meter) {
  return row && cJSON_IsObject(row) && room && *room && meter && *meter &&
         detail::in_scope(row, room, meter);
}

inline bool parse_series(cJSON *data, int32_t yesterday, Series *out,
                         const char *room, const char *meter) {
  if (!out) return false;
  out->end_day = yesterday;
  for (Day &d : out->days) d = Day{-1, -1};
  const cJSON *rows = detail::field(data, "DayValues");
  if (yesterday < kDays - 1 || yesterday >= calendar::jan1(10000) ||
      !cJSON_IsArray(rows)) return false;
  if ((room || meter) && (!room || !*room || !meter || !*meter ||
                         !detail::in_scope(data, room, meter))) return false;
  bool seen[kDays]{};
  const cJSON *row = nullptr;
  cJSON_ArrayForEach(row, rows) {
    if (!cJSON_IsObject(row) || (room && !detail::in_scope(row, room, meter))) continue;
    const int32_t day = detail::parse_day(detail::text(detail::field(row, "curDayTime")));
    const int index = day - yesterday + kDays - 1;
    if (index < 0 || index >= kDays) continue;
    Day &entry = out->days[index];
    if (seen[index]) {
      entry = Day{-1, -1};
      continue;
    }
    seen[index] = true;
    const cJSON *unit = detail::field(row, "dw");
    if (unit && (!detail::text(unit) || strcmp(detail::text(unit), "度"))) continue;
    entry.centi_kwh = detail::hundredths(detail::field(row, "dayValue"));
    // "Meony" is the school's actual field name. Never synthesize this
    // metric from a configured or assumed unit price.
    entry.cents = detail::hundredths(detail::field(row, "dayUseMeony"));
  }
  for (const Day &d : out->days) if (d.centi_kwh >= 0 || d.cents >= 0) return true;
  return false;
}

inline bool parse_series(cJSON *data, int32_t yesterday, Series *out) {
  return parse_series(data, yesterday, out, nullptr, nullptr);
}

inline bool parse_history(cJSON *data, int32_t today, const char *room,
                          const char *meter, History *out, int window = kDays) {
  if (!out) return false;
  *out = History{};
  out->end_day = today;
  const cJSON *rows = detail::field(data, "orderInfoList");
  if (window < 1 || window > kLookbackDays || today < window - 1 ||
      today >= calendar::jan1(10000) ||
      !room || !*room || !meter || !*meter || !cJSON_IsArray(rows) ||
      !detail::in_scope(data, room, meter)) return false;
  detail::SortKey keys[kMaxOrders]{};
  const cJSON *row = nullptr;
  cJSON_ArrayForEach(row, rows) {
    if (!cJSON_IsObject(row) || !detail::in_scope(row, room, meter)) {
      out->incomplete = true;
      continue;
    }
    const auto state = detail::history_state(detail::text(detail::field(row, "orderState")));
    if (state == detail::HistoryState::kIgnore) continue;
    if (state == detail::HistoryState::kUnknown) {
      out->incomplete = true;
      continue;
    }
    Order entry{};
    detail::SortKey key{};
    entry.day = detail::parse_day(detail::text(detail::field(row, "orderTime")),
                                  &entry.minute, &key.second);
    if (entry.day < 0) {
      out->incomplete = true;
      continue;
    }
    if (entry.day > today || entry.day <= today - window) continue;
    entry.cents = detail::hundredths(detail::field(row, "orderMoney"));
    if (entry.cents <= 0 || !payment_guard::valid_amount(entry.cents)) {
      out->incomplete = true;
      continue;
    }
    // An order flag can be shared by otherwise unrelated payments.
    key.ids[0] = detail::identifier(detail::field(row, "orderId"));
    key.ids[1] = detail::identifier(detail::field(row, "orderTranJnl"));
    // A later record may join two partial copies of one order through its
    // journal and order ID. Keep complementary identifiers until this parse
    // ends, preserving the newest timestamp even for out-of-order responses.
    for (int i = 0; i < out->count;) {
      if (!detail::duplicate(entry, key, out->orders[i], keys[i])) {
        ++i;
        continue;
      }
      const bool replace = detail::newer(entry, key, out->orders[i], keys[i]);
      if (!replace) {
        entry = out->orders[i];
        key.second = keys[i].second;
      }
      for (int k = 0; k < 2; ++k) {
        if (!key.ids[k] || (!replace && keys[i].ids[k])) key.ids[k] = keys[i].ids[k];
      }
      for (int j = i; j + 1 < out->count; ++j) {
        out->orders[j] = out->orders[j + 1];
        keys[j] = keys[j + 1];
      }
      --out->count;
      i = 0;
    }
    int pos = out->count;
    if (pos == kMaxOrders) {
      out->truncated = true;
      if (!detail::newer(entry, key, out->orders[pos - 1], keys[pos - 1])) continue;
      --pos;
    } else {
      ++out->count;
    }
    while (pos && detail::newer(entry, key, out->orders[pos - 1], keys[pos - 1])) {
      out->orders[pos] = out->orders[pos - 1];
      keys[pos] = keys[pos - 1];
      --pos;
    }
    out->orders[pos] = entry;
    keys[pos] = key;
  }
  return true;
}

}  // namespace usage
