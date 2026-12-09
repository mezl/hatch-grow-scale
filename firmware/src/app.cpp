// ============================================================================
//  M0 — FOUNDATION BRING-UP  (ESP-LCD app port, Milestone 0)
//  Goal: prove Arduino-3.x + LVGL 9 + AXS15231B *display AND touch* on the
//  JC3248W535 before building the app on top. This is the go/no-go gate.
//
//  What it does: inits the QSPI panel, runs LVGL, draws a title + a tap-counter
//  button + a live touch-coordinate readout, and scans I2C at boot so we can
//  confirm the touch controller address. Retains WiFi + OTA + log so we can
//  iterate remotely (nc hatch-grow.local 2323 ; tools/remote-flash.sh).
//
//  THINGS TO VERIFY ON-BOARD (the whole point of M0):
//   - Touch I2C pins (TP_SDA/TP_SCL) and address (TP_ADDR) — confirm via the
//     boot I2C scan log.
//   - Touch read command + byte layout for this panel (axs_read()).
//   - Axis mapping / rotation for landscape (map_touch()).
//  Build: pio run -e esp-app -t upload      (Arduino 3.x env)
// ============================================================================
#include <Arduino.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include <lvgl.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <ArduinoOTA.h>
#include <NimBLEDevice.h>
#include "secrets.h"

static void L(const char *fmt, ...);   // fwd decl (defined in the WiFi-log section; BLE callbacks use it)

// ============ BLE dual-role: central to the real scale + peripheral clone for the phone ============
// Proven proxy (docs/RELAY_PROXY_REPORT.md) ported to NimBLE 2.x, so the phone Hatch app + ESP LCD +
// HA all use the scale at once. Golden rule: forward phone writes NON-BLOCKING (a blocking with-
// response write inside the host task stalls everything -> both links die).
static const char *SCALE_ADDR = "c7:84:05:9c:5d:98";                    // random-static addr
static NimBLEUUID SVC ("02230000-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_ADC("02230001-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_CAL("02230002-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_003("02230003-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_004("02230004-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_RX ("02230005-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_006("02230006-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_007("02230007-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID DFU_SVC ("00001530-1212-efde-1523-785feabcd123");
static NimBLEUUID DFU_1531("00001531-1212-efde-1523-785feabcd123");
static NimBLEUUID DFU_1532("00001532-1212-efde-1523-785feabcd123");
static const double SLOPE = 0.009481;                    // grams = (adc - tare) * SLOPE

static NimBLEClient *bcli = nullptr;
static NimBLERemoteCharacteristic *rc_adc, *rc_rx, *rc_006, *rc_007, *rc_003, *rc_004, *rc_dfu1;
static std::string cal_val, adv_val, model_v, serial_v, fw_v, hw_v, manu_v, batt_v;
static NimBLEServer *srv = nullptr;
static NimBLECharacteristic *pc_adc, *pc_rx, *pc_006, *pc_007, *pc_cal, *pc_batt, *pc_dfu1;
static NimBLECharacteristic *pc_model, *pc_serial, *pc_fw, *pc_hw, *pc_manu;
static volatile bool phoneConn = false, bleConn = false, g_advertising = false, g_phoneWeighing = false;
static volatile int g_phoneCount = 0;
static volatile uint32_t s_adc = 0, s_lastMs = 0; static volatile bool s_new = false;
static uint32_t g_tare = 0; static bool g_tared = false;

// scale notify -> forward to the phone clone + tap ADC for the LCD/HA
static void onScaleAdc(NimBLERemoteCharacteristic *, const uint8_t *d, size_t n, bool) {
  // Only flood the phone with ADC once it's WEIGHING; during the tare handshake the peripheral
  // link must be free for the tare data + terminal OK (else the OK notification gets dropped).
  if (phoneConn && g_phoneWeighing && pc_adc) { pc_adc->setValue(d, n); pc_adc->notify(); }
  if (n >= 3) { s_adc = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16); s_new = true; s_lastMs = millis(); }
}
static void fwd(NimBLECharacteristic *pc, const uint8_t *d, size_t n) { if (phoneConn && pc) { pc->setValue(d, n); pc->notify(); } }
static void onScaleRx (NimBLERemoteCharacteristic *, const uint8_t *d, size_t n, bool) { fwd(pc_rx, d, n); L("s->005[%d] %02X%02X\n", (int)n, n ? d[0] : 0, n > 1 ? d[1] : 0); }
static void onScale006(NimBLERemoteCharacteristic *, const uint8_t *d, size_t n, bool) { fwd(pc_006, d, n); L("s->006[%d] %02X%02X <- OK channel\n", (int)n, n ? d[0] : 0, n > 1 ? d[1] : 0); }
static void onScale007(NimBLERemoteCharacteristic *, const uint8_t *d, size_t n, bool) { fwd(pc_007, d, n); }
static void onScaleDfu(NimBLERemoteCharacteristic *, const uint8_t *d, size_t n, bool) { fwd(pc_dfu1, d, n); }

// phone writes -> forward to the real scale (NON-BLOCKING — never block the NimBLE host task)
class WriteRelay : public NimBLECharacteristicCallbacks {
  NimBLERemoteCharacteristic **t; const char *nm;
public:
  WriteRelay(NimBLERemoteCharacteristic **tt, const char *n) : t(tt), nm(n) {}
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override {
    NimBLEAttValue v = c->getValue();
    if (t && *t) (*t)->writeValue(v.data(), v.length(), false);
    L("phone->%s[%d]\n", nm, (int)v.length());
  }
  void onSubscribe(NimBLECharacteristic *, NimBLEConnInfo &, uint16_t sub) override {
    if (nm[0] == 'A' && nm[1] == 'D') g_phoneWeighing = (sub != 0);   // "ADC" subscribe => weighing/handshake done
    L("phone SUB %s=%d\n", nm, sub);
  }
};
class SrvCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *s, NimBLEConnInfo &ci) override {
    phoneConn = true; g_phoneCount++;
    s->updateConnParams(ci.getConnHandle(), 12, 12, 0, 300);   // fast 15ms interval -> notify throughput (OK not dropped)
    L("[phone connected]\n");
  }
  void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int) override { phoneConn = false; g_phoneWeighing = false; L("[phone disconnected]\n"); NimBLEDevice::startAdvertising(); }
};
class CliCB : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient *, int) override { bleConn = false; g_tared = false; L("[scale lost]\n"); }
};

