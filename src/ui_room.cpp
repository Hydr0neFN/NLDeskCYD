// Room detail: one 24 h chart, the metric picked by three tabs (stacked small
// charts are unreadable at 240 px). CO2 gets its 800 / 1200 band lines;
// temperature appends the 24 h room-heat forecast when fresh.

#include <Arduino.h>
#include <time.h>

#include "config.h"
#include "ui_common.h"

enum Metric { M_TEMP, M_HUM, M_CO2, M_COUNT };
static const HistKey KEYS[M_COUNT] = {H_TEMP, H_HUM, H_CO2};
static const char *const TAB_INIT[M_COUNT] = {"溫度", "濕度", "CO2"};

// Chart geometry (screen coordinates): card 4,78 312x120.
static constexpr int CX = 48, CY = 86, CW = 260, CH = 92;
static constexpr int CW_ACT = 173, CW_FC = CW - CW_ACT;  // 2/3 actual, 1/3 forecast
static constexpr int64_t ROOMHEAT_MAX_AGE_S = 3 * 3600;
static constexpr uint32_t ROOMHEAT_MAX_AGE_MS = 3UL * 3600 * 1000;

static Series s_hist[M_COUNT];
static uint32_t s_seen[M_COUNT];
static RoomHeat s_rh;
static uint32_t s_rh_seen = 0;
static bool s_rh_was_ok = false;
static int s_metric = M_TEMP;
static bool s_dirty = true;

static lv_obj_t *tabs[M_COUNT], *co2_status, *chart, *chart_fc, *y_hi, *y_lo;
static lv_obj_t *line_warn, *line_alert, *now_div, *x_mid, *x_right;
static lv_obj_t *f_left, *f_right, *empty_lbl;
static lv_chart_series_t *ser, *ser_fc;

static bool roomheat_fresh(const RoomHeat &rh) {
  if (!rh.valid) return false;
  time_t now = time(nullptr);
  if (now >= 1700000000) {
    if (rh.at == 0) return false;
    return (int64_t)now - (int64_t)rh.at <= ROOMHEAT_MAX_AGE_S;
  }
  return (uint32_t)(millis() - rh.seen) <= ROOMHEAT_MAX_AGE_MS;
}

static void on_tab(lv_event_t *e) {
  s_metric = (int)(intptr_t)lv_event_get_user_data(e);
  s_dirty = true;
}

