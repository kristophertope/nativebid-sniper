#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <time.h>

#include <atomic>
#include <memory>

#include "bot.h"
#include "log_ring.h"
#include "nativebid.h"
#include "platform_esp32.h"
#include "telegram.h"
#include "wireless.h"

using namespace sniper;

SET_LOOP_TASK_STACK_SIZE(16 * 1024);

constexpr uint32_t WATCHDOG_S = 60;
constexpr uint32_t WIFI_RETRY_MS = 60 * 1000;
constexpr uint32_t WIFI_GIVE_UP_MS = 10 * 60 * 1000;
constexpr uint32_t WIFI_REPORT_MS = 60 * 1000;
constexpr uint32_t HEAP_REPORT_MS = 10 * 60 * 1000;
constexpr uint32_t WIFI_RESTART = 0x57494649;
constexpr uint32_t UPDATE_RESTART = 0x55504454;
constexpr uint32_t SILENT_RESTART = 0x4D555445;
constexpr uint32_t SILENT_GIVE_UP_MS = 10 * 60 * 1000;
constexpr double SILENT_HOLD_S = 60;
constexpr double UPDATE_HOLD_S = 5 * 60;

RTC_NOINIT_ATTR static uint32_t restart_note;

struct Settings {
  String wifi_ssid, wifi_pass, nb_user, nb_pass, tg_token, tg_chat, tz, ota_pass;
};

static EspPlatform platform;
static Settings settings;
static std::unique_ptr<NativeBid> nb;
static std::unique_ptr<Telegram> tg;
static std::unique_ptr<Bot> bot;
static bool started = false;
static std::string boot_note;
static uint32_t offline_since = 0;
static uint32_t wifi_retried = 0;
static uint32_t heap_reported = 0;
static volatile bool boot_pressed = false;
static std::atomic<unsigned> wifi_drops{0};
static std::atomic<int> wifi_reason{0};
static std::atomic<uint32_t> wifi_dropped_at{0};
static unsigned wifi_drops_logged = 0;
static uint32_t wifi_reported = 0;

static void IRAM_ATTR on_boot_button() { boot_pressed = true; }

static void on_wifi_drop(WiFiEvent_t, WiFiEventInfo_t info) {
  wifi_reason = info.wifi_sta_disconnected.reason;
  wifi_dropped_at = millis();
  wifi_drops++;
}

static void report_wifi() {
  unsigned drops = wifi_drops;
  if (drops == wifi_drops_logged) return;
  if (wifi_reported && millis() - wifi_reported < WIFI_REPORT_MS) return;
  wifi_reported = millis();
  int reason = wifi_reason;
  platform.log("WiFi disconnected " + std::to_string(drops - wifi_drops_logged) + "x, last " +
               std::to_string((millis() - wifi_dropped_at) / 1000) + "s ago, reason " + std::to_string(reason) + " " +
               WiFi.disconnectReasonName((wifi_err_reason_t)reason));
  wifi_drops_logged = drops;
}

static bool load_settings() {
  Preferences prefs;
  if (!prefs.begin("sniper", true)) return false;
  settings.wifi_ssid = prefs.getString("wifi_ssid", "");
  settings.wifi_pass = prefs.getString("wifi_pass", "");
  settings.nb_user = prefs.getString("nb_user", "");
  settings.nb_pass = prefs.getString("nb_pass", "");
  settings.tg_token = prefs.getString("tg_token", "");
  settings.tg_chat = prefs.getString("tg_chat", "");
  settings.tz = prefs.getString("tz", "UTC0");
  settings.ota_pass = prefs.getString("ota_pass", "");
  prefs.end();
  const char* names[] = {"wifi_ssid", "nb_user", "nb_pass", "tg_token", "tg_chat"};
  const String* values[] = {&settings.wifi_ssid, &settings.nb_user, &settings.nb_pass, &settings.tg_token,
                            &settings.tg_chat};
  bool ok = true;
  for (int i = 0; i < 5; i++) {
    if (values[i]->isEmpty()) {
      Serial.printf("Missing setting: %s\n", names[i]);
      ok = false;
    }
  }
  return ok;
}

static bool connect_wifi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  Serial.printf("Connecting to WiFi \"%s\"", settings.wifi_ssid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.wifi_ssid.c_str(), settings.wifi_pass.c_str());
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) {
    esp_task_wdt_reset();
    delay(500);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("WiFi didn't connect (status %d)\n", WiFi.status());
    return false;
  }
  Serial.printf("WiFi connected: %s, signal %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  return true;
}

static bool sync_clock() {
  configTzTime(settings.tz.c_str(), "pool.ntp.org", "time.google.com", "time.cloudflare.com");
  for (int i = 0; i < 40; i++) {
    esp_task_wdt_reset();
    if (time(nullptr) > 1700000000) {
      platform.log("Clock set");
      return true;
    }
    delay(500);
  }
  Serial.println("Couldn't get the time from the internet");
  return false;
}

