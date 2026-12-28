// Synthetic API data, parsed by the same header and cJSON as the firmware.
#include <assert.h>
#include <stdio.h>
#include "usage_parse.h"

namespace {
using namespace usage;
constexpr int32_t today = 19783;  // 2024-03-01 in Beijing.

struct Data {
  cJSON *json;
  explicit Data(const char *s) : json(cJSON_Parse(s)) { assert(json); }
  ~Data() { cJSON_Delete(json); }
};

void daily_rows() {
  Data data(R"({"DayValues":[
    {"curDayTime":"2024-03-01","dayValue":"999.99","dayUseMeony":"9.00"},
    {"curDayTime":"2024-02-29","dayValue":"1.23","dayUseMeony":"0.57","dw":"度"},
    {"curDayTime":"2024-02-28","dayValue":"0.00","dayUseMeony":"0.00","dw":"度"},
    {"curDayTime":"2024-02-27","dayValue":"4.00","dayUseMeony":"1.20"},
    {"curDayTime":"2024-02-27","dayValue":"4.01","dayUseMeony":"1.20"},
    {"curDayTime":"2024-02-27","dayValue":"4.02","dayUseMeony":"1.20"},
    {"curDayTime":"2024-02-26","dayValue":"2.00","dayUseMeony":""},
    {"curDayTime":"2024-02-25","dayValue":"bad","dayUseMeony":"1.78"},
    {"curDayTime":"2024-02-24","dayValue":-1,"dayUseMeony":"NaN"},
    {"curDayTime":"2024-02-23","dayValue":"3.00","dw":"吨"},
    {"curDayTime":"2024-02-22","dayValue":"1.002","dayUseMeony":"1.22x"},
    {"curDayTime":"2024-02-21","dayValue":"21474836.48","dayUseMeony":true},
    {"curDayTime":"2024-02-20","dayValue":1.23,"dayUseMeony":0.45},
    {"curDayTime":"2024-02-30","dayValue":"88.00"},
    {"curDayTime":"2024-01-31","dayValue":"1.11","dayUseMeony":"0.56"},
    {"curDayTime":"2024-01-30","dayValue":"85.00"}
  ]})");
  Series s{};
  assert(parse_series(data.json, today - 1, &s));
  assert(s.end_day == today - 1);
  assert(s.days[29].centi_kwh == 123 && s.days[29].cents == 57);
  assert(s.days[28].centi_kwh == 0 && s.days[28].cents == 0);
  assert(s.days[27].centi_kwh == -1 && s.days[27].cents == -1);
  assert(s.days[26].centi_kwh == 200 && s.days[26].cents == -1);
  assert(s.days[25].centi_kwh == -1 && s.days[25].cents == 178);
  assert(s.days[20].centi_kwh == 123 && s.days[20].cents == 45);
  assert(s.days[0].centi_kwh == 111 && s.days[0].cents == 56);
  const Totals sum = totals(s, 30);
  assert(sum.count == 5 && sum.fee_count == 5);
  assert(sum.centi_kwh == 557 && sum.cents == 336);
  Data empty(R"({"DayValues":[]})");
  assert(!parse_series(empty.json, today - 1, &s));
  assert(totals(s, 30).count == 0);
  assert(!parse_series(data.json, -1, &s));
  assert(!parse_series(nullptr, today, &s));
  assert(!parse_series(data.json, today, nullptr));
}

void scoped_rows() {
  Data data(R"({"RoomID":"R1","meterId":42,"DayValues":[
    {"curDayTime":"2024-02-29","dayValue":"1.00","roomId":"R1","MeterID":"42"},
    {"curDayTime":"2024-02-29","dayValue":"9.00","roomId":"R2","MeterID":"42"},
    {"curDayTime":"2024-02-28","dayValue":"8.00","meterID":43}
  ],"orderInfoList":[]})");
  Series s{};
  History h{};
  assert(parse_series(data.json, today - 1, &s, "R1", "42"));
  assert(s.days[29].centi_kwh == 100 && totals(s, 30).count == 1);
  assert(!parse_series(data.json, today - 1, &s, "R2", "42"));
  assert(!parse_series(data.json, today - 1, &s, "R1", "042"));
  assert(!parse_history(data.json, today, "R1", "43", &h));
  assert(!parse_history(data.json, today, "", "42", &h));
  assert(!parse_history(data.json, today, "R1", nullptr, &h));
  assert(parse_history(data.json, today, "R1", "42", &h));
  assert(h.count == 0 && !h.truncated && !h.incomplete);
}

