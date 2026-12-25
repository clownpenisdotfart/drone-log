// Handheld Remote ID logger for the 4" "Cheap Yellow Display" (ESP32-3248S040,
// ST7796 480x320). Same screens as the Cardputer build, drawn at 2x, with
// touch buttons along the bottom. Receive only: the radio never transmits.
//
// Build with -DCYD4_RESISTIVE for the resistive-touch (R) board; the default
// is the capacitive (C) board with a GT911 controller. The BOOT button also
// works: short press = next drone, long press = details / back.
//
// The DAILY button shows what changed in the Bend Police drone flight dataset
// since the day before (see src/daily.h); it needs WiFi set in
// include/cyd4_config.h to download, and keeps each day's copy on SD.

#include <Arduino.h>
#include <SD.h>

#include "daily.h"
#include "drones.h"
#include "odid.h"
#include "rid_rx.h"
#include "sdlog.h"
#include "ui.h"

namespace {

class Cyd4Display : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 panel_;
  lgfx::Bus_SPI bus_;
  lgfx::Light_PWM light_;
#ifdef CYD4_RESISTIVE
  lgfx::Touch_XPT2046 touch_;
#else
  lgfx::Touch_GT911 touch_;
#endif

 public:
  Cyd4Display() {
    {
      auto cfg = bus_.config();
      cfg.spi_host = HSPI_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.pin_sclk = 14;
      cfg.pin_mosi = 13;
      cfg.pin_miso = 12;
      cfg.pin_dc = 2;
      bus_.config(cfg);
      panel_.setBus(&bus_);
    }
    {
      auto cfg = panel_.config();
      cfg.pin_cs = 15;
      cfg.pin_rst = -1;
      cfg.panel_width = 320;
      cfg.panel_height = 480;
      cfg.readable = true;
      cfg.bus_shared = true;
      panel_.config(cfg);
    }
    {
      auto cfg = light_.config();
      cfg.pin_bl = 27;
      cfg.freq = 44100;
      cfg.pwm_channel = 7;
      light_.config(cfg);
      panel_.setLight(&light_);
    }
    {
      auto cfg = touch_.config();
#ifdef CYD4_RESISTIVE
      // XPT2046 raw range (12-bit). The exact mapping comes from the
      // on-screen calibration saved to SD (see touchCalibration()).
      cfg.x_min = 280;
      cfg.x_max = 3900;
      cfg.y_min = 280;
      cfg.y_max = 3900;
#else
      cfg.x_min = 0;
      cfg.x_max = 319;
      cfg.y_min = 0;
      cfg.y_max = 479;
#endif
#ifdef CYD4_RESISTIVE
      cfg.spi_host = HSPI_HOST;
      cfg.freq = 1000000;
      cfg.pin_sclk = 14;
      cfg.pin_mosi = 13;
      cfg.pin_miso = 12;
      cfg.pin_cs = 33;
      cfg.pin_int = 36;
      cfg.bus_shared = true;
#else
      cfg.i2c_port = 1;
      cfg.i2c_addr = 0x5D;  // the driver also tries 0x14
      cfg.pin_sda = 33;
      cfg.pin_scl = 32;
      cfg.pin_int = 21;
      cfg.pin_rst = 25;
      cfg.freq = 400000;
      cfg.bus_shared = false;
#endif
      touch_.config(cfg);
      panel_.setTouch(&touch_);
    }
    setPanel(&panel_);
  }
};

constexpr uint32_t kLogIntervalMs = 1000;
constexpr uint32_t kExpireMs = 10 * 60 * 1000;
constexpr uint32_t kRedrawMs = 250;  // a full 2x frame takes ~100 ms over SPI
constexpr uint32_t kFlushMs = 2000;
constexpr uint32_t kSdRetryMs = 5000;
constexpr uint32_t kToastMs = 1500;
constexpr uint32_t kLongPressMs = 600;
constexpr int kBootPin = 0;

// The 240x135 screens are drawn at 2x (480x270), leaving 25 px strips above
// and below. The bottom strip holds the touch buttons.
constexpr int kScale = 2;
constexpr int kTopH = 25;
constexpr int kBtnY = kTopH + ui::kH * kScale;  // 295
constexpr int kBtnH = 320 - kBtnY;

