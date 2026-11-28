# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

WiFi signal analyzer for the LILYGO T-Display-S3 AMOLED 1.91" **V1** (ESP32-S3, 536x240 RM67162 panel over QSPI). Native ESP-IDF 6.1 (no PlatformIO, no Arduino) + LVGL 9.5 from the component registry. Product requirements live in `specs.md`.

## Build

ESP-IDF is installed via EIM. The plain `export.ps1` in the IDF tree fails (it looks for a Python venv that doesn't exist). Activate with the EIM profile instead (PowerShell):

```powershell
. "C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1"
idf.py build                 # build only
idf.py -p COM6 flash monitor # board is on COM6 (see .vscode/settings.json)
```

There are no tests or linters. A clean `idf.py build` with zero warnings from `main/` is the verification bar. Don't flash unless asked, because nobody can see the screen from here.

### Config gotchas
- `sdkconfig.defaults` only applies to options not already present in `sdkconfig`. When changing an option, edit **both** files. After building, confirm it in `build/config/sdkconfig.h` (idf.py silently drops options whose dependencies aren't met).
- The app is about 1.16 MB because of the Wi-Fi stack, so the partition table is `PARTITION_TABLE_SINGLE_APP_LARGE` (1.5 MB). The default 1 MB table fails the size check.
- LVGL fonts must be enabled in Kconfig (`CONFIG_LV_FONT_MONTSERRAT_*`). Currently enabled sizes: 14, 20, 28, 48.
- `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y` is on because the two LVGL draw buffers take about 86 KB of internal DMA RAM.

## Architecture

**Everything that touches LVGL or the UI runs in one task**: the `app_main` loop calling `lv_timer_handler()`. There are no mutexes. Periodic work is done with `lv_timer`s created in `ui_create()`: scan polling every 30 ms, buttons every 20 ms, and chart/gauge sampling every 250 ms. Keep it that way: never call LVGL from another task or from an event handler.

**Display pipeline (`main.c` + `rm67162.c`)**
- `rm67162.c` is a custom `esp_lcd` panel driver. Every QSPI transaction uses a 32-bit "command" made of an 8-bit opcode (0x02 for register writes, 0x32 for pixel writes) followed by a 24-bit address with the DCS command in the middle byte (`RM67162_QSPI_CMD`).
- LVGL renders in partial mode into two 40-line DMA buffers. The flush callback byte-swaps RGB565 and queues an async DMA. `lv_display_flush_ready` is called from the SPI ISR (`on_color_trans_done`).
- A rounder event callback is mandatory: the RM67162 needs even start coordinates and even sizes.
- The bus config must keep `data4..7_io_num = -1`. Otherwise they default to GPIO0, which is the SELECT button.

**Wi-Fi (`wifi_scan.c`)**
- STA mode, scan-only; the device never connects to a network.
- A small state machine (idle / full / target) allows exactly one scan in flight. The `WIFI_EVENT_SCAN_DONE` handler (system event task) only sets an atomic flag. `wifi_scan_poll()`, called from the LVGL task, fetches the records.
- A full scan dedupes by SSID and keeps the strongest BSSID. Records arrive already sorted by RSSI.
- Live RSSI comes from back-to-back **targeted scans**: a fixed channel plus BSSID, about 50–110 ms each. `wifi_scan_discard_target()` drops an in-flight targeted result without killing a pending full scan.

**UI (`ui.c`)**
- Two LVGL screens: the list screen and the details screen. Which one is active is implied by `s.tracking`.
- The first list row is always "Rescan".
- Button semantics are documented at the top of the file and in `README.md`.
- The chart has a fixed 250 ms time base: samples collected within each window are averaged, and an empty window is plotted as `LV_CHART_POINT_NONE` rather than a fake low value.
- Gauge needle quirk: `lv_scale` computes needle points from the content-area origin, so the needle line gets `translate_x/y(-SCALE_PAD)`. Keep this fix if you touch the gauge.

**Board specifics (`board.h`, `rm67162.h`)**
- Buttons are active-low with pull-ups: GPIO0 is the lower button (SELECT/BOOT), GPIO21 is the upper button.
- On the V1 board, GPIO38 is the green LED, not the AMOLED power enable (on V2 boards it is the power enable). Don't drive it as a display power pin.
- Display pins are in `rm67162.h`. The README notes an alternate QSPI pinout for other board revisions.
