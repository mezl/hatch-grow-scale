// Hatch Grow — BLE RELAY / "virtual scale" PoC. JC3248W535 (ESP32-S3), NimBLE 1.4.x.
// Dual role: CENTRAL to the real scale + PERIPHERAL cloning it for the phone app, so the
// app AND the ESP LCD work at the same time. The ESP taps the relayed ADC for its display.
//   Real scale ── central ──► ESP ── peripheral (clone "Hatch Baby Grow") ──► phone app
// APK check: app reconnects by MAC, reads device-info + calibration + advertising-data,
// subscribes ADC/RX; NO bonding, NO signature/anti-tamper -> a faithful relay should pass.
// WiFi/MQTT intentionally omitted in this PoC to isolate the BLE dual-role.
#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>
#include <NimBLEDevice.h>
#include <Arduino_GFX_Library.h>
#include "secrets.h"

// ---------- display ----------
static Arduino_DataBus *bus = new Arduino_ESP32QSPI(45, 47, 21, 48, 40, 39);
static Arduino_GFX *panel = new Arduino_AXS15231B(bus, GFX_NOT_DEFINED, 0, false, 320, 480);
static Arduino_GFX *gfx = new Arduino_Canvas(320, 480, panel, 0, 0, 0);
#define BL_PIN 1
#define C565(r, g, b) ((uint16_t)((((r)&0xF8) << 8) | (((g)&0xFC) << 3) | ((b) >> 3)))
static const uint16_t BG = C565(247, 249, 250), TEAL = C565(0, 168, 153), INK = C565(32, 38, 44),
                      MUTED = C565(150, 156, 162), OKGRN = C565(0, 165, 90), AMBER = C565(235, 165, 25), REDC = C565(200, 60, 60);

// ---------- remote dev: WiFi log stream (TCP) + ArduinoOTA ----------
static WiFiServer logServer(LOG_PORT);
static WiFiClient logClient;
static volatile bool otaActive = false;   // pauses BLE so OTA gets the radio
static void L(const char *fmt, ...) {
  char b[192]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
  Serial.print(b);
  if (logClient && logClient.connected()) logClient.print(b);
}
static void serviceLog() {
  if (logServer.hasClient()) {
    if (logClient && logClient.connected()) logClient.stop();
    logClient = logServer.available();
    logClient.printf("[%s ip=%s] log connected. cmds: 'ota' (BLE off, ready to flash), 'reboot'\n",
                     OTA_HOSTNAME, WiFi.localIP().toString().c_str());
  }
  if (logClient && logClient.connected() && logClient.available()) {
    String c = logClient.readStringUntil('\n'); c.trim();
    if (c == "ota") { logClient.println("[OTA mode: shutting BLE down, radio dedicated to WiFi]"); otaActive = true; }
    else if (c == "reboot") { logClient.println("[rebooting]"); delay(100); ESP.restart(); }
  }
}
static void wifiOtaSetup() {
  WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID, WIFI_PASS);  // keep modem-sleep ON — BLE coexistence requires it
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  Serial.printf("WiFi %s ip=%s RSSI=%d dBm\n", WiFi.status() == WL_CONNECTED ? "OK" : "FAIL", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() { otaActive = true; L("[OTA] start (BLE paused)\n"); });
  ArduinoOTA.onEnd([]() { L("[OTA] done, rebooting\n"); });
  ArduinoOTA.onError([](ota_error_t e) { otaActive = false; L("[OTA] error %d\n", (int)e); });
  ArduinoOTA.begin();
  logServer.begin();
  // Service OTA from a dedicated task pinned to core 0, so BLE-connect blocking in
  // the main loop can never stall an OTA auth/upload. This makes remote dev reliable.
  xTaskCreatePinnedToCore([](void *) { for (;;) { ArduinoOTA.handle(); vTaskDelay(pdMS_TO_TICKS(8)); } },
                          "ota", 4096, nullptr, 2, nullptr, 0);
}

