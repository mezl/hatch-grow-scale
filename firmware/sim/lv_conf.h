// LVGL 8 config for the headless PC simulator (firmware/sim). Mirrors
// firmware/lvconf8/lv_conf.h (same color depth, fonts, widgets) so the preview
// matches the device — the ONLY difference is the tick source: the sim calls
// lv_tick_inc() manually instead of Arduino millis().
#if 1
#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

#define LV_COLOR_DEPTH 16
#define LV_COLOR_16_SWAP 0

#define LV_MEM_CUSTOM 0
// NOT a model of the device. firmware/lvconf8/lv_conf.h sets LV_MEM_CUSTOM 1
// and routes every LVGL allocation to the 8 MB PSRAM (lv_psram_alloc), so the
// device has no 112 KB pool to overflow -- that number dates from before the
// PSRAM switch. Here it is only the simulator's own ceiling, and at 112 KB it
// had become the binding constraint: UI8_STRESS=40 with a setup sheet open
// segfaulted on a NULL from lv_mem_alloc, which on a GOLDEN render would have
// meant missing widgets pinned as the expected output rather than a crash.
#define LV_MEM_SIZE (512U * 1024U)

// tick supplied manually by the sim harness (lv_tick_inc)
#define LV_TICK_CUSTOM 0

// fonts — identical set to the firmware config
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
