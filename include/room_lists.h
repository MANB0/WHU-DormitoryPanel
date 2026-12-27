#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef ARDUINO
#include <esp_heap_caps.h>
#endif

#include "electricity_client.h"

namespace rooms {
using Level = ElectricityLocationLevel;
using Item = ElectricityLocationItem;
using List = ElectricityLocationResult;

// LVGL's dropdown and its popup borrow the same text. Give each of the three
// widgets a stable address for as long as the UI exists. This also keeps
// long lists out of LVGL's shared 128 KiB allocation pool.
constexpr size_t kTextLimit = 12 * 1024;
inline char *dropdown_text(Level level) {
  const unsigned index = static_cast<unsigned>(level);
  if (index >= 3) return nullptr;
#ifdef ARDUINO
  static char *text[3]{};
  if (!text[index]) {
    text[index] = static_cast<char *>(heap_caps_malloc(
        kTextLimit + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
#else
  static char text[3][kTextLimit + 1]{};
#endif
  return text[index];
}

// The UI has only one network request in progress. Each new selection replaces
// the desired key; a completion must still match before it may update the UI.
struct Key {
  Level level = Level::kAreas;
  char parent[sizeof(Item::id)]{};
  int16_t floor = 0;

  bool set(Level next, const char *id = "", int16_t value = 0) {
    if (!id || strlen(id) >= sizeof(parent) ||
        (next != Level::kAreas && !*id) || (next == Level::kRooms && !value)) {
      return false;
    }
    level = next;
    strcpy(parent, next == Level::kAreas ? "" : id);
    floor = next == Level::kRooms ? value : 0;
    return true;
  }

  bool operator==(const Key &other) const {
    return level == other.level && floor == other.floor &&
           strcmp(parent, other.parent) == 0;
  }
};

struct Requests {
  Key wanted;
  Key flight;
  bool pending = false;
  bool active = false;
  uint32_t selected_at = 0;
  uint32_t delay_ms = 0;

  void select(const Key &key, uint32_t now, uint32_t delay) {
    wanted = key;
    pending = true;
    selected_at = now;
    delay_ms = delay;
  }
  void cancel() { pending = false; }
  bool ready(uint32_t now) const {
    return pending && !active && now - selected_at >= delay_ms;
  }
  void started() {
    flight = wanted;
    active = true;
  }
  bool completed() {
    const bool current = active && pending && flight == wanted;
    active = false;
    if (current) pending = false;
    return current;
  }
};

// Cache owns whole PSRAM-backed responses; the UI borrows their item arrays.
// Each level has independent slots, so inserting rooms cannot invalidate the
// area/building dropdown. Only replace a level after clearing its UI selection.
template <size_t Slots>
class Cache {
 public:
  static_assert(Slots > 0, "At least one slot is required");
  static constexpr uint64_t kLifetimeMs = 6ULL * 60 * 60 * 1000;
  Cache() = default;
  Cache(const Cache &) = delete;
  Cache &operator=(const Cache &) = delete;
  ~Cache() { clear(); }

  List *find(const Key &key, uint64_t now) {
    for (auto &slot : entries_) {
      if (slot.list && slot.key == key && now - slot.saved < kLifetimeMs) {
        slot.used = now;
        return slot.list;
      }
    }
    return nullptr;
  }

  void put(const Key &key, List *list, uint64_t now) {
    Entry *victim = &entries_[0];
    for (auto &slot : entries_) {
      if (slot.list && slot.key == key) {
        victim = &slot;
        break;
      }
      if (!slot.list || (victim->list && slot.used < victim->used))
        victim = &slot;
    }
    if (victim->list) electricity_release_location_result(victim->list);
    victim->list = list;
    victim->key = key;
    victim->used = victim->saved = now;
  }

  void clear() {
    for (auto &slot : entries_) {
      if (slot.list) electricity_release_location_result(slot.list);
      slot.list = nullptr;
    }
  }

 private:
  struct Entry {
    Key key;
    List *list = nullptr;
    uint64_t saved = 0;
    uint64_t used = 0;
  };
  Entry entries_[Slots];
};

// Zero is always the explicit "please choose" entry, never a real address.
// Never substitute a room with the same label or a different first entry.
inline uint16_t selection(const Item *items, uint16_t count, const char *id) {
  if (id && *id) {
    for (uint16_t i = 0; i < count; ++i) {
      if (strcmp(id, items[i].id) == 0) return i + 1;
    }
  }
  return 0;
}
}  // namespace rooms
