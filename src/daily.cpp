#include "daily.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <SD.h>
#include <WiFi.h>
#include <string.h>

#include "rid_rx.h"
#include "sdlog.h"

#if __has_include("cyd4_config.h")
#include "cyd4_config.h"
#else
#include "cyd4_config.example.h"
#endif

namespace daily {
namespace {

constexpr const char* kDir = "/daily";
constexpr uint32_t kFirstTryMs = 15 * 1000;  // let the screen and radio settle first
constexpr uint32_t kRetryMs = 10 * 60 * 1000;
constexpr size_t kMaxBody = 32 * 1024;

ui::Daily g_daily;
char g_status[24] = "";
uint32_t g_next_ms = kFirstTryMs;

void copy(char* dst, size_t n, const char* src) {
  snprintf(dst, n, "%s", src ? src : "");
}

bool parse(const char* body, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, body, len)) return false;
  const char* date = doc["date"];
  if (!date || strlen(date) < 10) return false;

  ui::Daily& d = g_daily;
  copy(d.date, sizeof(d.date), date);
  copy(d.previous, sizeof(d.previous), doc["previous"] | "");
  d.total = doc["total"] | 0;
  d.added = doc["added"] | 0;
  d.changed = doc["changed"] | 0;
  d.removed = doc["removed"] | 0;
  d.more = doc["more"] | 0;
  d.n_items = 0;
  for (JsonObject it : doc["items"].as<JsonArray>()) {
    if (d.n_items >= ui::Daily::kMaxItems) break;
    ui::DailyItem& o = d.items[d.n_items++];
    const char* k = it["k"] | "~";
    o.kind = k[0];
    copy(o.what, sizeof(o.what), it["d"] | "");
    copy(o.fields, sizeof(o.fields), it["c"] | "");
  }
  d.n_spots = 0;
  for (JsonObject sp : doc["spots"].as<JsonArray>()) {
    if (d.n_spots >= ui::Daily::kMaxSpots) break;
    ui::DailySpot& o = d.spots[d.n_spots++];
    o.missions = sp["n"] | 0;
    o.days = sp["days"] | 0;
    copy(o.at, sizeof(o.at), sp["at"] | "");
    copy(o.last, sizeof(o.last), sp["last"] | "");
  }
  d.valid = true;
  return true;
}

// Saves one day's copy; never replaces a file that is already there.
void save(const String& body) {
  if (!sdlog::ready() || !g_daily.valid) return;
  if (!SD.exists(kDir)) SD.mkdir(kDir);
  char path[40];
  snprintf(path, sizeof(path), "%s/%s.json", kDir, g_daily.date);
  if (SD.exists(path)) return;
  File f = SD.open(path, FILE_WRITE);
  if (!f) return;
  f.print(body);
  f.close();
}

bool connect() {
  WiFi.begin(CYD4_WIFI_SSID, CYD4_WIFI_PASSWORD);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) delay(100);
  return WiFi.status() == WL_CONNECTED;
}

bool download(String& body) {
  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(client, CYD4_DAILY_URL)) return false;
  const int code = http.GET();
  const bool ok = code == 200 && http.getSize() <= (int)kMaxBody;
  if (ok) body = http.getString();
  if (!ok) log_w("daily download failed: HTTP %d", code);
  http.end();
  return ok && body.length() > 0;
}

}  // namespace

bool configured() { return CYD4_WIFI_SSID[0] != '\0'; }

void begin() {
  copy(g_status, sizeof(g_status), configured() ? "not synced yet" : "WiFi not set");
  if (!sdlog::ready() || !SD.exists(kDir)) return;
  // File names are dates, so the largest name is the newest copy.
  File dir = SD.open(kDir);
  char newest[40] = "";
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    if (!f.isDirectory() && strcmp(f.name(), newest) > 0) copy(newest, sizeof(newest), f.name());
    f.close();
  }
  dir.close();
  if (!newest[0]) return;
  char path[48];
  snprintf(path, sizeof(path), "%s/%s", kDir, newest);
  File f = SD.open(path);
  if (!f || f.size() > kMaxBody) return;
  String body = f.readString();
  f.close();
  if (parse(body.c_str(), body.length())) snprintf(g_status, sizeof(g_status), "SD copy %s", g_daily.date + 5);
}

bool syncNow(uint32_t now_ms) {
  if (!configured()) {
    copy(g_status, sizeof(g_status), "WiFi not set");
    return false;
  }
  String body;
  rx::pauseWifi();
  bool ok = connect() && download(body);
  WiFi.disconnect(false, false);
  rx::resumeWifi();

  ok = ok && parse(body.c_str(), body.length());
  if (ok) {
    save(body);
    snprintf(g_status, sizeof(g_status), "synced %s", g_daily.date + 5);
    g_next_ms = now_ms + CYD4_DAILY_CHECK_HOURS * 3600UL * 1000UL;
  } else {
    copy(g_status, sizeof(g_status), "sync failed");
    g_next_ms = now_ms + kRetryMs;
  }
  return ok;
}

bool tick(uint32_t now_ms) {
  if (!configured() || (int32_t)(now_ms - g_next_ms) < 0) return false;
  syncNow(now_ms);
  return true;
}

const ui::Daily& get() { return g_daily; }
const char* status() { return g_status; }

}  // namespace daily
