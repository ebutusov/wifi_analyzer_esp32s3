/*
 * Wi-Fi analyzer UI for the LILYGO T-Display-S3 AMOLED (536x240).
 *
 * List screen:    networks from the last scan, strongest first.
 *                 Upper button (IO21) = next row (hold to repeat),
 *                 lower button (BOOT/IO0) = select. The first row is "Rescan".
 * Details screen: live RSSI of the selected AP on a gauge, quality / min /
 *                 avg / max values and a 30 s history chart.
 *                 Upper button = back, lower button = reset statistics.
 */
#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_lcd_panel_ops.h"
#include "esp_timer.h"
#include "board.h"
#include "wifi_scan.h"

#define SCREEN_W            536
#define SCREEN_H            240
#define HEADER_H            30
#define ROW_H               40
#define SCALE_PAD           8

#define RSSI_MIN            (-100)
#define RSSI_MAX            (-30)

#define SCAN_POLL_MS        30
#define BUTTON_POLL_MS      20
#define REPEAT_DELAY_MS     500
#define REPEAT_RATE_MS      150
#define SAMPLE_PERIOD_MS    250
#define CHART_POINTS        120     // 120 x 250 ms = 30 s of history
#define SIGNAL_LOST_US      (3 * 1000 * 1000)

#define COLOR_BG            lv_color_hex(0x000000)
#define COLOR_PANEL         lv_color_hex(0x121218)
#define COLOR_PANEL_SEL     lv_color_hex(0x10303A)
#define COLOR_DIM           lv_color_hex(0x2A2A35)
#define COLOR_TEXT_DIM      lv_color_hex(0x8A8AA0)
#define COLOR_CYAN          lv_color_hex(0x00E5FF)
#define COLOR_ORANGE        lv_color_hex(0xFF9F1C)

/* ------------------------------------------------------- signal levels */

typedef struct {
    int32_t floor;      // level applies for rssi >= floor
    uint32_t color;
    const char *name;
} level_t;

static const level_t s_levels[] = {
    { -50,  0x00FF88, "Excellent" },
    { -60,  0x9BE22B, "Good" },
    { -70,  0xFFD60A, "Fair" },
    { -80,  0xFF9F1C, "Weak" },
    { -128, 0xFF3D7F, "Poor" },
};
#define LEVEL_COUNT (sizeof(s_levels) / sizeof(s_levels[0]))

static const level_t *level_of(int32_t rssi)
{
    for (size_t i = 0; i < LEVEL_COUNT; i++) {
        if (rssi >= s_levels[i].floor) {
            return &s_levels[i];
        }
    }
    return &s_levels[LEVEL_COUNT - 1];
}

static int32_t quality_of(int32_t rssi)
{
    return LV_CLAMP(0, 2 * (rssi + 100), 100);
}

/* ---------------------------------------------------------------- state */

typedef struct {
    gpio_num_t gpio;
    int stable;         // debounced level (1 = released)
    int last_raw;
    uint32_t held_ms;
    uint32_t repeat_ms;
    bool repeat_ok;     // auto-repeat allowed for the current press
} button_t;

static struct {
    lv_display_t *disp;
    esp_lcd_panel_handle_t panel;

    wifi_net_t nets[WIFI_SCAN_MAX_NETS];
    size_t net_count;
    bool full_scan_running;
    bool rescan_pending;

    // list screen
    lv_obj_t *scr_list;
    lv_obj_t *list_status;
    lv_obj_t *list_spinner;
    lv_obj_t *list;
    lv_obj_t *rescan_info;
    size_t row_count;       // rescan row + one per network
    size_t sel;

    // details screen
    lv_obj_t *scr_det;
    lv_obj_t *det_title;
    lv_obj_t *det_info;
    lv_obj_t *scale;
    lv_obj_t *needle;
    lv_obj_t *rssi_label;
    lv_obj_t *quality_bar;
    lv_obj_t *quality_label;
    lv_obj_t *stats_label;
    lv_obj_t *chart;
    lv_chart_series_t *ser;

