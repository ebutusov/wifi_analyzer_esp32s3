#include "rm67162.h"

#include <stdlib.h>
#include <sys/cdefs.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_commands.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "rm67162";

#define RM67162_CMD_BRIGHTNESS  0x51

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    gpio_num_t reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t madctl_val;
    uint8_t colmod_val;
} rm67162_panel_t;

static esp_err_t tx_param(rm67162_panel_t *rm, uint8_t dcs, const void *data, size_t len)
{
    return esp_lcd_panel_io_tx_param(rm->io, RM67162_QSPI_CMD(RM67162_QSPI_OPCODE_WRITE_CMD, dcs), data, len);
}

static esp_err_t panel_rm67162_del(esp_lcd_panel_t *panel)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    if (rm->reset_gpio_num >= 0) {
        gpio_reset_pin(rm->reset_gpio_num);
    }
    free(rm);
    return ESP_OK;
}

static esp_err_t panel_rm67162_reset(esp_lcd_panel_t *panel)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    if (rm->reset_gpio_num >= 0) {
        gpio_set_level(rm->reset_gpio_num, rm->reset_level);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(rm->reset_gpio_num, !rm->reset_level);
        vTaskDelay(pdMS_TO_TICKS(150));
    } else {
        ESP_RETURN_ON_ERROR(tx_param(rm, LCD_CMD_SWRESET, NULL, 0), TAG, "SWRESET failed");
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    return ESP_OK;
}

static esp_err_t panel_rm67162_init(esp_lcd_panel_t *panel)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);

    ESP_RETURN_ON_ERROR(tx_param(rm, LCD_CMD_SLPOUT, NULL, 0), TAG, "SLPOUT failed");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_RETURN_ON_ERROR(tx_param(rm, LCD_CMD_MADCTL, &rm->madctl_val, 1), TAG, "MADCTL failed");
    ESP_RETURN_ON_ERROR(tx_param(rm, LCD_CMD_COLMOD, &rm->colmod_val, 1), TAG, "COLMOD failed");
    uint8_t brightness = 0xFF;
    ESP_RETURN_ON_ERROR(tx_param(rm, RM67162_CMD_BRIGHTNESS, &brightness, 1), TAG, "brightness failed");
    return ESP_OK;
}

static esp_err_t panel_rm67162_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start,
                                           int x_end, int y_end, const void *color_data)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    ESP_RETURN_ON_FALSE(x_start < x_end && y_start < y_end, ESP_ERR_INVALID_ARG, TAG, "invalid area");

    // esp_lcd convention: x_end / y_end are exclusive
    x_start += rm->x_gap;
    x_end += rm->x_gap;
    y_start += rm->y_gap;
    y_end += rm->y_gap;

    const uint8_t caset[4] = { x_start >> 8, x_start & 0xFF, (x_end - 1) >> 8, (x_end - 1) & 0xFF };
    const uint8_t raset[4] = { y_start >> 8, y_start & 0xFF, (y_end - 1) >> 8, (y_end - 1) & 0xFF };
    ESP_RETURN_ON_ERROR(tx_param(rm, LCD_CMD_CASET, caset, sizeof(caset)), TAG, "CASET failed");
    ESP_RETURN_ON_ERROR(tx_param(rm, LCD_CMD_RASET, raset, sizeof(raset)), TAG, "RASET failed");

    // Queued DMA transfer; esp_lcd splits it into bus-sized chunks and fires
    // on_color_trans_done once the last chunk is out.
    size_t len = (size_t)(x_end - x_start) * (y_end - y_start) * 2;
    return esp_lcd_panel_io_tx_color(rm->io,
                                     RM67162_QSPI_CMD(RM67162_QSPI_OPCODE_WRITE_COLOR, LCD_CMD_RAMWR),
                                     color_data, len);
}

static esp_err_t panel_rm67162_invert_color(esp_lcd_panel_t *panel, bool invert)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    return tx_param(rm, invert ? LCD_CMD_INVON : LCD_CMD_INVOFF, NULL, 0);
}

