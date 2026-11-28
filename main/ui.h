#pragma once

#include "lvgl.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the Wi-Fi analyzer UI (network list + details screen),
 *        set up the buttons and LED, and start the first scan.
 *
 * Must be called from the task that runs lv_timer_handler(), after
 * wifi_scan_init(). The panel handle is used for the brightness fade-in.
 */
void ui_create(lv_display_t *disp, esp_lcd_panel_handle_t panel);

#ifdef __cplusplus
}
#endif
