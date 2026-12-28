// E-keychain for the ESP32-C3 SuperMini (LiPo powered). Wiring, menu, hotspot and serial commands: see README.md
// Board: ESP32C3 Dev Module, USB CDC On Boot = Enabled. Libraries: Adafruit SSD1306 + GFX (+ BusIO).

// 1 = simulator (Velxio, Wokwi): no Wi-Fi, hotspot, deep sleep or battery reading. 0 = real board.
#define SIM_MODE 1

// 0 = boy face, 1 = girly face (two eyelashes per eye + bow tie)
#define FACE_GIRLY 0

// How the two keychains find each other: Wi-Fi ESP-NOW (fast) or Bluetooth LE (slower, saves battery)
#define LINK_WIFI 1
#define LINK_BLE  2
#define LINK_MODE LINK_WIFI

// 1 = read the battery (GPIO3) and the USB / charger signal (GPIO4)
#define BATTERY_SENSE (!SIM_MODE)

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#if LINK_MODE == LINK_WIFI
#include <WiFi.h>
#include <esp_now.h>
#elif LINK_MODE == LINK_BLE
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#endif
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_sleep.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include "soc/soc_caps.h"

// ESP32-C3 SuperMini pins
#define SDA_PIN      8
#define SCL_PIN      9
#define BAT_PIN      3      // ADC1, battery divider midpoint
#define CHG_PIN      4      // USB-present divider (or TP4056 LED pad)
// 1 = GPIO4 reads the divider on the TP4056 IN+ pad (high when USB is plugged in)
// 0 = GPIO4 reads the TP4056 red-LED pad directly (LOW = charging)
#define CHG_FROM_USB 1
#define AP_BTN_PIN   7      // optional button to GND: hold 1.5 s to open the Wi-Fi hotspot
#define BTN_L_PIN    1      // LEFT button to GND (GPIO0-5 can wake the C3 from deep sleep)
#define BTN_R_PIN    0      // RIGHT button to GND

// 1 = go to deep sleep after IDLE_SLEEP_MS without activity; a press on either button wakes it up
// (always off in the simulator)
#define DEEP_SLEEP (!SIM_MODE)
const unsigned long IDLE_SLEEP_MS = 120000UL;   // 2 minutes

#define OLED_ADDR 0x3C
#define SCREEN_W 128
#define SCREEN_H 64

// Reaction durations (ms)
const long LOVE_MIN_MS = 10000;
const long LOVE_MAX_MS = 15000;
const long SAD_MIN_MS  = 18000;
const long SAD_MAX_MS  = 22000;

// Battery thresholds (millivolts, single-cell LiPo)
const int SLEEPY_MV = 3700;
const int LOW_MV    = 3500;
const int EMPTY_MV  = 3300;
const int HYST      = 100;
const float DIV_RATIO = 2.128f;   // battery volts / pin volts, measured: 3.83 V / 1.80 V (two "10k" resistors are never exactly equal)
float calFactor = 1.0f;           // fine calibration against a multimeter (web page or "cal 3.83" over USB), saved in flash

bool charging = false;

enum State { NORMAL, SLEEPY, LOWBAT };
State state = NORMAL, prevState = NORMAL;
bool prevDim = false;
float severity = 0;
float sleepiness = 0;

enum Force { FORCE_AUTO, FORCE_ON, FORCE_OFF };
Force forceLink = FORCE_AUTO;
bool linkDetected = false;
bool nearLink = false;
unsigned long lastHeard = 0;
float rssiAvg = -100;
int nearStreak = 0;
const int NEAR_RSSI = (LINK_MODE == LINK_BLE) ? -65 : -60;   // dBm
const int FAR_RSSI  = (LINK_MODE == LINK_BLE) ? -78 : -72;   // dBm
const unsigned long BEACON_TIMEOUT =
    (LINK_MODE == LINK_WIFI) ? 3000UL : 7000UL;

Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);

enum EyeMode { EM_AUTO, EM_NORMAL, EM_SLEEPY, EM_HEARTS, EM_SAD, EM_GLITCH, EM_SLEEP, EM_ANGRY, EM_HAPPY, EM_TEXT };
EyeMode eyeMode = EM_AUTO;
char customText[61] = "Hello!";
int textSize = 2;
int brightPct = 80;
uint8_t userContrast = 0xCF;
Preferences prefs;

// Eye shape
const int EYE_W   = 30;
const int EYE_H   = 24;
const int EYE_R   = 8;
const int EYE_GAP = 18;
const int BASE_X  = (SCREEN_W - (2 * EYE_W + EYE_GAP)) / 2;
const int CENTER_Y = 32;

// Eyebrow shape
const int BROW_W   = 22;
const int BROW_T   = 2;
const int BROW_GAP = 7;

float curX = 0, curY = 0;
int tgtX = 0, tgtY = 0;
unsigned long nextMove = 0;

bool blinking = false;
unsigned long blinkStart = 0, nextBlink = 2000, blinkMs = 200;

int nodPhase = 0;
unsigned long nodStart = 0, nextNod = 5000, nodHold = 0;
float nodOpen = 1.0f, nodY = 0, nodRaise = 0;

int sleepPhase = 0;
unsigned long sleepStart = 0;
float sleepT = 0;

int heartPhase = 0;
unsigned long heartStart = 0, loveUntil = 0;
static const uint8_t HEART_BMP[] PROGMEM = {0x6C, 0xFE, 0xFE, 0x7C, 0x38, 0x10};

int sadPhase = 0;
unsigned long sadStart = 0, sadUntil = 0;
float sadAmt = 0;
bool sadPending = false;
bool metSession = false;

float browTilt = 0;
float liftL = 0, liftR = 0;
bool raiseL = false, raiseR = false;
unsigned long nextRaise = 4000, raiseUntil = 0;

unsigned long glitchUntil = 0, nextGlitch = 0;
bool burstShowsX = false;

unsigned long lastBat = 0, lastPrint = 0;
int batMv = 4000;
float smoothMv = 0;
bool batValid = false;

bool linkReady = false;
unsigned long sleepAt = 0;

// ================= Neighbour link layer =================

#if LINK_MODE == LINK_WIFI
struct __attribute__((packed)) Beacon { uint8_t magic0, magic1, id; };
volatile bool rxFlag = false;
volatile int rxRssi = -100;
const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

void linkBegin() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return;
  }
  // A lambda: auto-generated prototypes would break a named function using esp_now_recv_info_t
  esp_now_register_recv_cb([](const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    if (len != (int)sizeof(Beacon) || data[0] != 'K' || data[1] != 'C') return;
    rxRssi = info->rx_ctrl->rssi;
    rxFlag = true;
  });
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0;
  peer.encrypt = false;
  esp_now_add_peer(&peer);
}

#else
#define KC_SERVICE_UUID "7b6c1c3e-4f1a-4d7e-9a53-5c1e0b7d2a11"
volatile bool rxFlag = false;
volatile int rxRssi = -100;
static BLEUUID kcUuid(KC_SERVICE_UUID);
BLEScan *bleScan = nullptr;

class KcScanCallbacks : public BLEAdvertisedDeviceCallbacks {
 public:
  void onResult(BLEAdvertisedDevice advertisedDevice) {
    if (advertisedDevice.isAdvertisingService(kcUuid)) {
      rxRssi = advertisedDevice.getRSSI();
      rxFlag = true;
    }
  }
};
KcScanCallbacks kcScanCallbacks;

void bleScanTask(void *arg) {
  for (;;) {
    bleScan->start(1, false);
    bleScan->clearResults();
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}

void linkBegin() {
  BLEDevice::init("KC");
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(kcUuid);
  adv->setScanResponse(false);
  BLEDevice::startAdvertising();

  bleScan = BLEDevice::getScan();
  bleScan->setAdvertisedDeviceCallbacks(&kcScanCallbacks, true);
  bleScan->setActiveScan(false);
  bleScan->setInterval(100);
  bleScan->setWindow(99);
  xTaskCreate(bleScanTask, "bleScan", 4096, nullptr, 1, nullptr);
}
#endif

void onBeacon(int rssi, unsigned long now) {
  bool wasFresh = (lastHeard != 0) && (now - lastHeard < BEACON_TIMEOUT);
  rssiAvg = wasFresh ? (rssiAvg * 0.6f + rssi * 0.4f) : (float)rssi;
  lastHeard = now;
  if (rssiAvg >= NEAR_RSSI) { if (nearStreak < 100) nearStreak++; }
  else nearStreak = 0;
}

void pollLink(unsigned long now) {
  if (!linkReady) return;
  if (rxFlag) {
    int r = rxRssi;
    rxFlag = false;
    onBeacon(r, now);
  }
#if LINK_MODE == LINK_WIFI
  static unsigned long lastSend = 0;
  if (now - lastSend >= 400) {
    lastSend = now;
    Beacon b = {'K', 'C', 0};
    esp_now_send(BCAST, (uint8_t*)&b, sizeof(b));
  }
#endif
}

void updateLink(unsigned long now) {
  pollLink(now);
  bool fresh = (lastHeard != 0) && (now - lastHeard < BEACON_TIMEOUT);
  if (!linkDetected) {
    if (fresh && nearStreak >= 2) linkDetected = true;
  } else {
    if (!fresh || rssiAvg < FAR_RSSI) { linkDetected = false; nearStreak = 0; }
  }
  bool eff = (forceLink == FORCE_ON) ? true : (forceLink == FORCE_OFF) ? false : linkDetected;
  if (eff != nearLink) {
    nearLink = eff;
    Serial.println(nearLink ? "Other keychain is CLOSE -> heart eyes" : "Other keychain moved away -> sad");
  }
}

// ================= Battery / charger =================

int rawBatteryMv() {
  uint16_t v[24];
  for (int i = 0; i < 24; i++) {
    v[i] = analogReadMilliVolts(BAT_PIN);
    delayMicroseconds(150);
  }
  for (int i = 1; i < 24; i++) {
    uint16_t x = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  uint32_t sum = 0;
  for (int i = 6; i < 18; i++) sum += v[i];
  return (int)((sum / 12) * DIV_RATIO);
}

int readBatteryMv() {
  return (int)(rawBatteryMv() * calFactor);
}

bool readCharging() {
#if CHG_FROM_USB
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(CHG_PIN);
  int mv = sum / 8;
  static bool usbPresent = false;
  if (mv > 900) usbPresent = true;
  else if (mv < 500) usbPresent = false;
  return usbPresent;
#else
  return digitalRead(CHG_PIN) == LOW;
#endif
}

void stepState(int mv) {
  switch (state) {
    case NORMAL:
      if (mv < LOW_MV) state = LOWBAT;
      else if (mv < SLEEPY_MV) state = SLEEPY;
      break;
    case SLEEPY:
      if (mv < LOW_MV) state = LOWBAT;
      else if (mv > SLEEPY_MV + HYST) state = NORMAL;
      break;
    case LOWBAT:
      if (mv > LOW_MV + HYST) state = (mv > SLEEPY_MV + HYST) ? NORMAL : SLEEPY;
      break;
  }
}

const char* stateName() {
  return state == NORMAL ? "NORMAL" : (state == SLEEPY ? "SLEEPY" : "GLITCH");
}

const char* moodName() {
  return heartPhase ? "LOVE" : ((sadPhase || sadPending) ? "SAD" : "-");
}

int pctFromMv(int mv) {
  static const int mvTab[]  = {3300, 3610, 3690, 3710, 3730, 3750, 3770, 3790, 3800, 3820, 3840,
                               3850, 3870, 3910, 3950, 3980, 4020, 4080, 4110, 4150, 4200};
  static const int pctTab[] = {   0,    5,   10,   15,   20,   25,   30,   35,   40,   45,   50,
                                 55,   60,   65,   70,   75,   80,   85,   90,   95,  100};
  const int n = sizeof(mvTab) / sizeof(mvTab[0]);
  if (mv <= mvTab[0]) return 0;
  if (mv >= mvTab[n - 1]) return 100;
  for (int i = 1; i < n; i++) {
    if (mv <= mvTab[i]) {
      return pctTab[i - 1] + (pctTab[i] - pctTab[i - 1]) * (mv - mvTab[i - 1]) / (mvTab[i] - mvTab[i - 1]);
    }
  }
  return 100;
}

int batteryPercent() {
  return pctFromMv(batMv);
}

void printStatus() {
#if !BATTERY_SENSE
  Serial.printf("Battery: not measured | other keychain: %s | mood: %s",
                nearLink ? "CLOSE" : "away", moodName());
  if (lastHeard) Serial.printf(" (rssi %d dBm)", (int)rssiAvg);
  else Serial.print(" (no signal from the other board yet)");
  Serial.println();
  return;
#endif
  Serial.printf("Battery: %d mV (%d%%)%s | %s | charging: %s | other keychain: %s | mood: %s",
                batMv, batteryPercent(),
                batValid ? "" : " [NO VALID READING: check the divider on GPIO3]",
                stateName(), charging ? "YES" : "no",
                nearLink ? "CLOSE" : "away", moodName());
  if (lastHeard) Serial.printf(" (rssi %d dBm)", (int)rssiAvg);
  else Serial.print(" (no signal from the other board yet)");
  Serial.println();
}

void printHelp() {
  Serial.println("Commands (testing only):");
  Serial.println("  love     -> force the other keychain CLOSE (hearts 10-15 s)");
  Serial.println("  nolove   -> force the other keychain AWAY (sad ~20 s)");
  Serial.println("  linkauto -> automatic neighbour detection");
  Serial.println("  cal 3.83 -> calibrate: type the voltage your multimeter shows on the battery");
  Serial.println("  ap / apoff -> open / close the Wi-Fi hotspot");
  Serial.println("  sleep    -> deep sleep now (press a button to wake it)");
  Serial.println("  ?        -> this help");
#if SIM_MODE
  Serial.println("SIM_MODE: Wi-Fi, hotspot, deep sleep and battery reading are disabled");
#elif LINK_MODE == LINK_WIFI
  Serial.println("Link mode: WIFI (ESP-NOW)");
#else
  Serial.println("Link mode: BLUETOOTH (BLE)");
#endif
}

void setDim(bool dim) {
  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(dim ? (userContrast < 0x30 ? userContrast : 0x30) : userContrast);
}

void refreshBattery() {
#if !BATTERY_SENSE
  batMv = 0;
  batValid = false;
  state = NORMAL;
  charging = false;
  severity = 0;
  sleepiness = 0;
  return;
#endif
  if (millis() < 10000UL) return;
  int rawMv = readBatteryMv();
  batValid = (rawMv >= 2500 && rawMv <= 4600);
  static int nRead = 0;
  if (batValid) {
    float a = (nRead < 8) ? 0.35f : 0.06f;
    if (nRead < 1000) nRead++;
    if (smoothMv == 0) smoothMv = rawMv;
    else smoothMv += (rawMv - smoothMv) * a;
    batMv = (int)(smoothMv + 0.5f);
  } else {
    batMv = rawMv;
  }
  if (batValid && nRead >= 14) {
    stepState(batMv);
    severity   = constrain((float)(LOW_MV - batMv) / (LOW_MV - EMPTY_MV), 0.0f, 1.0f);
    sleepiness = constrain((float)(SLEEPY_MV - batMv) / (SLEEPY_MV - LOW_MV), 0.0f, 1.0f);
  }

  static unsigned long chargeLostSince = 0;
  bool rawCharging = readCharging();
  bool nowCharging = charging;
  if (rawCharging) {
    chargeLostSince = 0;
    nowCharging = true;
  } else if (charging) {
    if (chargeLostSince == 0) chargeLostSince = millis();
    if (millis() - chargeLostSince > 8000UL) nowCharging = false;
  }
  if (nowCharging != charging) {
    charging = nowCharging;
    Serial.println(charging ? "Charger connected -> going to sleep" : "Charger removed -> waking up");
  }
  if (state != prevState) {
    Serial.printf("State -> %s\n", stateName());
    prevState = state;
  }
  bool wantDim = (state != NORMAL) && !charging;
  if (wantDim != prevDim) {
    setDim(wantDim);
    prevDim = wantDim;
  }
}

void processCommand(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (cmd == "love") {
    forceLink = FORCE_ON;
    Serial.println("Other keychain forced CLOSE (nolove or linkauto to release)");
  } else if (cmd == "nolove") {
    forceLink = FORCE_OFF;
    Serial.println("Other keychain forced AWAY (linkauto to release)");
  } else if (cmd == "linkauto") {
    forceLink = FORCE_AUTO;
    Serial.println("Neighbour detection: automatic");
  } else if (cmd.startsWith("cal ")) {
    float f = cmd.substring(4).toFloat();
    if (f > 0 && f < 10) f *= 1000;
    calibrateTo((int)f);
  } else if (cmd == "sleep") {
    goToSleep();
  } else if (cmd == "ap") {
    apStart(millis());
  } else if (cmd == "apoff") {
    apStop();
  } else if (cmd == "?" || cmd == "help") {
    printHelp();
  } else {
    Serial.println("Unknown command. Type ? for help");
  }
}

void handleSerial() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (buf.length()) processCommand(buf);
      buf = "";
    } else if (buf.length() < 20) {
      buf += c;
    }
  }
}