    // tracking
    bool tracking;
    wifi_net_t target;
    int32_t win_sum, win_n;     // samples in the current chart period
    int32_t st_min, st_max;
    int64_t st_sum;
    uint32_t st_n;
    int64_t last_seen_us;
    int32_t needle_val;

    button_t btn_select;
    button_t btn_upper;
} s;

/* -------------------------------------------------------------- helpers */

static lv_obj_t *make_plain_container(lv_obj_t *parent)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

static void start_anim(void *var, lv_anim_exec_xcb_t cb, int32_t from, int32_t to, uint32_t ms)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static lv_obj_t *make_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, COLOR_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    return scr;
}

static lv_obj_t *make_header(lv_obj_t *scr)
{
    lv_obj_t *hdr = make_plain_container(scr);
    lv_obj_set_size(hdr, SCREEN_W, HEADER_H);
    lv_obj_set_style_pad_hor(hdr, 10, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hdr, 1, 0);
    lv_obj_set_style_border_color(hdr, COLOR_DIM, 0);
    return hdr;
}

static void format_bssid(char *buf, size_t len, const uint8_t *b)
{
    snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
}

static void set_led(bool on)
{
    gpio_set_level(PIN_LED, on ? 1 : 0);
}

/* ---------------------------------------------------------- list screen */

