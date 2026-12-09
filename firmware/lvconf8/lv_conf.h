// LVGL 8.3 config for the Arduino-2.x app (esp-appv8). Kept separate from the v9 config in
// include/. Enabled via -DLV_CONF_INCLUDE_SIMPLE -Ilvconf8 (see platformio.ini env:esp-appv8).
#if 1
#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

#define LV_COLOR_DEPTH 16
#define LV_COLOR_16_SWAP 0        // Arduino_GFX Canvas handles byte order on flush

// LVGL object memory: allocated on demand out of the 8 MB PSRAM, NOT a static
// pool in internal RAM. The pool version cost ~112 KB of internal RAM whether the
// UI was using it or not, which starved the mbedTLS handshake and broke cloud
// sync (see firmware/test/cloudsync_test.sh). PSRAM is slow for pixel pushing but
// fine for widget bookkeeping, and it leaves internal RAM for the radios.
#define LV_MEM_CUSTOM 1
#define LV_MEM_CUSTOM_INCLUDE "lv_psram_alloc.h"
#define LV_MEM_CUSTOM_ALLOC   lv_psram_alloc
#define LV_MEM_CUSTOM_FREE    lv_psram_free
#define LV_MEM_CUSTOM_REALLOC lv_psram_realloc
// Unused while LV_MEM_CUSTOM is 1, and kept only so flipping back is one edit.
// The simulator has no PSRAM, so firmware/sim/lv_conf.h still runs the static
// pool at this size — that is where UI8_STRESS measures the real usage (77 KB
// worst case at 40 log rows, against the 20 the device keeps).
#define LV_MEM_SIZE (112U * 1024U)

// tick from Arduino millis()
#define LV_TICK_CUSTOM 1
#define LV_TICK_CUSTOM_INCLUDE "Arduino.h"
#define LV_TICK_CUSTOM_SYS_TIME_EXPR (millis())

// fonts
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_FONT_DEFAULT &lv_font_montserrat_16

// widgets used by the app
#define LV_USE_TABVIEW 1
#define LV_USE_CHART   1
#define LV_USE_KEYBOARD 1
#define LV_USE_LIST    1
#define LV_USE_MSGBOX  1
#define LV_USE_SPINBOX 1
#define LV_USE_ROLLER  1

#define LV_USE_LOG 0

#endif /*LV_CONF_H*/
#endif /*content enable*/
