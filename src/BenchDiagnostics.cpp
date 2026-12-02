#include "BenchDiagnostics.h"
#ifdef C5_BENCH_MODE
#include <atomic>
#include <memory>
#include <new>
#include "BenchCommand.h"
#include "BenchFixture.h"
#include "WiFiOps.h"
#include "ui.h"
#include "esp_ota_ops.h"
#include "esp_heap_caps.h"

extern WiFiOps wifi_ops;
extern Buffer buffer;
extern GpsInterface gps;
extern Display display;
extern UI ui_obj;
namespace Bench {
static std::atomic<uint32_t> coreCallbacks{0};
void coreRxCallback() { coreCallbacks.fetch_add(1, std::memory_order_relaxed); }
static int receiveRegistration = -1;
static int sendRegistration = -1;
void espNowRegistration(int receiveResult, int sendResult) {
  receiveRegistration = receiveResult;
  sendRegistration = sendResult;
}
static std::atomic<uint32_t> txByType[7][2] = {};
void txResult(uint8_t type, bool succeeded) {
  txByType[type <= 6 ? type : 0][succeeded ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
}
static std::atomic<bool> geoBypass{true};
// Main-loop only, one-shot; never persists a role or changes normal firmware.
static bool bleRoleTrigger = false;
static bool wifiRoleTrigger = false;
bool consumeWifiRoleTrigger() {
  const bool armed = wifiRoleTrigger;
  wifiRoleTrigger = false;
  return armed;
}
bool consumeBleRoleTrigger() {
  const bool armed = bleRoleTrigger;
  bleRoleTrigger = false;
  return armed;
}
RTC_NOINIT_ATTR static volatile uint32_t nodeModeRtc[3];
static constexpr uint32_t nodeModeMagic = 0xC5B34C48;
static constexpr bool validNodeMode(uint32_t magic, uint32_t mode, uint32_t inverse) {
  return magic == nodeModeMagic && mode <= 2 && inverse == ~mode;
}
static_assert(validNodeMode(nodeModeMagic, 1, ~1U), "Retain selected mode");
static_assert(!validNodeMode(0, 1, ~1U), "Ignore uninitialized RTC");
static_assert(!validNodeMode(nodeModeMagic, 3, ~3U), "Reject invalid mode");
static_assert(!validNodeMode(nodeModeMagic, 1, ~2U), "Reject incomplete write");
static int restoredNodeMode() {
  return validNodeMode(nodeModeRtc[0], nodeModeRtc[1], nodeModeRtc[2]) ? (int)nodeModeRtc[1] : 0;
}
static std::atomic<int> nodeTestMode{restoredNodeMode()};
static BenchCommand command;
static File readback;
static File firmwareRoot;
static unsigned firmwareBins = 0;
static uint32_t firmwareStarted = 0, firmwareMaxStep = 0;
static void serviceFirmwareInventory() {
  if (!firmwareRoot) return;
  const uint32_t started = millis();
  File entry = firmwareRoot.openNextFile();
  if (entry) {
    const String name = entry.name();
    if (!entry.isDirectory() && name.endsWith(".bin")) {
      ++firmwareBins;
      Serial.printf("BENCH firmware file=%s bytes=%lu\n", name.c_str(), (unsigned long)entry.size());
    }
    entry.close();
  } else {
    firmwareRoot.close();
  }
  const uint32_t elapsed = millis() - started;
  if (elapsed > firmwareMaxStep) firmwareMaxStep = elapsed;
  if (!firmwareRoot) {
    Serial.printf("BENCH firmware files=%u\n", firmwareBins);
    Serial.printf("BENCH firmware elapsed_ms=%lu max_step_ms=%lu\n",
      (unsigned long)(millis() - firmwareStarted), (unsigned long)firmwareMaxStep);
  }
}
static bool fixtureReadback = false;
static BenchFixture::Rows fixtureRows;
RTC_NOINIT_ATTR static volatile uint32_t logFaultRtc[2];
static constexpr uint32_t logFaultMagic = 0xC5F10C31;
bool failLogCreateOnce() {
  const bool fail = logFaultRtc[0] == logFaultMagic && logFaultRtc[1] == ~logFaultMagic;
  logFaultRtc[0] = logFaultRtc[1] = 0;
  if (fail) Serial.printf("BENCH injected log create failure uptime_ms=%lu\n", (unsigned long)millis());
  return fail;
}
static void failLogOnBoot() {
  if (wifi_ops.run_mode != CORE_MODE) { Serial.println("BENCH log fault requires CORE role"); return; }
  buffer.save();
  logFaultRtc[1] = ~logFaultMagic;
  logFaultRtc[0] = logFaultMagic;
  Serial.println("BENCH log fault armed; rebooting Core");
  Serial.flush();
  ESP.restart();
}
static uint32_t readSize, readBytes, readLines;
bool bypassGeofence() { return geoBypass.load(std::memory_order_relaxed); }
int nodeMode() { return nodeTestMode.load(std::memory_order_relaxed); }
static void setNodeMode(int mode) {
  if (wifi_ops.run_mode != NODE_MODE) { Serial.println("BENCH node command requires NODE role"); return; }
  nodeModeRtc[1] = mode;
  nodeModeRtc[2] = ~uint32_t(mode);
  nodeModeRtc[0] = nodeModeMagic;
  Serial.printf("BENCH node mode=%d; rebooting without BLE teardown\n", mode);
  Serial.flush();
  ESP.restart();
}
static void cycleNodeBle() {
  if (wifi_ops.run_mode != NODE_MODE || nodeMode() != 0) {
    Serial.println("BENCH BLE cycle requires NODE scan mode");
    return;
  }
  const bool before = heap_caps_check_integrity_all(true);
  Serial.printf("BENCH BLE cycle before heap_ok=%d\n", before);
  if (!before) return;
  const bool stopped = wifi_ops.deinitBLE() && !NimBLEDevice::isInitialized();
  const bool afterStop = heap_caps_check_integrity_all(true);
  Serial.printf("BENCH BLE cycle stopped=%d heap_ok=%d\n", stopped, afterStop);
  if (!stopped || !afterStop) return;
  const bool restarted = wifi_ops.initBLE() && NimBLEDevice::isInitialized();
  Serial.printf("BENCH BLE cycle restarted=%d heap_ok=%d\n",
    restarted, heap_caps_check_integrity_all(true));
}
// One explicit bench snapshot. Copy names while their owning TCBs are stable;
// resume the scheduler before writing any serial output.
static void lifecycleInventory() {
  struct TaskIdentity { char name[configMAX_TASK_NAME_LEN]; UBaseType_t number; };
  const UBaseType_t capacity = uxTaskGetNumberOfTasks() + 2;
  std::unique_ptr<TaskStatus_t[]> states(new (std::nothrow) TaskStatus_t[capacity]);
  std::unique_ptr<TaskIdentity[]> tasks(new (std::nothrow) TaskIdentity[capacity]);
  if (!states || !tasks) {
    Serial.println("BENCH lifecycle allocation failed");
    return;
  }
  vTaskSuspendAll();
  const UBaseType_t count = uxTaskGetSystemState(states.get(), capacity, nullptr);
  for (UBaseType_t i = 0; i < count; ++i) {
    strlcpy(tasks[i].name, states[i].pcTaskName, sizeof(tasks[i].name));
    tasks[i].number = states[i].xTaskNumber;
  }
  xTaskResumeAll();
  Serial.printf("BENCH lifecycle role=%d tasks=%u\n", wifi_ops.run_mode, unsigned(count));
  for (UBaseType_t i = 0; i < count; ++i)
    Serial.printf("BENCH task id=%u name=%s\n", unsigned(tasks[i].number), tasks[i].name);
  esp_now_peer_info_t peer{};
  unsigned listed = 0;
  esp_err_t rc;
  while ((rc = esp_now_fetch_peer(listed == 0, &peer)) == ESP_OK) {
    if (++listed > ESP_NOW_MAX_TOTAL_PEER_NUM) break;
    const uint8_t* mac = peer.peer_addr;
    Serial.printf("BENCH unicast peer=%02X:%02X:%02X:%02X:%02X:%02X encrypted=%u\n",
      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], unsigned(peer.encrypt));
  }
  Serial.printf("BENCH lifecycle end peers=%u complete=%u\n",
    listed, unsigned(count != 0 && rc == ESP_ERR_ESPNOW_NOT_FOUND));
}

static void status() {
  Serial.printf("BENCH ESP-NOW callback registration rx=%d tx=%d\n", receiveRegistration, sendRegistration);
  Serial.printf("BENCH raw Core callbacks=%lu\n", (unsigned long)coreCallbacks.load(std::memory_order_relaxed));
  Serial.printf("BENCH recovery queued=%lu reopened=%lu stale=%lu overflow=%lu resets=%lu\n",
    (unsigned long)recoveryValue(CompletionQueued), (unsigned long)recoveryValue(CompletionReopened),
    (unsigned long)recoveryValue(CompletionStale), (unsigned long)recoveryValue(CompletionOverflow),
    (unsigned long)recoveryValue(CompletionHistoryReset));
  for (unsigned type = 0; type <= 6; ++type)
    Serial.printf("BENCH tx type=%u ok=%lu fail=%lu\n", type,
      (unsigned long)txByType[type][0].load(std::memory_order_relaxed),
      (unsigned long)txByType[type][1].load(std::memory_order_relaxed));
  wifi_ops.debugBenchAssignment();
  esp_now_peer_num_t peers = {};
  if (esp_now_get_peer_num(&peers) == ESP_OK)
    Serial.printf("BENCH peers total=%d encrypted=%d\n", peers.total_num, peers.encrypt_num);
  uint8_t channel = 0;
  wifi_second_chan_t secondary;
  wifi_band_t band;
  const esp_err_t chResult = esp_wifi_get_channel(&channel, &secondary);
  const esp_err_t bandResult = esp_wifi_get_band(&band);
  Serial.printf("BENCH radio channel=%u band=%d channel_rc=%d band_rc=%d\n",
    channel, bandResult == ESP_OK ? (int)band : -1, chResult, bandResult);
  wifi_ps_type_t powerSave = WIFI_PS_NONE;
  wifi_mode_t mode = WIFI_MODE_NULL;
  wifi_band_mode_t bandMode = WIFI_BAND_MODE_AUTO;
  bool promiscuous = false;
  uint8_t mac[6] = {};
  const esp_err_t psResult = esp_wifi_get_ps(&powerSave);
  const esp_err_t modeResult = esp_wifi_get_mode(&mode);
  const esp_err_t bmResult = esp_wifi_get_band_mode(&bandMode);
  const esp_err_t promResult = esp_wifi_get_promiscuous(&promiscuous);
  const esp_err_t macResult = esp_wifi_get_mac(WIFI_IF_STA, mac);
  Serial.printf("BENCH radio state ps=%d mode=%d band_mode=%d promisc=%u ble=%u rc=%d,%d,%d,%d,%d mac=%02X:%02X:%02X:%02X:%02X:%02X\n",
    (int)powerSave, (int)mode, (int)bandMode, promiscuous,
    NimBLEDevice::isInitialized(), psResult, modeResult, bmResult, promResult, macResult,
    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  Serial.printf("BENCH status admin=bypass geofence=%s gps=%u heap=%u uptime_ms=%lu file=%s\n",
    bypassGeofence() ? "bypass" : "enforce", gps.getFixStatus(), ESP.getFreeHeap(),
    (unsigned long)millis(), buffer.getFileName().c_str());
  // Individual atomic samples; counters continue advancing during this print.
  for (int i = 0; i < Count; ++i)
    Serial.printf("BENCH count %s=%lu\n", counterName(Counter(i)), (unsigned long)counterValue(Counter(i)));
}
void begin() {
  if (!benchCommandSelfTest()) {
    Serial.println("BENCH HALTED: command parser self-test failed");
    while (true) delay(1000);
  }
  Serial.println("BENCH command parser self-test passed");
  Serial.printf("BENCH memory psram_size=%lu psram_free=%lu internal_free=%lu internal_largest=%lu\n",
    (unsigned long)ESP.getPsramSize(), (unsigned long)ESP.getFreePsram(),
    (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
    (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  Serial.println("BENCH revision delivery2-node-boot-radio: assignment refresh and queued Core RX");
  Serial.printf("BENCH boot node_test_mode=%d\n", nodeMode());
  const esp_partition_t* app = esp_ota_get_running_partition();
  Serial.printf("BENCH diagnostic core 235bbda+bench1 app=0x%lx admin=bypass geofence=bypass SPIFFS=protected\n",
    app ? (unsigned long)app->address : 0UL);
  Serial.println("BENCH commands: bench status | bench geofence bypass | bench geofence enforce | bench nodes | bench sd");
}
void banner() {
  // Keep the warning refreshed without repainting the SPI display on every loop.
  static uint32_t lastDraw = 0;
  static bool drawn = false, lastBypass = false;
  const uint32_t now = millis();
  const bool bypass = bypassGeofence();
  if (drawn && bypass == lastBypass && uint32_t(now - lastDraw) < 100) return;
  drawn = true; lastDraw = now; lastBypass = bypass;
  display.ctrlBacklight(true);
  display.tft->setTextSize(1);
  display.tft->setTextColor(ST77XX_BLACK, ST77XX_YELLOW);
  display.tft->fillRect(0, TFT_HEIGHT - 8, TFT_WIDTH, 8, ST77XX_YELLOW);
  display.tft->setCursor(0, TFT_HEIGHT - 8);
  display.tft->print(bypass ? "BENCH ADMIN+GEO BYPASS" : "BENCH GEO ENFORCED");
}
void poll(uint32_t now) {
  // Bound console work per loop, including under a continuous input stream.
  for (unsigned i = 0; i < 64 && Serial.available(); ++i) {
    const char* line = command.feed((char)Serial.read());
    if (!line) continue;
    static constexpr char priorCommand[] = "bench sd prior ";
    const bool namedLog = !strncmp(line, priorCommand, sizeof(priorCommand) - 1);
    if (!strcmp(line, "bench ack probe")) wifi_ops.debugEarlyAck();
    else if (!strcmp(line, "bench gps hold") || !strcmp(line, "bench gps resume")) {
      const bool hold = !strcmp(line, "bench gps hold");
      gps.holdBenchInput(hold);
      Serial.printf("BENCH GPS input held=%u\n", hold);
    }
    else if (!strcmp(line, "bench log fail-boot")) failLogOnBoot();
    else if (!strcmp(line, "bench node send-failure")) wifi_ops.requestNodeSendFailure();
    else if (!strcmp(line, "bench node completion-failure")) wifi_ops.debugNodeCompletionFailure();
    else if (!strcmp(line, "bench settings test")) {
      if (wifi_ops.run_mode == CORE_MODE) Settings::debugStartupTest(SD);
      else Serial.println("BENCH settings test requires CORE role");
    }
    else if (!strcmp(line, "bench lifecycle")) lifecycleInventory();
    else if (!strcmp(line, "bench ui logs")) ui_obj.debugLogMenu(true);
    else if (!strcmp(line, "bench ui stats")) ui_obj.debugLogMenu(false);
    else if (!strcmp(line, "bench sd firmware")) {
      if (firmwareRoot) { Serial.println("BENCH firmware inventory busy"); continue; }
      firmwareRoot = SD.open("/");
      if (!firmwareRoot || !firmwareRoot.isDirectory()) {
        firmwareRoot.close();
        Serial.println("BENCH firmware inventory failed");
        continue;
      }
      firmwareBins = 0;
      firmwareStarted = millis();
      firmwareMaxStep = 0;
    }
    else if (!strcmp(line, "bench records test")) {
      if (wifi_ops.run_mode == CORE_MODE) {
        Buffer::debugRolloverTest(SD);
        wifi_ops.debugAdmissionTest(SD);
      } else Serial.println("BENCH records test requires CORE role");
    }
    else if (!strcmp(line, "bench storage test")) {
      if (wifi_ops.run_mode == CORE_MODE) Buffer::debugStorageTest(SD);
      else Serial.println("BENCH storage test requires CORE role");
    }
    else if (!strcmp(line, "bench assignment replay")) wifi_ops.debugBenchReplayAssignment();
    else if (!strcmp(line, "bench ble elected")) wifi_ops.debugSetBlePolicy(WiFiOps::BenchBlePolicy::Elected);
    else if (!strcmp(line, "bench ble all")) wifi_ops.debugSetBlePolicy(WiFiOps::BenchBlePolicy::All);
    else if (!strcmp(line, "bench ble off")) wifi_ops.debugSetBlePolicy(WiFiOps::BenchBlePolicy::Off);
    else if (!strcmp(line, "bench ble cycle")) cycleNodeBle();
    else if (!strcmp(line, "bench role solo") || !strcmp(line, "bench role core") ||
             !strcmp(line, "bench role node")) {
      const int target = !strcmp(line, "bench role solo") ? SOLO_MODE :
                         (!strcmp(line, "bench role core") ? CORE_MODE : NODE_MODE);
      Serial.printf("BENCH role target=%d ready=%u\n", target, wifi_ops.transitionRole(target));
    }
    else if (!strcmp(line, "bench mode ble-core")) {
      wifiRoleTrigger = false;
      bleRoleTrigger = wifi_ops.run_mode == SOLO_MODE;
      Serial.printf("BENCH BLE role armed=%u\n", bleRoleTrigger);
    }
    else if (!strcmp(line, "bench mode wifi-core")) {
      bleRoleTrigger = false;
      wifiRoleTrigger = wifi_ops.run_mode == SOLO_MODE;
      Serial.printf("BENCH WiFi role armed=%u\n", wifiRoleTrigger);
    }
    else if (!strcmp(line, "bench mode solo") || !strcmp(line, "bench mode core") ||
             !strcmp(line, "bench mode node")) {
      const int target = !strcmp(line, "bench mode solo") ? SOLO_MODE :
                         (!strcmp(line, "bench mode core") ? CORE_MODE : NODE_MODE);
      const int scanBefore = WiFi.scanComplete();
      bleRoleTrigger = false;
      wifiRoleTrigger = false;
      const bool queued = wifi_ops.requestRole(target, false);
      Serial.printf("BENCH mode target=%d queued=%u scan_before=%d status=%s\n",
        target, queued, scanBefore, wifi_ops.roleRequestStatus());
    }
    else if (!strcmp(line, "bench core tx reject")) wifi_ops.debugCoreTxFault(false);
    else if (!strcmp(line, "bench core tx drop")) wifi_ops.debugCoreTxFault(true);
    else if (!strcmp(line, "bench core channel")) {
      if (wifi_ops.run_mode == CORE_MODE) { wifi_ops.setFixedChannel(6); status(); }
      else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench core ble-stop")) {
      if (wifi_ops.run_mode == CORE_MODE) {
        const bool stopped = wifi_ops.deinitBLE() && !NimBLEDevice::isInitialized();
        Serial.printf("BENCH Core BLE stopped=%u heap_ok=%u\n",
          stopped, heap_caps_check_integrity_all(true));
        status();
      } else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench core ble-start")) {
      if (wifi_ops.run_mode == CORE_MODE) { Serial.printf("BENCH Core BLE started=%u\n", wifi_ops.initBLE()); status(); }
      else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench core band-2g")) {
      if (wifi_ops.run_mode == CORE_MODE) {
        Serial.printf("BENCH Core band2g accepted=%u\n", WiFi.setBandMode(WIFI_BAND_MODE_2G_ONLY));
        wifi_ops.setFixedChannel(6);
        status();
      } else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench core espnow-restart")) {
      if (wifi_ops.run_mode == CORE_MODE) {
        const bool stopped = wifi_ops.stopCollectionTransport();
        Serial.printf("BENCH Core ESP-NOW restart ready=%u\n", stopped && wifi_ops.startESPNow());
        status();
      } else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench core wifi-cycle-only")) {
      if (wifi_ops.run_mode == CORE_MODE) {
        // Isolate the existing dock-return Wi-Fi transition without connecting,
        // uploading, changing logs, or requesting credential erasure.
        Serial.printf("BENCH Core WiFi-only stopped=%u\n", WiFi.mode(WIFI_OFF));
        delay(100);
        wifi_ops.initWiFi();
        status();
      } else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench core wifi-restart")) {
      if (wifi_ops.run_mode == CORE_MODE) {
        Serial.printf("BENCH Core collection restart ready=%u\n", wifi_ops.resumeCollectionRadio());
        status();
      } else Serial.println("BENCH radio control requires CORE role");
    }
    else if (!strcmp(line, "bench node scan")) setNodeMode(0);
    else if (!strcmp(line, "bench delivery pause")) wifi_ops.debugPauseDelivery(true);
    else if (!strcmp(line, "bench delivery resume")) wifi_ops.debugPauseDelivery(false);
    else if (!strcmp(line, "bench delivery fixture")) wifi_ops.debugNumberedDelivery(12);
    else if (!strcmp(line, "bench delivery one")) wifi_ops.debugNumberedDelivery(1);
    else if (!strcmp(line, "bench delivery burst")) wifi_ops.debugNumberedDelivery(BenchFixture::SaturationOffers);
    else if (!strcmp(line, "bench delivery drop-ack")) wifi_ops.debugDropPersistenceAck();
    else if (!strcmp(line, "bench node wifi-only")) setNodeMode(1);
    else if (!strcmp(line, "bench node hold")) setNodeMode(2);
    else if (!strcmp(line, "bench geofence bypass")) { geoBypass.store(true); status(); }
    else if (!strcmp(line, "bench geofence enforce")) { geoBypass.store(false); status(); }
    else if (!strcmp(line, "bench status")) status();
    else if (!strcmp(line, "bench nodes")) wifi_ops.debugBenchNodeTable();
    else if (!strcmp(line, "bench sd") || !strcmp(line, "bench sd fixtures") || namedLog) {
      const char* prior = namedLog ? line + sizeof(priorCommand) - 1 : nullptr;
      if (namedLog && (!BenchFixture::logPath(prior) || wifi_ops.run_mode != CORE_MODE)) {
        Serial.println("BENCH invalid prior log");
        continue;
      }
      const String file = namedLog ? String(prior) : buffer.getFileName();
      fixtureReadback = namedLog || !strcmp(line, "bench sd fixtures");
      fixtureRows = BenchFixture::Rows{};
      if (readback) readback.close();
      readback = SD.open(file, FILE_READ);
      if (!readback) Serial.println("BENCH sd open_failed");
      else {
        readSize = readback.size(); readBytes = readLines = 0;
        Serial.printf("BENCH sd snapshot file=%s size=%lu\n", file.c_str(), (unsigned long)readSize);
      }
    } else Serial.println("BENCH unknown command");
  }
  // Return to collection between directory entries; a full SD walk can take seconds.
  serviceFirmwareInventory();
  if (readback) {
    uint8_t chunk[256];
    size_t wanted = readSize - readBytes;
    if (wanted > sizeof(chunk)) wanted = sizeof(chunk);
    int got = wanted ? readback.read(chunk, wanted) : 0;
    if (got > 0) {
      readBytes += got;
      for (int i = 0; i < got; ++i) {
        if (chunk[i] == '\n') ++readLines;
        if (fixtureReadback) {
          const char* row = fixtureRows.feed(char(chunk[i]));
          if (row) Serial.printf("BENCH fixture sd_row=%s\n", row);
        }
      }
    }
    if (readBytes == readSize || got <= 0) {
      Serial.printf("BENCH sd readback bytes=%lu snapshot=%lu newline_count=%lu complete=%u (includes headers)\n",
        (unsigned long)readBytes, (unsigned long)readSize, (unsigned long)readLines, readBytes == readSize);
      readback.close();
    }
  }
  static uint32_t last = 0;
  if (now - last >= 10000) { last = now; status(); }
}
}
#endif