static std::string why_restarted() {
  esp_reset_reason_t reason = esp_reset_reason();
  bool wifi = reason == ESP_RST_SW && restart_note == WIFI_RESTART;
  bool silent = reason == ESP_RST_SW && restart_note == SILENT_RESTART;
  bool update = reason == ESP_RST_SW && restart_note == UPDATE_RESTART;
  restart_note = 0;
  switch (reason) {
    case ESP_RST_TASK_WDT:
    case ESP_RST_INT_WDT:
    case ESP_RST_WDT:
      return "the watchdog caught a freeze";
    case ESP_RST_PANIC:
      return "a crash";
    case ESP_RST_BROWNOUT:
      return "a power dip";
    default:
      if (wifi) return "WiFi was down for 10 minutes";
      if (silent) return "10 minutes with no answer from any site";
      return update ? "a wireless update" : "";
  }
}

static void restart_if_updated() {
  if (!wireless_updated() || (bot && bot->bid_within(UPDATE_HOLD_S))) return;
  platform.log("Restarting into the new firmware");
  restart_note = UPDATE_RESTART;
  Serial.flush();
  ESP.restart();
}

static void restart_if_silent() {
  if (platform.silent_ms() < SILENT_GIVE_UP_MS || (bot && bot->bid_within(SILENT_HOLD_S))) return;
  report_wifi();
  platform.log("No answer from any site for 10 minutes; restarting (WiFi status " + std::to_string((int)WiFi.status()) +
               ", signal " + std::to_string((int)WiFi.RSSI()) + " dBm)");
  restart_note = SILENT_RESTART;
  Serial.flush();
  ESP.restart();
}

static void wait_with_watchdog(uint32_t ms) {
  for (uint32_t waited = 0; waited < ms; waited += 1000) {
    restart_if_updated();
    restart_if_silent();
    esp_task_wdt_reset();
    delay(ms - waited < 1000 ? ms - waited : 1000);
  }
}

static bool wifi_up() {
  if (WiFi.status() == WL_CONNECTED) {
    if (offline_since) {
      platform.log("WiFi back after " + std::to_string((millis() - offline_since) / 1000) + "s");
      offline_since = 0;
    }
    return true;
  }
  uint32_t t = millis();
  if (!offline_since) {
    offline_since = wifi_retried = t ? t : 1;
    platform.release_all();
    platform.log("WiFi dropped");
  }
  if (t - offline_since >= WIFI_GIVE_UP_MS) {
    platform.log("WiFi down too long; restarting");
    restart_note = WIFI_RESTART;
    Serial.flush();
    ESP.restart();
  }
  if (t - wifi_retried >= WIFI_RETRY_MS) {
    wifi_retried = t;
    platform.log("Rejoining WiFi");
    WiFi.disconnect();
    WiFi.begin(settings.wifi_ssid.c_str(), settings.wifi_pass.c_str());
  }
  return false;
}

static void report_heap() {
  if (heap_reported && millis() - heap_reported < HEAP_REPORT_MS) return;
  heap_reported = millis();
  uint32_t up = millis() / 60000;
  char line[64];
  snprintf(line, sizeof line, "Up %uh %02um, signal %d dBm", (unsigned)(up / 60), (unsigned)(up % 60), (int)WiFi.RSSI());
  platform.log(std::string(line) + ", " + platform.traffic());
}

void setup() {
  Serial.begin(115200);
  pinMode(ACTIVITY_LED, OUTPUT);
  digitalWrite(ACTIVITY_LED, LOW);
  pinMode(BOOT_BUTTON, INPUT_PULLUP);
  attachInterrupt(BOOT_BUTTON, on_boot_button, FALLING);
  delay(300);
  log_ring_begin();
  platform.log("NativeBid sniper starting (built " __DATE__ " " __TIME__ ")");
  if (!load_settings()) {
    Serial.println("Settings are missing; flash the settings image and restart.");
    for (;;) delay(1000);
  }
  esp_task_wdt_init(WATCHDOG_S, true);
  esp_task_wdt_add(nullptr);
  boot_note = why_restarted();
  if (!boot_note.empty()) platform.log("Restarted after " + boot_note);
  WiFi.onEvent(on_wifi_drop, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  while (!connect_wifi()) wait_with_watchdog(5000);
  wireless_begin(platform, settings.ota_pass.c_str());
  while (!sync_clock()) wait_with_watchdog(5000);
  nb.reset(new NativeBid(platform, settings.nb_user.c_str(), settings.nb_pass.c_str()));
  tg.reset(new Telegram(platform, settings.tg_token.c_str(), atoll(settings.tg_chat.c_str())));
  bot.reset(new Bot(platform, *nb, *tg));
}

void loop() {
  esp_task_wdt_reset();
  wireless_hold(bot->bid_within(UPDATE_HOLD_S));
  restart_if_updated();
  report_heap();
  report_wifi();
  if (!wifi_up()) {
    wait_with_watchdog(1000);
    return;
  }
  restart_if_silent();
  if (!started) {
    started = bot->start();
    if (!started) {
      wait_with_watchdog(30000);
      return;
    }
    if (!boot_note.empty()) bot->say((boot_note == "a wireless update" ? "Restarted after " : "⚠️ Restarted after ") + boot_note + ". Snipes were kept.");
    boot_note.clear();
    return;
  }
  if (boot_pressed) {
    boot_pressed = false;
    platform.log("BOOT button pressed; checking in");
    bot->check_soon();
  }
  Result r = bot->tick();
  if (!r.ok()) {
    platform.log("Error: " + r.msg);
    platform.sleep(5);
  }
}
