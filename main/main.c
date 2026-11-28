#include <stdio.h>
#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "rm67162.h"
#include "ui.h"
#include "wifi_scan.h"

static const char *TAG = "MAIN";

#define LCD_HOST        SPI2_HOST
#define LCD_PCLK_HZ     (40 * 1000 * 1000) // Can raise up to 80 MHz once stable

// 40-line double buffers in internal DMA RAM (~85 KB total)
#define DRAW_BUF_LINES  40
#define DRAW_BUF_SIZE   (AMOLED_WIDTH * DRAW_BUF_LINES * sizeof(uint16_t))

// Mandatory rounder: RM67162 requires even start coordinates and even dimensions
static void lvgl_rounder_cb(lv_event_t *e)
{
    lv_area_t *area = lv_event_get_param(e);
    area->x1 = (area->x1 >> 1) << 1;
    area->y1 = (area->y1 >> 1) << 1;
    area->x2 = ((area->x2 >> 1) << 1) + 1;
    area->y2 = ((area->y2 >> 1) << 1) + 1;
}

// Called from the SPI ISR once the last DMA chunk of a frame is sent
static bool IRAM_ATTR notify_flush_ready(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    lv_display_flush_ready((lv_display_t *)user_ctx);
    return false;
}

// Non-blocking flush callback: esp_lcd queues the DMA transfer and returns
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel = lv_display_get_user_data(disp);

    // Swap RGB565 byte order for big-endian RM67162
    lv_draw_sw_rgb565_swap(px_map, lv_area_get_size(area));

    // esp_lcd end coordinates are exclusive
    esp_lcd_panel_draw_bitmap(panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px_map);
}

// 1 ms LVGL tick timer
static void lvgl_tick_cb(void *arg)
{
    lv_tick_inc(1);
}

static esp_lcd_panel_handle_t amoled_init(esp_lcd_panel_io_handle_t *ret_io)
{
    // V1 board: the AMOLED is powered directly (GPIO38 is the green LED, see board.h)

    // QSPI bus
    spi_bus_config_t buscfg = {
        .data0_io_num = PIN_QSPI_D0,
        .data1_io_num = PIN_QSPI_D1,
        .sclk_io_num = PIN_QSPI_SCK,
        .data2_io_num = PIN_QSPI_D2,
        .data3_io_num = PIN_QSPI_D3,
        // Unused octal lines must be -1, otherwise they default to 0 and grab GPIO0 (BOOT button)
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = DRAW_BUF_SIZE,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    // Panel IO: 32-bit "command" = 8-bit QSPI opcode + 24-bit address (DCS cmd in the middle)
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_QSPI_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags = {
            .quad_mode = 1,
        },
    };
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io));

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_AMOLED_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_rm67162(io, &panel_cfg, &panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    // Landscape 536x240 (MADCTL = MV | MX)
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, true, false));
    // Keep the panel dark until the UI fades it in (GRAM holds noise until then)
    ESP_ERROR_CHECK(esp_lcd_panel_set_brightness(panel, 0));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

    ESP_LOGI(TAG, "RM67162 AMOLED initialized");
    *ret_io = io;
    return panel;
}

void app_main(void)
{
    // 1. Initialize AMOLED via esp_lcd
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = amoled_init(&io);

    // 2. Initialize LVGL core
    lv_init();

    // 3. Start 1 ms periodic esp_timer for LVGL ticks
    const esp_timer_create_args_t tick_timer_args = {
        .callback = &lvgl_tick_cb,
        .name = "lvgl_tick"
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&tick_timer_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 1000)); // 1000 us = 1 ms

    // 4. Create LVGL display & allocate DMA-capable double buffers
    lv_display_t *disp = lv_display_create(AMOLED_WIDTH, AMOLED_HEIGHT);
    lv_display_set_user_data(disp, panel);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, lvgl_flush_cb);
    lv_display_add_event_cb(disp, lvgl_rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    void *buf1 = heap_caps_malloc(DRAW_BUF_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *buf2 = heap_caps_malloc(DRAW_BUF_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf1 && buf2);
    lv_display_set_buffers(disp, buf1, buf2, DRAW_BUF_SIZE, LV_DISPLAY_RENDER_MODE_PARTIAL);

    // Signal LVGL from the SPI ISR when a flush finishes
    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = notify_flush_ready,
    };
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io, &cbs, disp));

    // 5. Bring up Wi-Fi (STA, scan only)
    wifi_scan_init();

    // 6. Build UI and run LVGL timer loop
    ui_create(disp, panel);
    ESP_LOGI(TAG, "Starting LVGL main loop");

    while (1) {
        uint32_t time_till_next = lv_timer_handler();
        if (time_till_next > 20) {
            time_till_next = 20;
        }
        vTaskDelay(pdMS_TO_TICKS(time_till_next > 0 ? time_till_next : 1));
    }
}