// ================= Drawing =================

bool lashesOff = false;

void drawLashes(int ex, int ey, int side) {
  if (!FACE_GIRLY) return;
  int outer = (side < 0) ? ex : ex + EYE_W - 1;
  for (int o = 0; o < 2; o++) {
    display.drawLine(outer - side * 1, ey + 4 + o, outer + side * 4, ey + 2 + o, SSD1306_WHITE);
    display.drawLine(outer - side * 4, ey + 1 + o, outer + side * 1, ey - 4 + o, SSD1306_WHITE);
  }
}

int drawEyes(int jx, int jy, int h) {
  int r = min(EYE_R, h / 2);
  int y = CENTER_Y + (int)curY + jy - h / 2;
  int x1 = BASE_X + (int)curX + jx;
  int x2 = x1 + EYE_W + EYE_GAP;
  display.fillRoundRect(x1, y, EYE_W, h, r, SSD1306_WHITE);
  display.fillRoundRect(x2, y, EYE_W, h, r, SSD1306_WHITE);
  if (!lashesOff) { drawLashes(x1, y, -1); drawLashes(x2, y, +1); }
  return y;
}

int drawSleepyEyes(int h, int dropY) {
  int bottom = CENTER_Y + EYE_H / 2 + (int)curY + dropY;
  int y = bottom - h;
  int r = min(EYE_R, h / 2);
  int x1 = BASE_X + (int)curX;
  int x2 = x1 + EYE_W + EYE_GAP;
  display.fillRoundRect(x1, y, EYE_W, h, r, SSD1306_WHITE);
  display.fillRoundRect(x2, y, EYE_W, h, r, SSD1306_WHITE);
  display.fillRect(x1, y, EYE_W, r, SSD1306_WHITE);
  display.fillRect(x2, y, EYE_W, r, SSD1306_WHITE);
  drawLashes(x1, y, -1);
  drawLashes(x2, y, +1);
  return y;
}

void drawHeart(int cx, int cy, float scale) {
  int r = (int)roundf(7.0f * scale);
  if (r < 1) return;
  int ccy = cy - r / 2;
  display.fillCircle(cx - r, ccy, r, SSD1306_WHITE);
  display.fillCircle(cx + r, ccy, r, SSD1306_WHITE);
  display.fillTriangle(cx - 2 * r + 1, ccy + 1, cx + 2 * r - 1, ccy + 1,
                       cx, cy + (int)(2.2f * r), SSD1306_WHITE);
}

void drawFloatingHearts(unsigned long now) {
  const int hx[4] = {1, 9, 113, 120};
  for (int i = 0; i < 4; i++) {
    float t = (float)((now + i * 700UL) % 2800UL) / 2800.0f;
    int x = hx[i] + (int)roundf(sinf(t * 9.42f + i) * 2.0f);
    int y = 56 - (int)(t * 52);
    display.drawBitmap(x, y, HEART_BMP, 7, 6, SSD1306_WHITE);
  }
}

void drawBrow(int cx, int baseY, float tilt, int side) {
  int half = BROW_W / 2;
  int xOuter = cx + side * half;
  int xInner = cx - side * half;
  int yOuter = baseY - (int)roundf(tilt * 0.5f);
  int yInner = baseY + (int)roundf(tilt * 0.5f);
  for (int o = 0; o < BROW_T; o++) {
    display.drawLine(xOuter, yOuter + o, xInner, yInner + o, SSD1306_WHITE);
  }
}

void drawBrows(int eyeOffX, int eyeTop, float tilt, float lL, float lR, float follow) {
  int naturalTop = CENTER_Y - EYE_H / 2;
  float ref = naturalTop + (eyeTop - naturalTop) * follow;
  int cxL = BASE_X + EYE_W / 2 + eyeOffX;
  int cxR = cxL + EYE_W + EYE_GAP;
  drawBrow(cxL, (int)roundf(ref - BROW_GAP - lL), tilt, -1);
  drawBrow(cxR, (int)roundf(ref - BROW_GAP - lR), tilt, +1);
}

void drawGlitch() {
  int bars = random(2, 5);
  for (int i = 0; i < bars; i++) {
    int y = random(0, SCREEN_H);
    int hh = random(1, 4);
    if (random(2)) display.fillRect(0, y, SCREEN_W, hh, SSD1306_BLACK);
    else display.fillRect(random(0, 90), y, random(15, 70), hh, SSD1306_INVERSE);
  }
  for (int i = 0; i < 25; i++) {
    display.drawPixel(random(SCREEN_W), random(SCREEN_H), SSD1306_INVERSE);
  }
}

void drawSadScene(unsigned long now, int jx, int jy, bool glitching, float blinkOpen) {
  float a = sadAmt;
  int h = max(4, (int)(EYE_H * (1.0f - 0.28f * a) * blinkOpen));
  lashesOff = true;
  int top = drawEyes(jx, jy, h);
  lashesOff = false;
  int x1 = BASE_X + (int)curX + jx;
  int x2 = x1 + EYE_W + EYE_GAP;

  int cut = (int)(h * 0.6f * a);
  if (cut > 0) {
    display.fillTriangle(x1 - 1, top - 1, x1 + EYE_W + 1, top - 1, x1 - 1, top + cut, SSD1306_BLACK);
    display.fillTriangle(x2 + EYE_W + 1, top - 1, x2 - 1, top - 1, x2 + EYE_W + 1, top + cut, SSD1306_BLACK);
  }
  drawLashes(x1, top + cut, -1);
  drawLashes(x2, top + cut, +1);

  drawBrows((int)curX + jx, top, -9.0f * a, 1.0f * a, 1.0f * a, 0.5f);

  if (sadPhase == 2) {
    unsigned long cyc = now % 2400UL;
    if (cyc < 1100UL) {
      bool leftEye = ((now / 2400UL) % 2) == 0;
      int tx = leftEye ? (x1 + 7) : (x2 + EYE_W - 7);
      int ty = top + h + 3 + (int)(cyc * 14UL / 1100UL);
      display.fillCircle(tx, ty, 2, SSD1306_WHITE);
      display.fillTriangle(tx - 2, ty, tx + 2, ty, tx, ty - 5, SSD1306_WHITE);
    }
  }
  if (glitching) drawGlitch();
}

void drawZzz() {
  int n = 1 + (int)((millis() - nodStart) / 400);
  if (n > 3) n = 3;
  const int zx[3] = {106, 112, 118};
  const int zy[3] = {16, 9, 2};
  const char zc[3] = {'z', 'Z', 'Z'};
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  for (int i = 0; i < n; i++) {
    display.setCursor(zx[i], zy[i]);
    display.write(zc[i]);
  }
}

void drawFloatingZ(unsigned long now) {
  display.setTextColor(SSD1306_WHITE);
  for (int i = 0; i < 3; i++) {
    float t = (float)((now + i * 1000UL) % 3000UL) / 3000.0f;
    int x = 104 + (int)(t * 12);
    int y = 48 - (int)(t * 44);
    bool big = (t >= 0.5f);
    display.setTextSize(big ? 2 : 1);
    display.setCursor(x, y);
    display.write(big ? 'Z' : 'z');
  }
  display.setTextSize(1);
}

void drawX(int cx, int cy, int half) {
  for (int o = -1; o <= 1; o++) {
    display.drawLine(cx - half + o, cy - half, cx + half + o, cy + half, SSD1306_WHITE);
    display.drawLine(cx - half + o, cy + half, cx + half + o, cy - half, SSD1306_WHITE);
  }
}

void drawXEyes(int jx, int jy) {
  int c1 = BASE_X + EYE_W / 2 + jx;
  int c2 = c1 + EYE_W + EYE_GAP;
  int cy = CENTER_Y + jy;
  drawX(c1, cy, 9);
  drawX(c2, cy, 9);
}

float glitchTilt() {
  return random(2) ? (float)random(3, 9) : -(float)random(3, 10);
}

