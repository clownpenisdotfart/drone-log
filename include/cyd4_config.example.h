// Copy to include/cyd4_config.h (git-ignored) and fill in so the 4" CYD can
// download the daily drone flight summary. With CYD4_WIFI_SSID left empty the
// DAILY screen only shows the last copy saved on the SD card.
#pragma once

// Network the CYD joins briefly to download the summary.
#define CYD4_WIFI_SSID ""
#define CYD4_WIFI_PASSWORD ""

// Written once a day by .github/workflows/daily-snapshot.yml.
#define CYD4_DAILY_URL \
  "https://raw.githubusercontent.com/clownpenisdotfart/drone-log/snapshots/latest.json"

// Hours between automatic checks. A new file is saved to SD only when the
// summary's date is new, so checking more often than daily is harmless.
#define CYD4_DAILY_CHECK_HOURS 6
