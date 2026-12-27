// Included inside the UI namespace after the shared panel helpers.
// LVGL owns this view. Workers exchange plain records and never touch widgets.
#pragma once
namespace usage_view {

constexpr int kRows = 5;
constexpr int kPlotLeft = 69, kPlotWidth = 378;
constexpr uint32_t kCyan = 0x54D9DF;
constexpr uint32_t kRule = 0x34445B;

struct DailyCache {
  char room[32];
  usage::Series data;
};

struct State {
  DailyCache daily{};
  usage::History orders{};
  float yuan = NAN;
  int32_t today = -1;
  uint32_t last_check = 0;
  uint32_t last_balance = 0;
  uint32_t next_allowed[2]{};
  uint32_t last_attempt[2]{};
  ElectricityError error[2]{};
  bool balance_ready = false;
  bool save_daily = false;
  bool restored = false;
  bool history = false;
  bool online = false;
  bool wanted = false;
  bool dirty = true;
  bool received_credit = false;
  bool summary_visible = false;
  bool retry_after_balance[2]{};
  uint32_t history_at = 0;
  bool history_stale = false;
  int span = 7;
  int selected = usage::kDays - 1;
  int page = 0;
} state;

lv_obj_t *screen = nullptr, *back = nullptr, *toggle = nullptr, *update = nullptr;
lv_obj_t *week = nullptr, *month = nullptr, *prev = nullptr, *next = nullptr;
bool pending = false;
bool pending_history = false;
bool discard = false;

bool has_data() {
  return state.history ? state.orders.end_day > 0 : state.daily.data.end_day > 0;
}

bool daily_current() {
  return state.today > 0 && state.daily.data.end_day == state.today - 1;
}

bool history_current() {
  return state.today > 0 && state.orders.end_day == state.today &&
         !state.received_credit && !state.history_stale;
}

bool current() {
  return state.history ? history_current() : daily_current();
}

void request_if_needed() {
  state.wanted = !current() && !(pending && pending_history == state.history && !discard);
  state.dirty = true;
}

void balance(float yuan, bool fresh) {
  if (fresh) {
    // A top-up made elsewhere may appear first in the regular balance read.
    if (state.orders.end_day && isfinite(state.yuan) && yuan > state.yuan + 0.004f)
      state.history_stale = true;
    state.retry_after_balance[0] = state.retry_after_balance[1] = false;
  }
  state.yuan = yuan;
  state.balance_ready = fresh;
  state.last_balance = millis();
  state.dirty = true;
  if (fresh && screen && lv_scr_act() == screen && !current()) request_if_needed();
}

void reset_room() {
  state = State{};
  // The worker may be completing a read for the old room.
  discard = pending;
}

void credited() {
  state.received_credit = true;
  state.balance_ready = false;
  state.retry_after_balance[1] = false;
  if (pending && pending_history) discard = true;
  state.dirty = true;
}

void restore() {
  if (state.restored || electricity_room.room_id.isEmpty()) return;
  state.restored = true;
  Preferences prefs;
  if (!prefs.begin("electricity", true)) return;
  DailyCache saved{};
  const bool read = read_record(prefs, "daily1", &saved);
  prefs.end();
  if (!read || !panel_records::field(saved.room) ||
      strcmp(saved.room, electricity_room.room_id.c_str()) ||
      saved.data.end_day < 19000 || saved.data.end_day > 100000 ||
      (state.today > 0 && saved.data.end_day >= state.today)) return;
  for (const auto &d : saved.data.days)
    if (d.centi_kwh < -1 || d.cents < -1) return;
  state.daily = saved;
}

void accept(const UsageResult &r) {
  if (discard || electricity_room.room_id != r.room) return;
  state.dirty = true;
  state.error[r.history] = r.success ? ElectricityError::kNone : r.reason;
  state.retry_after_balance[r.history] = !r.success;
  state.last_attempt[r.history] = millis();
  state.next_allowed[r.history] = r.success ? 5000UL :
      r.reason == ElectricityError::kRateLimited ? 120000UL : 5000UL;
  if (!r.success) return;
  if (r.history) {
    // Do not put transaction details, order numbers or payment identities in NVS.
    // Keep an already checked continuation across same-day automatic reads.
    const auto prior = state.orders.prior;
    state.orders = r.orders;
    if (!state.orders.count && !state.orders.prior.as_of &&
        prior.as_of == state.orders.end_day && !state.received_credit)
      state.orders.prior = prior;
    state.history_at = millis();
    state.history_stale = false;
    state.received_credit = false;
    state.page = 0;
  } else {
    if (state.daily.data.end_day != r.series.end_day) state.selected = usage::kDays - 1;
    const bool changed = memcmp(&r.series, &state.daily.data, sizeof(r.series)) != 0;
    state.daily.data = r.series;
    if (changed && panel_records::copy(state.daily.room, r.room))
      state.save_daily = true;
  }
}

// Small, allocation-free primitives. One plot replaces 30 button/label pairs.
struct Canvas {
  lv_draw_ctx_t *ctx;