static esp_err_t panel_rm67162_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    rm->madctl_val = mirror_x ? (rm->madctl_val | LCD_CMD_MX_BIT) : (rm->madctl_val & ~LCD_CMD_MX_BIT);
    rm->madctl_val = mirror_y ? (rm->madctl_val | LCD_CMD_MY_BIT) : (rm->madctl_val & ~LCD_CMD_MY_BIT);
    return tx_param(rm, LCD_CMD_MADCTL, &rm->madctl_val, 1);
}

static esp_err_t panel_rm67162_swap_xy(esp_lcd_panel_t *panel, bool swap)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    rm->madctl_val = swap ? (rm->madctl_val | LCD_CMD_MV_BIT) : (rm->madctl_val & ~LCD_CMD_MV_BIT);
    return tx_param(rm, LCD_CMD_MADCTL, &rm->madctl_val, 1);
}

static esp_err_t panel_rm67162_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    rm->x_gap = x_gap;
    rm->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_rm67162_disp_on_off(esp_lcd_panel_t *panel, bool on)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    return tx_param(rm, on ? LCD_CMD_DISPON : LCD_CMD_DISPOFF, NULL, 0);
}

static esp_err_t panel_rm67162_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    ESP_RETURN_ON_ERROR(tx_param(rm, sleep ? LCD_CMD_SLPIN : LCD_CMD_SLPOUT, NULL, 0), TAG, "sleep cmd failed");
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}

static esp_err_t panel_rm67162_set_brightness(esp_lcd_panel_t *panel, int brightness)
{
    rm67162_panel_t *rm = __containerof(panel, rm67162_panel_t, base);
    if (brightness < 0) {
        brightness = 0;
    } else if (brightness > 255) {
        brightness = 255;
    }
    uint8_t val = (uint8_t)brightness;
    return tx_param(rm, RM67162_CMD_BRIGHTNESS, &val, 1);
}

esp_err_t esp_lcd_new_panel_rm67162(const esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *panel_dev_config,
                                    esp_lcd_panel_handle_t *ret_panel)
{
    ESP_RETURN_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    ESP_RETURN_ON_FALSE(panel_dev_config->bits_per_pixel == 16, ESP_ERR_NOT_SUPPORTED, TAG, "only RGB565 supported");

    rm67162_panel_t *rm = calloc(1, sizeof(rm67162_panel_t));
    ESP_RETURN_ON_FALSE(rm, ESP_ERR_NO_MEM, TAG, "no mem for rm67162 panel");

    if (panel_dev_config->reset_gpio_num >= 0) {
        gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << panel_dev_config->reset_gpio_num,
        };
        esp_err_t err = gpio_config(&io_conf);
        if (err != ESP_OK) {
            free(rm);
            ESP_LOGE(TAG, "configure RST GPIO failed");
            return err;
        }
    }

    rm->io = io;
    rm->reset_gpio_num = panel_dev_config->reset_gpio_num;
    rm->reset_level = panel_dev_config->flags.reset_active_high;
    rm->madctl_val = (panel_dev_config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR) ? LCD_CMD_BGR_BIT : 0;
    rm->colmod_val = 0x55; // 16-bit RGB565

    rm->base.del = panel_rm67162_del;
    rm->base.reset = panel_rm67162_reset;
    rm->base.init = panel_rm67162_init;
    rm->base.draw_bitmap = panel_rm67162_draw_bitmap;
    rm->base.invert_color = panel_rm67162_invert_color;
    rm->base.mirror = panel_rm67162_mirror;
    rm->base.swap_xy = panel_rm67162_swap_xy;
    rm->base.set_gap = panel_rm67162_set_gap;
    rm->base.disp_on_off = panel_rm67162_disp_on_off;
    rm->base.disp_sleep = panel_rm67162_sleep;
    rm->base.set_brightness = panel_rm67162_set_brightness;

    *ret_panel = &rm->base;
    return ESP_OK;
}