// ---------- MQTT -> Home Assistant (relay also reports weight to HA) ----------
static WiFiClient mqttNet;
static PubSubClient mqtt(mqttNet);
#define HB "hatch_grow_ble"
static void pubDisc() {
  char buf[512];
  const char *dev = "\"dev\":{\"ids\":[\"" HB "\"],\"name\":\"Hatch Grow Scale (BLE)\",\"mf\":\"Hatch via ESP32\",\"mdl\":\"JC3248W535\"}";
  snprintf(buf, sizeof(buf), "{\"name\":\"Weight\",\"uniq_id\":\"" HB "_w\",\"stat_t\":\"" HB "/weight\",\"unit_of_meas\":\"g\",\"dev_cla\":\"weight\",\"stat_cla\":\"measurement\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/w/config", buf, true);
  snprintf(buf, sizeof(buf), "{\"name\":\"Stable\",\"uniq_id\":\"" HB "_st\",\"stat_t\":\"" HB "/stable\",\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/binary_sensor/" HB "/st/config", buf, true);
}
static void mqttEnsure() {
  if (mqtt.connected() || WiFi.status() != WL_CONNECTED) return;
  static uint32_t last = 0; if (millis() - last < 3000) return; last = millis();
  if (mqtt.connect(HB "_relay", MQTT_USER, MQTT_PASS, HB "/status", 0, true, "offline")) {
    mqtt.publish(HB "/status", "online", true); pubDisc();
    L("[MQTT] connected + discovery\n");
  }
}