Cyd4Display g_lcd;
ui::Canvas g_canvas(&g_lcd);
DroneTable g_table;
bool g_radio_ok = false;
int64_t g_utc_base_s = 0;
uint8_t g_selected_mac[6] = {0};
int g_selected = 0;
bool g_detail = false;
bool g_daily = false;
int g_page = 0;
int g_scroll = 0;
char g_toast[40] = "";
uint32_t g_toast_until = 0;
bool g_buttons_dirty = true;
bool g_touch_down = false;
uint32_t g_boot_down_ms = 0;
bool g_boot_long = false;

uint32_t g_last_redraw = 0;
uint32_t g_last_flush = 0;
uint32_t g_last_sd_try = 0;

struct Button {
  const char* label;
  void (*action)(uint32_t now);
};

void present() { g_canvas.pushRotateZoom(&g_lcd, 240, kTopH + ui::kH, 0, kScale, kScale); }

void toast(const char* text, uint32_t now) {
  snprintf(g_toast, sizeof(g_toast), "%s", text);
  g_toast_until = now + kToastMs;
}

int sortedList(Drone** list) { return g_table.sorted(list, DroneTable::kMax); }

void moveSelection(int delta) {
  Drone* list[DroneTable::kMax];
  const int n = sortedList(list);
  if (n == 0) return;
  g_selected = (g_selected + delta + n) % n;
  memcpy(g_selected_mac, list[g_selected]->mac, 6);
}

void setDetail(bool on) {
  on = on && g_table.count() > 0;
  if (on != g_detail) g_buttons_dirty = true;
  g_detail = on;
  g_page = 0;
}

void setDaily(bool on) {
  if (on != g_daily) g_buttons_dirty = true;
  g_daily = on;
  g_detail = false;
  g_page = 0;
  g_scroll = 0;
}

int dailyRows() {
  const ui::Daily& d = daily::get();
  return g_page == 0 ? d.n_items : d.n_spots;
}

void actUp(uint32_t) { moveSelection(-1); }
void actDown(uint32_t) { moveSelection(1); }
void actOpen(uint32_t) { setDetail(true); }
void actBack(uint32_t) { setDetail(false); }
void actPage(uint32_t) { g_page = (g_page + 1) % ui::kDetailPages; }
void actHop(uint32_t now) {
  rx::setHopping(!rx::hopping());
  toast(rx::hopping() ? "Scanning all channels" : "Locked to channel 6", now);
}
void actDaily(uint32_t) { setDaily(true); }
void actDailyBack(uint32_t) { setDaily(false); }
void actDailyUp(uint32_t) {
  if (g_scroll > 0) g_scroll--;
}
void actDailyDown(uint32_t) {
  if (g_scroll + ui::kDailyRows < dailyRows()) g_scroll++;
}
void actDailyPage(uint32_t) {
  g_page = (g_page + 1) % ui::kDailyPages;
  g_scroll = 0;
}
void redraw(uint32_t now);
void actDailySync(uint32_t now) {
  toast("Syncing...", now);
  redraw(now);
  toast(daily::syncNow(now) ? "Daily copy updated" : daily::status(), millis());
  g_scroll = 0;
}
// Restarting hands control back to Launcher, which shows its boot screen
// (tap it to open the menu) before starting the last app again.
void actMenu(uint32_t now) {
  toast("Restarting to Launcher...", now);
  redraw(now);
  sdlog::flush();
  delay(600);
  ESP.restart();
}
void actClear(uint32_t now) {
  g_table.clear();
  g_selected = 0;
  setDetail(false);
  toast("List cleared", now);
}

const Button kListButtons[] = {{"UP", actUp},       {"DOWN", actDown},   {"DETAILS", actOpen},
                               {"SCAN", actHop},   {"CLEAR", actClear}, {"DAILY", actDaily},
                               {"MENU", actMenu}};
const Button kDailyButtons[] = {{"UP", actDailyUp},     {"DOWN", actDailyDown}, {"PAGE", actDailyPage},
                                {"SYNC", actDailySync}, {"BACK", actDailyBack}};
const Button kDetailButtons[] = {{"PREV", actUp}, {"NEXT", actDown}, {"PAGE", actPage},
                                 {"BACK", actBack}};

