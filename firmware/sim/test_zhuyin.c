// Host test for zhuyin.h -- the 注音 keyboard's segmenting and lookup.
//
// A golden image proves the keypad is drawn; it cannot prove that ㄋㄧㄠㄅㄨ
// finds 尿布. These are the two things that can silently be wrong: the greedy
// split of a run of symbols into syllables, and the packing that has to agree
// with the one tools/gen_zhuyin.py used when it built the tables. If the
// packing ever drifts, every lookup returns the wrong character and nothing
// else in the suite notices.
#include <stdio.h>
#include <string.h>
#include "../src/zhuyin.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL "); printf(__VA_ARGS__); \
                                       printf("  (%s:%d)\n", __FILE__, __LINE__); fails++; } } while (0)

static int has_cand(const char *sym, const char *want, int *rank) {
  uint16_t s[ZY_MAX_SYL]; ZyCand c[ZY_MAX_CAND];
  const int ns = zy_parse(sym, s, ZY_MAX_SYL, NULL);
  const int n = zy_candidates(s, ns, c, ZY_MAX_CAND);
  for (int i = 0; i < n; i++)
    if (strcmp(c[i].text, want) == 0) { if (rank) *rank = i; return 1; }
  if (rank) *rank = -1;
  return 0;
}

static void t_parse(void) {
  uint16_t s[ZY_MAX_SYL]; int partial = -1;

  // One syllable, all three slots.
  CHECK(zy_parse("ㄋㄧㄠ", s, ZY_MAX_SYL, &partial) == 1, "ㄋㄧㄠ is one syllable");
  CHECK(partial == 0, "ㄋㄧㄠ is closed");
  // Two syllables run together, which is how they arrive from the keypad:
  // there is no space key on it.
  CHECK(zy_parse("ㄋㄧㄠㄅㄨ", s, ZY_MAX_SYL, &partial) == 2, "ㄋㄧㄠㄅㄨ splits in two");
  CHECK(partial == 1, "the second syllable is still open (no final)");
  // An initial with no vowel is a syllable of its own (ㄓ, ㄕ, ㄗ...).
  CHECK(zy_parse("ㄓ", s, ZY_MAX_SYL, &partial) == 1, "a bare initial is a syllable");
  // Two initials in a row cannot be one syllable.
  CHECK(zy_parse("ㄅㄆ", s, ZY_MAX_SYL, &partial) == 2, "ㄅㄆ is two syllables");
  // A final cannot follow a final.
  CHECK(zy_parse("ㄚㄚ", s, ZY_MAX_SYL, &partial) == 2, "ㄚㄚ is two syllables");
  // Tone marks are not on the keypad, but a name restored from NVS could carry
  // one; it must be ignored rather than start a syllable.
  CHECK(zy_parse("ㄅㄨˋ", s, ZY_MAX_SYL, &partial) == 1, "a tone mark is skipped");
  CHECK(zy_parse("", s, ZY_MAX_SYL, &partial) == 0, "nothing typed, nothing parsed");
  CHECK(partial == 0, "nothing typed is not partial");

  // The buffer bound holds: eight syllables in, eight out, no overrun.
  const int n = zy_parse("ㄅㄚㄅㄚㄅㄚㄅㄚㄅㄚㄅㄚㄅㄚㄅㄚㄅㄚㄅㄚ", s, ZY_MAX_SYL, &partial);
  CHECK(n == ZY_MAX_SYL, "capped at ZY_MAX_SYL, got %d", n);
}

static void t_offsets(void) {
  // Choosing a word has to consume exactly the syllables it spelled and leave
  // the rest composing: pick 尿布 out of ㄋㄧㄠㄅㄨㄐㄧㄣ and ㄐㄧㄣ must still
  // be there. The offsets are how the keyboard knows where to cut.
  uint16_t s[ZY_MAX_SYL], off[ZY_MAX_SYL];
  const char *typed = "ㄋㄧㄠㄅㄨㄐㄧㄣ";
  const int n = zy_parse_at(typed, s, off, ZY_MAX_SYL, NULL);
  CHECK(n == 3, "three syllables, got %d", n);
  CHECK(off[0] == 0, "the first starts at 0, got %u", off[0]);
  CHECK(off[1] == 9, "the second starts after ㄋㄧㄠ (9 bytes), got %u", off[1]);
  CHECK(off[2] == 15, "the third starts after ㄅㄨ (15 bytes), got %u", off[2]);
  CHECK(strcmp(typed + off[2], "ㄐㄧㄣ") == 0, "what is left after two syllables");
}

static void t_pack_matches_the_table(void) {
  // The one invariant that cannot be seen: zy_pack() here and the packing in
  // tools/gen_zhuyin.py must agree. If they drift, this is the only thing in
  // the suite that says so.
  uint16_t s[ZY_MAX_SYL];
  zy_parse("ㄅㄨ", s, ZY_MAX_SYL, NULL);
  CHECK(s[0] == zy_pack(1, 2, 0), "ㄅㄨ packs as initial 1, medial 2");
  zy_parse("ㄦ", s, ZY_MAX_SYL, NULL);
  CHECK(s[0] == zy_pack(0, 0, 13), "ㄦ is a bare final");
  int found = 0;
  for (int i = zy_chars_lower(zy_pack(1, 2, 0));
       i < ZY_NCHARS && ZY_CHARS[i].syl == zy_pack(1, 2, 0); i++)
    if (ZY_CHARS[i].cp == 0x5E03) found = 1;          // 布
  CHECK(found, "布 is in the table under ㄅㄨ");
}

