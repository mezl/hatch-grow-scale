#include "ui8_i18n.h"

#define X_ROW(id, en, zh) {en, zh},
static const char *const STR[UI8_NSTR][UI8_NLANG] = { UI8_STRINGS(X_ROW) };
#undef X_ROW

static int s_lang = UI8_LANG_EN;

void ui8_set_lang(int lang) {
#ifdef UI8_NO_CJK
  (void)lang;                      // no CJK face in this image: English only
#else
  if (lang >= 0 && lang < UI8_NLANG) s_lang = lang;
#endif
}
int  ui8_lang(void) { return s_lang; }

const char *ui8_tr(int id) {
  if (id < 0 || id >= UI8_NSTR) return "";
  const char *s = STR[id][s_lang];
  return s ? s : STR[id][UI8_LANG_EN];     // fall back rather than render nothing
}
