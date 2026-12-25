#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "odid.h"
#include "rid_rx.h"

namespace ui {
namespace {

// Palette matches copcity.net: near-black with orange, green and teal.
constexpr uint32_t kBg = 0x0B0F14;
constexpr uint32_t kPanel = 0x161D26;
constexpr uint32_t kPanelHi = 0x23303D;
constexpr uint32_t kLine = 0x2A3644;
constexpr uint32_t kText = 0xE6EDF3;
constexpr uint32_t kMuted = 0x7D8A99;
constexpr uint32_t kDim = 0x4A5562;
constexpr uint32_t kOrange = 0xFF7A1A;
constexpr uint32_t kGreen = 0x3DFF7A;
constexpr uint32_t kTeal = 0x19D3C5;
constexpr uint32_t kRed = 0xFF4D4D;

constexpr int kHeaderH = 18;
constexpr int kFooterH = 14;
constexpr int kBodyY = kHeaderH;
constexpr int kBodyH = kH - kHeaderH - kFooterH;
constexpr int kRowH = kBodyH / kListRows;

const lgfx::IFont* const kSmall = &fonts::Font0;           // 6x8
const lgfx::IFont* const kBody = &fonts::Font2;            // 16 px
const lgfx::IFont* const kTitle = &fonts::FreeSansBold9pt7b;

bool fresh(const Drone& d, uint32_t now) { return now - d.last_seen_ms <= kStaleMs; }

void ageStr(uint32_t ms, char* out, size_t n) {
  const uint32_t s = ms / 1000;
  if (s < 60) {
    snprintf(out, n, "%lus", (unsigned long)s);
  } else if (s < 3600) {
    snprintf(out, n, "%lum", (unsigned long)(s / 60));
  } else {
    snprintf(out, n, "%luh", (unsigned long)(s / 3600));
  }
}

const char* displayId(const Drone& d, char* fallback, size_t n) {
  if (d.s.uas_id[0]) return d.s.uas_id;
  snprintf(fallback, n, "%02X:%02X:%02X:%02X:%02X:%02X", d.mac[0], d.mac[1], d.mac[2], d.mac[3],
           d.mac[4], d.mac[5]);
  return fallback;
}

const char* statusLabel(const Drone& d) {
  if (!d.s.location_valid) return "no position yet";
  switch (d.s.status) {
    case 1: return "on ground";
    case 2: return "flying";
    case 3: return "EMERGENCY";
    case 4: return "RID fault";
    default: return "status unknown";
  }
}

uint32_t statusColor(const Drone& d, uint32_t now) {
  if (!fresh(d, now)) return kDim;
  if (!d.s.location_valid) return kMuted;
  switch (d.s.status) {
    case 1: return kTeal;
    case 2: return kGreen;
    case 3: return kRed;
    case 4: return kOrange;
    default: return kMuted;
  }
}

const char* via(const Drone& d) {
  const bool wifi = d.transports & ((1 << rx::kWifiBeacon) | (1 << rx::kWifiNan));
  const bool ble = d.transports & (1 << rx::kBle);
  return wifi && ble ? "WiFi + Bluetooth" : (ble ? "Bluetooth" : "WiFi");
}

int bars(int rssi) {
  if (rssi >= -60) return 4;
  if (rssi >= -70) return 3;
  if (rssi >= -80) return 2;
  if (rssi >= -90) return 1;
  return 0;
}

// Height above takeoff when the drone sends it, else geodetic altitude.
float altitudeM(const odid::State& s, bool* above_takeoff) {
  *above_takeoff = !isnan(s.height);
  return *above_takeoff ? s.height : s.alt_geo;
}

void feet(float m, char* out, size_t n) {
  if (isnan(m)) {
    snprintf(out, n, "--");
  } else {
    snprintf(out, n, "%.0f ft", m * 3.28084f);
  }
}

void mph(float mps, char* out, size_t n) {
  if (isnan(mps)) {
    snprintf(out, n, "--");
  } else {
    snprintf(out, n, "%.0f mph", mps * 2.23694f);
  }
}

const char* compass(float deg) {
  static const char* const kPts[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  if (isnan(deg)) return "";
  int i = (int)floorf(fmodf(deg + 22.5f + 360.0f, 360.0f) / 45.0f);
  return kPts[i & 7];
}

// Draws `text`, cut with ".." to fit `max_w` pixels in the current font.
void fitText(Canvas& c, const char* text, int x, int y, int max_w) {
  if (c.textWidth(text) <= max_w) {
    c.drawString(text, x, y);
    return;
  }
  char buf[48];
  size_t len = strnlen(text, sizeof(buf) - 3);
  while (len > 0) {
    memcpy(buf, text, len);
    memcpy(buf + len, "..", 3);
    if (c.textWidth(buf) <= max_w) break;
    len--;
  }
  c.drawString(buf, x, y);
}

void signalBars(Canvas& c, int x, int y, int rssi, uint32_t on) {
  const int b = bars(rssi);
  for (int i = 0; i < 4; i++) {
    const int h = 3 + i * 2;
    c.fillRect(x + i * 4, y + 9 - h, 3, h, i < b ? on : kLine);
  }
}

void chip(Canvas& c, int x_right, int y, const char* text, uint32_t fg, uint32_t bg) {
  c.setFont(kSmall);
  const int w = c.textWidth(text) + 8;
  c.fillRoundRect(x_right - w, y, w, 12, 3, bg);
  c.setTextColor(fg);
  c.drawString(text, x_right - w + 4, y + 2);
}

void header(Canvas& c, const Status& st, const char* title, uint32_t title_color) {
  c.fillRect(0, 0, kW, kHeaderH, kPanel);
  c.drawFastHLine(0, kHeaderH - 1, kW, kLine);
  c.setFont(kTitle);
  c.setTextColor(title_color);
  c.drawString(title, 5, 2);

  char buf[24];
  int x = kW - 4;
  if (st.sd_ok) {
    snprintf(buf, sizeof(buf), "SD %lu", (unsigned long)st.sd_rows);
    chip(c, x, 3, buf, kBg, kTeal);
  } else {
    chip(c, x, 3, "NO SD", kBg, kOrange);
  }
  c.setFont(kSmall);
  x -= c.textWidth(st.sd_ok ? buf : "NO SD") + 8 + 4;
  chip(c, x, 3, st.radio_ok ? "LIVE" : "RADIO OFF", kBg, st.radio_ok ? kGreen : kRed);
}

struct Key {
  const char* cap;
  const char* label;
};

void footer(Canvas& c, const Key* keys, int n, const char* right) {
  const int y = kH - kFooterH;
  c.fillRect(0, y, kW, kFooterH, kBg);
  c.drawFastHLine(0, y, kW, kLine);
  c.setFont(kSmall);
  int x = 3;
  for (int i = 0; i < n; i++) {
    const int cw = c.textWidth(keys[i].cap) + 6;
    c.fillRoundRect(x, y + 3, cw, 10, 2, kPanelHi);
    c.setTextColor(kText);
    c.drawString(keys[i].cap, x + 3, y + 4);
    x += cw + 3;
    c.setTextColor(kMuted);
    c.drawString(keys[i].label, x, y + 4);
    x += c.textWidth(keys[i].label) + 7;
  }
  if (right) {
    c.setTextColor(kDim);
    c.drawString(right, kW - 3 - c.textWidth(right), y + 4);
  }
}

void emptyState(Canvas& c, const Status& st, uint32_t now) {
  const int cx = 46, cy = kBodyY + kBodyH / 2, r = 36;
  const uint32_t ring = st.radio_ok ? 0x0E4A46 : 0x4A1E1E;
  for (int i = 1; i <= 3; i++) c.drawCircle(cx, cy, r * i / 3, ring);
  c.drawFastHLine(cx - r, cy, 2 * r + 1, ring);
  c.drawFastVLine(cx, cy - r, 2 * r + 1, ring);
  if (st.radio_ok) {
    const float a = (now % 3000) / 3000.0f * 6.2831853f;
    for (int t = 0; t < 6; t++) {  // sweep with a short fading tail
      const float at = a - t * 0.09f;
      const uint32_t col = t == 0 ? kTeal : (t < 3 ? 0x12968C : 0x0E5F59);
      c.drawLine(cx, cy, cx + (int)(cosf(at) * r), cy + (int)(sinf(at) * r), col);
    }
  }
  c.fillCircle(cx, cy, 2, st.radio_ok ? kTeal : kRed);

  const int tx = 96;
  c.setFont(kBody);
  c.setTextColor(kText);
  c.drawString(st.radio_ok ? "Listening for" : "Radio failed", tx, kBodyY + 22);
  c.drawString(st.radio_ok ? "drones..." : "to start", tx, kBodyY + 38);
  c.setFont(kSmall);
  c.setTextColor(kMuted);
  c.drawString(st.radio_ok ? "WiFi + Bluetooth" : "Restart the Cardputer.", tx, kBodyY + 60);
  if (st.radio_ok) c.drawString("Remote ID, receive only", tx, kBodyY + 70);
}

void listRow(Canvas& c, const Drone& d, int y, bool selected, uint32_t now) {
  const bool live = fresh(d, now);
  const uint32_t accent = statusColor(d, now);
  c.fillRoundRect(3, y + 2, kW - 6, kRowH - 3, 4, selected ? kPanelHi : kPanel);
  if (selected) c.drawRoundRect(3, y + 2, kW - 6, kRowH - 3, 4, kOrange);
  c.fillRect(6, y + 6, 3, kRowH - 11, accent);

  char idbuf[24], age[8], a[16], s[16];
  c.setFont(kBody);
  c.setTextColor(live ? kText : kMuted);
  fitText(c, displayId(d, idbuf, sizeof(idbuf)), 14, y + 4, kW - 14 - 56);

  ageStr(now - d.last_seen_ms, age, sizeof(age));
  signalBars(c, kW - 52, y + 6, d.rssi, live ? kTeal : kDim);
  c.setFont(kSmall);
  c.setTextColor(live ? kMuted : kDim);
  c.drawString(age, kW - 10 - c.textWidth(age), y + 7);

  c.setTextColor(accent);
  const char* label = statusLabel(d);
  c.drawString(label, 14, y + 22);
  if (d.s.location_valid) {
    bool agl;
    feet(altitudeM(d.s, &agl), a, sizeof(a));
    mph(d.s.speed_h, s, sizeof(s));
    char line[40];
    snprintf(line, sizeof(line), "%s up  %s", a, s);
    c.setTextColor(live ? kText : kDim);
    c.drawString(line, kW - 10 - c.textWidth(line), y + 22);
  } else if (d.s.basic_valid) {
    c.setTextColor(live ? kMuted : kDim);
    const char* type = odid::uaTypeName(d.s.ua_type);
    c.drawString(type, kW - 10 - c.textWidth(type), y + 22);
  }
}

void tile(Canvas& c, int x, int y, int w, int h, const char* label, const char* value,
          uint32_t color) {
  c.fillRoundRect(x, y, w, h, 3, kPanel);
  c.setFont(kSmall);
  c.setTextColor(kMuted);
  c.drawString(label, x + 5, y + 4);
  c.setFont(kBody);
  c.setTextColor(color);
  fitText(c, value, x + 5, y + 13, w - 8);
}

void pageDots(Canvas& c, int page) {
  for (int i = 0; i < kDetailPages; i++) {
    const int x = kW / 2 - (kDetailPages - 1) * 5 + i * 10;
    if (i == page) {
      c.fillCircle(x, kH - kFooterH - 4, 2, kOrange);
    } else {
      c.drawCircle(x, kH - kFooterH - 4, 2, kDim);
    }
  }
}

void coords(char* out, size_t n, double lat, double lon) {
  if (isnan(lat) || isnan(lon) || (lat == 0 && lon == 0)) {
    snprintf(out, n, "not sent");
  } else {
    snprintf(out, n, "%.5f, %.5f", lat, lon);
  }
}

void detailFlight(Canvas& c, const Drone& d, uint32_t now) {
  const odid::State& s = d.s;
  const bool live = fresh(d, now);
  const uint32_t val = live ? kText : kMuted;
  char a[24], b[40];
  const int x0 = 3, w = (kW - 9) / 2, h = 31, gap = 3;
  int y = kBodyY + 3;

  tile(c, x0, y, w, h, "STATUS", statusLabel(d), statusColor(d, now));
  ageStr(now - d.last_seen_ms, a, sizeof(a));
  snprintf(b, sizeof(b), "%s ago", a);
  tile(c, x0 + w + gap, y, w, h, "LAST HEARD", b, live ? kTeal : kOrange);
  y += h + gap;

  bool agl = false;
  feet(altitudeM(s, &agl), a, sizeof(a));
  tile(c, x0, y, w, h, agl ? "HEIGHT (TAKEOFF)" : "ALTITUDE", a, val);
  mph(s.speed_h, a, sizeof(a));
  if (!isnan(s.direction)) {
    snprintf(b, sizeof(b), "%s %s", a, compass(s.direction));
  } else {
    snprintf(b, sizeof(b), "%s", a);
  }
  tile(c, x0 + w + gap, y, w, h, "SPEED", b, val);
  y += h + gap;

  // Bottom strip: aircraft type, link and signal.
  c.fillRoundRect(x0, y, kW - 6, 24, 3, kPanel);
  c.setFont(kSmall);
  c.setTextColor(kMuted);
  c.drawString(s.basic_valid ? odid::uaTypeName(s.ua_type) : "type unknown", x0 + 5, y + 4);
  c.drawString(via(d), x0 + 5, y + 14);
  snprintf(a, sizeof(a), "%d dBm", d.rssi);
  c.setTextColor(val);
  c.drawString(a, kW - 8 - c.textWidth(a), y + 14);
  signalBars(c, kW - 25, y + 2, d.rssi, live ? kTeal : kDim);
}

void field(Canvas& c, int& y, const char* label, const char* value, uint32_t color) {
  c.setFont(kSmall);
  c.setTextColor(kMuted);
  c.drawString(label, 6, y + 4);
  c.setTextColor(color);
  fitText(c, value, 66, y + 4, kW - 72);
  y += 13;
  c.drawFastHLine(6, y - 1, kW - 12, kLine);
}

void detailInfo(Canvas& c, const Drone& d, uint32_t now) {
  const odid::State& s = d.s;
  const uint32_t val = fresh(d, now) ? kText : kMuted;
  char buf[32];
  int y = kBodyY + 1;
  coords(buf, sizeof(buf), s.lat, s.lon);
  field(c, y, "Drone at", buf, val);
  coords(buf, sizeof(buf), s.op_lat, s.op_lon);
  field(c, y, "Pilot at", buf, s.system_valid ? kOrange : kMuted);
  field(c, y, "Operator", s.operator_id[0] ? s.operator_id : "not sent", val);
  field(c, y, "Says", s.self_id[0] ? s.self_id : "not sent", val);
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", d.mac[0], d.mac[1], d.mac[2],
           d.mac[3], d.mac[4], d.mac[5]);
  field(c, y, "Radio MAC", buf, val);
  snprintf(buf, sizeof(buf), "%lu", (unsigned long)d.msg_count);
  field(c, y, "Messages", buf, val);
}

}  // namespace

void drawBoot(Canvas& c, Step sd, Step radio, const char* radio_fail, const char* radio_detail) {
  char radio_note[40];
  snprintf(radio_note, sizeof(radio_note), "%s failed", radio_fail && radio_fail[0] ? radio_fail : "radio");
  c.fillScreen(kBg);
  c.setFont(&fonts::FreeSansBold12pt7b);
  c.setTextColor(kOrange);
  c.drawString("DRONE LOG", 14, 14);
  c.setFont(kSmall);
  c.setTextColor(kMuted);
  c.drawString("Remote ID receiver - listen only", 15, 40);

  struct Row {
    const char* name;
    Step step;
    const char* ok;
    const char* fail;
  };
  const Row rows[] = {
      {"Screen", Step::kOk, "ready", ""},
      {"SD card", sd, "ready", "none - not logging"},
      {"Radio", radio, "listening", radio_note},
  };
  int y = 62;
  for (const Row& r : rows) {
    uint32_t col = kDim;
    const char* note = "";
    switch (r.step) {
      case Step::kWaiting: col = kDim; note = ""; break;
      case Step::kRunning: col = kTeal; note = "starting..."; break;
      case Step::kOk: col = kGreen; note = r.ok; break;
      case Step::kFailed: col = kOrange; note = r.fail; break;
    }
    if (r.step == Step::kOk) {
      c.fillCircle(21, y + 7, 5, col);
    } else {
      c.drawCircle(21, y + 7, 5, col);
      if (r.step == Step::kFailed) c.fillCircle(21, y + 7, 2, col);
    }
    c.setFont(kBody);
    c.setTextColor(r.step == Step::kWaiting ? kDim : kText);
    c.drawString(r.name, 34, y);
    c.setFont(kSmall);
    c.setTextColor(col);
    c.drawString(note, 110, y + 4);
    y += 21;
  }
  if (radio == Step::kFailed && radio_detail && radio_detail[0]) {
    c.setTextColor(kDim);
    c.drawString(radio_detail, 34, y - 6);
  }
}

void drawList(Canvas& c, const Status& st, Drone* const* list, int n, int selected,
              uint32_t now) {
  c.fillScreen(kBg);
  char title[24];
  if (n == 0) {
    snprintf(title, sizeof(title), "DRONE LOG");
  } else {
    snprintf(title, sizeof(title), "%d DRONE%s", n, n == 1 ? "" : "S");
  }
  header(c, st, title, kOrange);

  char right[16];
  snprintf(right, sizeof(right), "ch%u %s", st.channel, st.hopping ? "scan" : "lock");
  if (n == 0) {
    emptyState(c, st, now);
    const Key keys[] = {{"H", "scan/lock channel"}};
    footer(c, keys, st.keys ? 1 : 0, right);
    return;
  }

  const int first = selected >= kListRows ? selected - kListRows + 1 : 0;
  for (int r = 0; r < kListRows && first + r < n; r++) {
    listRow(c, *list[first + r], kBodyY + r * kRowH, first + r == selected, now);
  }
  if (n > kListRows) {  // scroll position
    const int track = kBodyH - 8;
    const int th = track * kListRows / n;
    const int ty = kBodyY + 4 + (track - th) * first / (n - kListRows);
    c.fillRect(kW - 2, ty, 2, th, kDim);
  }
  const Key keys[] = {{";.", "pick"}, {"OK", "details"}, {"C", "clear"}};
  footer(c, keys, st.keys ? 3 : 0, right);
}

int listIndexAt(int y, int selected, int n) {
  if (y < kBodyY || y >= kBodyY + kListRows * kRowH) return -1;
  const int first = selected >= kListRows ? selected - kListRows + 1 : 0;
  const int i = first + (y - kBodyY) / kRowH;
  return i < n ? i : -1;
}

void drawDetail(Canvas& c, const Status& st, const Drone& d, int index, int n, int page,
                uint32_t now) {
  c.fillScreen(kBg);
  char idbuf[24];
  c.fillRect(0, 0, kW, kHeaderH, kPanel);
  c.drawFastHLine(0, kHeaderH - 1, kW, kLine);
  c.setFont(kSmall);
  char pos[24];
  snprintf(pos, sizeof(pos), "%d/%d", index + 1, n);
  const int pw = c.textWidth(pos) + 8;
  c.fillRoundRect(kW - 4 - pw, 3, pw, 12, 3, kPanelHi);
  c.setTextColor(kText);
  c.drawString(pos, kW - pw, 5);
  c.setFont(kBody);
  c.setTextColor(statusColor(d, now) == kDim ? kMuted : kOrange);
  fitText(c, displayId(d, idbuf, sizeof(idbuf)), 5, 1, kW - 14 - pw);

  if (page == 0) {
    detailFlight(c, d, now);
  } else {
    detailInfo(c, d, now);
  }
  pageDots(c, page);
  const Key keys[] = {{",/", "page"}, {";.", "drone"}, {"ESC", "back"}};
  footer(c, keys, st.keys ? 3 : 0, nullptr);
}

void drawToast(Canvas& c, const char* text) {
  c.setFont(kBody);
  const int w = c.textWidth(text) + 20;
  const int x = (kW - w) / 2, y = kH - kFooterH - 26;
  c.fillRoundRect(x, y, w, 22, 6, kPanelHi);
  c.drawRoundRect(x, y, w, 22, 6, kTeal);
  c.setTextColor(kText);
  c.drawString(text, x + 10, y + 3);
}

void drawDaily(Canvas& c, const Status& st, const Daily& d, int page, int scroll, const char* note) {
  c.fillScreen(kBg);
  header(c, st, page == 0 ? "CHANGES" : "SAME SPOT", kOrange);
  const int y0 = kBodyY + 3;

  if (!d.valid) {
    c.setFont(kBody);
    c.setTextColor(kText);
    c.drawString("No daily copy yet", 8, y0 + 8);
    c.setFont(kSmall);
    c.setTextColor(kMuted);
    c.drawString("Tap SYNC to download it. For WiFi,", 8, y0 + 32);
    c.drawString("put wifi.txt on the SD card:", 8, y0 + 44);
    c.drawString("line 1 network name, line 2 password", 8, y0 + 56);
    footer(c, nullptr, 0, note);
    return;
  }

  // Summary line: dates and the three counts.
  char buf[64];
  c.setFont(kSmall);
  c.setTextColor(kMuted);
  if (d.previous[0]) {
    snprintf(buf, sizeof(buf), "%s vs %s, %lu missions", d.date + 5, d.previous + 5,
             (unsigned long)d.total);
  } else {
    snprintf(buf, sizeof(buf), "%s, %lu missions (first copy)", d.date, (unsigned long)d.total);
  }
  c.drawString(buf, 5, y0);

  if (page == 0) {
    int x = 5;
    const struct {
      char sign;
      uint32_t n;
      uint32_t col;
      const char* label;
    } counts[] = {{'+', d.added, kGreen, "added"}, {'~', d.changed, kOrange, "changed"},
                  {'-', d.removed, kRed, "removed"}};
    for (const auto& k : counts) {
      snprintf(buf, sizeof(buf), "%c%lu %s", k.sign, (unsigned long)k.n, k.label);
      const int w = c.textWidth(buf) + 8;
      c.fillRoundRect(x, y0 + 11, w, 12, 3, k.n ? k.col : kPanelHi);
      c.setTextColor(k.n ? kBg : kMuted);
      c.drawString(buf, x + 4, y0 + 13);
      x += w + 4;
    }
    int y = y0 + 27;
    if (d.n_items == 0) {
      c.setTextColor(kDim);
      c.drawString(d.previous[0] ? "No changes since the day before." : "Nothing to compare yet.", 5, y);
    }
    for (int r = 0, i = scroll; r < kDailyRows && i < d.n_items; r++, i++, y += 10) {
      const DailyItem& it = d.items[i];
      const uint32_t col = it.kind == '+' ? kGreen : (it.kind == '-' ? kRed : kOrange);
      c.setTextColor(col);
      char k[2] = {it.kind, 0};
      c.drawString(k, 5, y);
      c.setTextColor(kText);
      if (it.kind == '~' && it.fields[0]) {
        snprintf(buf, sizeof(buf), "%s [%s]", it.what, it.fields);
        fitText(c, buf, 14, y, kW - 18);
      } else {
        fitText(c, it.what, 14, y, kW - 18);
      }
    }
    if (d.more && scroll + kDailyRows >= d.n_items) {
      snprintf(buf, sizeof(buf), "+%lu more in the full report", (unsigned long)d.more);
      c.setTextColor(kDim);
      c.drawString(buf, 14, y0 + 27 + kDailyRows * 10);
    }
  } else {
    int y = y0 + 12;
    c.setTextColor(kDim);
    c.drawString("missions  days  newest       place", 5, y);
    y += 11;
    if (d.n_spots == 0) {
      c.setTextColor(kDim);
      c.drawString("No place has more than one mission.", 5, y);
    }
    for (int r = 0, i = scroll; r < kDailyRows && i < d.n_spots; r++, i++, y += 11) {
      const DailySpot& sp = d.spots[i];
      snprintf(buf, sizeof(buf), "%u", sp.missions);
      c.setTextColor(kOrange);
      c.drawString(buf, 5, y);
      if (sp.days == 1) {
        snprintf(buf, sizeof(buf), "same day %s", sp.last);
      } else {
        snprintf(buf, sizeof(buf), "%u days %s", sp.days, sp.last);
      }
      c.setTextColor(kText);
      c.drawString(buf, 32, y);
      c.setTextColor(kMuted);
      c.drawString(sp.at, kW - 4 - c.textWidth(sp.at), y);
    }
  }
  pageDots(c, page);
  footer(c, nullptr, 0, note);
}

}  // namespace ui