void charges() {
  Data data(R"({"orderInfoList":[
    {"orderTime":"2024-02-01 00:00","orderMoney":1.23,"orderState":"交易成功","orderFlag":"origin"},
    {"orderTime":"2024-01-31 23:59","orderMoney":99,"orderState":"交易成功","orderId":"too-old"},
    {"orderTime":"2024-03-02 00:01","orderMoney":"99","orderState":"成功","orderId":"future"},
    {"orderTime":"2024-02-28 01:10:05","orderMoney":"1.23","orderState":"成功","orderId":"one"},
    {"orderTime":"2024-03-01","orderMoney":2,"orderState":"已到账","orderId":"two"},
    {"orderTime":"2024-03-01 06:05:00","orderMoney":"0.01","orderState":"充值成功","orderTranJnl":"one"},
    {"orderTime":"2024-03-01 06:05:59","orderMoney":"0.02","orderState":"CREDITED","orderId":123},
    {"orderTime":"2024-03-01 06:05:59","orderMoney":"0.02","orderState":"CREDITED","orderId":"123"},
    {"orderTime":"2024/03/01 00:00","orderMoney":"3.40","orderState":"已完成","orderId":"midnight"},
    {"orderTime":"2024-03-01T07:01:02.000","orderMoney":"4.50","orderState":"SUCCESS","RoomID":"R1","MeterID":"M1","orderId":"latest"},
    {"orderTime":"2024-03-01 12:00","orderMoney":1,"orderState":"待支付"},
    {"orderTime":"2024-03-01 13:00","orderMoney":1,"orderState":"充值成功后退款"},
    {"orderTime":"2024-03-01 13:00","orderMoney":1,"orderState":"已充值","roomId":"R2"},
    {"orderTime":"2024-03-01 13:00","orderMoney":1,"orderState":"已充值","RoomID":"R1","meterId":"M2"},
    {"orderTime":"2024-03-01 24:00","orderMoney":1,"orderState":"已充值"},
    {"orderTime":"2024-03-01 10:50","orderMoney":"0.001","orderState":"已充值"},
    {"orderTime":"2024-03-01 10:50","orderMoney":0,"orderState":"已充值"},
    {"orderTime":"2024-03-01 10:50","orderMoney":12,"orderState":"UNKNOWN"},
    {"orderTime":"2024-03-01 10:50","orderMoney":12}
  ]})");
  History h{};
  assert(parse_history(data.json, today, "R1", "M1", &h));
  assert(h.end_day == today && h.count == 7 && !h.truncated && h.incomplete);
  assert(h.orders[0].day == today && h.orders[0].minute == 421 && h.orders[0].cents == 450);
  assert(h.orders[1].minute == 365 && h.orders[1].cents == 2);
  assert(h.orders[2].minute == 365 && h.orders[2].cents == 1);
  assert(h.orders[3].minute == 0 && h.orders[3].cents == 340);
  assert(h.orders[4].minute == 0xffff && h.orders[4].cents == 200);
  // A journal equal to a different day's order ID is not a duplicate.
  assert(h.orders[5].day == today - 2 && h.orders[5].cents == 123);
  assert(h.orders[6].day == today - 29 && h.orders[6].cents == 123);
  assert(!parse_history(nullptr, today, "R1", "M1", &h));
  assert(!h.count);
}

void school_history() {
  const int32_t end = calendar::day_number(2025, 12, 31);
  Data data(R"({"orderInfoList":[
    {"orderTime":"2024/12/31 23:59:59","orderState":"已下发","orderMoney":"5.00"},
    {"orderTime":"2025/1/1 0:00:00","orderState":"已下发","orderMoney":"3.00"},
    {"orderTime":"2025/3/2 7:10:11","orderState":"已下发","orderMoney":"4.01"},
    {"orderTime":"2025/12/31 8:15:00","orderState":"待支付","orderMoney":"9"},
    {"orderTime":"2025/12/31 8:16:00","orderState":"已退款","orderMoney":"9"},
    {"orderTime":"2025/12/31 8:17:00","orderState":"退款中","orderMoney":"9"}
  ]})");
  History h{};
  assert(parse_history(data.json, end, "R1", "M1", &h));
  assert(!h.count && !h.incomplete);
  assert(parse_history(data.json, end, "R1", "M1", &h, 365));
  assert(h.count == 2 && !h.incomplete && !h.truncated);
  assert(h.orders[0].day == calendar::day_number(2025, 3, 2));
  assert(h.orders[0].minute == 430 && h.orders[0].cents == 401);
  assert(h.orders[1].day == end - 364 && h.orders[1].cents == 300);
  assert(!payment_guard::credited_state("已下发"));
  assert(!payment_guard::credited("A20250101120000001", 300, "A20250101120000001",
                                  "", "", 300, "已下发"));
  assert(!parse_history(data.json, end, "R1", "M1", &h, 366));
  assert(!parse_history(data.json, end, "R1", "M1", &h, 0));
}

