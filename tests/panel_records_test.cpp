#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include "panel_records.h"

int main() {
  using namespace panel_records;
  Room room{};
  assert(!room.valid());
  assert(copy(room.area, "Area") && copy(room.area_id, "A1"));
  assert(copy(room.building, "Building") && copy(room.building_id, "B1"));
  assert(copy(room.name, "301") && copy(room.id, "R1"));
  assert(!room.valid());
  room.floor = -1;
  assert(room.valid());
  assert(!copy(room.area, "Area\n2") && !room.valid());
  memset(room.area, 'X', sizeof(room.area));
  assert(!room.valid());
  assert(!copy(room.id, "01234567890123456789012345678901"));
  Reading last{};
  assert(copy(last.room, "R1"));
  last.value.balance_yuan = -1.50f;
  last.value.yesterday_kwh = NAN;
  assert(last.valid("R1") && !last.valid("R2"));
  last.value.balance_yuan = NAN;
  assert(!last.valid("R1"));
  last.value.balance_yuan = 1;
  memset(last.value.last_read, 'X', sizeof(last.value.last_read));
  assert(!last.valid("R1"));

  PaidFollowUp follow{};
  follow.checked_at = UINT32_MAX - 999;
  assert(!follow.due(13999) && follow.due(14000));
  ++follow.retries;
  assert(!follow.due(43999) && follow.due(44000));
  ++follow.retries;
  assert(!follow.due(118999) && follow.due(119000));
  ++follow.retries;
  assert(!follow.pending() && !follow.due(999999));
  follow = {};
  follow.observe(NAN, 10, 1000);
  follow.observe(10, 10, 1);
  follow.observe(10, 20, 2000);
  follow.observe(20, 10, 1000);
  assert(!follow.balance_increased);
  follow.observe(19.99f, 20, 1);
  assert(follow.balance_increased && !follow.pending());
  follow = {};
  follow.observe(-1.25f, 11.09f, 1234);
  assert(follow.balance_increased);

  Order order{};
  order.method = ElectricityPaymentMethod::kAlipay;
  order.cents = 1234;
  order.progress = Progress::kUncertain;
  assert(copy(order.room, "R1"));
  assert(order.matches_room("R1") && !order.verifiable("R1"));
  order.created_at = 1780000000;
  assert(copy(order.id, "A20260101010101001"));
  assert(!order.verifiable("R1"));
  for (Progress state : {Progress::kPending, Progress::kChannelPaid}) {
    order.progress = state;
    assert(order.verifiable("R1") && !order.verifiable("R2"));
  }
  order.method = static_cast<ElectricityPaymentMethod>(255);
  assert(!order.verifiable("R1"));
  order.method = ElectricityPaymentMethod::kWechat;
  memset(order.id, 'X', sizeof(order.id));
  assert(!order.verifiable("R1"));

  const uint32_t start = UINT32_MAX - 400;
  assert(seconds_left(50, 50, start, start + 3500, 60) == 57);
  assert(seconds_left(50, 53, start, start + 100, 60) == 57);
  assert(!seconds_left(50, 49, start, start + 10, 60));
  assert(!seconds_left(50, 110, start, start + 10, 60));
  assert(!seconds_left(50, 60, start, start + 60000, 60));
  puts("NVS record validation, room isolation and QR clocks: PASS");
}
