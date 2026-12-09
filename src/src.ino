#include "RuntimeTiming.h"
#include "BenchDiagnostics.h"
#include "configs.h"
#include "BatteryInterface.h"
#include "BleFixTrial.h"
#include "Buffer.h"
#include "settings.h"
#include "display.h"
#include <freertos/timers.h>
#include "GpsInterface.h"
#include "SDInterface.h"
#include "Switches.h"
#include "WiFiOps.h"
#include "utils.h"
#include "ui.h"
#include "logger.h"
#include "freertos/semphr.h"
#ifdef HAS_T_DONGLE_LED
  #include <APA102.h>
#endif

Buffer buffer;
Settings settings;
GpsInterface gps;
BatteryInterface battery;
WiFiOps wifi_ops;
Utils utils;
UI ui_obj;
bool g_force_display_redraw = false;
SPIClass sharedSPI(SPI);

#ifdef HAS_T_DONGLE_LED
APA102<T_DONGLE_LED_DATA_PIN, T_DONGLE_LED_CLOCK_PIN> t_dongle_led;

void restoreTDongleSpi() {
  // APA102 bit-banging changes the shared pins to GPIO outputs. Fully restart
  // the hardware SPI peripheral so TFT and SD traffic owns GPIO2/GPIO6 again.
  sharedSPI.end();
  sharedSPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI);
}

void writeTDongleLed(bool scanning) {
  const uint8_t brightness = scanning ? 10 : 0;
  t_dongle_led.startFrame();
  t_dongle_led.sendColor(0, 0, scanning ? 255 : 0, brightness);
  t_dongle_led.endFrame(1);

  // APA102 has no chip-select, so normal TFT/SD traffic can alter its state.
  // Reassert it last, then immediately return the shared pins to hardware SPI.
  restoreTDongleSpi();
}
#endif

Display display = Display(&sharedSPI, TFT_CS, TFT_DC, TFT_RST);
SDInterface sd_obj = SDInterface(&sharedSPI, SD_CS);

Switches u_btn = Switches(U_BTN, 1000, U_PULL);
Switches d_btn = Switches(D_BTN, 1000, D_PULL);
Switches c_btn = Switches(C_BTN, 1000, C_PULL);

static void sampleWardriveButtons(TimerHandle_t) {
  u_btn.sample();
  d_btn.sample();
  c_btn.sample();
}

void setup() {
  Serial.begin(115200);

  while (!Serial)
    delay(10);

#if defined(C5_WARDRIVER) && !defined(C5_BENCH_MODE)
  Serial.println("C5 Wardriver normal application");
#endif

  // Do SPI stuff first
  sharedSPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI);

  // Give SPI some time I guess
  delay(100);

  // Init the display before SD
  display.begin();

  // Give SD some time
  delay(100);

  // Show us IDF information
  Logger::log(STD_MSG, "ESP-IDF version is: " + String(esp_get_idf_version()));

  #ifdef HAS_ACTIVITY_LED
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);
  #endif

  // Load settings
#ifdef C5_BENCH_MODE
  Bench::begin();
#endif
  if (!settings.begin()) {
    Serial.println("SETTINGS HALTED: unable to load supported settings; SPIFFS left intact");
    display.tft->println("Settings unavailable");
    display.tft->println("SPIFFS preserved");
    while (true) { delay(1000); }
  }
  Logger::log(GUD_MSG, "Current settings format supported");

  if (!buffer.ensureAllocated())
    Logger::log(WARN_MSG, "Insufficient memory for log buffers");

  // Init SD Card
  if(!sd_obj.initSD())
    Logger::log(WARN_MSG, "SD Card NOT Supported");

  // Check for firmware updates now
  Logger::log(STD_MSG, "Checking for firmware updates...");
#ifndef C5_BENCH_MODE
  sd_obj.runUpdate();
#endif

  // Enable SD debug logging if setting is on
  Logger::enableSDLog(settings.loadSetting<bool>(DEBUG_LOG_NAME));

  // Init battery
  battery.RunSetup();
  battery.battery_level = battery.getBatteryLevel();

  ui_obj.begin();

  // Keep the USB serial console available throughout the blocking admin window.
  // On ESP32-C5, starting the GPS UART first can disrupt console input before a
  // serial `wardrive` or `mode core` bypass reaches WiFiOps::begin().
  // Init wifi and bluetooth
  const bool wifiPrepared = wifi_ops.begin(c_btn.justPressed());

  // Capture taps even when the foreground loop is busy with radio or SD I/O.
  static StaticTimer_t buttonTimerStorage;
  TimerHandle_t buttonTimer = xTimerCreateStatic("buttons", pdMS_TO_TICKS(10), pdTRUE,
                                                 nullptr, sampleWardriveButtons, &buttonTimerStorage);
  u_btn.primeSample();
  d_btn.primeSample();
  c_btn.primeSample();
  if (buttonTimer) {
    Switches::setCapture(true);
    if (xTimerStart(buttonTimer, portMAX_DELAY) != pdPASS) Switches::setCapture(false);
  }

  // Init GPS only after admin mode has exited.
  BleFixTrial::begin(wifi_ops.run_mode == CORE_MODE && sd_obj.supported);
  gps.begin();

  gps.main();
  BleFixTrial::observeFix(gps.getFixStatus(), gps.getNumSats());
  BleFixTrial::service();
  if (wifiPrepared && wifi_ops.finishStartup())
    Logger::log(GUD_MSG, "Initialization complete!");
  else
    Logger::log(WARN_MSG, "Collection initialization pending or failed; see mode status");

  #ifdef HAS_T_DONGLE_LED
    // Latch idle/off once, then immediately return GPIO2/GPIO6 to SPI.
    writeTDongleLed(false);
  #endif
}

