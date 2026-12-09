// Bopomofo (注音) input: turn the symbols a thumb typed into candidate words.
//
// Header-only and free of LVGL, Arduino and the heap, for the same reason
// dayhist.h is: the simulator can then compile the REAL function rather than a
// copy of it, and firmware/sim/test_zhuyin.c can prove the lookups against the
// shipped dictionary. zhuyin_dict.h beside it is generated -- see
// tools/gen_zhuyin.py for where the data comes from and why the character set
// is Big5 level 1.
//
// WHAT IT DOES NOT DO: tones. The keypad has 37 symbol keys and no tone key
// (four more would not fit at 44 px), so a syllable is matched toneless and
// the candidates come back in frequency order. For two- and three-syllable
// words that is nearly always enough: ㄋㄧㄠㄅㄨ offers 尿布 first, because
// the phrase table is consulted before the character table.
#pragma once
#include <stdint.h>
#include <string.h>

#include "zhuyin_dict.h"

#define ZY_MAX_SYL   8            // syllables held while composing
#define ZY_MAX_CAND  40           // candidates handed back for one lookup

// U+3105..U+3119 initials, U+311A..U+3126 finals, U+3127..U+3129 medials.
enum { ZY_CL_NONE = -1, ZY_CL_INITIAL = 0, ZY_CL_MEDIAL = 1, ZY_CL_FINAL = 2 };

typedef struct {
  char text[16];                  // UTF-8, NUL-terminated: 1..3 CJK characters
  uint8_t nsyl;                   // how many of the composing syllables it eats
} ZyCand;

static inline int zy_class(uint32_t cp) {
  if (cp >= 0x3105 && cp <= 0x3119) return ZY_CL_INITIAL;
  if (cp >= 0x311A && cp <= 0x3126) return ZY_CL_FINAL;
  if (cp >= 0x3127 && cp <= 0x3129) return ZY_CL_MEDIAL;
  return ZY_CL_NONE;
}
static inline int zy_index(uint32_t cp) {       // 1-based within its class
  switch (zy_class(cp)) {
    case ZY_CL_INITIAL: return (int)(cp - 0x3105) + 1;
    case ZY_CL_FINAL:   return (int)(cp - 0x311A) + 1;
    case ZY_CL_MEDIAL:  return (int)(cp - 0x3127) + 1;
  }
  return 0;
}
// The same packing tools/gen_zhuyin.py used: initial*56 + medial*14 + final,
// each 1-based with 0 for "absent". 0 is not a syllable.
static inline uint16_t zy_pack(int ini, int med, int fin) {
  return (uint16_t)(ini * 4 * 14 + med * 14 + fin);
}

