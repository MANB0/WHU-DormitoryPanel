#pragma once

#include <stdint.h>
#include "usage_stats.h"

// Keep a small, non-sensitive classification for the panel. Never display
// a server-provided message or an authenticated URL verbatim.
enum class ElectricityError : uint8_t {
  kNone,
  kUnconfigured,
  kAuthentication,
  kNetwork,
  kInvalidData,
  kMeterUnresolved,
  kInvalidBalance,
  kRateLimited,
  kOther,
};

struct ElectricityData {
  float balance_yuan;
  float yesterday_kwh;  // NAN when yesterday's reading is unavailable.
  float arrears_yuan;
  char last_read[32];
  char fetched_at[32];
};

struct ElectricityResult {
  bool success;
  ElectricityError reason;
  ElectricityData data;
  char error[160];
};

// One read-only request per view, sharing the last verified balance scope.
// Results are drained even after leaving the page and invalidated on room change.
struct UsageResult {
  char room[32];
  bool history;
  bool success;
  ElectricityError reason;
  usage::Series series;
  usage::History orders;
};
ElectricityError electricity_start_usage(bool history);
bool electricity_usage_running();
bool electricity_take_usage(UsageResult *out);

enum class ElectricityLocationLevel : uint8_t {
  kAreas,
  kBuildings,
  kRooms,
};

struct ElectricityLocationItem {
  char id[32];
  char label[64];
  int16_t floor_begin;
  int16_t floor_count;
};

struct ElectricityLocationResult {
  bool success;
  ElectricityError reason;
  ElectricityLocationLevel level;
  uint16_t count;
  // Allocated to the exact platform response size, preferably in PSRAM.
  // Ownership transfers to the caller of electricity_take_location_result().
  ElectricityLocationItem *items;
  char error[160];
};

enum class ElectricityPaymentMethod : uint8_t {
  kWechat,
  kAlipay,
};

// Safe display categories only. order_uncertain remains the submission guard.
enum class PaymentIssue : uint8_t {
  kNone, kNetwork, kClock, kLogin, kMeter, kStyle, kBalance, kReadTime,
  kParameters, kRateLimited, kUnfinished, kSubmissionUnknown, kGateway, kQr,
};

struct ElectricityPaymentResult {
  bool success;
  // A school POST may already have reached the server. Never auto-retry it.
  bool order_uncertain;
  PaymentIssue issue;
  uint32_t generation;
  char room_id[32];
  ElectricityPaymentMethod method;
  uint32_t amount_cents;
  uint64_t created_at;
  float balance_before_yuan;
  char qr_text[384];
  char order_id[40];
  char error[192];
};

enum class ElectricityPaymentState : uint8_t {
  kWaitingForPayment,
  kChannelPaid,
  kCredited,
  kExpired,
  kQueryWarning,
  // The channel has confirmed payment, but the bounded automatic school-side
  // confirmation window ended without an exact matching credit record.
  kConfirmationPaused,
  // A reboot, update or timeout interrupted the channel session before payment
  // was confirmed. An explicit exact-order verification did not prove that
  // the school has credited it, so the channel step must remain unconfirmed.
  kVerificationPaused,
};

struct ElectricityPaymentStatus {
  ElectricityPaymentState state;
  // A later coalesced warning must still preserve an earlier channel success.
  bool channel_confirmed;
  uint32_t generation;
  char room_id[32];
  ElectricityPaymentMethod method;
  uint32_t amount_cents;
  uint64_t created_at;
  char order_id[40];
  char message[160];
};

void electricity_client_begin();
// Changes the room used by all future balance and payment requests. A room
// cannot be changed while another school-side operation is active.
bool electricity_set_room_id(const char *room_id);
bool electricity_can_change_room();

// Reads the same cascading location data used by the official web client.
// parent_id is an AreaID for buildings and an ArchitectureID for rooms.
// floor is used only for room queries.
bool electricity_start_location_query(ElectricityLocationLevel level,
                                      const char *parent_id = nullptr,
                                      int16_t floor = 0);
bool electricity_is_location_querying();
bool electricity_take_location_result(ElectricityLocationResult **result);
void electricity_release_location_result(ElectricityLocationResult *result);

bool electricity_start_fetch();
bool electricity_is_fetching();
// True while no school-side payment operation owns the school API. Channel
// polling (waiting for the user to pay) does not block an electricity refresh.
bool electricity_can_start_fetch();
bool electricity_take_result(ElectricityResult *result);

// Starts a real payment-order request. Call this only from an explicit user
// action after validating the amount on the UI.
bool electricity_start_payment(ElectricityPaymentMethod method,
                               uint32_t amount_cents);
bool electricity_is_payment_running();
uint32_t electricity_payment_cooldown_seconds();
bool electricity_take_payment_result(ElectricityPaymentResult *result);
bool electricity_take_payment_status(ElectricityPaymentStatus *status);

// Cancels the current background monitor. It does not cancel or refund the
// remote order; it only stops this panel from polling it.
void electricity_cancel_payment_monitor();

// Restores school-side credit confirmation only for an order whose payment
// channel had already been confirmed before reboot. Channel cookies and the
// original QR are intentionally not persisted. Set one_shot for the UI's
// explicit "check again" action after automatic confirmation has paused.
// Both recovery APIs require the original persisted room, which must still
// exactly match the room currently selected on the panel.
bool electricity_start_payment_recovery(ElectricityPaymentMethod method,
                                        uint32_t amount_cents,
                                        uint64_t created_at,
                                        const char *order_id,
                                        const char *room_id,
                                        float balance_before_yuan,
                                        bool one_shot = false);

// Explicitly verifies a persisted order whose payment-channel cookies were
// lost before confirmation (for example after a firmware update). This is
// never started automatically and does not mark the payment step complete
// unless an exact school-side order record is found.
bool electricity_start_interrupted_payment_verification(
    ElectricityPaymentMethod method, uint32_t amount_cents,
    uint64_t created_at, const char *order_id, const char *room_id,
    float balance_before_yuan);