static void writeCoreBatch(void* completion) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    buffer.service();
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(completion));
  }
}

static void serviceBufferedLogs(bool core) {
  static TaskHandle_t writer = nullptr;
  if (!core && writer) {
    vTaskDelete(writer);
    writer = nullptr;
  }
  if (!core || !buffer.reliableIoDue()) {
    buffer.service();
    return;
  }
  static StaticSemaphore_t storage;
  static SemaphoreHandle_t finished = xSemaphoreCreateBinaryStatic(&storage);
  if (!writer && xTaskCreate(writeCoreBatch, "coreSD", 5120, finished, 1, &writer) != pdPASS) {
    buffer.service();
    return;
  }
  // Only the writer touches the buffer or SPI until this completion is taken.
  xTaskNotifyGive(writer);
  while (xSemaphoreTake(finished, 1) != pdTRUE)
    wifi_ops.serviceCoreRepliesDuringWrite();
#ifdef C5_BENCH_MODE
  static UBaseType_t previousFree = UINT32_MAX;
  const UBaseType_t freeStack = uxTaskGetStackHighWaterMark(writer);
  if (freeStack < previousFree) {
    previousFree = freeStack;
    Serial.printf("BENCH Core SD worker minimum free stack=%u\n", unsigned(freeStack));
  }
#endif
}

void loop() {
  // Take current time of this loop for functions
  uint32_t currentTime = millis();

  const bool measureCore = wifi_ops.run_mode == CORE_MODE;
  if (measureCore) RuntimeTiming::report(currentTime);
  RuntimeTiming::Scope loopTiming(RuntimeTiming::Loop, measureCore);

  // Refresh all functions
  { RuntimeTiming::Scope timing(RuntimeTiming::Wifi, measureCore); wifi_ops.main(currentTime, ui_obj.stat_display_mode == SD_FILES); }
  { RuntimeTiming::Scope timing(RuntimeTiming::Settings, measureCore); settings.main(currentTime); }
  { RuntimeTiming::Scope timing(RuntimeTiming::Battery, measureCore); battery.main(currentTime); }
  { RuntimeTiming::Scope timing(RuntimeTiming::Gps, measureCore); gps.main(); }
  BleFixTrial::observeFix(gps.getFixStatus(), gps.getNumSats());
  BleFixTrial::service();
  { RuntimeTiming::Scope timing(RuntimeTiming::Sd, measureCore); sd_obj.main(); }
  { RuntimeTiming::Scope timing(RuntimeTiming::Buffer, measureCore); serviceBufferedLogs(wifi_ops.run_mode == CORE_MODE); }
  { RuntimeTiming::Scope timing(RuntimeTiming::Ui, measureCore); ui_obj.main(currentTime); }
  { RuntimeTiming::Scope timing(RuntimeTiming::Bench, measureCore); Bench::poll(currentTime); }

  // Solo or Core modes
  if ((gps.getFixStatus()) && (sd_obj.supported) && (ui_obj.stat_display_mode != SD_FILES))
    wifi_ops.setCurrentScanMode(WIFI_WARDRIVING);
  // Nodes
  else if ((wifi_ops.run_mode == NODE_MODE) && (wifi_ops.getNodeReady())) {
    wifi_ops.setCurrentScanMode(WIFI_WARDRIVING);
    #ifdef HAS_ACTIVITY_LED
      digitalWrite(LED_PIN, HIGH);
    #endif
  }
  else {
    wifi_ops.setCurrentScanMode(WIFI_STANDBY);
    if (wifi_ops.run_mode == NODE_MODE) {
      #ifdef HAS_ACTIVITY_LED
        digitalWrite(LED_PIN, LOW);
      #endif
    }
  }

  #ifdef HAS_T_DONGLE_LED
    // TFT and SD traffic can also clock the chip-select-less APA102. Reassert
    // its intended state last; writeTDongleLed() immediately restores SPI.
    writeTDongleLed(wifi_ops.getCurrentScanMode() == WIFI_WARDRIVING);
  #endif
}