  void box(int x, int y, int w, int h, uint32_t fill, int radius = 0) {
    lv_area_t a;
    lv_area_set(&a, x, y, x + w - 1, y + h - 1);
    lv_draw_rect_dsc_t style;
    lv_draw_rect_dsc_init(&style);
    style.bg_color = color(fill);
    style.bg_opa = LV_OPA_COVER;
    style.radius = radius;
    lv_draw_rect(ctx, &style, &a);
  }

  void text(int x, int y, int w, const char *s, uint32_t ink = kThemeText,
            const lv_font_t *font = &ui_font_cn_16,
            lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
    lv_area_t a;
    lv_area_set(&a, x, y, x + w - 1, y + font->line_height - 1);
    lv_draw_label_dsc_t style;
    lv_draw_label_dsc_init(&style);
    style.font = font;
    style.align = align;
    style.color = color(ink);
    style.flag = LV_TEXT_FLAG_FIT;
    lv_draw_label(ctx, &style, &a, s, nullptr);
  }

  void center(int x, int y, int w, const char *s, uint32_t ink = kThemeText,
              const lv_font_t *font = &ui_font_cn_16) {
    text(x, y, w, s, ink, font, LV_TEXT_ALIGN_CENTER);
  }
};

void quantity(char *buf, size_t size, int64_t value, const char *suffix = "") {
  if (value < 0) strlcpy(buf, "--", size);
  else snprintf(buf, size, "%.2f%s", value / 100.0, suffix);
}

void short_date(int32_t day, char *out) {
  char date[11]{};
  usage::date_text(day, date);
  if (!*date) { strlcpy(out, "--", 6); return; }
  date[7] = '/';
  strlcpy(out, date + 5, 6);
}

int remaining_days() {
  if (!daily_current() || !state.balance_ready || !state.online ||
      *lv_label_get_text(balance_status_label) || millis() - state.last_balance >= 3600000UL)
    return -1;
  return usage::estimated_days(state.daily.data, state.yuan);
}

// The card is one hit target. Numeric values and their units are drawn on
// the same baseline without maintaining a second set of label objects.
void summary_metric(Canvas &c, int center, const char *title, const char *value,
                    const char *unit, uint32_t ink) {
  c.center(center - 72, 261, 144, title, kThemeTextMuted);
  const bool missing = value[0] == '-';
  const auto *font = strlen(value) <= 7 ? &lv_font_montserrat_20 : &lv_font_montserrat_16;
  const int width = lv_txt_get_width(value, strlen(value), font, 0, LV_TEXT_FLAG_NONE);
  const int left = center - (width + (missing ? 0 : 21)) / 2;
  c.text(left, 287, width + 2, value, missing ? kThemeTextSubtle : ink, font);
  if (!missing) c.text(left + width + 5, 289, 18, unit, ink);
}

void draw_summary(lv_event_t *event) {
  Canvas c{lv_event_get_draw_ctx(event)};
  c.box(32, 234, 4, 8, kCyan, 1);
  c.box(39, 230, 4, 12, kCyan, 1);
  c.box(46, 226, 4, 16, kCyan, 1);
  c.text(58, 225, 72, "用电统计", kCyan);
  c.center(429, 226, 26, LV_SYMBOL_RIGHT, kCyan, &lv_font_montserrat_16);
  c.box(32, 253, 416, 1, 0x2A4B60);
  c.box(159, 267, 1, 40, 0x2A4B60);

  usage::ChargeAverages avg{-1, -1};
  char buf[64];
  const auto &prior = state.orders.prior;
  const auto &latest = state.orders.count ? state.orders.orders[0] : prior.last;
  const bool known = history_current() &&
      (state.orders.count || (prior.as_of == state.today && latest.cents > 0));
  if (known) {
    char date[6], clock[8]{}, amount[24];
    short_date(latest.day, date);
    if (latest.minute < 1440)
      snprintf(clock, sizeof(clock), " %02d:%02d", latest.minute / 60, latest.minute % 60);
    quantity(amount, sizeof(amount), latest.cents, " 元");
    snprintf(buf, sizeof(buf), "上次充值  %s%s    %s", date, clock, amount);
    c.text(126, 225, 295, buf, kThemeTextMuted, &ui_font_cn_16, LV_TEXT_ALIGN_RIGHT);
    avg = usage::since_charge_averages(state.daily.data, latest, state.today, &prior);
  } else {
    const bool failed = state.error[1] != ElectricityError::kNone;
    const char *msg = electricity_room.room_id.isEmpty() ? "请先设置房间" :
        history_current() ? (prior.as_of == state.today ? "近 120 天无到账记录" :
                                                           "近 30 天无到账记录") :
        !state.online ? "离线" :
        (pending && !discard) ? "更新中" :
        failed ? "充值记录更新失败" : "等待更新";
    c.text(131, 225, 290, msg, kThemeTextMuted, &ui_font_cn_16, LV_TEXT_ALIGN_RIGHT);
  }
  int days = remaining_days();
  if (days < 0) strlcpy(buf, "--", sizeof(buf));
  else snprintf(buf, sizeof(buf), "%d", days);
  summary_metric(c, 88, "预计可用", buf, "天", kCyan);
  if (known && latest.day >= state.today - 1) {
    c.center(162, 262, 298, "充值后日均用量和电费", kThemeTextMuted);
    c.center(162, 288, 298, "暂无完整日数据", kThemeTextSubtle);
    return;
  }
  c.box(314, 267, 1, 40, 0x2A4B60);
  quantity(buf, sizeof(buf), avg.centi_kwh);
  summary_metric(c, 237, "充值后日均用量", buf, "度", kThemeText);
  quantity(buf, sizeof(buf), avg.cents);
  summary_metric(c, 388, "充值后日均电费", buf, "元", kThemeText);
}

void draw_plot(Canvas &c) {
  const auto &s = state.daily.data;
  const int first = usage::kDays - state.span;
  const int step = kPlotWidth / state.span;
  const int bottom = 257, height = 102;
  int32_t peak = 0;
  for (int i = first; i < usage::kDays; ++i)
    if (s.days[i].centi_kwh > peak) peak = s.days[i].centi_kwh;
  // An even whole-kWh ceiling leaves enough space for the half-scale tick.
  const int64_t top = ((int64_t(peak > 0 ? peak : 1) + 199) / 200) * 200;
  char buf[32];
  for (int tick = 0; tick < 3; ++tick) {
    const int y = bottom - tick * height / 2;
    c.box(kPlotLeft, y, kPlotWidth, 1, kRule);
    snprintf(buf, sizeof(buf), "%ld", long(top / 200 * tick));
    c.text(23, y - 8, 36, buf, kThemeTextSubtle, &lv_font_montserrat_14,
           LV_TEXT_ALIGN_RIGHT);
  }
  for (int j = 0; j < state.span; ++j) {
    const int i = first + j;
    const int x = kPlotLeft + (2 * j + 1) * kPlotWidth / (2 * state.span);
    const bool selected = i == state.selected;
    const int w = state.span == 7 ? 27 : 8;
    const int32_t value = s.days[i].centi_kwh;
    if (selected) c.box(x - step / 2 + 1, bottom - height, step - 2, height, 0x233D50, 4);
    if (value < 0) {
      c.box(x - 3, bottom - 6, 6, 2, kThemeTextSubtle, 1);
    } else {
      const int h = int((int64_t(value) * height + top / 2) / top);
      const int bar = h < 2 ? 2 : h;
      c.box(x - w / 2, bottom - bar, w, bar, selected ? kCyan : 0x358DD0,
            state.span == 7 ? 5 : 2);
    }
    if (state.span == 7 || j == 0 || j == 29 || j == 7 || j == 14 || j == 21) {
      short_date(s.end_day - state.span + 1 + j, buf);
      c.center(x - 25, bottom + 8, 50, buf, selected ? kCyan : kThemeTextMuted,
               &lv_font_montserrat_14);
    }
  }
  const auto &d = s.days[state.selected];
  short_date(s.end_day - usage::kDays + 1 + state.selected, buf);
  c.center(81, 306, 75, buf, kCyan, &lv_font_montserrat_16);
  quantity(buf, sizeof(buf), d.centi_kwh, " 度");
  c.center(157, 304, 120, buf);
  quantity(buf, sizeof(buf), d.cents, " 元");
  c.center(279, 304, 119, buf);
}

void draw_daily(Canvas &c) {
  const auto &s = state.daily.data;
  const usage::Totals range = usage::totals(s, state.span);
  const int n = usage::month_days(s.end_day + 1);
  const usage::Totals m = usage::totals(s, n);
  char buf[64];
  c.text(32, 80, 110, "用电量 (度)", kThemeTextMuted);
  c.text(148, 80, 112, "电费 (元)", kThemeTextMuted);
  quantity(buf, sizeof(buf), range.count == state.span ? range.centi_kwh : -1);
  c.text(32, 105, 114, buf, kThemeText, strlen(buf) < 7 ? &lv_font_montserrat_28 : &lv_font_montserrat_20);
  quantity(buf, sizeof(buf), range.fee_count == state.span ? range.cents : -1);
  c.text(148, 105, 114, buf, kThemeText, strlen(buf) < 7 ? &lv_font_montserrat_28 : &lv_font_montserrat_20);
  draw_plot(c);
  c.box(16, 350, 448, 116, kThemeSurface, 15);
  c.box(164, 366, 1, 46, kRule);
  c.box(314, 366, 1, 46, kRule);
  c.center(18, 362, 145, "本月累计", kThemeTextMuted);
  c.center(165, 362, 148, "日均用量", kThemeTextMuted);
  c.center(315, 362, 147, "预计可用", kThemeTextMuted);
  quantity(buf, sizeof(buf), current() && n && m.count == n ? m.centi_kwh : -1, " 度");
  c.center(18, 389, 145, buf);
  quantity(buf, sizeof(buf), range.count == state.span ?
              (range.centi_kwh + state.span / 2) / state.span : -1, " 度");
  c.center(165, 389, 148, buf);
  const int days = remaining_days();
  if (days < 0) strlcpy(buf, "--", sizeof(buf));
  else snprintf(buf, sizeof(buf), "%d 天", days);
  c.center(315, 389, 147, buf, days < 0 ? kThemeTextMuted : kCyan);
  c.box(32, 421, 416, 1, kRule);
  char date[6];
  short_date(s.end_day, date);
  const char *note = range.count < state.span || range.fee_count < state.span ?
      "部分日期缺少数据" : "按近 7 天日均电费估算";
  snprintf(buf, sizeof(buf), "截至 %s   ·   %s", date, note);
  c.center(22, 432, 436, buf, kThemeTextSubtle);
}
void draw_history(Canvas &c) {
  const auto &log = state.orders;
  char buf[64];
  int64_t total = 0;
  for (int i = 0; i < log.count; ++i) total += log.orders[i].cents;
  snprintf(buf, sizeof(buf), log.truncated ? "最近 %u 笔已到账" : "近 30 天已到账  ·  %u 笔",
           unsigned(log.count));
  c.text(34, 86, 223, buf, kThemeTextMuted);
  quantity(buf, sizeof(buf), total, " 元");
  c.text(257, 86, 187, buf, kCyan, &ui_font_cn_16, LV_TEXT_ALIGN_RIGHT);
  c.box(33, 122, 414, 1, kRule);
  if (log.count == 0) c.center(32, 240, 416, "暂无已到账记录", kThemeTextMuted);
  for (int row = 0; row < kRows; ++row) {
    const int i = state.page * kRows + row;
    if (i >= log.count) break;
    const auto &order = log.orders[i];
    const int y = 141 + row * 54;
    char date[11];
    usage::date_text(order.day, date);
    c.box(36, y + 6, 8, 8, kCyan, 4);
    c.text(58, y, 120, date, kThemeText, &lv_font_montserrat_16);
    if (order.minute < 1440) {
      snprintf(buf, sizeof(buf), "%02d:%02d", order.minute / 60, order.minute % 60);
      c.text(184, y, 70, buf, kThemeTextSubtle, &lv_font_montserrat_16);
    }
    quantity(buf, sizeof(buf), order.cents, " 元");
    c.text(257, y - 2, 186, buf, kThemeText, &ui_font_cn_16, LV_TEXT_ALIGN_RIGHT);
    if (row < kRows - 1 && i + 1 < log.count) c.box(58, y + 35, 385, 1, kRule);
  }
  char date[6];
  short_date(log.end_day, date);
  const int pages = log.count ? (log.count + kRows - 1) / kRows : 1;
  snprintf(buf, sizeof(buf), "截至 %s    ·    %d / %d", date, state.page + 1, pages);
  c.center(94, 425, 292, buf, kThemeTextMuted);
}

const char *notice() {
  if (electricity_room.room_id.isEmpty()) return "未设置";
  if (!state.online) return "离线";
  if (pending && pending_history == state.history && !discard) return "更新中";
  if (state.wanted && electricity_is_payment_running()) return "缴费中";
  if (state.wanted) return "等待中";
  if (state.error[state.history] == ElectricityError::kRateLimited) return "稍后重试";
  if (state.error[state.history] != ElectricityError::kNone) return "更新失败";
  if (has_data() && !current()) return "旧数据";
  return "";
}

void draw(lv_event_t *event) {
  Canvas c{lv_event_get_draw_ctx(event)};
  c.text(104, 23, 84, state.history ? "充值记录" : "用电统计");
  const bool busy = state.wanted || (pending && pending_history == state.history && !discard);
  c.center(180, 23, 88, notice(), busy && state.online ? kThemeInfo : kThemeWarning);
  c.box(16, 68, 448, state.history ? 331 : 273, kThemeSurface, 15);
  if (!has_data()) {
    const auto error = state.error[state.history];
    const char *msg = electricity_room.room_id.isEmpty() ? "请先设置房间" :
        !state.online ? "请联网后重试" :
        electricity_is_payment_running() ? "缴费后更新" :
        error == ElectricityError::kAuthentication ? "请先返回刷新电费" :
        error != ElectricityError::kNone ? query_error_text(error) :
        "数据加载中";
    c.center(32, 213, 416, msg, kThemeTextMuted);
    return;
  }
  if (state.history) draw_history(c);
  else draw_daily(c);
}

bool cooling_down() {
  const int i = state.history;
  return millis() - state.last_attempt[i] < state.next_allowed[i];
}

void enable_arrows(bool daily) {
  set_button_enabled(prev, daily ? state.selected > usage::kDays - state.span : state.page > 0);
  set_button_enabled(next, daily ? state.selected < usage::kDays - 1 :
                     (state.page + 1) * kRows < state.orders.count);
}

void refresh_controls() {
  if (!screen || !state.dirty) return;
  state.dirty = false;
  const char *title = state.history ? "用电统计" : "充值记录";
  if (strcmp(lv_label_get_text(lv_obj_get_child(toggle, 0)), title))
    set_button_text(toggle, title);
  const bool ready = has_data();
  const bool daily = ready && !state.history;
  for (auto *o : {week, month}) {
    if (daily) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    if ((o == week) == (state.span == 7)) lv_obj_add_state(o, LV_STATE_CHECKED);
    else lv_obj_clear_state(o, LV_STATE_CHECKED);
  }
  const bool pages = state.orders.count > kRows;
  for (auto *o : {prev, next}) {
    if (daily || (state.history && pages)) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(o, o == prev ? 28 : 394, daily ? 292 : 413);
  }
  enable_arrows(daily);
  set_button_enabled(update, !electricity_room.room_id.isEmpty() && state.online &&
                     !state.wanted && !(pending && pending_history == state.history) &&
                     !cooling_down());
  lv_obj_invalidate(screen);
}

void select_day(int i) {
  if (i == state.selected) return;
  state.selected = i;
  enable_arrows(true);
  // Only the plot and selected day's details change during a drag.
  const lv_area_t plot{44, 154, 467, 288};
  const lv_area_t details{86, 294, 393, 338};
  lv_obj_invalidate_area(screen, &plot);
  lv_obj_invalidate_area(screen, &details);
}

void pressed(lv_event_t *) {
  if (state.history || !has_data() || !lv_indev_get_act()) return;
  lv_point_t p;
  lv_indev_get_point(lv_indev_get_act(), &p);
  if (p.y < 146 || p.y > 287 || p.x < kPlotLeft || p.x >= kPlotLeft + kPlotWidth) return;
  select_day(usage::kDays - state.span + (p.x - kPlotLeft) * state.span / kPlotWidth);
}

void click(lv_event_t *e) {
  lv_obj_t *target = lv_event_get_target(e);
  if (target == back) {
    state.wanted = false;
    load_screen(electricity_screen);
    return;
  }
  if (target == toggle) {
    state.history = !state.history;
    state.page = 0;
    request_if_needed();
  } else if (target == update) {
    if (cooling_down()) return;
    state.error[state.history] = ElectricityError::kNone;
    state.wanted = true;
  } else if (target == week || target == month) {
    state.span = target == week ? 7 : 30;
    if (state.selected < usage::kDays - state.span) state.selected = usage::kDays - 1;
  } else if (target == prev || target == next) {
    const int delta = target == next ? 1 : -1;
    if (state.history) state.page = constrain(state.page + delta, 0,
        state.orders.count ? (state.orders.count - 1) / kRows : 0);
    else {
      select_day(constrain(state.selected + delta, usage::kDays - state.span, usage::kDays - 1));
      return;
    }
  }
  state.dirty = true;
  refresh_controls();
}

lv_obj_t *button(const char *label, int x, int y, int w) {
  auto *o = make_button(screen, label, x, y, w, 44, false);
  lv_obj_add_event_cb(o, click, LV_EVENT_CLICKED, nullptr);
  return o;
}

void create() {
  screen = lv_obj_create(nullptr);
  lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(screen, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(screen, color(kThemeBackground), LV_PART_MAIN);
  lv_obj_add_event_cb(screen, draw, LV_EVENT_DRAW_MAIN, nullptr);
  lv_obj_add_event_cb(screen, pressed, LV_EVENT_PRESSED, nullptr);
  lv_obj_add_event_cb(screen, pressed, LV_EVENT_PRESSING, nullptr);
  back = button("返回", 16, 12, 74);
  toggle = button("充值记录", 360, 12, 104);
  update = button("更新", 274, 12, 78);
  week = button("近 7 天", 272, 85, 82);
  month = button("近 30 天", 359, 85, 91);
  style_selectable_button(week);
  style_selectable_button(month);
  prev = button(LV_SYMBOL_LEFT, 28, 292, 58);
  next = button(LV_SYMBOL_RIGHT, 394, 292, 58);
  for (auto *o : {prev, next}) {
    lv_obj_set_style_text_font(lv_obj_get_child(o, 0), &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, color(0x293A51), LV_PART_MAIN);
  }
}

void open(lv_event_t *) {
  if (payment_dialog != PaymentDialog::kNone || payment_keyboard_is_visible() ||
      local_payment_stage != LocalPaymentStage::kNone) return;
  if (electricity_room.room_id.isEmpty()) {
    load_screen(electricity_room_screen);
    begin_room_edit(false);
    return;
  }
  if (!screen) create();
  state.history = false;
  state.today = usage::beijing_day(time(nullptr));
  state.online = wifi_ready();
  state.last_check = millis();
  state.selected = usage::kDays - 1;
  restore();
  request_if_needed();
  refresh_controls();
  load_screen(screen);
}

bool can_read(uint32_t now) {
  return !pending && state.online && state.today > 0 &&
      electricity_refresh.idle_for(now, 10000) && !electricity_refresh.limited(now) &&
      !electricity_is_fetching() && !electricity_is_payment_running() &&
      !electricity_is_location_querying() && !payment_recovery_pending &&
      !payment_cancel_pending && !payment_check_pending &&
      payment_dialog == PaymentDialog::kNone && !payment_keyboard_is_visible() &&
      local_payment_stage == LocalPaymentStage::kNone;
}

void start_read(bool history, bool manual = false) {
  state.dirty = true;
  const bool lookback = history && (manual || state.orders.prior.as_of != state.today);
  state.error[history] = electricity_start_usage(history, lookback);
  if (state.error[history] == ElectricityError::kNone) {
    pending = true;
    pending_history = history;
  } else {
    state.retry_after_balance[history] = true;
  }
}

void poll_summary(uint32_t now) {
  // Keep the ordinary balance and the keypad independent of both GETs.
  // Drain one result before starting the other; do not loop on a failed GET.
  const bool limited = state.error[0] == ElectricityError::kRateLimited &&
                       now - state.last_attempt[0] < state.next_allowed[0];
  if (!limited && state.balance_ready && !electricity_room.room_id.isEmpty() &&
      (!daily_current() || !history_current()) && can_read(now)) {
    for (bool history : {false, true}) {
      if (history ? history_current() : daily_current()) continue;
      if (state.retry_after_balance[history] ||
          now - state.last_attempt[history] < state.next_allowed[history]) continue;
      start_read(history);
      break;
    }
  }
  if (state.dirty) {
    state.dirty = false;
    lv_obj_invalidate(usage_button);
  }
}

void poll() {
  const bool visible = screen && lv_scr_act() == screen;
  const bool summary = usage_button && lv_scr_act() == electricity_screen &&
      !lv_obj_has_flag(usage_button, LV_OBJ_FLAG_HIDDEN);
  if (pending && !electricity_usage_running()) {
    UsageResult result{};
    if (electricity_take_usage(&result)) accept(result);
    pending = discard = false;
    state.dirty = true;
  }
  const uint32_t now = millis();
  if (state.save_daily && electricity_refresh.idle_for(now, 1000) &&
      electricity_can_change_room() && !payment_recovery_pending) {
    state.save_daily = false;
    store_record("electricity", "daily1", state.daily);
  }
  const bool entering = summary && !state.summary_visible;
  state.summary_visible = summary;
  if (!visible && !summary) return;
  if (state.balance_ready && *lv_label_get_text(balance_status_label)) {
    state.balance_ready = false;
    state.dirty = true;
  }
  if (entering || now - state.last_check >= 1000) {
    state.last_check = now;
    const int32_t day = usage::beijing_day(time(nullptr));
    if (day != state.today || wifi_ready() != state.online) {
      state.today = day;
      state.online = wifi_ready();
      state.dirty = true;
      if (visible) request_if_needed();
    }
    if (entering) {
      restore();
      state.dirty = true;
    }
    if (history_current() && now - state.history_at >= RefreshPlan::kRegularMs) {
      state.history_stale = true;
      state.dirty = true;
      if (visible && state.history) request_if_needed();
    }
    if (state.balance_ready && now - state.last_balance >= 3600000UL) {
      state.balance_ready = false;
      state.dirty = true;
    }
    for (int i = 0; i < 2; ++i) {
      if (state.next_allowed[i] && now - state.last_attempt[i] >= state.next_allowed[i]) {
        state.next_allowed[i] = 0;
        state.dirty = true;
      }
    }
  }
  if (summary) {
    poll_summary(now);
    return;
  }
  if (state.wanted && !cooling_down() && can_read(now)) {
    state.wanted = false;
    start_read(state.history, true);
  }
  refresh_controls();
}
}  // namespace usage_view