// ---------- UUIDs ----------
static const char *TARGET_ADDR = "c7:84:05:9c:5d:98";
static NimBLEUUID SVC   ("02230000-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_ADC ("02230001-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_CAL ("02230002-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_003 ("02230003-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_004 ("02230004-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_RX  ("02230005-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_006 ("02230006-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_007 ("02230007-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID DFU_SVC ("00001530-1212-efde-1523-785feabcd123");
static NimBLEUUID DFU_1531("00001531-1212-efde-1523-785feabcd123");
static NimBLEUUID DFU_1532("00001532-1212-efde-1523-785feabcd123");

// ---------- central (to real scale) ----------
static NimBLEClient *cli = nullptr;
static NimBLERemoteCharacteristic *rc_adc, *rc_rx, *rc_006, *rc_007, *rc_003, *rc_004, *rc_dfu1;
static std::string cal_val, adv_val, model_v, serial_v, fw_v, hw_v, manu_v, batt_v;

// ---------- peripheral (to phone) ----------
static NimBLEServer *srv = nullptr;
static NimBLECharacteristic *pc_adc, *pc_rx, *pc_006, *pc_007, *pc_cal, *pc_batt, *pc_dfu1;
static NimBLECharacteristic *pc_model, *pc_serial, *pc_fw, *pc_hw, *pc_manu;
static volatile bool phoneConn = false, scaleConn = false;

// ---------- display tap ----------
static const double SLOPE = 0.009481;
static double g_tare = 0; static bool g_tared = false;
static volatile uint32_t s_last = 0, s_lastMs = 0; static volatile bool s_new = false;

// ---- on-screen debug ----
static char g_lastCmd[28] = "-", g_lastResp[28] = "-";
static volatile int g_connCount = 0;
static char g_ev[7][34]; static volatile int g_evN = 0;
static void logEv(const char *s) {
  if (g_evN < 7) { strncpy(g_ev[g_evN], s, 33); g_ev[g_evN][33] = 0; g_evN++; }
  else { for (int i = 0; i < 6; i++) strcpy(g_ev[i], g_ev[i + 1]); strncpy(g_ev[6], s, 33); g_ev[6][33] = 0; }
}

static void backlightOn() { ledcSetup(7, 5000, 8); ledcAttachPin(BL_PIN, 7); ledcWrite(7, 255); }
static int tw(const char *s, int z) { return (int)strlen(s) * 6 * z; }
static uint32_t g_frame = 0;
static void drawUI(double grams) {
  g_frame++;
  gfx->fillScreen(BG);
  gfx->fillRect(0, 0, 480, 26, TEAL);
  gfx->setTextColor(WHITE); gfx->setTextSize(2); gfx->setCursor(8, 5); gfx->print("Hatch Relay DEBUG");
  gfx->setTextColor(scaleConn ? C565(180, 255, 180) : C565(255, 180, 180)); gfx->setCursor(300, 5); gfx->printf("Sc:%s", scaleConn ? "OK" : "--");
  gfx->setTextColor(phoneConn ? C565(180, 255, 180) : WHITE); gfx->setCursor(392, 5); gfx->printf("Ph#%d", g_connCount);
  // live weight (proves the LCD is updating)
  char b[20]; snprintf(b, sizeof(b), "%d g", (int)lround(grams));
  gfx->setTextColor(INK); gfx->setTextSize(5); gfx->setCursor(8, 34); gfx->print(b);
  gfx->setTextSize(2); gfx->setTextColor(phoneConn ? OKGRN : MUTED); gfx->setCursor(300, 52); gfx->print(phoneConn ? "PHONE ON" : "no phone");
  gfx->setTextColor(MUTED); gfx->setCursor(300, 74); gfx->printf("f%lu", (unsigned long)g_frame);
  int y = 96; gfx->setTextColor(INK); gfx->setTextSize(2);
  gfx->setCursor(8, y); gfx->printf("cmd %s", g_lastCmd);
  y += 22; gfx->setCursor(8, y); gfx->printf("rsp %s", g_lastResp);
  y += 24; gfx->setTextColor(MUTED); gfx->setCursor(8, y); gfx->print("-- events --");
  gfx->setTextColor(INK);
  for (int i = 0; i < g_evN; i++) { y += 20; gfx->setCursor(8, y); gfx->print(g_ev[i]); }
  gfx->flush();
}

// scale notify -> forward to phone + (ADC) tap for display
static void onScaleAdc(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) {
  if (phoneConn && pc_adc) { pc_adc->setValue(d, n); pc_adc->notify(); }
  if (n >= 3) { s_last = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16); s_new = true; s_lastMs = millis(); }
}
static void hexlog(const char *tag, uint8_t *d, size_t n) {
  char b[80] = ""; for (size_t i = 0; i < n && i < 20; i++) sprintf(b + strlen(b), " %02X", d[i]);
  snprintf(g_lastResp, sizeof(g_lastResp), "%s[%d]%s", tag, (int)n, b);
  L("scale->%s[%d]:%s\n", tag, (int)n, b);
}
static void onScaleRx (NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { hexlog("RX", d, n);  if (phoneConn && pc_rx)  { pc_rx->setValue(d, n);  pc_rx->notify(); } }
static void onScale006(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { hexlog("006", d, n); if (phoneConn && pc_006) { pc_006->setValue(d, n); pc_006->notify(); } }
static void onScale007(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { hexlog("007", d, n); if (phoneConn && pc_007) { pc_007->setValue(d, n); pc_007->notify(); } }
static void onScaleDfu(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { hexlog("DFU", d, n); if (phoneConn && pc_dfu1) { pc_dfu1->setValue(d, n); pc_dfu1->notify(); } }

// phone writes -> relay through to the real scale
class WriteRelay : public NimBLECharacteristicCallbacks {
  NimBLERemoteCharacteristic **t;   // ptr-to-global (set after scale connect)
  const char *nm;
public:
  WriteRelay(NimBLERemoteCharacteristic **tt, const char *n) : t(tt), nm(n) {}
  void onWrite(NimBLECharacteristic *c) override {
    std::string v = c->getValue();
    char b[80] = ""; for (size_t i = 0; i < v.length() && i < 20; i++) sprintf(b + strlen(b), " %02X", (uint8_t)v[i]);
    char asc[22] = ""; for (size_t i = 0; i < v.length() && i < 20; i++) asc[i] = (v[i] >= 32 && v[i] < 127) ? v[i] : '.';
    snprintf(g_lastCmd, sizeof(g_lastCmd), "%s:%s", nm, asc);
    char e[34]; snprintf(e, sizeof(e), "P>%s %s", nm, asc); logEv(e);
    L("phone->%s[%d]:%s\n", nm, (int)v.length(), b);
    if (t && *t) (*t)->writeValue((uint8_t *)v.data(), v.length(), false);
  }
};
class SrvCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *) override { phoneConn = true; g_connCount++; logEv("PHONE CONNECTED"); L("[phone connected]\n"); }
  void onDisconnect(NimBLEServer *s) override { phoneConn = false; logEv("phone DISCONNECTED"); L("[phone disconnected]\n"); NimBLEDevice::startAdvertising(); }
};
class CliCB : public NimBLEClientCallbacks {
  // Don't reboot on scale sleep (that would drop OTA + the phone) — just relink.
  void onDisconnect(NimBLEClient *) override { L("[scale lost] will relink\n"); scaleConn = false; g_tared = false; }
};

static std::string readC(NimBLERemoteService *s, uint16_t u) {
  if (!s) return std::string();
  auto c = s->getCharacteristic(NimBLEUUID(u));
  if (c && c->canRead()) { NimBLEAttValue v = c->readValue(); return std::string((const char *)v.data(), v.length()); }
  return std::string();
}
static bool connectScale() {
  if (!cli) { cli = NimBLEDevice::createClient(); cli->setClientCallbacks(new CliCB(), false); cli->setConnectTimeout(5); }  // 5s, not 30s default
  if (!cli->connect(NimBLEAddress(std::string(TARGET_ADDR), 1))) return false;
  auto ss = cli->getService(SVC); if (!ss) return false;
  rc_adc = ss->getCharacteristic(U_ADC); rc_rx = ss->getCharacteristic(U_RX);
  rc_006 = ss->getCharacteristic(U_006); rc_007 = ss->getCharacteristic(U_007);
  rc_003 = ss->getCharacteristic(U_003); rc_004 = ss->getCharacteristic(U_004);
  auto cal = ss->getCharacteristic(U_CAL); if (cal) cal_val = cal->readValue();
  if (rc_007) adv_val = rc_007->readValue();
  auto di = cli->getService(NimBLEUUID((uint16_t)0x180a));
  model_v = readC(di, 0x2a24); serial_v = readC(di, 0x2a25); fw_v = readC(di, 0x2a26); hw_v = readC(di, 0x2a27); manu_v = readC(di, 0x2a29);
  auto bs = cli->getService(NimBLEUUID((uint16_t)0x180f)); batt_v = readC(bs, 0x2a19);
  if (rc_adc) rc_adc->subscribe(true, onScaleAdc);
  if (rc_rx)  rc_rx->subscribe(true, onScaleRx);
  if (rc_006) rc_006->subscribe(true, onScale006);
  if (rc_007) rc_007->subscribe(true, onScale007);
  auto dfu = cli->getService(DFU_SVC);
  if (dfu) { rc_dfu1 = dfu->getCharacteristic(DFU_1531); if (rc_dfu1 && rc_dfu1->canNotify()) rc_dfu1->subscribe(true, onScaleDfu); }
  scaleConn = true; s_lastMs = millis();
  L("[scale linked] model='%s' serial='%s' fw='%s' cal=%dB adv=%dB\n",
    model_v.c_str(), serial_v.c_str(), fw_v.c_str(), (int)cal_val.size(), (int)adv_val.size());
  return true;
}

// Diagnostic: is the real scale actually advertising (free), or asleep / held by the phone?
static void scanForScale() {
  NimBLEScan *sc = NimBLEDevice::getScan();
  sc->setActiveScan(true); sc->setInterval(80); sc->setWindow(80);
  NimBLEScanResults r = sc->start(2, false);
  int n = r.getCount(); bool found = false; int rssi = 0;
  for (int i = 0; i < n; i++) {
    NimBLEAdvertisedDevice d = r.getDevice(i);
    if (d.getAddress().toString() == std::string(TARGET_ADDR) || d.getName() == "Hatch Baby Grow") { found = true; rssi = d.getRSSI(); break; }
  }
  if (found) L("scan: scale FOUND rssi=%d -> connecting\n", rssi);
  else L("scan: scale NOT advertising (%d devs) - asleep, or the phone app is holding it\n", n);
  sc->clearResults();
}

static NimBLECharacteristic *mkRead(NimBLEService *s, uint16_t u) {
  return s->createCharacteristic(NimBLEUUID(u), NIMBLE_PROPERTY::READ);
}
static void setV(NimBLECharacteristic *c, std::string &v) { if (c && v.size()) c->setValue((uint8_t *)v.data(), v.size()); }

// Define the whole GATT server BEFORE any client op (else ble_svc_gap_init asserts).
static void buildServerStructure() {
  srv = NimBLEDevice::createServer();
  srv->setCallbacks(new SrvCB());
  auto svc = srv->createService(SVC);
  pc_adc = svc->createCharacteristic(U_ADC, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  pc_cal = svc->createCharacteristic(U_CAL, NIMBLE_PROPERTY::READ);
  auto pc_003 = svc->createCharacteristic(U_003, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR); pc_003->setCallbacks(new WriteRelay(&rc_003, "003"));
  auto pc_004 = svc->createCharacteristic(U_004, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR); pc_004->setCallbacks(new WriteRelay(&rc_004, "004"));
  pc_rx  = svc->createCharacteristic(U_RX, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY); pc_rx->setCallbacks(new WriteRelay(&rc_rx, "RX"));
  pc_006 = svc->createCharacteristic(U_006, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  pc_007 = svc->createCharacteristic(U_007, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  svc->start();
  auto di = srv->createService(NimBLEUUID((uint16_t)0x180a));
  pc_model = mkRead(di, 0x2a24); pc_serial = mkRead(di, 0x2a25); pc_fw = mkRead(di, 0x2a26); pc_hw = mkRead(di, 0x2a27); pc_manu = mkRead(di, 0x2a29);
  di->start();
  auto bsv = srv->createService(NimBLEUUID((uint16_t)0x180f));
  pc_batt = bsv->createCharacteristic(NimBLEUUID((uint16_t)0x2a19), NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  bsv->start();
  // Nordic DFU service — the app touches it on connect; missing it stalls the app's handshake
  auto dfusvc = srv->createService(DFU_SVC);
  pc_dfu1 = dfusvc->createCharacteristic(DFU_1531, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
  pc_dfu1->setCallbacks(new WriteRelay(&rc_dfu1, "DFU"));
  dfusvc->createCharacteristic(DFU_1532, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  dfusvc->start();
  srv->start();   // ble_gatts_start NOW (no client connected yet) — avoids EBUSY abort when we advertise post-link
}

// Copy the values read from the real scale into the clone, then advertise.
static void populateAndAdvertise() {
  setV(pc_cal, cal_val); setV(pc_007, adv_val);
  setV(pc_model, model_v); setV(pc_serial, serial_v); setV(pc_fw, fw_v); setV(pc_hw, hw_v); setV(pc_manu, manu_v);
  setV(pc_batt, batt_v);
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData ad;
  ad.setFlags(0x06); ad.setName("Hatch Baby Grow");
  uint8_t mfg[] = {0x34, 0x04, 0x47, 0x63};
  ad.setManufacturerData(std::string((char *)mfg, 4));
  adv->setAdvertisementData(ad);
  NimBLEAdvertisementData sr; sr.setName("Hatch Baby Grow"); adv->setScanResponseData(sr);
  adv->start();
  Serial.println("[advertising as 'Hatch Baby Grow'] — forget+re-add the scale in the app");
}

// ---- dedicated OTA boot-mode: no BLE at all -> no coexistence -> 100% reliable flash ----
RTC_NOINIT_ATTR uint32_t g_otaMagic;
static void runPureOta() {
  gfx->fillScreen(TEAL);
  gfx->setTextColor(WHITE); gfx->setTextSize(4); gfx->setCursor(96, 118); gfx->print("OTA MODE");
  gfx->setTextSize(2); gfx->setCursor(70, 180); gfx->print("BLE off - flashing over WiFi"); gfx->flush();
  WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) delay(200);
  WiFi.setSleep(false);            // no BLE here -> safe to kill modem-sleep -> low latency
  ArduinoOTA.setHostname(OTA_HOSTNAME); ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onEnd([]() { gfx->fillScreen(OKGRN); gfx->setTextColor(WHITE); gfx->setTextSize(4); gfx->setCursor(130, 130); gfx->print("DONE"); gfx->flush(); });
  ArduinoOTA.begin();
  Serial.printf("[PURE OTA] ip=%s RSSI=%d - ready to flash\n", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
  for (;;) { ArduinoOTA.handle(); delay(3); }   // never returns
}
static void ctrlTask(void *) {
  WiFiServer ctrl(LOG_PORT + 1); ctrl.begin();   // port 2324
  for (;;) {
    serviceLog();                                // accept/serve the log here so it's never starved
    WiFiClient c = ctrl.available();
    if (c) {
      String s = c.readStringUntil('\n'); s.trim();
      if (s == "ota") { c.println("rebooting into OTA mode..."); c.flush(); delay(150); g_otaMagic = 0xB007F1A5; ESP.restart(); }
      else if (s == "reboot") { c.println("reboot"); c.flush(); delay(100); ESP.restart(); }
      c.stop();
    }
    vTaskDelay(pdMS_TO_TICKS(40));
  }
}

void setup() {
  Serial.begin(115200); delay(200);
  gfx->begin(); gfx->setRotation(1); backlightOn();
  if (g_otaMagic == 0xB007F1A5) { g_otaMagic = 0; runPureOta(); }   // boot into pure-OTA if requested (never returns)
  drawUI(0);
  Serial.println("\n=== Hatch Grow BLE RELAY + OTA ===");
  wifiOtaSetup();                  // WiFi + OTA + log FIRST — always recoverable over the air
  xTaskCreatePinnedToCore(ctrlTask, "ctrl", 4096, nullptr, 1, nullptr, 0);  // control channel (port 2324)
  mqtt.setServer(MQTT_HOST, MQTT_PORT); mqtt.setBufferSize(768);   // relay -> HA
  NimBLEDevice::init("Hatch Baby Grow");
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setMTU(247);
  buildServerStructure();          // GATT defined before any client op
  L("relay ready; will link to scale when it's awake + free from the app\n");
}

void loop() {
  if (otaActive) {                         // hand the radio + CPU to the OTA transfer
    static bool prepped = false;
    if (!prepped) { prepped = true; NimBLEDevice::deinit(true); WiFi.setSleep(false); }  // BLE off first -> then killing modem-sleep is safe -> low-latency transfer
    delay(50); return;
  }
  if (WiFi.status() != WL_CONNECTED) { static uint32_t lw = 0; if (millis() - lw > 5000) { lw = millis(); WiFi.reconnect(); } }
  mqttEnsure(); if (mqtt.connected()) mqtt.loop();

  if (!scaleConn) {
    static uint32_t last = 0;
    if (millis() - last > 3500) {
      last = millis();
      scanForScale();                                   // log whether the scale is advertising
      if (connectScale()) { populateAndAdvertise(); L("LINKED + advertising clone\n"); }
      else L("  connect FAILED (status in serial); retrying\n");
    }
    static uint32_t ld = 0;
    if (millis() - ld > 700) { ld = millis(); drawUI(0); }
  } else {
    static uint32_t lst = 0;
    if (millis() - lst > 3000) { lst = millis(); L("linked; last ADC %lu ms ago; phone=%d\n", (unsigned long)(millis() - s_lastMs), (int)phoneConn); }
    if (millis() - s_lastMs > 6000) { L("no ADC 6s -> dropping zombie link, rescanning\n"); if (cli) cli->disconnect(); scaleConn = false; g_tared = false; }
    if (s_new) {
      s_new = false;
      if (!g_tared) { g_tare = s_last; g_tared = true; }
      double grams = (double(s_last) - g_tare) * SLOPE;
      static uint32_t lp = 0, lpub = 0;
      if (millis() - lp > 250) { lp = millis(); drawUI(grams); }
      if (mqtt.connected() && millis() - lpub > 1500) {   // phone + LCD + HA all at once
        lpub = millis(); char b[16]; snprintf(b, sizeof(b), "%.0f", grams);
        mqtt.publish(HB "/weight", b); mqtt.publish(HB "/stable", "ON");
      }
    }
  }
  delay(10);
}