static std::string readStr(NimBLERemoteCharacteristic *c) {
  if (!c || !c->canRead()) return std::string();
  NimBLEAttValue v = c->readValue(); return std::string((const char *)v.data(), v.length());
}
static std::string readC(NimBLERemoteService *s, uint16_t u) { return s ? readStr(s->getCharacteristic(NimBLEUUID(u))) : std::string(); }

static bool connectScale() {
  if (!bcli) { bcli = NimBLEDevice::createClient(); bcli->setClientCallbacks(new CliCB(), false); bcli->setConnectTimeout(5000); }
  if (!bcli->connect(NimBLEAddress(SCALE_ADDR, BLE_ADDR_RANDOM))) return false;
  auto ss = bcli->getService(SVC); if (!ss) { bcli->disconnect(); return false; }
  rc_adc = ss->getCharacteristic(U_ADC); rc_rx = ss->getCharacteristic(U_RX);
  rc_006 = ss->getCharacteristic(U_006); rc_007 = ss->getCharacteristic(U_007);
  rc_003 = ss->getCharacteristic(U_003); rc_004 = ss->getCharacteristic(U_004);
  cal_val = readStr(ss->getCharacteristic(U_CAL));
  adv_val = readStr(rc_007);
  auto di = bcli->getService(NimBLEUUID((uint16_t)0x180a));
  model_v = readC(di, 0x2a24); serial_v = readC(di, 0x2a25); fw_v = readC(di, 0x2a26); hw_v = readC(di, 0x2a27); manu_v = readC(di, 0x2a29);
  batt_v = readC(bcli->getService(NimBLEUUID((uint16_t)0x180f)), 0x2a19);
  if (rc_adc) rc_adc->subscribe(true, onScaleAdc);
  if (rc_rx)  rc_rx->subscribe(true, onScaleRx);
  if (rc_006) rc_006->subscribe(true, onScale006);
  if (rc_007) rc_007->subscribe(true, onScale007);
  auto dfu = bcli->getService(DFU_SVC);
  if (dfu) { rc_dfu1 = dfu->getCharacteristic(DFU_1531); if (rc_dfu1 && rc_dfu1->canNotify()) rc_dfu1->subscribe(true, onScaleDfu); }
  bleConn = true; s_lastMs = millis();
  L("[scale linked] model='%s' serial='%s' fw='%s' cal=%dB\n", model_v.c_str(), serial_v.c_str(), fw_v.c_str(), (int)cal_val.size());
  return true;
}