static void t_words(void) {
  int rank = -1;
  // The four things this keyboard exists to rename. Each must come back as a
  // WORD, not as two separate characters to pick one at a time.
  CHECK(has_cand("ㄋㄧㄠㄅㄨ", "尿布", &rank), "ㄋㄧㄠㄅㄨ -> 尿布");
  CHECK(rank == 0, "尿布 is the first candidate, got rank %d", rank);
  CHECK(has_cand("ㄧㄈㄨ", "衣服", &rank), "ㄧㄈㄨ -> 衣服");
  CHECK(has_cand("ㄅㄠㄐㄧㄣ", "包巾", &rank), "ㄅㄠㄐㄧㄣ -> 包巾");   // frequency 10: the cut
  CHECK(has_cand("ㄕㄡㄊㄠ", "手套", &rank), "ㄕㄡㄊㄠ -> 手套");
  // The ones a second baby's parent would reach for next.
  CHECK(has_cand("ㄨㄚㄗ", "襪子", &rank), "ㄨㄚㄗ -> 襪子");
  CHECK(has_cand("ㄇㄠㄗ", "帽子", &rank), "ㄇㄠㄗ -> 帽子");
  CHECK(has_cand("ㄎㄨㄗ", "褲子", &rank), "ㄎㄨㄗ -> 褲子");
  CHECK(has_cand("ㄨㄞㄊㄠ", "外套", &rank), "ㄨㄞㄊㄠ -> 外套");
}

static void t_single_characters(void) {
  uint16_t s[ZY_MAX_SYL]; ZyCand c[ZY_MAX_CAND];
  int rank = -1;
  // One syllable alone offers characters, most-used first.
  CHECK(has_cand("ㄅㄨ", "不", &rank), "ㄅㄨ offers 不");
  CHECK(rank == 0, "不 is the most-used ㄅㄨ, got rank %d", rank);
  CHECK(has_cand("ㄅㄨ", "布", &rank), "ㄅㄨ also offers 布");
  CHECK(rank > 0, "布 sits behind 不");

  // A syllable no word begins with still commits a character: that is the
  // escape hatch that keeps any name typeable.
  const int ns = zy_parse("ㄉㄨㄟ", s, ZY_MAX_SYL, NULL);
  CHECK(zy_candidates(s, ns, c, ZY_MAX_CAND) > 0, "ㄉㄨㄟ has candidates");
  CHECK(c[0].nsyl >= 1, "a candidate eats at least one syllable");

  // Nothing typed, nothing offered -- and no read of syl[0].
  CHECK(zy_candidates(s, 0, c, ZY_MAX_CAND) == 0, "no syllables, no candidates");

  // Every candidate fits its buffer and is a complete UTF-8 string.
  const int n2 = zy_candidates(s, ns, c, ZY_MAX_CAND);
  for (int i = 0; i < n2; i++) {
    const size_t len = strlen(c[i].text);
    CHECK(len > 0 && len < sizeof(c[i].text), "candidate %d length %zu", i, len);
    CHECK(len % 3 == 0, "candidate %d is whole CJK characters", i);
  }
}

static void t_no_tofu(void) {
  // Everything the keyboard can produce has to be a character the font was
  // built with -- tools/gen_cjk_font.sh takes its glyph list from the same
  // generator. The check here is the weaker half of that promise: every
  // codepoint in both tables is inside the CJK block the font covers.
  for (int i = 0; i < ZY_NCHARS; i++)
    if (!(ZY_CHARS[i].cp >= 0x4E00 && ZY_CHARS[i].cp <= 0x9FFF)) {
      CHECK(0, "ZY_CHARS[%d] is U+%04X, outside the CJK block", i, ZY_CHARS[i].cp);
      break;
    }
  for (int i = 0; i < ZY_NP2; i++)
    if (ZY_P2[i].c0 >= ZY_NCPS || ZY_P2[i].c1 >= ZY_NCPS) {
      CHECK(0, "ZY_P2[%d] names a character outside the set", i);
      break;
    }
  // The group index must be sorted and must end exactly at the row count, or a
  // lookup walks into another syllable's words.
  for (int i = 1; i <= ZY_NSYL_CODES; i++)
    if (ZY_P2_START[i] < ZY_P2_START[i - 1]) { CHECK(0, "ZY_P2_START not sorted at %d", i); break; }
  CHECK((int)ZY_P2_START[ZY_NSYL_CODES] == ZY_NP2, "the index ends at the last row");
}

int main(void) {
  printf("zhuyin: %d readings, %d words, %d characters\n", ZY_NCHARS, ZY_NP2, ZY_NCPS);
  t_parse();
  t_offsets();
  t_pack_matches_the_table();
  t_words();
  t_single_characters();
  t_no_tofu();
  if (fails) { printf("zhuyin: %d FAILED\n", fails); return 1; }
  printf("zhuyin: all checks passed\n");
  return 0;
}
