/*
 * Wi-Fi scanning for the analyzer.
 *
 * Only one scan runs at a time. The SCAN_DONE event (system event task) just
 * raises a flag; records are fetched in wifi_scan_poll(), which runs in the
 * LVGL task, so no locking is needed around the UI.
 */
#include "wifi_scan.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_scan";

#define MAX_RECORDS         64
#define SCAN_TIMEOUT_US     (15LL * 1000 * 1000)

typedef enum { MODE_IDLE, MODE_FULL, MODE_TARGET } scan_mode_t;

static atomic_bool s_done;
static scan_mode_t s_mode = MODE_IDLE;
static bool s_discard;
static int64_t s_started_us;
static uint8_t s_target_bssid[6];
static wifi_ap_record_t *s_records;

static void wifi_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_SCAN_DONE) {
        atomic_store(&s_done, true);
    }
}

void wifi_scan_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, wifi_event_cb, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    s_records = heap_caps_malloc(MAX_RECORDS * sizeof(wifi_ap_record_t), MALLOC_CAP_SPIRAM);
    if (!s_records) {
        s_records = heap_caps_malloc(MAX_RECORDS * sizeof(wifi_ap_record_t), MALLOC_CAP_DEFAULT);
    }
    assert(s_records);

    ESP_LOGI(TAG, "Wi-Fi ready, free internal heap: %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
}

bool wifi_scan_busy(void)
{
    return s_mode != MODE_IDLE;
}

static bool start_scan(const wifi_scan_config_t *cfg, scan_mode_t mode)
{
    if (s_mode != MODE_IDLE) {
        return false;
    }
    atomic_store(&s_done, false);
    esp_err_t err = esp_wifi_scan_start(cfg, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan start failed: %s", esp_err_to_name(err));
        return false;
    }
    s_mode = mode;
    s_discard = false;
    s_started_us = esp_timer_get_time();
    return true;
}

bool wifi_scan_start_full(void)
{
    wifi_scan_config_t cfg = {
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active = { .min = 60, .max = 120 },
    };
    return start_scan(&cfg, MODE_FULL);
}

bool wifi_scan_start_target(const wifi_net_t *net)
{
    memcpy(s_target_bssid, net->bssid, sizeof(s_target_bssid));
    // Dwell long enough to catch a beacon (~102 ms) if the probe response is missed
    wifi_scan_config_t cfg = {
        .bssid = s_target_bssid,
        .channel = net->channel,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active = { .min = 50, .max = 110 },
    };
    return start_scan(&cfg, MODE_TARGET);
}

void wifi_scan_discard_target(void)
{
    // A full scan in flight (e.g. a pending rescan) is kept
    if (s_mode == MODE_TARGET) {
        s_discard = true;
    }
}

const char *wifi_scan_auth_name(wifi_auth_mode_t auth)
{
    switch (auth) {
    case WIFI_AUTH_OPEN:                    return "Open";
    case WIFI_AUTH_WEP:                     return "WEP";
    case WIFI_AUTH_WPA_PSK:                 return "WPA";
    case WIFI_AUTH_WPA2_PSK:                return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:            return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE:         return "WPA2-EAP";
    case WIFI_AUTH_WPA3_PSK:                return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:           return "WPA2/WPA3";
    case WIFI_AUTH_WAPI_PSK:                return "WAPI";
    case WIFI_AUTH_OWE:                     return "OWE";
    case WIFI_AUTH_WPA3_ENT_192:            return "WPA3-EAP192";
    case WIFI_AUTH_WPA3_ENTERPRISE:         return "WPA3-EAP";
    case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:    return "WPA2/3-EAP";
    case WIFI_AUTH_WPA_ENTERPRISE:          return "WPA-EAP";
    default:                                return "?";
    }
}

// Records arrive sorted by RSSI, so the first AP seen for an SSID is the strongest.
static size_t build_net_list(const wifi_ap_record_t *rec, uint16_t n, wifi_net_t *nets, size_t max)
{
    size_t count = 0;
    for (uint16_t i = 0; i < n; i++) {
        const char *ssid = (const char *)rec[i].ssid;
        bool hidden = ssid[0] == '\0';

        if (!hidden) {
            size_t j;
            for (j = 0; j < count; j++) {
                if (!nets[j].hidden && strcmp(nets[j].ssid, ssid) == 0) {
                    break;
                }
            }
            if (j < count) {
                if (nets[j].ap_count < UINT8_MAX) {
                    nets[j].ap_count++;
                }
                continue;
            }
        }
        if (count >= max) {
            continue;
        }

        wifi_net_t *net = &nets[count++];
        memset(net, 0, sizeof(*net));
        strlcpy(net->ssid, ssid, sizeof(net->ssid));
        memcpy(net->bssid, rec[i].bssid, sizeof(net->bssid));
        net->channel = rec[i].primary;
        net->rssi = rec[i].rssi;
        net->auth = rec[i].authmode;
        net->ap_count = 1;
        net->hidden = hidden;
    }
    return count;
}

wifi_scan_evt_t wifi_scan_poll(wifi_net_t *nets, size_t max, size_t *count,
                               int8_t *rssi, bool *found)
{
    if (s_mode == MODE_IDLE) {
        return WIFI_SCAN_EVT_NONE;
    }

    if (!atomic_load(&s_done)) {
        if (esp_timer_get_time() - s_started_us > SCAN_TIMEOUT_US) {
            ESP_LOGW(TAG, "scan timed out, resetting");
            esp_wifi_scan_stop();
            esp_wifi_clear_ap_list();
            s_mode = MODE_IDLE;
        }
        return WIFI_SCAN_EVT_NONE;
    }

    atomic_store(&s_done, false);
    scan_mode_t mode = s_mode;
    s_mode = MODE_IDLE;

    uint16_t n = MAX_RECORDS;
    if (esp_wifi_scan_get_ap_records(&n, s_records) != ESP_OK) {
        n = 0;
    }
    esp_wifi_clear_ap_list();   // no-op if already freed; guards against leftovers

    if (s_discard) {
        s_discard = false;
        return WIFI_SCAN_EVT_NONE;
    }

    if (mode == MODE_FULL) {
        *count = build_net_list(s_records, n, nets, max);
        ESP_LOGI(TAG, "full scan: %u APs, %u networks", n, (unsigned)*count);
        return WIFI_SCAN_EVT_FULL_DONE;
    }

    *found = false;
    for (uint16_t i = 0; i < n; i++) {
        if (memcmp(s_records[i].bssid, s_target_bssid, sizeof(s_target_bssid)) == 0) {
            *rssi = s_records[i].rssi;
            *found = true;
            break;
        }
    }
    return WIFI_SCAN_EVT_TARGET_DONE;
}
