// UI strings, English and Traditional Chinese.
//
// One X-macro list drives three things that must never drift apart: the string
// IDs, the lookup table, and the set of glyphs baked into the CJK font. The font
// is generated FROM this file (tools/gen_cjk_font.sh scrapes the non-ASCII
// characters out of it), so adding a translated string and forgetting to add its
// glyphs is not a failure mode that exists here — regenerate and it is covered.
//
// Montserrat has no CJK glyphs at all, and LVGL's bundled simsun_16_cjk is a
// 1414-glyph Simplified subset — wrong script, and ~700 KB of flash for coverage
// we cannot verify. A subset built from Noto Sans CJK TC is a few tens of KB and
// contains exactly the characters below.
#pragma once

enum { UI8_LANG_EN = 0, UI8_LANG_ZH_TW, UI8_NLANG };

// X(id, english, traditional-chinese)
#define UI8_STRINGS(X)                                                                        \
  /* tab bar */                                                                               \
  X(TAB_SCALE,    "Scale",                        "磅秤")                                      \
  X(TAB_LOG,      "Log",                          "紀錄")                                      \
  X(TAB_GROWTH,   "Growth",                       "成長")                                      \
  X(TAB_WEIGHTS,  "Weights",                      "體重")                                      \
  X(TAB_TODAY,    "Today",                        "今日")                                      \
  X(TAB_TARE,     "Tare",                         "扣重")                                      \
  X(TAB_MORE,     "More",                         "設定")                                      \
  /* scale tab */                                                                             \
  X(BTN_TARE,     "Tare",                         "歸零")                                      \
  X(BTN_RECORD,   "Record",                       "記錄")                                      \
  X(BTN_UNDO_TARE,"Undo zero",                    "復原歸零")                                   \
  X(ST_TARING,    "zeroing - hands off until it settles",                                       \
                  "歸零中 - 請勿碰觸，等待讀數穩定")                                             \
  X(ST_TARE_BUSY, "%d g on the pad - lift it off to zero",                                      \
                  "秤面有 %d 克 - 取下後才能歸零")                                               \
  X(ST_TARE_ABORT,"not steady - nothing zeroed, try again",                                     \
                  "讀數不穩 - 沒有歸零，請再試一次")                                             \
  X(ST_TARE_UNDONE,"zero restored",                "已復原上一個零點")                           \
  X(ST_NOTHING,   "nothing on the pad to record", "秤面上沒有東西可記錄")                       \
  X(BTN_WFW,      "Weigh-Feed-Weigh",             "餵奶前後秤重")                               \
  X(BTN_END_FEED, "End feed",                     "結束餵奶")                                   \
  X(BTN_CANCEL,   "Cancel",                       "取消")                                      \
  X(ST_CONNECTING,"connecting to scale...",       "連接磅秤中...")                              \
  X(LBL_LIVE,     "live now",                     "目前讀數")                                   \
  X(LBL_TORECORD, "will record",                  "記錄值")                                     \
  X(ST_INTAKE,    "intake %d g ",                 "攝取 %d 克 ")                                \
  X(ST_WFW_START, "start %s - feed, then End",    "起始 %s，餵奶後按結束")                        \
  /* tare items — shared by the Scale toggles and the Tare tab */                             \
  X(ITEM_DIAPER,  "Diaper",                       "尿布")                                      \
  X(ITEM_CLOTHES, "Clothes",                      "衣服")                                      \
  X(ITEM_SWADDLE, "Swaddle",                      "包巾")                                      \
  X(ITEM_GLOVES,  "Mittens",                      "手套")                                      \
  X(BTN_WEIGH,    "Weigh",                        "秤重")                                      \
  X(BTN_CLEAR,    "Clear",                        "清除")                                      \
  X(TARE_SUB,     "subtracting %d g",             "扣除 %d 克")                                 \
  X(TARE_PAD,     "pad: %d g",                    "秤面 %d 克")                                 \
  X(TARE_PAD_NA,  "pad: -- g",                    "秤面 -- 克")                                 \
  /* 464 px of 16 px Montserrat is 53 characters, measured by clipping one:
     the English line has to say both things inside that. */                    \
  X(TARE_HINT,    "Weigh an item alone. Tap its name to rename it.",                           \
                  "將物品單獨放在秤面上再按秤重；點名稱可改名")                                   \
  /* log tab */                                                                                \
  X(SEC_FEEDING,  "Feeding",                      "餵奶")                                      \
  X(SEC_DIAPER,   "Diaper",                       "尿布")                                      \
  X(SEC_SLEEP,    "Sleep / Pump",                 "睡眠 / 擠奶")                                \
  X(SEC_NOTE,     "Note",                         "備註")                                      \
  X(OPT_LEFT,     "Left",                         "左側")                                      \
  X(OPT_RIGHT,    "Right",                        "右側")                                      \
  X(OPT_BOTH,     "Both",                         "雙側")                                      \
  X(OPT_BOTTLE,   "Bottle",                       "瓶餵")                                      \
  X(OPT_WET,      "Wet",                          "尿濕")                                      \
  X(OPT_DIRTY,    "Dirty",                        "排便")                                      \
  X(OPT_WET_DIRTY,"Wet + Dirty",                  "尿濕+排便")                                 \
  X(OPT_START_SLP,"Start sleep",                  "開始睡眠")                                   \
  X(OPT_STOP_SLP, "Stop sleep",                   "結束睡眠")                                   \
  X(OPT_PUMP_L,   "Pump L",                       "擠奶 左")                                    \
  X(OPT_PUMP_R,   "Pump R",                       "擠奶 右")                                    \
  X(OPT_FUSSY,    "Fussy",                        "哭鬧")                                      \
  X(OPT_HAPPY,    "Happy",                        "開心")                                      \
  X(OPT_MEDS,     "Meds",                         "用藥")                                      \
  X(OPT_TEMP,     "Temp",                         "量體溫")                                     \
  /* growth / weights */                                                                       \
  X(GR_LIVE,      "Live",                         "即時")                                      \
  X(GR_DAYS,      "Days",                         "每日")                                      \
  X(GR_WEEKS,     "Weeks",                        "每週")                                      \
  X(GR_MONTHS,    "Months",                       "每月")                                      \
  X(GR_CAP_LIVE,  "last 20 hours on the pad",     "磅秤上 過去 20 小時")                         \
  X(GR_CAP_DAYS,  "%d days   %s to %s",           "%d 天   %s 到 %s")                          \
  X(GR_CAP_WEEKS, "%d weeks   %s to %s",          "%d 週   %s 到 %s")                          \
  X(GR_CAP_MONTH, "%d months   %s to %s",         "%d 個月   %s 到 %s")                     \
  /* one bucket: oldest and newest are the same reading, so say it once */     \
  X(GR_CAP_DAY1,  "one day   %s",                 "1 天   %s")                              \
  X(GR_CAP_WEEK1, "one week   %s",                "1 週   %s")                              \
  X(GR_CAP_MON1,  "one month   %s",               "1 個月   %s")                            \
  X(W_NONE,       "No recorded weights yet",      "尚無體重紀錄")                                \
  X(W_TODAY,      "Today",                        "今天")                                      \
  X(W_OLDER,      "+ %d older - see Home Assistant",                                            \
                  "+ 另有 %d 筆 - 見 Home Assistant")                                          \
  /* today tab */                                                                              \
  X(TD_FEEDS,     "feeds",                        "餵奶")                                      \
  X(TD_DIAPERS,   "diapers",                      "尿布")                                      \
  X(TD_SLEEPS,    "sleeps",                       "睡眠")                                      \
  X(TD_NONE,      "no activity yet",              "尚無活動")                                   \
  /* more tab */                                                                                \
  X(M_UNITS,      "Units",                        "單位")                                      \
  X(M_BRIGHT,     "LCD brightness",               "螢幕亮度")                                   \
  X(M_TIMEOUT,    "Screen timeout",               "螢幕逾時")                                   \
  X(M_LANGUAGE,   "Language",                     "語言")                                      \
  X(M_TABS,       "Tabs to show",                 "顯示的分頁")                                 \
  X(M_LAYOUT,     "Scale layout",                 "磅秤版面")                                   \
  X(LAY_CHECKLIST,"Checklist",                    "清單")                                       \
  X(LAY_RAIL,     "Rail",                         "側欄")                                       \
  X(LANG_NAME_EN, "English",                      "English")                                  \
  X(LANG_NAME_ZH, "繁體中文",                      "繁體中文")                                      \
  X(M_NEVER,      "Never",                        "永不")                                      \
  X(M_NEVER_SLP,  "Never sleep",                  "永不休眠")                                   \
  X(M_BATTERY,    "Battery",                      "電量")                                      \
  X(M_DEVICE,     "Device",                       "裝置")                                      \
  X(M_CONN,       "connectivity",                 "連線")                                      \
  /* live status, formatted by the firmware */                                                \
  X(ST_LIVE,      "live",                         "即時")                                      \
  X(ST_LIVE_PH,   "live  -  phone connected",     "即時 - 手機已連線")                           \
  X(ST_SETTLED,   "settled  %d g  (%s)",          "已穩定 %d 克（%s）")                          \
  X(ST_AVERAGING, "averaging %us  -  %d +/- %d g  (%s)",                                       \
                  "平均中 %u 秒 - %d +/- %d 克（%s）")                                          \
  X(ST_TOO_HEAVY, "%d g - too heavy, hands off the pad",                                       \
                  "%d 克 - 過重，請勿按住秤面")                                                 \
  X(ST_TOO_LIGHT, "%d g - too light, baby not fully on",                                       \
                  "%d 克 - 過輕，寶寶未完全躺好")                                               \
  X(MO_CALM,      "calm",                         "安靜")                                      \
  X(MO_WRIGGLE,   "wriggling",                    "扭動")                                      \
  X(MO_ACTIVE,    "active",                       "好動")                                      \
  X(MO_KICKING,   "kicking",                      "踢動")                                      \
  /* toasts and live text formatted by app8.cpp. Until now these were written
     as English literals at the call site, so the Chinese UI answered every
     button press in English — "recording..." on every Record. */          \
  X(ST_NO_SCALE,  "no scale",                     "磅秤未連線")                                 \
  X(ST_TARED,     "tared - 0 g",                  "已歸零 - 0 克")                              \
  X(ST_TARED_UNS, "tared (unsettled)",            "已歸零（讀數未穩）")                          \
  X(ST_HOLD_STILL,"hold still - not settled yet", "請勿碰觸 - 讀數尚未穩定")                      \
  X(ST_NOT_ITEM,  "%d g is not a %s - put it alone on the pad",                                \
                  "%d 克不像是%s - 請單獨放在秤面上")                                            \
  X(ST_ITEM_SET,  "%s = %d g",                    "%s = %d 克")                                 \
  X(ST_WEIGH_1ST, "weigh it first",               "請先秤重")                                    \
  X(ST_RECORDING, "recording...",                 "記錄中...")                                   \
  X(ST_REC_ANYWAY,"%s! recorded %d g anyway",     "%s！仍記錄 %d 克")                            \
  X(ST_NOT_BABY,  "not the baby",                 "不是寶寶")                                    \
  X(ST_NOT_ON,    "baby not fully on",            "寶寶未完全躺好")                               \
  X(ST_REC_CONF,  "recorded +/-%d g (%s)",        "已記錄 +/-%d 克（%s）")                        \
  X(ST_LOGGED,    "logged: %s",                   "已記錄：%s")                                  \
  X(ST_SLEEP_ON,  "sleep started",                "開始睡眠")                                    \
  X(ST_SLEEPING,  "sleeping  %lu:%02lu",          "睡眠中  %lu:%02lu")                           \
  X(ST_WFW_SETTLE,"start +/-%d g - let it settle first",                                       \
                  "起始 +/-%d 克 - 請先等讀數穩定")                                              \
  X(ST_WFW_CANCEL,"feed cancelled - nothing logged",                                           \
                  "已取消餵奶 - 沒有記錄")                                                       \
  X(ST_CLOUD_TEST,"cloud test OK",                "雲端測試成功")                                \
  X(ST_CLOUD_OK,  "synced to Hatch",              "已同步到 Hatch")                              \
  X(ST_CLOUD_FAIL,"cloud sync failed",            "雲端同步失敗")                                \
  /* Not a failure. The weigh-in is on flash and goes up by itself when the
     radio returns -- saying "failed" for that is what made a safe outage look
     like a lost measurement. */                                            \
  X(ST_CLOUD_QUEUED,"saved - will sync when online",                                            \
                  "已存本機 - 連上線後自動補傳")                                                 \
  /* the on-screen half of a log entry. The MQTT payload keeps the English
     words below as its API — see logEvent(). */                            \
  X(EV_FEED,      "feed",                         "餵奶")                                       \
  X(EV_DIAPER,    "diaper",                       "尿布")                                       \
  X(EV_PUMP,      "pump",                         "擠奶")                                       \
  X(EV_SLEEP,     "sleep",                        "睡眠")                                       \
  X(EV_NOTE,      "note",                         "備註")                                       \
  X(EV_MINUTES,   "%d min",                       "%d 分鐘")                                     \
  X(EV_WFW,       "wfw %d g",                     "攝取 %d 克"    )                              \
  /* connectivity line on More */                                           \
  X(CN_FMT,       "WiFi: %s  -  HA: %s  -  phone: %s",                                         \
                  "WiFi: %s - HA: %s - 手機: %s")                                                \
  X(CN_CONNECTED, "connected",                    "已連線")                                      \
  X(CN_OFF,       "off",                          "關閉")                                        \
  X(CN_ONLINE,    "online",                       "上線")                                        \
  X(CN_YES,       "yes",                          "已連線")                                      \
  X(CN_NONE,      "none",                         "無")                              \
  /* scale picker: the first screen a new owner has to get through, and the only    \
     way anyone can learn their own scale's BLE address without a computer. */      \
  X(M_SCALE,      "Paired scale",                 "已配對磅秤")                          \
  X(SC_PICK,      "Pick a scale",                 "選擇磅秤")                           \
  X(SC_SCAN,      "Scan for scales",              "掃描磅秤")                           \
  X(SC_SCANNING,  "scanning...",                  "掃描中...")                         \
  X(SC_NONE,      "no scales found - is it awake?","找不到磅秤 - 它醒著嗎？")                 \
  X(SC_FOUND,     "%d found",                     "找到 %d 台")                        \
  X(SC_LINKED,    "connected - scan again to switch","已連線 - 要換磅秤請按重新掃描")           \
  X(SC_NOOTHER,   "no other scale nearby",        "附近沒有其他磅秤")                     \
  X(SC_NOTSET,    "not set",                      "未設定")                            \
  X(SC_AGAIN,     "Scan again",                   "重新掃描")                           \
  X(SC_CLOSE,     "Close",                        "關閉")                             \
  X(SC_SAVED,     "saved - restarting",           "已儲存 - 重新啟動")                     \
  /* ---- the record-time plausibility guard ----                                   \
     A reading that does not fit the curve is almost always the baby not being    \
     all the way on the pad. The sheet does not refuse it -- it makes you look. */\
  X(RC_TITLE,     "Unusual reading",              "讀數異常")                          \
  X(RC_BAND,      "expected %d - %d g today",      "今天預期 %d - %d g")                 \
  X(RC_HINT,      "%s - record it only if that is really the weight", \
                  "%s - 確定是這個重量再記錄")                                      \
  X(RC_KEEP,      "Record anyway",                "仍然記錄")                          \
  /* ---- setup sheets: everything a brand-new device needs before it works ----    \
     Wi-Fi, the broker and the baby's birth weight were compile-time constants,     \
     so owning one of these meant owning the toolchain. Each is now a sheet. */     \
  X(M_WIFI,       "Wi-Fi network",                "Wi-Fi 網路")                       \
  X(WF_PICK,      "Pick a network",               "選擇網路")                           \
  X(WF_CHANGE,    "Change Wi-Fi",                 "更換 Wi-Fi")                       \
  X(WF_NONE,      "no networks found",            "找不到網路")                          \
  X(WF_PASS,      "Password for %s",              "%s 的密碼")                         \
  X(WF_OPEN,      "open",                         "開放")                             \
  X(WF_AGAIN,     "%d found, scanning again...",  "已有 %d 個，重新掃描中...")               \
  X(M_MQTT,       "Home Assistant (MQTT)",        "Home Assistant (MQTT)")          \
  X(MQ_TITLE,     "MQTT broker",                  "MQTT 伺服器")                       \
  X(MQ_EDIT,      "Change broker",                "更改伺服器")                          \
  X(MQ_FIND,      "Find on network",              "自動尋找")                           \
  X(MQ_HOST,      "Host",                         "位址")                             \
  X(MQ_PORT,      "Port",                         "連接埠")                            \
  X(MQ_USER,      "Username",                     "帳號")                             \
  X(MQ_PASS,      "Password",                     "密碼")                             \
  X(MQ_SEARCHING, "looking for a broker...",      "搜尋伺服器中...")                      \
  X(MQ_GOT,       "found %s",                     "找到 %s")                          \
  X(MQ_NOTFOUND,  "nothing advertising _mqtt._tcp","沒有裝置廣播 _mqtt._tcp")             \
  X(M_BABY,       "Baby",                         "寶寶")                             \
  X(BB_TITLE,     "Birth weight and date",        "出生體重與日期")                        \
  X(BB_WEIGHT,    "Birth weight (g)",             "出生體重（克）")                        \
  X(BB_DATE,      "Birth date",                   "出生日期")                           \
  X(BB_OFF,       "not set - no plausibility check","未設定 - 不檢查合理範圍")                \
  X(SET_EDIT,     "Edit",                         "編輯")                             \
  X(SET_SAVE,     "Save and restart",             "儲存並重新啟動")                        \
  X(SET_SAVE2,    "Save",                         "儲存")                             \
  X(SET_SAVED,    "saved",                        "已儲存")                            \
  /* ---- More tab: the two sub-pages ---- */                                     \
  X(M_SETUP,      "Setup",                        "初次設定")                         \
  X(M_GENERAL,    "General",                      "一般")                             \
  /* ---- renaming a tare item ---- */                                              \
  X(M_ITEMNAMES,  "Tare item names",              "扣重項目名稱")                       \
  X(RN_HINT,      "Leave it empty for the built-in name",                           \
                  "留空即恢復原本的名稱")                                              \
  X(KB_ZHUYIN,    "注音",                          "注音")                             \
  X(KB_ABC,       "ABC",                          "ABC")

#define X_ENUM(id, en, zh) UI8_S_##id,
enum { UI8_STRINGS(X_ENUM) UI8_NSTR };
#undef X_ENUM

#ifdef __cplusplus
extern "C" {
#endif

void        ui8_set_lang(int lang);   // UI8_LANG_*; rebuilds nothing on its own
int         ui8_lang(void);
const char *ui8_tr(int id);           // the string for the current language

#ifdef __cplusplus
}
#endif
