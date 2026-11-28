# T-Display-S3 AMOLED 1.91" — WiFi Analyzer (ESP-IDF + LVGL v9)

WiFi signal analyzer for the LILYGO T-Display-S3 AMOLED V1 (536x240, RM67162), built on native ESP-IDF 6.1 with LVGL v9 and async QSPI DMA. See [specs.md](specs.md).

## Usage

| Screen  | Upper button (IO21)          | Lower button (BOOT / IO0)        |
|---------|------------------------------|----------------------------------|
| List    | next row (hold to repeat)    | select network / "Rescan" row    |
| Details | back to list                 | reset min/avg/max and history    |

- **List screen:** networks from the last scan, strongest first. Access points that share an SSID are merged into one row (`xN` = number of BSSIDs), and the strongest one is used. Hidden networks are shown as `<hidden>` plus the end of the BSSID. A scan runs automatically at boot.
- **Details screen:** live RSSI of the selected AP (tracked by BSSID + channel) on a gauge, quality %, min/avg/max, and a 30 s history chart. The RSSI comes from short targeted scans repeated back to back (roughly 5–8 samples/s, depending on the AP). The device never connects to the network.
- The green LED (GPIO38) is lit while a full scan runs.

## Build & Flash

```bash
idf.py set-target esp32s3
idf.py build flash monitor
```

## Layout
- `main/main.c` — display (esp_lcd + RM67162) and LVGL setup, main loop
- `main/wifi_scan.c` — Wi-Fi init, non-blocking full / targeted scans
- `main/ui.c` — list and details screens, buttons, LED
- `main/board.h` — buttons and LED pins; display pins are in `main/rm67162.h`

## Notes
- V1 board: GPIO38 is the LED, and the display is not power-gated by it. On V2 boards GPIO38 is the AMOLED power enable and has to be driven high.
- Uses the "single factory app (large)" partition table, because the Wi-Fi stack does not fit in 1 MB.
- Check `main/rm67162.h` if your board revision uses the alternate QSPI pinout (`SCK=5, D0=47, D1=41, D2=0, D3=42`).