const Button* buttons(int* n) {
  if (g_daily) {
    *n = sizeof(kDailyButtons) / sizeof(kDailyButtons[0]);
    return kDailyButtons;
  }
  if (g_detail) {
    *n = sizeof(kDetailButtons) / sizeof(kDetailButtons[0]);
    return kDetailButtons;
  }
  *n = sizeof(kListButtons) / sizeof(kListButtons[0]);
  return kListButtons;
}

void drawChrome() {
  g_lcd.fillRect(0, 0, 480, kTopH, 0x0B0F14u);
  g_lcd.setFont(&fonts::Font2);
  g_lcd.setTextColor(0x7D8A99u);
  g_lcd.drawString("copcity.net  |  drone log  |  receive only", 8, 5);

  int n;
  const Button* b = buttons(&n);
  const int w = 480 / n;
  g_lcd.fillRect(0, kBtnY, 480, kBtnH, 0x0B0F14u);
  for (int i = 0; i < n; i++) {
    g_lcd.fillRoundRect(i * w + 3, kBtnY + 2, w - 6, kBtnH - 4, 4, 0x23303Du);
    g_lcd.setTextColor(0xE6EDF3u);
    const int tw = g_lcd.textWidth(b[i].label);
    g_lcd.drawString(b[i].label, i * w + (w - tw) / 2, kBtnY + 4);
  }
  g_buttons_dirty = false;
}

void bootScreen(ui::Step sd, ui::Step radio) {
  ui::drawBoot(g_canvas, sd, radio, rx::failedPart(), rx::failDetail());
  present();
}

void redraw(uint32_t now) {
  Drone* list[DroneTable::kMax];
  const int n = sortedList(list);
  for (int i = 0; i < n; i++) {
    if (memcmp(list[i]->mac, g_selected_mac, 6) == 0) {
      g_selected = i;
      break;
    }
  }
  if (g_selected >= n) g_selected = n > 0 ? n - 1 : 0;
  if (n > 0) memcpy(g_selected_mac, list[g_selected]->mac, 6);
  if (n == 0) setDetail(false);

  ui::Status st;
  st.radio_ok = g_radio_ok;
  st.sd_ok = sdlog::ready();
  st.sd_rows = sdlog::rows();
  st.channel = rx::channel();
  st.hopping = rx::hopping();
  st.count = n;
  st.keys = false;

  if (g_daily) {
    ui::drawDaily(g_canvas, st, daily::get(), g_page, g_scroll, daily::status());
  } else if (g_detail) {
    ui::drawDetail(g_canvas, st, *list[g_selected], g_selected, n, g_page, now);
  } else {
    ui::drawList(g_canvas, st, list, n, g_selected, now);
  }
  if (now < g_toast_until) ui::drawToast(g_canvas, g_toast);
  if (g_buttons_dirty) drawChrome();
  present();
}

void onTap(int x, int y, uint32_t now) {
  if (y >= kBtnY) {
    int n;
    const Button* b = buttons(&n);
    const int i = x * n / 480;
    if (i >= 0 && i < n) b[i].action(now);
    return;
  }
  // Inside the 2x screen: tap a drone to select it, tap again for details.
  const int cy = (y - kTopH) / kScale;
  if (cy < 0 || cy >= ui::kH) return;
  if (g_daily) {  // top half scrolls up, bottom half down
    if (cy < ui::kH / 2) {
      actDailyUp(now);
    } else {
      actDailyDown(now);
    }
    return;
  }
  if (g_detail) {
    actPage(now);
    return;
  }
  Drone* list[DroneTable::kMax];
  const int n = sortedList(list);
  const int i = ui::listIndexAt(cy, g_selected, n);
  if (i < 0) return;
  if (i == g_selected) {
    setDetail(true);
  } else {
    g_selected = i;
    memcpy(g_selected_mac, list[i]->mac, 6);
  }
}

