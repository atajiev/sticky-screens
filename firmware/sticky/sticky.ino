/*
 * reTerminal Sticky — прошивка Азата, v0.5.0
 *
 * Экраны (листаются ▲ / ▼):
 *   Главный (вариант A) · Календарь · Задачи · Курсы · Погода · Таймер
 * Главный, календарь и задачи — с закрытого сервера (Cloudflare), погода и курсы — с GitHub.
 *
 * Кнопки:
 *  ▲ / ▼            — листать экраны
 *  AI/OK            — на главный экран (на экране таймера — старт / пауза)
 *  держать OK       — голосовой ввод: говорить, пока кнопка нажата (до 15 с)
 *  держать ▼ 2 с    — меню сетей Wi-Fi
 *  держать ▲ 2 с    — заново настроить касания
 *  ▲ и ▼ вместе 2 с  — читалка (CrossPoint)
 *  при включении держать ▲ и ▼ 3 с — забыть все сети Wi-Fi
 * Касания:
 *  главный экран — колонка открывает свой экран; задачи — квадратик отмечает «Готово» в Trello;
 *  таймер — кнопки 5 / 15 / 25 мин, старт/пауза, стоп.
 *
 * Голос: PDM-микрофон (CLK GPIO19, DATA GPIO20, питание GPIO38) → WAV 16 кГц → POST /voice
 * на закрытый сервер (Whisper в Cloudflare Workers AI) → в ответ готовый экран с текстом.
 * GPIO19/20 — это ещё и выводы USB самого ESP32-S3, поэтому журнал идёт через UART0 (CH343),
 * а USB-контроллер чипа отключается от выводов при старте. Для платы XIAO_ESP32S3 пункт
 * CDCOnBoot=cdc означает «Disabled» — так и нужно.
 *
 * Плата в Arduino: XIAO_ESP32S3, PSRAM: OPI PSRAM, USB CDC On Boot: Disabled (CDCOnBoot=cdc).
 * Библиотеки: Seeed_GFX2, WiFiManager (tzapu).
 * Ключ устройства хранится в памяти (NVS, раздел «cfg», поле «key»), в коде его нет — поэтому
 * прошивку можно собирать на GitHub и публиковать. Записать ключ: собрать один раз с
 * -DDEVICE_KEY="..." (при старте он сохранится в память) или ввести в портале Sticky-Setup.
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_wifi.h>
#include <esp_ota_ops.h>
#include <time.h>
#include <Seeed_GFX.h>
#include <bb_captouch.h>
#include <ESP_I2S.h>
#include "soc/soc.h"
#include "soc/usb_serial_jtag_reg.h"
#include "screens.h"

#define FW_VERSION "0.5.0"
#ifndef DEVICE_KEY
#define DEVICE_KEY ""   // пусто в сборках GitHub: берётся из памяти устройства
#endif

static const char* PUBLIC_URL = "https://raw.githubusercontent.com/atajiev/sticky-screens/out/";
static const char* TZ_INFO = "<+06>-6";  // Бишкек, UTC+6

static const int PIN_POWER_HOLD = 45;
static const int PIN_POWER_LOCK = 46;
static const int PIN_BTN_AI = 4;
static const int PIN_BTN_UP = 5;
static const int PIN_BTN_DOWN = 6;
static const int PIN_BUZZER = 48;
static const int PIN_TOUCH_SDA = 3, PIN_TOUCH_SCL = 2, PIN_TOUCH_EN = 42, PIN_TOUCH_RST = 41, PIN_TOUCH_INT = 21;
// Общая шина I2C (SHT40, акселерометр, датчик батареи BQ27220) — по документации Seeed
static const int PIN_I2C_SDA = 1, PIN_I2C_SCL = 0;
static const int PIN_CHG_EN = 39;    // EN_BAT_CHGn: LOW — заряд батареи разрешён
static const int PIN_EXT_PWR = 9;    // HIGH — подключён USB
// PDM-микрофон MSM261: такт и данные; питание микрофона включается только на время записи
static const int PIN_MIC_CLK = 19, PIN_MIC_DATA = 20, PIN_MIC_PWR = 38;
static const uint8_t BQ27220_ADDR = 0x55;
static const uint8_t BQ_REG_VOLTAGE = 0x08, BQ_REG_SOC = 0x2C;
// Батарея и статус сети на главном экране: между часами и погодой
static const int BAT_X = 276, BAT_Y = 20, BAT_W = 152, BAT_H = 66;

static const int SCREEN_W = 800, SCREEN_H = 480;
static const size_t FRAME_BYTES = SCREEN_W * SCREEN_H / 8;  // 48000
static const int CLOCK_X = 16, CLOCK_Y = 14, GLYPH_W = 48, GLYPH_H = 72;
static const size_t GLYPH_BYTES = (GLYPH_W / 8) * GLYPH_H;
static const size_t DIGITS_BYTES = GLYPH_BYTES * 11;

static const uint32_t FETCH_INTERVAL_MS = 15UL * 60UL * 1000UL;
static const uint32_t RETRY_INTERVAL_MS = 60UL * 1000UL;      // первая повторная попытка без сети,
static const uint32_t RETRY_MAX_MS = 15UL * 60UL * 1000UL;     // дальше пауза удваивается до 15 мин
static const uint32_t BAT_READ_MS = 60UL * 1000UL;
static const uint32_t LONG_PRESS_MS = 2000;
static const uint32_t VOICE_HOLD_MS = 450;       // OK дольше — начинается запись
static const uint32_t VOICE_RATE = 16000;
static const uint32_t VOICE_MAX_MS = 15000;
static const uint32_t VOICE_MIN_MS = 600;        // короче — считаем случайным нажатием
static const uint32_t VOICE_SKIP_MS = 120;       // первые мс после включения микрофона — щелчок, выбрасываем
static const size_t WAV_HDR = 44;
static const uint32_t MENU_TIMEOUT_MS = 90UL * 1000UL;
static const int FULL_REFRESH_EVERY = 30;

// Экраны: первые REMOTE_COUNT скачиваются, последний (таймер) рисуется на устройстве.
enum ScreenId { S_MAIN = 0, S_CALENDAR, S_TASKS, S_RATES, S_WEATHER, S_TIMER, S_COUNT };
static const char* SCREEN_NAMES[] = {"main", "calendar", "tasks", "rates", "weather", "timer"};
static const int REMOTE_COUNT = 5;

static const int MAX_NETS = 5;
static const int MAX_ROWS = 8;

Seeed_GFX display(Seeed_Product::reTerminal_Sticky);
Preferences prefs;
BBCapTouch bbtouch;

struct Net { String ssid; String pass; };
Net nets[MAX_NETS];
int netCount = 0;
int pinnedNet = -1;   // -1 = автовыбор
int connectedNet = -1;
volatile int lastDiscReason = 0;

uint8_t* frames[REMOTE_COUNT] = {nullptr};
bool haveFrame[REMOTE_COUNT] = {false};
uint8_t* digits = nullptr;
bool haveDigits = false;
uint8_t* tmpBuf = nullptr;
String apiBase = "";

struct Row { String id; int y; int h; bool done; };
Row rows[MAX_ROWS];
int rowCount = 0;

int current = S_MAIN;
String deviceKey;          // ключ закрытого сервера, из памяти устройства
volatile uint32_t lastFetch = 0;
volatile bool lastFetchOk = false;
volatile bool online = false;
int lastMinuteShown = -1;
int partialCount = 0;

// Сеть работает в отдельной задаче, чтобы кнопки отвечали, пока идёт подключение и загрузка.
SemaphoreHandle_t dataMux = nullptr;   // кадры, цифры, строки задач (рекурсивный)
#define LOCK() xSemaphoreTakeRecursive(dataMux, portMAX_DELAY)
#define UNLOCK() xSemaphoreGiveRecursive(dataMux)
SemaphoreHandle_t netMux = nullptr;    // Wi-Fi: фоновая загрузка или портал/меню
enum NetCmd { NC_NONE = 0, NC_REFRESH, NC_RECONNECT };
volatile int netCmd = NC_NONE;
volatile bool netBusy = false;
volatile bool newData = false;
volatile bool wantPortal = false;      // при старте ни одна сеть не подключилась
volatile uint32_t retryMs = 60000;

// Батарея
int batPct = -1;          // -1 — датчик не ответил
int batMv = 0;
bool batUsb = false;
uint32_t lastBatRead = 0;
int shownPct = -2;
bool shownUsb = false;
int shownNet = -1;        // 0 — норм, 1 — нет сети, 2 — обновляю

// Касания
bool touchOk = false;
uint8_t touchAddr = 0x5D;
bool touchSwap = false;
float tax = 1, tbx = 0, tay = 1, tby = 0;
bool touchWasDown = false;

// Таймер
bool timerRunning = false, timerFinished = false;
int32_t timerTotal = 1500, timerLeft = 1500;  // секунды
uint32_t timerEndMs = 0;
int timerShown = -1;

// EV_HOLD_AI приходит, пока OK ещё нажата (запись идёт, пока её держат)
enum BtnEvent { EV_NONE, EV_UP, EV_DOWN, EV_AI, EV_LONG_DOWN, EV_LONG_UP, EV_HOLD_AI, EV_COMBO };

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
bool runPortal(bool cancellable);
void drawMenu(int sel, bool full);
void wifiMenu();
bool httpGetBuf(const String& url, uint8_t* buf, size_t expected, bool withKey);
bool httpGetStr(const String& url, String& out, bool withKey);
bool httpPost(const String& url);
bool fetchAll();
void parseRows(const String& js);
void drawClock(bool partial);
void render();
bool touchBegin();
bool touchRaw(uint16_t& x, uint16_t& y);
bool touchCalibrate();
bool touchTap(int& sx, int& sy);
void handleTap(int x, int y);
void beep(int times);
void openReader();
int32_t timerRemaining();
void drawTimer(bool partial);
void drawTimerLocked(bool partial);
void timerTick();
void readBattery();
void drawStatus();
bool statusChanged();
void netTask(void*);
void voiceInput();

void keepPowerOn() {
  pinMode(PIN_POWER_HOLD, OUTPUT);
  pinMode(PIN_POWER_LOCK, OUTPUT);
  digitalWrite(PIN_POWER_HOLD, HIGH);
  digitalWrite(PIN_POWER_LOCK, HIGH);
  pinMode(PIN_CHG_EN, OUTPUT);
  digitalWrite(PIN_CHG_EN, LOW);       // разрешаем заряд, как в примере Seeed
  pinMode(PIN_EXT_PWR, INPUT);
}

// ---------------------------------------------------------------- батарея (BQ27220)

static bool bqRead(uint8_t reg, uint16_t& v) {
  Wire1.beginTransmission(BQ27220_ADDR);
  Wire1.write(reg);
  if (Wire1.endTransmission(false) != 0) return false;
  if (Wire1.requestFrom((uint8_t)BQ27220_ADDR, (size_t)2, true) != 2) return false;
  uint8_t lo = Wire1.read();
  uint8_t hi = Wire1.read();
  v = (uint16_t)lo | ((uint16_t)hi << 8);
  return true;
}

void readBattery() {
  uint16_t soc = 0, mv = 0;
  batUsb = digitalRead(PIN_EXT_PWR) == HIGH;
  if (bqRead(BQ_REG_SOC, soc) && soc <= 100 && bqRead(BQ_REG_VOLTAGE, mv)) {
    batPct = soc;
    batMv = mv;
  } else {
    batPct = -1;
  }
  lastBatRead = millis();
  Serial.printf("battery %d%% %d mV usb=%d\n", batPct, batMv, batUsb);
}

// 0 — всё в порядке, 1 — нет сети, 2 — подключаюсь (только пока сети нет)
static int netState() {
  if (online) return 0;
  return netBusy ? 2 : 1;
}

bool statusChanged() {
  return batPct != shownPct || batUsb != shownUsb || netState() != shownNet;
}

// Значок батареи, процент, молния при зарядке; под ним — «нет сети» / «обновляю…».
void drawStatus() {
  display.fillRect(BAT_X, BAT_Y, BAT_W, BAT_H, TFT_WHITE);
  int x = BAT_X + 4, y = BAT_Y + 4;
  display.drawRect(x, y, 44, 22, TFT_BLACK);
  display.drawRect(x + 1, y + 1, 42, 20, TFT_BLACK);
  display.fillRect(x + 44, y + 7, 4, 8, TFT_BLACK);
  if (batPct > 0) display.fillRect(x + 3, y + 3, max(1, 38 * batPct / 100), 16, TFT_BLACK);
  String s = batPct >= 0 ? String(batPct) + "%" : String("--");
  display.setTextColor(TFT_BLACK, TFT_WHITE);
  display.setTextSize(3);
  display.drawString(s, x + 56, y);
  if (batUsb) {  // молния справа от процентов
    int bx = x + 56 + (int)s.length() * 18 + 6;
    display.fillTriangle(bx + 8, y, bx, y + 13, bx + 7, y + 13, TFT_BLACK);
    display.fillTriangle(bx + 6, y + 9, bx + 13, y + 9, bx + 4, y + 22, TFT_BLACK);
  }
  int st = netState();
  if (st == 1) display.drawBitmap(x, y + 32, LABEL_OFFLINE, LABEL_SMALL_W, LABEL_SMALL_H, TFT_BLACK, TFT_WHITE);
  if (st == 2) display.drawBitmap(x, y + 32, LABEL_UPDATING, LABEL_SMALL_W, LABEL_SMALL_H, TFT_BLACK, TFT_WHITE);
  shownPct = batPct;
  shownUsb = batUsb;
  shownNet = st;
}

bool buttonDown(int pin) { return digitalRead(pin) == LOW; }

// Короткое нажатие — по отпусканию; долгое — сразу через 2 с.
// OK: удержание дольше VOICE_HOLD_MS сразу даёт EV_HOLD_AI, не дожидаясь отпускания.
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
    // ▲ и ▼ нажаты вместе (не обязательно одновременно) — комбинация
    if (buttonDown(PIN_BTN_UP) && buttonDown(PIN_BTN_DOWN)) {
      uint32_t c0 = millis();
      while (buttonDown(PIN_BTN_UP) && buttonDown(PIN_BTN_DOWN)) {
        if (millis() - c0 >= LONG_PRESS_MS) {
          beep(1);
          while (buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) delay(10);
          return EV_COMBO;
        }
        delay(10);
      }
      while (buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) delay(10);
      return EV_NONE;
    }
    if (pin == PIN_BTN_AI && millis() - t0 >= VOICE_HOLD_MS) return EV_HOLD_AI;
    if (millis() - t0 >= LONG_PRESS_MS) {
      while (buttonDown(pin)) delay(10);
      if (pin == PIN_BTN_DOWN) return EV_LONG_DOWN;
      return EV_LONG_UP;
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

// Интернет есть, если отвечает хоть одна из проверок (некоторые сети режут отдельные адреса).
bool internetOk() {
  {
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(6000);
    if (http.begin(client, "http://connectivitycheck.gstatic.com/generate_204")) {
      int code = http.GET();
      http.end();
      Serial.printf("check gstatic -> %d\n", code);
      if (code == 204) return true;
    }
  }
  String tmp;
  bool ok = httpGetStr(String(PUBLIC_URL) + "manifest.json", tmp, false);
  Serial.printf("check github -> %d\n", ok);
  return ok;
}

bool tryNet(int i) {
  if (i < 0 || i >= netCount) return false;
  Serial.printf("Wi-Fi: пробую %s\n", nets[i].ssid.c_str());
  if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == nets[i].ssid && internetOk()) {
    connectedNet = i;
    return true;
  }
  WiFi.disconnect(true, false);
  for (int k = 0; k < 20 && WiFi.status() == WL_CONNECTED; k++) delay(100);
  delay(300);
  WiFi.mode(WIFI_STA);
  WiFi.setMinSecurity(WIFI_AUTH_WEP);          // старые роутеры с WPA/TKIP
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.begin(nets[i].ssid.c_str(), nets[i].pass.c_str());
  uint8_t res = WiFi.waitForConnectResult(15000);
  Serial.printf("Wi-Fi: result=%d reason=%d\n", res, lastDiscReason);
  Serial.printf("Wi-Fi: status=%d ip=%s pass_len=%d\n", (int)WiFi.status(), WiFi.localIP().toString().c_str(), nets[i].pass.length());
  if (WiFi.status() != WL_CONNECTED) return false;
  // время нужно для HTTPS-проверок
  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  if (internetOk()) {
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
  // Подключились, но проверки интернета не прошли — всё равно пробуем работать.
  if (WiFi.status() == WL_CONNECTED) {
    for (int i = 0; i < netCount; i++) if (WiFi.SSID() == nets[i].ssid) connectedNet = i;
    return true;
  }
  return false;
}

// Портал «Sticky-Setup»: новая сеть добавляется к списку, старые не стираются.
// Любая кнопка закрывает портал (раньше он держал устройство до 5 минут без реакции на кнопки).
// Вызывать только из основного цикла и под netMux.
bool runPortal(bool cancellable) {
  WiFiManager wm;
  wm.setConfigPortalBlocking(false);
  wm.setConfigPortalTimeout(300);
  wm.setBreakAfterConfig(true);   // сохраняем, даже если сеть сейчас недоступна (например, рабочая)
  wm.setConnectTimeout(15);
  wm.setTitle("Sticky");
  // Поле для ключа: пустое — оставить как есть. Текущий ключ в портал не выводим (сеть портала открытая).
  WiFiManagerParameter keyParam("key", "Ключ устройства (оставьте пустым, если не просили)", "", 40);
  wm.addParameter(&keyParam);
  bool saved = false;
  wm.setSaveConfigCallback([&saved]() { saved = true; });
  wm.setSaveParamsCallback([&saved]() { saved = true; });
  showStatic(SCREEN_SETUP);
  wm.startConfigPortal("Sticky-Setup");
  int before = netCount;
  uint32_t t0 = millis();
  while (millis() - t0 < 300000UL) {
    if (wm.process() || saved) break;
    if (!wm.getConfigPortalActive()) break;
    if (cancellable && (buttonDown(PIN_BTN_AI) || buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN))) {
      while (buttonDown(PIN_BTN_AI) || buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) delay(10);
      Serial.println("portal: закрыт кнопкой");
      break;
    }
    delay(20);
  }
  wm.stopConfigPortal();
  String k = String(keyParam.getValue());
  k.trim();
  if (k.length() == 32) {
    deviceKey = k;
    prefs.begin("cfg", false);
    prefs.putString("key", deviceKey);
    prefs.end();
    Serial.println("portal: ключ устройства сохранён");
  }
  importCurrentConfig();
  WiFi.mode(WIFI_STA);
  return netCount != before;
}

void drawMenu(int sel, bool full) {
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
  if (full) display.update();
  else display.updatePartial(0, 66, SCREEN_W, SCREEN_H - 66 - 44);
}

void wifiMenu() {
  int items = netCount + 2;  // автовыбор + сети + добавить
  int sel = (pinnedNet < 0) ? 0 : pinnedNet + 1;
  drawMenu(sel, true);
  uint32_t lastAct = millis();
  while (millis() - lastAct < MENU_TIMEOUT_MS) {
    BtnEvent e = readButton();
    if (e == EV_NONE) { delay(20); continue; }
    lastAct = millis();
    if (e == EV_UP) { sel = (sel + items - 1) % items; drawMenu(sel, false); }
    else if (e == EV_DOWN) { sel = (sel + 1) % items; drawMenu(sel, false); }
    else if (e == EV_LONG_DOWN) break;
    else if (e == EV_AI) {
      if (sel == 0) {
        pinnedNet = -1;
        saveNets();
      } else if (sel <= netCount) {
        pinnedNet = sel - 1;
        saveNets();
      } else {
        // портал нельзя открыть, пока фоновая задача занимает Wi-Fi — ждём её
        showStatic(SCREEN_LOADING);
        if (xSemaphoreTake(netMux, pdMS_TO_TICKS(120000)) != pdTRUE) { beep(3); drawMenu(sel, true); continue; }
        runPortal(true);
        xSemaphoreGive(netMux);
      }
      netCmd = NC_RECONNECT;   // подключение и загрузка — в фоне, кнопки при этом работают
      break;
    }
  }
  render();
}



// ---------------------------------------------------------------- сеть: загрузка экранов

bool httpGetBuf(const String& url, uint8_t* buf, size_t expected, bool withKey) {
  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(12);   // по умолчанию 120 с — на плохой сети это «зависание»
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, url)) return false;
  if (withKey) http.addHeader("x-key", deviceKey);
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

bool httpGetStr(const String& url, String& out, bool withKey) {
  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(12);   // по умолчанию 120 с — на плохой сети это «зависание»
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;
  if (withKey) http.addHeader("x-key", deviceKey);
  int code = http.GET();
  if (code == 200) out = http.getString();
  http.end();
  return code == 200;
}

bool httpPost(const String& url) {
  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(12);   // по умолчанию 120 с — на плохой сети это «зависание»
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;
  http.addHeader("x-key", deviceKey);
  int code = http.POST("");
  http.end();
  return code == 200;
}

// {"rows": [{"id": "…", "y": 72, "h": 44}, …]}
void parseRows(const String& js) {
  rowCount = 0;
  int pos = 0;
  while (rowCount < MAX_ROWS) {
    int i = js.indexOf("\"id\"", pos);
    if (i < 0) break;
    int q1 = js.indexOf('"', js.indexOf(':', i) + 1);
    int q2 = js.indexOf('"', q1 + 1);
    int yi = js.indexOf("\"y\"", q2);
    int hi = js.indexOf("\"h\"", q2);
    if (q1 < 0 || q2 < 0 || yi < 0 || hi < 0) break;
    rows[rowCount].id = js.substring(q1 + 1, q2);
    rows[rowCount].y = js.substring(js.indexOf(':', yi) + 1).toInt();
    rows[rowCount].h = js.substring(js.indexOf(':', hi) + 1).toInt();
    rows[rowCount].done = false;
    rowCount++;
    pos = hi + 3;
  }
}

bool fetchAll() {
  String bust = "?t=" + String((uint32_t)time(nullptr) / 300);
  // Адрес закрытого сервера публикуется в config.json
  String cfg;
  if (httpGetStr(String(PUBLIC_URL) + "config.json" + bust, cfg, false)) {
    int i = cfg.indexOf("\"api\"");
    if (i >= 0) {
      int q1 = cfg.indexOf('"', cfg.indexOf(':', i) + 1);
      int q2 = cfg.indexOf('"', q1 + 1);
      String a = cfg.substring(q1 + 1, q2);
      if (a.startsWith("https://") && a != apiBase) {
        LOCK();
        apiBase = a;
        UNLOCK();
        prefs.begin("cfg", false);
        prefs.putString("api", apiBase);
        prefs.end();
      }
    }
  }
  bool api = apiBase.length() > 0 && deviceKey.length() > 0;
  bool ok = true;

  if ((api && httpGetBuf(apiBase + "/s/digits.bin", tmpBuf, DIGITS_BYTES, true)) ||
      httpGetBuf(String(PUBLIC_URL) + "digits.bin" + bust, tmpBuf, DIGITS_BYTES, false)) {
    LOCK();
    memcpy(digits, tmpBuf, DIGITS_BYTES);
    haveDigits = true;
    UNLOCK();
  }
  for (int i = 0; i < REMOTE_COUNT; i++) {
    bool got = api && httpGetBuf(apiBase + "/s/" + SCREEN_NAMES[i] + ".bin", tmpBuf, FRAME_BYTES, true);
    if (!got && (i == S_MAIN || i == S_RATES || i == S_WEATHER)) {
      got = httpGetBuf(String(PUBLIC_URL) + SCREEN_NAMES[i] + ".bin" + bust, tmpBuf, FRAME_BYTES, false);
    }
    if (got) {
      LOCK();
      memcpy(frames[i], tmpBuf, FRAME_BYTES);
      haveFrame[i] = true;
      UNLOCK();
    } else {
      ok = false;
    }
  }
  String rj;
  if (api && httpGetStr(apiBase + "/s/tasks.json", rj, true)) {
    LOCK();
    parseRows(rj);
    UNLOCK();
  }
  return ok;
}

void drawClock(bool partial) {
  if (current != S_MAIN || !haveDigits || !haveFrame[S_MAIN]) return;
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

void drawRowDone(int i) {
  int y = rows[i].y;
  // галочка в квадратике и зачёркивание
  display.fillRect(27, y + 12, 21, 21, TFT_WHITE);
  display.drawWideLine(30, y + 22, 36, y + 29, 3, TFT_BLACK, TFT_WHITE);
  display.drawWideLine(36, y + 29, 46, y + 14, 3, TFT_BLACK, TFT_WHITE);
  display.fillRect(62, y + 21, 500, 3, TFT_BLACK);
}

void render() {
  if (current == S_TIMER) {
    drawTimer(false);
    return;
  }
  LOCK();
  if (!haveFrame[current]) {
    // данных ещё нет: пока идёт загрузка — «Загружаю», если сети нет — «Нет интернета»
    showStatic((netBusy || online) ? SCREEN_LOADING : SCREEN_NO_INTERNET);
    UNLOCK();
    return;
  }
  display.drawBitmap(0, 0, frames[current], SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  if (current == S_TASKS) {
    for (int i = 0; i < rowCount; i++) if (rows[i].done) drawRowDone(i);
  }
  if (current == S_MAIN) drawStatus();
  drawClock(false);
  display.update();
  UNLOCK();
  partialCount = 0;
}

// ---------------------------------------------------------------- касания (GT911)

bool touchBegin() {
  pinMode(PIN_TOUCH_EN, OUTPUT);
  digitalWrite(PIN_TOUCH_EN, HIGH);
  delay(250);
  int r = bbtouch.init(PIN_TOUCH_SDA, PIN_TOUCH_SCL, PIN_TOUCH_RST, PIN_TOUCH_INT, 400000, &Wire);
  Serial.printf("touch init %d, type %d\n", r, bbtouch.sensorType());
  return r == CT_SUCCESS;
}

bool touchRaw(uint16_t& x, uint16_t& y) {
  TOUCHINFO ti;
  if (bbtouch.getSamples(&ti) && ti.count > 0) {
    x = ti.x[0];
    y = ti.y[0];
    return true;
  }
  return false;
}

static bool waitTouch(uint16_t& x, uint16_t& y, uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    if (buttonDown(PIN_BTN_AI) || buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) return false;  // пропустить
    if (touchRaw(x, y)) {
      uint32_t t1 = millis();  // ждём, пока палец уберут
      uint16_t a, b;
      while (millis() - t1 < 3000) {
        if (!touchRaw(a, b)) { delay(40); if (!touchRaw(a, b)) break; }
        delay(20);
      }
      return true;
    }
    delay(15);
  }
  return false;
}

// Два касания по кружкам — по ним вычисляем поворот и масштаб сенсора.
bool touchCalibrate() {
  const int sx[2] = {100, 700}, sy[2] = {110, 400};
  uint16_t rx[2], ry[2];
  for (int k = 0; k < 2; k++) {
    display.drawBitmap(0, 0, SCREEN_TOUCH_CAL, SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
    display.fillCircle(sx[k], sy[k], 22, TFT_BLACK);
    display.fillCircle(sx[k], sy[k], 8, TFT_WHITE);
    display.setTextColor(TFT_BLACK);
    display.setTextSize(2);
    display.drawString(String("touch type ") + bbtouch.sensorType() + "  step " + (k + 1) + "/2   any button = skip", 150, 440);
    display.update();
    if (!waitTouch(rx[k], ry[k], 60000)) return false;
  }
  float dxr = fabs((float)rx[1] - rx[0]), dyr = fabs((float)ry[1] - ry[0]);
  bool swap = (dxr / max(1.0f, dyr)) < 1.0f;  // экран: dx=600, dy=290
  float u0 = swap ? ry[0] : rx[0], u1 = swap ? ry[1] : rx[1];
  float v0 = swap ? rx[0] : ry[0], v1 = swap ? rx[1] : ry[1];
  if (fabs(u1 - u0) < 20 || fabs(v1 - v0) < 20) return false;
  tax = (sx[1] - sx[0]) / (u1 - u0);
  tbx = sx[0] - tax * u0;
  tay = (sy[1] - sy[0]) / (v1 - v0);
  tby = sy[0] - tay * v0;
  touchSwap = swap;
  if (fabs(tax) < 0.1f || fabs(tax) > 10 || fabs(tay) < 0.1f || fabs(tay) > 10) return false;
  prefs.begin("touch", false);
  prefs.putBool("ok", true);
  prefs.putBool("swap", touchSwap);
  prefs.putFloat("ax", tax); prefs.putFloat("bx", tbx);
  prefs.putFloat("ay", tay); prefs.putFloat("by", tby);
  prefs.end();
  return true;
}

// Возвращает true один раз на каждое новое касание.
bool touchTap(int& sx, int& sy) {
  if (!touchOk) return false;
  uint16_t x, y;
  bool down = touchRaw(x, y);
  if (down && !touchWasDown) {
    touchWasDown = true;
    float u = touchSwap ? y : x, v = touchSwap ? x : y;
    sx = constrain((int)(tax * u + tbx), 0, SCREEN_W - 1);
    sy = constrain((int)(tay * v + tby), 0, SCREEN_H - 1);
    return true;
  }
  if (!down) {
    static uint32_t upSince = 0;
    if (touchWasDown) {
      if (!upSince) upSince = millis();
      if (millis() - upSince > 120) { touchWasDown = false; upSince = 0; }
    }
  }
  return false;
}

void handleTap(int x, int y) {
  Serial.printf("tap %d,%d on %s\n", x, y, SCREEN_NAMES[current]);
  if (current == S_MAIN) {
    int next = current;
    if (y < 118 && x > 440) next = S_WEATHER;
    else if (y >= 125 && y < SCREEN_H - 45) {
      if (x < 264) next = S_CALENDAR;
      else if (x < 520) next = S_TASKS;
      else next = S_RATES;
    }
    if (next != current) { current = next; render(); }
    return;
  }
  if (current == S_TASKS) {
    if (x > 130) return;  // отмечаем только по квадратику
    for (int i = 0; i < rowCount; i++) {
      if (y >= rows[i].y && y < rows[i].y + rows[i].h && !rows[i].done) {
        LOCK();
        String id = rows[i].id, base = apiBase;
        UNLOCK();
        if (base.length() && httpPost(base + "/trello/done/" + id)) {
          LOCK();
          if (i < rowCount && rows[i].id == id) {   // список могли обновить, пока шёл запрос
            rows[i].done = true;
            drawRowDone(i);
            display.updatePartial(16, rows[i].y, 600, rows[i].h);
          }
          UNLOCK();
          beep(1);
        } else {
          beep(3);
        }
        return;
      }
    }
    return;
  }
  if (current == S_TIMER) {
    for (int i = 0; i < TIMER_BTN_COUNT; i++) {
      const int16_t* r = TIMER_BTNS[i];
      if (x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3]) {
        int32_t v = TIMER_BTN_SECS[i];
        if (v > 0) {
          timerTotal = timerLeft = v;
          timerRunning = true;
          timerFinished = false;
          timerEndMs = millis() + (uint32_t)v * 1000UL;
        } else if (v == -1) {
          if (timerRunning) { timerLeft = timerRemaining(); timerRunning = false; }
          else if (timerLeft > 0) { timerRunning = true; timerFinished = false; timerEndMs = millis() + (uint32_t)timerLeft * 1000UL; }
        } else {
          timerRunning = false;
          timerFinished = false;
          timerLeft = timerTotal;
        }
        timerShown = -1;
        drawTimer(true);
        return;
      }
    }
  }
}

// ---------------------------------------------------------------- читалка (CrossPoint во втором слоте)

void openReader() {
  const esp_partition_t* other = esp_ota_get_next_update_partition(nullptr);
  if (!other) return;
  esp_app_desc_t desc;
  if (esp_ota_get_partition_description(other, &desc) != ESP_OK) {  // читалка не установлена
    beep(3);
    return;
  }
  showStatic(SCREEN_READER);
  if (esp_ota_set_boot_partition(other) == ESP_OK) {
    delay(300);
    ESP.restart();
  }
}

// ---------------------------------------------------------------- таймер

void beep(int times) {
  for (int i = 0; i < times; i++) {
    tone(PIN_BUZZER, 2200, 180);
    delay(260);
  }
  noTone(PIN_BUZZER);
}

int32_t timerRemaining() {
  if (!timerRunning) return timerLeft;
  int32_t ms = (int32_t)(timerEndMs - millis());
  return ms > 0 ? (ms + 999) / 1000 : 0;
}

static void drawGlyph2x(int x, int y, int idx) {
  const uint8_t* g = digits + idx * GLYPH_BYTES;
  for (int j = 0; j < GLYPH_H; j++) {
    for (int i = 0; i < GLYPH_W; i++) {
      bool on = g[j * (GLYPH_W / 8) + i / 8] & (0x80 >> (i & 7));
      display.fillRect(x + i * 2, y + j * 2, 2, 2, on ? TFT_BLACK : TFT_WHITE);
    }
  }
}

void drawTimer(bool partial) {
  LOCK();
  drawTimerLocked(partial);
  UNLOCK();
}

void drawTimerLocked(bool partial) {
  int32_t left = timerRemaining();
  if (!partial) display.drawBitmap(0, 0, SCREEN_TIMER, SCREEN_W, SCREEN_H, TFT_BLACK, TFT_WHITE);
  const int top = 84, areaX = 100, areaW = 600;
  display.fillRect(areaX, top, areaW, 250, TFT_WHITE);
  if (haveDigits) {
    if (left > 60) {
      int m = (left + 59) / 60;
      int gx = 400 - (m >= 10 ? 96 : 48) - 50;
      if (m >= 10) { drawGlyph2x(gx, top, m / 10); gx += 96; }
      drawGlyph2x(gx, top, m % 10);
      display.drawBitmap(gx + 104, top + 88, LABEL_MIN, LABEL_MIN_W, LABEL_MIN_H, TFT_BLACK, TFT_WHITE);
    } else {
      int gx = 400 - 144;
      drawGlyph2x(gx, top, 0);
      drawGlyph2x(gx + 96, top, 10);
      drawGlyph2x(gx + 192, top, left / 10);
      drawGlyph2x(gx + 288, top, left % 10);
    }
  }
  // полоска прогресса
  int bw = 560, bx = 120, by = 300;
  display.drawRect(bx, by, bw, 22, TFT_BLACK);
  display.drawRect(bx + 1, by + 1, bw - 2, 20, TFT_BLACK);
  int fill = timerTotal > 0 ? (int)((long)(bw - 6) * (timerTotal - left) / timerTotal) : 0;
  display.fillRect(bx + 3, by + 3, fill, 16, TFT_BLACK);
  timerShown = (left > 60) ? (left + 59) / 60 + 1000 : left;
  if (partial) {
    display.updatePartial(areaX, top, areaW, 250);
    partialCount++;
  } else {
    display.update();
    partialCount = 0;
  }
}

void timerTick() {
  if (!timerRunning) return;
  int32_t left = timerRemaining();
  if (left <= 0) {
    timerRunning = false;
    timerFinished = true;
    timerLeft = 0;
    if (current != S_TIMER) current = S_TIMER;
    timerShown = -1;
    drawTimer(false);
    beep(4);
    timerLeft = timerTotal;  // следующий старт — с того же времени
    return;
  }
  if (current == S_TIMER) {
    int shown = (left > 60) ? (left + 59) / 60 + 1000 : left;
    if (shown != timerShown) {
      if (partialCount >= FULL_REFRESH_EVERY) drawTimer(false);
      else drawTimer(true);
    }
  }
}

// ---------------------------------------------------------------- голосовой ввод

I2SClass micI2S;
uint8_t* voiceBuf = nullptr;                    // WAV: заголовок + PCM 16 бит моно
static const size_t VOICE_PCM_MAX = VOICE_RATE * 2 * VOICE_MAX_MS / 1000;
volatile size_t voiceLen = 0;                   // байт PCM записано
volatile bool voiceStop = false;
volatile bool voiceDone = false;

// Запись идёт в отдельной задаче: основной цикл в это время обновляет экран (это ~1–2 с).
void voiceTask(void*) {
  uint8_t tmp[1024];
  size_t skip = VOICE_RATE * 2 * VOICE_SKIP_MS / 1000;
  while (!voiceStop && voiceLen < VOICE_PCM_MAX) {
    size_t n = micI2S.readBytes((char*)tmp, sizeof(tmp));
    if (n == 0) { vTaskDelay(1); continue; }
    if (skip) { size_t k = min(skip, n); skip -= k; if (k == n) continue; memmove(tmp, tmp + k, n - k); n -= k; }
    n = min(n, VOICE_PCM_MAX - voiceLen);
    memcpy(voiceBuf + WAV_HDR + voiceLen, tmp, n);
    voiceLen += n;
  }
  voiceDone = true;
  vTaskDelete(nullptr);
}

static void put32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(uint8_t* p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

void writeWavHeader(size_t pcm) {
  uint8_t* h = voiceBuf;
  memcpy(h, "RIFF", 4); put32(h + 4, 36 + pcm); memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16); put16(h + 20, 1); put16(h + 22, 1);
  put32(h + 24, VOICE_RATE); put32(h + 28, VOICE_RATE * 2); put16(h + 32, 2); put16(h + 34, 16);
  memcpy(h + 36, "data", 4); put32(h + 40, pcm);
}

// Микрофон тихий: убираем постоянную составляющую и поднимаем громкость до ~90% (не больше ×24).
void normalizeVoice(size_t pcm) {
  int16_t* s = (int16_t*)(voiceBuf + WAV_HDR);
  size_t n = pcm / 2;
  if (!n) return;
  int64_t sum = 0;
  for (size_t i = 0; i < n; i++) sum += s[i];
  int32_t dc = sum / (int64_t)n;
  int32_t peak = 1;
  for (size_t i = 0; i < n; i++) peak = max(peak, (int32_t)abs((int32_t)s[i] - dc));
  float g = min(24.0f, 29500.0f / peak);
  for (size_t i = 0; i < n; i++) {
    int32_t v = (int32_t)(((int32_t)s[i] - dc) * g);
    s[i] = (int16_t)constrain(v, -32767, 32767);
  }
  Serial.printf("voice: %u мс, dc=%d peak=%d gain=%.1f\n", (unsigned)(n * 1000 / VOICE_RATE), (int)dc, (int)peak, g);
}

// Ждать любую кнопку (или тайм-аут), затем вернуть обычный экран.
void waitAnyButton(uint32_t ms) {
  while (buttonDown(PIN_BTN_AI) || buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) delay(10);
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    if (buttonDown(PIN_BTN_AI) || buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) {
      delay(30);
      while (buttonDown(PIN_BTN_UP) || buttonDown(PIN_BTN_DOWN)) delay(10);
      // OK можно не отпускать: если её держат — loop() сразу начнёт новую запись
      break;
    }
    delay(20);
  }
}

bool voiceSend(size_t wavLen) {
  String base;
  LOCK(); base = apiBase; UNLOCK();
  if (!base.length() || !deviceKey.length()) { Serial.println("voice: нет адреса сервера или ключа"); return false; }
  if (xSemaphoreTake(netMux, pdMS_TO_TICKS(45000)) != pdTRUE) { Serial.println("voice: сеть занята"); return false; }
  netBusy = true;
  bool ok = false;
  if (WiFi.status() != WL_CONNECTED) online = connectBest();
  if (WiFi.status() == WL_CONNECTED) {
    WiFiClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(12);
    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(30000);
    if (http.begin(client, base + "/voice")) {
      http.addHeader("x-key", deviceKey);
      http.addHeader("Content-Type", "audio/wav");
      uint32_t t0 = millis();
      int code = http.POST(voiceBuf, wavLen);
      Serial.printf("voice: POST %u байт -> %d за %lu мс\n", (unsigned)wavLen, code, (unsigned long)(millis() - t0));
      if (code == 200) {
        WiFiClient* st = http.getStreamPtr();
        size_t got = 0;
        uint32_t t1 = millis();
        while (got < FRAME_BYTES && millis() - t1 < 20000) {
          size_t avail = st->available();
          if (avail) got += st->readBytes(voiceBuf + got, min(avail, FRAME_BYTES - got));  // запись больше не нужна
          else if (!http.connected()) break;
          else delay(5);
        }
        ok = got == FRAME_BYTES;
      }
      http.end();
    }
  }
  netBusy = false;
  xSemaphoreGive(netMux);
  return ok;
}

void voiceInput() {
  if (!voiceBuf) voiceBuf = (uint8_t*)ps_malloc(WAV_HDR + VOICE_PCM_MAX);
  if (!voiceBuf) { beep(3); return; }

  tone(PIN_BUZZER, 2600, 50);   // короткий сигнал «пишу» — до включения микрофона, чтобы не попал в запись
  delay(70);
  noTone(PIN_BUZZER);
  digitalWrite(PIN_MIC_PWR, HIGH);
  delay(30);
  micI2S.setPinsPdmRx(PIN_MIC_CLK, PIN_MIC_DATA);
  if (!micI2S.begin(I2S_MODE_PDM_RX, VOICE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)) {
    Serial.println("voice: I2S не запустился");
    digitalWrite(PIN_MIC_PWR, LOW);
    beep(3);
    return;
  }
  voiceLen = 0;
  voiceStop = false;
  voiceDone = false;
  uint32_t t0 = millis();
  xTaskCreatePinnedToCore(voiceTask, "voice", 4096, nullptr, 3, nullptr, 1);

  showStatic(SCREEN_VOICE_REC);
  while (buttonDown(PIN_BTN_AI) && !voiceDone && millis() - t0 < VOICE_MAX_MS + 500) delay(10);
  voiceStop = true;
  while (!voiceDone) delay(5);
  micI2S.end();
  digitalWrite(PIN_MIC_PWR, LOW);
  size_t pcm = voiceLen;

  if (pcm < VOICE_RATE * 2 * VOICE_MIN_MS / 1000) {   // случайное нажатие
    Serial.println("voice: слишком коротко");
    render();
    return;
  }
  beep(1);
  normalizeVoice(pcm);
  writeWavHeader(pcm);

  showStatic(SCREEN_VOICE_WAIT);
  bool ok = voiceSend(WAV_HDR + pcm);
  if (ok) showStatic(voiceBuf);   // ответ сервера — готовый экран 800×480
  else { showStatic(SCREEN_VOICE_ERR); beep(3); }
  waitAnyButton(ok ? 120000 : 30000);
  render();
}

// ---------------------------------------------------------------- фоновая сеть

// Подключение и загрузка экранов. Работает на ядре 0, основной цикл (кнопки, экран) — на ядре 1.
void netTask(void*) {
  bool first = true;
  int fails = 0;
  for (;;) {
    uint32_t interval = lastFetchOk ? FETCH_INTERVAL_MS : retryMs;
    int cmd = netCmd;
    if (cmd != NC_NONE || millis() - lastFetch >= interval) {
      netCmd = NC_NONE;
      xSemaphoreTake(netMux, portMAX_DELAY);
      netBusy = true;
      bool wasOnline = online;
      if (cmd == NC_RECONNECT || WiFi.status() != WL_CONNECTED || !internetOk()) online = connectBest();
      if (online && (!wasOnline || first)) {
        configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
        struct tm t;
        getLocalTime(&t, 8000);
      }
      bool ok = online && fetchAll();
      fails = ok ? 0 : fails + 1;
      retryMs = ok ? RETRY_INTERVAL_MS : min(RETRY_INTERVAL_MS << min(fails - 1, 4), RETRY_MAX_MS);
      lastFetchOk = ok;
      lastFetch = millis();
      netBusy = false;
      xSemaphoreGive(netMux);
      Serial.printf("[net] online=%d fetch=%d next=%lus\n", (int)online, (int)ok, (unsigned long)((ok ? FETCH_INTERVAL_MS : retryMs) / 1000));
      // при включении ни одна сеть не подключилась — предложить портал (закрывается любой кнопкой)
      if (first && !online) wantPortal = true;
      first = false;
      newData = true;
    }
    vTaskDelay(pdMS_TO_TICKS(200));
  }
}

// ---------------------------------------------------------------- старт и цикл

void setup() {
  keepPowerOn();
  // Выводы USB чипа (GPIO19/20) заняты микрофоном: отключаем от них USB-контроллер.
  // Прошивка и журнал при этом идут через CH343 (UART0), как и раньше.
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
  pinMode(PIN_MIC_PWR, OUTPUT);
  digitalWrite(PIN_MIC_PWR, LOW);
  Serial.begin(115200);
  pinMode(PIN_BTN_AI, INPUT_PULLUP);
  pinMode(PIN_BTN_UP, INPUT_PULLUP);
  pinMode(PIN_BTN_DOWN, INPUT_PULLUP);
  Serial.println("Sticky firmware v" FW_VERSION);
  dataMux = xSemaphoreCreateRecursiveMutex();
  netMux = xSemaphoreCreateMutex();
  Wire1.begin(PIN_I2C_SDA, PIN_I2C_SCL, 400000);
  readBattery();

  for (int i = 0; i < REMOTE_COUNT; i++) frames[i] = (uint8_t*)ps_malloc(FRAME_BYTES);
  digits = (uint8_t*)ps_malloc(DIGITS_BYTES);
  tmpBuf = (uint8_t*)ps_malloc(FRAME_BYTES);

  Serial.println("[1] display.begin");
  if (!display.begin()) Serial.println(display.lastResult().message);
  Serial.println("[2] display ok");

  prefs.begin("cfg", false);
  apiBase = prefs.getString("api", "");
  deviceKey = prefs.getString("key", "");
  if (strlen(DEVICE_KEY) > 0 && deviceKey != DEVICE_KEY) {   // сборка с ключом записывает его в память
    deviceKey = DEVICE_KEY;
    prefs.putString("key", deviceKey);
  }
  prefs.end();
  Serial.printf("device key: %s\n", deviceKey.length() ? "есть" : "НЕТ — экраны только публичные");

  showStatic(SCREEN_LOADING);  // сразу показываем, что прошивка стартовала
  Serial.println("[3] loading shown");

  // Касания включаются только после удачной калибровки (держать OK 2 с).
  // Если прошлый запуск завис на сенсоре — сенсор больше не трогаем, пока его не включат вручную.
  prefs.begin("touch", false);
  bool cal = prefs.getBool("ok", false);
  bool crashed = prefs.getBool("trying", false);
  if (crashed) prefs.putBool("ok", false);
  touchSwap = prefs.getBool("swap", false);
  tax = prefs.getFloat("ax", 1); tbx = prefs.getFloat("bx", 0);
  tay = prefs.getFloat("ay", 1); tby = prefs.getFloat("by", 0);
  prefs.putBool("trying", cal && !crashed);
  prefs.end();
  if (cal && !crashed) touchOk = touchBegin();
  prefs.begin("touch", false);
  prefs.putBool("trying", false);
  prefs.end();

  Serial.println("[4] wifi");
  WiFi.onEvent([](WiFiEvent_t ev, WiFiEventInfo_t info) {
    if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) lastDiscReason = info.wifi_sta_disconnected.reason;
  });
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
  bool portalShown = false;
  while (netCount == 0) { runPortal(false); portalShown = true; }
  if (portalShown) showStatic(SCREEN_LOADING);

  WiFi.setSleep(true);
  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  Serial.printf("[5] nets=%d\n", netCount);
  // Сеть — в фоне: экран «Загружаю» остаётся, но кнопки сразу работают.
  netBusy = true;
  netCmd = NC_RECONNECT;
  xTaskCreatePinnedToCore(netTask, "net", 16384, nullptr, 1, nullptr, 0);
  Serial.println("[7] rendered");
}

void loop() {
  BtnEvent e = readButton();
  if (e == EV_COMBO) { openReader(); return; }
  if (e == EV_LONG_DOWN) { wifiMenu(); return; }
  if (e == EV_HOLD_AI) { voiceInput(); return; }
  if (e == EV_LONG_UP) {
    prefs.begin("touch", false); prefs.putBool("trying", true); prefs.end();
    bool ok = touchBegin();
    prefs.begin("touch", false); prefs.putBool("trying", false); prefs.end();
    touchOk = ok && touchCalibrate();
    render();
    return;
  }
  if (e == EV_AI && current == S_TIMER) {
    handleTap(TIMER_BTNS[3][0] + 1, TIMER_BTNS[3][1] + 1);  // старт / пауза
  } else if (e == EV_UP || e == EV_DOWN || e == EV_AI) {
    int next = current;
    if (e == EV_UP) next = (current + S_COUNT - 1) % S_COUNT;
    else if (e == EV_DOWN) next = (current + 1) % S_COUNT;
    else next = S_MAIN;
    if (next != current) { current = next; render(); }
    else if (e == EV_AI && !lastFetchOk && !netBusy) netCmd = NC_REFRESH;  // OK на главном без сети — повторить сейчас
  }

  // При включении не подключилась ни одна сеть — открываем Sticky-Setup (любая кнопка закрывает).
  if (wantPortal) {
    wantPortal = false;
    if (xSemaphoreTake(netMux, 0) == pdTRUE) {
      bool added = runPortal(true);
      xSemaphoreGive(netMux);
      if (added) netCmd = NC_RECONNECT;
      render();
    }
  }

  int tx, ty;
  if (touchTap(tx, ty)) handleTap(tx, ty);

  timerTick();

  if (newData) {
    newData = false;
    if (current != S_TIMER) render();
    return;
  }

  if (millis() - lastBatRead >= BAT_READ_MS) readBattery();
  if (current == S_MAIN && haveFrame[S_MAIN] && statusChanged()) {
    LOCK();
    drawStatus();
    display.updatePartial(BAT_X, BAT_Y, BAT_W, BAT_H);
    UNLOCK();
    partialCount++;
  }

  struct tm t;
  if (current == S_MAIN && haveFrame[S_MAIN] && getLocalTime(&t, 10) && t.tm_min != lastMinuteShown) {
    if (partialCount >= FULL_REFRESH_EVERY) render();
    else { LOCK(); drawClock(true); UNLOCK(); }
  }
  delay(20);
}
