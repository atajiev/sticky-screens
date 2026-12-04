/*
 * reTerminal Sticky — прошивка Азата, v0.2
 *
 * Что делает:
 *  - помнит до 5 сетей Wi-Fi (дом, телефон, работа…) и сам выбирает
 *    сеть с лучшим сигналом, где реально есть интернет
 *  - каждые 15 минут скачивает готовые экраны с GitHub (main / weather / rates)
 *  - рисует часы поверх главного экрана и обновляет их каждую минуту
 *
 * Кнопки:
 *  ▲ / ▼            — листать экраны
 *  AI/OK            — на главный экран
 *  держать ▼ 2 с    — меню сетей Wi-Fi (выбрать вручную / автовыбор / добавить)
 *  при включении держать ▲ и ▼ 3 с — забыть все сети
 *
 * Плата в Arduino: XIAO_ESP32S3, PSRAM: OPI PSRAM. Библиотеки: Seeed_GFX2, WiFiManager (tzapu).
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <esp_wifi.h>
#include <time.h>
#include <Seeed_GFX.h>
#include "screens.h"

#define FW_VERSION "0.2"

static const char* BASE_URL = "https://raw.githubusercontent.com/atajiev/sticky-screens/out/";
static const char* TZ_INFO = "<+06>-6";  // Бишкек, UTC+6

static const int PIN_POWER_HOLD = 45;
static const int PIN_POWER_LOCK = 46;
static const int PIN_BTN_AI = 4;
static const int PIN_BTN_UP = 5;
static const int PIN_BTN_DOWN = 6;

static const int SCREEN_W = 800, SCREEN_H = 480;
static const size_t FRAME_BYTES = SCREEN_W * SCREEN_H / 8;  // 48000
static const int CLOCK_X = 16, CLOCK_Y = 14, GLYPH_W = 48, GLYPH_H = 72;
static const size_t GLYPH_BYTES = (GLYPH_W / 8) * GLYPH_H;
static const size_t DIGITS_BYTES = GLYPH_BYTES * 11;

static const uint32_t FETCH_INTERVAL_MS = 15UL * 60UL * 1000UL;
static const uint32_t RETRY_INTERVAL_MS = 60UL * 1000UL;
static const uint32_t LONG_PRESS_MS = 2000;
static const uint32_t MENU_TIMEOUT_MS = 90UL * 1000UL;
static const int FULL_REFRESH_EVERY = 30;

static const char* SCREENS[] = {"main", "weather", "rates"};
static const int SCREEN_COUNT = 3;

static const int MAX_NETS = 5;

Seeed_GFX display(Seeed_Product::reTerminal_Sticky);
Preferences prefs;

struct Net { String ssid; String pass; };
Net nets[MAX_NETS];
int netCount = 0;
int pinnedNet = -1;   // -1 = автовыбор
int connectedNet = -1;

uint8_t* frames[SCREEN_COUNT] = {nullptr};
bool haveFrame[SCREEN_COUNT] = {false};
uint8_t* digits = nullptr;
bool haveDigits = false;
uint8_t* tmpBuf = nullptr;

int current = 0;
uint32_t lastFetch = 0;
bool lastFetchOk = false;
bool online = false;
int lastMinuteShown = -1;
int partialCount = 0;

enum BtnEvent { EV_NONE, EV_UP, EV_DOWN, EV_AI, EV_LONG_DOWN, EV_LONG_AI };

// --- прототипы (сборка без автогенерации)
void keepPowerOn();
bool buttonDown(int pin);
BtnEvent readButton();
void showStatic(const uint8_t* bmp);
void loadNets();
void saveNets();
void addNet(const String& ssid, const String& pass);
void importCurrentConfig();
bool internetOk();
bool tryNet(int i);
bool connectBest();
bool runPortal();
void wifiMenu();
bool httpGet(const String& url, uint8_t* buf, size_t expected);
bool fetchAll();
void drawClock(bool partial);
void render();

void keepPowerOn() {
  pinMode(PIN_POWER_HOLD, OUTPUT);
  pinMode(PIN_POWER_LOCK, OUTPUT);
  digitalWrite(PIN_POWER_HOLD, HIGH);
  digitalWrite(PIN_POWER_LOCK, HIGH);
}

bool buttonDown(int pin) { return digitalRead(pin) == LOW; }

// Короткое нажатие — по отпусканию; долгое — сразу через 2 с.
BtnEvent readButton() {
  int pin = -1;
  if (buttonDown(PIN_BTN_UP)) pin = PIN_BTN_UP;
  else if (buttonDown(PIN_BTN_DOWN)) pin = PIN_BTN_DOWN;
  else if (buttonDown(PIN_BTN_AI)) pin = PIN_BTN_AI;
  if (pin < 0) return EV_NONE;
  delay(25);
  if (!buttonDown(pin)) return EV_NONE;
  uint32_t t0 = millis();
  while (buttonDown(pin)) {
    if (millis() - t0 >= LONG_PRESS_MS) {
      while (buttonDown(pin)) delay(10);
      if (pin == PIN_BTN_DOWN) return EV_LONG_DOWN;
      if (pin == PIN_BTN_AI) return EV_LONG_AI;
      return EV_UP;
    }
    delay(10);
  }
  if (pin == PIN_BTN_UP) return EV_UP;
  if (pin == PIN_BTN_DOWN) return EV_DOWN;
  return EV_AI;
}

void showStatic(const uint8_t* bmp) {
  display.drawBitmap(0, 0, bmp, SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  display.update();
}

// ---------------------------------------------------------------- сети Wi-Fi

void loadNets() {
  prefs.begin("wifi", true);
  netCount = min((int)prefs.getInt("n", 0), MAX_NETS);
  for (int i = 0; i < netCount; i++) {
    nets[i].ssid = prefs.getString(("s" + String(i)).c_str(), "");
    nets[i].pass = prefs.getString(("p" + String(i)).c_str(), "");
  }
  pinnedNet = prefs.getInt("pin", -1);
  if (pinnedNet >= netCount) pinnedNet = -1;
  prefs.end();
}

void saveNets() {
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.putInt("n", netCount);
  for (int i = 0; i < netCount; i++) {
    prefs.putString(("s" + String(i)).c_str(), nets[i].ssid);
    prefs.putString(("p" + String(i)).c_str(), nets[i].pass);
  }
  prefs.putInt("pin", pinnedNet);
  prefs.end();
}

void addNet(const String& ssid, const String& pass) {
  if (ssid.length() == 0) return;
  for (int i = 0; i < netCount; i++) {
    if (nets[i].ssid == ssid) {
      nets[i].pass = pass;
      saveNets();
      return;
    }
  }
  if (netCount == MAX_NETS) {  // забываем самую старую
    for (int i = 1; i < MAX_NETS; i++) nets[i - 1] = nets[i];
    netCount--;
    if (pinnedNet == 0) pinnedNet = -1;
    else if (pinnedNet > 0) pinnedNet--;
  }
  nets[netCount].ssid = ssid;
  nets[netCount].pass = pass;
  netCount++;
  saveNets();
}

// Берём сеть, которую последней ввели в портале (или сохранила v0.1).
void importCurrentConfig() {
  wifi_config_t c;
  if (esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && c.sta.ssid[0]) {
    addNet(String((char*)c.sta.ssid), String((char*)c.sta.password));
  }
}

bool internetOk() {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(6000);
  if (!http.begin(client, "http://connectivitycheck.gstatic.com/generate_204")) return false;
  int code = http.GET();
  http.end();
  return code == 204;
}

bool tryNet(int i) {
  if (i < 0 || i >= netCount) return false;
  Serial.printf("Wi-Fi: пробую %s\n", nets[i].ssid.c_str());
  WiFi.disconnect(false, false);
  delay(100);
  WiFi.begin(nets[i].ssid.c_str(), nets[i].pass.c_str());
  for (int k = 0; k < 60 && WiFi.status() != WL_CONNECTED; k++) delay(200);
  if (WiFi.status() == WL_CONNECTED && internetOk()) {
    connectedNet = i;
    Serial.printf("Wi-Fi: %s — интернет есть\n", nets[i].ssid.c_str());
    return true;
  }
  return false;
}

// Порядок: закреплённая сеть → видимые сохранённые по силе сигнала → остальные (скрытые).
bool connectBest() {
  connectedNet = -1;
  if (netCount == 0) return false;
  int order[MAX_NETS];
  int rssi[MAX_NETS];
  bool used[MAX_NETS] = {false};
  int cnt = 0;
  if (pinnedNet >= 0) {
    order[cnt++] = pinnedNet;
    used[pinnedNet] = true;
  }
  for (int i = 0; i < netCount; i++) rssi[i] = -1000;
  int found = WiFi.scanNetworks();
  for (int k = 0; k < found; k++) {
    for (int i = 0; i < netCount; i++) {
      if (WiFi.SSID(k) == nets[i].ssid && WiFi.RSSI(k) > rssi[i]) rssi[i] = WiFi.RSSI(k);
    }
  }
  WiFi.scanDelete();
  while (true) {
    int best = -1;
    for (int i = 0; i < netCount; i++) {
      if (!used[i] && rssi[i] > -1000 && (best < 0 || rssi[i] > rssi[best])) best = i;
    }
    if (best < 0) break;
    used[best] = true;
    order[cnt++] = best;
  }
  for (int i = 0; i < netCount; i++) if (!used[i]) order[cnt++] = i;
  for (int k = 0; k < cnt; k++) {
    if (tryNet(order[k])) return true;
  }
  return false;
}

// Портал «Sticky-Setup»: новая сеть добавляется к списку, старые не стираются.
bool runPortal() {
  WiFiManager wm;
  wm.setConfigPortalTimeout(300);
  wm.setBreakAfterConfig(true);   // сохраняем, даже если сеть сейчас недоступна (например, рабочая)
  wm.setConnectTimeout(15);
  wm.setTitle("Sticky");
  wm.setAPCallback([](WiFiManager*) { showStatic(SCREEN_SETUP); });
  wm.startConfigPortal("Sticky-Setup");
  int before = netCount;
  importCurrentConfig();
  WiFi.mode(WIFI_STA);
  return netCount != before;
}

void drawMenu(int sel) {
  display.drawBitmap(0, 0, SCREEN_WIFI_MENU, SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  display.setTextColor(TFT_BLACK);
  display.setTextSize(3);
  for (int i = 0; i < netCount; i++) {
    int y = MENU_ROW_Y0 + (i + 1) * MENU_ROW_H;
    String s = nets[i].ssid;
    if (s.length() > 30) s = s.substring(0, 29) + "~";
    display.drawString(s.c_str(), 60, y + 13);
    if (i == pinnedNet) display.drawString("[fix]", 640, y + 13);
  }
  // точка «подключено сейчас»
  int dotRow = (connectedNet < 0) ? -1 : (pinnedNet < 0 ? 0 : connectedNet + 1);
  if (pinnedNet < 0) display.fillCircle(38, MENU_ROW_Y0 + 25, 8, TFT_BLACK);
  if (dotRow > 0) display.fillCircle(38, MENU_ROW_Y0 + dotRow * MENU_ROW_H + 25, 8, TFT_BLACK);
  // рамка выбора: строка 0 — автовыбор, 1..netCount — сети, 6 — добавить
  int row = (sel <= netCount) ? sel : 6;
  int y = MENU_ROW_Y0 + row * MENU_ROW_H;
  display.drawRect(24, y + 2, SCREEN_W - 48, MENU_ROW_H - 4, TFT_BLACK);
  display.drawRect(25, y + 3, SCREEN_W - 50, MENU_ROW_H - 6, TFT_BLACK);
  display.drawRect(26, y + 4, SCREEN_W - 52, MENU_ROW_H - 8, TFT_BLACK);
  display.updateFast();
}

void wifiMenu() {
  int items = netCount + 2;  // автовыбор + сети + добавить
  int sel = (pinnedNet < 0) ? 0 : pinnedNet + 1;
  drawMenu(sel);
  uint32_t lastAct = millis();
  while (millis() - lastAct < MENU_TIMEOUT_MS) {
    BtnEvent e = readButton();
    if (e == EV_NONE) { delay(20); continue; }
    lastAct = millis();
    if (e == EV_UP) { sel = (sel + items - 1) % items; drawMenu(sel); }
    else if (e == EV_DOWN) { sel = (sel + 1) % items; drawMenu(sel); }
    else if (e == EV_LONG_DOWN) break;
    else if (e == EV_AI) {
      showStatic(SCREEN_LOADING);
      if (sel == 0) {
        pinnedNet = -1;
        saveNets();
        online = connectBest();
      } else if (sel <= netCount) {
        pinnedNet = sel - 1;
        saveNets();
        online = tryNet(pinnedNet) || connectBest();
      } else {
        runPortal();
        online = connectBest();
        items = netCount + 2;
      }
      if (online) break;
      drawMenu(sel);
    }
  }
  lastFetchOk = online && fetchAll();
  lastFetch = millis();
  render();
}

// ---------------------------------------------------------------- экраны

bool httpGet(const String& url, uint8_t* buf, size_t expected) {
  WiFiClientSecure client;
  client.setInsecure();  // публичные картинки, без секретов
  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  if (code != 200) {
    Serial.printf("GET %s -> %d\n", url.c_str(), code);
    http.end();
    return false;
  }
  int len = http.getSize();
  if (len >= 0 && (size_t)len != expected) {
    http.end();
    return false;
  }
  WiFiClient* s = http.getStreamPtr();
  size_t got = 0;
  uint32_t t0 = millis();
  while (got < expected && millis() - t0 < 30000) {
    size_t avail = s->available();
    if (avail) got += s->readBytes(buf + got, min(avail, expected - got));
    else if (!http.connected()) break;
    else delay(5);
  }
  http.end();
  return got == expected;
}

bool fetchAll() {
  String bust = "?t=" + String((uint32_t)time(nullptr) / 300);
  bool ok = true;
  if (httpGet(String(BASE_URL) + "digits.bin" + bust, tmpBuf, DIGITS_BYTES)) {
    memcpy(digits, tmpBuf, DIGITS_BYTES);
    haveDigits = true;
  }
  for (int i = 0; i < SCREEN_COUNT; i++) {
    if (httpGet(String(BASE_URL) + SCREENS[i] + ".bin" + bust, tmpBuf, FRAME_BYTES)) {
      memcpy(frames[i], tmpBuf, FRAME_BYTES);
      haveFrame[i] = true;
    } else {
      ok = false;
    }
  }
  return ok;
}

void drawClock(bool partial) {
  if (current != 0 || !haveDigits || !haveFrame[0]) return;
  struct tm t;
  if (!getLocalTime(&t, 50)) return;
  char s[6];
  snprintf(s, sizeof(s), "%02d:%02d", t.tm_hour, t.tm_min);
  for (int i = 0; i < 5; i++) {
    int idx = (s[i] == ':') ? 10 : (s[i] - '0');
    display.drawBitmap(CLOCK_X + i * GLYPH_W, CLOCK_Y, digits + idx * GLYPH_BYTES, GLYPH_W, GLYPH_H, TFT_BLACK, TFT_WHITE);
  }
  lastMinuteShown = t.tm_min;
  if (partial) {
    display.updatePartial(CLOCK_X, CLOCK_Y, GLYPH_W * 5, GLYPH_H);
    partialCount++;
  }
}

void render() {
  if (!haveFrame[current]) {
    showStatic(online ? SCREEN_LOADING : SCREEN_NO_INTERNET);
    return;
  }
  display.drawBitmap(0, 0, frames[current], SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  drawClock(false);
  display.update();
  partialCount = 0;
}

// ---------------------------------------------------------------- старт и цикл

void setup() {
  keepPowerOn();
  Serial.begin(115200);
  pinMode(PIN_BTN_AI, INPUT_PULLUP);
  pinMode(PIN_BTN_UP, INPUT_PULLUP);
  pinMode(PIN_BTN_DOWN, INPUT_PULLUP);
  Serial.println("Sticky firmware v" FW_VERSION);

  for (int i = 0; i < SCREEN_COUNT; i++) frames[i] = (uint8_t*)ps_malloc(FRAME_BYTES);
  digits = (uint8_t*)ps_malloc(DIGITS_BYTES);
  tmpBuf = (uint8_t*)ps_malloc(FRAME_BYTES);

  if (!display.begin()) Serial.println(display.lastResult().message);

  WiFi.mode(WIFI_STA);
  loadNets();
  if (netCount == 0) importCurrentConfig();  // переход с v0.1: берём сеть, сохранённую в ней
  WiFi.persistent(false);

  // Забыть все сети: держать ▲ и ▼ при включении 3 с
  if (buttonDown(PIN_BTN_UP) && buttonDown(PIN_BTN_DOWN)) {
    uint32_t t0 = millis();
    while (buttonDown(PIN_BTN_UP) && buttonDown(PIN_BTN_DOWN) && millis() - t0 < 3000) delay(20);
    if (millis() - t0 >= 3000) {
      netCount = 0;
      pinnedNet = -1;
      saveNets();
      WiFiManager wm;
      wm.resetSettings();
    }
  }

  while (netCount == 0) runPortal();

  showStatic(SCREEN_LOADING);
  online = connectBest();
  WiFi.setSleep(true);
  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  struct tm t;
  if (online) getLocalTime(&t, 10000);

  lastFetchOk = online && fetchAll();
  lastFetch = millis();
  render();
}

void loop() {
  BtnEvent e = readButton();
  if (e == EV_LONG_DOWN) { wifiMenu(); return; }
  if (e == EV_UP || e == EV_DOWN || e == EV_AI) {
    int next = current;
    if (e == EV_UP) next = (current + SCREEN_COUNT - 1) % SCREEN_COUNT;
    else if (e == EV_DOWN) next = (current + 1) % SCREEN_COUNT;
    else next = 0;
    if (next != current) { current = next; render(); }
  }

  uint32_t interval = lastFetchOk ? FETCH_INTERVAL_MS : RETRY_INTERVAL_MS;
  if (millis() - lastFetch >= interval) {
    if (WiFi.status() != WL_CONNECTED || !internetOk()) online = connectBest();
    lastFetchOk = online && fetchAll();
    lastFetch = millis();
    render();
    return;
  }

  struct tm t;
  if (current == 0 && haveFrame[0] && getLocalTime(&t, 10) && t.tm_min != lastMinuteShown) {
    if (partialCount >= FULL_REFRESH_EVERY) render();
    else drawClock(true);
  }
  delay(30);
}
