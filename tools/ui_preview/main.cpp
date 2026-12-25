// Renders the Cardputer screens to PPM files on a desktop, using the real
// M5GFX drawing code with sample drones. See build.sh.

#include <stdio.h>
#include <string.h>

#include "../../src/ui.h"

namespace {

void save(ui::Canvas& cv, const char* name) {
  char path[128];
  snprintf(path, sizeof(path), "out/%s.ppm", name);
  FILE* f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6 %d %d 255\n", ui::kW, ui::kH);
  for (int y = 0; y < ui::kH; y++) {
    for (int x = 0; x < ui::kW; x++) {
      const uint32_t c = cv.readPixel(x, y);  // RGB565
      const unsigned char p[3] = {(unsigned char)(((c >> 11) & 31) * 255 / 31),
                                  (unsigned char)(((c >> 5) & 63) * 255 / 63),
                                  (unsigned char)((c & 31) * 255 / 31)};
      fwrite(p, 1, 3, f);
    }
  }
  fclose(f);
}

Drone make(const char* id, int8_t rssi, uint32_t last_seen, uint8_t status, float height_m,
           float speed, float dir, uint8_t transports) {
  Drone d;
  d.used = true;
  static uint8_t n = 0x10;
  const uint8_t mac[6] = {0x60, 0x60, 0x1F, 0x3A, 0x9C, n++};
  memcpy(d.mac, mac, 6);
  d.rssi = rssi;
  d.last_seen_ms = last_seen;
  d.transports = transports;
  d.msg_count = 412;
  d.s.basic_valid = true;
  d.s.ua_type = 2;
  d.s.id_type = 1;
  strncpy(d.s.uas_id, id, sizeof(d.s.uas_id) - 1);
  if (status != 0xFF) {
    d.s.location_valid = true;
    d.s.status = status;
    d.s.lat = 35.22714;
    d.s.lon = -80.84313;
    d.s.height = height_m;
    d.s.alt_geo = height_m + 230;
    d.s.speed_h = speed;
    d.s.direction = dir;
  }
  return d;
}

}  // namespace

int main() {
  ui::Canvas c;
  c.setColorDepth(16);
  c.createSprite(ui::kW, ui::kH);
  const uint32_t now = 600000;

  ui::drawBoot(c, ui::Step::kOk, ui::Step::kRunning);
  save(c, "1-boot");

  ui::Status st;
  st.radio_ok = true;
  st.sd_ok = true;
  st.sd_rows = 1284;
  st.channel = 6;
  st.hopping = true;

  ui::drawList(c, st, nullptr, 0, 0, now - 700);
  save(c, "2-listening");

  const uint8_t wifi = 1 << rx::kWifiBeacon, ble = 1 << rx::kBle;
  Drone a = make("1581F5FKD229400B72C1", -58, now - 1000, 2, 118, 8.1f, 47, wifi | ble);
  a.s.system_valid = true;
  a.s.op_lat = 35.22571;
  a.s.op_lon = -80.84455;
  strcpy(a.s.operator_id, "FA3ABCD1234567");
  strcpy(a.s.self_id, "Inspection flight");
  Drone b = make("SKYDIO-X10-04412", -77, now - 4000, 1, 0, 0, NAN, ble);
  Drone d3 = make("", -85, now - 2000, 0xFF, 0, 0, 0, ble);
  Drone d4 = make("1668B9A0C77E3F21", -91, now - 95000, 2, 61, 4.4f, 200, wifi);
  Drone* list[] = {&a, &b, &d3, &d4};
  st.count = 4;

  ui::drawList(c, st, list, 4, 0, now);
  save(c, "3-list");
  ui::drawDetail(c, st, a, 0, 4, 0, now);
  save(c, "4-detail-flight");
  ui::drawDetail(c, st, a, 0, 4, 1, now);
  save(c, "5-detail-info");
  ui::drawList(c, st, list, 4, 1, now);
  ui::drawToast(c, "Locked to channel 6");
  save(c, "6-toast");
  st.sd_ok = false;
  ui::drawList(c, st, list, 4, 3, now);
  save(c, "7-no-sd-stale");

  // 4" CYD: same screens without the Cardputer key hints.
  st.sd_ok = true;
  st.keys = false;
  ui::drawList(c, st, list, 4, 0, now);
  save(c, "8-cyd4-list");
  ui::drawDetail(c, st, a, 0, 4, 0, now);
  save(c, "9-cyd4-detail");

  // 4" CYD DAILY screen, with the real spots and sample changes.
  ui::Daily dl;
  ui::drawDaily(c, st, dl, 0, 0, "WiFi not set");
  save(c, "10-cyd4-daily-empty");
  dl.valid = true;
  strcpy(dl.date, "2026-12-26");
  strcpy(dl.previous, "2026-12-25");
  dl.total = 3271;
  dl.added = 4;
  dl.changed = 1;
  dl.removed = 1;
  const ui::DailyItem items[] = {
      {'+', "26-12-22 21:14 x2 2026-00071233", ""},
      {'+', "26-12-22 23:02    F7QX2", ""},
      {'+', "26-12-23  1:47    2026-00071301", ""},
      {'+', "26-12-23  9:43    2026-00071388", ""},
      {'~', "22-08-10 17:47    2022-00047077", "FlightHours"},
      {'-', "22-09-13 20:35    2022-00054912", ""},
  };
  for (const auto& it : items) dl.items[dl.n_items++] = it;
  const ui::DailySpot spots[] = {{580, 138, "44.061,-121.311", "26-12-15"},
                                 {459, 182, "44.056,-121.286", "26-12-15"},
                                 {53, 26, "44.057,-121.312", "25-02-11"},
                                 {23, 16, "44.055,-121.285", "26-11-30"},
                                 {20, 1, "44.076,-121.261", "25-09-29"},
                                 {18, 2, "44.312,-121.143", "24-11-25"}};
  for (const auto& sp : spots) dl.spots[dl.n_spots++] = sp;
  ui::drawDaily(c, st, dl, 0, 0, "synced 12-26");
  save(c, "11-cyd4-daily");
  ui::drawDaily(c, st, dl, 1, 0, "synced 12-26");
  save(c, "12-cyd4-same-spot");
  return 0;
}
