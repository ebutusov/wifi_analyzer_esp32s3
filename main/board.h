#pragma once

// LILYGO T-Display-S3 AMOLED 1.91" (V1) - non-display board I/O.
// Display pins live in rm67162.h.

// Buttons (active low, internal pull-up)
#define PIN_BUTTON_SELECT   0   // lower button (BOOT): select
#define PIN_BUTTON_UPPER    21  // upper button: next item / back

// V1 boards: GPIO38 drives the green LED under the lower button
// (on V2 boards this pin is the AMOLED power enable instead).
#define PIN_LED             38
