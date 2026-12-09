#ifndef configs_h
#define configs_h

// Pins used:

/*
1 BTN
2 SPI
4 BAT I2C
5 BAT I2C
6 SPI
7 SPI
8 BTN
9 BTN
10 SD CS
13 GPS UART
14 GPS UART
23 TFT
24 TFT
27 TFT
28 ACT LED
*/

#if defined(T_DONGLE_C5)
  #define DEVICE_NAME "C5 Wardriver T-Dongle"
  #define SINGLE_NAV_BUTTON
#else
  #define JCMK_HOST_BOARD
  #define DEVICE_NAME "JCMK C5 Wardriver"
#endif

//// Firmware info stuff
#define FIRMWARE_VERSION "v2.5.2"

//// Role stuff
#define SOLO
// #define CORE
// #define NODE

#if !defined(SOLO) && !defined(CORE) && !defined(NODE)
  #error "Define exactly one role: SOLO, CORE, or NODE"
#endif
#if defined(SOLO) && defined(CORE) && defined(NODE)
  #error "Define exactly one role: SOLO, CORE, or NODE"
#elif defined(SOLO) && defined(CORE)
  #error "Define exactly one role: SOLO, CORE, or NODE"
#elif defined(CORE) && defined(NODE)
  #error "Define exactly one role: SOLO, CORE, or NODE"
#elif defined(SOLO) && defined(NODE)
  #error "Define exactly one role: SOLO, CORE, or NODE"
#endif

#define SOLO_MODE 1
#define NODE_MODE 2
#define CORE_MODE 3

#define ENOW_KEY_MAX_LEN 32
#define ENOW_TEXT_MAX    200

//// BLE stuff
#define BLE_SCAN_DURATION   1 * 500 // 0.5 second


//// LED stuff
#ifdef T_DONGLE_C5
  #define HAS_T_DONGLE_LED
  #define T_DONGLE_LED_DATA_PIN  2
  #define T_DONGLE_LED_CLOCK_PIN 6
#else
  #define HAS_ACTIVITY_LED
  #define LED_PIN 28
#endif


//// Display stuff
#ifdef T_DONGLE_C5
  #define ON  LOW
  #define OFF HIGH
#else
  #define ON  HIGH
  #define OFF LOW
#endif

#define TFT_HEIGHT 80
#define TFT_WIDTH  160

#define TFT_SPI_SPEED 27000000

#ifdef T_DONGLE_C5
  #define TFT_CS   10
  #define TFT_DC   3
  #define TFT_RST  1
  #define TOUCH_CS -1
  #define TFT_MOSI 2
  #define TFT_SCLK 6
  #define TFT_BL   0
#else
  #define TFT_CS   23
  #define TFT_DC   24
  #define TFT_RST  -1
  #define TOUCH_CS -1
  #define TFT_MOSI 7
  #define TFT_SCLK 6
  #define TFT_BL   27
#endif


//// UI Stuff
#define UI_UPDATE_TIME 5 * 1000 // 1 second

#ifdef T_DONGLE_C5
  #define U_BTN 28
  #define D_BTN -1
  #define C_BTN -1
  #define C_PULL true
  #define U_PULL true
  #define D_PULL true
#else
  #define U_BTN 9
  #define D_BTN 8
  #define C_BTN 1
  #define C_PULL false
  #define U_PULL false
  #define D_PULL false
#endif

#define WEB_PAGE_TIMEOUT 60 * 1000 // 60 seconds
#define TIMER_UPDATE 1 * 1000 // 1 second
#define STATION_CONNECT_TIMEOUT 5 * 1000 // 5 seconds
#define WIFI_CONFIG "/settings.json"
#define LOG_FILE_NAME "wardrive"
#define SETTING_SANITY "t_ssid"

#define SMALL_CHAR_HEIGHT 8


//// Buffer stuff
#define BUF_SIZE 2 * 1024
#define SNAP_LEN 2324


//// Battery stuff
#ifndef T_DONGLE_C5
  #define HAS_BATTERY
  #define I2C_SCL 4
  #define I2C_SDA 5
#endif


//// GPS stuff
#define GPS_SERIAL_INDEX 1
#ifdef T_DONGLE_C5
  #define TX_TO_GPS 11
  #define RX_TO_GPS 12
#else
  #define TX_TO_GPS 13
  #define RX_TO_GPS 14
#endif


//// SD stuff
#define SPI_SCK  6
#ifdef T_DONGLE_C5
  #define SPI_MISO 7
  #define SPI_MOSI 2
  #define SD_CS    23
#else
  #define SPI_MISO 2
  #define SPI_MOSI 7
  #define SD_CS    10
#endif

#define UPDATE_KEY "UpdateFile"

//// Debug log
#define DEBUG_LOG_FILE "/debug.log"


//// Switch stuff



//// Device stuff
#define HAS_PSRAM
#define HAS_GPS
#define HAS_SD


////WiFi stuff
// Per radio. The two reference drives contained up to 230 distinct Wi-Fi
// BSSIDs in 120 seconds. BLE churn stays within a separate fixed bank.
#define mac_history_len 240
#define CHANNEL_TIMER 80
#define SOLO_SCAN_MIN_DWELL_MS 80  // conservative probe-response window
#define SOLO_SCAN_MAX_DWELL_MS 120 // remain longer when an AP responds
#define SOLO_BONUS_CHANNEL_COUNT 8 // 20% bounded exploitation budget per base sweep
#define SOLO_BLE_INTERVAL_MS 4000
#if SOLO_SCAN_MIN_DWELL_MS > SOLO_SCAN_MAX_DWELL_MS
#error "SOLO active-scan minimum dwell cannot exceed maximum dwell"
#endif
#define LOG_ROLL_ENTRIES  10000  // start a new log file after this many entries


// ============================================================
// Chunk 1: Extended feature constants
// ============================================================

//// Geofence stuff
#define MAX_GEOFENCES         5

//// SSID Exclusion stuff
#define MAX_SSID_EXCLUSIONS   10

//// Dock mode stuff
#define DOCK_CONNECT_ATTEMPTS  3
#define DOCK_CONNECT_TIMEOUT   10 * 1000   // 10 seconds per attempt
#define DOCK_SCAN_INTERVAL     30 * 1000   // passive scan every 30s while docked
#define DOCK_DEPART_SCANS      2           // consecutive misses before resuming wardrive
#define DOCK_FAIL_DISPLAY_MS   20 * 1000   // show K1T failure message for 20s
#define STANDBY_SCAN_INTERVAL  30 * 1000   // scan for K1T every 30s while in standby (no GPS)

//// Settings JSON buffer — bumped from 2048 to handle 32 settings entries
#define SETTINGS_JSON_SIZE     4096

// ============================================================
// Chunk 6: Dock mode state constants
// ============================================================
#define DOCK_STATE_NONE       0  // wardriving normally
#define DOCK_STATE_CONNECTING 1  // attempting WiFi connect to trigger SSID
#define DOCK_STATE_UPLOADING  2  // uploading all pending log files
#define DOCK_STATE_MONITORING 3  // watching for trigger SSID departure
#define DOCK_STATE_WAITING    5  // waiting for the STA connection
#define DOCK_STATE_FAILED     4  // connect failed, showing message before resume

#endif
