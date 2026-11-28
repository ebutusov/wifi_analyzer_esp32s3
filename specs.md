## Project
This is an WiFi analyzer project based on LilyGo T-Display-S3 AMOLED 1.91" board. It uses LVGL for presentation layer. The device version is V1 (GPIO38 controlls green LED under lower button, not the display power).

## Features
The main goal of this device is to analyze Wifi signal strength. User selects the SSID from the list, and the device shows a nice screen with speedometer gauge showing current signal strenght, and a graph, showing how it changed over time.

## Screens
There are two screens:

- Main screen - list of SSIDs captured during the scan. It allows to select the SSID using the SELECT button (GPIO0), or scroll/switch SSIDs with the upper button (IO21), or perform a rescan. When user selects the SSID, we move to the second (Details) screen.

- Details screen - shows speedometer gauge and a signal strength graph, and values in text. The upper button allows to switch back to the Main screen.