// ================= Girly face: bow + mouth =================

const int MOUTH_Y = 56;

void fillEllipse(int cx, int cy, int rx, int ry, uint16_t c) {
  for (int y = -ry; y <= ry; y++) {
    float f = 1.0f - (float)(y * y) / (float)(ry * ry + 1);
    int w = (int)roundf(rx * sqrtf(f < 0 ? 0 : f));
    display.drawFastHLine(cx - w, cy + y, 2 * w + 1, c);
  }
}

void drawBow() {
  if (!FACE_GIRLY) return;
  const int cx = 64, cy = 5;
  for (int s = -1; s <= 1; s += 2) {
    int ox = cx + s * 16, ix = cx + s * 4;
    display.fillTriangle(ox, cy - 5, ox, cy + 5, ix, cy - 2, SSD1306_WHITE);
    display.fillTriangle(ix, cy - 2, ix, cy + 2, ox, cy + 5, SSD1306_WHITE);
    display.fillCircle(ox - s * 1, cy - 4, 1, SSD1306_WHITE);
    display.fillCircle(ox - s * 1, cy + 4, 1, SSD1306_WHITE);
    display.drawLine(cx + s * 11, cy - 3, cx + s * 6, cy - 1, SSD1306_BLACK);
    display.drawLine(cx + s * 11, cy + 3, cx + s * 6, cy + 1, SSD1306_BLACK);
  }
  fillEllipse(cx, cy, 5, 5, SSD1306_BLACK);
  fillEllipse(cx, cy, 3, 4, SSD1306_WHITE);
}

void drawMouthCurve(float k, int hw) {
  int endY = (int)roundf(MOUTH_Y - 2.5f * k);
  int midY = (int)roundf(MOUTH_Y + 1.5f * k);
  int x0 = 64 - hw, x1 = 64 - hw / 2, x2 = 64 + hw / 2, x3 = 64 + hw;
  for (int o = 0; o < 2; o++) {
    display.drawLine(x0, endY + o, x1, midY + o, SSD1306_WHITE);
    display.drawLine(x1, midY + o, x2, midY + o, SSD1306_WHITE);
    display.drawLine(x2, midY + o, x3, endY + o, SSD1306_WHITE);
  }
}

void drawMouthOpen() {
  display.fillCircle(64, 53, 7, SSD1306_WHITE);
  display.fillRect(55, 44, 19, 9, SSD1306_BLACK);
  for (int i = 0; i < 3; i++) {
    display.drawLine(22 + i * 3, 50, 24 + i * 3, 47, SSD1306_WHITE);
    display.drawLine(94 + i * 3, 50, 96 + i * 3, 47, SSD1306_WHITE);
  }
}

void drawMouthZigzag() {
  for (int i = 0; i < 5; i++) {
    int xa = 54 + i * 5, xb = xa + 5;
    int ya = (i % 2 == 0) ? 54 : 59, yb = (i % 2 == 0) ? 59 : 54;
    display.drawLine(xa, ya, xb, yb, SSD1306_WHITE);
    display.drawLine(xa, ya + 1, xb, yb + 1, SSD1306_WHITE);
  }
}

void drawFaceExtras(unsigned long now) {
  drawBow();

  int kind = 0;
  float k = 0.9f;
  int hw = 7;

  if (eyeMode != EM_AUTO) {
    switch (eyeMode) {
      case EM_SLEEPY: k = 0.1f; hw = 4; break;
      case EM_HEARTS:
      case EM_HAPPY:  kind = 1; break;
      case EM_SAD:    k = -1.0f; hw = 6; break;
      case EM_GLITCH: kind = 3; break;
      case EM_SLEEP:  kind = 2; break;
      case EM_ANGRY:  k = -0.5f; hw = 8; break;
      default: break;
    }
  } else if (sleepPhase != 0) {
    if (sleepPhase != 3) kind = 2;
  } else if (heartPhase != 0) {
    if (heartPhase == 3) kind = 1;
  } else if (sadPhase != 0) {
    k = 0.9f - 1.9f * sadAmt;
  } else if (state == SLEEPY) {
    if (nodPhase == 1 || nodPhase == 2) kind = 4;
    else { k = 0.1f; hw = 4; }
  } else if (state == LOWBAT) {
    if (now < glitchUntil) kind = 3;
    else { k = -0.4f; hw = 6; }
  } else if (raiseL || raiseR) {
    kind = 5;
  }

  switch (kind) {
    case 0: drawMouthCurve(k, hw); break;
    case 1: drawMouthOpen(); break;
    case 2: display.drawCircle(64, 57, (sinf(now / 500.0f) > 0) ? 3 : 2, SSD1306_WHITE); break;
    case 3: drawMouthZigzag(); break;
    case 4: display.drawCircle(64, 56, 4, SSD1306_WHITE); break;
    default: display.drawCircle(64, 57, 2, SSD1306_WHITE); break;
  }
}

// ================= Hearts + sad reactions =================

void updateSocial(unsigned long now) {
  static bool prevNear = false;

  if (nearLink && !prevNear) {
    metSession = true;
    sadPending = false;
    sadPhase = 0;
    sadAmt = 0;
    loveUntil = now + random(LOVE_MIN_MS, LOVE_MAX_MS + 1);
    heartPhase = 1; heartStart = now;
    tgtX = 0; tgtY = 0;
  } else if (!nearLink && prevNear) {
    if (metSession) sadPending = true;
    metSession = false;
  }
  prevNear = nearLink;

  if (heartPhase == 3 && now >= loveUntil) { heartPhase = 4; heartStart = now; }
  if (!nearLink) {
    if (heartPhase == 1) { heartPhase = 5; heartStart = now; }
    else if (heartPhase == 2 || heartPhase == 3) { heartPhase = 4; heartStart = now; }
  }

  unsigned long dt = now - heartStart;
  switch (heartPhase) {
    case 1: if (dt >= 150) { heartPhase = 2; heartStart = now; } break;
    case 2: if (dt >= 350) { heartPhase = 3; heartStart = now; } break;
    case 4: if (dt >= 250) { heartPhase = 5; heartStart = now; } break;
    case 5:
      if (dt >= 200) {
        heartPhase = 0;
        nextBlink = now + 1500;
        nextMove = now + 600;
      }
      break;
  }

  if (sadPending && heartPhase == 0) {
    sadPending = false;
    sadPhase = 1; sadStart = now;
    sadUntil = now + random(SAD_MIN_MS, SAD_MAX_MS + 1);
    tgtX = 0; tgtY = 0;
  }
  unsigned long sdt = now - sadStart;
  switch (sadPhase) {
    case 1:
      sadAmt = min(sdt / 600.0f, 1.0f);
      if (sdt >= 600) sadPhase = 2;
      break;
    case 2:
      sadAmt = 1.0f;
      if (now >= sadUntil) { sadPhase = 3; sadStart = now; }
      break;
    case 3:
      sadAmt = 1.0f - min(sdt / 700.0f, 1.0f);
      if (sdt >= 700) {
        sadPhase = 0;
        sadAmt = 0;
        nextBlink = now + 1500;
        nextMove = now + 600;
      }
      break;
  }
}

void drawHeartScene(unsigned long now, int jx, int jy, bool glitching) {
  float dt = (float)(now - heartStart);
  float scale = 0, lift = 0;
  int eyeH = -1;
  switch (heartPhase) {
    case 1: {
      float t = min(dt / 150.0f, 1.0f);
      eyeH = max(4, (int)(EYE_H * (1.0f - t)));
      lift = 3.0f * t;
      break;
    }
    case 2: {
      float t = min(dt / 350.0f, 1.0f);
      float u = t - 1.0f;
      scale = 1.0f + 2.70158f * u * u * u + 1.70158f * u * u;
      lift = 3.0f;
      break;
    }
    case 3: {
      float p = fmodf(dt, 900.0f) / 900.0f;
      float beat = (p < 0.5f) ? fabsf(sinf(p * 4.0f * PI)) : 0.0f;
      scale = 1.0f + 0.14f * beat;
      lift = 2.5f + 2.0f * beat;
      break;
    }
    case 4: {
      float t = min(dt / 250.0f, 1.0f);
      scale = 1.0f - t;
      lift = 3.0f * (1.0f - t);
      break;
    }
    case 5: {
      float t = min(dt / 200.0f, 1.0f);
      eyeH = max(4, (int)(EYE_H * t));
      lift = 3.0f * (1.0f - t);
      break;
    }
  }

  int top;
  if (eyeH >= 0) {
    top = drawEyes(jx, jy, eyeH);
  } else {
    int cx1 = BASE_X + EYE_W / 2 + jx;
    int cx2 = cx1 + EYE_W + EYE_GAP;
    int cy = CENTER_Y - 3 + jy;
    drawHeart(cx1, cy, scale);
    drawHeart(cx2, cy, scale);
    int r = (int)roundf(7.0f * scale);
    top = cy - (3 * r) / 2;
  }
  drawBrows((eyeH >= 0 ? (int)curX : 0) + jx, top, -1.5f, lift, lift, 0.4f);
  if (heartPhase == 3) drawFloatingHearts(now);
  if (glitching) drawGlitch();
}

// ================= Sleepy nod-off =================

void updateNod(unsigned long now, bool active) {
  nodRaise = 0;
  if (!active) {
    nodPhase = 0; nodOpen = 1.0f; nodY = 0;
    nextNod = now + random(3000, 6000);
    return;
  }
  switch (nodPhase) {
    case 0:
      nodOpen = 1.0f; nodY = 0;
      if (now >= nextNod) {
        nodPhase = 1; nodStart = now; nodHold = random(500, 1500);
      }
      break;
    case 1: {
      float t = (now - nodStart) / 800.0f;
      if (t >= 1.0f) { t = 1.0f; nodPhase = 2; nodStart = now; }
      nodOpen = 1.0f - t;
      nodY = 6.0f * t;
      break;
    }
    case 2:
      nodOpen = 0; nodY = 6;
      if (now - nodStart >= nodHold) {
        nodPhase = 3; nodStart = now;
        tgtX = 0; tgtY = 0;
      }
      break;
    case 3: {
      float t = (now - nodStart) / 120.0f;
      if (t >= 1.0f) { t = 1.0f; nodPhase = 0; nextNod = now + random(4000, 9000); }
      nodOpen = t;
      nodY = 6.0f * (1.0f - t);
      nodRaise = 3.0f * sinf(PI * t);
      break;
    }
  }
}

// ================= Charging sleep =================

void updateChargeSleep(unsigned long now) {
  if (charging && (sleepPhase == 0 || sleepPhase == 3)) {
    sleepPhase = 1; sleepStart = now;
    tgtX = 0; tgtY = 0;
  } else if (!charging && (sleepPhase == 1 || sleepPhase == 2)) {
    sleepPhase = 3; sleepStart = now;
  }

  if (sleepPhase == 1) {
    sleepT = (now - sleepStart) / 1000.0f;
    if (sleepT >= 1.0f) { sleepT = 1.0f; sleepPhase = 2; sleepStart = now; }
  } else if (sleepPhase == 2) {
    sleepT = 1.0f;
  } else if (sleepPhase == 3) {
    sleepT = (now - sleepStart) / 400.0f;
    if (sleepT >= 1.0f) {
      sleepT = 0; sleepPhase = 0;
      nextBlink = now + 1500;
      nextNod = now + random(4000, 8000);
      nextMove = now + 1000;
      nextRaise = now + random(2000, 4000);
    }
  }
}

void drawChargeSleepScene(unsigned long now) {
  int jx, jy, h;
  float lift, tilt;
  if (sleepPhase == 3) {
    float o = sleepT;
    h  = max(4, (int)(EYE_H * o));
    jx = (int)(-8.0f * (1.0f - o));
    jy = (int)(6.0f * (1.0f - o));
    lift = 4.0f * sinf(PI * o) - 2.0f * (1.0f - o);
    tilt = -2.0f * (1.0f - o);
  } else {
    float c = sleepT;
    h  = max(4, (int)(EYE_H * (1.0f - c)));
    jx = (int)(-8.0f * c);
    jy = (int)(6.0f * c);
    lift = -2.0f * c;
    tilt = -2.0f * c;
  }
  if (sleepPhase == 2) jy += (int)roundf(sinf(now / 700.0f));
  int top = drawEyes(jx, jy, h);
  drawBrows((int)curX + jx, top, tilt, lift, lift, 0.7f);
  if (sleepPhase == 2) drawFloatingZ(now);
}

