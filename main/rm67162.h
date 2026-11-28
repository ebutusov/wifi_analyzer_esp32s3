#pragma once

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

// LILYGO T-Display-S3 AMOLED 1.91" Pinout (Landscape 536x240)
#define AMOLED_WIDTH        536
#define AMOLED_HEIGHT       240

#define PIN_QSPI_CS         6
#define PIN_QSPI_SCK        47
#define PIN_QSPI_D0         18
#define PIN_QSPI_D1         7
#define PIN_QSPI_D2         48
#define PIN_QSPI_D3         5
#define PIN_AMOLED_RST      17

/*
 * RM67162 QSPI framing (use with lcd_cmd_bits = 32, lcd_param_bits = 8, flags.quad_mode = 1):
 *   - register write : opcode 0x02, 1-line cmd/addr/data
 *   - pixel write    : opcode 0x32, 1-line cmd/addr, 4-line data
 * The 24-bit "address" field carries the DCS command in its middle byte.
 */
#define RM67162_QSPI_OPCODE_WRITE_CMD     0x02
#define RM67162_QSPI_OPCODE_WRITE_COLOR   0x32
#define RM67162_QSPI_CMD(opcode, dcs)     ((int)(((uint32_t)(opcode) << 24) | ((uint32_t)(dcs) << 8)))

/**
 * @brief Create an esp_lcd panel handle for the RM67162 AMOLED controller.
 *
 * Supports 16 bpp (RGB565, big-endian on the wire) only.
 * Use esp_lcd_panel_set_brightness() with 0..255 to control AMOLED brightness.
 */
esp_err_t esp_lcd_new_panel_rm67162(const esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *panel_dev_config,
                                    esp_lcd_panel_handle_t *ret_panel);

#ifdef __cplusplus
}
#endif
