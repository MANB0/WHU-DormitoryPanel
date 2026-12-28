// Compile without NDEBUG. All fake timestamps are milliseconds.
#ifdef NDEBUG
#error Tests require assertions
#endif
#include <assert.h>
#include <stdio.h>
#include "../include/refresh_plan.h"
#include "../include/room_lists.h"

static unsigned released;
void electricity_release_location_result(ElectricityLocationResult *r) {
  assert(r);
  ++released;
  delete r;
}

static void refresh() {
  RefreshPlan p;
  uint32_t now = UINT32_MAX - 500;
  assert(!p.due(now));
  assert(p.idle_for(now, 10000));
  p.connected(now);
  assert(p.due(now));
  // No successful query at boot; retries must still happen, but not per tick.
  const uint32_t delays[] = {30000,  60000,  120000, 240000,
                             480000, 900000, 900000};
  for (uint32_t delay : delays) {
    p.started();
    assert(!p.idle_for(now, 10000));
    p.request(now);
    assert(!p.due(now));
    p.failure(now);
    assert(p.idle_for(now + delay - 10001, 10000));
    assert(!p.idle_for(now + delay - 10000, 10000));
    assert(!p.due(now + delay - 1));
    now += delay;
    assert(p.due(now));
  }
  p.started();
  p.success(now);
  assert(!p.due(now + RefreshPlan::kRegularMs - 1));
  now += RefreshPlan::kRegularMs;
  assert(p.due(now));
  p.started();
  p.failure(now);
  assert(!p.due(now + 29999));
  p.request(now + 3);
  assert(p.due(now + 3));
  p.started();
  p.connected(now + 10);
  p.failure(now + 11);
  assert(!p.due(now + 2010));
  assert(p.due(now + 2011));
  p.clear();
  p.started();
  p.failure(now, true);
  p.connected(now + 20);
  p.request(now + 50);
  assert(!p.due(now + 119999) && p.limited(now + 119999));
  assert(p.due(now + 120000) && !p.limited(now + 120000));
  p.started();
  p.failure(now, false, true);
  assert(!p.due(now + RefreshPlan::kRegularMs - 1));
  p.clear();
  assert(!p.due(now + RefreshPlan::kRegularMs));
  p.started();
  p.after_credit(now);
  assert(p.superseded());
  p.success(now + 5);
  assert(p.due(now + 5) && !p.superseded());
  p.started();
  p.after_credit(now + 5);
  p.failure(now + 10, true);
  assert(p.limited(now + 11) && p.due(now + 120010));
}

static void lists() {
  using namespace rooms;
  Key a, b, c, other;
  assert(!a.set(Level::kRooms, "", 1));
  assert(!a.set(Level::kRooms, "block", 0));
  assert(!a.set(Level::kBuildings, "12345678901234567890123456789012"));
  assert(a.set(Level::kRooms, "block", -1));
  assert(b.set(Level::kRooms, "block", 1));
  assert(c.set(Level::kRooms, "another", 1));
  assert(other.set(Level::kBuildings, "block"));
  assert(!(a == b) && !(b == c) && !(other == b));
  const uint32_t start = UINT32_MAX - 50;
  Requests r;
  r.select(a, start, 180);
  assert(!r.ready(start + 179) && r.ready(start + 180));
  r.started();
  r.select(b, start + 190, 0);
  assert(!r.ready(start + 190));
  assert(!r.completed() && r.ready(start + 190));
  r.started();
  r.cancel();
  assert(!r.completed() && !r.pending);
  r.select(c, 500, 0);
  r.started();
  assert(r.completed() && !r.pending);
  Item options[] = {{"01", "101", 0, 0}, {"02", "101", 0, 0}};
  assert(selection(options, 2, "02") == 2);
  assert(!selection(options, 2, "101") && !selection(options, 2, ""));
  Cache<2> cache;
  const uint64_t now = UINT32_MAX - 1;
  cache.put(a, new List{}, now);
  cache.put(b, new List{}, now + 1);
  assert(cache.find(a, now + 2));
  cache.put(c, new List{}, now + 3);
  assert(released == 1 && !cache.find(b, now + 4));
  assert(cache.find(a, now + Cache<2>::kLifetimeMs - 1));
  assert(!cache.find(a, now + Cache<2>::kLifetimeMs));
  cache.put(a, new List{}, now + Cache<2>::kLifetimeMs);
  assert(released == 2);
  cache.clear();
  assert(!cache.find(c, now + Cache<2>::kLifetimeMs));
  assert(released == 4);
}

int main() {
  refresh();
  lists();
  puts("Refresh, request ordering and room caches: PASS");
}