void updateBrowQuirks(unsigned long now, bool normal) {
  if (!normal) {
    raiseL = raiseR = false;
    nextRaise = now + random(3000, 6000);
  } else {
    if (now >= nextRaise) {
      int m = random(3);
      raiseL = (m != 1);
      raiseR = (m != 0);
      raiseUntil = now + random(400, 900);
      nextRaise = raiseUntil + random(3000, 8000);
    }
    if (now >= raiseUntil) raiseL = raiseR = false;
  }
  liftL += ((raiseL ? 4.0f : 0.0f) - liftL) * 0.3f;
  liftR += ((raiseR ? 4.0f : 0.0f) - liftR) * 0.3f;
}

// ================= Eye styles chosen from the web page =================

void drawForcedEyes(unsigned long now, float blinkOpen) {
  int h = max(4, (int)(EYE_H * blinkOpen));
  switch (eyeMode) {
    case EM_SLEEPY: {
      int hh = max(3, (int)(EYE_H * 0.55f * blinkOpen));
      int top = drawSleepyEyes(hh, 0);
      drawBrows((int)curX, top, -4.0f, -1.0f, -1.0f, 0.6f);
      break;
    }
    case EM_HEARTS: {
      float p = fmodf((float)now, 900.0f) / 900.0f;
      float beat = (p < 0.5f) ? fabsf(sinf(p * 4.0f * PI)) : 0.0f;
      float scale = 1.0f + 0.14f * beat;
      int cx1 = BASE_X + EYE_W / 2;
      int cx2 = cx1 + EYE_W + EYE_GAP;
      int cy = CENTER_Y - 3;
      drawHeart(cx1, cy, scale);
      drawHeart(cx2, cy, scale);
      int r = (int)roundf(7.0f * scale);
      drawBrows(0, cy - (3 * r) / 2, -1.5f, 2.5f + 2.0f * beat, 2.5f + 2.0f * beat, 0.4f);
      drawFloatingHearts(now);
      break;
    }
    case EM_SAD: {
      float a = sadAmt;
      int p = sadPhase;
      sadAmt = 1.0f;
      sadPhase = 2;
      drawSadScene(now, 0, 0, false, blinkOpen);
      sadAmt = a;
      sadPhase = p;
      break;
    }
    case EM_GLITCH: {
      bool shake = ((now / 90) % 3 == 0);
      int jx = shake ? random(-5, 6) : 0;
      int jy = shake ? random(-3, 4) : 0;
      if ((now / 400) % 3 != 2) {
        drawXEyes(jx, jy);
        drawBrows(jx, CENTER_Y - 9 + jy, glitchTilt(), random(-2, 3), random(-2, 3), 0.4f);
      } else {
        int top = drawEyes(jx, jy, h);
        drawBrows(jx + (int)curX, top, glitchTilt(), 0, 0, 0.4f);
      }
      if ((now / 150) % 3 == 0) drawGlitch();
      break;
    }
    case EM_SLEEP: {
      int top = drawEyes(-8, 6 + (int)roundf(sinf(now / 700.0f)), 4);
      drawBrows(-8, top, -2.0f, -2.0f, -2.0f, 0.7f);
      drawFloatingZ(now);
      break;
    }
    case EM_ANGRY: {
      int top = drawEyes(0, 0, h);
      int x1 = BASE_X + (int)curX;
      int x2 = x1 + EYE_W + EYE_GAP;
      int cut = (int)(h * 0.55f);
      display.fillTriangle(x1 - 1, top - 1, x1 + EYE_W + 1, top - 1, x1 + EYE_W + 1, top + cut, SSD1306_BLACK);
      display.fillTriangle(x2 + EYE_W + 1, top - 1, x2 - 1, top - 1, x2 - 1, top + cut, SSD1306_BLACK);
      drawBrows((int)curX, top, 9.0f, 0, 0, 0.5f);
      break;
    }
    case EM_HAPPY: {
      int top = drawEyes(0, 0, EYE_H);
      int x1 = BASE_X + (int)curX;
      int x2 = x1 + EYE_W + EYE_GAP;
      int by = top + EYE_H + 8;
      display.fillCircle(x1 + EYE_W / 2, by, 20, SSD1306_BLACK);
      display.fillCircle(x2 + EYE_W / 2, by, 20, SSD1306_BLACK);
      drawBrows((int)curX, top, 0, 3.0f, 3.0f, 0.4f);
      break;
    }
    default: {
      int top = drawEyes(0, 0, h);
      drawBrows((int)curX, top, 0, liftL, liftR, 0.3f);
      break;
    }
  }
}

void drawTextScene() {
  int cw = 6 * textSize, ch = 8 * textSize;
  int cols = SCREEN_W / cw, maxLines = SCREEN_H / ch;
  char lines[8][22];
  int n = 0;
  const char *p = customText;
  while (*p && n < maxLines && n < 8) {
    while (*p == ' ') p++;
    if (!*p) break;
    int len = 0, lastSpace = -1;
    while (p[len] && len < cols) {
      if (p[len] == ' ') lastSpace = len;
      len++;
    }
    int take = len;
    if (p[len] && p[len] != ' ' && lastSpace > 0) take = lastSpace;
    int out = take;
    while (out > 0 && p[out - 1] == ' ') out--;
    memcpy(lines[n], p, out);
    lines[n][out] = 0;
    n++;
    p += take;
  }
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(textSize);
  int y0 = (SCREEN_H - n * ch) / 2;
  for (int i = 0; i < n; i++) {
    int w = strlen(lines[i]) * cw;
    display.setCursor((SCREEN_W - w) / 2, y0 + i * ch);
    display.print(lines[i]);
  }
  display.setTextSize(1);
}

// ================= Wi-Fi hotspot + web dashboard =================

const char* AP_SSID = "E-Keychain";
const char* AP_PASS = "keychain123";
const unsigned long AP_WINDOW_MS = 15UL * 60UL * 1000UL;
const bool AP_ALWAYS_ON = false;

WebServer server(80);
bool apOn = false;
bool apSplashOnStart = true;
unsigned long apUntil = 0, apSplashUntil = 0, btnDownSince = 0;

struct HistPoint { uint16_t mv; uint8_t pct; uint8_t chg; };
const int HIST_MAX = 240;
HistPoint hist[HIST_MAX];
int histCount = 0;
unsigned long lastHist = 0;
int minMv = 9999, maxMv = 0;

void applyBrightness() {
  userContrast = 0x10 + (uint8_t)(brightPct * (0xCF - 0x10) / 100);
  setDim(prevDim);
}

void loadSettings() {
  prefs.begin("kc", false);
  eyeMode = (EyeMode)constrain((int)prefs.getUChar("mode", 0), 0, (int)EM_TEXT);
  String t = prefs.getString("text", "Hello!");
  t.toCharArray(customText, sizeof(customText));
  textSize = constrain((int)prefs.getUChar("size", 2), 1, 3);
  brightPct = constrain((int)prefs.getUChar("bright", 80), 10, 100);
  calFactor = constrain(prefs.getFloat("cal", 1.0f), 0.7f, 1.4f);
  prefs.end();
  applyBrightness();
}

void saveSettings() {
  prefs.begin("kc", false);
  prefs.putUChar("mode", (uint8_t)eyeMode);
  prefs.putString("text", customText);
  prefs.putUChar("size", (uint8_t)textSize);
  prefs.putUChar("bright", (uint8_t)brightPct);
  prefs.putFloat("cal", calFactor);
  prefs.end();
}

void calibrateTo(int realMv) {
#if BATTERY_SENSE
  int raw = rawBatteryMv();
  if (raw < 1000 || realMv < 2500 || realMv > 4500) {
    Serial.println("Calibration refused: no valid reading or voltage out of range");
    return;
  }
  calFactor = constrain((float)realMv / (float)raw, 0.7f, 1.4f);
  smoothMv = 0;
  saveSettings();
  refreshBattery();
  Serial.printf("Calibrated: raw %d mV -> %d mV (factor %.3f)\n", raw, realMv, calFactor);
#endif
}

void trackBattery(unsigned long now) {
  if (!batValid) return;
  if (batMv < minMv) minMv = batMv;
  if (batMv > maxMv) maxMv = batMv;
  if (histCount > 0 && now - lastHist < 60000UL) return;
  lastHist = now;
  if (histCount == HIST_MAX) {
    memmove(&hist[0], &hist[1], sizeof(HistPoint) * (HIST_MAX - 1));
    histCount--;
  }
  hist[histCount].mv = (uint16_t)batMv;
  hist[histCount].pct = (uint8_t)batteryPercent();
  hist[histCount].chg = charging ? 1 : 0;
  histCount++;
}

String jsonEscape(const char* s) {
  String o;
  for (; *s; s++) {
    char c = *s;
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c >= 32 && c < 127) o += c;
  }
  return o;
}

String buildStatusJson() {
  String j;
  j.reserve(4200);
  j += "{\"mv\":";     j += batMv;
  j += ",\"pct\":";    j += batteryPercent();
  j += ",\"valid\":";  j += batValid ? "true" : "false";
  j += ",\"sense\":";  j += BATTERY_SENSE ? "true" : "false";
  j += ",\"state\":\""; j += stateName(); j += "\"";
  j += ",\"chg\":";    j += charging ? "true" : "false";
  j += ",\"minmv\":";  j += (minMv == 9999 ? 0 : minMv);
  j += ",\"maxmv\":";  j += maxMv;
  j += ",\"up\":";     j += (unsigned long)(millis() / 1000UL);
  j += ",\"near\":";   j += nearLink ? "true" : "false";
  j += ",\"heard\":";  j += lastHeard ? "true" : "false";
  j += ",\"rssi\":";   j += (lastHeard ? (int)rssiAvg : 0);
  j += ",\"mode\":";   j += (int)eyeMode;
  j += ",\"text\":\""; j += jsonEscape(customText); j += "\"";
  j += ",\"size\":";   j += textSize;
  j += ",\"bright\":"; j += brightPct;
  j += ",\"hist\":[";
  for (int i = 0; i < histCount; i++) {
    if (i) j += ',';
    j += '[';
    j += (int)hist[i].mv;  j += ',';
    j += (int)hist[i].pct; j += ',';
    j += (int)hist[i].chg;
    j += ']';
  }
  j += "]}";
  return j;
}

void handleStatus() {
  server.send(200, "application/json", buildStatusJson());
}

void handleSet() {
  if (server.hasArg("mode")) {
    int m = server.arg("mode").toInt();
    eyeMode = (EyeMode)constrain(m, 0, (int)EM_TEXT);
  }
  if (server.hasArg("text")) {
    String t = server.arg("text");
    String clean;
    for (unsigned int i = 0; i < t.length() && clean.length() < 60; i++) {
      char c = t[i];
      if (c >= 32 && c < 127) clean += c;
    }
    clean.trim();
    clean.toCharArray(customText, sizeof(customText));
  }
  if (server.hasArg("size")) textSize = constrain((int)server.arg("size").toInt(), 1, 3);
  if (server.hasArg("bright")) {
    brightPct = constrain((int)server.arg("bright").toInt(), 10, 100);
    applyBrightness();
  }
  if (server.hasArg("sleep")) sleepAt = millis() + 600;
  if (server.hasArg("cal")) {
    float f = server.arg("cal").toFloat();
    if (f > 0 && f < 10) f *= 1000;
    calibrateTo((int)f);
  }
  saveSettings();
  apUntil = millis() + AP_WINDOW_MS;
  handleStatus();
}

