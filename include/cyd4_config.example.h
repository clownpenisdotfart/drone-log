// Optional. The easier way to give the 4" CYD a WiFi network is a file named
// wifi.txt in the SD card's top folder: network name on line 1, password on
// line 2. That works with the ready-made .bin files. Settings here are only
// used when there is no wifi.txt; copy to include/cyd4_config.h (git-ignored).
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