// --- UTF-8, just enough of it -------------------------------------------
static inline const char *zy_utf8_next(const char *s, uint32_t *cp) {
  const unsigned char *p = (const unsigned char *)s;
  if (!*p) { *cp = 0; return s; }
  if (*p < 0x80)        { *cp = *p; return s + 1; }
  if ((*p & 0xE0) == 0xC0) { *cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); return s + 2; }
  if ((*p & 0xF0) == 0xE0) {
    *cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    return s + 3;
  }
  *cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
        ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
  return s + 4;
}
static inline int zy_utf8_put(char *dst, uint32_t cp) {   // returns bytes written
  if (cp < 0x80)   { dst[0] = (char)cp; return 1; }
  if (cp < 0x800)  { dst[0] = (char)(0xC0 | (cp >> 6)); dst[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
  dst[0] = (char)(0xE0 | (cp >> 12));
  dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
  dst[2] = (char)(0x80 | (cp & 0x3F));
  return 3;
}

// --- composing ----------------------------------------------------------
// Split a run of typed symbols into syllables, greedily: initial, then medial,
// then final, and a symbol that cannot extend the syllable under construction
// starts the next one. ㄋㄧㄠㄅㄨ -> ㄋㄧㄠ | ㄅㄨ. Returns the syllable count;
// *partial, when given, says the last one is still open (no final yet), which
// is the normal state halfway through a word.
// off, when given, receives the BYTE offset each syllable starts at, which is
// what lets the keyboard drop the syllables a chosen word just consumed and
// keep the rest of what was typed.
static inline int zy_parse_at(const char *sym, uint16_t *out, uint16_t *off, int max,
                              int *partial) {
  int n = 0, ini = 0, med = 0, fin = 0, have = 0;
  uint32_t cp;
  const char *p = sym;
  const char *tok = sym;
  while (*p && n < max) {
    const char *here = p;
    p = zy_utf8_next(p, &cp);
    const int cl = zy_class(cp);
    if (cl == ZY_CL_NONE) continue;              // a tone mark or stray glyph
    const int idx = zy_index(cp);
    int starts_new = 0;
    if (cl == ZY_CL_INITIAL)      starts_new = have;                  // ㄅ always opens one
    else if (cl == ZY_CL_MEDIAL)  starts_new = (med || fin);
    else                          starts_new = (fin != 0);
    if (starts_new) {
      if (off) off[n] = (uint16_t)(tok - sym);
      out[n++] = zy_pack(ini, med, fin);
      ini = med = fin = 0; have = 0;
      tok = here;
      if (n >= max) break;
    }
    if (!have) tok = here;
    if (cl == ZY_CL_INITIAL) ini = idx;
    else if (cl == ZY_CL_MEDIAL) med = idx;
    else fin = idx;
    have = 1;
  }
  if (have && n < max) {
    if (off) off[n] = (uint16_t)(tok - sym);
    out[n++] = zy_pack(ini, med, fin);
  }
  if (partial) *partial = have && !fin;          // still open: ㄅ, ㄅㄨ, ...
  return n;
}
static inline int zy_parse(const char *sym, uint16_t *out, int max, int *partial) {
  return zy_parse_at(sym, out, NULL, max, partial);
}

// --- lookup -------------------------------------------------------------
static inline int zy_chars_lower(uint16_t syl) {     // first index with this syllable
  int lo = 0, hi = ZY_NCHARS;
  while (lo < hi) {
    const int mid = (lo + hi) / 2;
    if (ZY_CHARS[mid].syl < syl) lo = mid + 1; else hi = mid;
  }
  return lo;
}
static inline int zy_cand_push(ZyCand *out, int n, int max, const char *txt, int len, int nsyl) {
  if (n >= max || len <= 0 || len >= (int)sizeof(out[0].text)) return n;
  for (int i = 0; i < n; i++)                        // a word can be reached two ways
    if ((int)strlen(out[i].text) == len && memcmp(out[i].text, txt, (size_t)len) == 0) return n;
  memcpy(out[n].text, txt, (size_t)len);
  out[n].text[len] = '\0';
  out[n].nsyl = (uint8_t)nsyl;
  return n + 1;
}

// Candidates for what has been typed so far, best first: the two-syllable
// words that match both syllables, then single characters for the first
// syllable. A single character is always offered, so any syllable can be
// committed even when no word in the dictionary starts with it -- which is how
// a name the corpus has never seen (安撫巾) still gets typed.
static inline int zy_candidates(const uint16_t *syl, int nsyl, ZyCand *out, int max) {
  int n = 0;
  if (nsyl <= 0 || syl[0] == 0 || syl[0] >= ZY_NSYL_CODES) return 0;
  if (nsyl >= 2 && syl[1] && syl[1] < ZY_NSYL_CODES) {
    const uint32_t lo = ZY_P2_START[syl[0]], hi = ZY_P2_START[syl[0] + 1];
    for (uint32_t i = lo; i < hi && n < max; i++) {       // already frequency-ordered
      if (ZY_P2[i].syl1 != syl[1]) continue;
      char b[8];
      int len = zy_utf8_put(b, ZY_CPS[ZY_P2[i].c0]);
      len += zy_utf8_put(b + len, ZY_CPS[ZY_P2[i].c1]);
      n = zy_cand_push(out, n, max, b, len, 2);
    }
  }
  for (int i = zy_chars_lower(syl[0]); i < ZY_NCHARS && ZY_CHARS[i].syl == syl[0]; i++) {
    char b[4];
    const int len = zy_utf8_put(b, ZY_CHARS[i].cp);
    n = zy_cand_push(out, n, max, b, len, 1);
    if (n >= max) break;
  }
  return n;
}
