// Screen drawing for the Cardputer build: boot checklist, drone list, detail
// pages and toasts on a 240x135 canvas. Kept free of Arduino and radio code so
// tools/ui_preview can render the same screens on a desktop.

#pragma once

#include <stdint.h>

#ifdef UI_HOST_PREVIEW
#define LGFX_USE_V1
#include <lgfx/v1/LGFXBase.hpp>
#include <lgfx/v1/LGFX_Sprite.hpp>
#elif defined(UI_LOVYANGFX)
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#else
#include <M5GFX.h>
#endif

#include "drones.h"

namespace ui {

using Canvas = lgfx::LGFX_Sprite;

constexpr int kW = 240;
constexpr int kH = 135;
constexpr int kListRows = 3;
constexpr int kDetailPages = 2;
constexpr uint32_t kStaleMs = 30 * 1000;  // dim a drone not heard for this long

struct Status {
  bool radio_ok = false;
  bool sd_ok = false;
  uint32_t sd_rows = 0;
  uint8_t channel = 6;
  bool hopping = true;
  int count = 0;
  bool keys = true;  // show Cardputer key hints in the footer
};

enum class Step : uint8_t { kWaiting, kRunning, kOk, kFailed };

// Startup checklist, redrawn as each step finishes so a hang shows where.
// `radio_fail` names what failed, e.g. "Bluetooth".
void drawBoot(Canvas& c, Step sd, Step radio, const char* radio_fail = nullptr,
              const char* radio_detail = nullptr);

// Main screen: drones heard, most recent first, `selected` highlighted.
void drawList(Canvas& c, const Status& st, Drone* const* list, int n, int selected, uint32_t now);

// Which list entry is drawn at canvas row `y` (for touch), or -1.
int listIndexAt(int y, int selected, int n);

// One drone, `page` 0 (flight) or 1 (location and IDs).
void drawDetail(Canvas& c, const Status& st, const Drone& d, int index, int n, int page,
                uint32_t now);

// Short message over the bottom of the current screen.
void drawToast(Canvas& c, const char* text);

// Daily summary of the Bend Police drone flight dataset (4" CYD): what changed
// since the previous day's copy, and the places with more than one mission.
struct DailyItem {
  char kind;     // '+' added, '~' changed, '-' removed
  char what[61];  // "26-09-16 17:27    2026-00051529" (date, start, x flights, case)
  char fields[41];  // changed fields, for '~'
};
struct DailySpot {
  uint16_t missions;
  uint16_t days;
  char at[24];    // "44.061,-121.311"
  char last[11];  // newest date there, "26-12-15"
};
struct Daily {
  bool valid = false;
  char date[16] = "";
  char previous[16] = "";
  uint32_t total = 0, added = 0, changed = 0, removed = 0, more = 0;
  static constexpr int kMaxItems = 40;
  static constexpr int kMaxSpots = 10;
  DailyItem items[kMaxItems];
  int n_items = 0;
  DailySpot spots[kMaxSpots];
  int n_spots = 0;
};
constexpr int kDailyPages = 2;
constexpr int kDailyRows = 6;

// `page` 0 lists the changes, 1 the busiest spots; `scroll` is the first row.
// `note` is the sync status shown in the footer.
void drawDaily(Canvas& c, const Status& st, const Daily& d, int page, int scroll, const char* note);

}  // namespace ui
