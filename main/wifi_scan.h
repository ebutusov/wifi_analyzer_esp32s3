#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SCAN_MAX_NETS  48

// One network entry. Access points sharing an SSID are merged; the entry
// keeps the strongest one (its BSSID / channel are used for live tracking).
typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
    int8_t rssi;
    wifi_auth_mode_t auth;
    uint8_t ap_count;       // number of BSSIDs seen with this SSID
    bool hidden;
} wifi_net_t;

typedef enum {
    WIFI_SCAN_EVT_NONE,         // nothing new
    WIFI_SCAN_EVT_FULL_DONE,    // full scan finished, list filled
    WIFI_SCAN_EVT_TARGET_DONE,  // targeted scan finished, rssi filled if found
} wifi_scan_evt_t;

/** Initialise NVS, netif, event loop and Wi-Fi in STA mode (not connected). */
void wifi_scan_init(void);

/** True while a scan is in flight. Only one scan can run at a time. */
bool wifi_scan_busy(void);

/** Start a non-blocking scan of all channels. Fails if a scan is in flight. */
bool wifi_scan_start_full(void);

/** Start a short non-blocking scan for one AP (fixed channel + BSSID). */
bool wifi_scan_start_target(const wifi_net_t *net);

/** Drop the result of the targeted scan currently in flight (if any). */
void wifi_scan_discard_target(void);

/**
 * Collect a finished scan. Call periodically from the UI task.
 *
 * FULL_DONE:   nets[0..*count) sorted by RSSI (strongest first), deduped by SSID.
 * TARGET_DONE: *found tells whether the AP answered; *rssi holds its RSSI.
 */
wifi_scan_evt_t wifi_scan_poll(wifi_net_t *nets, size_t max, size_t *count,
                               int8_t *rssi, bool *found);

/** Short human readable name of an auth mode. */
const char *wifi_scan_auth_name(wifi_auth_mode_t auth);

#ifdef __cplusplus
}
#endif