const char PAGE[] = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>E-Keychain</title>
<style>
*{box-sizing:border-box}
body{margin:0;padding:14px;background:#0f1115;color:#e8eaf0;font:15px/1.4 system-ui,sans-serif}
main{max-width:560px;margin:auto}
h1{font-size:20px;margin:4px 0 12px}
h2{font-size:12px;letter-spacing:.07em;text-transform:uppercase;color:#8b93a7;margin:0 0 10px}
.card{background:#181b22;border:1px solid #262b36;border-radius:14px;padding:14px;margin-bottom:12px}
.big{font-size:44px;font-weight:700;line-height:1}
.row{display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;margin:4px 0}
.muted{color:#8b93a7;font-size:13px}
.bar{height:10px;border-radius:6px;background:#262b36;overflow:hidden;margin:12px 0}
.bar>i{display:block;height:100%;width:0;background:#4ade80;transition:width .5s}
.grid{display:grid;grid-template-columns:repeat(3,1fr);gap:8px}
button{background:#232834;color:#e8eaf0;border:1px solid #30374a;border-radius:10px;padding:10px 6px;font:inherit}
button.on{background:#2563eb;border-color:#2563eb}
input[type=text],select{width:100%;padding:10px;border-radius:10px;border:1px solid #30374a;background:#0f1115;color:#e8eaf0;font:inherit}
input[type=range]{width:100%}
.tag{display:inline-block;padding:2px 10px;border-radius:999px;font-size:12px;background:#262b36}
.ok{color:#4ade80}.warn{color:#fbbf24}.bad{color:#f87171}
canvas{width:100%;height:150px;display:block;margin-top:8px}
#off{background:#7f1d1d;padding:8px 12px;border-radius:10px;margin-bottom:12px}
</style></head><body><main>
<h1>E-Keychain</h1>
<div id="off" hidden>Connection lost. Reconnect to the E-Keychain Wi-Fi.</div>

<section class="card"><h2>Battery</h2>
<div id="nosense" class="muted" hidden>Battery reading is switched off in this version (BATTERY_SENSE 0).</div>
<div id="batbody">
<div class="row"><div><div class="big" id="pct">--%</div><div class="muted" id="volt">-- V</div></div>
<div style="text-align:right"><span class="tag" id="state">--</span><div class="muted" id="chg"></div></div></div>
<div class="bar"><i id="fill"></i></div>
<div class="row"><span>Time left</span><b id="left">--</b></div>
<div class="row"><span>Voltage range</span><b id="range">--</b></div>
<div class="row"><span>Condition</span><b id="health">--</b></div>
<canvas id="chart" width="600" height="300"></canvas>
<div class="muted">One point per minute. Blue = on battery, green = charging.</div>
<p class="muted" id="note"></p>
</div>
</section>

<section class="card"><h2>Eyes</h2><div class="grid" id="modes"></div></section>

<section class="card"><h2>Text</h2>
<input type="text" id="txt" maxlength="60" placeholder="Type a message">
<div class="row" style="margin-top:8px"><select id="size" style="flex:1"><option value="1">Small</option><option value="2">Medium</option><option value="3">Large</option></select><button id="show" style="flex:1">Show text</button></div>
</section>

<section class="card"><h2>Settings</h2>
<div class="row"><span class="muted">Brightness</span><span class="muted" id="bv"></span></div>
<input type="range" id="bright" min="10" max="100">
<div class="row" style="margin-top:10px"><span class="muted">Deep sleep (a button press wakes it)</span><button id="sleepb">Sleep now</button></div>
<div class="row" style="margin-top:12px"><span class="muted">Calibrate battery: type what your multimeter shows</span></div>
<div class="row"><input type="number" id="calv" step="0.01" min="2.5" max="4.5" placeholder="e.g. 3.83" style="flex:2;padding:10px;border-radius:10px;border:1px solid #30374a;background:#0f1115;color:#e8eaf0;font:inherit"><button id="calb" style="flex:1">Calibrate</button></div>
</section>

<section class="card"><h2>Other keychain</h2><div id="link">--</div></section>
<p class="muted">The hotspot turns off after 15 minutes with no device connected (it stays on while USB is charging). Switch the keychain off and on to bring it back.</p>
</main>
<script>
const $=i=>document.getElementById(i);
const MODES=["Auto","Normal","Sleepy","Hearts","Sad","Glitch","Sleeping","Angry","Happy","Text"];
MODES.forEach((n,i)=>{const b=document.createElement('button');b.textContent=n;b.id='m'+i;b.onclick=()=>send('mode='+i);$('modes').appendChild(b);});
$('note').textContent='Percent and time left are estimates from the battery voltage. Real battery health (lost capacity) needs a full charge and discharge test.';
async function send(q){try{render(await(await fetch('/api/set?'+q)).json());}catch(e){}}
async function poll(){try{render(await(await fetch('/api/status')).json());$('off').hidden=true;}catch(e){$('off').hidden=false;}}
$('show').onclick=()=>send('mode=9&text='+encodeURIComponent($('txt').value)+'&size='+$('size').value);
$('bright').oninput=e=>{$('bv').textContent=e.target.value+'%';};
$('bright').onchange=e=>send('bright='+e.target.value);
$('sleepb').onclick=()=>send('sleep=1');
$('calb').onclick=()=>{const v=parseFloat($('calv').value);if(v>=2.5&&v<=4.5)send('cal='+v);};
function fmt(m){if(m==null)return 'measuring...';return m>=120?(Math.round(m/6)/10)+' h':Math.round(m)+' min';}
function estimate(h){
  const pts=[];for(let i=0;i<h.length;i++)if(!h[i][2])pts.push([i,h[i][1]]);
  const p=pts.slice(-60);if(p.length<10)return null;
  let n=p.length,sx=0,sy=0,sxy=0,sxx=0;
  for(const[x,y]of p){sx+=x;sy+=y;sxy+=x*y;sxx+=x*x;}
  const d=n*sxx-sx*sx;if(!d)return null;
  const slope=(n*sxy-sx*sy)/d;
  if(slope>=-0.005)return null;
  return h[h.length-1][1]/(-slope);
}
function health(s){
  if(!s.valid)return['bad','No valid reading (check the divider on GPIO3)'];
  if(s.mv>4250)return['warn','Voltage too high: check the divider'];
  if(s.chg)return['ok','Charging (reads a little high)'];
  if(s.mv>=3700)return['ok','Good'];
  if(s.mv>=3500)return['warn','Getting low'];
  return['bad','Low: charge soon'];
}
function chart(h){
  const c=$('chart'),x=c.getContext('2d'),W=c.width,H=c.height,lo=3200,hi=4300;
  x.clearRect(0,0,W,H);x.font='20px sans-serif';x.lineWidth=1;
  for(const v of[3300,3600,3900,4200]){const y=H-(v-lo)/(hi-lo)*H;x.strokeStyle='#2a303c';x.beginPath();x.moveTo(0,y);x.lineTo(W,y);x.stroke();x.fillStyle='#8b93a7';x.fillText((v/1000).toFixed(1)+' V',6,y-6);}
  if(h.length<2)return;
  x.lineWidth=3;
  for(let i=1;i<h.length;i++){
    const xa=(i-1)/(h.length-1)*W,xb=i/(h.length-1)*W;
    const ya=H-(h[i-1][0]-lo)/(hi-lo)*H,yb=H-(h[i][0]-lo)/(hi-lo)*H;
    x.strokeStyle=h[i][2]?'#4ade80':'#60a5fa';x.beginPath();x.moveTo(xa,ya);x.lineTo(xb,yb);x.stroke();
  }
}
function render(s){
  $('batbody').hidden=!s.sense;$('nosense').hidden=!!s.sense;
  $('pct').textContent=s.valid?s.pct+'%':'--%';
  $('volt').textContent=(s.mv/1000).toFixed(2)+' V';
  $('fill').style.width=(s.valid?s.pct:0)+'%';
  $('fill').style.background=s.pct<20?'#f87171':s.pct<45?'#fbbf24':'#4ade80';
  $('state').textContent=s.state==='GLITCH'?'LOW':s.state;
  $('chg').textContent=s.chg?'Charging':'On battery';
  $('left').textContent=s.chg?'charging':fmt(estimate(s.hist));
  $('range').textContent=s.minmv?(s.minmv/1000).toFixed(2)+' - '+(s.maxmv/1000).toFixed(2)+' V':'--';
  const hl=health(s),e=$('health');e.textContent=hl[1];e.className=hl[0];
  chart(s.hist);
  document.querySelectorAll('#modes button').forEach((b,i)=>b.classList.toggle('on',i===s.mode));
  if(document.activeElement!==$('txt'))$('txt').value=s.text;
  if(document.activeElement!==$('size'))$('size').value=s.size;
  if(document.activeElement!==$('bright'))$('bright').value=s.bright;
  $('bv').textContent=s.bright+'%';
  $('link').textContent=s.heard?(s.near?'Close':'Away')+' ('+s.rssi+' dBm)':'No signal from the other keychain yet';
}
poll();setInterval(poll,3000);
</script></body></html>)HTML";

void setupWeb() {
  server.on("/", HTTP_GET, []() { server.send(200, "text/html", PAGE); });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/set", HTTP_GET, handleSet);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
}

void apStart(unsigned long now) {
#if SIM_MODE
  Serial.println("Hotspot is not available in SIM_MODE");
  return;
#endif
  if (!apOn) {
    WiFi.softAP(AP_SSID, AP_PASS, 1, 0, 3);
    WiFi.setTxPower(WIFI_POWER_8_5dBm);
    server.begin();
    apOn = true;
    Serial.printf("Hotspot ON: %s / %s -> http://192.168.4.1\n", AP_SSID, AP_PASS);
  }
  apUntil = now + AP_WINDOW_MS;
  if (apSplashOnStart) apSplashUntil = now + 8000UL;
}

void apStop() {
  if (!apOn) return;
  server.stop();
  WiFi.softAPdisconnect(true);
  apOn = false;
  Serial.println("Hotspot OFF (type ap, or switch the keychain off and on, to bring it back)");
}

void updateAp(unsigned long now) {
  if (!apOn) return;
  int clients = WiFi.softAPgetStationNum();
  static int lastClients = -1;
  if (clients != lastClients) {
    lastClients = clients;
    Serial.printf("Hotspot: %d device(s) connected\n", clients);
  }
  if (AP_ALWAYS_ON || charging || clients > 0) apUntil = now + AP_WINDOW_MS;
  if (now >= apUntil) {
    Serial.println("Hotspot: timed out");
    apStop();
  }
}

void checkApButton(unsigned long now) {
  static bool handled = false;
  if (digitalRead(AP_BTN_PIN) == LOW) {
    if (btnDownSince == 0) {
      btnDownSince = now;
      handled = false;
    } else if (!handled && now - btnDownSince > 1500UL) {
      handled = true;
      apStart(now);
    }
  } else {
    btnDownSince = 0;
  }
}

void drawApSplash() {
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 2);  display.println("Wi-Fi hotspot is ON");
  display.setCursor(0, 20); display.print("Wi-Fi: "); display.println(AP_SSID);
  display.setCursor(0, 32); display.print("Pass:  "); display.println(AP_PASS);
  display.setCursor(0, 50); display.println("Open 192.168.4.1");
}

// ================= Menu state (the code is further down, after the buttons) =================

enum MenuState { MS_CLOSED, MS_MAIN, MS_EYES, MS_GAMES };
MenuState menuState = MS_CLOSED;
int menuPos = 0, eyePos = 0, gamePos = 0;
bool gameActive = false;
int gameId = 0;
char menuMsg[32] = "";
unsigned long menuMsgUntil = 0, menuLastInput = 0;
bool menuCloseAfterMsg = false;
const unsigned long MENU_IDLE_MS = 20000UL;

const char* const MENU_ITEMS[] = {"Eyes", "Text", "Games", "Hotspot", "Bright", "Battery", "Sleep", "Exit"};
const int MENU_N = 8;
const char* const EYE_NAMES[] = {"Auto", "Normal", "Sleepy", "Hearts", "Sad", "Glitch", "Sleeping", "Angry", "Happy", "Back"};
const int EYE_N = 10;
const int GAME_COUNT = 5;
const char* const GAME_NAMES[] = {"Dino", "Flappy", "Pong", "Breakout", "Snake", "Back"};
const int GAME_N = 6;

// ================= Buttons and deep sleep =================

unsigned long lastActivity = 0;
bool wokeFromSleep = false;
bool btnL = false, btnR = false;
unsigned long btnLChange = 0, btnRChange = 0, btnRDownSince = 0;
bool btnRHoldDone = false;
const unsigned long BTN_HOLD_MS = 3000UL;

void onButton(char which, bool pressed, unsigned long now) {
  lastActivity = now;
  Serial.printf("Button %s %s\n", which == 'L' ? "LEFT" : "RIGHT", pressed ? "pressed" : "released");
  if (gameActive) return;
  if (which == 'L' && pressed) menuLeft(now);
  if (which == 'R' && !pressed && !btnRHoldDone) menuRight(now);
}

void onButtonHold(char which, unsigned long now) {
  lastActivity = now;
  Serial.printf("Button %s held %lu ms: select\n", which == 'L' ? "LEFT" : "RIGHT", BTN_HOLD_MS);
  if (which == 'R' && !gameActive && menuState != MS_CLOSED) {
    menuLastInput = now;
    menuSelect(now);
  }
}

void updateButtons(unsigned long now) {
  bool rawL = (digitalRead(BTN_L_PIN) == LOW);
  bool rawR = (digitalRead(BTN_R_PIN) == LOW);
  if (rawL != btnL && now - btnLChange > 30) {
    btnL = rawL; btnLChange = now;
    onButton('L', btnL, now);
  }
  if (rawR != btnR && now - btnRChange > 30) {
    btnR = rawR; btnRChange = now;
    if (btnR) { btnRDownSince = now; btnRHoldDone = false; }
    onButton('R', btnR, now);
  }
  if (btnR && !btnRHoldDone && now - btnRDownSince >= BTN_HOLD_MS) {
    btnRHoldDone = true;
    onButtonHold('R', now);
  }
  if (btnL || btnR) lastActivity = now;
}

void goToSleep() {
#if SIM_MODE
  Serial.println("Deep sleep skipped in SIM_MODE");
  sleepAt = 0;
  return;
#endif
  Serial.println("Going to deep sleep. Press either button to wake up.");
  Serial.flush();
  display.clearDisplay();
  display.display();
  display.ssd1306_command(SSD1306_DISPLAYOFF);
  apStop();
  WiFi.mode(WIFI_OFF);
  pinMode(BTN_L_PIN, INPUT_PULLUP);
  pinMode(BTN_R_PIN, INPUT_PULLUP);
  while (digitalRead(BTN_L_PIN) == LOW || digitalRead(BTN_R_PIN) == LOW) delay(10);
  delay(50);
#if defined(SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLEEP) && SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLEEP
  gpio_hold_en((gpio_num_t)BTN_L_PIN);
  gpio_hold_en((gpio_num_t)BTN_R_PIN);
  gpio_deep_sleep_hold_en();
#endif
  esp_deep_sleep_enable_gpio_wakeup((1ULL << BTN_L_PIN) | (1ULL << BTN_R_PIN), ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_deep_sleep_start();
}

void checkIdleSleep(unsigned long now) {
  if (sleepAt && now >= sleepAt) goToSleep();
#if DEEP_SLEEP
  bool busy = gameActive || charging || nearLink || heartPhase != 0 || sadPhase != 0 || sadPending ||
              (apOn && WiFi.softAPgetStationNum() > 0) || now < 15000UL;
  if (busy) lastActivity = now;
  if (now - lastActivity > IDLE_SLEEP_MS) goToSleep();
#endif
}

// ================= Menu =================

void closeMenu() {
  menuState = MS_CLOSED;
  menuMsgUntil = 0;
  menuCloseAfterMsg = false;
}

void showMsg(const char* m, unsigned long ms, bool closeAfter) {
  snprintf(menuMsg, sizeof(menuMsg), "%s", m);
  menuMsgUntil = millis() + ms;
  menuCloseAfterMsg = closeAfter;
}

void menuValue(int pos, char* buf, int n) {
  switch (pos) {
    case 0: snprintf(buf, n, "%s", EYE_NAMES[(eyeMode <= EM_HAPPY) ? (int)eyeMode : 0]); break;
    case 1: snprintf(buf, n, "%s", eyeMode == EM_TEXT ? "ON" : "OFF"); break;
    case 2: snprintf(buf, n, "%d games", GAME_COUNT); break;
    case 3: snprintf(buf, n, "%s", apOn ? "ON" : "OFF"); break;
    case 4: snprintf(buf, n, "%d%%", brightPct); break;
    case 5:
      if (batValid) snprintf(buf, n, "%d%%  %.2fV", batteryPercent(), batMv / 1000.0f);
      else snprintf(buf, n, "no reading");
      break;
    case 6: snprintf(buf, n, "hold R 3 s"); break;
    default: buf[0] = 0; break;
  }
}

void menuSelect(unsigned long now) {
  if (menuState == MS_GAMES) {
    if (gamePos >= GAME_COUNT) {
      menuState = MS_MAIN;
      return;
    }
    gameStart(gamePos);
    return;
  }
  if (menuState == MS_EYES) {
    if (eyePos >= 9) {
      menuState = MS_MAIN;
      return;
    }
    eyeMode = (EyeMode)eyePos;
    saveSettings();
    menuState = MS_MAIN;
    showMsg(EYE_NAMES[eyePos], 900UL, true);
    return;
  }
  switch (menuPos) {
    case 0:
      menuState = MS_EYES;
      eyePos = (eyeMode <= EM_HAPPY) ? (int)eyeMode : 0;
      break;
    case 1:
      eyeMode = (eyeMode == EM_TEXT) ? EM_AUTO : EM_TEXT;
      saveSettings();
      showMsg(eyeMode == EM_TEXT ? "Text ON" : "Text OFF", 900UL, true);
      break;
    case 2:
      menuState = MS_GAMES;
      gamePos = 0;
      break;
    case 3:
      if (apOn) apStop(); else apStart(now);
      showMsg(apOn ? "Hotspot ON" : "Hotspot OFF", 900UL, true);
      break;
    case 4: {
      brightPct = (brightPct < 40) ? 50 : (brightPct < 65) ? 75 : (brightPct < 90) ? 100 : 25;
      applyBrightness();
      saveSettings();
      char b[24];
      snprintf(b, sizeof(b), "Brightness %d%%", brightPct);
      showMsg(b, 900UL, false);
      break;
    }
    case 5: {
      char b[32];
      menuValue(5, b, sizeof(b));
      showMsg(b, 2500UL, false);
      break;
    }
    case 6:
      goToSleep();
      break;
    default:
      closeMenu();
      break;
  }
}

void menuRight(unsigned long now) {
  menuLastInput = now;
  if (menuState == MS_CLOSED) {
    menuState = MS_MAIN;
    menuPos = 0;
    Serial.println("Menu opened");
    return;
  }
  if (now < menuMsgUntil) return;
  if (menuState == MS_GAMES) gamePos = (gamePos + 1) % GAME_N;
  else if (menuState == MS_EYES) eyePos = (eyePos + 1) % EYE_N;
  else menuPos = (menuPos + 1) % MENU_N;
}

void menuLeft(unsigned long now) {
  menuLastInput = now;
  if (menuState == MS_CLOSED || now < menuMsgUntil) return;
  if (menuState == MS_GAMES) gamePos = (gamePos + GAME_N - 1) % GAME_N;
  else if (menuState == MS_EYES) eyePos = (eyePos + EYE_N - 1) % EYE_N;
  else menuPos = (menuPos + MENU_N - 1) % MENU_N;
}

void menuTick(unsigned long now) {
  if (menuMsgUntil && now >= menuMsgUntil) {
    menuMsgUntil = 0;
    if (menuCloseAfterMsg) closeMenu();
  }
  if (menuState != MS_CLOSED && now - menuLastInput > MENU_IDLE_MS) closeMenu();
}

void drawMenu(unsigned long now) {
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);

  if (now < menuMsgUntil) {
    int w = strlen(menuMsg) * 6;
    display.setCursor(w < SCREEN_W ? (SCREEN_W - w) / 2 : 0, 28);
    display.print(menuMsg);
    return;
  }

  bool inGames = (menuState == MS_GAMES);
  bool inEyes = (menuState == MS_EYES) || inGames;
  const char* title = inGames ? "GAMES" : (inEyes ? "EYE STYLE" : "MENU");
  int pos = inGames ? gamePos : (inEyes ? eyePos : menuPos);
  int n = inGames ? GAME_N : (inEyes ? EYE_N : MENU_N);
  const char* item = inGames ? GAME_NAMES[gamePos] : (inEyes ? EYE_NAMES[eyePos] : MENU_ITEMS[menuPos]);

  display.setCursor(0, 0);
  display.print(title);
  char pg[12];
  snprintf(pg, sizeof(pg), "%d/%d", pos + 1, n);
  display.setCursor(SCREEN_W - (int)strlen(pg) * 6, 0);
  display.print(pg);

  display.fillTriangle(4, 32, 13, 25, 13, 39, SSD1306_WHITE);
  display.fillTriangle(123, 32, 114, 25, 114, 39, SSD1306_WHITE);

  display.setTextSize(2);
  int w = strlen(item) * 12;
  display.setCursor((SCREEN_W - w) / 2, 24);
  display.print(item);

  display.setTextSize(1);
  if (!inEyes) {
    char val[24];
    menuValue(menuPos, val, sizeof(val));
    int vw = strlen(val) * 6;
    display.setCursor((SCREEN_W - vw) / 2, 44);
    display.print(val);
  }

  if (btnR && now - btnRDownSince > 400UL) {
    float f = (float)(now - btnRDownSince) / (float)BTN_HOLD_MS;
    if (f > 1.0f) f = 1.0f;
    display.drawRect(0, 55, SCREEN_W, 9, SSD1306_WHITE);
    display.fillRect(0, 55, (int)(SCREEN_W * f), 9, SSD1306_WHITE);
  } else {
    display.setCursor(0, 56);
    display.print("<L  R>  hold R = OK");
  }
}

// ================= Games (two buttons) =================

const char* const GAME_HELP[GAME_COUNT] = {
  "R: jump  L: duck", "L or R: flap", "L: up  R: down", "L: left  R: right", "L/R: turn"
};

bool gPrevL = false, gPrevR = false, gLp = false, gRp = false;
unsigned long gBothSince = 0, gLast = 0, gIntroUntil = 0, gOverAt = 0;
bool gOver = false, gNew = false;
int gScore = 0;
uint16_t gBest = 0;
unsigned long gT = 0;

void gameLoadBest() {
  char k[8];
  snprintf(k, sizeof(k), "hs%d", gameId);
  prefs.begin("kc", false);
  gBest = prefs.getUShort(k, 0);
  prefs.end();
}

void gameSaveBest() {
  char k[8];
  snprintf(k, sizeof(k), "hs%d", gameId);
  prefs.begin("kc", false);
  prefs.putUShort(k, gBest);
  prefs.end();
}

void gameFinish() {
  if (gOver) return;
  gOver = true;
  gOverAt = millis();
  gNew = false;
  if (gScore > (int)gBest) {
    gBest = (uint16_t)gScore;
    gNew = true;
    gameSaveBest();
  }
}

void drawGameScore() {
  char b[8];
  snprintf(b, sizeof(b), "%d", gScore);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(SCREEN_W - (int)strlen(b) * 6 - 1, 0);
  display.print(b);
}

// ---------- Dino Run: R = jump, L = duck (in the air: fast fall) ----------
const int D_GY = 58;
float dY, dVy, dSpeed, dDist;
bool dDuck;
float oX[3];
uint8_t oT[3], oW[3], oH[3];
bool oOn[3];
int dNext;

void dinoInit() {
  dY = 0; dVy = 0; dSpeed = 3.0f; dDist = 0; dDuck = false; dNext = 30;
  for (int i = 0; i < 3; i++) oOn[i] = false;
  gScore = 0;
}

void dinoUpdate() {
  bool onGround = (dY <= 0.01f);
  if (onGround && gRp) dVy = 7.6f;
  dDuck = btnL && onGround;
  if (!onGround && btnL) dVy -= 1.2f;
  dVy -= 0.9f;
  dY += dVy;
  if (dY <= 0) { dY = 0; dVy = 0; }

  dSpeed = min(6.5f, 3.0f + gScore / 120.0f);
  dDist += dSpeed;
  gScore = (int)(dDist / 10.0f);

  if (--dNext <= 0) {
    for (int i = 0; i < 3; i++) {
      if (!oOn[i]) {
        oOn[i] = true;
        oX[i] = SCREEN_W;
        bool bird = (gScore > 150) && random(100) < 30;
        if (bird) { oT[i] = 1; oW[i] = 12; oH[i] = 8; }
        else { oT[i] = 0; oW[i] = random(5, 10); oH[i] = random(9, 16); }
        break;
      }
    }
    dNext = (int)(random(70, 150) / dSpeed);
  }

  int dh = dDuck ? 7 : 12, dw = dDuck ? 14 : 10, dx = dDuck ? 12 : 14;
  float dTop = D_GY - dY - dh, dBot = D_GY - dY;
  for (int i = 0; i < 3; i++) {
    if (!oOn[i]) continue;
    oX[i] -= dSpeed;
    if (oX[i] < -14) { oOn[i] = false; continue; }
    float oTop = (oT[i] == 1) ? (D_GY - 16) : (D_GY - oH[i]);
    float oBot = (oT[i] == 1) ? (D_GY - 8) : D_GY;
    if (dx + dw - 2 > oX[i] + 1 && dx + 2 < oX[i] + oW[i] - 1 && dBot - 2 > oTop + 1 && dTop + 2 < oBot - 1) {
      gameFinish();
    }
  }
}

void dinoDraw() {
  display.drawFastHLine(0, D_GY, SCREEN_W, SSD1306_WHITE);
  for (int i = 0; i < 6; i++) {
    int gx = ((i * 29) - (int)dDist) % 128;
    if (gx < 0) gx += 128;
    display.drawPixel(gx, D_GY + 3 + (i % 3), SSD1306_WHITE);
  }
  int x = 14, y0 = (int)(D_GY - dY);
  bool step = ((gT / 4) % 2) == 0;
  if (!dDuck) {
    display.fillRect(x + 1, y0 - 9, 7, 6, SSD1306_WHITE);
    display.fillRect(x + 4, y0 - 12, 6, 5, SSD1306_WHITE);
    display.drawPixel(x + 8, y0 - 11, SSD1306_BLACK);
    display.fillRect(x - 2, y0 - 8, 3, 2, SSD1306_WHITE);
    display.fillRect(x + 2, y0 - 3, 2, (dY > 0 || step) ? 3 : 2, SSD1306_WHITE);
    display.fillRect(x + 6, y0 - 3, 2, (dY > 0 || !step) ? 3 : 2, SSD1306_WHITE);
  } else {
    display.fillRect(x - 1, y0 - 6, 10, 4, SSD1306_WHITE);
    display.fillRect(x + 8, y0 - 7, 6, 4, SSD1306_WHITE);
    display.drawPixel(x + 12, y0 - 6, SSD1306_BLACK);
    display.fillRect(x + 1, y0 - 2, 2, 2, SSD1306_WHITE);
    display.fillRect(x + 6, y0 - 2, 2, 2, SSD1306_WHITE);
  }
  for (int i = 0; i < 3; i++) {
    if (!oOn[i]) continue;
    int ox = (int)oX[i];
    if (oT[i] == 0) {
      display.fillRect(ox + oW[i] / 2 - 1, D_GY - oH[i], 3, oH[i], SSD1306_WHITE);
      display.fillRect(ox, D_GY - oH[i] + 3, 3, 4, SSD1306_WHITE);
      display.fillRect(ox + oW[i] - 3, D_GY - oH[i] + 5, 3, 4, SSD1306_WHITE);
    } else {
      int by = D_GY - 16;
      display.fillRect(ox + 2, by + 3, 9, 3, SSD1306_WHITE);
      display.fillRect(ox, by + 4, 3, 2, SSD1306_WHITE);
      if (step) display.fillTriangle(ox + 4, by + 3, ox + 9, by + 3, ox + 6, by, SSD1306_WHITE);
      else display.fillTriangle(ox + 4, by + 6, ox + 9, by + 6, ox + 6, by + 9, SSD1306_WHITE);
    }
  }
  drawGameScore();
}

// ---------- Flappy: L or R = flap ----------
float fY, fVy;
float pX[3];
int pG[3];
bool pPass[3];

void flappyInit() {
  fY = 28; fVy = 0;
  for (int i = 0; i < 3; i++) { pX[i] = 128 + i * 52; pG[i] = random(8, 32); pPass[i] = false; }
  gScore = 0;
}

void flappyUpdate() {
  if (gLp || gRp) fVy = -3.4f;
  fVy += 0.32f;
  fY += fVy;
  float spd = 1.8f + min(gScore * 0.04f, 1.0f);
  for (int i = 0; i < 3; i++) {
    pX[i] -= spd;
    if (pX[i] < -14) { pX[i] += 156; pG[i] = random(8, 32); pPass[i] = false; }
    if (!pPass[i] && pX[i] + 12 < 28) { pPass[i] = true; gScore++; }
    if (28 + 8 > pX[i] && 28 < pX[i] + 12) {
      if (fY < pG[i] || fY + 6 > pG[i] + 24) gameFinish();
    }
  }
  if (fY < 0 || fY > 58) gameFinish();
}

void flappyDraw() {
  for (int i = 0; i < 3; i++) {
    int px = (int)pX[i], g = pG[i];
    display.fillRect(px, 0, 12, g, SSD1306_WHITE);
    display.fillRect(px - 1, g - 3, 14, 3, SSD1306_WHITE);
    display.fillRect(px, g + 24, 12, SCREEN_H - g - 24, SSD1306_WHITE);
    display.fillRect(px - 1, g + 24, 14, 3, SSD1306_WHITE);
  }
  int by = (int)fY;
  display.fillRect(28, by, 8, 6, SSD1306_WHITE);
  display.drawPixel(33, by + 1, SSD1306_BLACK);
  display.drawFastHLine(26, by + 2 + (fVy < 0 ? -1 : 1), 3, SSD1306_WHITE);
  drawGameScore();
}

// ---------- Pong: L = paddle up, R = paddle down. 3 lives ----------
float pgY, pgAY, pgBX, pgBY, pgVX, pgVY;
int pgLives, pgPH, pgWait;

void pongServe(int dir) {
  float sp = min(4.5f, 2.2f + gScore * 0.08f);
  pgBX = 62; pgBY = 30;
  pgVX = dir * sp;
  pgVY = random(-12, 13) / 10.0f;
  pgWait = 20;
}

void pongInit() {
  pgPH = 16; pgY = 24; pgAY = 24; pgLives = 3; gScore = 0;
  pongServe(1);
}

void pongUpdate() {
  pgPH = max(8, 16 - gScore / 5);
  if (btnL) pgY -= 2.8f;
  if (btnR) pgY += 2.8f;
  pgY = constrain(pgY, 0.0f, (float)(SCREEN_H - pgPH));
  if (pgWait > 0) { pgWait--; return; }

  float target = pgBY + 1 - pgPH / 2.0f;
  float as = 1.4f + min(gScore * 0.05f, 1.4f);
  if (pgVX > 0 || pgBX > 64) {
    if (target > pgAY + 2) pgAY += as;
    else if (target < pgAY - 2) pgAY -= as;
  }
  pgAY = constrain(pgAY, 0.0f, (float)(SCREEN_H - pgPH));

  pgBX += pgVX; pgBY += pgVY;
  if (pgBY < 0) { pgBY = 0; pgVY = -pgVY; }
  if (pgBY > SCREEN_H - 3) { pgBY = SCREEN_H - 3; pgVY = -pgVY; }
  float sp = min(4.5f, 2.2f + gScore * 0.08f);
  if (pgVX < 0 && pgBX <= 6 && pgBX >= 0 && pgBY + 3 >= pgY && pgBY <= pgY + pgPH) {
    float off = (pgBY + 1.5f - (pgY + pgPH / 2.0f)) / (pgPH / 2.0f + 1);
    pgVX = sp; pgVY = off * 2.8f; pgBX = 6.5f;
  }
  if (pgVX > 0 && pgBX + 3 >= 122 && pgBX <= 126 && pgBY + 3 >= pgAY && pgBY <= pgAY + pgPH) {
    float off = (pgBY + 1.5f - (pgAY + pgPH / 2.0f)) / (pgPH / 2.0f + 1);
    pgVX = -sp; pgVY = off * 2.8f; pgBX = 118.5f;
  }
  if (pgBX < -4) {
    pgLives--;
    if (pgLives <= 0) gameFinish(); else pongServe(1);
  } else if (pgBX > SCREEN_W + 1) {
    gScore++;
    pongServe(1);
  }
}

void pongDraw() {
  for (int y = 0; y < SCREEN_H; y += 6) display.drawFastVLine(63, y, 3, SSD1306_WHITE);
  display.fillRect(3, (int)pgY, 3, pgPH, SSD1306_WHITE);
  display.fillRect(122, (int)pgAY, 3, pgPH, SSD1306_WHITE);
  if (pgWait == 0 || (pgWait / 3) % 2 == 0) display.fillRect((int)pgBX, (int)pgBY, 3, 3, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(52, 0);
  display.print(gScore);
  for (int i = 0; i < pgLives; i++) display.fillRect(10 + i * 6, 1, 3, 3, SSD1306_WHITE);
}

// ---------- Breakout: L = paddle left, R = paddle right. 3 lives ----------
bool brBricks[4][8];
int brkLeft, brLives, brWait;
float brPX, brBX, brBY, brVX, brVY, brSp;

void breakoutBuild() {
  for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) brBricks[r][c] = true;
  brkLeft = 32;
}

void breakoutServe() {
  brWait = 30; brVX = 0; brVY = 0;
}

void breakoutInit() {
  brPX = 53; brLives = 3; brSp = 2.0f; gScore = 0;
  breakoutBuild();
  breakoutServe();
}

bool brickHit(float cx, float cy) {
  if (cx < 0 || cy < 8) return false;
  int c = (int)(cx / 16), r = (int)((cy - 8) / 7);
  if (c < 0 || c >= 8 || r < 0 || r >= 4) return false;
  if (!brBricks[r][c]) return false;
  brBricks[r][c] = false;
  brkLeft--;
  gScore++;
  return true;
}

void breakoutUpdate() {
  if (btnL) brPX -= 3.2f;
  if (btnR) brPX += 3.2f;
  brPX = constrain(brPX, 0.0f, (float)(SCREEN_W - 22));
  if (brWait > 0) {
    brWait--;
    brBX = brPX + 10; brBY = 56;
    if (brWait == 0) { brVX = (random(2) ? 1.3f : -1.3f); brVY = -brSp; }
    return;
  }
  brBX += brVX;
  if (brBX < 0) { brBX = 0; brVX = -brVX; }
  if (brBX > SCREEN_W - 3) { brBX = SCREEN_W - 3; brVX = -brVX; }
  if (brickHit(brBX + 1.5f, brBY + 1.5f)) brVX = -brVX;
  brBY += brVY;
  if (brBY < 0) { brBY = 0; brVY = -brVY; }
  if (brickHit(brBX + 1.5f, brBY + 1.5f)) brVY = -brVY;

  if (brVY > 0 && brBY + 3 >= 60 && brBY + 3 <= 64.5f && brBX + 3 >= brPX && brBX <= brPX + 22) {
    float off = (brBX + 1.5f - (brPX + 11)) / 12.0f;
    brVY = -brSp;
    brVX = off * 2.6f;
    if (fabsf(brVX) < 0.5f) brVX = (brVX < 0) ? -0.5f : 0.5f;
    brBY = 56.5f;
  }
  if (brBY > SCREEN_H) {
    brLives--;
    if (brLives <= 0) gameFinish(); else breakoutServe();
  }
  if (brkLeft <= 0) {
    breakoutBuild();
    brSp = min(3.4f, brSp + 0.25f);
    breakoutServe();
  }
}

void breakoutDraw() {
  for (int r = 0; r < 4; r++)
    for (int c = 0; c < 8; c++)
      if (brBricks[r][c]) display.fillRect(c * 16 + 1, 8 + r * 7, 14, 5, SSD1306_WHITE);
  display.fillRect((int)brPX, 60, 22, 3, SSD1306_WHITE);
  display.fillRect((int)brBX, (int)brBY, 3, 3, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.print(gScore);
  for (int i = 0; i < brLives; i++) display.fillRect(SCREEN_W - 6 - i * 6, 1, 3, 3, SSD1306_WHITE);
}

// ---------- Snake: L = turn left, R = turn right (walls wrap around) ----------
const int SN_COLS = 32, SN_ROWS = 16, SN_MAX = 250;
uint8_t snX[SN_MAX + 1], snY[SN_MAX + 1];
int snLen, snDir, snFx, snFy, snTick;
bool snTurned;

void snakeFood() {
  for (int tries = 0; tries < 200; tries++) {
    int x = random(SN_COLS), y = random(SN_ROWS);
    bool isFree = true;
    for (int i = 0; i < snLen; i++) if (snX[i] == x && snY[i] == y) { isFree = false; break; }
    if (isFree) { snFx = x; snFy = y; return; }
  }
}

void snakeInit() {
  snLen = 3; snDir = 1; snTick = 0; snTurned = false; gScore = 0;
  for (int i = 0; i < snLen; i++) { snX[i] = 12 - i; snY[i] = 8; }
  snakeFood();
}

void snakeUpdate() {
  if (!snTurned) {
    if (gLp) { snDir = (snDir + 3) % 4; snTurned = true; }
    else if (gRp) { snDir = (snDir + 1) % 4; snTurned = true; }
  }
  int delayFrames = max(2, 6 - gScore / 5);
  if (++snTick < delayFrames) return;
  snTick = 0;
  snTurned = false;
  int nx = snX[0], ny = snY[0];
  if (snDir == 0) ny--; else if (snDir == 1) nx++; else if (snDir == 2) ny++; else nx--;
  nx = (nx + SN_COLS) % SN_COLS;
  ny = (ny + SN_ROWS) % SN_ROWS;
  bool ate = (nx == snFx && ny == snFy);
  int check = ate ? snLen : snLen - 1;
  for (int i = 0; i < check; i++) {
    if (snX[i] == nx && snY[i] == ny) { gameFinish(); return; }
  }
  if (ate && snLen < SN_MAX) snLen++;
  memmove(&snX[1], &snX[0], snLen - 1);
  memmove(&snY[1], &snY[0], snLen - 1);
  snX[0] = nx; snY[0] = ny;
  if (ate) {
    gScore++;
    snakeFood();
  }
}

void snakeDraw() {
  for (int i = 0; i < snLen; i++) {
    if (i == 0) display.fillRect(snX[i] * 4, snY[i] * 4, 4, 4, SSD1306_WHITE);
    else display.fillRect(snX[i] * 4, snY[i] * 4, 3, 3, SSD1306_WHITE);
  }
  display.drawRect(snFx * 4, snFy * 4, 4, 4, SSD1306_WHITE);
  display.drawPixel(snFx * 4 + 1, snFy * 4 + 1, SSD1306_WHITE);
}

// ---------- Game framework ----------
void gameReset() {
  switch (gameId) {
    case 0: dinoInit(); break;
    case 1: flappyInit(); break;
    case 2: pongInit(); break;
    case 3: breakoutInit(); break;
    default: snakeInit(); break;
  }
  gOver = false; gNew = false; gT = 0;
}

void gameUpdate() {
  switch (gameId) {
    case 0: dinoUpdate(); break;
    case 1: flappyUpdate(); break;
    case 2: pongUpdate(); break;
    case 3: breakoutUpdate(); break;
    default: snakeUpdate(); break;
  }
}

void gameDraw() {
  switch (gameId) {
    case 0: dinoDraw(); break;
    case 1: flappyDraw(); break;
    case 2: pongDraw(); break;
    case 3: breakoutDraw(); break;
    default: snakeDraw(); break;
  }
}

void gameStart(int id) {
  gameId = id;
  gameActive = true;
  menuState = MS_CLOSED;
  menuMsgUntil = 0;
  gameLoadBest();
  gameReset();
  gPrevL = btnL; gPrevR = btnR;
  gBothSince = 0;
  gLast = 0;
  gIntroUntil = millis() + 2500UL;
  lastActivity = millis();
}

void gameQuit() {
  gameActive = false;
  menuState = MS_GAMES;
  gamePos = gameId;
  menuMsgUntil = 0;
  menuLastInput = millis();
}

void drawGameIntro() {
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(2);
  const char* nm = GAME_NAMES[gameId];
  display.setCursor((SCREEN_W - (int)strlen(nm) * 12) / 2, 8);
  display.print(nm);
  display.setTextSize(1);
  const char* hp = GAME_HELP[gameId];
  display.setCursor((SCREEN_W - (int)strlen(hp) * 6) / 2, 32);
  display.print(hp);
  char b[24];
  snprintf(b, sizeof(b), "Best: %u", (unsigned)gBest);
  display.setCursor((SCREEN_W - (int)strlen(b) * 6) / 2, 44);
  display.print(b);
  display.setCursor(0, 56);
  display.print("Hold L+R 3s = quit");
}

void drawGameOver() {
  display.fillRect(16, 14, 96, 36, SSD1306_BLACK);
  display.drawRect(16, 14, 96, 36, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  const char* t = gNew ? "NEW BEST!" : "GAME OVER";
  display.setCursor((SCREEN_W - (int)strlen(t) * 6) / 2, 18);
  display.print(t);
  char b[24];
  snprintf(b, sizeof(b), "Sc:%d Best:%u", gScore, (unsigned)gBest);
  display.setCursor((SCREEN_W - (int)strlen(b) * 6) / 2, 28);
  display.print(b);
  display.setCursor(22, 39);
  display.print("R:again L:menu");
}

void gameTick(unsigned long now) {
  if (now - gLast < 33UL) { delay(2); return; }
  gLast = now;
  gLp = btnL && !gPrevL;
  gRp = btnR && !gPrevR;
  gPrevL = btnL; gPrevR = btnR;
  lastActivity = now;

  if (btnL && btnR) {
    if (!gBothSince) gBothSince = now;
    if (now - gBothSince >= 3000UL) { gameQuit(); return; }
  } else {
    gBothSince = 0;
  }

  display.clearDisplay();
  if (now < gIntroUntil) {
    drawGameIntro();
    if (gLp || gRp) gIntroUntil = 0;
  } else if (gOver) {
    gameDraw();
    drawGameOver();
    if (now - gOverAt > 600UL) {
      if (gRp) { gameReset(); }
      else if (gLp) { gameQuit(); return; }
    }
  } else {
    gT++;
    gameUpdate();
    gameDraw();
  }
  if (gBothSince && now - gBothSince > 250UL) {
    display.fillRect(0, SCREEN_H - 3, (int)(min(now - gBothSince, 3000UL) * SCREEN_W / 3000UL), 3, SSD1306_INVERSE);
  }
  display.display();
}

// ================= Main =================

void setup() {
#if !SIM_MODE
  setCpuFrequencyMhz(80);
#endif
  esp_log_level_set("phy_init", ESP_LOG_ERROR);
#if defined(SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLEEP) && SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLEEP
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis((gpio_num_t)BTN_L_PIN);
  gpio_hold_dis((gpio_num_t)BTN_R_PIN);
#endif
  wokeFromSleep = (esp_reset_reason() == ESP_RST_DEEPSLEEP);
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  Wire.begin(SDA_PIN, SCL_PIN);
#if BATTERY_SENSE
  analogSetPinAttenuation(BAT_PIN, ADC_11db);
#if CHG_FROM_USB
  analogSetPinAttenuation(CHG_PIN, ADC_11db);
  pinMode(CHG_PIN, INPUT_PULLDOWN);
#else
  pinMode(CHG_PIN, INPUT_PULLUP);
#endif
#endif
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println("SSD1306 not found: check wiring and address (0x3C / 0x3D)");
    for (;;) delay(1000);
  }
  display.clearDisplay();
  display.display();
  randomSeed(micros());

  loadSettings();
  setupWeb();
  pinMode(AP_BTN_PIN, INPUT_PULLUP);
  pinMode(BTN_L_PIN, INPUT_PULLUP);
  pinMode(BTN_R_PIN, INPUT_PULLUP);
  refreshBattery();
  if (wokeFromSleep) Serial.println("Woke up from deep sleep (button)");
  printHelp();
}

void loop() {
  unsigned long now = millis();

  handleSerial();

  if (now - lastBat >= 500) {
    lastBat = now;
    refreshBattery();
  }

  if (now - lastPrint >= 2000) {
    lastPrint = now;
    printStatus();
  }

  if (apOn) server.handleClient();
  updateAp(now);
  checkApButton(now);
  updateButtons(now);
  trackBattery(now);
  checkIdleSleep(now);

  static bool linkStarted = false;
  if (!SIM_MODE && !linkStarted && now > 2000UL) {
    linkStarted = true;
    linkBegin();
    linkReady = true;
  }

  static bool hotspotBootDone = false;
  if (!SIM_MODE && !hotspotBootDone && now > 5000UL) {
    hotspotBootDone = true;
    if (!wokeFromSleep) {
      apSplashOnStart = false;
      apStart(now);
      apSplashOnStart = true;
    }
  }

  updateLink(now);
  updateSocial(now);
  updateChargeSleep(now);

  if (gameActive) {
    gameTick(now);
    return;
  }

  menuTick(now);
  if (menuState != MS_CLOSED) {
    display.clearDisplay();
    drawMenu(now);
    display.display();
    delay(20);
    return;
  }

  if (now < apSplashUntil) {
    display.clearDisplay();
    drawApSplash();
    display.display();
    delay(25);
    return;
  }

  if (eyeMode == EM_TEXT) {
    display.clearDisplay();
    drawTextScene();
    display.display();
    delay(25);
    return;
  }

  if (eyeMode == EM_AUTO && sleepPhase != 0) {
    curX += (0 - curX) * 0.2f;
    curY += (0 - curY) * 0.2f;
    display.clearDisplay();
    drawFaceExtras(now);
    drawChargeSleepScene(now);
    display.display();
    delay(25);
    return;
  }

  if (now >= nextMove && heartPhase == 0) {
    if (sadPhase != 0) {
      tgtX = random(-6, 7);
      tgtY = random(1, 4);
      nextMove = now + random(2500, 5000);
    } else if (state == SLEEPY) {
      tgtX = random(-8, 9);
      tgtY = random(-2, 3);
      nextMove = now + random(1800, 4500);
    } else {
      if (random(4) == 0) { tgtX = 0; tgtY = 0; }
      else { tgtX = random(-8, 9); tgtY = random(-3, 4); }
      nextMove = now + (state == LOWBAT ? random(1200, 3500) : random(700, 2500));
    }
  }

  float ease = (sadPhase != 0) ? 0.08f : ((state == NORMAL) ? 0.25f : (state == SLEEPY ? 0.08f : 0.12f));
  curX += (tgtX - curX) * ease;
  curY += (tgtY - curY) * ease;

  bool slowBlink = (state == SLEEPY) || (sadPhase != 0);
  float blinkOpen = 1.0f;
  if (!blinking && now >= nextBlink) {
    blinking = true;
    blinkStart = now;
    blinkMs = slowBlink ? 500 : 200;
  }
  if (blinking) {
    float t = (float)(now - blinkStart) / blinkMs;
    if (t >= 1.0f) {
      blinking = false;
      nextBlink = now + (slowBlink ? random(2500, 5000) : random(2000, 5000));
    } else {
      blinkOpen = fabsf(1.0f - 2.0f * t);
    }
  }

  updateNod(now, state == SLEEPY && sadPhase == 0);

  float tiltTarget = 0;
  if (state == SLEEPY)      tiltTarget = -(2.0f + 3.0f * sleepiness);
  else if (state == LOWBAT) tiltTarget = -(3.0f + 3.0f * severity);
  browTilt += (tiltTarget - browTilt) * 0.12f;
  updateBrowQuirks(now, state == NORMAL && heartPhase == 0 && sadPhase == 0);

  bool glitching = false;
  if (state == LOWBAT) {
    if (now >= nextGlitch) {
      glitchUntil = now + random(80, 250);
      long calm = (long)(3500 - 3200 * severity);
      nextGlitch = now + random(calm / 2, calm + 1) + 100;
      burstShowsX = (random(100) < (int)(30 + 60 * severity));
    }
    glitching = (now < glitchUntil);
  }

  int jx = 0, jy = 0;
  if (glitching) { jx = random(-5, 6); jy = random(-3, 4); }

  display.clearDisplay();
  drawFaceExtras(now);
  if (eyeMode != EM_AUTO) {
    drawForcedEyes(now, blinkOpen);
  } else if (heartPhase != 0) {
    drawHeartScene(now, jx, jy, glitching);
  } else if (sadPhase != 0) {
    drawSadScene(now, jx, jy, glitching, blinkOpen);
  } else if (state == SLEEPY) {
    float lid = 0.8f - 0.3f * sleepiness;
    float open = min(blinkOpen, nodOpen);
    int h = max(3, (int)(EYE_H * lid * open));
    int top = drawSleepyEyes(h, (int)nodY);
    float lift = -1.0f + nodRaise;
    drawBrows((int)curX, top, browTilt, lift, lift, 0.6f);
    if (nodPhase == 2) drawZzz();
  } else if (state == LOWBAT) {
    int h = max(4, (int)(EYE_H * blinkOpen * 0.75f));
    if (glitching && burstShowsX) {
      if (random(4) != 0) {
        drawXEyes(jx, jy);
        drawBrows(jx, CENTER_Y - 9 + jy, glitchTilt(), random(-2, 3), random(-2, 3), 0.4f);
      }
    } else {
      int top = drawEyes(jx, jy, h);
      float tilt = glitching ? glitchTilt() : browTilt;
      int nerve = 0;
      if (random(100) < (int)(severity * 25)) nerve = random(-1, 2);
      float lL = nerve, lR = nerve;
      if (glitching) { lL += random(-2, 3); lR += random(-2, 3); }
      drawBrows((int)curX + jx, top, tilt, lL, lR, 0.4f);
    }
    if (glitching) drawGlitch();
  } else {
    int h = max(4, (int)(EYE_H * blinkOpen));
    int top = drawEyes(0, 0, h);
    drawBrows((int)curX, top, browTilt, liftL, liftR, 0.3f);
  }
  display.display();

  delay(25);
}