void incomplete_history() {
  const char *cases[] = {
    R"({"orderInfoList":[{"orderState":"新状态","orderMoney":5,"orderTime":"2024-03-01"}]})",
    R"({"orderInfoList":[{"orderState":"已下发","orderMoney":0,"orderTime":"2024-03-01"}]})",
    R"({"orderInfoList":[{"orderState":"已下发","orderMoney":5,"orderTime":"2024-02-30"}]})",
    R"({"orderInfoList":[{"orderState":"已下发后退款","orderMoney":5,"orderTime":"2024-03-01"}]})",
    R"({"orderInfoList":[null]})"
  };
  for (const auto *s : cases) {
    Data data(s);
    History h{};
    assert(parse_history(data.json, today, "R1", "M1", &h));
    assert(h.count == 0 && h.incomplete);
  }
}

void placeholder_journals() {
  Data data(R"({"orderInfoList":[
    {"orderTime":"2024/3/1 1:10:00","orderState":"已下发","orderMoney":1,"orderTranJnl":"0"},
    {"orderTime":"2024/3/1 1:11:00","orderState":"已下发","orderMoney":1,"orderTranJnl":0},
    {"orderTime":"2024/3/1 1:12:00","orderState":"已下发","orderMoney":1,"orderTranJnl":"000"},
    {"orderTime":"2024/3/1 1:13:00","orderState":"已下发","orderMoney":1,"orderTranJnl":"000"},
    {"orderTime":"2024/3/1 1:14:00","orderState":"已下发","orderMoney":1,"orderId":"A","orderTranJnl":"J"},
    {"orderTime":"2024/3/1 1:14:00","orderState":"已下发","orderMoney":1,"orderId":"B","orderTranJnl":"J"},
    {"orderTime":"2024/3/1 1:14:00","orderState":"已下发","orderMoney":1,"orderId":"B","orderTranJnl":"J"}
  ]})");
  History h{};
  assert(parse_history(data.json, today, "R1", "M1", &h));
  assert(h.count == 6 && !h.incomplete && !h.truncated);
}

void bounded_history() {
  Data data(R"({"orderInfoList":[]})");
  cJSON *rows = cJSON_GetObjectItem(data.json, "orderInfoList");
  for (int i = 0; i < kMaxOrders + 5; ++i) {
    cJSON *entry = cJSON_CreateObject();
    char timestamp[32];
    snprintf(timestamp, sizeof(timestamp), "2024-03-01 %02d:%02d:00", 10 + i / 60, i % 60);
    cJSON_AddStringToObject(entry, "orderTime", timestamp);
    cJSON_AddNumberToObject(entry, "orderMoney", 1);
    cJSON_AddNumberToObject(entry, "orderId", 100 + i);
    cJSON_AddNumberToObject(entry, "orderFlag", 1);
    cJSON_AddStringToObject(entry, "orderState", "SUCCESS");
    cJSON_AddItemToArray(rows, entry);
  }
  History h{};
  assert(parse_history(data.json, today, "R1", "M1", &h));
  assert(h.truncated && !h.incomplete && h.count == 64);
  for (int i = 0; i < kMaxOrders; ++i) {
    assert(h.orders[i].minute == 600 + kMaxOrders + 4 - i);
  }
}

void overlapping_ids() {
  Data data(R"({"orderInfoList":[
    {"orderTime":"2024/3/1 9:02:00","orderState":"成功","orderMoney":"1.00","orderId":"X"},
    {"orderTime":"2024-03-01 09:01:00","orderState":"成功","orderMoney":"1.00","orderTranJnl":"Y"},
    {"orderTime":"2024-03-01 09:00:00","orderState":"成功","orderMoney":"1.00","orderId":"X","orderTranJnl":"Y"},
    {"orderTime":"2024-03-01 09:02:00","orderState":"成功","orderMoney":"1.00","orderId":"Z"}
  ]})");
  History h{};
  assert(parse_history(data.json, today, "R1", "M1", &h));
  assert(h.count == 2 && h.orders[0].minute == 542 && h.orders[1].minute == 542);
}
}  // namespace

int main() {
  daily_rows();
  scoped_rows();
  charges();
  school_history();
  incomplete_history();
  placeholder_journals();
  bounded_history();
  overlapping_ids();
  puts("PASS usage dates, scope, 365-day history, dispatched vs credited, incomplete rows, duplicates and 64-order cap");
}