lv_obj_t *room_build() {
  // Built on every open (ui_show): force a full reload of the cached series.
  for (int i = 0; i < M_COUNT; i++) s_seen[i] = 0;
  s_rh_seen = 0;
  s_rh_was_ok = false;
  s_dirty = true;
  lv_obj_t *scr = mk_screen();
  mk_header(scr, "室內環境");
  co2_status = mk_label(scr, &font_noto_16, C_DIM, "");
  lv_obj_align(co2_status, LV_ALIGN_TOP_RIGHT, -8, 9);

  mk_tabs(scr, 4, 38, 312, 36, TAB_INIT, M_COUNT, tabs, on_tab);

  mk_card(scr, 4, 78, 312, 120, nullptr);
  line_warn = mk_box(scr, CX, CY, CW, 1, C_WARN);
  lv_obj_set_style_bg_opa(line_warn, LV_OPA_50, 0);
  line_alert = mk_box(scr, CX, CY, CW, 1, C_ALERT);
  lv_obj_set_style_bg_opa(line_alert, LV_OPA_50, 0);
  now_div = mk_box(scr, CX + CW_ACT, CY, 1, CH, C_BORDER);
  lv_obj_set_style_bg_opa(now_div, LV_OPA_50, 0);
  lv_obj_add_flag(now_div, LV_OBJ_FLAG_HIDDEN);
  chart = mk_chart(scr, CX, CY, CW, CH, HIST_MAX);
  ser = lv_chart_add_series(chart, C_ORANGE, LV_CHART_AXIS_PRIMARY_Y);
  chart_fc = mk_chart(scr, CX + CW_ACT, CY, CW_FC, CH, ROOMHEAT_HOURS + 1);
  lv_obj_set_style_line_width(chart_fc, 1, LV_PART_ITEMS);
  lv_obj_set_style_line_opa(chart_fc, LV_OPA_60, LV_PART_ITEMS);
  lv_obj_set_style_line_dash_width(chart_fc, 3, LV_PART_ITEMS);
  lv_obj_set_style_line_dash_gap(chart_fc, 3, LV_PART_ITEMS);
  lv_obj_set_style_size(chart_fc, 2, 2, LV_PART_INDICATOR);
  lv_obj_set_style_radius(chart_fc, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(chart_fc, LV_OPA_60, LV_PART_INDICATOR);
  ser_fc = lv_chart_add_series(chart_fc, C_ORANGE, LV_CHART_AXIS_PRIMARY_Y);
  lv_obj_add_flag(chart_fc, LV_OBJ_FLAG_HIDDEN);
  y_hi = mk_label(scr, &lv_font_montserrat_14, C_DIM, "");
  lv_obj_set_pos(y_hi, 10, CY - 4);
  y_lo = mk_label(scr, &lv_font_montserrat_14, C_DIM, "");
  lv_obj_set_pos(y_lo, 10, CY + CH - 12);
  lv_obj_t *t = mk_label(scr, &lv_font_montserrat_14, C_DIM, "-24h");
  lv_obj_set_pos(t, CX, CY + CH + 2);
  x_mid = mk_label(scr, &lv_font_montserrat_14, C_DIM, "-12h");
  lv_obj_set_pos(x_mid, CX + CW / 2 - 14, CY + CH + 2);
  x_right = mk_label(scr, &lv_font_montserrat_14, C_DIM, "now");
  lv_obj_set_pos(x_right, CX + CW - 26, CY + CH + 2);
  empty_lbl = mk_label(scr, &font_noto_16, C_DIM, "--");
  lv_obj_set_pos(empty_lbl, CX + CW / 2 - 8, CY + CH / 2 - 10);

  lv_obj_t *c = mk_card(scr, 4, 202, 312, 34, nullptr);
  lv_obj_set_style_pad_ver(c, 0, 0);
  f_left = mk_label(c, &font_noto_16, C_DIM, "");
  lv_obj_align(f_left, LV_ALIGN_LEFT_MID, 0, 0);
  f_right = mk_label(c, &font_noto_16, C_DIM, "");
  lv_obj_align(f_right, LV_ALIGN_RIGHT_MID, 0, 0);
  return scr;
}

static void load_chart() {
  const Series &s = s_hist[s_metric];
  bool rh_ok = s_metric == M_TEMP && roomheat_fresh(s_rh);
  s_rh_was_ok = rh_ok;

  int lo = 0, hi = 0;
  bool any_hist = s.n && series_range(s, lo, hi);
  bool any = any_hist;
  if (rh_ok) {
    for (int i = 0; i < ROOMHEAT_HOURS; i++) {
      if (s_rh.f[i] == HIST_NONE) continue;
      if (!any) { lo = hi = s_rh.f[i]; any = true; }
      lo = min(lo, (int)s_rh.f[i]);
      hi = max(hi, (int)s_rh.f[i]);
    }
    if (!any) { lo = hi = s_rh.tgt; any = true; }
    else {
      lo = min(lo, (int)s_rh.tgt);
      hi = max(hi, (int)s_rh.tgt);
    }
  }
  set_hidden(empty_lbl, any);
  set_hidden(chart, !any);

  lv_color_t col = s_metric == M_TEMP ? C_ORANGE : (s_metric == M_HUM ? C_BLUE : C_OK);
  lv_chart_set_series_color(chart, ser, col);

  // Axis: temperature auto +-1 C around the data, humidity at least 30-70 %,
  // CO2 fixed 400..1600 (grows only if the data exceeds it).
  if (s_metric == M_TEMP) nice_range(lo, hi, 5, 10, 20);  // x10 units
  else if (s_metric == M_HUM) { lo = min(lo - 2, 30); hi = max(hi + 2, 70); nice_range(lo, hi, 0, 10, 20); }
  else { lo = min(400, lo); hi = max(1600, hi + 100); nice_range(lo, hi, 0, 100, 400); }

  set_width(chart, rh_ok ? CW_ACT : CW);
  lv_chart_set_axis_range(chart, LV_CHART_AXIS_PRIMARY_Y, lo, hi);
  if (any_hist) {
    chart_load(chart, ser, s);
  } else if (rh_ok) {
    lv_chart_set_all_values(chart, ser, LV_CHART_POINT_NONE);
    lv_chart_refresh(chart);
  }

  if (rh_ok) {
    lv_chart_set_axis_range(chart_fc, LV_CHART_AXIS_PRIMARY_Y, lo, hi);
    int32_t fvals[ROOMHEAT_HOURS + 1];
    int16_t last = any_hist ? series_last(s) : HIST_NONE;
    fvals[0] = last == HIST_NONE ? LV_CHART_POINT_NONE : last;
    for (int i = 0; i < ROOMHEAT_HOURS; i++) {
      fvals[i + 1] = s_rh.f[i] == HIST_NONE ? LV_CHART_POINT_NONE : s_rh.f[i];
    }
    lv_chart_set_series_values(chart_fc, ser_fc, fvals, ROOMHEAT_HOURS + 1);
    lv_chart_refresh(chart_fc);
    set_hidden(chart_fc, false);
    set_hidden(now_div, false);
    set_text(x_mid, "now");
    lv_obj_set_pos(x_mid, CX + CW_ACT - 14, CY + CH + 2);
    set_text(x_right, "+24h");
    lv_obj_set_pos(x_right, CX + CW - 34, CY + CH + 2);
  } else {
    set_hidden(chart_fc, true);
    set_hidden(now_div, true);
    set_text(x_mid, "-12h");
    lv_obj_set_pos(x_mid, CX + CW / 2 - 14, CY + CH + 2);
    set_text(x_right, "now");
    lv_obj_set_pos(x_right, CX + CW - 26, CY + CH + 2);
  }

  char buf[16];
  if (s_metric == M_TEMP) {
    snprintf(buf, sizeof(buf), "%d°", hi / 10);
    set_text(y_hi, buf);
    snprintf(buf, sizeof(buf), "%d°", lo / 10);
    set_text(y_lo, buf);
  } else {
    snprintf(buf, sizeof(buf), s_metric == M_HUM ? "%d%%" : "%d", hi);
    set_text(y_hi, buf);
    snprintf(buf, sizeof(buf), s_metric == M_HUM ? "%d%%" : "%d", lo);
    set_text(y_lo, buf);
  }

  if (s_metric == M_CO2) {
    chart_hline(line_warn, CX, CY, CW, CH, CO2_WARN, lo, hi);
    chart_hline(line_alert, CX, CY, CW, CH, CO2_ALERT, lo, hi);
  } else if (rh_ok) {
    chart_hline(line_warn, CX, CY, CW, CH, s_rh.tgt, lo, hi);
    set_hidden(line_alert, true);
  } else {
    set_hidden(line_warn, true);
    set_hidden(line_alert, true);
  }

  // Footer: room-heat advice on fresh temp tab, else 24 h mean.
  if (s_metric == M_TEMP && rh_ok) {
    if (s_rh.on[0] != '\0') {
      char fl[24];
      snprintf(fl, sizeof(fl), "暖氣 %s", s_rh.on);
      set_text(f_left, fl);
      set_text_color(f_left, C_WARN);
    } else {
      set_text(f_left, "今天不用開暖氣");
      set_text_color(f_left, C_DIM);
    }
    char fr[24];
    if (s_rh.h6 != HIST_NONE) snprintf(fr, sizeof(fr), "6h 後 %.1f°", s_rh.h6 / 10.0f);
    else fr[0] = '\0';
    set_text(f_right, fr);
    return;
  }

  set_text_color(f_left, C_DIM);
  if (s_metric == M_TEMP) set_text(f_left, "");

  long sum = 0;
  int n = 0;
  for (int i = 0; i < s.n; i++) {
    if (s.v[i] != HIST_NONE) {
      sum += s.v[i];
      n++;
    }
  }
  char f[32];
  if (!n) f[0] = '\0';
  else if (s_metric == M_TEMP) snprintf(f, sizeof(f), "24h 均 %.1f°C", sum / (float)n / 10.0f);
  else if (s_metric == M_HUM) snprintf(f, sizeof(f), "24h 均 %ld%%", sum / n);
  else snprintf(f, sizeof(f), "24h 均 %ld ppm", sum / n);
  set_text(f_right, f);
}

void room_refresh(const Model &m, bool live) {
  for (int i = 0; i < M_COUNT; i++) {
    if (net_hist(KEYS[i], s_hist[i], s_seen[i]) && i == s_metric) s_dirty = true;
  }
  if (net_roomheat(s_rh, s_rh_seen) && s_metric == M_TEMP) s_dirty = true;
  if (s_metric == M_TEMP && roomheat_fresh(s_rh) != s_rh_was_ok) s_dirty = true;
  if (s_dirty) {
    tabs_select(tabs, M_COUNT, s_metric);
    load_chart();
    s_dirty = false;
  }

  char buf[24], num[12];
  fmt(num, sizeof(num), m.temp, 1);
  snprintf(buf, sizeof(buf), "溫度 %s°", num);
  set_text(lv_obj_get_child(tabs[M_TEMP], 0), buf);
  fmt(num, sizeof(num), m.hum, 0);
  snprintf(buf, sizeof(buf), "濕度 %s%%", num);
  set_text(lv_obj_get_child(tabs[M_HUM], 0), buf);
  fmt(num, sizeof(num), m.co2, 0);
  snprintf(buf, sizeof(buf), "CO2 %s", num);
  set_text(lv_obj_get_child(tabs[M_CO2], 0), buf);

  if (!live || isnan(m.co2)) {
    set_text(co2_status, "");
  } else if (m.co2 >= CO2_ALERT) {
    set_text(co2_status, "CO2 過高 請開窗");
    set_text_color(co2_status, C_ALERT);
  } else if (m.co2 >= CO2_WARN) {
    set_text(co2_status, "CO2 偏高");
    set_text_color(co2_status, C_WARN);
  } else {
    set_text(co2_status, "空氣良好");
    set_text_color(co2_status, C_OK);
  }

  if (s_metric != M_TEMP) {
    fmt(num, sizeof(num), m.pressure, 0);
    snprintf(buf, sizeof(buf), "氣壓 %s hPa", num);
    set_text(f_left, buf);
  }
}
