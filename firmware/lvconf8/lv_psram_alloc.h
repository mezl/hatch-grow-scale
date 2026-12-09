// LVGL heap allocator for the device build.
//
// LV_MEM_SIZE reserves a STATIC array whether LVGL uses it or not. At 112 KB
// that left ~29 KB of internal heap with a 19 KB largest block, and a TLS
// handshake (tens of KB, in big contiguous chunks) simply could not start — the
// Hatch cloud sync failed as a bare connect error that looks nothing like OOM.
//
// So let LVGL allocate on demand, preferring the 8 MB of PSRAM this board has
// and never uses. Falls back to internal RAM if PSRAM is missing or full, so a
// PSRAM problem degrades to the old behaviour instead of a blank screen.
#pragma once
#include <stdlib.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static inline void *lv_psram_alloc(size_t n) {
  void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
static inline void  lv_psram_free(void *p) { heap_caps_free(p); }
static inline void *lv_psram_realloc(void *p, size_t n) {
  void *q = heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return q ? q : heap_caps_realloc(p, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
#else                                   // host simulator: plain libc
static inline void *lv_psram_alloc(size_t n) { return malloc(n); }
static inline void  lv_psram_free(void *p) { free(p); }
static inline void *lv_psram_realloc(void *p, size_t n) { return realloc(p, n); }
#endif