void handleInput(uint32_t now) {
  int32_t x, y;
  const bool down = g_lcd.getTouch(&x, &y);
  if (down && !g_touch_down) {
    onTap(x, y, now);
    g_last_redraw = 0;  // respond right away
  }
  g_touch_down = down;

  const bool boot = digitalRead(kBootPin) == LOW;
  if (boot && g_boot_down_ms == 0) {
    g_boot_down_ms = now;
    g_boot_long = false;
  } else if (boot && !g_boot_long && now - g_boot_down_ms >= kLongPressMs) {
    g_boot_long = true;
    if (g_daily) {
      setDaily(false);
    } else {
      setDetail(!g_detail);
    }
    g_last_redraw = 0;
  } else if (!boot && g_boot_down_ms != 0) {
    if (!g_boot_long) {
      if (g_daily) {
        actDailyDown(now);
      } else {
        moveSelection(1);
      }
    }
    g_boot_down_ms = 0;
    g_last_redraw = 0;
  }
}

#ifdef CYD4_RESISTIVE
// Resistive panels differ board to board, so the first start (or any start
// with BOOT held) asks for a tap on each corner arrow and saves the result
// to /touchcal.bin on the SD card.
void touchCalibration() {
  constexpr const char* kCalFile = "/touchcal.bin";
  uint16_t cal[8];
  const bool force = digitalRead(kBootPin) == LOW;
  if (!force && sdlog::ready() && SD.exists(kCalFile)) {
    File f = SD.open(kCalFile);
    if (f && f.read((uint8_t*)cal, sizeof(cal)) == sizeof(cal)) {
      f.close();
      g_lcd.setTouchCalibrate(cal);
      return;
    }
    if (f) f.close();
  }
  g_lcd.fillScreen(0x0B0F14u);
  g_lcd.setFont(&fonts::Font2);
  g_lcd.setTextColor(0xE6EDF3u);
  g_lcd.drawString("Touch setup: tap the tip of each arrow", 100, 140);
  g_lcd.setTextColor(0x7D8A99u);
  g_lcd.drawString("as it appears in the corners.", 140, 160);
  g_lcd.calibrateTouch(cal, 0xFF7A1Au, 0x0B0F14u, 24);
  g_lcd.fillScreen(0x0B0F14u);
  if (sdlog::ready()) {
    File f = SD.open(kCalFile, FILE_WRITE);
    if (f) {
      f.write((const uint8_t*)cal, sizeof(cal));
      f.close();
    }
  }
}
#endif

void processFrames(uint32_t now) {
  rx::Frame f;
  for (int i = 0; i < 64 && rx::receive(f); i++) {
    Drone* d = g_table.apply(f, now);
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
  Serial.begin(115200);
  // Keep the active-low RGB LED off.
  for (int pin : {4, 16, 17}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
  }
  pinMode(kBootPin, INPUT_PULLUP);

  g_lcd.init();
  g_lcd.setRotation(1);
  g_lcd.setBrightness(200);
  g_lcd.fillScreen(0x0B0F14u);
  g_lcd.setFont(&fonts::Font2);
  g_lcd.setTextColor(0x7D8A99u);
  g_lcd.drawString("drone log: starting SD card and radio...", 16, 150);
  Serial.println("drone-log cyd4: display ok, starting SD");

  const ui::Step sd = sdlog::begin() ? ui::Step::kOk : ui::Step::kFailed;
  Serial.printf("drone-log cyd4: SD %s, starting radio\n", sd == ui::Step::kOk ? "ok" : "not found");
#ifdef CYD4_RESISTIVE
  touchCalibration();
#endif
  // The radio stacks start before the 65 KB screen buffer is allocated, so
  // they get first pick of the ESP32's memory.
  // Dim the backlight while the radios start: the 4" panel's LEDs plus the
  // radio calibration burst can sag a weak charger enough to fail BLE.
  g_lcd.setBrightness(30);
  delay(300);
  g_radio_ok = rx::begin();
  g_lcd.setBrightness(200);
  g_canvas.setColorDepth(16);
  g_canvas.createSprite(ui::kW, ui::kH);
  Serial.printf("drone-log cyd4: radio %s %s %s\n", g_radio_ok ? "ok" : "FAILED:", rx::failedPart(), rx::failDetail());
  bootScreen(sd, g_radio_ok ? ui::Step::kOk : ui::Step::kFailed);
  if (!g_radio_ok) delay(6000);  // leave time to read what failed
  daily::begin();
  delay(900);
  g_last_sd_try = millis();
  redraw(millis());
}

void loop() {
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
  if (daily::configured() && daily::tick(now)) g_last_redraw = 0;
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
