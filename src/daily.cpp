#include "daily.h"

#include <Arduino.h>
#include <ArduinoJson.h>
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
constexpr const char* kWifiFile = "/wifi.txt";  // line 1: network name, line 2: password
constexpr uint32_t kFirstTryMs = 15 * 1000;  // let the screen and radio settle first
constexpr uint32_t kRetryMs = 10 * 60 * 1000;
constexpr size_t kMaxBody = 32 * 1024;

ui::Daily g_daily;
char g_status[24] = "";
uint32_t g_next_ms = kFirstTryMs;
char g_ssid[33] = CYD4_WIFI_SSID;
char g_pass[65] = CYD4_WIFI_PASSWORD;

// Reads the network from /wifi.txt on the SD card, so a ready-made .bin
// works without rebuilding. Falls back to include/cyd4_config.h.
void loadWifi() {
  if (!sdlog::ready() || !SD.exists(kWifiFile)) return;
  File f = SD.open(kWifiFile);
  if (!f) return;
  char line[2][65] = {"", ""};
  int li = 0;
  size_t n = 0;
  while (f.available() && li < 2) {
    const int ch = f.read();
    if (ch < 0) break;
    if (ch == '\n') {
      line[li++][n] = '\0';
      n = 0;
    } else if (ch != '\r' && n < sizeof(line[0]) - 1) {
      line[li][n++] = (char)ch;
    }
  }
  if (li < 2) line[li][n] = '\0';
  f.close();
  // Trim trailing spaces and tabs left by text editors.
  for (auto& l : line) {
    size_t len = strlen(l);
    while (len > 0 && (l[len - 1] == ' ' || l[len - 1] == '\t')) l[--len] = '\0';
  }
  if (!line[0][0]) return;
  snprintf(g_ssid, sizeof(g_ssid), "%s", line[0]);
  snprintf(g_pass, sizeof(g_pass), "%s", line[1]);
}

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
  WiFi.begin(g_ssid, g_pass);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) delay(100);
  return WiFi.status() == WL_CONNECTED;
}

// Plain HTTPS GET. HTTPClient is avoided on purpose: its cookie code links
// in libc date parsing that the classic ESP32 keeps in IRAM, which is full
// with WiFi + Bluetooth. HTTP/1.0 keeps the reply un-chunked.
bool download(String& body) {
  const char* url = CYD4_DAILY_URL;
  if (strncmp(url, "https://", 8) != 0) return false;
  const char* host_start = url + 8;
  const char* slash = strchr(host_start, '/');
  char host[64];
  snprintf(host, sizeof(host), "%.*s", slash ? (int)(slash - host_start) : (int)strlen(host_start), host_start);
  const char* path = slash ? slash : "/";

  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  client.setTimeout(10);
  if (!client.connect(host, 443)) return false;
  client.print("GET ");
  client.print(path);
  client.print(" HTTP/1.0\r\nHost: ");
  client.print(host);
  client.print("\r\nUser-Agent: drone-log-cyd4\r\nConnection: close\r\n\r\n");

  // Status line, then headers up to the blank line.
  char line[128];
  size_t n = client.readBytesUntil('\n', line, sizeof(line) - 1);
  line[n] = '\0';
  const bool ok = strncmp(line, "HTTP/1.", 7) == 0 && strncmp(line + 9, "200", 3) == 0;
  if (!ok) {
    log_w("daily download failed: %s", line);
    client.stop();
    return false;
  }
  while (client.connected() || client.available()) {
    n = client.readBytesUntil('\n', line, sizeof(line) - 1);
    if (n == 0 || (n == 1 && line[0] == '\r')) break;
  }
  body = "";
  body.reserve(8 * 1024);
  const uint32_t start = millis();
  while ((client.connected() || client.available()) && millis() - start < 15000) {
    while (client.available()) {
      if (body.length() >= kMaxBody) {
        client.stop();
        return false;
      }
      body += (char)client.read();
    }
    delay(1);
  }
  client.stop();
  return body.length() > 0;
}

}  // namespace

bool configured() { return g_ssid[0] != '\0'; }

void begin() {
  loadWifi();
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
  if (!configured()) loadWifi();  // the card may have gone in after boot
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
