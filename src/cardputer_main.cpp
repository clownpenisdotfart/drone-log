// Receive-only FAA Remote ID (ASTM F3411) logger for the M5Stack Cardputer ADV.
//
// Listens for Remote ID broadcasts over WiFi (beacon and NAN) and Bluetooth
// LE, shows heard aircraft on screen, and appends a timestamped CSV row per
// detection to the microSD card. The radio is never used to transmit.
//
// Keys: ; / .  (up / down)  pick a drone     enter or G0  details / back
//       , / /  (left / right)  detail page    ` (esc)  back
//       h  scan all channels / lock to ch 6   c  clear the list

#include <M5Cardputer.h>

#include "drones.h"
#include "odid.h"
#include "rid_rx.h"
#include "sdlog.h"
#include "ui.h"

namespace {

constexpr uint32_t kLogIntervalMs = 1000;    // max one CSV row per drone per second
constexpr uint32_t kExpireMs = 10 * 60 * 1000;
constexpr uint32_t kRedrawMs = 100;          // smooth enough for the radar sweep
constexpr uint32_t kFlushMs = 2000;
constexpr uint32_t kSdRetryMs = 5000;
constexpr uint32_t kToastMs = 1500;

M5Canvas g_canvas(&M5Cardputer.Display);
DroneTable g_table;
bool g_radio_ok = false;
int64_t g_utc_base_s = 0;  // Unix time at uptime 0, learned from System messages
uint8_t g_selected_mac[6] = {0};
int g_selected = 0;
bool g_detail = false;
int g_page = 0;
char g_toast[40] = "";
uint32_t g_toast_until = 0;

uint32_t g_last_redraw = 0;
uint32_t g_last_flush = 0;
uint32_t g_last_sd_try = 0;

void toast(const char* text, uint32_t now) {
  snprintf(g_toast, sizeof(g_toast), "%s", text);
  g_toast_until = now + kToastMs;
}

void bootScreen(ui::Step sd, ui::Step radio) {
  ui::drawBoot(g_canvas, sd, radio, rx::failedPart(), rx::failDetail());
  g_canvas.pushSprite(0, 0);
}

void redraw(uint32_t now) {
  Drone* list[DroneTable::kMax];
  const int n = g_table.sorted(list, DroneTable::kMax);

  // Keep the selection on the same drone as the list re-sorts.
  for (int i = 0; i < n; i++) {
    if (memcmp(list[i]->mac, g_selected_mac, 6) == 0) {
      g_selected = i;
      break;
    }
  }
  if (g_selected >= n) g_selected = n > 0 ? n - 1 : 0;
  if (n > 0) memcpy(g_selected_mac, list[g_selected]->mac, 6);
  if (n == 0) g_detail = false;

  ui::Status st;
  st.radio_ok = g_radio_ok;
  st.sd_ok = sdlog::ready();
  st.sd_rows = sdlog::rows();
  st.channel = rx::channel();
  st.hopping = rx::hopping();
  st.count = n;

  if (g_detail) {
    ui::drawDetail(g_canvas, st, *list[g_selected], g_selected, n, g_page, now);
  } else {
    ui::drawList(g_canvas, st, list, n, g_selected, now);
  }
  if (now < g_toast_until) ui::drawToast(g_canvas, g_toast);
  g_canvas.pushSprite(0, 0);
}

void moveSelection(int delta) {
  Drone* list[DroneTable::kMax];
  const int n = g_table.sorted(list, DroneTable::kMax);
  if (n == 0) return;
  g_selected = (g_selected + delta + n) % n;
  memcpy(g_selected_mac, list[g_selected]->mac, 6);
}

void toggleDetail() {
  g_detail = !g_detail && g_table.count() > 0;
  g_page = 0;
}

void handleInput(uint32_t now) {
  if (M5Cardputer.BtnA.wasPressed()) toggleDetail();
  if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) return;
  const auto& k = M5Cardputer.Keyboard.keysState();
  bool up = k.up, down = k.down, left = k.left, right = k.right, back = k.esc;
  for (char c : k.word) {
    switch (c) {
      case ';': up = true; break;
      case '.': down = true; break;
      case ',': left = true; break;
      case '/': right = true; break;
      case '`': back = true; break;
      case 'h':
      case 'H':
        rx::setHopping(!rx::hopping());
        toast(rx::hopping() ? "Scanning all channels" : "Locked to channel 6", now);
        break;
      case 'c':
      case 'C':
        g_table.clear();
        g_selected = 0;
        g_detail = false;
        toast("List cleared", now);
        break;
    }
  }
  if (up) moveSelection(-1);
  if (down) moveSelection(1);
  if (g_detail && (left || right)) {
    g_page = (g_page + (right ? 1 : ui::kDetailPages - 1)) % ui::kDetailPages;
  }
  if (k.enter) toggleDetail();
  if (back) g_detail = false;
}

void processFrames(uint32_t now) {
  rx::Frame f;
  for (int i = 0; i < 64 && rx::receive(f); i++) {
    Drone* d = g_table.apply(f, now);
    // System messages carry UTC; use the first one to timestamp the log.
    if (g_utc_base_s == 0 && d->s.system_valid && d->s.system_ts != 0) {
      g_utc_base_s = (int64_t)odid::kEpoch2019 + d->s.system_ts - now / 1000;
    }
  }
}

void logDetections(uint32_t now) {
  for (int i = 0; i < DroneTable::kMax; i++) {
    Drone* d = g_table.at(i);
    if (!d->used || !d->dirty || d->msg_count == 0) continue;
    if (d->last_logged_ms != 0 && now - d->last_logged_ms < kLogIntervalMs) continue;
    sdlog::write(*d, now, g_utc_base_s);
    d->last_logged_ms = now;
    d->dirty = false;
  }
}

}  // namespace

void setup() {
  auto cfg = M5.config();
  M5Cardputer.begin(cfg, true);
  M5Cardputer.Display.setRotation(1);
  g_canvas.setColorDepth(16);
  g_canvas.createSprite(ui::kW, ui::kH);
  Serial.println("drone-log: display ok, starting SD");

  bootScreen(ui::Step::kRunning, ui::Step::kWaiting);
  const ui::Step sd = sdlog::begin() ? ui::Step::kOk : ui::Step::kFailed;
  Serial.printf("drone-log: SD %s, starting radio\n", sd == ui::Step::kOk ? "ok" : "not found");

  bootScreen(sd, ui::Step::kRunning);
  g_radio_ok = rx::begin();
  Serial.printf("drone-log: radio %s %s\n", g_radio_ok ? "ok" : "FAILED:", rx::failedPart());
  bootScreen(sd, g_radio_ok ? ui::Step::kOk : ui::Step::kFailed);
  if (!g_radio_ok) delay(3000);  // leave time to read what failed
  delay(900);  // long enough to read the checklist
  g_last_sd_try = millis();
  redraw(millis());
}

void loop() {
  M5Cardputer.update();
  const uint32_t now = millis();

  handleInput(now);
  rx::tick(now);
  processFrames(now);
  logDetections(now);
  g_table.expire(now, kExpireMs);

  if (now - g_last_flush >= kFlushMs) {
    sdlog::flush();
    g_last_flush = now;
  }
  if (!sdlog::ready() && now - g_last_sd_try >= kSdRetryMs) {
    sdlog::begin();
    g_last_sd_try = now;
  }
  if (now - g_last_redraw >= kRedrawMs) {
    redraw(now);
    g_last_redraw = now;
  }
  delay(5);
}