static NimBLECharacteristic *mkRead(NimBLEService *s, uint16_t u) { return s->createCharacteristic(NimBLEUUID(u), NIMBLE_PROPERTY::READ); }
static void setV(NimBLECharacteristic *c, std::string &v) { if (c && v.size()) c->setValue((const uint8_t *)v.data(), v.size()); }

// Build the whole GATT server BEFORE any central op (else ble_gatts_start EBUSY once connected)
static void buildServerStructure() {
  srv = NimBLEDevice::createServer();
  srv->setCallbacks(new SrvCB());
  auto svc = srv->createService(SVC);
  pc_adc = svc->createCharacteristic(U_ADC, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  pc_adc->setCallbacks(new WriteRelay(nullptr, "ADC"));
  pc_cal = svc->createCharacteristic(U_CAL, NIMBLE_PROPERTY::READ);
  auto pc_003 = svc->createCharacteristic(U_003, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR); pc_003->setCallbacks(new WriteRelay(&rc_003, "003"));
  auto pc_004 = svc->createCharacteristic(U_004, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR); pc_004->setCallbacks(new WriteRelay(&rc_004, "004"));
  pc_rx  = svc->createCharacteristic(U_RX, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY); pc_rx->setCallbacks(new WriteRelay(&rc_rx, "RX"));
  pc_006 = svc->createCharacteristic(U_006, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  pc_006->setCallbacks(new WriteRelay(nullptr, "006"));
  pc_007 = svc->createCharacteristic(U_007, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  svc->start();
  auto di = srv->createService(NimBLEUUID((uint16_t)0x180a));
  pc_model = mkRead(di, 0x2a24); pc_serial = mkRead(di, 0x2a25); pc_fw = mkRead(di, 0x2a26); pc_hw = mkRead(di, 0x2a27); pc_manu = mkRead(di, 0x2a29);
  di->start();
  auto bsv = srv->createService(NimBLEUUID((uint16_t)0x180f));
  pc_batt = bsv->createCharacteristic(NimBLEUUID((uint16_t)0x2a19), NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  bsv->start();
  auto dfusvc = srv->createService(DFU_SVC);   // app touches DFU on connect; missing it stalls the handshake
  pc_dfu1 = dfusvc->createCharacteristic(DFU_1531, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
  pc_dfu1->setCallbacks(new WriteRelay(&rc_dfu1, "DFU"));
  dfusvc->createCharacteristic(DFU_1532, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  dfusvc->start();
  srv->start();
}
// Mirror the values read from the real scale into the clone, then advertise as "Hatch Baby Grow"
static void populateAndAdvertise() {
  setV(pc_cal, cal_val); setV(pc_007, adv_val);
  setV(pc_model, model_v); setV(pc_serial, serial_v); setV(pc_fw, fw_v); setV(pc_hw, hw_v); setV(pc_manu, manu_v);
  setV(pc_batt, batt_v);
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising(); adv->stop();
  NimBLEAdvertisementData ad;
  ad.setFlags(0x06); ad.setName("Hatch Baby Grow");
  ad.setManufacturerData(std::vector<uint8_t>{0x34, 0x04, 0x47, 0x63});
  adv->setAdvertisementData(ad);
  NimBLEAdvertisementData sr; sr.setName("Hatch Baby Grow"); adv->setScanResponseData(sr);
  adv->start();
  g_advertising = true;
  L("[clone advertising as 'Hatch Baby Grow']\n");
}

// BLE lives on its own task (core 0): connect() blocks, and must never stall LVGL/loop on core 1.
static void bleTask(void *) {
  for (;;) {
    if (!bleConn) {
      if (connectScale()) populateAndAdvertise();
      else vTaskDelay(pdMS_TO_TICKS(3000));
    } else if (!phoneConn && millis() - s_lastMs > 6000) {   // drop only a dead link, never with a phone on
      if (bcli) bcli->disconnect(); bleConn = false; g_tared = false;
    }
    vTaskDelay(pdMS_TO_TICKS(400));
  }
}

// ---------- display (same QSPI wiring + Canvas framebuffer proven on the relay build) ----------
// The AXS15231B needs a full framebuffer pushed via Canvas->flush(); partial draws straight to
// the raw panel hang. So LVGL renders into its buffer, we blit into the Canvas, and flush once.
static Arduino_DataBus *bus   = new Arduino_ESP32QSPI(45, 47, 21, 48, 40, 39);
static Arduino_GFX     *panel = new Arduino_AXS15231B(bus, GFX_NOT_DEFINED, 0, false, 320, 480);
static Arduino_Canvas  *gfx   = new Arduino_Canvas(320, 480, panel, 0, 0, 0);
#define BL_PIN 1
static const int32_t SCR_W = 480, SCR_H = 320;   // landscape (rotation 1)

// ---------- touch (AXS15231B integrated, I2C) — VERIFY on-board ----------
#define TP_SDA  4
#define TP_SCL  8
#define TP_ADDR 0x3B
static volatile int16_t g_tx = -1, g_ty = -1;

// ---------- remote dev: WiFi log + OTA (so M0 is flashable without a cable) ----------
static WiFiServer logServer(LOG_PORT);
static WiFiClient logClient;
static void L(const char *fmt, ...) {
  char b[160]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
  Serial.print(b);
  if (logClient && logClient.connected()) logClient.print(b);
}
static char g_i2c[80] = "?";                 // I2C scan result (set at boot, before log is up)
static volatile uint32_t g_loops = 0, g_flushes = 0;   // liveness counters
static void serviceLog() {
  if (logServer.hasClient()) {
    if (logClient && logClient.connected()) logClient.stop();
    logClient = logServer.available();
    logClient.printf("[M0 %s] connected. i2c=%s. cmd: 'reboot'\n", OTA_HOSTNAME, g_i2c);
  }
  if (logClient && logClient.connected() && logClient.available()) {
    String c = logClient.readStringUntil('\n'); c.trim();
    if (c == "reboot") { logClient.println("reboot"); delay(80); ESP.restart(); }
  }
}
static void wifiOtaSetup() {
  WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID, WIFI_PASS);
  esp_wifi_set_ps(WIFI_PS_MAX_MODEM);   // max modem-sleep -> yield the shared 2.4GHz radio to BLE
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  L("WiFi %s ip=%s\n", WiFi.status() == WL_CONNECTED ? "OK" : "FAIL", WiFi.localIP().toString().c_str());
  ArduinoOTA.setHostname(OTA_HOSTNAME); ArduinoOTA.setPassword(OTA_PASSWORD); ArduinoOTA.begin();
  logServer.begin();
}

// ---------- LVGL glue ----------
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  uint32_t w = area->x2 - area->x1 + 1, h = area->y2 - area->y1 + 1;
  gfx->draw16bitRGBBitmap(area->x1, area->y1, (uint16_t *)px, w, h);  // into Canvas RAM (fast memcpy)
  if (lv_display_flush_is_last(disp)) { gfx->flush(); g_flushes++; }  // push whole Canvas -> panel once
  lv_display_flush_ready(disp);
}

// Read one touch point from the AXS15231B over I2C. Returns true if pressed.
static bool axs_read(uint16_t &x, uint16_t &y) {
  static const uint8_t cmd[8] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08};
  Wire.beginTransmission(TP_ADDR); Wire.write(cmd, 8);
  if (Wire.endTransmission() != 0) return false;
  uint8_t d[8] = {0}; int n = Wire.requestFrom((int)TP_ADDR, 8);
  for (int i = 0; i < n && i < 8; i++) d[i] = Wire.read();
  uint8_t points = d[1];                             // # of touch points
  if (points == 0 || points > 5) return false;
  x = ((uint16_t)(d[2] & 0x0F) << 8) | d[3];
  y = ((uint16_t)(d[4] & 0x0F) << 8) | d[5];
  return true;
}
// Map native-portrait (320x480) touch to landscape (480x320). VERIFY/calibrate.
static void map_touch(uint16_t rx, uint16_t ry, int16_t &x, int16_t &y) {
  x = ry;                    // TODO confirm axis order + inversion on-board
  y = SCR_H - 1 - (int16_t)rx;
}
static void touch_cb(lv_indev_t *, lv_indev_data_t *data) {
  uint16_t rx, ry;
  if (axs_read(rx, ry)) {
    int16_t x, y; map_touch(rx, ry, x, y);
    if (x < 0) x = 0; if (x >= SCR_W) x = SCR_W - 1;
    if (y < 0) y = 0; if (y >= SCR_H) y = SCR_H - 1;
    g_tx = x; g_ty = y;
    data->point.x = x; data->point.y = y; data->state = LV_INDEV_STATE_PRESSED;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

// ---------- M0 test UI ----------
static lv_obj_t *coordLabel, *countLabel;
static int g_taps = 0;
static void btn_cb(lv_event_t *) {
  g_taps++;
  lv_label_set_text_fmt(countLabel, "taps: %d", g_taps);
  L("[touch] button tapped (#%d)\n", g_taps);
}
// ---- Hatch palette (matches the mockup / app teal identity) ----
enum { CLR_TEAL = 0x00A899, CLR_TEAL_D = 0x0A746A, CLR_INK = 0x0F1B1A,
       CLR_MUTED = 0x53635F, CLR_CARD = 0xFFFFFF, CLR_BG = 0xE6EDEB, CLR_LINE = 0xC4D2CF };

static lv_obj_t *g_weightLabel = nullptr, *g_statusLabel = nullptr, *g_topWeight = nullptr;
static lv_obj_t *g_icScale = nullptr, *g_icWifi = nullptr, *g_icBle = nullptr, *g_icPhone = nullptr;
enum { ICON_ON = 0xFFFFFF, ICON_OFF = 0x2E8C86 };   // white = up, dim teal = down
static void tare_cb(lv_event_t *) { g_tare = s_adc; g_tared = true; }   // zero to the current reading

static lv_obj_t *make_card(lv_obj_t *parent) {
  lv_obj_t *c = lv_obj_create(parent);
  lv_obj_set_style_bg_color(c, lv_color_hex(CLR_CARD), 0);
  lv_obj_set_style_border_width(c, 1, 0);
  lv_obj_set_style_border_color(c, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_radius(c, 10, 0);
  lv_obj_set_style_pad_all(c, 12, 0);
  lv_obj_set_style_shadow_width(c, 8, 0);            // subtle lift so cards read as cards
  lv_obj_set_style_shadow_ofs_y(c, 2, 0);
  lv_obj_set_style_shadow_color(c, lv_color_hex(0x9CB0AC), 0);
  lv_obj_set_style_shadow_opa(c, LV_OPA_40, 0);
  lv_obj_set_width(c, lv_pct(100)); lv_obj_set_height(c, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(c, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  return c;
}

// M1 app shell: tabbed navigation (Home/Scale/Log/Growth/More) with placeholder content.
// Real data (BLE weight, cloud sync) lands in later milestones.
static const int TOPBAR_H = 36;
static void build_ui() {
  lv_obj_t *scr = lv_screen_active();
  lv_obj_set_style_bg_color(scr, lv_color_hex(CLR_BG), 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  // --- persistent top bar: live weight, visible on every tab ---
  lv_obj_t *tb = lv_obj_create(scr); lv_obj_remove_style_all(tb);
  lv_obj_set_pos(tb, 0, 0); lv_obj_set_size(tb, SCR_W, TOPBAR_H);
  lv_obj_set_style_bg_color(tb, lv_color_hex(CLR_TEAL), 0);
  lv_obj_set_style_bg_opa(tb, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(tb, 12, 0);
  lv_obj_clear_flag(tb, LV_OBJ_FLAG_SCROLLABLE);
  // status icons (left): scale link · WiFi · BLE/advertising · phone
  lv_obj_t *icons = lv_obj_create(tb); lv_obj_remove_style_all(icons);
  lv_obj_set_size(icons, LV_SIZE_CONTENT, TOPBAR_H);
  lv_obj_align(icons, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_set_flex_flow(icons, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(icons, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(icons, 14, 0);
  auto mkIcon = [&](const char *sym) {
    lv_obj_t *l = lv_label_create(icons); lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(ICON_OFF), 0);
    return l;
  };
  g_icScale = mkIcon(LV_SYMBOL_DOWNLOAD);      // link to the real Grow (weight source)
  g_icWifi  = mkIcon(LV_SYMBOL_WIFI);
  g_icBle   = mkIcon(LV_SYMBOL_BLUETOOTH);     // clone advertising / BLE up
  g_icPhone = mkIcon(LV_SYMBOL_CALL);          // phone app connected
  g_topWeight = lv_label_create(tb); lv_label_set_text(g_topWeight, "-- g");
  lv_obj_align(g_topWeight, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_set_style_text_color(g_topWeight, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(g_topWeight, &lv_font_montserrat_20, 0);

  // --- tabview below the top bar ---
  lv_obj_t *tv = lv_tabview_create(scr);
  lv_obj_set_pos(tv, 0, TOPBAR_H); lv_obj_set_size(tv, SCR_W, SCR_H - TOPBAR_H);
  lv_tabview_set_tab_bar_position(tv, LV_DIR_BOTTOM);
  lv_tabview_set_tab_bar_size(tv, 46);
  lv_obj_t *bar = lv_tabview_get_tab_bar(tv);
  lv_obj_set_style_bg_color(bar, lv_color_hex(CLR_TEAL), 0);
  lv_obj_set_style_text_color(bar, lv_color_hex(0xFFFFFF), 0);

  lv_obj_t *t_home   = lv_tabview_add_tab(tv, "Home");
  lv_obj_t *t_scale  = lv_tabview_add_tab(tv, "Scale");
  lv_obj_t *t_log    = lv_tabview_add_tab(tv, "Log");
  lv_obj_t *t_growth = lv_tabview_add_tab(tv, "Growth");
  lv_obj_t *t_more   = lv_tabview_add_tab(tv, "More");

  // --- Home: baby + "time since" cards ---
  lv_obj_set_flex_flow(t_home, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(t_home, 10, 0); lv_obj_set_style_pad_row(t_home, 8, 0);
  lv_obj_t *baby = lv_label_create(t_home);
  lv_label_set_text(baby, "Avo    14 wks");
  lv_obj_set_style_text_font(baby, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(baby, lv_color_hex(CLR_INK), 0);
  const char *rows[3][2] = {{"Last feed", "2h 10m"}, {"Last diaper", "4h 02m"}, {"Sleeping", "since 1:20"}};
  for (int i = 0; i < 3; i++) {
    lv_obj_t *c = make_card(t_home);
    lv_obj_t *k = lv_label_create(c); lv_label_set_text(k, rows[i][0]);
    lv_obj_set_style_text_color(k, lv_color_hex(CLR_MUTED), 0);
    lv_obj_t *v = lv_label_create(c); lv_label_set_text(v, rows[i][1]);
    lv_obj_set_style_text_font(v, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(v, lv_color_hex(CLR_INK), 0);
  }

  // --- Scale: big weight + Tare/Record ---
  lv_obj_set_flex_flow(t_scale, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(t_scale, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(t_scale, 12, 0);
  g_weightLabel = lv_label_create(t_scale); lv_label_set_text(g_weightLabel, "-- g");
  lv_obj_set_style_text_font(g_weightLabel, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(g_weightLabel, lv_color_hex(CLR_INK), 0);
  g_statusLabel = lv_label_create(t_scale); lv_label_set_text(g_statusLabel, "connecting to scale...");
  lv_obj_set_style_text_color(g_statusLabel, lv_color_hex(CLR_MUTED), 0);
  lv_obj_t *brow = lv_obj_create(t_scale); lv_obj_remove_style_all(brow);
  lv_obj_set_size(brow, lv_pct(90), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(brow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(brow, 12, 0);
  const char *bl[2] = {"Tare", "Record"};
  for (int i = 0; i < 2; i++) {
    lv_obj_t *b = lv_button_create(brow); lv_obj_set_size(b, 130, 56);
    lv_obj_set_style_bg_color(b, lv_color_hex(i ? CLR_TEAL : CLR_CARD), 0);
    if (!i) { lv_obj_set_style_border_width(b, 2, 0); lv_obj_set_style_border_color(b, lv_color_hex(CLR_TEAL), 0);
              lv_obj_add_event_cb(b, tare_cb, LV_EVENT_CLICKED, NULL); }   // Tare = zero the scale
    lv_obj_t *l = lv_label_create(b); lv_label_set_text(l, bl[i]); lv_obj_center(l);
    lv_obj_set_style_text_color(l, lv_color_hex(i ? 0xFFFFFF : CLR_TEAL_D), 0);
  }

  // --- Log / Growth / More: placeholders (built out in later milestones) ---
  lv_obj_t *tabs[3] = {t_log, t_growth, t_more};
  const char *ph[3] = {"Log\nfeed  /  diaper  /  sleep  /  pump  /  note",
                       "Growth\nweight & length charts", "More\nbaby  /  caregivers  /  settings"};
  for (int i = 0; i < 3; i++) {
    lv_obj_t *p = lv_label_create(tabs[i]); lv_label_set_text(p, ph[i]);
    lv_obj_set_style_text_align(p, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(p, lv_color_hex(CLR_MUTED), 0); lv_obj_center(p);
  }

  lv_tabview_set_active(tv, 1, LV_ANIM_OFF);   // open on the Scale tab by default
  coordLabel = nullptr;   // touch coords go to the WiFi heartbeat instead of on-screen now
}

static void i2c_scan() {
  g_i2c[0] = 0;
  int found = 0;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { char t[8]; snprintf(t, sizeof(t), "%s0x%02X", found ? "," : "", a); strncat(g_i2c, t, sizeof(g_i2c) - strlen(g_i2c) - 1); found++; }
  }
  if (!found) strcpy(g_i2c, "NONE(check TP_SDA/TP_SCL!)");
  L("[i2c] SDA=%d SCL=%d -> %s\n", TP_SDA, TP_SCL, g_i2c);
}

static uint32_t lv_tick_cb(void) { return millis(); }

void setup() {
  Serial.begin(115200); delay(200);
  Serial.println("\n=== M0: LVGL + AXS15231B display/touch bring-up ===");

  // backlight (LEDC PWM — digitalWrite HIGH was insufficient on this panel)
  ledcAttach(BL_PIN, 5000, 8); ledcWrite(BL_PIN, 255);   // Arduino-ESP32 3.x LEDC API
  gfx->begin(); gfx->setRotation(1); gfx->fillScreen(0x0000);

  Wire.begin(TP_SDA, TP_SCL, 400000);
  i2c_scan();

  lv_init();
  lv_tick_set_cb(lv_tick_cb);

  // partial draw buffer in PSRAM
  static const uint32_t BUF_PX = SCR_W * 80;
  static lv_color_t *buf = (lv_color_t *)heap_caps_malloc(BUF_PX * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
  if (!buf) { L("[lvgl] PSRAM buffer alloc FAILED\n"); buf = (lv_color_t *)malloc(BUF_PX * sizeof(lv_color_t)); }

  lv_display_t *disp = lv_display_create(SCR_W, SCR_H);
  lv_display_set_flush_cb(disp, flush_cb);
  lv_display_set_buffers(disp, buf, NULL, BUF_PX * sizeof(lv_color_t), LV_DISPLAY_RENDER_MODE_PARTIAL);

  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touch_cb);

  build_ui();
  wifiOtaSetup();
  NimBLEDevice::init("Hatch Baby Grow");  // dual-role: central to scale + peripheral clone for the phone
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setMTU(247);
  buildServerStructure();                 // GATT server BEFORE any central connect (avoids EBUSY)
  xTaskCreatePinnedToCore(bleTask, "ble", 8192, nullptr, 1, nullptr, 0);   // BLE off the UI thread
  L("[app] up. i2c=%s. logging on port %d\n", g_i2c, LOG_PORT);
}

void loop() {
  g_loops++;
  ArduinoOTA.handle();
  serviceLog();
  lv_timer_handler();
  // (WiFi-off-during-phone experiment reverted — coexistence with WiFi was NOT the cause;
  //  the tare stall is deterministic, pointing at a NimBLE-2.x notification-handling difference.)

  // --- status icons + label: repaint ONLY on state change (each repaint = a full canvas flush,
  //     which steals bandwidth from the BLE handshake — so keep them rare) ---
  static int lastScale = -1, lastWifi = -1, lastBle = -1, lastPhone = -1;
  static uint32_t lst = 0;
  if (millis() - lst > 300) {
    lst = millis();
    int sc = bleConn, wf = (WiFi.status() == WL_CONNECTED), bl = g_advertising, ph = phoneConn;
    bool scaleChg = (sc != lastScale), phoneChg = (ph != lastPhone);
    if (scaleChg)        { lastScale = sc; if (g_icScale) lv_obj_set_style_text_color(g_icScale, lv_color_hex(sc ? ICON_ON : ICON_OFF), 0); }
    if (wf != lastWifi)  { lastWifi = wf;  if (g_icWifi)  lv_obj_set_style_text_color(g_icWifi,  lv_color_hex(wf ? ICON_ON : ICON_OFF), 0); }
    if (bl != lastBle)   { lastBle = bl;   if (g_icBle)   lv_obj_set_style_text_color(g_icBle,   lv_color_hex(bl ? ICON_ON : ICON_OFF), 0); }
    if (phoneChg)        { lastPhone = ph; if (g_icPhone) lv_obj_set_style_text_color(g_icPhone, lv_color_hex(ph ? ICON_ON : ICON_OFF), 0); }
    if ((scaleChg || phoneChg) && g_statusLabel)
      lv_label_set_text(g_statusLabel, !bleConn ? "connecting to scale..." : (phoneConn ? "live  -  phone connected" : "live"));
  }

  // --- weight: update labels ONLY when the displayed value changes (empty/stable scale = no flush) ---
  if (s_new) {
    s_new = false;
    if (!g_tared) { g_tare = s_adc; g_tared = true; }     // auto-zero on first sample
    int grams = (int)lround((double(s_adc) - g_tare) * SLOPE);
    static int lastG = INT32_MIN; static uint32_t lp = 0;
    if (grams != lastG && millis() - lp > 120) {
      lp = millis(); lastG = grams;
      char b[16]; snprintf(b, sizeof(b), "%d g", grams);
      if (g_weightLabel) lv_label_set_text(g_weightLabel, b);    // big weight on Scale tab
      if (g_topWeight)   lv_label_set_text(g_topWeight, b);      // persistent top-bar weight (all tabs)
    }
  }

  static uint32_t hb = 0;
  if (millis() - hb > 1000) {            // heartbeat (remote): loop + render + BLE liveness
    hb = millis();
    L("[hb] loops=%lu flushes=%lu scale=%d phone=%d(#%d) adc=%lu\n",
      (unsigned long)g_loops, (unsigned long)g_flushes, (int)bleConn, (int)phoneConn, g_phoneCount, (unsigned long)s_adc);
  }
  delay(5);
}