static void update_list_status(void)
{
    bool scanning = s.full_scan_running || s.rescan_pending;
    if (scanning) {
        lv_label_set_text(s.list_status, "Scanning...");
        lv_obj_remove_flag(s.list_spinner, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text_fmt(s.list_status, "%u networks", (unsigned)s.net_count);
        lv_obj_add_flag(s.list_spinner, LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(s.rescan_info, scanning ? "scanning..." : "");
}

static lv_obj_t *make_row(lv_obj_t *parent)
{
    lv_obj_t *row = make_plain_container(parent);
    lv_obj_set_size(row, LV_PCT(100), ROW_H);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row, COLOR_PANEL, 0);
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_set_style_pad_hor(row, 10, 0);
    lv_obj_set_style_border_color(row, COLOR_CYAN, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_color(row, COLOR_PANEL_SEL, LV_STATE_CHECKED);
    lv_obj_set_style_border_width(row, 2, LV_STATE_CHECKED);
    return row;
}

static void create_net_row(const wifi_net_t *net)
{
    const level_t *lvl = level_of(net->rssi);
    char buf[48];

    lv_obj_t *row = make_row(s.list);

    lv_obj_t *ssid = make_label(row, &lv_font_montserrat_20,
                                net->hidden ? COLOR_TEXT_DIM : lv_color_white(), "");
    if (net->hidden) {
        char bssid[18];
        format_bssid(bssid, sizeof(bssid), net->bssid);
        lv_label_set_text_fmt(ssid, "<hidden> %s", bssid + 9);  // last 3 octets
    } else {
        lv_label_set_text(ssid, net->ssid);
    }
    lv_label_set_long_mode(ssid, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(ssid, 250);
    lv_obj_align(ssid, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *rssi = make_label(row, &lv_font_montserrat_20, lv_color_hex(lvl->color), "");
    lv_label_set_text_fmt(rssi, "%d", net->rssi);
    lv_obj_set_width(rssi, 48);
    lv_obj_set_style_text_align(rssi, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(rssi, LV_ALIGN_RIGHT_MID, 0, 0);

    lv_obj_t *bar = lv_bar_create(row);
    lv_obj_set_size(bar, 50, 8);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, quality_of(net->rssi), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, COLOR_DIM, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(lvl->color), LV_PART_INDICATOR);
    lv_obj_align(bar, LV_ALIGN_RIGHT_MID, -58, 0);

    if (net->ap_count > 1) {
        snprintf(buf, sizeof(buf), "ch %u  %s  x%u", net->channel, wifi_scan_auth_name(net->auth), net->ap_count);
    } else {
        snprintf(buf, sizeof(buf), "ch %u  %s", net->channel, wifi_scan_auth_name(net->auth));
    }
    lv_obj_t *info = make_label(row, &lv_font_montserrat_14, COLOR_TEXT_DIM, buf);
    lv_label_set_long_mode(info, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(info, 140);
    lv_obj_align(info, LV_ALIGN_LEFT_MID, 260, 0);
}

static void highlight_row(size_t idx, bool scroll)
{
    for (size_t i = 0; i < s.row_count; i++) {
        lv_obj_set_state(lv_obj_get_child(s.list, i), LV_STATE_CHECKED, i == idx);
    }
    if (scroll) {
        lv_obj_scroll_to_view(lv_obj_get_child(s.list, idx), LV_ANIM_ON);
    }
}

static void rebuild_list(void)
{
    lv_obj_clean(s.list);

    lv_obj_t *row = make_row(s.list);
    lv_obj_t *l = make_label(row, &lv_font_montserrat_20, COLOR_CYAN, LV_SYMBOL_REFRESH "  Rescan");
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    s.rescan_info = make_label(row, &lv_font_montserrat_14, COLOR_TEXT_DIM, "");
    lv_obj_align(s.rescan_info, LV_ALIGN_RIGHT_MID, 0, 0);

    for (size_t i = 0; i < s.net_count; i++) {
        create_net_row(&s.nets[i]);
    }
    s.row_count = s.net_count + 1;

    if (s.sel >= s.row_count) {
        s.sel = 0;
    }
    highlight_row(s.sel, false);
    lv_obj_scroll_to_view(lv_obj_get_child(s.list, s.sel), LV_ANIM_OFF);
    update_list_status();
}

static void create_list_screen(void)
{
    s.scr_list = make_screen();

    lv_obj_t *hdr = make_header(s.scr_list);
    lv_obj_t *title = make_label(hdr, &lv_font_montserrat_20, lv_color_white(), LV_SYMBOL_WIFI "  WiFi Analyzer");
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *hint = make_label(hdr, &lv_font_montserrat_14, COLOR_TEXT_DIM,
                                "IO21 " LV_SYMBOL_DOWN " next   BOOT " LV_SYMBOL_OK " select");
    lv_obj_align(hint, LV_ALIGN_CENTER, 40, 0);

    s.list_status = make_label(hdr, &lv_font_montserrat_14, COLOR_TEXT_DIM, "");
    lv_obj_align(s.list_status, LV_ALIGN_RIGHT_MID, 0, 0);

    s.list_spinner = lv_spinner_create(hdr);
    lv_obj_set_size(s.list_spinner, 18, 18);
    lv_obj_set_style_arc_width(s.list_spinner, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s.list_spinner, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s.list_spinner, COLOR_DIM, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s.list_spinner, COLOR_CYAN, LV_PART_INDICATOR);
    lv_obj_align(s.list_spinner, LV_ALIGN_RIGHT_MID, -92, 0);

    s.list = lv_obj_create(s.scr_list);
    lv_obj_remove_style_all(s.list);
    lv_obj_set_size(s.list, SCREEN_W, SCREEN_H - HEADER_H);
    lv_obj_set_pos(s.list, 0, HEADER_H);
    lv_obj_set_style_pad_all(s.list, 6, 0);
    lv_obj_set_style_pad_row(s.list, 4, 0);
    lv_obj_set_flex_flow(s.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(s.list, LV_SCROLLBAR_MODE_OFF);

    rebuild_list();
}

/* ------------------------------------------------------- details screen */

static void needle_anim_cb(void *var, int32_t v)
{
    s.needle_val = v;
    lv_scale_set_line_needle_value(s.scale, s.needle, 66, v);
}

static void set_gauge(int32_t rssi, bool have_signal)
{
    int32_t target = have_signal ? LV_CLAMP(RSSI_MIN, rssi, RSSI_MAX) : RSSI_MIN;
    lv_anim_delete(&s.needle_val, needle_anim_cb);
    start_anim(&s.needle_val, needle_anim_cb, s.needle_val, target, 220);

    if (!have_signal) {
        lv_label_set_text(s.rssi_label, "--");
        lv_obj_set_style_text_color(s.rssi_label, COLOR_TEXT_DIM, 0);
        lv_label_set_text(s.quality_label, "No signal");
        lv_obj_set_style_text_color(s.quality_label, COLOR_TEXT_DIM, 0);
        lv_bar_set_value(s.quality_bar, 0, LV_ANIM_ON);
        return;
    }

    const level_t *lvl = level_of(rssi);
    lv_color_t c = lv_color_hex(lvl->color);
    int32_t q = quality_of(rssi);

    lv_label_set_text_fmt(s.rssi_label, "%d", (int)rssi);
    lv_obj_set_style_text_color(s.rssi_label, c, 0);
    lv_label_set_text_fmt(s.quality_label, "%d%%  %s", (int)q, lvl->name);
    lv_obj_set_style_text_color(s.quality_label, c, 0);
    lv_bar_set_value(s.quality_bar, q, LV_ANIM_ON);
    lv_obj_set_style_bg_color(s.quality_bar, c, LV_PART_INDICATOR);
}

static void update_stats_label(void)
{
    if (s.st_n == 0) {
        lv_label_set_text(s.stats_label, "Min --   Avg --   Max --");
        return;
    }
    lv_label_set_text_fmt(s.stats_label, "Min %d   Avg %d   Max %d   (%u)",
                          (int)s.st_min, (int)(s.st_sum / (int64_t)s.st_n), (int)s.st_max, (unsigned)s.st_n);
}

static void reset_tracking_stats(void)
{
    s.win_sum = 0;
    s.win_n = 0;
    s.st_min = INT32_MAX;
    s.st_max = INT32_MIN;
    s.st_sum = 0;
    s.st_n = 0;
    lv_chart_set_all_values(s.chart, s.ser, LV_CHART_POINT_NONE);
    update_stats_label();
}

static void on_target_sample(int8_t rssi)
{
    s.last_seen_us = esp_timer_get_time();
    s.win_sum += rssi;
    s.win_n++;
    s.st_min = LV_MIN(s.st_min, rssi);
    s.st_max = LV_MAX(s.st_max, rssi);
    s.st_sum += rssi;
    s.st_n++;
}

// Fixed-rate chart / gauge update so the history has a constant time base
static void sample_timer_cb(lv_timer_t *t)
{
    if (!s.tracking) {
        return;
    }
    if (s.win_n > 0) {
        int32_t avg = s.win_sum / s.win_n;
        s.win_sum = 0;
        s.win_n = 0;
        lv_chart_set_next_value(s.chart, s.ser, LV_CLAMP(RSSI_MIN, avg, RSSI_MAX));
        set_gauge(avg, true);
        update_stats_label();
    } else {
        lv_chart_set_next_value(s.chart, s.ser, LV_CHART_POINT_NONE);
        if (esp_timer_get_time() - s.last_seen_us > SIGNAL_LOST_US) {
            set_gauge(RSSI_MIN, false);
        }
    }
}

static void create_gauge(lv_obj_t *parent)
{
    static lv_style_t st_ind[LEVEL_COUNT], st_main[LEVEL_COUNT];

    lv_obj_t *scale = lv_scale_create(parent);
    lv_obj_set_size(scale, 196, 196);
    lv_obj_set_pos(scale, 8, HEADER_H + 7);
    lv_scale_set_mode(scale, LV_SCALE_MODE_ROUND_INNER);
    lv_scale_set_range(scale, RSSI_MIN, RSSI_MAX);
    lv_scale_set_total_tick_count(scale, 15);       // every 5 dB
    lv_scale_set_major_tick_every(scale, 2);        // labels every 10 dB
    lv_scale_set_label_show(scale, true);
    lv_scale_set_angle_range(scale, 270);
    lv_scale_set_rotation(scale, 135);
    lv_obj_set_style_bg_opa(scale, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scale, COLOR_PANEL, 0);
    lv_obj_set_style_radius(scale, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(scale, SCALE_PAD, 0);
    lv_obj_set_style_arc_color(scale, COLOR_TEXT_DIM, LV_PART_MAIN);
    lv_obj_set_style_arc_width(scale, 2, LV_PART_MAIN);
    lv_obj_set_style_line_color(scale, COLOR_TEXT_DIM, LV_PART_ITEMS);
    lv_obj_set_style_length(scale, 5, LV_PART_ITEMS);
    lv_obj_set_style_line_color(scale, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_line_width(scale, 3, LV_PART_INDICATOR);
    lv_obj_set_style_length(scale, 10, LV_PART_INDICATOR);
    lv_obj_set_style_text_color(scale, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_text_font(scale, &lv_font_montserrat_14, LV_PART_INDICATOR);

    // Colored arc sections, one per signal level
    int32_t hi = RSSI_MAX;
    for (size_t i = 0; i < LEVEL_COUNT; i++) {
        int32_t lo = LV_MAX(s_levels[i].floor, RSSI_MIN);
        lv_color_t c = lv_color_hex(s_levels[i].color);

        lv_style_init(&st_ind[i]);
        lv_style_set_line_color(&st_ind[i], c);
        lv_style_set_text_color(&st_ind[i], c);
        lv_style_set_line_width(&st_ind[i], 3);
        lv_style_init(&st_main[i]);
        lv_style_set_arc_color(&st_main[i], c);
        lv_style_set_arc_width(&st_main[i], 4);

        lv_scale_section_t *sec = lv_scale_add_section(scale);
        lv_scale_set_section_range(scale, sec, lo, hi);
        lv_scale_set_section_style_indicator(scale, sec, &st_ind[i]);
        lv_scale_set_section_style_main(scale, sec, &st_main[i]);
        hi = lo;
    }

    lv_obj_t *needle = lv_line_create(scale);
    lv_obj_set_style_line_width(needle, 4, 0);
    lv_obj_set_style_line_color(needle, COLOR_ORANGE, 0);
    lv_obj_set_style_line_rounded(needle, true, 0);
    // lv_scale computes needle points from the content-area origin (inside padding)
    // using the full width/2, so undo the padding to pivot at the true centre.
    lv_obj_set_style_translate_x(needle, -SCALE_PAD, 0);
    lv_obj_set_style_translate_y(needle, -SCALE_PAD, 0);

    lv_obj_t *hub = lv_obj_create(scale);
    lv_obj_remove_style_all(hub);
    lv_obj_set_size(hub, 14, 14);
    lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(hub, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(hub, COLOR_ORANGE, 0);
    lv_obj_center(hub);

    // Readout in the open bottom part of the dial
    s.rssi_label = make_label(scale, &lv_font_montserrat_28, lv_color_white(), "--");
    lv_obj_align(s.rssi_label, LV_ALIGN_CENTER, 0, 44);
    lv_obj_t *unit = make_label(scale, &lv_font_montserrat_14, COLOR_TEXT_DIM, "dBm");
    lv_obj_align(unit, LV_ALIGN_CENTER, 0, 68);

    s.scale = scale;
    s.needle = needle;
    s.needle_val = RSSI_MIN;
    needle_anim_cb(NULL, RSSI_MIN);
}

static void create_details_screen(void)
{
    s.scr_det = make_screen();

    lv_obj_t *hdr = make_header(s.scr_det);
    s.det_title = make_label(hdr, &lv_font_montserrat_20, lv_color_white(), "");
    lv_label_set_long_mode(s.det_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s.det_title, 270);
    lv_obj_align(s.det_title, LV_ALIGN_LEFT_MID, 0, 0);
    s.det_info = make_label(hdr, &lv_font_montserrat_14, COLOR_TEXT_DIM, "");
    lv_obj_align(s.det_info, LV_ALIGN_RIGHT_MID, 0, 0);

    create_gauge(s.scr_det);

    // Right column: quality, stats, history chart
    const int32_t x0 = 220;
    const int32_t col_w = SCREEN_W - x0 - 8;

    s.quality_label = make_label(s.scr_det, &lv_font_montserrat_20, COLOR_TEXT_DIM, "No signal");
    lv_obj_set_pos(s.quality_label, x0, HEADER_H + 8);

    s.quality_bar = lv_bar_create(s.scr_det);
    lv_obj_set_size(s.quality_bar, 120, 10);
    lv_obj_set_pos(s.quality_bar, SCREEN_W - 8 - 120, HEADER_H + 15);
    lv_bar_set_range(s.quality_bar, 0, 100);
    lv_obj_set_style_bg_color(s.quality_bar, COLOR_DIM, LV_PART_MAIN);

    s.stats_label = make_label(s.scr_det, &lv_font_montserrat_14, COLOR_TEXT_DIM, "");
    lv_obj_set_pos(s.stats_label, x0, HEADER_H + 38);

    // Chart with a small dBm axis on its left
    const int32_t axis_w = 34;
    const int32_t chart_y = HEADER_H + 66;
    const int32_t chart_h = SCREEN_H - chart_y - 8;

    lv_obj_t *chart = lv_chart_create(s.scr_det);
    lv_obj_set_size(chart, col_w - axis_w, chart_h);
    lv_obj_set_pos(chart, x0 + axis_w, chart_y);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, CHART_POINTS);
    lv_chart_set_update_mode(chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_axis_range(chart, LV_CHART_AXIS_PRIMARY_Y, RSSI_MIN, RSSI_MAX);
    lv_chart_set_div_line_count(chart, 8, 7);      // 10 dB / 5 s grid
    lv_obj_set_style_bg_color(chart, COLOR_PANEL, 0);
    lv_obj_set_style_border_width(chart, 0, 0);
    lv_obj_set_style_radius(chart, 0, 0);
    lv_obj_set_style_pad_all(chart, 0, 0);
    lv_obj_set_style_line_color(chart, COLOR_DIM, LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_size(chart, 0, 0, LV_PART_INDICATOR);   // hide point markers
    s.ser = lv_chart_add_series(chart, COLOR_CYAN, LV_CHART_AXIS_PRIMARY_Y);
    s.chart = chart;

    static const int32_t ticks[] = { -40, -60, -80, -100 };
    for (size_t i = 0; i < sizeof(ticks) / sizeof(ticks[0]); i++) {
        int32_t y = chart_y + (RSSI_MAX - ticks[i]) * (chart_h - 1) / (RSSI_MAX - RSSI_MIN);
        lv_obj_t *l = make_label(s.scr_det, &lv_font_montserrat_14, COLOR_TEXT_DIM, "");
        lv_label_set_text_fmt(l, "%d", (int)ticks[i]);
        lv_obj_set_width(l, axis_w - 4);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(l, x0, LV_MIN(y - 8, SCREEN_H - 18));
    }

    lv_obj_t *span = make_label(chart, &lv_font_montserrat_14, COLOR_TEXT_DIM, "30 s");
    lv_obj_align(span, LV_ALIGN_TOP_RIGHT, -4, 2);

    reset_tracking_stats();
}

/* ----------------------------------------------------------- navigation */

static void request_full_scan(void)
{
    s.rescan_pending = true;
    update_list_status();
}

static void open_details(size_t net_idx)
{
    char bssid[18];
    s.target = s.nets[net_idx];

    lv_label_set_text(s.det_title, s.target.hidden ? "<hidden>" : s.target.ssid);
    format_bssid(bssid, sizeof(bssid), s.target.bssid);
    lv_label_set_text_fmt(s.det_info, "CH %u   %s   %s",
                          s.target.channel, wifi_scan_auth_name(s.target.auth), bssid);

    reset_tracking_stats();
    // Start from the RSSI seen in the list scan so the gauge is not empty
    s.last_seen_us = esp_timer_get_time();
    set_gauge(s.target.rssi, true);
    s.tracking = true;

    lv_screen_load_anim(s.scr_det, LV_SCREEN_LOAD_ANIM_MOVE_LEFT, 250, 0, false);
}

static void close_details(void)
{
    s.tracking = false;
    wifi_scan_discard_target();     // ignore an in-flight targeted scan
    lv_screen_load_anim(s.scr_list, LV_SCREEN_LOAD_ANIM_MOVE_RIGHT, 250, 0, false);
}

static bool on_list_screen(void)
{
    return !s.tracking;
}

static void on_upper_press(void)
{
    if (on_list_screen()) {
        s.sel = (s.sel + 1) % s.row_count;
        highlight_row(s.sel, true);
    } else {
        close_details();
    }
}

static void on_select_press(void)
{
    if (on_list_screen()) {
        if (s.sel == 0) {
            request_full_scan();
        } else {
            open_details(s.sel - 1);
        }
    } else {
        reset_tracking_stats();
    }
}

/* -------------------------------------------------------------- buttons */

static void button_init(button_t *b, gpio_num_t gpio)
{
    b->gpio = gpio;
    b->stable = 1;
    b->last_raw = 1;
}

// Debounced (two equal samples), returns true on press and on auto-repeat
static bool button_poll(button_t *b, bool allow_repeat)
{
    int raw = gpio_get_level(b->gpio);
    bool fire = false;

    if (raw == b->last_raw && raw != b->stable) {
        b->stable = raw;
        if (raw == 0) {
            fire = true;
            b->held_ms = 0;
            b->repeat_ms = 0;
            b->repeat_ok = allow_repeat;
        }
    } else if (b->stable == 0 && b->repeat_ok) {
        b->held_ms += BUTTON_POLL_MS;
        if (b->held_ms >= REPEAT_DELAY_MS) {
            b->repeat_ms += BUTTON_POLL_MS;
            if (b->repeat_ms >= REPEAT_RATE_MS) {
                b->repeat_ms = 0;
                fire = true;
            }
        }
    }
    b->last_raw = raw;
    return fire;
}

static void buttons_cb(lv_timer_t *t)
{
    if (button_poll(&s.btn_upper, on_list_screen())) {
        on_upper_press();
    }
    if (button_poll(&s.btn_select, false)) {
        on_select_press();
    }
}

static void io_init(void)
{
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << PIN_BUTTON_SELECT) | (1ULL << PIN_BUTTON_UPPER),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&btn_cfg);
    button_init(&s.btn_select, PIN_BUTTON_SELECT);
    button_init(&s.btn_upper, PIN_BUTTON_UPPER);

    gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << PIN_LED,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&led_cfg);
    set_led(false);
}

/* ------------------------------------------------------------- scanning */

static void scan_timer_cb(lv_timer_t *t)
{
    int8_t rssi = 0;
    bool found = false;
    size_t count = 0;

    switch (wifi_scan_poll(s.nets, WIFI_SCAN_MAX_NETS, &count, &rssi, &found)) {
    case WIFI_SCAN_EVT_FULL_DONE:
        s.net_count = count;
        s.full_scan_running = false;
        set_led(false);
        rebuild_list();
        break;
    case WIFI_SCAN_EVT_TARGET_DONE:
        if (s.tracking && found) {
            on_target_sample(rssi);
        }
        break;
    default:
        break;
    }

    if (s.full_scan_running && !wifi_scan_busy()) {
        // Scan was dropped (timeout); allow a retry
        s.full_scan_running = false;
        set_led(false);
        update_list_status();
    }

    if (wifi_scan_busy()) {
        return;
    }
    if (s.rescan_pending) {
        if (wifi_scan_start_full()) {
            s.rescan_pending = false;
            s.full_scan_running = true;
            set_led(true);
        }
        update_list_status();
    } else if (s.tracking) {
        wifi_scan_start_target(&s.target);
    }
}

/* -------------------------------------------------------------- startup */

static void brightness_anim_cb(void *var, int32_t v)
{
    esp_lcd_panel_set_brightness((esp_lcd_panel_handle_t)var, v);
}

void ui_create(lv_display_t *disp, esp_lcd_panel_handle_t panel)
{
    s.disp = disp;
    s.panel = panel;

    lv_theme_t *theme = lv_theme_default_init(disp, COLOR_CYAN, COLOR_ORANGE, true, &lv_font_montserrat_14);
    lv_display_set_theme(disp, theme);

    io_init();

    s.rescan_pending = true;    // first scan at boot
    create_list_screen();
    create_details_screen();
    lv_screen_load(s.scr_list);

    lv_timer_create(scan_timer_cb, SCAN_POLL_MS, NULL);
    lv_timer_create(sample_timer_cb, SAMPLE_PERIOD_MS, NULL);
    lv_timer_create(buttons_cb, BUTTON_POLL_MS, NULL);

    // Smooth AMOLED fade-in
    esp_lcd_panel_set_brightness(panel, 0);
    start_anim(panel, brightness_anim_cb, 0, 255, 1000);
}
