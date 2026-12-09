// LVGL 9 config for the ESP-LCD app port (JC3248W535, 480x320, 16-bit).
// Partial config — lv_conf_internal.h fills defaults for anything not set here.
// Enabled via -DLV_CONF_INCLUDE_SIMPLE (see platformio.ini env:esp-app).
#if 1
#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

#define LV_COLOR_DEPTH 16
// Byte-swap is done in the flush callback (QSPI panel), not here.

// --- Memory: use clib malloc so LVGL objects can land in PSRAM heap ---
#define LV_USE_STDLIB_MALLOC   LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING   LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF  LV_STDLIB_CLIB

// --- Tick: we feed millis() via lv_tick_set_cb() in setup ---
#define LV_USE_OS  LV_OS_NONE

// --- Rendering ---
// No CPU-specific draw assembly: LVGL ships ARM Helium/NEON .S files that the
// Xtensa (ESP32) assembler can't build — force the portable C path. (The .S files
// are also emptied at build time by skip_lvgl_asm.py, since they #include C headers
// before their arch guard and choke the assembler regardless of this flag.)
#define LV_USE_DRAW_SW_ASM LV_DRAW_SW_ASM_NONE
#define LV_DRAW_SW_SUPPORT_RGB565_SWAPPED 1
#define LV_DRAW_BUF_ALIGN 4

// --- Fonts (app uses a few sizes) ---
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_FONT_DEFAULT &lv_font_montserrat_16

// --- Widgets we need for the app (charts, lists, keyboard, tabs, dialogs) ---
#define LV_USE_CHART   1
#define LV_USE_KEYBOARD 1
#define LV_USE_TABVIEW 1
#define LV_USE_LIST    1
#define LV_USE_MSGBOX  1
#define LV_USE_SPINBOX 1
#define LV_USE_ROLLER  1

// --- Diagnostics during bring-up ---
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_USE_PERF_MONITOR 1   // shows FPS/CPU overlay — useful for M0

#endif /*LV_CONF_H*/
#endif /*End of "Content enable"*/
