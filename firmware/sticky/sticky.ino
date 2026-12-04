/*
 * reTerminal Sticky — прошивка Азата, v0.1
 *
 * Что делает:
 *  - подключается к Wi-Fi (первый раз — через точку «Sticky-Setup»)
 *  - каждые 15 минут скачивает готовые экраны с GitHub (main / weather / rates)
 *  - рисует часы поверх главного экрана и обновляет их каждую минуту
 *  - кнопки: ▲ / ▼ — листать экраны, AI/OK — на главный
 *  - при включении держать ▲ и ▼ 3 секунды — сброс Wi-Fi
 *
 * Плата в Arduino: XIAO_ESP32S3, PSRAM: OPI PSRAM. Библиотеки: Seeed_GFX2, WiFiManager (tzapu).
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <Seeed_GFX.h>
#include "screens.h"

#define FW_VERSION "0.1"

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
static const size_t GLYPH_BYTES = (GLYPH_W / 8) * GLYPH_H;     // 432
static const size_t DIGITS_BYTES = GLYPH_BYTES * 11;           // 0-9 и ':'

static const uint32_t FETCH_INTERVAL_MS = 15UL * 60UL * 1000UL;
static const uint32_t RETRY_INTERVAL_MS = 60UL * 1000UL;
static const int FULL_REFRESH_EVERY = 30;  // после стольких частичных — полная перерисовка

static const char* SCREENS[] = {"main", "weather", "rates"};
static const int SCREEN_COUNT = 3;

Seeed_GFX display(Seeed_Product::reTerminal_Sticky);

uint8_t* frames[SCREEN_COUNT] = {nullptr};
bool haveFrame[SCREEN_COUNT] = {false};
uint8_t* digits = nullptr;
bool haveDigits = false;
uint8_t* tmpBuf = nullptr;

int current = 0;
uint32_t lastFetch = 0;
bool lastFetchOk = false;
int lastMinuteShown = -1;
int partialCount = 0;

// --- прототипы (сборка без автогенерации)
void keepPowerOn();
bool buttonDown(int pin);
void showStatic(const uint8_t* bmp);
bool httpGet(const String& url, uint8_t* buf, size_t expected);
bool fetchAll();
void drawClock(bool partial);
void render();
void checkButtons();

void keepPowerOn() {
  pinMode(PIN_POWER_HOLD, OUTPUT);
  pinMode(PIN_POWER_LOCK, OUTPUT);
  digitalWrite(PIN_POWER_HOLD, HIGH);
  digitalWrite(PIN_POWER_LOCK, HIGH);
}

bool buttonDown(int pin) { return digitalRead(pin) == LOW; }

void showStatic(const uint8_t* bmp) {
  display.drawBitmap(0, 0, bmp, SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  display.update();
}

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
    Serial.printf("GET %s: size %d, expected %u\n", url.c_str(), len, (unsigned)expected);
    http.end();
    return false;
  }
  WiFiClient* s = http.getStreamPtr();
  size_t got = 0;
  uint32_t t0 = millis();
  while (got < expected && millis() - t0 < 30000) {
    size_t avail = s->available();
    if (avail) {
      got += s->readBytes(buf + got, min(avail, expected - got));
    } else if (!http.connected()) {
      break;
    } else {
      delay(5);
    }
  }
  http.end();
  return got == expected;
}

bool fetchAll() {
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.reconnect();
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
    if (WiFi.status() != WL_CONNECTED) return false;
  }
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
    showStatic(SCREEN_LOADING);
    return;
  }
  display.drawBitmap(0, 0, frames[current], SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  drawClock(false);
  display.update();
  partialCount = 0;
}

void checkButtons() {
  static uint32_t lastPress = 0;
  if (millis() - lastPress < 300) return;
  int next = current;
  if (buttonDown(PIN_BTN_UP)) next = (current + SCREEN_COUNT - 1) % SCREEN_COUNT;
  else if (buttonDown(PIN_BTN_DOWN)) next = (current + 1) % SCREEN_COUNT;
  else if (buttonDown(PIN_BTN_AI)) next = 0;
  else return;
  lastPress = millis();
  if (next != current) {
    current = next;
    render();
  }
  while (buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN) || buttonDown(PIN_BTN_AI)) delay(10);
}

void setup() {
  keepPowerOn();
  Serial.begin(115200);
  pinMode(PIN_BTN_AI, INPUT_PULLUP);
  pinMode(PIN_BTN_UP, INPUT_PULLUP);
  pinMode(PIN_BTN_DOWN, INPUT_PULLUP);
  Serial.println("Sticky firmware v" FW_VERSION);

  for (int i = 0; i < SCREEN_COUNT; i++) {
    frames[i] = (uint8_t*)ps_malloc(FRAME_BYTES);
  }
  digits = (uint8_t*)ps_malloc(DIGITS_BYTES);
  tmpBuf = (uint8_t*)ps_malloc(FRAME_BYTES);
  if (!frames[SCREEN_COUNT - 1] || !digits || !tmpBuf) {
    Serial.println("PSRAM allocation failed — проверьте Tools > PSRAM: OPI");
  }

  if (!display.begin()) {
    Serial.println(display.lastResult().message);
  }

  // Сброс Wi-Fi: держать ▲ и ▼ при включении
  WiFiManager wm;
  if (buttonDown(PIN_BTN_UP) && buttonDown(PIN_BTN_DOWN)) {
    uint32_t t0 = millis();
    while (buttonDown(PIN_BTN_UP) && buttonDown(PIN_BTN_DOWN) && millis() - t0 < 3000) delay(20);
    if (millis() - t0 >= 3000) {
      Serial.println("Wi-Fi reset");
      wm.resetSettings();
    }
  }

  WiFi.mode(WIFI_STA);
  wm.setConfigPortalTimeout(600);
  wm.setAPCallback([](WiFiManager*) { showStatic(SCREEN_SETUP); });
  wm.setTitle("Sticky");
  if (!wm.autoConnect("Sticky-Setup")) {
    Serial.println("Wi-Fi not configured, restarting");
    delay(1000);
    ESP.restart();
  }
  WiFi.setSleep(true);

  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  struct tm t;
  getLocalTime(&t, 10000);

  showStatic(SCREEN_LOADING);
  lastFetchOk = fetchAll();
  lastFetch = millis();
  render();
}

void loop() {
  checkButtons();

  uint32_t interval = lastFetchOk ? FETCH_INTERVAL_MS : RETRY_INTERVAL_MS;
  if (millis() - lastFetch >= interval) {
    lastFetchOk = fetchAll();
    lastFetch = millis();
    render();
    return;
  }

  struct tm t;
  if (current == 0 && getLocalTime(&t, 10) && t.tm_min != lastMinuteShown) {
    if (partialCount >= FULL_REFRESH_EVERY) render();
    else drawClock(true);
  }
  delay(30);
}
