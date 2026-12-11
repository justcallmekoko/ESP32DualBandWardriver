extern "C" {
#include <esp_mem.h>
}
#include <mbedtls/platform.h>
#include "RuntimeTiming.h"
#include "BenchDiagnostics.h"
#include "QueueHighWater.h"
#ifdef C5_BENCH_MODE
#include "BenchFixture.h"
#endif
#include "DeliveryLedger.h"
#include "DeliveryQueue.h"
#include "DeliveryObservation.h"
#include "ObservationHistory.h"
#include "CoreTxQueue.h"
#include "TxFrameType.h"
#include <atomic>
#include <new>
#include "AssignmentRefresh.h"
#include "NodeAssignment.h"
#include "WiFiOps.h"
#include "UploadGzip.h"
#include "UploadReply.h"
#include "BleFixTrial.h"
#include "Switches.h"
extern Switches c_btn;
#include <algorithm>
#include <memory>
#include "BatteryInterface.h"
#include "ChannelDwell.h"
#include "CoreChannelPopularity.h"
#include "WigleFormat.h"
#include "WigleUploadReader.h"
#include "CoreBinding.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include <cmath>
#include <cstdlib>

extern BatteryInterface battery;
extern bool g_force_display_redraw;

static const uint8_t BROADCAST_MAC[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
static const char MAGIC[4] = {'E','N','O','W'};

static constexpr uint8_t ESPNOW_CHANNEL = 6;
static thread_local bool inCsvUpload = false;

static void* allocateTlsMemory(size_t count, size_t bytes) {
  // The SDK's two full-size TLS record buffers can exhaust contiguous internal RAM.
  if (inCsvUpload && count == 1 && bytes >= 16 * 1024) {
    if (void* buffer = heap_caps_calloc(count, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
      return buffer;
  }
  return esp_mbedtls_mem_calloc(count, bytes);
}
static bool collectionTransportReady = false;
// Main-loop-owned SDK lifecycle, separate from fully configured transport readiness.
static bool espNowInitialized = false;
static void rememberDroppedReply(const CoreTx::Frame& frame);
static CoreTx::Queue<CoreTx::SlotCount, rememberDroppedReply> coreTx;
static uint8_t coreTxWire[CoreTx::MaxWireSize]; // Main task, one in-flight frame.
static_assert(ClusterControl::WireSize <= sizeof(CoreTx::Frame::data));
static_assert(Delivery::HeaderSize <= sizeof(CoreTx::Frame::data));
static_assert(sizeof(enow_admin_msg_t) <= sizeof(CoreTx::Frame::data));
static_assert(sizeof(enow_text_msg_t) <= CoreTx::MaxWireSize);
static_assert(offsetof(enow_text_msg_t, text) + sizeof("W6,65535") <= sizeof(CoreTx::Frame::data));
static_assert(offsetof(enow_text_msg_t, text) + sizeof("DELIVERY=2") <= sizeof(CoreTx::Frame::data));
static std::atomic<bool> coreTxAwaiting{false};
static std::atomic<uint8_t> coreTxCompletion{0}; // 1 success, 2 failure, 3 API rejection
static std::atomic<uint32_t> coreTxCallbackAt{0};
static uint32_t coreTxStartedAt = 0; // Main-task owned.
static bool coreTxTimingRecorded = false;
static bool coreTxTemporary = false;
static bool coreTxNeedsRecovery = false;

static bool coreTxPeerBusy(const uint8_t* mac) {
  const auto* active = coreTx.active();
  return active && coreTxAwaiting.load(std::memory_order_acquire) &&
    !memcmp(active->destination, mac, 6);
}
static Delivery::Ledger<128> deliveryLedger;
static void rememberDroppedReply(const CoreTx::Frame& frame) {
  if (frame.kind == CoreTx::Kind::DeliveryAck)
    deliveryLedger.noteMissedAck(frame.destination, frame.data, frame.length);
}
static uint32_t deliveryAccepted = 0, deliveryPersisted = 0, deliveryRejected = 0;
static uint32_t deliverySuppressed = 0, deliveryFull = 0, deliveryInvalid = 0;
static Delivery::NodeQueue nodeDelivery;
static portMUX_TYPE deliveryMux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> coreDeliveryV2{false};
static uint64_t nodeDeliverySession = 0;
static uint32_t nodeDeliverySequence = 0;
struct DeliveryAckEvent { uint64_t session; uint32_t sequence; uint8_t status; uint8_t source[6]; };
static QueueHandle_t nodeDeliveryAcks = nullptr;
static constexpr unsigned NODE_DELIVERY_ACK_DEPTH = 32;
static std::atomic<uint32_t> nodeAckOverflow{0};
// Observations share their lookup rules across roles, with independent radio banks.
using RadioHistory = ObservationHistory<mac_history_len>;
static RadioHistory observationHistory;

static void rememberMacLocked(WiFiOps& wifi, const uint8_t* mac, ObservationKind kind,
                              uint32_t now, uint32_t generation = 0,
                              HistorySource source = HistorySource::Observation) {
  observationHistory.remember(mac, kind, now, generation, source);
  wifi.mac_history_cursor = wifi.mac_history_cursor % mac_history_len + 1;
}

#ifdef C5_BENCH_MODE
// Fault probes run on the main task after scanning has stopped. Preserve
// both radios and the display counter without putting the tables on the stack.
class HistoryProbe {
  uint& cursor;
  const uint previous;
  std::unique_ptr<RadioHistory> saved;
public:
  explicit HistoryProbe(uint& current)
      : cursor(current), previous(current), saved(new (std::nothrow) RadioHistory(observationHistory)) {}
  explicit operator bool() const { return bool(saved); }
  void restore() {
    if (saved) {
      observationHistory = *saved;
      cursor = previous;
      saved.reset();
    }
  }
  ~HistoryProbe() { restore(); }
};
#endif
#ifdef C5_BENCH_MODE
static bool nodeDeliveryPaused = false; // Protected by deliveryMux.
static bool coreAckProbeOnly = false; // Main-task-only parser/ACK probe; never append its fixture.
static BenchFixture::AckDrop fixtureAckDrop;
static bool coreTxRejectNextApi = false;
// Report synchronous driver refusals from the main task at most once per second.
static void reportCoreTxRefusal(const char* stage, esp_err_t error) {
  static uint32_t last = 0;
  const uint32_t now = millis();
  if (last && uint32_t(now - last) < 1000) return;
  last = now;
  Serial.printf("BENCH Core TX refusal stage=%s err=%d heap=%u largest=%u\n",
                stage, int(error), unsigned(ESP.getFreeHeap()), unsigned(ESP.getMaxAllocHeap()));
}
static std::atomic<bool> coreTxDropNextCallback{false};
static std::atomic<uint32_t> coreTxInjectedDrops{0};
#endif

// Count every Node send, including control frames, without relying on callback
// order or plaintext frame decoding. The Wi-Fi callback only updates atomics.
static std::atomic<uint32_t> nodeTxPending{0};

static void nodeTransmitFinished() {
  uint32_t pending = nodeTxPending.load(std::memory_order_relaxed);
  while (pending && !nodeTxPending.compare_exchange_weak(
      pending, pending - 1, std::memory_order_relaxed)) {}
}

static esp_err_t sendNodeFrame(const uint8_t* destination, const uint8_t* data, size_t size) {
  // Increment before the API call: a completion may arrive before it returns.
  nodeTxPending.fetch_add(1, std::memory_order_relaxed);
  const esp_err_t result = esp_now_send(destination, data, size);
  if (result != ESP_OK) nodeTransmitFinished(); // rejected sends have no callback
  return result;
}

static void waitNodeTransmits() {
  const uint32_t queued = nodeTxPending.load(std::memory_order_relaxed);
  if (!queued) return;
  const uint32_t start = millis();
  while (nodeTxPending.load(std::memory_order_relaxed) && millis() - start < 250)
    delay(1);
  const uint32_t pending = nodeTxPending.load(std::memory_order_relaxed);
#ifdef C5_BENCH_MODE
  Serial.printf("BENCH tx drain queued=%lu pending=%lu waited_ms=%lu\n",
    (unsigned long)queued, (unsigned long)pending, (unsigned long)(millis() - start));
#endif
  // A missing callback must not stall scanning forever. Do not reset the count:
  // late callbacks must still retire their sends rather than newer ones.
  if (pending) Serial.println("NODE: TX completion wait timed out");
}

// Retry behavior for nodes
static constexpr uint32_t REQ_INITIAL_MS = 300;   // first retry delay
static constexpr uint32_t REQ_MAX_MS     = CoreTx::MaxDiscoveryRetryMs;

static uint8_t g_core_mac[6] = {0};
static bool g_have_core = false;
static bool g_secure_ready = false;
static uint8_t g_configured_core_mac[6] = {0};
static bool g_core_mac_configured = false;

static uint32_t g_hb_counter = 0;
static unsigned long g_last_hb_ms = 0;

// Retry state
static unsigned long g_last_req_ms = 0;
static unsigned long g_last_debug_print = 0;
static uint32_t g_req_interval_ms = REQ_INITIAL_MS;

static inline uint16_t rd_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd_be24(const uint8_t *p) {
  return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static inline bool oui_type_match(const uint8_t *p, uint8_t b0, uint8_t b1, uint8_t b2, uint8_t type) {
  return p[0] == b0 && p[1] == b1 && p[2] == b2 && p[3] == type;
}

static inline bool rsn_suite_is(const uint8_t *suite, uint8_t type) {
  return suite[0] == 0x00 && suite[1] == 0x0f && suite[2] == 0xac && suite[3] == type;
}

static inline bool ms_wpa_suite_is(const uint8_t *suite, uint8_t type) {
  return suite[0] == 0x00 && suite[1] == 0x50 && suite[2] == 0xf2 && suite[3] == type;
}

static const uint8_t scan_channels[] = {
  // 2.4 GHz
  1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,

  // 5 GHz
  36, 40, 44, 48,
  52, 56, 60, 64,
  100, 112, 116, 120, 124, 128, 132, 136, 140, 144,
  149, 153, 157, 161, 165, 169, 173, 177
};

#define NUM_SCAN_CHANNELS (sizeof(scan_channels) / sizeof(scan_channels[0]))

static CoreChannelPopularity corePopularity;
static uint16_t solo_channel_yield_ema[NUM_SCAN_CHANNELS] = {0};
static uint8_t solo_bonus_channels[SOLO_BONUS_CHANNEL_COUNT] = {0};
static uint8_t solo_scan_channel_idx = 0;
static uint8_t solo_base_scan_position = 0;
static uint8_t solo_bonus_scan_position = 0;
static uint8_t solo_bonus_channel_count = 0;
static bool solo_bonus_phase = false;
static bool solo_reset_counters_on_result = true;
static uint32_t solo_last_ble_scan_ms = 0;
static uint32_t solo_scan_started_ms = 0;

uint8_t assigned_start_idx = 0;
uint8_t assigned_end_idx = NUM_SCAN_CHANNELS - 1;
uint8_t assigned_node_index = 0;
uint8_t assigned_node_count = 1;
uint8_t assignment_version = 0;

uint8_t pmk[16];
uint8_t lmk[16];

NodeRecord node_table[MAX_NODES];
static uint64_t coreControlSession = 0;
static uint32_t coreControlGeneration = 0;
static uint8_t bleOwner[6] = {};
#ifdef C5_BENCH_MODE
static WiFiOps::BenchBlePolicy benchBlePolicy = WiFiOps::BenchBlePolicy::Elected;
void WiFiOps::debugSetBlePolicy(BenchBlePolicy policy) {
  if (run_mode != CORE_MODE) {
    Serial.println("BENCH BLE policy requires CORE role");
    return;
  }
  benchBlePolicy = policy;
  const char* name = policy == BenchBlePolicy::Elected ? "elected" : policy == BenchBlePolicy::All ? "all" : "off";
  Serial.printf("BENCH BLE assignment policy=%s\n", name);
}
#endif
static ClusterControl::Binding nodeControlBinding;
static ClusterControl::Lease nodeControlLease;
static uint64_t nodeControlSession = 0;
static bool nodeControlNegotiated = false, nodeAwaitingHello = true;
static bool nodeAppliedPending = false, nodeHadLease = false;
static ClusterControl::Message nodeApplied;
static uint32_t nodeAppliedRetryAt = 0;
static std::atomic<bool> nodeCollectionAllowed{false}, nodeBleAllowed{false};
static_assert(NUM_SCAN_CHANNELS == 40 && MAX_NODES == 24, "Control protocol bounds");

static bool registerControlCapabilities(int slot, const enow_text_msg_t* msg) {
  if (slot < 0) return false;
  ClusterControl::Capability next;
  ClusterControl::decodeCapability(reinterpret_cast<const uint8_t*>(msg->text), msg->len, next);
  auto& node = node_table[slot];
  const bool changed = node.control.nodeSession != next.nodeSession || node.control.ble != next.ble;
  if (changed || node.control.request != next.request) {
    node.assignmentRetry = ClusterControl::Retry{};
    node.flags |= NODE_FLAG_ADMIN_DIRTY;
  }
  node.control = next;
  return changed;
}

static void electBleCollector() {
  ClusterControl::Candidate candidates[MAX_NODES] = {};
  for (unsigned i = 0; i < MAX_NODES; ++i) {
    memcpy(candidates[i].mac, node_table[i].mac, 6);
    candidates[i].eligible = (node_table[i].flags & NODE_FLAG_ACTIVE) &&
      !(node_table[i].flags & NODE_FLAG_EXTERNAL_6G) && node_table[i].control.nodeSession &&
      node_table[i].control.ble;
  }
  ClusterControl::elect(candidates, MAX_NODES, bleOwner, bleOwner);
}

enum MsgType : uint8_t {
  MSG_CORE_REQUEST   = 1,
  MSG_CORE_REPLY     = 2,
  MSG_HEARTBEAT      = 3,
  MSG_TEXT           = 4,
  MSG_ADMIN          = 5,
  MSG_RECORD_ACK     = 6
};

static bool declaresExternal6G(const enow_text_msg_t* msg) {
  const size_t length = sizeof(NODE_CAPABILITY_EXTERNAL_6G) - 1;
  return msg->len == length && !memcmp(msg->text, NODE_CAPABILITY_EXTERNAL_6G, length);
}

static bool registerExternal6GCapabilities(
  int slot,
  const enow_text_msg_t* msg,
  const char* src_mac
) {
  if (slot < 0 || !declaresExternal6G(msg) ||
      (node_table[slot].flags & NODE_FLAG_EXTERNAL_6G)) {
    return false;
  }

  node_table[slot].flags |= NODE_FLAG_EXTERNAL_6G;
  node_table[slot].flags &= ~NODE_FLAG_ADMIN_DIRTY;
  Serial.printf("CORE: %s registered as external 6 GHz scan-only node\n", src_mac);
  return true;
}

struct PendingRecordAck {
  uint8_t dest[6];
  uint32_t counter;
  char record_type[3];
  uint16_t frequency;
};

static QueueHandle_t g_record_ack_queue = nullptr;
static QueueHandle_t nodeTxFailures = nullptr;
static constexpr unsigned NODE_TX_FAILURE_DEPTH = 32;
static std::atomic<bool> nodeHistoryReset{false};
static uint32_t nodeTxCounter = 0;

static void queueNodeTxFailure(const uint8_t* frame, size_t size) {
  const uint32_t counter = wardriverFailedTextCounter(frame, size);
  if (!counter || !nodeTxFailures) return;
  if (xQueueSend(nodeTxFailures, &counter, 0) == pdTRUE) {
    Bench::nodeTxRecovery(Bench::CompletionQueued);
  } else {
    nodeHistoryReset.store(true, std::memory_order_relaxed);
    Bench::nodeTxRecovery(Bench::CompletionOverflow);
  }
}
struct ClusterRxPacket {
  uint8_t source[6];
  uint8_t destination[6];
  int8_t rssi;
  uint16_t length;
  uint8_t data[Delivery::MaxFrame > sizeof(enow_text_msg_t) ? Delivery::MaxFrame : sizeof(enow_text_msg_t)];
};
static QueueHandle_t g_cluster_rx_queue = nullptr;
static constexpr unsigned CLUSTER_RX_INTERNAL_DEPTH = 64;
static constexpr unsigned CLUSTER_RX_DEPTH = 96;
static constexpr unsigned CLUSTER_RX_BATCH = 8;
static constexpr size_t CLUSTER_RX_BYTES = sizeof(ClusterRxPacket) * CLUSTER_RX_DEPTH;
static_assert(CLUSTER_RX_BYTES <= 24 * 1024, "Bound external RX memory");
static_assert(sizeof(ClusterRxPacket) * CLUSTER_RX_INTERNAL_DEPTH <= 16 * 1024, "Bound internal RX memory");
static unsigned clusterRxCapacity = CLUSTER_RX_INTERNAL_DEPTH;

static QueueHandle_t createClusterRxQueue() {
  // The queue lives across role changes. Keep its control block in internal RAM.
  static StaticQueue_t control;
  auto* storage = static_cast<uint8_t*>(heap_caps_malloc(CLUSTER_RX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (storage) {
    QueueHandle_t queue = xQueueCreateStatic(CLUSTER_RX_DEPTH, sizeof(ClusterRxPacket), storage, &control);
    if (queue) {
      clusterRxCapacity = CLUSTER_RX_DEPTH;
      return queue;
    }
    heap_caps_free(storage);
  }
  return xQueueCreate(CLUSTER_RX_INTERNAL_DEPTH, sizeof(ClusterRxPacket));
}

static bool queueCoreFrame(const uint8_t* destination, const uint8_t* data, size_t size,
                          CoreTx::Kind kind, bool encrypted, bool retire = false,
                          bool encryptAfter = false) {
  if (!collectionTransportReady || !destination) return false;
  CoreTx::Frame frame;
  if (!frame.setPayload(data, size)) return false;
  memcpy(frame.destination, destination, 6);
  frame.kind = kind; frame.encrypted = encrypted;
  frame.retireIfCreated = retire; frame.encryptAfter = encryptAfter;
  return coreTx.enqueue(frame, millis());
}

static void serviceCoreTx(bool allowRecovery = true) {
  extern WiFiOps wifi_ops;
  if (wifi_ops.run_mode != CORE_MODE) return;
  const uint32_t now = millis();
#ifdef C5_BENCH_MODE
  const uint32_t dropped = coreTxInjectedDrops.exchange(0, std::memory_order_relaxed);
  if (dropped) Serial.printf("BENCH Core TX dropped callback=%lu\n", (unsigned long)dropped);
#endif
  static uint32_t lastRecovery = 0;
  if (!collectionTransportReady) {
    if (allowRecovery && coreTxNeedsRecovery && uint32_t(now - lastRecovery) >= 5000) {
      lastRecovery = now;
      coreTxNeedsRecovery = !wifi_ops.resumeCollectionRadio();
      Serial.printf("CORE tx transport recovery retry ready=%u\n", !coreTxNeedsRecovery);
    }
    return;
  }
  const uint8_t completion = coreTxCompletion.exchange(0, std::memory_order_acquire);
  if (completion && coreTx.active()) {
    const auto* frame = coreTx.active();
    if (completion != 3 && !coreTxTimingRecorded) {
      coreTxTimingRecorded = true;
      const uint32_t callbackAt = coreTxCallbackAt.load(std::memory_order_relaxed);
      RuntimeTiming::record(RuntimeTiming::RadioCallback, uint32_t(callbackAt - coreTxStartedAt));
      RuntimeTiming::record(RuntimeTiming::CallbackService, uint32_t(micros() - callbackAt));
    }
    bool retired = true;
    if (coreTxTemporary && esp_now_is_peer_exist(frame->destination))
      retired = esp_now_del_peer(frame->destination) == ESP_OK;
    if (retired && frame->encryptAfter) {
      retired = WiFiOps::addPeerWithMode(frame->destination, true, lmk);
      if (retired) {
        for (auto& node : node_table)
          if (node.flags && !memcmp(node.mac, frame->destination, 6))
            node.flags |= NODE_FLAG_ENCRYPTED;
      }
    }
    if (!retired) {
      coreTxCompletion.store(completion, std::memory_order_release);
      // Keep the frame active, but still reach stalled-transport recovery below.
    } else {
      coreTxTemporary = false;
      if (completion == 3) coreTx.reject(now);
      else coreTx.complete(completion == 1, now);
    }
  }
  if (const auto* frame = coreTx.next(now)) {
    const bool existed = esp_now_is_peer_exist(frame->destination);
    if (coreTx.begin(now)) {
      if (!WiFiOps::addPeerWithMode(frame->destination, frame->encrypted, lmk)) {
#ifdef C5_BENCH_MODE
        reportCoreTxRefusal("peer", ESP_FAIL);
#endif
        coreTx.reject(now);
      } else {
        coreTxTemporary = !existed && frame->retireIfCreated;
        coreTxTimingRecorded = false;
        coreTxStartedAt = micros();
        coreTxAwaiting.store(true, std::memory_order_release);
        esp_err_t result;
#ifdef C5_BENCH_MODE
        if (coreTxRejectNextApi) {
          coreTxRejectNextApi = false;
          result = ESP_ERR_ESPNOW_NO_MEM;
          Serial.println("BENCH Core TX injected api_reject=1");
        } else
#endif
        result = esp_now_send(frame->destination, frame->wireBytes(coreTxWire), frame->wireSize());
        coreTx.noteSendResult(now, result == ESP_ERR_ESPNOW_NO_MEM);
        if (result != ESP_OK) {
#ifdef C5_BENCH_MODE
          reportCoreTxRefusal("send", result);
#endif
          coreTxAwaiting.store(false, std::memory_order_release);
          coreTxCompletion.store(3, std::memory_order_release);
        }
      }
    }
  }
  if (allowRecovery && coreTx.stalled(now) && uint32_t(now - lastRecovery) >= 5000) {
    lastRecovery = now;
#ifdef C5_BENCH_MODE
    if (coreTx.pairingMemoryStarved(now)) Serial.println("BENCH Core pairing reply memory recovery");
#endif
    // Deinit must finish before retiring the in-flight frame or reusing its peer.
    const bool ready = wifi_ops.resumeCollectionRadio();
    coreTxNeedsRecovery = !ready;
    Serial.printf("CORE tx stalled transport recovery ready=%u\n", ready);
  }
  static uint32_t lastReport = 0;
  if (uint32_t(now - lastReport) >= 10000) {
    lastReport = now;
    const auto& c = coreTx.counts;
    Serial.printf("CORE tx depth=%u high=%u pending=%u stalled=%u queued=%lu coalesced=%lu full=%lu sent=%lu api_rejected=%lu completed=%lu failed=%lu expired=%lu exhausted=%lu interrupted=%lu rx_capacity=%u capacity=%u\n",
      unsigned(coreTx.size()), unsigned(coreTx.high()), coreTx.pending(), coreTx.stalled(now),
      (unsigned long)c.queued, (unsigned long)c.coalesced, (unsigned long)c.full,
      (unsigned long)c.sent, (unsigned long)c.apiRejected, (unsigned long)c.completed,
      (unsigned long)c.failed, (unsigned long)c.expired, (unsigned long)c.exhausted,
      (unsigned long)c.interrupted, clusterRxCapacity, unsigned(CoreTx::SlotCount));
  }
}

static void drainRecordAcks() {
  if (!collectionTransportReady || !g_record_ack_queue) return;

  PendingRecordAck pending = {};
  for (unsigned i = 0; i < 8 && xQueuePeek(g_record_ack_queue, &pending, 0) == pdTRUE; ++i) {
    enow_text_msg_t msg = {};
    memcpy(msg.magic, MAGIC, 4);
    msg.type = MSG_RECORD_ACK;
    msg.counter = pending.counter;
    msg.len = (uint16_t)snprintf(msg.text, sizeof(msg.text), "%s,%u",
                                 pending.record_type, pending.frequency);
    if (!queueCoreFrame(pending.dest, (uint8_t*)&msg, sizeof(msg),
                        CoreTx::Kind::RecordAck, false, true)) {
      Bench::add(Bench::AckSendBusy);
      break;
    }
    Bench::add(Bench::AckSendQueued);
    xQueueReceive(g_record_ack_queue, &pending, 0);
  }
}

enum class AdminSerialAction : uint8_t { NONE, WARDRIVE, CORE };

static AdminSerialAction pollAdminSerialAction() {
  static char command[24] = {};
  static size_t length = 0;
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r' || c == '\n') {
      command[length] = '\0';
      length = 0;
      if (!strcasecmp(command, "wardrive")) return AdminSerialAction::WARDRIVE;
      if (!strcasecmp(command, "mode core")) return AdminSerialAction::CORE;
      command[0] = '\0';
    } else if (c >= 0x20 && c <= 0x7e && length + 1 < sizeof(command)) {
      command[length++] = c;
    }
  }
  return AdminSerialAction::NONE;
}

WebServer server(80);

// NimBLE calls onDiscovered on its host task. Only the main loop may update
// Solo history, GPS-derived rows or the SD buffers.
struct SoloBleObservation {
  ble_addr_t address;
  int rssi;
};

// Carry NimBLE's address type inside the existing BLE capabilities field.
static const char* bleCapabilities(uint8_t type) {
  switch (type) {
    case BLE_ADDR_PUBLIC:    return "[BLE][ADDR=PUBLIC]";
    case BLE_ADDR_RANDOM:    return "[BLE][ADDR=RANDOM]";
    case BLE_ADDR_PUBLIC_ID: return "[BLE][ADDR=PUBLIC_ID]";
    case BLE_ADDR_RANDOM_ID: return "[BLE][ADDR=RANDOM_ID]";
    default:                 return "[BLE]";
  }
}
static constexpr unsigned SoloBleDepth = 32;
static QueueHandle_t soloBleQueue = nullptr;

static void serviceSoloBle(unsigned limit) {
  if (!soloBleQueue || !uxQueueMessagesWaiting(soloBleQueue)) return;
  extern WiFiOps wifi_ops;
  const bool eligible = wifi_ops.run_mode == SOLO_MODE && gps.getGpsModuleStatus() &&
                        gps.getFixStatus() && sd_obj.supported && !wifi_ops.checkGeofences();
  SoloBleObservation observation;
  for (unsigned i = 0; i < limit && xQueueReceive(soloBleQueue, &observation, 0) == pdTRUE; ++i) {
    if (!eligible) { Bench::add(Bench::SoloBleIneligible); continue; }
    const String address = NimBLEAddress(observation.address).toString().c_str();
    uint8_t mac[6];
    if (!utils.stringToMac(address.c_str(), mac)) { Bench::add(Bench::SoloBleIneligible); continue; }
    if (wifi_ops.seen_mac(mac, true)) { Bench::add(Bench::SoloBleDuplicate); continue; }
    wifi_ops.setCurrentBLECount(wifi_ops.getCurrentBLECount() + 1);
    wifi_ops.setTotalBLECount(wifi_ops.getTotalBLECount() + 1);
    const String line = address + ",," + bleCapabilities(observation.address.type) + "," +
                        gps.getDatetime() + ",0,0," + String(observation.rssi) + "," +
                        gps.getLat() + "," + gps.getLon() + "," + gps.getAltitudeCsv() + "," + gps.getAccuracy() + ",,0,BLE";
    Logger::log(GUD_MSG, String(wifi_ops.mac_history_cursor) + " | " + line);
    if (!buffer.append(line + "\n")) { Bench::add(Bench::SoloBleAppendFailed); continue; }
    wifi_ops.save_mac(mac, true);
    Bench::add(Bench::SoloBleAppended);
  }
}


class scanCallbacks : public NimBLEScanCallbacks {

  void onDiscovered(const NimBLEAdvertisedDevice* advertisedDevice) override {
    extern WiFiOps wifi_ops;

    uint8_t macBytes[6];

    if (wifi_ops.run_mode == SOLO_MODE) {
      Bench::add(Bench::SoloBleOffered);
      const SoloBleObservation observation{*advertisedDevice->getAddress().getBase(), advertisedDevice->getRSSI()};
      if (!soloBleQueue) { Bench::add(Bench::SoloBleIneligible); return; }
      const unsigned before = uxQueueMessagesWaiting(soloBleQueue);
      if (xQueueSend(soloBleQueue, &observation, 0) == pdTRUE)
        Bench::observeHighWater(Bench::SoloBleQueueHighUpper, QueueMetrics::afterAcceptedPushUpper(before, SoloBleDepth));
      else
        Bench::add(Bench::SoloBleQueueFull);
    }
    else if (wifi_ops.run_mode == NODE_MODE) {
      Bench::add(Bench::NodeBleDiscovered);
      const auto& address = advertisedDevice->getAddress();
      const String addressText = address.toString().c_str();
      utils.stringToMac(addressText.c_str(), macBytes);

      if (wifi_ops.seenNodeObservation(macBytes, true)) {
        Bench::add(Bench::NodeBleHistoryFiltered);
        return;
      }

      wifi_ops.setCurrentBLECount(wifi_ops.getCurrentBLECount() + 1);

      wifi_ops.setTotalBLECount(wifi_ops.getTotalBLECount() + 1);

      String enow_line = addressText + ",," + bleCapabilities(address.getType()) + ",0," +
                         String(advertisedDevice->getRSSI()) + ",B";
      Logger::log(GUD_MSG, (String)wifi_ops.mac_history_cursor + " | " + enow_line);
      wifi_ops.sendNodeObservation(macBytes, enow_line);
    }
  }
};

// One callback object survives Dock Mode BLE teardown/reinitialization cycles.
// NimBLE does not own callback pointers, so allocating one on every init leaks.
static scanCallbacks ble_scan_callbacks;

int WiFiOps::getAuthType(const wifi_promiscuous_pkt_t *ppkt) {
  if (!ppkt) {
    return WIFI_AUTH_OPEN;
  }

  const uint8_t *frame = ppkt->payload;
  const uint16_t len = ppkt->rx_ctrl.sig_len;

  if (!frame || len < 36) {
    return WIFI_AUTH_OPEN;
  }

  const uint8_t fc0 = frame[0];
  const uint8_t type = (fc0 >> 2) & 0x03;
  const uint8_t subtype = (fc0 >> 4) & 0x0F;

  if (type != 0) {
    return WIFI_AUTH_OPEN;
  }

  if (!(subtype == 8 || subtype == 5)) {
    return WIFI_AUTH_OPEN;
  }

  const size_t hdr_len = 24;
  const size_t fixed_len = 12;

  if (len < hdr_len + fixed_len) {
    return WIFI_AUTH_OPEN;
  }

  const uint8_t *fixed = frame + hdr_len;
  const uint16_t capability = rd_le16(fixed + 10);

  const bool privacy = (capability & 0x0010) != 0;

  const uint8_t *ies = frame + hdr_len + fixed_len;
  size_t ies_len = len - hdr_len - fixed_len;

  bool has_rsn = false;
  bool has_wpa = false;
  bool has_wapi = false;

  bool rsn_has_psk = false;
  bool rsn_has_8021x = false;
  bool rsn_has_sae = false;
  bool rsn_has_owe = false;

  bool wpa_has_psk = false;
  bool wpa_has_8021x = false;

  while (ies_len >= 2) {
    const uint8_t id = ies[0];
    const uint8_t elen = ies[1];

    if (ies_len < (size_t)(2 + elen)) {
      break;
    }

    const uint8_t *data = ies + 2;

    if (id == 48 && elen >= 8) {
      has_rsn = true;

      const uint8_t *p = data;
      size_t rem = elen;

      if (rem < 2) {
        goto next_ie;
      }
      p += 2;
      rem -= 2;

      if (rem < 4) {
        goto next_ie;
      }
      p += 4;
      rem -= 4;

      if (rem < 2) {
        goto next_ie;
      }
      uint16_t pairwise_count = rd_le16(p);
      p += 2;
      rem -= 2;

      if (rem < (size_t)pairwise_count * 4) {
        goto next_ie;
      }
      p += pairwise_count * 4;
      rem -= pairwise_count * 4;

      if (rem < 2) {
        goto next_ie;
      }
      uint16_t akm_count = rd_le16(p);
      p += 2;
      rem -= 2;

      if (rem < (size_t)akm_count * 4) {
        goto next_ie;
      }

      for (uint16_t i = 0; i < akm_count; ++i) {
        const uint8_t *akm = p + (i * 4);

        if (rsn_suite_is(akm, 1) || rsn_suite_is(akm, 5)) {
          rsn_has_8021x = true;
        } else if (rsn_suite_is(akm, 2) || rsn_suite_is(akm, 6)) {
          rsn_has_psk = true;
        } else if (rsn_suite_is(akm, 8) || rsn_suite_is(akm, 9)) {
          rsn_has_sae = true;
        } else if (rsn_suite_is(akm, 18)) {
          rsn_has_owe = true;
        }
      }

      goto next_ie;
    }

    if (id == 221 && elen >= 8) {
      if (oui_type_match(data, 0x00, 0x50, 0xf2, 0x01)) {
        has_wpa = true;

        const uint8_t *p = data + 4;
        size_t rem = elen - 4;

        if (rem < 2) {
          goto next_ie;
        }
        p += 2;
        rem -= 2;

        if (rem < 4) {
          goto next_ie;
        }
        p += 4;
        rem -= 4;

        if (rem < 2) {
          goto next_ie;
        }
        uint16_t ucount = rd_le16(p);
        p += 2;
        rem -= 2;

        if (rem < (size_t)ucount * 4) {
          goto next_ie;
        }
        p += ucount * 4;
        rem -= ucount * 4;

        if (rem < 2) {
          goto next_ie;
        }
        uint16_t akm_count = rd_le16(p);
        p += 2;
        rem -= 2;

        if (rem < (size_t)akm_count * 4) {
          goto next_ie;
        }

        for (uint16_t i = 0; i < akm_count; ++i) {
          const uint8_t *akm = p + (i * 4);

          if (ms_wpa_suite_is(akm, 1)) {
            wpa_has_8021x = true;
          } else if (ms_wpa_suite_is(akm, 2)) {
            wpa_has_psk = true;
          }
        }

        goto next_ie;
      }
    }

    if (id == 68) {
      has_wapi = true;
      goto next_ie;
    }

next_ie:
    ies += (2 + elen);
    ies_len -= (2 + elen);
  }

  // Classification

  #ifdef WIFI_AUTH_WAPI_PSK
  if (has_wapi) {
    return WIFI_AUTH_WAPI_PSK;
  }
  #endif

  #ifdef WIFI_AUTH_OWE
  if (has_rsn && rsn_has_owe) {
    return WIFI_AUTH_OWE;
  }
  #endif

  #ifdef WIFI_AUTH_WPA3_PSK
  if (has_rsn && rsn_has_sae && !rsn_has_psk) {
    return WIFI_AUTH_WPA3_PSK;
  }
  #endif

  #ifdef WIFI_AUTH_WPA2_WPA3_PSK
  if (has_rsn && rsn_has_sae && rsn_has_psk) {
    return WIFI_AUTH_WPA2_WPA3_PSK;
  }
  #endif

  if (has_rsn && rsn_has_8021x) {
    return WIFI_AUTH_WPA2_ENTERPRISE;
  }

  #ifdef WIFI_AUTH_ENTERPRISE
  if (has_wpa && wpa_has_8021x && !has_rsn) {
    return WIFI_AUTH_ENTERPRISE;
  }
  #else
  if (has_wpa && wpa_has_8021x && !has_rsn) {
    return WIFI_AUTH_WPA2_ENTERPRISE;
  }
  #endif

  if ((has_wpa && wpa_has_psk) && (has_rsn && rsn_has_psk)) {
    return WIFI_AUTH_WPA_WPA2_PSK;
  }

  if (has_rsn && rsn_has_psk) {
    return WIFI_AUTH_WPA2_PSK;
  }

  if (has_wpa && wpa_has_psk) {
    return WIFI_AUTH_WPA_PSK;
  }

  // WEP heuristic:
  // privacy bit set, but no WPA/RSN/WAPI IEs
  if (privacy && !has_rsn && !has_wpa && !has_wapi) {
    return WIFI_AUTH_WEP;
  }

  if (!privacy && !has_rsn && !has_wpa && !has_wapi) {
    return WIFI_AUTH_OPEN;
  }

  if (privacy) {
    return WIFI_AUTH_WEP;
  }

  return WIFI_AUTH_OPEN;
}

uint16_t WiFiOps::macToSuffix(const uint8_t* mac) {
  return ((uint16_t)mac[4] << 8) | mac[5];
}

void WiFiOps::macSuffixToStr(uint16_t suffix, char* out6) {
  sprintf(out6, "%02X:%02X", (suffix >> 8) & 0xFF, suffix & 0xFF);
}

int WiFiOps::findNodeByMacSuffix(uint16_t suffix) {
  for (int i = 0; i < MAX_NODES; i++) {
    if ((node_table[i].flags & NODE_FLAG_ACTIVE) &&
        node_table[i].mac_suffix == suffix) {
      return i;
    }
  }
  return -1;
}

int WiFiOps::findNodeByMac(const uint8_t* mac) {
  for (int i = 0; i < MAX_NODES; ++i) {
    if (node_table[i].flags &&
        memcmp(node_table[i].mac, mac, 6) == 0) return i;
  }
  return -1;
}

int WiFiOps::allocateNodeSlot(const uint8_t* mac) {
  uint16_t suffix = macToSuffix(mac);

  for (int i = 0; i < MAX_NODES; i++) {
    if (!node_table[i].flags) {
      node_table[i] = NodeRecord{};
      memcpy(node_table[i].mac, mac, 6);
      node_table[i].mac_suffix = suffix;
      node_table[i].assigned_index = 0;
      node_table[i].start_channel_idx = 0;
      node_table[i].end_channel_idx = NUM_SCAN_CHANNELS - 1;
      node_table[i].last_admin_version_sent = 0; // force update
      node_table[i].last_admin_queued_ms = 0;
      node_table[i].flags = NODE_FLAG_DISCOVERING;
      return i;
    }
  }

  return -1;
}

int WiFiOps::touchNode(const uint8_t* mac, bool& isNewNode, bool joined) {
  isNewNode = false;
  int slot = findNodeByMac(mac);
  if (slot < 0) slot = allocateNodeSlot(mac);
  if (slot < 0) {
    static uint32_t tableFull = 0;
    Serial.printf("CORE node_table_full=%lu\n", (unsigned long)++tableFull);
    return slot;
  }
  auto& node = node_table[slot];
  isNewNode = NodeMembership::observe(node.flags, node.last_seen_ms, millis(), joined);
  if (isNewNode) {
    char mac_str[] = "00:00";
    this->macSuffixToStr(node.mac_suffix, mac_str);
    Serial.printf("Node added: %s | Node count updated: %u\r\n", mac_str, unsigned(this->getActiveNodeCount()));
  }
  return slot;
}

bool WiFiOps::removeStaleNodes() {
  bool changed = false;
  uint32_t now = millis();

  for (int i = 0; i < MAX_NODES; i++) {
    if (node_table[i].flags) {
      const uint32_t timeout = node_table[i].control.nodeSession ? ClusterControl::LivenessMs : NODE_TIMEOUT_MS;
      if ((uint32_t)(now - node_table[i].last_seen_ms) > timeout) {
        if (coreTxPeerBusy(node_table[i].mac)) continue;
        if (esp_now_is_peer_exist(node_table[i].mac) &&
            esp_now_del_peer(node_table[i].mac) != ESP_OK) {
          Logger::log(WARN_MSG, "CORE: Failed to retire stale peer; retrying");
          continue;
        }
        if (node_table[i].flags & NODE_FLAG_ACTIVE) changed = true;
        node_table[i] = NodeRecord{};
      }
    }
  }

  return changed;
}

void WiFiOps::recalculateChannelAssignments() {
  uint8_t active_slots[MAX_NODES];
  uint8_t active_count = 0;

  for (uint8_t i = 0; i < MAX_NODES; i++) {
    if ((node_table[i].flags & NODE_FLAG_ACTIVE) &&
        !(node_table[i].flags & NODE_FLAG_EXTERNAL_6G)) {
      active_slots[active_count++] = i;
    }
  }

  if (active_count == 0) {
    return;
  }

  for (uint8_t node_num = 0; node_num < active_count; node_num++) {
    uint8_t slot = active_slots[node_num];

    uint8_t start_idx = (node_num * NUM_SCAN_CHANNELS) / active_count;
    uint8_t end_idx   = (((node_num + 1) * NUM_SCAN_CHANNELS) / active_count) - 1;

    node_table[slot].assigned_index = node_num;
    node_table[slot].start_channel_idx = start_idx;
    node_table[slot].end_channel_idx = end_idx;
    node_table[slot].flags |= NODE_FLAG_ADMIN_DIRTY;
  }
}

uint8_t WiFiOps::getNodeStartChannel(uint8_t slot) {
  return scan_channels[node_table[slot].start_channel_idx];
}

uint8_t WiFiOps::getNodeEndChannel(uint8_t slot) {
  return scan_channels[node_table[slot].end_channel_idx];
}

uint8_t WiFiOps::getActiveNodeCount() {
  uint8_t count = 0;

  for (uint8_t i = 0; i < MAX_NODES; i++) {
    if (node_table[i].flags & NODE_FLAG_ACTIVE) {
      count++;
    }
  }

  return count;
}

uint8_t WiFiOps::getAssignableNodeCount() {
  uint8_t count = 0;

  for (uint8_t i = 0; i < MAX_NODES; i++) {
    if ((node_table[i].flags & NODE_FLAG_ACTIVE) &&
        !(node_table[i].flags & NODE_FLAG_EXTERNAL_6G)) {
      count++;
    }
  }

  return count;
}

bool WiFiOps::getNodeStatus(uint8_t active_index, NodeStatus& status) {
  uint8_t current = 0;
  const uint32_t now = millis();
  for (uint8_t slot = 0; slot < MAX_NODES; ++slot) {
    if (!(node_table[slot].flags & NODE_FLAG_ACTIVE)) continue;
    if (current++ != active_index) continue;

    status.mac_suffix = node_table[slot].mac_suffix;
    status.start_channel = getNodeStartChannel(slot);
    status.end_channel = getNodeEndChannel(slot);
    status.last_seen_seconds = (now - node_table[slot].last_seen_ms) / 1000;
    status.external_6g = node_table[slot].flags & NODE_FLAG_EXTERNAL_6G;
    return true;
  }
  return false;
}

void WiFiOps::markAllActiveNodesAdminDirty() {
  for (uint8_t i = 0; i < MAX_NODES; i++) {
    if ((node_table[i].flags & NODE_FLAG_ACTIVE) &&
        !(node_table[i].flags & NODE_FLAG_EXTERNAL_6G)) {
      node_table[i].flags |= NODE_FLAG_ADMIN_DIRTY;
    } else {
      node_table[i].flags &= ~NODE_FLAG_ADMIN_DIRTY;
    }
  }
}

void WiFiOps::handleNodeTopologyChange() {
  this->current_assignment_version++;
  if (this->current_assignment_version == 0) 
    this->current_assignment_version = 1;

  this->recalculateChannelAssignments();
  this->markAllActiveNodesAdminDirty();
  //this->debugPrintNodeTable();
}

void WiFiOps::debugPrintNodeTable() {
  Serial.println("\n===== NODE TABLE =====");
  Serial.printf("Current Assignment Version: %u\r\n", unsigned(this->current_assignment_version));

  for (uint8_t i = 0; i < MAX_NODES; i++) {

    if (!(node_table[i].flags & NODE_FLAG_ACTIVE)) {
      continue;
    }

    uint8_t start_ch = scan_channels[node_table[i].start_channel_idx];
    uint8_t end_ch   = scan_channels[node_table[i].end_channel_idx];

    uint32_t age = millis() - node_table[i].last_seen_ms;

    if (node_table[i].flags & NODE_FLAG_EXTERNAL_6G) {
      Serial.printf(
        "Slot %u | MAC:%04X | external 6 GHz | flags:0x%02X | age:%lu ms\n",
        i, node_table[i].mac_suffix, node_table[i].flags, age
      );
    } else {
      Serial.printf(
        "Slot %u | MAC:%04X | idx:%u | ch:%u-%u | ver:%u | flags:0x%02X | age:%lu ms\n",
        i,
        node_table[i].mac_suffix,
        node_table[i].assigned_index,
        start_ch,
        end_ch,
        node_table[i].last_admin_version_sent,
        node_table[i].flags,
        age
      );
    }
  }

  Serial.println("======================\n");
}

void WiFiOps::setFixedChannel(uint8_t ch) {
  // Disable power save (prevents weird timing/channel behavior)
  esp_wifi_set_ps(WIFI_PS_NONE);

  esp_wifi_set_promiscuous(true);

  // Force primary channel
  esp_err_t e = esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  if (e != ESP_OK) {
    Serial.printf("esp_wifi_set_channel failed: %d (0x%X)\n", (int)e, (unsigned)e);
    return;
  }

  // Verify
  uint8_t primary = 0;
  wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&primary, &second);
  Serial.printf("Home channel is now: %u\n", primary);

  esp_wifi_set_promiscuous(false);
}

String WiFiOps::getDeviceMacAddress() const {
  uint8_t mac[6];
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    return "Unavailable";

  char formatted_mac[18];
  formatCoreMac(mac, formatted_mac);
  return String(formatted_mac);
}

bool WiFiOps::addPeerWithMode(const uint8_t* mac, bool encrypt, const uint8_t lmk16[16]) {
  if (!mac || (encrypt && !lmk16)) return false;
  esp_now_peer_info_t peerInfo = {};
  const bool exists = esp_now_get_peer(mac, &peerInfo) == ESP_OK;
  if (exists && peerInfo.encrypt == encrypt && peerInfo.channel == 0 &&
      (!encrypt || !memcmp(peerInfo.lmk, lmk16, 16))) return true;
  if (coreTxPeerBusy(mac)) return false;
  memcpy(peerInfo.peer_addr, mac, 6);
  peerInfo.channel = 0;
  peerInfo.encrypt = encrypt;
  if (encrypt) memcpy(peerInfo.lmk, lmk16, 16);
  else memset(peerInfo.lmk, 0, sizeof(peerInfo.lmk));
  return (exists ? esp_now_mod_peer(&peerInfo) : esp_now_add_peer(&peerInfo)) == ESP_OK;
}

bool WiFiOps::sendAdminToNodeSlot(uint8_t slot, const uint8_t* dest_mac) {
  extern WiFiOps wifi_ops;

  if (slot >= MAX_NODES || !dest_mac) return false;
  if (!(node_table[slot].flags & NODE_FLAG_ACTIVE) ||
      (node_table[slot].flags & NODE_FLAG_EXTERNAL_6G)) return false;

  auto& node = node_table[slot];
  if (node.control.nodeSession) {
    electBleCollector();
    ClusterControl::Message desired;
    desired.coreSession = coreControlSession;
    desired.nodeSession = node.control.nodeSession;
    desired.range = {wifi_ops.current_assignment_version, node.assigned_index,
      wifi_ops.getAssignableNodeCount(), node.start_channel_idx, node.end_channel_idx};
    desired.ble = BleFixTrial::allowBle() && !memcmp(bleOwner, node.mac, 6);
#ifdef C5_BENCH_MODE
    if (benchBlePolicy != BenchBlePolicy::Elected)
      desired.ble = benchBlePolicy == BenchBlePolicy::All && node.control.ble;
#endif
    auto& retry = node.assignmentRetry;
    desired.generation = retry.assignment().generation;
    const uint32_t now = millis();
    if (!desired.generation || !ClusterControl::same(desired, retry.assignment()) ||
        (retry.applied() && retry.due(now))) {
      if (++coreControlGeneration == 0) ++coreControlGeneration;
      desired.generation = coreControlGeneration;
      retry.configure(desired, now);
      node.flags |= NODE_FLAG_ADMIN_DIRTY;
    }
    if (!retry.due(now)) return false;
    uint8_t frame[ClusterControl::WireSize];
    if (retry.needsHello()) {
      ClusterControl::Hello hello;
      hello.coreSession = coreControlSession; hello.nodeSession = node.control.nodeSession;
      hello.request = node.control.request;
      const size_t helloSize = ClusterControl::encodeHello(hello, frame, sizeof(frame));
      if (!helloSize || !queueCoreFrame(dest_mac, frame, helloSize, CoreTx::Kind::Reply, wifi_ops.use_encryption, true)) {
        retry.defer(now, esp_random()); return false;
      }
    }
    const size_t size = ClusterControl::encode(retry.assignment(), frame, sizeof(frame));
    const bool queued = size && queueCoreFrame(dest_mac, frame, size, CoreTx::Kind::Assignment, wifi_ops.use_encryption, true);
    Bench::add(queued ? Bench::AdminQueued : Bench::AdminFailed);
    if (queued) {
      retry.queued(now, esp_random());
      node.last_admin_queued_ms = now;
    } else retry.defer(now, esp_random());
    return queued;
  }

  enow_admin_msg_t msg = {};
  memcpy(msg.magic, MAGIC, 4);
  msg.type = MSG_ADMIN;
  msg.assignment_version = wifi_ops.current_assignment_version;
  msg.node_index = node_table[slot].assigned_index;
  msg.node_count = wifi_ops.getAssignableNodeCount();
  msg.start_channel_idx = node_table[slot].start_channel_idx;
  msg.end_channel_idx = node_table[slot].end_channel_idx;

  const bool queued = queueCoreFrame(dest_mac, (uint8_t*)&msg, sizeof(msg),
    CoreTx::Kind::Assignment, wifi_ops.use_encryption, true);
  Bench::add(queued ? Bench::AdminQueued : Bench::AdminFailed);
  if (!queued) return false;

  node_table[slot].last_admin_version_sent = wifi_ops.current_assignment_version;
  node_table[slot].last_admin_queued_ms = millis();
  node_table[slot].flags &= ~NODE_FLAG_ADMIN_DIRTY;
  return true;
}

void WiFiOps::sendCoreRequest() {
  enow_text_msg_t msg = {};
  memcpy(msg.magic, MAGIC, 4);
  msg.type = MSG_CORE_REQUEST;
  msg.counter = 0;
  msg.len = ClusterControl::encodeCapability(nodeControlBinding.capability(
#ifdef C5_BENCH_MODE
    Bench::nodeMode() == 0
#else
    true
#endif
  ), reinterpret_cast<uint8_t*>(msg.text), sizeof(msg.text));

  const uint8_t* destination = g_core_mac_configured
    ? g_configured_core_mac : BROADCAST_MAC;
  addPeerWithMode(destination, false, nullptr);

  esp_err_t res = sendNodeFrame(destination, (uint8_t*)&msg, sizeof(msg));
  Serial.printf("NODE: %s CORE_REQUEST -> %s (next in %lu ms)\n",
                g_core_mac_configured ? "Unicast" : "Broadcast",
                (res == ESP_OK) ? "OK" : "FAIL",
                (unsigned long)g_req_interval_ms);
}

void WiFiOps::sendCoreReply(const uint8_t* destMac) {
  enow_text_msg_t msg = {};
  memcpy(msg.magic, MAGIC, 4);
  msg.type = MSG_CORE_REPLY;
  msg.counter = 0;
  const char capability[] = "DELIVERY=2";
  msg.len = sizeof(capability) - 1;
  memcpy(msg.text, capability, sizeof(capability));

  extern WiFiOps wifi_ops;
  const bool queued = queueCoreFrame(destMac, (uint8_t*)&msg, sizeof(msg),
    CoreTx::Kind::Reply, false, false, wifi_ops.use_encryption);

  char macStr[18];
  utils.macToStr(destMac, macStr);

  Serial.printf("CORE: Queued CORE_REPLY to %s -> %s\n",
                macStr, queued ? "OK" : "FAIL");
}

void WiFiOps::runAdminWindowAfterScanCycle() {
#ifdef C5_BENCH_MODE
  if (nodeSendTestPending) {
    nodeSendTestPending = false;
    debugNodeSendFailure();
  }
#endif
  this->setFixedChannel(ESPNOW_CHANNEL);
  delay(5);
#ifdef C5_BENCH_MODE
  uint8_t ch = 0;
  wifi_second_chan_t secondary;
  wifi_band_t band;
  esp_wifi_get_channel(&ch, &secondary);
  const esp_err_t result = esp_wifi_get_band(&band);
  Serial.printf("BENCH node rendezvous channel=%u band=%d scan=%d\n", ch,
    result == ESP_OK ? (int)band : -1, WiFi.scanComplete());
#endif
  this->sendHeartbeat();

  const uint32_t start = millis();
  uint32_t lastHeartbeat = start;
#ifdef C5_BENCH_MODE
  bool extended = false;
  bool waitedForCredit = false;
#endif
  for (;;) {
    const uint32_t now = millis();
    if (uint32_t(now - start) >= ADMIN_WAIT_MS) {
      if (nodeControlLease.waitForLateRenewal(now, start)) {
        // A fresh heartbeat gives the Core another opportunity to send its assignment.
        if (uint32_t(now - lastHeartbeat) >= ClusterControl::RenewalContactIntervalMs) {
          this->sendHeartbeat();
          lastHeartbeat = now;
        }
#ifdef C5_BENCH_MODE
        extended = true;
#endif
      } else {
        if (!nodeControlLease.active(now)) break;
        portENTER_CRITICAL(&deliveryMux);
        const bool wait = nodeDelivery.waitForCredit(now, start);
        portEXIT_CRITICAL(&deliveryMux);
        if (!wait) break;
#ifdef C5_BENCH_MODE
        waitedForCredit = true;
#endif
      }
    }
    this->drainClusterReceives();
    this->serviceNodeControl(true);
    this->serviceNodeDelivery(true);
    delay(5);
  }
#ifdef C5_BENCH_MODE
  if (waitedForCredit)
    Serial.printf("BENCH node credit wait_ms=%lu\n", (unsigned long)(millis() - start));
  if (extended)
    Serial.printf("BENCH node renewal wait_ms=%lu active=%u generation=%lu\n",
      (unsigned long)(millis() - start), unsigned(nodeControlLease.active(millis())),
      (unsigned long)nodeControlLease.assignment().generation);
#endif
}

void WiFiOps::startNextNodeAssignedScan() {
  // Stay on the control channel until queued sends finish, before hopping away.
  // This runs in the main loop, after the BLE scan/callbacks have finished.
  waitNodeTransmits();
  if (!nodeCollectionAllowed.load(std::memory_order_acquire)) return;
  if (assigned_start_idx >= NUM_SCAN_CHANNELS ||
      assigned_end_idx >= NUM_SCAN_CHANNELS ||
      assigned_start_idx > assigned_end_idx) {
    WiFi.scanNetworks(true, true, false, 80);
    return;
  }

  if (current_assigned_scan_idx < assigned_start_idx ||
      current_assigned_scan_idx > assigned_end_idx) {
    current_assigned_scan_idx = assigned_start_idx;
  }

  uint8_t channel = scan_channels[current_assigned_scan_idx];
  WiFi.scanNetworks(true, true, false, 80, channel);

  current_assigned_scan_idx++;
  if (current_assigned_scan_idx > assigned_end_idx) {
    current_assigned_scan_idx = assigned_start_idx;
  }
}

void WiFiOps::resetSoloYieldScan() {
  memset(solo_channel_yield_ema, 0, sizeof(solo_channel_yield_ema));
  memset(solo_bonus_channels, 0, sizeof(solo_bonus_channels));
  solo_scan_channel_idx = 0;
  solo_base_scan_position = 0;
  solo_bonus_scan_position = 0;
  solo_bonus_channel_count = 0;
  solo_bonus_phase = false;
  solo_reset_counters_on_result = true;
  solo_last_ble_scan_ms = millis();
  solo_scan_started_ms = 0;
}

void WiFiOps::startNextSoloChannelScan() {
  WiFi.setScanActiveMinTime(SOLO_SCAN_MIN_DWELL_MS);
  solo_scan_started_ms = millis();
  WiFi.scanNetworks(
    true,
    true,
    false,
    SOLO_SCAN_MAX_DWELL_MS,
    scan_channels[solo_scan_channel_idx]);
}

void WiFiOps::completeSoloChannelScan(uint16_t new_unique_networks) {
  if (solo_bonus_phase) {
    solo_bonus_scan_position++;
    if (solo_bonus_scan_position < solo_bonus_channel_count) {
      solo_scan_channel_idx = solo_bonus_channels[solo_bonus_scan_position];
      return;
    }

    solo_bonus_phase = false;
    solo_base_scan_position = 0;
    solo_scan_channel_idx = 0;
    solo_reset_counters_on_result = true;
    Logger::log(STD_MSG, "[YIELD] Bonus visits complete; starting fast sweep");
    return;
  }

  solo_channel_yield_ema[solo_scan_channel_idx] = updateSoloYieldEma(
    solo_channel_yield_ema[solo_scan_channel_idx],
    new_unique_networks,
    millis() - solo_scan_started_ms);

  solo_base_scan_position++;
  if (solo_base_scan_position < NUM_SCAN_CHANNELS) {
    solo_scan_channel_idx = solo_base_scan_position;
    return;
  }

  solo_bonus_channel_count = selectSoloBonusChannels(
    solo_channel_yield_ema,
    NUM_SCAN_CHANNELS,
    solo_bonus_channels,
    SOLO_BONUS_CHANNEL_COUNT);
  solo_bonus_scan_position = 0;

  if (solo_bonus_channel_count > 0) {
    solo_bonus_phase = true;
    solo_scan_channel_idx = solo_bonus_channels[0];
    Logger::log(STD_MSG, "[YIELD] Fast sweep complete; bonus visits=" +
                String(solo_bonus_channel_count));
  }
  else {
    solo_base_scan_position = 0;
    solo_scan_channel_idx = 0;
    solo_reset_counters_on_result = true;
    Logger::log(STD_MSG, "[YIELD] Fast sweep complete; no bonus visits");
  }
}

size_t WiFiOps::getGraphChannelCount() {
  return run_mode == CORE_MODE ? corePopularity.size() : NUM_SCAN_CHANNELS;
}

uint8_t WiFiOps::getGraphChannel(size_t index) {
  if (run_mode == CORE_MODE) return corePopularity.channel(index);
  return index < NUM_SCAN_CHANNELS ? scan_channels[index] : 0;
}

bool WiFiOps::graphChannelIs6GHz(size_t index) {
  return run_mode == CORE_MODE && corePopularity.sixGHz(index);
}

uint32_t WiFiOps::getChannelPopularity(size_t index) {
  if (run_mode == CORE_MODE) return corePopularity.hits(index);
  return index < NUM_SCAN_CHANNELS ? solo_channel_yield_ema[index] : 0;
}

uint32_t WiFiOps::getPeakChannelPopularity() {
  uint32_t peak = 0;
  for (size_t i = 0; i < getGraphChannelCount(); ++i) {
    const uint32_t value = getChannelPopularity(i);
    if (value > peak) peak = value;
  }
  return peak;
}

void WiFiOps::serviceNodeControl(bool rendezvous) {
  if (run_mode != NODE_MODE || !collectionTransportReady) return;
  const uint32_t now = millis();
  if (nodeHadLease && !nodeControlLease.active(now)) {
    nodeHadLease = false; nodeAppliedPending = false; nodeAwaitingHello = true;
    nodeCollectionAllowed.store(false, std::memory_order_release);
    nodeBleAllowed.store(false, std::memory_order_release);
    nodeControlBinding.rediscover();
    g_have_core = false; g_secure_ready = false;
    g_req_interval_ms = REQ_INITIAL_MS; g_last_req_ms = now;
    Serial.println("NODE control lease expired; rediscovering Core");
  }
  if (!nodeBleAllowed.load(std::memory_order_acquire) && pBLEScan && pBLEScan->isScanning())
    pBLEScan->stop();
  if (!nodeCollectionAllowed.load(std::memory_order_acquire)) {
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) esp_wifi_scan_stop();
    WiFi.scanDelete();
    static uint32_t lastIdleHeartbeat = 0;
    if (now - lastIdleHeartbeat >= 1000) {
      lastIdleHeartbeat = now;
      waitNodeTransmits();
      setFixedChannel(ESPNOW_CHANNEL);
      if (g_have_core) sendHeartbeat();
    }
  }
  if (!nodeAppliedPending || !nodeControlLease.active(now) ||
      (use_encryption && !g_secure_ready) || uint32_t(now - nodeAppliedRetryAt) >= 0x80000000U ||
      nodeTxPending.load(std::memory_order_relaxed)) return;
  uint8_t channel = 0;
  wifi_second_chan_t secondary;
  if ((!rendezvous && WiFi.scanComplete() == WIFI_SCAN_RUNNING) ||
      esp_wifi_get_channel(&channel, &secondary) != ESP_OK || channel != ESPNOW_CHANNEL) return;
  uint8_t frame[ClusterControl::WireSize];
  const size_t size = ClusterControl::encode(nodeApplied, frame, sizeof(frame));
  const bool peer = addPeerWithMode(g_core_mac, use_encryption, lmk);
  if (size && peer && sendNodeFrame(g_core_mac, frame, size) == ESP_OK) nodeAppliedPending = false;
  else nodeAppliedRetryAt = now + 25 + esp_random() % 101;
}

void WiFiOps::sendHeartbeat() {
  extern WiFiOps wifi_ops;

  if (wifi_ops.use_encryption) {
    if (!g_secure_ready) return;
  }

  enow_text_msg_t msg = {};
  memcpy(msg.magic, MAGIC, 4);
  msg.type = MSG_HEARTBEAT;
  msg.counter = g_hb_counter++;
  msg.len = ClusterControl::encodeCapability(nodeControlBinding.capability(
#ifdef C5_BENCH_MODE
    Bench::nodeMode() == 0
#else
    true
#endif
  ), reinterpret_cast<uint8_t*>(msg.text), sizeof(msg.text));

  esp_err_t res;
  if (wifi_ops.use_encryption || g_core_mac_configured) {
    res = sendNodeFrame(g_core_mac, (uint8_t*)&msg, sizeof(msg));
  } else {
    res = sendNodeFrame(BROADCAST_MAC, (uint8_t*)&msg, sizeof(msg));
  }

  if (res != ESP_OK) {
    Logger::log(WARN_MSG, "NODE: Heartbeat send FAIL");
  } else {
    Logger::log(GUD_MSG, "NODE: Sent heartbeat");
  }
}

#ifdef C5_BENCH_MODE
static int nodeSendTestResult = -1;
static unsigned nodeSendTestCalls = 0;
static uint8_t nodeSendTestMac[6];
#endif

bool WiFiOps::seenNodeObservation(unsigned char* mac, bool ble) {
  return seen_mac(mac, ble);
}

bool WiFiOps::sendNodeObservation(unsigned char* mac, const String& line) {
  const auto kind = line.endsWith(",B") ? ObservationKind::Ble : ObservationKind::Wifi;
  using Outcome = Bench::NodeAdmissionEvent;
  const bool ble = kind == ObservationKind::Ble;
  auto count = [&](Outcome event) { Bench::nodeAdmission(ble, event); };
  count(Outcome::Offered);
  if (!nodeCollectionAllowed.load(std::memory_order_acquire)) {
    count(Outcome::CollectionBlocked); return false;
  }
  if (ble && !nodeBleAllowed.load(std::memory_order_acquire)) {
    count(Outcome::BleUnassigned); return false;
  }
  if (coreDeliveryV2.load(std::memory_order_acquire)
#ifdef C5_BENCH_MODE
      && nodeSendTestResult < 0
#endif
  ) {
    if (line.isEmpty() || line.length() > Delivery::MaxPayload) {
      count(Outcome::InvalidLength);
      Serial.println("DELIVERY node invalid_length"); return false;
    }
    Delivery::Frame frame;
    frame.type = Delivery::Observation;
    frame.length = line.length();
    memcpy(frame.payload, line.c_str(), frame.length);
    portENTER_CRITICAL(&deliveryMux);
    const uint32_t now = millis();
#ifdef C5_BENCH_MODE
    if (nodeDeliveryPaused) { count(Outcome::Paused); portEXIT_CRITICAL(&deliveryMux); return false; }
#endif
    if (!nodeDeliverySession) {
      count(Outcome::NoSession); portEXIT_CRITICAL(&deliveryMux); return false;
    }
    if (nodeDeliverySequence == UINT32_MAX) {
      count(Outcome::SequenceExhausted); portEXIT_CRITICAL(&deliveryMux); return false;
    }
    if (observationHistory.seen(mac, kind, now)) {
      count(Outcome::Duplicate);
      portEXIT_CRITICAL(&deliveryMux); return false;
    }
    frame.id = {nodeDeliverySession, ++nodeDeliverySequence};
    const auto result = nodeDelivery.enqueue(frame, now);
    if (result == Delivery::Admission::Accepted) {
      rememberMacLocked(*this, mac, kind, now, frame.id.sequence);
    }
    portEXIT_CRITICAL(&deliveryMux);
    switch (result) {
      case Delivery::Admission::Accepted: count(Outcome::QueueAccepted); break;
      case Delivery::Admission::Full: count(Outcome::QueueFull); break;
      case Delivery::Admission::Invalid: count(Outcome::QueueInvalid); break;
      case Delivery::Admission::Duplicate: count(Outcome::QueueDuplicate); break;
    }
    Serial.printf("DELIVERY node enqueue session=%016llx seq=%lu result=%u\n",
      (unsigned long long)frame.id.session, (unsigned long)frame.id.sequence, unsigned(result));
    return result == Delivery::Admission::Accepted;
  }
  if (seen_mac(mac, ble)) { count(Outcome::Duplicate); return false; }
  if (!nodeTxFailures) { count(Outcome::LegacyUnavailable); return false; }
  portENTER_CRITICAL(&deliveryMux);
  if (++nodeTxCounter == 0) { observationHistory.clearLegacy(); ++nodeTxCounter; }
  const uint32_t counter = nodeTxCounter;
  portEXIT_CRITICAL(&deliveryMux);
  bool sent;
#ifdef C5_BENCH_MODE
  if (nodeSendTestResult >= 0 && memcmp(mac, nodeSendTestMac, 6) == 0) {
    ++nodeSendTestCalls;
    sent = nodeSendTestResult != 0;
  } else
#endif
  sent = use_encryption ? sendEncryptedStringToCore(line, counter) : sendBroadcastStringPlain(line, counter);
  if (!sent) { count(Outcome::LegacyRejected); return false; }
  portENTER_CRITICAL(&deliveryMux);
  rememberMacLocked(*this, mac, kind, millis(), counter, HistorySource::LegacySend);
  portEXIT_CRITICAL(&deliveryMux);
  count(Outcome::LegacyAccepted);
  return true;
}

void WiFiOps::drainNodeTxFailures() {
  if (run_mode != NODE_MODE || !nodeTxFailures) return;
  if (nodeHistoryReset.exchange(false, std::memory_order_relaxed)) {
    // On overflow, allow fresh observations instead of permanently suppressing them.
    portENTER_CRITICAL(&deliveryMux);
    observationHistory.clearLegacy();
    portEXIT_CRITICAL(&deliveryMux);
    Bench::nodeTxRecovery(Bench::CompletionHistoryReset);
  }
  uint32_t counter;
  for (unsigned n = 0; n < NODE_TX_FAILURE_DEPTH && xQueueReceive(nodeTxFailures, &counter, 0) == pdTRUE; ++n) {
    portENTER_CRITICAL(&deliveryMux);
    const bool reopened = observationHistory.reopen(counter, millis(), 0, HistorySource::LegacySend);
    portEXIT_CRITICAL(&deliveryMux);
    Bench::nodeTxRecovery(reopened ? Bench::CompletionReopened : Bench::CompletionStale);
    if (reopened) Serial.printf("NODE: failed text counter=%lu eligible for rescan\n", (unsigned long)counter);
  }
}

#ifdef C5_BENCH_MODE
void WiFiOps::debugNodeSendFailure() {
  if (run_mode != NODE_MODE) { Serial.println("BENCH send failure requires NODE role"); return; }
  unsigned char mac[6] = {0x02, 0xC5, 0xFA, 0x17, 0, 0};
  unsigned suffix = 0;
  while (suffix < 256 && seen_mac(mac)) mac[5] = ++suffix;
  if (suffix == 256) { Serial.println("BENCH send fixture unavailable"); return; }
  HistoryProbe probe(mac_history_cursor);
  if (!probe) { Serial.println("BENCH history snapshot allocation failed"); return; }
  memcpy(nodeSendTestMac, mac, 6);
  nodeSendTestCalls = 0;
  nodeSendTestResult = 0;
  const bool rejected = !sendNodeObservation(mac, "fixture-never-transmitted");
  const bool retryable = !seen_mac(mac);
  nodeSendTestResult = 1;
  const bool accepted = sendNodeObservation(mac, "fixture-never-transmitted");
  const bool duplicate = !sendNodeObservation(mac, "fixture-never-transmitted");
  nodeSendTestResult = -1;
  probe.restore();
  Serial.printf("BENCH send rejected=%u retryable=%u accepted=%u duplicate=%u calls=%u restored=%u\n",
    rejected, retryable, accepted, duplicate, nodeSendTestCalls, !seen_mac(mac));
}
void WiFiOps::debugNodeCompletionFailure() {
  if (run_mode != NODE_MODE || Bench::nodeMode() != 2 || !nodeTxFailures) {
    Serial.println("BENCH completion test requires NODE hold mode"); return;
  }
  drainNodeTxFailures();
  HistoryProbe probe(mac_history_cursor);
  if (!probe) { Serial.println("BENCH history snapshot allocation failed"); return; }
  unsigned char mac[6] = {0x02, 0xC5, 0xFA, 0x18, 0, 0};
  unsigned suffix = 0;
  while (suffix < 256 && seen_mac(mac)) mac[5] = ++suffix;
  if (suffix == 256) { Serial.println("BENCH completion fixture unavailable"); return; }
  memcpy(nodeSendTestMac, mac, 6);
  nodeSendTestResult = 1;
  const bool remembered = sendNodeObservation(mac, "fixture-never-transmitted") && seen_mac(mac);
  const uint32_t failed = nodeTxCounter;
  uint8_t frame[48] = {};
  frame[0] = 0xd0; frame[24] = 127;
  frame[25] = frame[34] = 0x18; frame[26] = frame[35] = 0xfe;
  frame[27] = frame[36] = 0x34;
  frame[32] = 221; frame[33] = 14; frame[37] = 4; frame[38] = 1;
  frame[39] = 'E'; frame[40] = 'N'; frame[41] = 'O'; frame[42] = 'W'; frame[43] = 4;
  for (unsigned i = 0; i < 4; ++i) frame[44 + i] = uint8_t(failed >> (8 * i));
  queueNodeTxFailure(frame, sizeof(frame));
  drainNodeTxFailures();
  const bool reopened = !seen_mac(mac);
  const bool retried = sendNodeObservation(mac, "fixture-never-transmitted");
  queueNodeTxFailure(frame, sizeof(frame));
  drainNodeTxFailures();
  const bool stalePreserved = seen_mac(mac);
  frame[43] = 3;
  queueNodeTxFailure(frame, sizeof(frame));
  drainNodeTxFailures();
  const bool otherIgnored = seen_mac(mac);
  frame[43] = 4;
  for (unsigned i = 0; i <= NODE_TX_FAILURE_DEPTH; ++i) queueNodeTxFailure(frame, sizeof(frame));
  drainNodeTxFailures();
  const bool overflowReset = !seen_mac(mac);
  nodeSendTestResult = -1;
  probe.restore();
  Serial.printf("BENCH completion remembered=%u reopened=%u retried=%u stale_preserved=%u other_ignored=%u overflow_reset=%u restored=%u\n",
    remembered, reopened, retried, stalePreserved, otherIgnored, overflowReset, !seen_mac(mac));
}
#endif

bool WiFiOps::sendEncryptedStringToCore(const String& s, uint32_t counter) {
  this->setFixedChannel(ESPNOW_CHANNEL);

  if (!g_secure_ready) {
    Logger::log(WARN_MSG, "NODE: Not secure-ready; cannot send encrypted text");
    return false;
  }

  enow_text_msg_t msg = {};
  memcpy(msg.magic, MAGIC, 4);
  msg.type = MSG_TEXT;
  msg.counter = counter;

  size_t n = s.length();
  if (n > ENOW_TEXT_MAX) n = ENOW_TEXT_MAX;

  memcpy(msg.text, s.c_str(), n);
  msg.text[n] = '\0';
  msg.len = (uint16_t)n;

  // SEND FULL STRUCT (like heartbeat)
  esp_err_t res = sendNodeFrame(g_core_mac, (uint8_t*)&msg, sizeof(msg));

  if (res != ESP_OK) {
    Serial.printf("NODE: Encrypted text send FAIL (err=%d)\n", (int)res);
    return false;
  }

  return true;
}

bool WiFiOps::sendBroadcastStringPlain(const String& s, uint32_t counter) {
  this->setFixedChannel(ESPNOW_CHANNEL);

  const uint8_t* destination = g_core_mac_configured
    ? g_configured_core_mac : BROADCAST_MAC;

  if (!esp_now_is_peer_exist(destination)) {
    esp_now_peer_info_t peerInfo = {};
    memcpy(peerInfo.peer_addr, destination, 6);
    peerInfo.channel = 0;       // follow current home channel
    peerInfo.encrypt = false;   // plaintext broadcast

    if (esp_now_add_peer(&peerInfo) != ESP_OK) {
      Logger::log(WARN_MSG, "NODE: Failed to add broadcast peer");
      return false;
    }
  }

  enow_text_msg_t msg = {};
  memcpy(msg.magic, MAGIC, 4);
  msg.type = MSG_TEXT;
  msg.counter = counter;

  size_t n = s.length();
  if (n > ENOW_TEXT_MAX) n = ENOW_TEXT_MAX;

  memcpy(msg.text, s.c_str(), n);
  msg.text[n] = '\0';
  msg.len = (uint16_t)n;

  esp_err_t res = sendNodeFrame(destination, (uint8_t*)&msg, sizeof(msg));

  if (res != ESP_OK) {
    Serial.printf("NODE: Broadcast plaintext send FAIL (err=%d)\n", (int)res);
    return false;
  }

  return true;
}

bool WiFiOps::parseWardriveLine(const enow_text_msg_t& msg, WardriveRecord& out) {
  size_t start[6], length[6];
  if (!Delivery::splitObservation(reinterpret_cast<const uint8_t*>(msg.text), msg.len, start, length)) return false;
  auto field = [&](unsigned i) { return String(msg.text + start[i], length[i]); };
  out.bssid = field(0);
  out.essid = field(1);
  out.security = field(2);
  out.channel = field(3).toInt();
  out.rssi = field(4).toInt();
  out.type = field(5);

  return true;
}

void WiFiOps::OnDataRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  extern WiFiOps wifi_ops;
  if (wifi_ops.run_mode == NODE_MODE && info && info->src_addr && data && len >= 5 && data[4] == Delivery::Ack) {
    Delivery::Frame ack;
    if (Delivery::decode(data, len, ack) && ack.type == Delivery::Ack) {
      DeliveryAckEvent event = {ack.id.session, ack.id.sequence, uint8_t(ack.status), {}};
      memcpy(event.source, info->src_addr, sizeof(event.source));
      const unsigned before = nodeDeliveryAcks ? uxQueueMessagesWaiting(nodeDeliveryAcks) : 0;
      if (!nodeDeliveryAcks || xQueueSend(nodeDeliveryAcks, &event, 0) != pdTRUE)
        nodeAckOverflow.fetch_add(1, std::memory_order_relaxed);
      else Bench::observeHighWater(Bench::NodeAckQueueHighUpper,
        QueueMetrics::afterAcceptedPushUpper(before, NODE_DELIVERY_ACK_DEPTH));
    }
    return;
  }
  if (wifi_ops.run_mode != CORE_MODE && wifi_ops.run_mode != NODE_MODE) return;
#ifdef C5_BENCH_MODE
  if (wifi_ops.run_mode == CORE_MODE) Bench::coreRxCallback();
#endif
  if (!info || !info->src_addr || !data || len < 5 || len > (int)sizeof(ClusterRxPacket::data)) {
    Bench::add(Bench::RxInvalid);
    return;
  }
  if (memcmp(data, MAGIC, 4) != 0) return;
  Bench::add(Bench::RxOffered);
  ClusterRxPacket packet = {};
  memcpy(packet.source, info->src_addr, 6);
  if (info->des_addr) memcpy(packet.destination, info->des_addr, 6);
  packet.rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
  packet.length = len;
  memcpy(packet.data, data, len);
  const unsigned before = g_cluster_rx_queue ? uxQueueMessagesWaiting(g_cluster_rx_queue) : 0;
  if (!g_cluster_rx_queue || xQueueSend(g_cluster_rx_queue, &packet, 0) != pdTRUE)
    Bench::add(Bench::RxQueueFull);
  else Bench::observeHighWater(Bench::RxQueueHighUpper,
    QueueMetrics::afterAcceptedPushUpper(before, clusterRxCapacity));
}

void WiFiOps::drainClusterReceives() {
  RuntimeTiming::Scope timing(RuntimeTiming::Rx, run_mode == CORE_MODE);
  if (!g_cluster_rx_queue) return;
  ClusterRxPacket packet;
  const unsigned backlog = run_mode == CORE_MODE && collectionTransportReady
    ? uxQueueMessagesWaiting(g_cluster_rx_queue) : 0;
  uint32_t extraStarted = 0;
  for (unsigned i = 0; i < CLUSTER_RX_BATCH || i < backlog; ++i) {
    if (i >= CLUSTER_RX_BATCH) {
      // Catch up after SD stalls. Bound extra work to the initial backlog and
      // one reply interval, checking between packets so storage gets a turn.
      const uint32_t now = millis();
      if (i == CLUSTER_RX_BATCH) extraStarted = now;
      else if (uint32_t(now - extraStarted) >= 20) break;
      servicePendingDeliveryReplies(now);
      serviceCoreTx(false);
    }
    drainRecordAcks();
    // Reserve an ACK slot before consuming a record. Driver backpressure is
    // then visible at the bounded RX queue rather than silently losing ACKs.
    if (run_mode == CORE_MODE && g_record_ack_queue && !uxQueueSpacesAvailable(g_record_ack_queue)) break;
    if (xQueueReceive(g_cluster_rx_queue, &packet, 0) != pdTRUE) break;
    if (run_mode != CORE_MODE && run_mode != NODE_MODE) { Bench::add(Bench::RxModeDropped); continue; }
    wifi_pkt_rx_ctrl_t control = {};
    control.rssi = packet.rssi;
    esp_now_recv_info_t info = {packet.source, packet.destination, &control};
    processReceivedData(&info, packet.data, packet.length);
    Bench::add(Bench::RxProcessed);
    drainRecordAcks();
  }
}

void WiFiOps::processReceivedData(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  extern WiFiOps wifi_ops;

  bool isNewNode = false;
  int slot = -1;

  // Need at least magic[4] + type[1]
  if (!info || !data || len < 5) return;

  // Validate protocol magic
  if (memcmp(data, MAGIC, 4) != 0) return;

  const uint8_t msgType = data[4];
  const int rssi = (info->rx_ctrl) ? info->rx_ctrl->rssi : 0;

  char srcMacStr[18];
  utils.macToStr(info->src_addr, srcMacStr);

  if (wifi_ops.run_mode == CORE_MODE) {

    if (msgType == ClusterControl::Applied) {
      ClusterControl::Message ack;
      slot = wifi_ops.findNodeByMac(info->src_addr);
      if (slot >= 0 && ClusterControl::decode(data, len, ack) &&
          node_table[slot].assignmentRetry.acknowledge(ack, millis())) {
        node_table[slot].flags &= ~NODE_FLAG_ADMIN_DIRTY;
        BleFixTrial::applied(ack.ble);
        Serial.printf("CORE control applied node=%s generation=%lu ble=%u\n",
          srcMacStr, (unsigned long)ack.generation, ack.ble);
      }
      return;
    }

    if (msgType == Delivery::Observation) {
      wifi_ops.processDeliveryObservation(info->src_addr, data, len);
      return;
    }

    if (msgType == MSG_CORE_REQUEST) {
      if (len < (int)sizeof(enow_text_msg_t)) return;

      const enow_text_msg_t* msg = (const enow_text_msg_t*)data;

      Serial.printf("CORE: RX CORE_REQUEST from %s | RSSI %d dBm\n", srcMacStr, rssi);

      slot = wifi_ops.touchNode(info->src_addr, isNewNode, declaresExternal6G(msg));
      if (slot < 0) return;
      wifi_ops.sendCoreReply(info->src_addr);
      if (!(node_table[slot].flags & NODE_FLAG_ACTIVE)) return;
      const bool controlChanged = registerControlCapabilities(slot, msg);
      const bool capabilitiesChanged = registerExternal6GCapabilities(slot, msg, srcMacStr) || controlChanged;

      // Reply completion upgrades the peer before encrypted control traffic.

      if (slot >= 0 && (isNewNode || capabilitiesChanged)) {
        wifi_ops.handleNodeTopologyChange();
      }

      // Initial pairing is a valid rendezvous point for admin
      if (slot >= 0 && (node_table[slot].flags & NODE_FLAG_ADMIN_DIRTY)) {
        if (wifi_ops.sendAdminToNodeSlot(slot, info->src_addr)) {
          Logger::log(GUD_MSG, "Successfully sent Admin message to Node");
          // Full tables are available on demand; UART output here delays RX
          // draining and transmit completion service during rendezvous bursts.
        }
      }

      (void)msg;
      return;
    }

    if (msgType == MSG_HEARTBEAT) {
      if (len < (int)sizeof(enow_text_msg_t)) return;

      const enow_text_msg_t* msg = (const enow_text_msg_t*)data;

      Serial.printf("CORE: RX HEARTBEAT from %s | RSSI %d dBm | #%lu\n",
                    srcMacStr, rssi, (unsigned long)msg->counter);

      slot = wifi_ops.touchNode(info->src_addr, isNewNode, true);
      // A Core restart loses driver peers while nodes continue heartbeating.
      // Restore plaintext ACK routing without replacing existing secure peers.
      if (slot >= 0 && !wifi_ops.use_encryption &&
          !esp_now_is_peer_exist(info->src_addr) &&
          !wifi_ops.addPeerWithMode(info->src_addr, false, nullptr)) {
        Logger::log(WARN_MSG, "CORE: Failed to restore heartbeat peer; will retry");
      }
      const bool controlChanged = registerControlCapabilities(slot, msg);
      const bool capabilitiesChanged = registerExternal6GCapabilities(slot, msg, srcMacStr) || controlChanged;

      if (slot >= 0 && (isNewNode || capabilitiesChanged)) {
        wifi_ops.handleNodeTopologyChange();
      }

      // Heartbeat is the preferred rendezvous moment for admin
      if (slot >= 0 && (node_table[slot].control.nodeSession || assignmentRefreshDue(
            node_table[slot].flags & NODE_FLAG_ADMIN_DIRTY,
            node_table[slot].last_admin_queued_ms, millis()))) {
        if (wifi_ops.sendAdminToNodeSlot(slot, info->src_addr)) {
          Logger::log(GUD_MSG, "Successfully sent Admin message to Node");
          // Keep periodic assignment renewal independent of table-print time.
        }
      }

      // A terminal reply can leave the TX queue without reaching the Node.
      // Its heartbeat starts a new listening window without another payload retry.
      if (slot >= 0) {
        if (auto* entry = deliveryLedger.missedReplyFor(info->src_addr, millis())) {
          if (wifi_ops.sendDeliveryAck(entry->source, entry->id.session, entry->id.sequence, uint8_t(entry->status))) {
            deliveryLedger.ackQueued(*entry, millis());
#ifdef C5_BENCH_MODE
            if (entry->status == Delivery::Status::SuppressedObservation)
              Serial.printf("BENCH suppression reply on contact session=%016llx seq=%lu\n",
                (unsigned long long)entry->id.session, (unsigned long)entry->id.sequence);
#endif
          }
        }
      }

      return;
    }

    if (msgType == MSG_TEXT) {
      Bench::add(Bench::RxText);
      if (len < (int)sizeof(enow_text_msg_t)) { Bench::add(Bench::BadLength); return; }

      enow_text_msg_t bounded;
      memcpy(&bounded, data, sizeof(bounded));
      if (bounded.len <= ENOW_TEXT_MAX) bounded.text[bounded.len] = '\0';
      const enow_text_msg_t* t = &bounded;

      // Track sender as soon as a valid text packet arrives
      /*slot = wifi_ops.touchNode(info->src_addr, isNewNode);

      if (slot >= 0 && isNewNode) {
        wifi_ops.handleNodeTopologyChange();
      }

      if (slot >= 0 && (node_table[slot].flags & NODE_FLAG_ADMIN_DIRTY)) {
        wifi_ops.sendAdminToNodeSlot(slot, info->src_addr);
      }*/

      if (t->len > ENOW_TEXT_MAX) { Bench::add(Bench::BadLength); return; }
      if (wifi_ops.checkGeofences()) {
        Bench::add(Bench::GeoRejected);
        Logger::log(WARN_MSG, "CORE: RX WARDRV TEXT rejected by geofence");
        return;
      }
      {
        Serial.printf("CORE: RX WARDRV TEXT from %s: %s\n", srcMacStr, t->text);

        WardriveRecord rec;
        if (wifi_ops.parseWardriveLine(*t, rec)) {
          uint8_t bssid[6] = {0};
          utils.convertMacStringToUint8(rec.bssid, bssid);

          String type = "WIFI";
          if (rec.type == "B")
            type = "BLE";

          const bool is_6ghz = rec.type == "W6";
          const uint16_t frequency = type == "WIFI"
            ? (is_6ghz ? wigle6GHzFrequencyMHz(rec.channel) : wigleFrequencyMHz(rec.channel)) : 0;

          // Defer the ACK out of the Wi-Fi receive callback. Pager integration
          // is plaintext-only; never alter or downgrade an encrypted peer.
          if (!wifi_ops.use_encryption && g_record_ack_queue) {
            PendingRecordAck pending = {};
            memcpy(pending.dest, info->src_addr, sizeof(pending.dest));
            pending.counter = t->counter;
            rec.type.substring(0, 2).toCharArray(pending.record_type, sizeof(pending.record_type));
            pending.frequency = frequency;
            const BaseType_t queued = xQueueSend(g_record_ack_queue, &pending, 0);
            Bench::add(queued == pdTRUE ? Bench::AckQueued : Bench::AckQueueFull);
            if (queued == pdTRUE) Bench::observeHighWater(Bench::RecordAckQueueHigh,
              uxQueueMessagesWaiting(g_record_ack_queue)); // Producer and drain are main-task owned.
          }
#ifdef C5_BENCH_MODE
          if (coreAckProbeOnly) return;
#endif

          {
            String wardrive_line =
              rec.bssid + "," +
              wigleCsvField(rec.essid) + "," +
              wigleCsvField(rec.security) + "," +
              gps.getDatetime() + "," +
              (String)rec.channel + "," +
              (String)frequency + "," +
              (String)rec.rssi + "," +
              gps.getLat() + "," +
              gps.getLon() + "," +
              gps.getAltitudeCsv() + "," +
              gps.getAccuracy() + ",,0," +
              type;

            if (wifi_ops.admitCoreRecord(buffer, bssid, wardrive_line + "\n", gps.getFixStatus(), type == "BLE")) {
              Logger::log(GUD_MSG, wardrive_line);
              if (type == "WIFI") {
                corePopularity.observe(rec.channel, is_6ghz);
                wifi_ops.setCurrentNetCount(wifi_ops.getCurrentNetCount() + 1);
                wifi_ops.setTotalNetCount(wifi_ops.getTotalNetCount() + 1);

                if (is_6ghz) {
                  wifi_ops.setCurrent6gCount(wifi_ops.getCurrent6gCount() + 1);
                } else if (rec.channel > 14) {
                  wifi_ops.setCurrent5gCount(wifi_ops.getCurrent5gCount() + 1);
                } else {
                  wifi_ops.setCurrent2g4Count(wifi_ops.getCurrent2g4Count() + 1);
                }
              } else if (type == "BLE") {
                wifi_ops.setCurrentBLECount(wifi_ops.getCurrentBLECount() + 1);
                wifi_ops.setTotalBLECount(wifi_ops.getTotalBLECount() + 1);
              }

              // Roll log file if entry limit reached
              uint32_t total_entries = wifi_ops.getCurrent2g4Count() +
              wifi_ops.getCurrent5gCount() +
              wifi_ops.getCurrent6gCount() +
              wifi_ops.getCurrentBLECount();
              if (total_entries >= LOG_ROLL_ENTRIES) {
                Logger::log(STD_MSG, "[LOG] Rolling log — " +
                String(LOG_ROLL_ENTRIES) + " entries reached");
                if (wifi_ops.startLog(LOG_FILE_NAME)) {
                  wifi_ops.setCurrent2g4Count(0);
                  wifi_ops.setCurrent5gCount(0);
                  wifi_ops.setCurrent6gCount(0);
                  wifi_ops.setCurrentBLECount(0);
                  wifi_ops.setCurrentNetCount(0);
                }
              }
            }
          }
        } else { Bench::add(Bench::ParseFailed); }
      }

      //if (slot >= 0 && isNewNode) {
      //  wifi_ops.handleNodeTopologyChange();
      //}

      // Do NOT send admin here; wait for heartbeat/check-in window
      return;
    }

    // Unknown / unhandled type on CORE
    Serial.printf("CORE: RX unknown type %u from %s | RSSI %d dBm\n",
                  msgType, srcMacStr, rssi);
    return;
  }

  if (wifi_ops.run_mode == NODE_MODE) {

    if (g_core_mac_configured &&
        !coreMacMatches(g_configured_core_mac, info->src_addr)) {
      Serial.printf("NODE: Ignoring packet from non-configured Core %s\n", srcMacStr);
      return;
    }

    if (msgType == MSG_CORE_REPLY) {
      if (len < (int)sizeof(enow_text_msg_t)) return;

      memcpy(g_core_mac, info->src_addr, 6);
      g_have_core = true;
      const enow_text_msg_t* reply = reinterpret_cast<const enow_text_msg_t*>(data);
      coreDeliveryV2.store(reply->len == 10 && !memcmp(reply->text, "DELIVERY=2", 10), std::memory_order_release);

      char coreStr[18];
      utils.macToStr(g_core_mac, coreStr);
      Serial.printf("NODE: Learned CORE MAC (plaintext reply): %s | RSSI %d dBm\n", coreStr, rssi);

      if (wifi_ops.use_encryption) {
        if (!wifi_ops.addPeerWithMode(g_core_mac, true, lmk)) {
          Logger::log(WARN_MSG, "NODE: Failed to add ENCRYPTED peer for CORE");
          g_secure_ready = false;
        } else {
          g_secure_ready = true;
          Logger::log(GUD_MSG, "NODE: Encrypted peer ready; switching to encrypted heartbeats...");
        }
      } else {
        g_secure_ready = true;
      }

      return;
    }

    if (msgType == ClusterControl::HelloType) {
      ClusterControl::Hello hello;
      bool changed = false;
      if (!coreMacMatches(g_core_mac, info->src_addr) ||
          !ClusterControl::decodeHello(data, len, hello) || !nodeControlBinding.accept(hello, changed)) return;
      if (changed || nodeAwaitingHello) {
        nodeControlLease.bind(hello.coreSession, nodeControlSession);
        nodeCollectionAllowed.store(false, std::memory_order_release);
        nodeBleAllowed.store(false, std::memory_order_release);
        nodeAppliedPending = nodeHadLease = false;
      }
      nodeControlNegotiated = true; nodeAwaitingHello = false;
      return;
    }

    if (msgType == ClusterControl::Assignment) {
      ClusterControl::Message assignment;
      if (!coreMacMatches(g_core_mac, info->src_addr) || nodeAwaitingHello ||
          !ClusterControl::decode(data, len, assignment)) return;
      const auto result = nodeControlLease.apply(assignment, millis());
      if (result == ClusterControl::Application::Rejected) return;
      const auto& range = assignment.range;
      const NodeAssignment previous = {assignment_version, assigned_node_index,
        assigned_node_count, assigned_start_idx, assigned_end_idx};
      assignment_version = range.version; assigned_node_index = range.index;
      assigned_node_count = range.count; assigned_start_idx = range.first; assigned_end_idx = range.last;
      if (nodeAssignmentChanged(previous, range))
        Serial.printf("NODE: New admin assignment v%u | node %u/%u | idx %u-%u\n",
          range.version, range.index, range.count, range.first, range.last);
      nodeCollectionAllowed.store(true, std::memory_order_release);
      nodeBleAllowed.store(assignment.ble, std::memory_order_release);
      nodeHadLease = true; g_have_core = true;
      nodeApplied = assignment; nodeApplied.type = ClusterControl::Applied; nodeAppliedPending = true;
      nodeAppliedRetryAt = millis();
      Serial.printf("NODE control applied generation=%lu ble=%u lease_ms=%u\n",
        (unsigned long)assignment.generation, assignment.ble, assignment.leaseMs);
      return;
    }

    if (msgType == MSG_ADMIN) {
      if (nodeControlNegotiated) return;
      if (len < (int)sizeof(enow_admin_msg_t)) return;

      const enow_admin_msg_t* admin = (const enow_admin_msg_t*)data;

      const NodeAssignment next = {admin->assignment_version, admin->node_index,
        admin->node_count, admin->start_channel_idx, admin->end_channel_idx};
      const NodeAssignment current = {assignment_version, assigned_node_index,
        assigned_node_count, assigned_start_idx, assigned_end_idx};
      if (!validNodeAssignment(next, NUM_SCAN_CHANNELS, MAX_NODES)) {
        Serial.println("NODE: Rejected invalid admin assignment");
        return;
      }
      nodeCollectionAllowed.store(true, std::memory_order_release);
      nodeBleAllowed.store(true, std::memory_order_release);
      if (nodeAssignmentChanged(current, next)) {
        assignment_version = admin->assignment_version;
        assigned_node_index = admin->node_index;
        assigned_node_count = admin->node_count;
        assigned_start_idx = admin->start_channel_idx;
        assigned_end_idx = admin->end_channel_idx;

        Serial.printf("NODE: New admin assignment v%u | node %u/%u | idx %u-%u\n",
                      assignment_version,
                      assigned_node_index,
                      assigned_node_count,
                      assigned_start_idx,
                      assigned_end_idx);
      }

      return;
    }

    // Unknown / unhandled type on NODE
    Serial.printf("NODE: RX unknown type %u from %s | RSSI %d dBm\n",
                  msgType, srcMacStr, rssi);
    return;
  }
}

#ifdef C5_BENCH_MODE
void WiFiOps::debugDropPersistenceAck() {
  if (run_mode != CORE_MODE) { Serial.println("BENCH ACK fault requires CORE role"); return; }
  fixtureAckDrop.arm(millis());
  Serial.println("BENCH fixture persistence ACK drop armed timeout_ms=60000");
}

void WiFiOps::debugNumberedDelivery(unsigned count) {
  if (run_mode != NODE_MODE || !coreDeliveryV2.load() ||
      !nodeCollectionAllowed.load() || !count || count > BenchFixture::SaturationOffers) {
    Serial.printf("BENCH fixture requires assigned v2 Node and count1..%u\n", BenchFixture::SaturationOffers); return;
  }
  portENTER_CRITICAL(&deliveryMux);
  // Single offers may meet a busy queue. Record the actual admission outcome.
  const bool ready = nodeDeliveryPaused && (count == 1 || nodeDelivery.size() == 0) &&
    nodeDeliverySession && nodeDeliverySequence <= UINT32_MAX - count;
  portEXIT_CRITICAL(&deliveryMux);
  if (!ready) { Serial.println("BENCH fixture not ready: check pause, session and batch queue"); return; }
  uint32_t run = esp_random(); if (!run) run = 1;
  Serial.printf("BENCH fixture begin run=%08lx count=%u\n", (unsigned long)run, count);
  for (unsigned index = 0; index < count; ++index) {
    Delivery::Frame frame;
    if (!BenchFixture::format(run, index, frame)) break;
    portENTER_CRITICAL(&deliveryMux);
    frame.id = {nodeDeliverySession, ++nodeDeliverySequence};
    const auto admitted = nodeDelivery.enqueue(frame, millis());
    portEXIT_CRITICAL(&deliveryMux);
    Serial.printf("BENCH fixture enqueue run=%08lx index=%u session=%016llx seq=%lu result=%u\n",
      (unsigned long)run, index, (unsigned long long)frame.id.session,
      (unsigned long)frame.id.sequence, unsigned(admitted));
  }
  Serial.printf("BENCH fixture end run=%08lx\n", (unsigned long)run);
}

void WiFiOps::debugCoreTxFault(bool dropCallback) {
  if (run_mode != CORE_MODE) { Serial.println("BENCH Core TX fault requires CORE role"); return; }
  if (dropCallback) coreTxDropNextCallback.store(true, std::memory_order_release);
  else coreTxRejectNextApi = true;
  Serial.printf("BENCH Core TX fault armed=%s\n", dropCallback ? "drop_callback" : "api_reject");
}

void WiFiOps::debugEarlyAck() {
  if (run_mode != CORE_MODE || use_encryption || !g_record_ack_queue) {
    Serial.println("BENCH ACK probe requires plaintext CORE");
    return;
  }
  drainRecordAcks();
  if (uxQueueMessagesWaiting(g_record_ack_queue) || coreTx.size()) {
    Serial.println("BENCH ACK probe queue_busy");
    return;
  }
  esp_now_peer_info_t original = {};
  bool found = false;
  for (unsigned i = 0; i < MAX_NODES; ++i) {
    if ((node_table[i].flags & NODE_FLAG_ACTIVE) &&
        esp_now_get_peer(node_table[i].mac, &original) == ESP_OK && !original.encrypt) {
      found = true;
      break;
    }
  }
  unsigned char recordedMac[6] = {};
  const bool recordedBle = !observationHistory.sample(recordedMac, ObservationKind::Wifi, millis());
  const bool recorded = !recordedBle || observationHistory.sample(recordedMac, ObservationKind::Ble, millis());
  if (!found || !recorded) {
    Serial.println("BENCH ACK probe requires a peer and recorded history");
    return;
  }
  // Replay an already-seen BSSID: no synthetic record is appended to the log.
  char recordedText[18];
  utils.macToStr(recordedMac, recordedText);
  enow_text_msg_t message = {};
  memcpy(message.magic, MAGIC, 4);
  message.type = MSG_TEXT;
  message.counter = 0xC5AC0001;
  message.len = snprintf(message.text, sizeof(message.text), "%s,,%s,%u,-40,%s",
    recordedText, recordedBle ? "[BLE]" : "[OPEN]", recordedBle ? 0U : 1U,
    recordedBle ? "B" : "W");
  if (esp_now_del_peer(original.peer_addr) != ESP_OK) {
    Serial.println("BENCH ACK probe remove_failed");
    return;
  }
  wifi_pkt_rx_ctrl_t control = {};
  esp_now_recv_info_t info = {original.peer_addr, nullptr, &control};
  coreAckProbeOnly = true;
  processReceivedData(&info, reinterpret_cast<const uint8_t*>(&message), sizeof(message));
  coreAckProbeOnly = false;
  const bool queued = uxQueueMessagesWaiting(g_record_ack_queue) == 1;
  const uint32_t completedBefore = coreTx.counts.completed;
  drainRecordAcks();
  const uint32_t waitStarted = millis();
  while (coreTx.size() && millis() - waitStarted < 2500) {
    serviceCoreTx();
    delay(1);
  }
  if (coreTx.size()) {
    Serial.println("BENCH ACK probe completion_pending; peer left untouched");
    return;
  }
  const bool cleaned = !esp_now_is_peer_exist(original.peer_addr);
  const esp_err_t restored = cleaned ? esp_now_add_peer(&original) : esp_now_mod_peer(&original);
  Serial.printf("BENCH ACK probe queued=%u completed=%u cleaned=%u restored=%u remaining=%u\n",
    queued, coreTx.counts.completed > completedBefore, cleaned, restored == ESP_OK,
    (unsigned)uxQueueMessagesWaiting(g_record_ack_queue));
}

void WiFiOps::debugBenchAssignment() {
  if (run_mode != NODE_MODE) return;
  Serial.printf("NODE: Current admin assignment v%u | node %u/%u | idx %u-%u\n",
    assignment_version, assigned_node_index, assigned_node_count, assigned_start_idx, assigned_end_idx);
}

void WiFiOps::debugBenchReplayAssignment() {
  if (run_mode != NODE_MODE || !g_have_core || assigned_node_count < 2) {
    Serial.println("BENCH assignment replay requires a paired multi-node assignment");
    return;
  }
  const NodeAssignment original = {assignment_version, assigned_node_index,
    assigned_node_count, assigned_start_idx, assigned_end_idx};
  auto matches = [](NodeAssignment a) {
    return !nodeAssignmentChanged(a, {assignment_version, assigned_node_index,
      assigned_node_count, assigned_start_idx, assigned_end_idx});
  };
  auto replay = [](NodeAssignment a) {
    enow_admin_msg_t message = {};
    memcpy(message.magic, MAGIC, 4);
    message.type = MSG_ADMIN;
    message.assignment_version = a.version;
    message.node_index = a.index;
    message.node_count = a.count;
    message.start_channel_idx = a.first;
    message.end_channel_idx = a.last;
    wifi_pkt_rx_ctrl_t control = {};
    esp_now_recv_info_t info = {g_core_mac, nullptr, &control};
    processReceivedData(&info, reinterpret_cast<const uint8_t*>(&message), sizeof(message));
  };
  // Local handler replay only; restore before the main loop resumes scanning.
  const NodeAssignment alternate = {original.version, 0, 1, 0, NUM_SCAN_CHANNELS - 1};
  replay(alternate);
  const bool changed = matches(alternate);
  NodeAssignment invalid = alternate;
  invalid.count = 0;
  replay(invalid);
  const bool rejected = matches(alternate);
  replay(original);
  Serial.printf("BENCH assignment replay changed=%u invalid_rejected=%u restored=%u version=%u\n",
    changed, rejected, matches(original), original.version);
  debugBenchAssignment();
}
#endif

#ifdef C5_BENCH_MODE
void WiFiOps::debugPauseDelivery(bool paused) {
  if (run_mode != NODE_MODE) { Serial.println("BENCH delivery pause requires NODE role"); return; }
  portENTER_CRITICAL(&deliveryMux);
  nodeDeliveryPaused = paused;
  portEXIT_CRITICAL(&deliveryMux);
  Serial.printf("BENCH delivery paused=%u\n", unsigned(paused));
}
#endif

void WiFiOps::serviceNodeDelivery(bool rendezvous) {
  if (run_mode != NODE_MODE) return;
  const uint32_t now = millis();
  static bool hadRendezvous = false;
  static uint32_t lastRendezvous = 0;
  if (rendezvous) {
    hadRendezvous = true;
    lastRendezvous = now;
  }
  DeliveryAckEvent event;
  for (unsigned n = 0; nodeDeliveryAcks && n < NODE_DELIVERY_ACK_DEPTH && xQueueReceive(nodeDeliveryAcks, &event, 0) == pdTRUE; ++n) {
    if (!coreDeliveryV2.load(std::memory_order_acquire) || !coreMacMatches(g_core_mac, event.source)) continue;
    Delivery::Frame ack;
    ack.type = Delivery::Ack; ack.id = {event.session, event.sequence}; ack.status = Delivery::Status(event.status);
    portENTER_CRITICAL(&deliveryMux);
    const auto result = nodeDelivery.acknowledge(ack, now);
    if (result == Delivery::AckResult::Rejected && event.session == nodeDeliverySession &&
        (ack.status == Delivery::Status::RejectedGps || ack.status == Delivery::Status::RejectedGeofence))
      observationHistory.reopen(event.sequence, now, 5000);
    portEXIT_CRITICAL(&deliveryMux);
    Serial.printf("DELIVERY node ack session=%016llx seq=%lu status=%u result=%u\n",
      (unsigned long long)event.session, (unsigned long)event.sequence, event.status, unsigned(result));
  }
  for (unsigned n = 0; n < Delivery::NodeQueueCapacity; ++n) {
    Delivery::Frame expired;
    Delivery::Expiry reason;
    portENTER_CRITICAL(&deliveryMux);
    const uint32_t checkedAt = millis();
    const bool removed = nodeDelivery.expire(checkedAt, expired, reason);
    if (removed && expired.id.session == nodeDeliverySession)
      observationHistory.reopen(expired.id.sequence, checkedAt);
    portEXIT_CRITICAL(&deliveryMux);
    if (!removed) break;
    Serial.printf("DELIVERY node unconfirmed session=%016llx seq=%lu reason=%u\n",
      (unsigned long long)expired.id.session, (unsigned long)expired.id.sequence, unsigned(reason));
  }
  portENTER_CRITICAL(&deliveryMux);
  const bool exhaustedSession = nodeDeliverySequence == UINT32_MAX && nodeDelivery.size() == 0;
  portEXIT_CRITICAL(&deliveryMux);
  if (exhaustedSession) {
    const uint64_t next = (uint64_t(esp_random()) << 32) | esp_random();
    portENTER_CRITICAL(&deliveryMux);
    if (next && next != nodeDeliverySession) {
      observationHistory.clear();
      nodeDeliverySession = next; nodeDeliverySequence = 0;
    }
    portEXIT_CRITICAL(&deliveryMux);
  }
  if (rendezvous && coreDeliveryV2.load(std::memory_order_acquire) && g_have_core &&
      (!use_encryption || g_secure_ready) && !nodeTxPending.load(std::memory_order_relaxed)) {
    Delivery::Frame frame;
    portENTER_CRITICAL(&deliveryMux);
    const bool ready = nodeDelivery.next(now, frame);
    portEXIT_CRITICAL(&deliveryMux);
    if (ready) {
      uint8_t encoded[Delivery::MaxFrame];
      const size_t size = Delivery::encode(frame, encoded, sizeof(encoded));
      const bool peer = esp_now_is_peer_exist(g_core_mac) || addPeerWithMode(g_core_mac, use_encryption, lmk);
      const esp_err_t result = size && peer ? sendNodeFrame(g_core_mac, encoded, size) : ESP_FAIL;
      const uint32_t jitter = esp_random();
      portENTER_CRITICAL(&deliveryMux);
      if (result == ESP_OK) nodeDelivery.sent(frame.id, now, jitter);
      else nodeDelivery.defer(frame.id, now, jitter);
      portEXIT_CRITICAL(&deliveryMux);
      Serial.printf("DELIVERY node tx session=%016llx seq=%lu rc=%d\n",
        (unsigned long long)frame.id.session, (unsigned long)frame.id.sequence, result);
    }
  }
  static uint32_t lastReport = 0;
  if (uint32_t(now - lastReport) >= 10000) {
    lastReport = now;
    portENTER_CRITICAL(&deliveryMux);
    const auto counts = nodeDelivery.counts;
    const size_t depth = nodeDelivery.size(), high = nodeDelivery.highWaterMark();
    const size_t unacknowledged = nodeDelivery.unacknowledged();
    const uint32_t oldest = nodeDelivery.oldestAge(millis());
    portEXIT_CRITICAL(&deliveryMux);
    Serial.printf("DELIVERY node v2=%u depth=%u high=%u admitted=%lu full=%lu sent=%lu persisted=%lu rejected=%lu suppressed=%lu expired_age=%lu expired_attempts=%lu ack_overflow=%lu oldest_ms=%lu unacked=%u window=%u\n",
      coreDeliveryV2.load(), unsigned(depth), unsigned(high), (unsigned long)counts.admitted,
      (unsigned long)counts.full, (unsigned long)counts.sent, (unsigned long)counts.persisted,
      (unsigned long)counts.rejected, (unsigned long)counts.suppressed, (unsigned long)counts.expiredAge,
      (unsigned long)counts.expiredAttempts, (unsigned long)nodeAckOverflow.load(), (unsigned long)oldest,
      unsigned(unacknowledged), unsigned(Delivery::NodeQueue::MaxUnacknowledged));
    Serial.printf("DELIVERY link core=%u secure=%u lease=%u tx_pending=%lu rendezvous_seen=%u rendezvous_age_ms=%lu expired_unsent=%lu rx_capacity=%u capacity=%u\n",
      unsigned(g_have_core), unsigned(!use_encryption || g_secure_ready), unsigned(nodeControlLease.active(now)),
      (unsigned long)nodeTxPending.load(std::memory_order_relaxed), unsigned(hadRendezvous),
      (unsigned long)(hadRendezvous ? now - lastRendezvous : 0), (unsigned long)counts.expiredUnsent,
      clusterRxCapacity, unsigned(Delivery::NodeQueueCapacity));
  }
}

bool WiFiOps::sendDeliveryAck(const uint8_t* destination, uint64_t session,
                             uint32_t sequence, uint8_t status) {
  if (!collectionTransportReady) return false;
  Delivery::Frame ack;
  ack.type = Delivery::Ack; ack.id = {session, sequence}; ack.status = Delivery::Status(status);
  uint8_t encoded[Delivery::HeaderSize];
  const size_t size = Delivery::encode(ack, encoded, sizeof(encoded));
#ifdef C5_BENCH_MODE
  if (size && fixtureAckDrop.consume(ack.id, destination, ack.status, millis())) {
    Serial.printf("BENCH fixture ack dropped session=%016llx seq=%lu status=%u\n",
      (unsigned long long)session, (unsigned long)sequence, unsigned(status));
    return true; // Model an accepted ACK lost before radio delivery; retry must recover it.
  }
#endif
  return size && queueCoreFrame(destination, encoded, size, CoreTx::Kind::DeliveryAck, use_encryption);
}

void WiFiOps::servicePendingDeliveryReplies(uint32_t now) {
  static uint32_t lastSend = 0;
  if (collectionTransportReady && uint32_t(now - lastSend) >= 20) {
    if (auto* entry = deliveryLedger.nextPendingAck(now)) {
      lastSend = now;
      const bool queued = sendDeliveryAck(entry->source, entry->id.session, entry->id.sequence, uint8_t(entry->status));
      entry->nextAck = now + 100;
      if (queued) deliveryLedger.ackQueued(*entry, now);
    }
  }
}

void WiFiOps::serviceCoreRepliesDuringWrite() {
  // Only send statuses already known to the main task. Advance the durable
  // watermark and perform radio restarts after the SD task has returned.
  servicePendingDeliveryReplies(millis());
  serviceCoreTx(false);
}

void WiFiOps::serviceCoreDelivery() {
  if (run_mode != CORE_MODE) return;
  const uint32_t now = millis();
  for (const auto& entry : deliveryLedger.entries)
    if (entry.used && entry.status == Delivery::Status::Received && entry.ticket &&
        entry.ticket <= buffer.persistedThrough()) ++deliveryPersisted;
  deliveryLedger.completeThrough(buffer.persistedThrough(), now);
  servicePendingDeliveryReplies(now);
  static uint32_t lastReport = 0;
  if (uint32_t(now - lastReport) >= 10000) {
    lastReport = now;
    Serial.printf("DELIVERY core admitted=%lu persisted=%lu rejected=%lu suppressed=%lu full=%lu invalid=%lu\n",
      (unsigned long)deliveryAccepted, (unsigned long)deliveryPersisted, (unsigned long)deliveryRejected,
      (unsigned long)deliverySuppressed, (unsigned long)deliveryFull, (unsigned long)deliveryInvalid);
  }
}

void WiFiOps::processDeliveryObservation(const uint8_t* source, const uint8_t* data, size_t length) {
  Delivery::Frame frame;
  if (!Delivery::decode(data, length, frame) || frame.type != Delivery::Observation) {
    ++deliveryInvalid;
    return;
  }
  const uint32_t now = millis();
#ifdef C5_BENCH_MODE
  fixtureAckDrop.observe(frame, source, now);
#endif
  if (auto* old = deliveryLedger.find(source, frame.id)) {
    if (old->status == Delivery::Status::Persisted) old->status = Delivery::Status::DuplicatePersisted;
    old->ackNeeded = true;
    return;
  }
  if (deliveryLedger.cachedGpsRejection(source, frame.id, now)) {
    const bool queued = sendDeliveryAck(source, frame.id.session, frame.id.sequence,
                                        uint8_t(Delivery::Status::RejectedGps));
    deliveryLedger.setGpsRetry(source, frame.id, !queued);
    return;
  }
  auto* entry = deliveryLedger.reserve(source, frame.id, now);
  if (!entry) {
    ++deliveryFull;
    sendDeliveryAck(source, frame.id.session, frame.id.sequence, uint8_t(Delivery::Status::RejectedFull));
    return;
  }
  auto reject = [&](Delivery::Status status, bool retryable) {
    if (retryable) {
      ++deliveryFull;
      sendDeliveryAck(source, frame.id.session, frame.id.sequence, uint8_t(status));
      entry->used = false; // Backpressure must permit a later admission attempt.
    } else {
      ++deliveryRejected;
      entry->status = status; entry->ackNeeded = true;
    }
  };
  enow_text_msg_t text = {};
  text.len = frame.length;
  std::memcpy(text.text, frame.payload, frame.length);
  WardriveRecord record;
  if (!Delivery::validObservation(frame.payload, frame.length) || !parseWardriveLine(text, record)) {
    reject(Delivery::Status::RejectedInvalid, false); return;
  }
  const Delivery::ReceiptKey receiptKey(source, frame.id);
  const Delivery::Receipt receipt = buffer.lookupReceipt(receiptKey);
  if (receipt == Delivery::Receipt::Present) {
    entry->status = Delivery::Status::DuplicatePersisted;
    entry->ackNeeded = true;
    return;
  }
  if (receipt == Delivery::Receipt::StorageError) { reject(Delivery::Status::RejectedStorage, true); return; }
  if (checkGeofences()) { reject(Delivery::Status::RejectedGeofence, false); return; }
  if (!gps.getFixStatus() || gps.getDatetime().isEmpty()) { reject(Delivery::Status::RejectedGps, false); return; }
  uint8_t mac[6] = {};
  utils.convertMacStringToUint8(record.bssid, mac);
  const bool ble = record.type == "B", six = record.type == "W6";
  const auto kind = ble ? ObservationKind::Ble : ObservationKind::Wifi;
  if (observationHistory.seen(mac, kind, now)) {
    ++deliverySuppressed;
    entry->status = Delivery::Status::SuppressedObservation; entry->ackNeeded = true;
    return;
  }
  const uint16_t frequency = ble ? 0 : (six ? wigle6GHzFrequencyMHz(record.channel) : wigleFrequencyMHz(record.channel));
  const String line = record.bssid + "," + wigleCsvField(record.essid) + "," + wigleCsvField(record.security) + "," +
    gps.getDatetime() + "," + String(record.channel) + "," + String(frequency) + "," +
    String(record.rssi) + "," + gps.getLat() + "," + gps.getLon() + "," + gps.getAltitudeCsv() + "," +
    gps.getAccuracy() + ",,0," + (ble ? "BLE" : "WIFI");
  if (!buffer.appendReliable(line + "\n", receiptKey, entry->ticket)) {
    reject(settings.loadSetting<bool>("SavePCAP") ? Delivery::Status::RejectedFull : Delivery::Status::RejectedStorage, true);
    return;
  }
  save_mac(mac, ble);
  ++deliveryAccepted;
  entry->ackNeeded = true; // Received only; serviceCoreDelivery promotes after checked sync.
  Logger::log(GUD_MSG, line);
  if (ble) { ++current_ble_count; ++total_ble_count; }
  else {
    corePopularity.observe(record.channel, six);
    ++current_net_count; ++total_net_count;
    if (six) ++current_6g_count;
    else if (record.channel > 14) ++current_5g_count;
    else ++current_2g4_count;
  }
  if (current_2g4_count + current_5g_count + current_6g_count + current_ble_count >= LOG_ROLL_ENTRIES && startLog(LOG_FILE_NAME))
    current_2g4_count = current_5g_count = current_6g_count = current_ble_count = current_net_count = 0;
}

bool WiFiOps::startESPNow() {
  if (espNowInitialized && !stopCollectionTransport()) return false;
  collectionTransportReady = false;
  if (run_mode == CORE_MODE && !coreControlSession) {
    coreControlSession = (uint64_t(esp_random()) << 32) | esp_random();
    if (!coreControlSession) coreControlSession = 1;
  }
  if (run_mode == NODE_MODE) {
    if (!nodeControlSession) {
      nodeControlSession = (uint64_t(esp_random()) << 32) | esp_random();
      if (!nodeControlSession) nodeControlSession = 1;
      nodeControlBinding.initialize(nodeControlSession, esp_random());
    } else nodeControlBinding.rediscover();
    nodeAwaitingHello = true; nodeAppliedPending = nodeHadLease = false;
    nodeCollectionAllowed.store(false, std::memory_order_release);
    nodeBleAllowed.store(false, std::memory_order_release);
    if (!nodeDeliveryAcks) nodeDeliveryAcks = xQueueCreate(NODE_DELIVERY_ACK_DEPTH, sizeof(DeliveryAckEvent));
    if (!nodeDeliveryAcks) { Logger::log(WARN_MSG, "Delivery ACK queue allocation failed"); return false; }
    if (!nodeDeliverySession) {
      nodeDeliverySession = (uint64_t(esp_random()) << 32) | esp_random();
      if (!nodeDeliverySession) nodeDeliverySession = 1;
    }
  }
  if (run_mode == NODE_MODE && !nodeTxFailures)
    nodeTxFailures = xQueueCreate(NODE_TX_FAILURE_DEPTH, sizeof(uint32_t));
  if (!g_record_ack_queue) g_record_ack_queue = xQueueCreate(8, sizeof(PendingRecordAck));
  if ((run_mode == CORE_MODE || run_mode == NODE_MODE) && !g_cluster_rx_queue)
    g_cluster_rx_queue = createClusterRxQueue();
  if (!g_record_ack_queue || ((run_mode == CORE_MODE || run_mode == NODE_MODE) && !g_cluster_rx_queue) ||
      (run_mode == NODE_MODE && !nodeTxFailures)) {
    Logger::log(WARN_MSG, "ESP-NOW queue allocation failed; receiver not started");
    return false;
  }
  this->setFixedChannel(ESPNOW_CHANNEL);
  uint8_t channel = 0;
  wifi_second_chan_t secondary = WIFI_SECOND_CHAN_NONE;
  if (esp_wifi_get_channel(&channel, &secondary) != ESP_OK || channel != ESPNOW_CHANNEL) {
    Logger::log(WARN_MSG, "ESP-NOW channel verification failed");
    return false;
  }
  this->computeKeysFromEnowKey();

  if (esp_now_init() != ESP_OK) {
    Logger::log(WARN_MSG, "ESP-NOW init failed");
    return false;
  }
  espNowInitialized = true;

  if (esp_now_set_pmk(pmk) != ESP_OK) {
    Logger::log(WARN_MSG, "Warning: esp_now_set_pmk failed");
    stopCollectionTransport();
    return false;
  }

  const esp_err_t rxRegistration = esp_now_register_recv_cb(OnDataRecv);
  const esp_err_t txRegistration = esp_now_register_send_cb([](const esp_now_send_info_t* info, esp_now_send_status_t status) {
    const uint32_t callbackAt = micros();
    Bench::add(status == ESP_NOW_SEND_SUCCESS ? Bench::TxSucceeded : Bench::TxFailed);
#ifdef C5_BENCH_MODE
    const uint8_t type = info && info->data ? wardriverTxType(info->data, 24U + info->data_len) : 0;
    Bench::txResult(type, status == ESP_NOW_SEND_SUCCESS);
#endif
    extern WiFiOps wifi_ops;
#ifdef C5_BENCH_MODE
    if (wifi_ops.run_mode == CORE_MODE && coreTxAwaiting.load(std::memory_order_acquire) &&
        coreTxDropNextCallback.exchange(false, std::memory_order_acq_rel)) {
      coreTxInjectedDrops.fetch_add(1, std::memory_order_relaxed);
      return; // Deliberately leave the in-flight frame waiting for recovery.
    }
#endif
    if (wifi_ops.run_mode == CORE_MODE && coreTxAwaiting.exchange(false, std::memory_order_acq_rel)) {
      coreTxCallbackAt.store(callbackAt, std::memory_order_relaxed);
      coreTxCompletion.store(status == ESP_NOW_SEND_SUCCESS ? 1 : 2, std::memory_order_release);
    }
    if (wifi_ops.run_mode == NODE_MODE) nodeTransmitFinished();
    if (wifi_ops.run_mode == NODE_MODE && status == ESP_NOW_SEND_FAIL && info && info->data)
      queueNodeTxFailure(info->data, 24U + info->data_len);
  });
#ifdef C5_BENCH_MODE
  // Preserve startup timing: report these results from periodic bench status.
  Bench::espNowRegistration(rxRegistration, txRegistration);
#else
  (void)rxRegistration;
  (void)txRegistration;
#endif

  if (rxRegistration != ESP_OK || txRegistration != ESP_OK) {
    Logger::log(WARN_MSG, "ESP-NOW callback registration failed");
    stopCollectionTransport();
    return false;
  }
  collectionTransportReady = true;
  if (this->run_mode == CORE_MODE) {
    Logger::log(STD_MSG, "Role: CORE");
    Logger::log(STD_MSG, "CORE: Fixed channel " + (String)ESPNOW_CHANNEL + ", Waiting for CORE_REQUEST...\n");
  }
  else if (this->run_mode == NODE_MODE) {
    Logger::log(STD_MSG, "Role: NODE");
    Logger::log(STD_MSG, "NODE: Fixed channel " + (String)ESPNOW_CHANNEL + ", probing for CORE...\n");

    String configured_core = settings.loadSetting<String>(CORE_MAC_NAME);
    configured_core.trim();
    g_core_mac_configured = parseCoreMac(configured_core.c_str(), g_configured_core_mac);
    if (!configured_core.isEmpty() && !g_core_mac_configured)
      Logger::log(WARN_MSG, "NODE: Ignoring invalid configured Core MAC");

    if (g_core_mac_configured) {
      memcpy(g_core_mac, g_configured_core_mac, sizeof(g_core_mac));
      char core_mac_string[18];
      formatCoreMac(g_configured_core_mac, core_mac_string);
      Logger::log(STD_MSG, "NODE: Bound to Core " + String(core_mac_string));
    }

    g_have_core = false;
    g_secure_ready = false;
    g_req_interval_ms = REQ_INITIAL_MS;
    g_last_req_ms = millis();
    this->sendCoreRequest();
  }
  return true;
}

bool WiFiOps::stopCollectionTransport() {
  dock_scan_pending = false;
  coreTxNeedsRecovery = false; // Explicit dock/role teardown cancels pending recovery.
  // Deinitialization removes driver peers/callbacks before Wi-Fi is stopped.
  // Retain the application receive/ACK queues for processing after resume.
  // New startup and repeated role teardown can arrive before any SDK init.
  // C5 SDK teardown is unsafe in that state; do not rely on NOT_INIT being returned.
  const esp_err_t result = espNowInitialized ? esp_now_deinit() : ESP_OK;
  if (result != ESP_OK && result != ESP_ERR_ESPNOW_NOT_INIT) {
    Logger::log(WARN_MSG, "ESP-NOW teardown failed");
    return false;
  }
  espNowInitialized = false;
  collectionTransportReady = false;
  coreTxAwaiting.store(false, std::memory_order_release);
  const uint8_t completion = coreTxCompletion.exchange(0, std::memory_order_acq_rel);
  // Preserve already-known outcomes; peer cleanup is unnecessary after deinit.
  if (completion == 3) coreTx.reject(millis());
  else if (completion) coreTx.complete(completion == 1, millis());
  coreTxTemporary = false;
  coreTx.transportStopped(millis());
  nodeTxPending.store(0, std::memory_order_relaxed);
  return true;
}

bool WiFiOps::resumeCollectionRadio() {
  if (!stopCollectionTransport()) return false;
  // Preserve credentials; WiFi.disconnect(true, true) would erase SDK settings.
  if (!WiFi.mode(WIFI_OFF)) return false;
  this->initWiFi();
  if (this->run_mode == CORE_MODE || this->run_mode == NODE_MODE)
    return this->startESPNow();
  return WiFi.getMode() == WIFI_STA;
}

bool WiFiOps::roleUsesBle(int role) const {
#ifdef C5_BENCH_MODE
  if (role == NODE_MODE) return Bench::nodeMode() == 0;
#endif
  // Nodes collect BLE for the Core. Leave its memory available to Wi-Fi.
  return role != CORE_MODE;
}

bool WiFiOps::finishStartup() {
  if (startupComplete) return true;
  const int target = roleRequestState == RoleRequestState::Pending ? roleRequestTarget : run_mode;
  if (target != SOLO_MODE && target != CORE_MODE && target != NODE_MODE) return false;
  // No collection receiver is active while the first file is opened or retried.
  if (target != NODE_MODE && !collectionLogStarted) {
    const uint32_t now = millis();
    if (initialLogPending && uint32_t(now - lastInitialLogAttempt) < 5000) return false;
    lastInitialLogAttempt = now;
    initialLogPending = !startLog(LOG_FILE_NAME);
    if (initialLogPending) return false;
  }
  if (target == NODE_MODE && !startupStaggered) {
    startupStaggered = true;
    delay(random(100, 5000));
  }
  if (roleRequestState == RoleRequestState::Idle && !requestRole(target, false)) return false;
  serviceRoleRequest();
  const bool radioReady = run_mode == SOLO_MODE ? WiFi.getMode() == WIFI_STA && !collectionTransportReady
                                               : collectionTransportReady;
  const bool bleReady = roleUsesBle(run_mode) ? ble_initialized && pBLEScan : !ble_initialized;
  startupComplete = roleRequestState != RoleRequestState::Pending &&
    !roleTransitionFailed && radioReady && bleReady;
  return startupComplete;
}

bool WiFiOps::requestRole(int target, bool persist) {
  if (target != SOLO_MODE && target != CORE_MODE && target != NODE_MODE) return false;
  if (roleRequestState == RoleRequestState::Pending) return false;
#ifdef C5_BENCH_MODE
  persist = false; // All diagnostic mode requests remain RAM-only.
#endif
  roleRequestTarget = target;
  roleRequestPrevious = run_mode;
  roleRequestPreviousScan = current_scan_mode;
  roleRequestPersist = persist;
  roleRequestRestoring = roleRequestAttempted = false;
  roleRequestState = RoleRequestState::Pending;
  return true;
}

const char* WiFiOps::roleRequestStatus() const {
  switch (roleRequestState) {
    case RoleRequestState::Pending: return "pending";
    case RoleRequestState::Applied: return "applied";
    case RoleRequestState::Failed: return "failed";
    default: return "idle";
  }
}

void WiFiOps::serviceRoleRequest() {
  if (roleRequestState != RoleRequestState::Pending || serving ||
      dock_state != DOCK_STATE_NONE) return;
  const uint32_t now = millis();
  if (!roleRequestAttempted) roleRequestStartedAt = now;
  else if (uint32_t(now - roleRequestLastAt) < 100) return;
  const bool expired = roleRequestAttempted && uint32_t(now - roleRequestStartedAt) >= 5000;
  roleRequestAttempted = true;
  roleRequestLastAt = now;

  if (roleRequestRestoring) {
    if (!expired && transitionRole(roleRequestPrevious)) {
      current_scan_mode = roleRequestPreviousScan;
      roleRequestState = RoleRequestState::Failed;
      Serial.println("ROLE request failed; previous role restored");
    } else if (expired) {
      roleTransitionFailed = true;
      current_scan_mode = WIFI_STANDBY;
      roleRequestState = RoleRequestState::Failed;
      Serial.println("ROLE request rollback failed; collection paused");
    }
  } else if (!expired && transitionRole(roleRequestTarget)) {
    if (!roleRequestPersist || settings.saveRole(roleRequestTarget)) {
      roleRequestState = RoleRequestState::Applied;
      Serial.println("ROLE request applied");
    } else {
      roleRequestRestoring = true;
      roleRequestAttempted = false;
      Serial.println("ROLE settings commit failed; restoring previous role");
    }
  } else if (expired) {
    if (run_mode != roleRequestPrevious || roleTransitionFailed) {
      roleRequestRestoring = true;
      roleRequestAttempted = false;
    } else {
      roleRequestState = RoleRequestState::Failed;
      Serial.println("ROLE request timed out; previous role retained");
    }
  }
  if (roleRequestState != RoleRequestState::Pending) g_force_display_redraw = true;
}

bool WiFiOps::transitionRole(int target) {
  if (target != SOLO_MODE && target != CORE_MODE && target != NODE_MODE) return false;
  // The web/admin caller must finish its response and leave admin before switching.
  if (serving || dock_state != DOCK_STATE_NONE) return false;
  uint8_t channel = 0;
  wifi_second_chan_t secondary = WIFI_SECOND_CHAN_NONE;
  const bool radioReady = target == SOLO_MODE ? WiFi.getMode() == WIFI_STA && !collectionTransportReady
    : collectionTransportReady && (target != CORE_MODE ||
      (WiFi.scanComplete() != WIFI_SCAN_RUNNING &&
       esp_wifi_get_channel(&channel, &secondary) == ESP_OK && channel == ESPNOW_CHANNEL));
  const bool bleReady = roleUsesBle(target) ? ble_initialized && pBLEScan : !ble_initialized;
  const bool logReady = target == NODE_MODE || collectionLogStarted;
  if (target == run_mode && !roleTransitionFailed && radioReady && bleReady && logReady)
    return true;

  // A deferred caller may retry: keep Node pairing alive while records drain.
  // Recheck after producers stop below, since callbacks may still enqueue now.
  if (run_mode == NODE_MODE) {
    portENTER_CRITICAL(&deliveryMux);
    const bool pending = nodeDelivery.size() != 0;
    portEXIT_CRITICAL(&deliveryMux);
    if (pending) return false;
  }

  const int previous = run_mode;
  const bool previousActive = previous == SOLO_MODE ? WiFi.getMode() == WIFI_STA && ble_initialized
                                                   : collectionTransportReady;
  const uint8_t previousScan = current_scan_mode;
  current_scan_mode = WIFI_STANDBY;
  if (!deinitBLE()) { current_scan_mode = previousScan; return false; }
  if (previous == SOLO_MODE) serviceSoloBle(SoloBleDepth);
  auto restore = [&]() {
    run_mode = previous;
    if (!previousActive) {
      stopCollectionTransport();
      roleTransitionFailed = true;
      current_scan_mode = WIFI_STANDBY;
      Logger::log(WARN_MSG, "Initial role activation failed; collection paused");
      return false;
    }
    const bool radio = resumeCollectionRadio();
    const bool ble = !roleUsesBle(previous) || initBLE();
    roleTransitionFailed = !(radio && ble);
    current_scan_mode = roleTransitionFailed ? WIFI_STANDBY : previousScan;
    Logger::log(WARN_MSG, roleTransitionFailed ? "Role rollback failed; collection paused"
                                               : "Role transition refused; previous role restored");
    return false;
  };
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING && esp_wifi_scan_stop() != ESP_OK)
    return restore();
  WiFi.scanDelete();
  if (!stopCollectionTransport()) return restore();

  // Callback production is stopped: finish queued packets under their old role.
  // A full legacy ACK queue may prevent progress; leave it intact for rollback.
  for (unsigned batch = 0; g_cluster_rx_queue && batch < CLUSTER_RX_DEPTH; ++batch) {
    const unsigned before = uxQueueMessagesWaiting(g_cluster_rx_queue);
    if (!before) break;
    drainClusterReceives();
    if (uxQueueMessagesWaiting(g_cluster_rx_queue) >= before) break;
  }
  serviceNodeDelivery(false); // Apply already-received ACKs without transmitting.
  portENTER_CRITICAL(&deliveryMux);
  const bool pendingNode = nodeDelivery.size() != 0;
  portEXIT_CRITICAL(&deliveryMux);
  if (pendingNode || (g_cluster_rx_queue && uxQueueMessagesWaiting(g_cluster_rx_queue)) ||
      (g_record_ack_queue && uxQueueMessagesWaiting(g_record_ack_queue))) {
    Logger::log(WARN_MSG, "Role transition busy; pending data retained");
    return restore();
  }
  if (!buffer.flushPending()) {
    Logger::log(WARN_MSG, "Role transition flush failed; pending bytes retained");
    return restore();
  }
  serviceCoreDelivery(); // Retain durable record identities and pending terminal ACKs.

  if (target != NODE_MODE && !collectionLogStarted) {
    lastInitialLogAttempt = millis();
    initialLogPending = !startLog(LOG_FILE_NAME);
    if (initialLogPending) return restore();
  }
  run_mode = target;
  if (!resumeCollectionRadio() || (roleUsesBle(target) && !initBLE())) {
    // A partially initialized target must stop producing before restoring the old role.
    if (!deinitBLE()) {
      roleTransitionFailed = true;
      Logger::log(WARN_MSG, "Role target cleanup failed; collection paused");
      return false;
    }
    return restore();
  }
  if (target != previous) {
    clearMacHistory(); // Producers are not scanning until the next main loop.
    if (target == SOLO_MODE) resetSoloYieldScan();
    if (target == CORE_MODE) corePopularity.reset(scan_channels, NUM_SCAN_CHANNELS);
  }
  roleTransitionFailed = false;
  current_scan_mode = previousScan;
  g_force_display_redraw = true;
  Serial.printf("ROLE transition previous=%d target=%d ready=1\n", previous, target);
  return true;
}

void WiFiOps::derive_key_16(const String& s, uint8_t out16[16]) {
  uint8_t hash[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, (const unsigned char*)s.c_str(), s.length());
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);

  memcpy(out16, hash, 16); // first 16 bytes
}

void WiFiOps::computeKeysFromEnowKey() {
  extern WiFiOps wifi_ops;
  derive_key_16(wifi_ops.esp_now_key + "_pmk", pmk);
  derive_key_16(wifi_ops.esp_now_key + "_lmk", lmk);
}

void WiFiOps::setCurrentScanMode(uint8_t scan_mode) {
  this->current_scan_mode = scan_mode;
}

bool WiFiOps::getHasCore() {
  return g_have_core;
}

bool WiFiOps::getSecureReady() {
  return g_secure_ready;
}

bool WiFiOps::getNodeReady() {
  if (!this->use_encryption && !g_core_mac_configured)
    return true;
  else if (this->getHasCore() &&
           (!this->use_encryption || this->getSecureReady()))
    return true;

  return false;
}

uint8_t WiFiOps::getCurrentScanMode() {
  return this->current_scan_mode;
}

void WiFiOps::setTotalNetCount(uint32_t count) {
  this->total_net_count = count;
}

void WiFiOps::setTotalBLECount(uint32_t count) {
  this->total_ble_count = count;
}

void WiFiOps::setCurrentNetCount(uint32_t count) {
  this->current_net_count = count;
}

void WiFiOps::setCurrent2g4Count(uint32_t count) {
  this->current_2g4_count = count;
}

void WiFiOps::setCurrent5gCount(uint32_t count) {
  this->current_5g_count = count;
}

void WiFiOps::setCurrent6gCount(uint32_t count) {
  this->current_6g_count = count;
}

void WiFiOps::setCurrentBLECount(uint32_t count) {
  this->current_ble_count = count;
}

uint32_t WiFiOps::getTotalNetCount() {
  return this->total_net_count;
}

uint32_t WiFiOps::getTotalBLECount() {
  return this->total_ble_count;
}

uint32_t WiFiOps::getCurrentNetCount() {
  return this->current_net_count;
}

uint32_t WiFiOps::getCurrent2g4Count() {
  return this->current_2g4_count;
}

uint32_t WiFiOps::getCurrent5gCount() {
  return this->current_5g_count;
}

uint32_t WiFiOps::getCurrent6gCount() {
  return this->current_6g_count;
}

uint32_t WiFiOps::getCurrentBLECount() {
  return this->current_ble_count;
}

void WiFiOps::scanBLE() {
  if (!ble_initialized || !pBLEScan) return;
  if (run_mode == NODE_MODE && !nodeBleAllowed.load(std::memory_order_acquire)) return;
#ifdef C5_BENCH_MODE
  if (Bench::nodeMode() != 0 && run_mode == NODE_MODE) return;
#endif
  //Logger::log(STD_MSG, "Starting BLE scan...");
  if (run_mode == SOLO_MODE && !soloBleQueue) {
    static StaticQueue_t control;
    static uint8_t storage[SoloBleDepth * sizeof(SoloBleObservation)];
    soloBleQueue = xQueueCreateStatic(SoloBleDepth, sizeof(SoloBleObservation), storage, &control);
    if (!soloBleQueue) return;
  }
  pBLEScan->clearResults();
  pBLEScan->start(BLE_SCAN_DURATION, false, false);
  //Logger::log(STD_MSG, "Completed BLE scan");
}

int WiFiOps::runWardrive(uint32_t currentTime) {

  int scan_status = -1;
  if (roleTransitionFailed) return scan_status;
  if (run_mode == NODE_MODE && !nodeCollectionAllowed.load(std::memory_order_acquire)) return scan_status;

  // ---- Chunk 5: geofence check ----
  // Only check when we have a GPS fix — no position, no geofence.
  // Dock mode (Chunk 6) handles K1T upload trigger while paused.
  if (gps.getGpsModuleStatus() && gps.getFixStatus()) {
    if (this->checkGeofences()) {
      // Chunk 6: while geofence-paused, periodically scan for trigger SSID
      // so K1T can still trigger a dock+upload even when wardriving is paused.
      if (pollDockScan(currentTime, DOCK_SCAN_INTERVAL) == 1) {
        Logger::log(STD_MSG, "[DOCK] Trigger SSID found during geofence pause");
        dock_state = DOCK_STATE_CONNECTING;
        dock_connect_attempts = 0;
      }
      return -1; // inside a geofence — pause wardriving
    }
  }
  // ---- end geofence check ----

  // Drain a full-band presence check before consuming single-channel collection results.
  if (dock_scan_pending || (watch_dock_return && run_mode == CORE_MODE)) {
    if (pollDockScan(currentTime, DOCK_SCAN_INTERVAL) == 1) {
      dock_state = DOCK_STATE_CONNECTING;
      dock_connect_attempts = 0;
      return scan_status;
    }
    if (dock_scan_pending) return scan_status;
  }

  if ((this->run_mode == SOLO_MODE) || (this->run_mode == NODE_MODE)) {

    // Check GPS status
    if (((gps.getGpsModuleStatus()) && (gps.getFixStatus()) && (sd_obj.supported)) || 
        (this->run_mode == NODE_MODE)) {

      if (run_mode == SOLO_MODE && pBLEScan && pBLEScan->isScanning()) {
#ifdef C5_BENCH_MODE
        if (Bench::consumeBleRoleTrigger()) {
          const bool queued = requestRole(CORE_MODE, false);
          Serial.printf("BENCH BLE role active=1 queued=%u status=%s\n",
            queued, roleRequestStatus());
          serviceRoleRequest();
          Serial.printf("BENCH BLE role result=%s mode=%d scanning=%u\n",
            roleRequestStatus(), run_mode, pBLEScan && pBLEScan->isScanning());
        }
#endif
        return scan_status;
      }

      scan_status = WiFi.scanComplete();
#ifdef C5_BENCH_MODE
      if (scan_status == WIFI_SCAN_RUNNING && run_mode == SOLO_MODE &&
          Bench::consumeWifiRoleTrigger()) {
        const bool queued = requestRole(CORE_MODE, false);
        Serial.printf("BENCH WiFi role active=1 queued=%u status=%s\n",
          queued, roleRequestStatus());
        serviceRoleRequest();
        Serial.printf("BENCH WiFi role result=%s mode=%d scanning=%u\n",
          roleRequestStatus(), run_mode, WiFi.scanComplete() == WIFI_SCAN_RUNNING);
        return scan_status;
      }
#endif

      // Pause if scan is running already
      if (scan_status == WIFI_SCAN_RUNNING) // Scan is still running
        delay(1);
      else if (scan_status == WIFI_SCAN_FAILED) { // Scan is failed or not started
        if (this->run_mode == NODE_MODE)
          this->startNextNodeAssignedScan();
        else
          this->startNextSoloChannelScan();
        if (run_mode == NODE_MODE) delay(100);
        if (WiFi.scanComplete() == WIFI_SCAN_FAILED)
          Logger::log(WARN_MSG, "WiFi scan failed to start!");
      }
      else {
        // ---- Chunk 6: check for trigger SSID in scan results ----
        // Do this BEFORE processWardrive so we can abort gracefully
        // if we need to switch to dock mode.
        String trigSSID = settings.loadSetting<String>(TRIGGER_SSID_NAME);
        if (!dock_misses_needed && !trigSSID.isEmpty() && dockSearchAllowed(currentTime)) {
          for (int j = 0; j < scan_status; j++) {
            if (WiFi.SSID(j) == trigSSID) {
              Logger::log(STD_MSG, "[DOCK] Trigger SSID detected in scan: " + trigSSID);
              WiFi.scanDelete();
              this->dock_state            = DOCK_STATE_CONNECTING;
              this->dock_connect_attempts = 0;
              return scan_status; // main() will call runDockMode next cycle
            }
          }
        }
        // ---- end trigger SSID check ----

        // SOLO now scans one channel at a time, so retain the counters across
        // the full channel cycle. NODE scans continue to reset per assignment.
        if ((this->run_mode == NODE_MODE) || solo_reset_counters_on_result) {
          this->current_net_count = 0;
          this->current_ble_count = 0;
          this->current_2g4_count = 0;
          this->current_5g_count = 0;
          this->current_6g_count = 0;
          solo_reset_counters_on_result = false;
        }

        // Scan has completed and is number of networks found
        // Handle the scan results
        uint16_t new_unique_networks = this->processWardrive(scan_status);

        if (this->run_mode == SOLO_MODE)
          this->completeSoloChannelScan(new_unique_networks);

        // Delete the scan data
        WiFi.scanDelete();

        // Only a completed all-channel scan can establish that the dock is absent.
        if (dock_misses_needed) {
          pollDockScan(currentTime, DOCK_SCAN_INTERVAL);
          if (dock_scan_pending) return scan_status;
        }

        // Scan BLE here
        const bool solo_ble_due =
          (this->run_mode == SOLO_MODE) &&
          (millis() - solo_last_ble_scan_ms >= SOLO_BLE_INTERVAL_MS);
        if (solo_ble_due ||
            ((this->run_mode == NODE_MODE) &&
             (current_assigned_scan_idx == assigned_start_idx))) {
          this->scanBLE();
          if (solo_ble_due)
            solo_last_ble_scan_ms = millis();
        }

        if (run_mode == SOLO_MODE && solo_ble_due) return scan_status;
        while (run_mode == NODE_MODE && pBLEScan && pBLEScan->isScanning()) {
          drainClusterReceives();
          serviceNodeControl();
          serviceNodeDelivery();
          delay(1);
        }

        if ((this->run_mode == NODE_MODE) && (current_assigned_scan_idx == assigned_start_idx))
          this->runAdminWindowAfterScanCycle();

        // Continue the role-specific channel scan sequence.
        if (this->run_mode == NODE_MODE)
          this->startNextNodeAssignedScan();
        else
          this->startNextSoloChannelScan();
      }
    }
  }

  return scan_status;
}

// ============================================================
// Chunk 5: Geofence — Haversine distance, cache loader,
//           and zone check with enter/exit logging
// ============================================================

// Haversine formula — returns great-circle distance in metres.
// Accurate to within ~0.5% which is well within any practical
// geofence radius.
float WiFiOps::haversineDistance(float lat1, float lon1,
                                  float lat2, float lon2) {
  const float R = 6371000.0f; // Earth mean radius, metres
  float phi1  = lat1 * DEG_TO_RAD;
  float phi2  = lat2 * DEG_TO_RAD;
  float dphi  = (lat2 - lat1) * DEG_TO_RAD;
  float dlam  = (lon2 - lon1) * DEG_TO_RAD;

  float a = sinf(dphi / 2.0f) * sinf(dphi / 2.0f) +
            cosf(phi1) * cosf(phi2) *
            sinf(dlam / 2.0f) * sinf(dlam / 2.0f);
  float c = 2.0f * atan2f(sqrtf(a), sqrtf(1.0f - a));
  return R * c;
}

// Parse all geo_0..geo_4 settings into geo_cache[].
// Called once from begin() and on-demand via reloadGeofenceCache().
// An entry is marked valid only when radius > 0 and lat/lon are set.
void WiFiOps::loadGeofenceCache() {
  int valid_count = 0;

  for (int i = 0; i < MAX_GEOFENCES; i++) {
    geo_cache[i].valid = false;

    String geoStr = settings.loadSetting<String>("geo_" + String(i));
    if (geoStr.isEmpty()) continue;

    DynamicJsonDocument doc(256);
    if (deserializeJson(doc, geoStr) != DeserializationError::Ok) {
      Logger::log(WARN_MSG, "[GEO] Bad JSON for geo_" + String(i));
      continue;
    }

    float  lat   = doc["lat"]   | 0.0f;
    float  lon   = doc["lon"]   | 0.0f;
    int    rad   = doc["rad"]   | 0;
    String label = doc["label"] | "";

    if (rad <= 0) continue;           // unconfigured slot
    if (lat == 0.0f && lon == 0.0f) continue; // default placeholder

    geo_cache[i].lat   = lat;
    geo_cache[i].lon   = lon;
    geo_cache[i].rad   = rad;
    geo_cache[i].label = label.isEmpty() ? ("Zone " + String(i + 1)) : label;
    geo_cache[i].valid = true;
    valid_count++;

    Logger::log(GUD_MSG, "[GEO] Loaded zone " + String(i + 1) +
                ": \"" + geo_cache[i].label +
                "\" lat=" + String(lat, 6) +
                " lon=" + String(lon, 6) +
                " rad=" + String((int)(rad * 3.28084)) + "ft");
  }

  geo_cache_loaded = true;
  Logger::log(STD_MSG, "[GEO] Cache loaded: " + String(valid_count) +
              " active zone(s)");
}

// Public: invalidate cache so it reloads on next checkGeofences() call.
// Call this after saving new geofence settings.
void WiFiOps::reloadGeofenceCache() {
  geo_cache_loaded = false;
  Logger::log(STD_MSG, "[GEO] Cache invalidated — will reload on next check");
}

// Check whether the current GPS position falls inside any configured zone.
// Handles enter/exit state transitions with logging and TFT feedback.
// Returns true if inside any zone (wardriving should pause).
bool WiFiOps::checkGeofences(char* dist_str, size_t dist_str_len) {
  if (Bench::bypassGeofence()) {
    if (dist_str && dist_str_len) dist_str[0] = '\0';
    return false;
  }
  // Lazy-load cache if not yet populated
  if (!geo_cache_loaded)
    this->loadGeofenceCache();

  // Quick exit if no zones are configured
  bool any_valid = false;
  for (int i = 0; i < MAX_GEOFENCES; i++) {
    if (geo_cache[i].valid) {
      any_valid = true;
      break;
    }
  }
  if (!any_valid)
    return false;

  float cur_lat = gps.getLat().toFloat();
  float cur_lon = gps.getLon().toFloat();

  for (int i = 0; i < MAX_GEOFENCES; i++) {
    if (!geo_cache[i].valid)
      continue;

    float dist = this->haversineDistance(
      cur_lat,
      cur_lon,
      geo_cache[i].lat,
      geo_cache[i].lon);

    if (dist <= (float)geo_cache[i].rad) {
      // Populate caller's distance string if supplied
      if (dist_str && dist_str_len > 0) {
        int dist_ft = (int)(dist * 3.28084f);

        if (dist_ft >= 5280) {
          snprintf(
            dist_str,
            dist_str_len,
            "%.2fmi",
            dist_ft / 5280.0f);
        } else {
          snprintf(
            dist_str,
            dist_str_len,
            "%dft",
            dist_ft);
        }
      }

      // Inside this zone
      bool was_in = this->in_geofence;
      bool label_changed = (this->current_geo_label != geo_cache[i].label);

      if (!was_in || label_changed) {
        this->in_geofence = true;
        this->current_geo_label = geo_cache[i].label;

        Logger::log(
          STD_MSG,
          "[GEO] Entered zone: \"" +
          this->current_geo_label +
          "\"  dist=" +
          String((int)(dist * 3.28084)) +
          "ft  rad=" +
          String((int)(geo_cache[i].rad * 3.28084)) +
          "ft");

        display.clearScreen();
        display.tft->setCursor(0, 0);
        display.tft->setTextColor(ST77XX_YELLOW, ST77XX_BLACK);
        display.tft->println("GEOFENCE PAUSED");
        display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);

        int dist_ft = (int)(dist * 3.28084f);

        String display_dist =
          (dist_ft >= 5280)
            ? String(dist_ft / 5280.0f, 2) + "mi"
            : String(dist_ft) + "ft";

        display.tft->println(
          this->current_geo_label + " " + display_dist);

        this->geo_display_shown = true;
      }

      return true;
    }
  }

  // Not inside any zone — handle exit transition
  if (this->in_geofence) {
    Logger::log(
      STD_MSG,
      "[GEO] Exited zone: \"" +
      this->current_geo_label +
      "\" — resuming wardrive");

    this->in_geofence = false;
    this->current_geo_label = "";
    this->geo_display_shown = false;

    display.clearScreen();
  }

  return false;
}

// ============================================================
// Chunk 4: SSID exclusion helper
// Checks a sanitized SSID against the caller's pre-loaded
// exclusion list. Empty exclusion slots are skipped.
// Comparison is case-sensitive (SSIDs are case-sensitive).
// ============================================================
bool WiFiOps::isSSIDExcluded(const String& ssid,
                              const String* list, int count) {
  if (ssid.isEmpty()) return false;
  String legacy = ssid;
  legacy.replace(",", "_"); // Honor exclusion entries saved by older firmware.
  for (int i = 0; i < count; i++) {
    if (!list[i].isEmpty() && (list[i] == ssid || list[i] == legacy))
      return true;
  }
  return false;
}

uint16_t WiFiOps::processWardrive(uint16_t networks) {
  uint16_t new_unique_networks = 0;

  // ---- Chunk 4: load exclusion list once per scan cycle ----
  // Doing this outside the network loop avoids re-parsing the
  // settings JSON for every scanned network.
  String exclusions[MAX_SSID_EXCLUSIONS];
  int exclusion_count = 0;
  for (int e = 0; e < MAX_SSID_EXCLUSIONS; e++) {
    exclusions[e] = settings.loadSetting<String>("sx_" + String(e));
    if (!exclusions[e].isEmpty()) exclusion_count++;
  }

  // Process results if networks found
  if (networks > 0) {
    for (int i = 0; i < networks; i++) {
      #ifdef HAS_ACTIVITY_LED
      if (this->run_mode == SOLO_MODE)
        digitalWrite(LED_PIN, HIGH);
      #endif
      uint8_t *this_bssid_raw = WiFi.BSSID(i);

      if (this->run_mode == NODE_MODE) Bench::add(Bench::NodeWifiDiscovered);
      if (this->run_mode == NODE_MODE ? this->seenNodeObservation(this_bssid_raw, false) : this->seen_mac(this_bssid_raw)) {
        if (this->run_mode == NODE_MODE) Bench::add(Bench::NodeWifiHistoryFiltered);
        continue;
      }

      if (this->run_mode == SOLO_MODE) {

        // ---- Chunk 4: SSID exclusion check ----
        // Pull SSID before the counters so excluded networks
        // don't inflate the displayed scan count.
        String ssid = WiFi.SSID(i);

        if (exclusion_count > 0 &&
            this->isSSIDExcluded(ssid, exclusions, MAX_SSID_EXCLUSIONS)) {
          Logger::log(STD_MSG, "[EXCL] Skipping excluded SSID: \"" + ssid + "\"");
          #ifdef HAS_ACTIVITY_LED
          digitalWrite(LED_PIN, LOW);
          #endif
          continue;
        }
        // ---- end exclusion check ----

        this->setCurrentNetCount(this->getCurrentNetCount() + 1);
        this->setTotalNetCount(this->getTotalNetCount() + 1);
        new_unique_networks++;

        if (WiFi.channel(i) > 14)
          this->setCurrent5gCount(this->getCurrent5gCount() + 1);
        else
          this->setCurrent2g4Count(this->getCurrent2g4Count() + 1);

        const bool do_save = gps.getFixStatus();
        const uint16_t channel = WiFi.channel(i);
        String wardrive_line = WiFi.BSSIDstr(i) + "," + wigleCsvField(ssid) + "," + this->security_int_to_string(WiFi.encryptionType(i)) + "," + gps.getDatetime() + "," + (String)channel + "," + (String)wigleFrequencyMHz(channel) + "," + (String)WiFi.RSSI(i) + "," + gps.getLat() + "," + gps.getLon() + "," + gps.getAltitudeCsv() + "," + gps.getAccuracy() + ",,0,WIFI";
        Logger::log(GUD_MSG, (String)this->mac_history_cursor + " | " + wardrive_line);

        #ifdef HAS_ACTIVITY_LED
        if (this->run_mode == SOLO_MODE)
          digitalWrite(LED_PIN, LOW);
        #endif

        if (do_save) {
          if (buffer.append(wardrive_line + "\n")) this->save_mac(this_bssid_raw);
        }
      }
      else if (this->run_mode == NODE_MODE) {
        String ssid = WiFi.SSID(i);

        // ---- Chunk 4: exclusion filter for NODE_MODE too ----
        if (exclusion_count > 0 &&
            this->isSSIDExcluded(ssid, exclusions, MAX_SSID_EXCLUSIONS)) {
          Logger::log(STD_MSG, "[EXCL] Node skipping excluded SSID: \"" + ssid + "\"");
          Bench::add(Bench::NodeWifiExcluded);
          continue;
        }

        // Nodes forward records instead of saving locally, but their display
        // should still reflect the unique Wi-Fi networks found this cycle.
        this->setCurrentNetCount(this->getCurrentNetCount() + 1);
        this->setTotalNetCount(this->getTotalNetCount() + 1);
        if (WiFi.channel(i) > 14)
          this->setCurrent5gCount(this->getCurrent5gCount() + 1);
        else
          this->setCurrent2g4Count(this->getCurrent2g4Count() + 1);

        String enow_line = WiFi.BSSIDstr(i) + "," + ssid + "," + this->security_int_to_string(WiFi.encryptionType(i)) + "," + (String)WiFi.channel(i) + "," + (String)WiFi.RSSI(i) + ",W";
        Logger::log(GUD_MSG, (String)this->mac_history_cursor + " | " + enow_line);
        this->sendNodeObservation(this_bssid_raw, enow_line);
      }
    }
  }

  #ifdef HAS_ACTIVITY_LED
  if (this->run_mode == SOLO_MODE)
    digitalWrite(LED_PIN, LOW);
  #endif

  return new_unique_networks;
}

bool WiFiOps::seen_mac(unsigned char* mac, bool ble) {
  portENTER_CRITICAL(&deliveryMux);
  const bool seen = observationHistory.seen(mac, ble ? ObservationKind::Ble : ObservationKind::Wifi, millis());
  portEXIT_CRITICAL(&deliveryMux);
  return seen;
}

void WiFiOps::save_mac(unsigned char* mac, bool ble) {
  portENTER_CRITICAL(&deliveryMux);
  rememberMacLocked(*this, mac, ble ? ObservationKind::Ble : ObservationKind::Wifi, millis());
  portEXIT_CRITICAL(&deliveryMux);
}

String WiFiOps::security_int_to_string(int security_type) {
  //Provide a security type int from WiFi.encryptionType(i) to convert it to a String which Wigle CSV expects.
  String authtype = "";

  switch (security_type) {
    case WIFI_AUTH_OPEN:
      authtype = "[OPEN]";
      break;
  
    case WIFI_AUTH_WEP:
      authtype = "[WEP]";
      break;
  
    case WIFI_AUTH_WPA_PSK:
      authtype = "[WPA_PSK]";
      break;
  
    case WIFI_AUTH_WPA2_PSK:
      authtype = "[WPA2_PSK]";
      break;
  
    case WIFI_AUTH_WPA_WPA2_PSK:
      authtype = "[WPA_WPA2_PSK]";
      break;
  
    case WIFI_AUTH_WPA2_ENTERPRISE:
      authtype = "[WPA2]";
      break;

    //Requires at least v2.0.0 of https://github.com/espressif/arduino-esp32/
    case WIFI_AUTH_WPA3_PSK:
      authtype = "[WPA3_PSK]";
      break;

    case WIFI_AUTH_WPA2_WPA3_PSK:
      authtype = "[WPA2_WPA3_PSK]";
      break;

    case WIFI_AUTH_WAPI_PSK:
      authtype = "[WAPI_PSK]";
      break;
        
    default:
      authtype = "[UNDEFINED]";
  }

  return authtype;
}

void WiFiOps::clearMacHistory() {
  portENTER_CRITICAL(&deliveryMux);
  observationHistory.clear();
  portEXIT_CRITICAL(&deliveryMux);
}

bool WiFiOps::admitCoreRecord(Buffer& target, unsigned char* mac, String line, bool hasFix, bool ble) {
  const auto kind = ble ? ObservationKind::Ble : ObservationKind::Wifi;
  if (observationHistory.seen(mac, kind, millis())) { Bench::add(Bench::Duplicate); return false; }
  if (!hasFix) { Bench::add(Bench::NoGps); return false; }
  Bench::add(Bench::AppendAttempt);
  if (!target.append(line)) return false;
  save_mac(mac, ble);
  return true;
}

#ifdef C5_BENCH_MODE
void WiFiOps::debugAdmissionTest(fs::FS& storage) {
  HistoryProbe restore(mac_history_cursor);
  if (!restore) { Serial.println("BENCH admission history snapshot allocation failed"); return; }
  Buffer probe;
  Buffer disabled;
  const String line = "BENCH-ADMISSION\n";
  unsigned passed = 0;
  for (unsigned fault = 0; fault < 3; ++fault) {
    unsigned char mac[] = {0x02, 0xC5, 0xBA, 0xAD, 0x00, (unsigned char)fault};
    if (seen_mac(mac)) { Serial.println("BENCH admission test MAC already present"); return; }
    probe.logOpen("bench-admission", &storage, false);
    if (fault == 2) {
      String fill;
      fill.reserve(BUF_SIZE);
      for (unsigned i = 0; i < BUF_SIZE - 8; ++i) fill += 'x';
      probe.append(fill);
      probe.append(fill);
    }
    const bool rejected = !admitCoreRecord(fault == 1 ? disabled : probe, mac, line, fault != 0);
    const bool retryable = !seen_mac(mac);
    probe.logOpen("bench-admission-retry", &storage, false);
    const bool accepted = admitCoreRecord(probe, mac, line, true);
    const bool duplicate = !admitCoreRecord(probe, mac, line, true);
    probe.save();
    File check = storage.open(probe.getFileName(), FILE_READ);
    bool exact = check && check.size() == line.length();
    for (unsigned i = 0; exact && i < line.length(); ++i) exact = check.read() == (uint8_t)line[i];
    check.close();
    observationHistory.erase(mac, ObservationKind::Wifi);
    passed += rejected && retryable && accepted && duplicate && exact;
    Serial.printf("BENCH admission fault=%u rejected=%u retryable=%u accepted=%u duplicate=%u exact=%u\n",
      fault, rejected, retryable, accepted, duplicate, exact);
  }
  Serial.printf("BENCH admission result=%u/3\n", passed);
  unsigned char typedMac[] = {0x02, 0xC5, 0xBA, 0xAD, 0x01, 0xFF};
  const String wifiLine = "BENCH-HISTORY-WIFI\n", bleLine = "BENCH-HISTORY-BLE\n";
  const bool opened = probe.logOpen("bench-history", &storage, false);
  const bool wifi = opened && admitCoreRecord(probe, typedMac, wifiLine, true, false);
  const bool ble = opened && admitCoreRecord(probe, typedMac, bleLine, true, true);
  const bool wifiDuplicate = !admitCoreRecord(probe, typedMac, wifiLine, true, false);
  const bool bleDuplicate = !admitCoreRecord(probe, typedMac, bleLine, true, true);
  probe.save();
  const String expected = wifiLine + bleLine;
  File check = storage.open(probe.getFileName(), FILE_READ);
  bool exact = check && check.size() == expected.length();
  for (unsigned i = 0; exact && i < expected.length(); ++i) exact = check.read() == (uint8_t)expected[i];
  check.close();
  // Exercise the installed tables in both directions without appending fake RF rows.
  bool isolated = true;
  for (auto protectedKind : {ObservationKind::Wifi, ObservationKind::Ble}) {
    const auto otherKind = protectedKind == ObservationKind::Wifi ? ObservationKind::Ble : ObservationKind::Wifi;
    observationHistory.clear();
    observationHistory.remember(typedMac, protectedKind, millis());
    uint8_t churn[6] = {2, 0xC5, 0xBA, 0xAD, 0, 0};
    for (unsigned i = 0; i <= mac_history_len; ++i) {
      churn[4] = i >> 8; churn[5] = i;
      observationHistory.remember(churn, otherKind, millis());
    }
    isolated &= observationHistory.seen(typedMac, protectedKind, millis());
  }
  Serial.printf("BENCH history isolation=%u slots_per_radio=%u\n", isolated, unsigned(mac_history_len));
  observationHistory.erase(typedMac, ObservationKind::Wifi);
  observationHistory.erase(typedMac, ObservationKind::Ble);
  Serial.printf("BENCH history typed wifi=%u ble=%u wifi_duplicate=%u ble_duplicate=%u exact=%u\n",
    wifi, ble, wifiDuplicate, bleDuplicate, exact);
}
#endif

bool WiFiOps::startLog(String file_name) {
  // Build WiGLE-convention filename: wigle-YYYY-MM-DDTHHMMSS+0000.log
  // Falls back to base file_name if GPS has no fix yet
  String timestamped_name = file_name;
  if (gps.getFixStatus()) {
    char fname[48];
    String dt = gps.getDatetime(); // UTC, e.g. "2026-05-01 13:34:37"
    if (dt.length() >= 10) {
      // Extract fields robustly
      int y = dt.substring(0, 4).toInt();
      int mo = dt.substring(5, dt.indexOf('-', 5)).toInt();
      int rest = dt.indexOf('-', 5);
      int d  = dt.substring(rest + 1, dt.indexOf(' ')).toInt();
      int sp = dt.indexOf(' ');
      int h  = dt.substring(sp + 1, dt.indexOf(':', sp)).toInt();
      int c1 = dt.indexOf(':', sp);
      int mi = dt.substring(c1 + 1, dt.indexOf(':', c1 + 1)).toInt();
      int c2 = dt.indexOf(':', c1 + 1);
      int s  = dt.substring(c2 + 1).toInt();
      snprintf(fname, sizeof(fname), "wigle-%04d-%02d-%02dT%02d%02d%02d+0000",
               y, mo, d, h, mi, s);
      timestamped_name = String(fname);
    }
  }

  if (!buffer.logOpen(
    timestamped_name,
    #if defined(HAS_SD)
      sd_obj.supported ? &SD :
    #endif
    NULL,
    false, true
  )) {
    Logger::log(WARN_MSG, "Log open deferred; retaining previous destination");
    return false;
  }

  String header_line = WIGLE_CSV_PREHEADER(FIRMWARE_VERSION, DEVICE_NAME) "\n";
  header_line += WIGLE_CSV_COLUMNS;
  if (!buffer.append(header_line + "\n")) return false;
  collectionLogStarted = true;
  initialLogPending = false;
  Logger::log(GUD_MSG, "Log started: " + timestamped_name + ".log");
  return true;
}

void WiFiOps::initWiFi(bool set_country) {
  if (set_country) {
    Logger::log(STD_MSG, "Setting country code...");
    esp_wifi_init(&cfg);
    esp_wifi_set_country(&country);
  }

  WiFi.STA.begin();
  WiFi.setBandMode(WIFI_BAND_MODE_AUTO);
  delay(100);
}

bool WiFiOps::deinitBLE() {
  if (!ble_initialized) {
    Logger::log(STD_MSG, "BLE already deinitialized, skipping");
    return true;
  }
  Logger::log(STD_MSG, "Deinitializing BLE...");
  if (pBLEScan != nullptr) {
    if (pBLEScan->isScanning()) {
      if (!pBLEScan->stop()) {
        Logger::log(WARN_MSG, "BLE scan stop failed; retaining lifecycle state");
        return false;
      }
      const uint32_t started = millis();
      while (pBLEScan->isScanning()) {
        if (uint32_t(millis() - started) >= 5000) {
          Logger::log(WARN_MSG, "BLE scan stop timed out; retaining lifecycle state");
          return false;
        }
        delay(10);
        esp_task_wdt_reset();
      }
    }
    pBLEScan->clearResults();
    pBLEScan->setScanCallbacks(nullptr);
  }
  // Retain the library-owned scan singleton across teardown/reinitialization.
  if (!NimBLEDevice::deinit(false)) {
    if (pBLEScan) pBLEScan->setScanCallbacks(&ble_scan_callbacks, false);
    Logger::log(WARN_MSG, "BLE deinitialization failed; leaving lifecycle state active");
    return false;
  }
  pBLEScan = nullptr;
  ble_initialized = false;
  Logger::log(STD_MSG, "Finished deinitializing BLE");
  return true;
}

bool WiFiOps::initBLE() {
  if (ble_initialized) {
    Logger::log(STD_MSG, "BLE already initialized, skipping");
    return pBLEScan != nullptr && NimBLEDevice::isInitialized();
  }
  if (!NimBLEDevice::init("")) {
    Logger::log(WARN_MSG, "BLE initialization failed");
    return false;
  }
  pBLEScan = NimBLEDevice::getScan();
  if (!pBLEScan) {
    Logger::log(WARN_MSG, "BLE scan allocation failed");
    NimBLEDevice::deinit(false);
    ble_initialized = NimBLEDevice::isInitialized();
    return false;
  }
  pBLEScan->setScanCallbacks(&ble_scan_callbacks, false);
  pBLEScan->setActiveScan(true);
  pBLEScan->setDuplicateFilter(false);
  pBLEScan->setMaxResults(0);
  ble_initialized = true;
  return true;
}

// A tap can occur while the Wi-Fi driver or an HTTP handler owns the main loop.
static volatile bool adminSelectPressed = false;
#if C_BTN >= 0
static void ARDUINO_ISR_ATTR onAdminSelect() {
  adminSelectPressed = true;
}
#endif

bool WiFiOps::tryConnectToWiFi(unsigned long timeoutMs) {

  display.clearScreen();
  display.tft->setCursor(0, 0);
  display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);

  // Check if file exists
  if (!SPIFFS.exists(WIFI_CONFIG)) {
    Logger::log(WARN_MSG, "No saved WiFi config found.");
    return false;
  }

  display.tft->print("Joining WiFi: ");

  this->user_ap_ssid = settings.loadSetting<String>("s");
  this->user_ap_password = settings.loadSetting<String>("p");
  this->wigle_user = settings.loadSetting<String>("wu");
  this->wigle_token = settings.loadSetting<String>("wt");

  Logger::log(STD_MSG, "Attempting to connect with: ");
  Logger::log(STD_MSG, this->user_ap_ssid);
  display.tft->print(this->user_ap_ssid);
  display.tft->println("...");

  // Connect to WiFi with AP credentials
  WiFi.mode(WIFI_STA);
  WiFi.begin(this->user_ap_ssid.c_str(), this->user_ap_password.c_str());

  // Wait while we connect
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
    if (adminSelectPressed) return false;
    delay(10);
  }

  // Output status of connection attempt
  if (WiFi.status() == WL_CONNECTED) {
    display.clearScreen();
    display.tft->setCursor(0, 0);
    display.tft->print("Connected: ");
    display.tft->println(this->user_ap_ssid);
    display.tft->print("IP: ");
    display.tft->println(WiFi.localIP());
    Logger::log(GUD_MSG, "WiFi connected!");
    Logger::log(GUD_MSG, "IP address: " + WiFi.localIP().toString());
    return true;
  } else {
    Logger::log(WARN_MSG, "Failed to connect to WiFi.");
    display.tft->println("Failed to connect");
    WiFi.disconnect(true);
    return false;
  }
}

void WiFiOps::startAccessPoint() {
  this->admin_ap_ssid = settings.loadSetting<String>(ADMIN_AP_SSID_NAME);
  this->admin_ap_password = settings.loadSetting<String>(ADMIN_AP_PASS_NAME);
  if (this->admin_ap_ssid.isEmpty()) {
    this->admin_ap_ssid = "c5wardriver";
    settings.saveSetting<bool>(ADMIN_AP_SSID_NAME, this->admin_ap_ssid);
  }
  if (this->admin_ap_password.isEmpty()) {
    this->admin_ap_password = "c5wardriver";
    settings.saveSetting<bool>(ADMIN_AP_PASS_NAME, this->admin_ap_password);
  }
  else if (this->admin_ap_password.length() < 8 || this->admin_ap_password.length() > 63) {
    Logger::log(WARN_MSG, "Invalid saved admin AP password; using default");
    this->admin_ap_password = "c5wardriver";
  }

  display.clearScreen();
  display.tft->setCursor(0, 0);
  display.tft->print("Starting AP: ");
  display.tft->println(this->admin_ap_ssid);
  WiFi.softAP(this->admin_ap_ssid.c_str(), this->admin_ap_password.c_str());
  display.tft->print("Core MAC: ");
  display.tft->println(this->getDeviceMacAddress());
  Logger::log(GUD_MSG, "Access Point started");
  Logger::log(GUD_MSG, "IP: ");
  Logger::log(GUD_MSG, WiFi.softAPIP().toString());
  display.tft->print("IP: ");
  display.tft->println(WiFi.softAPIP().toString());
}

bool WiFiOps::wigleUpload(String path) { return sendCsvUpload(path, true); }

bool WiFiOps::beginManualUpload() {
  if (isDocked()) return WiFi.status() == WL_CONNECTED;
  if (!deinitBLE()) return false;
  if (run_mode == SOLO_MODE) serviceSoloBle(SoloBleDepth);
  if (!stopCollectionTransport() || !WiFi.mode(WIFI_OFF)) return false;
  WiFi.scanDelete();
  return tryConnectToWiFi();
}

void WiFiOps::endManualUpload() {
  if (isDocked()) return;
  const bool ready = resumeCollectionRadio() && (!roleUsesBle(run_mode) || initBLE());
  if (!ready) {
    roleTransitionFailed = true;
    Logger::log(WARN_MSG, "Collection radio unavailable after upload");
    display.drawCenteredText("Radio resume failed", true);
  }
}
bool WiFiOps::wdgwarsUpload(String path) { return sendCsvUpload(path, false); }

bool WiFiOps::sendCsvUpload(const String& path, bool wigle) {
  // The ROM deflater alone can exhaust Arduino's 8 KiB loop stack. Reserve
  // the larger stack only during an upload, including its TLS write callbacks.
  StaticSemaphore_t completion;
  struct Upload {
    WiFiOps& wifi;
    const String& path;
    bool wigle;
    bool ok;
    SemaphoreHandle_t done;
  } job{*this, path, wigle, false, xSemaphoreCreateBinaryStatic(&completion)};

  auto run = [](void* arg) {
    auto& upload = *static_cast<Upload*>(arg);
    inCsvUpload = true;
    upload.ok = upload.wifi.runCsvUpload(upload.path, upload.wigle);
    inCsvUpload = false;
    xSemaphoreGive(upload.done);
    vTaskSuspend(nullptr);  // The waiting caller releases this stack before the next service.
  };
  TaskHandle_t worker = nullptr;
  if (xTaskCreate(run, "csvUpload", 16 * 1024, &job, 1, &worker) != pdPASS) {
    Serial.printf("UPLOAD worker allocation failed: internal free=%u largest=%u\n",
      unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
      unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    uploadResult[wigle ? WIGLE_UPLOAD : WDG_UPLOAD] = "Low memory";
    return false;
  }
  // The caller retains exclusive use of the SD file, screen and network client
  // for this synchronous operation until the upload task has finished with them.
  xSemaphoreTake(job.done, portMAX_DELAY);
  vTaskDelete(worker);
  return job.ok;
}

bool WiFiOps::runCsvUpload(const String& path, bool wigle) {
  String& resultText = uploadResult[wigle ? WIGLE_UPLOAD : WDG_UPLOAD];
  auto fail = [&](const char* reason) { resultText = reason; return false; };
  const char* host = wigle ? "api.wigle.net" : "wdgwars.pl";
  const char* endpoint = wigle ? "/api/v2/file/upload" : "/api/v2/upload-csv";
  display.clearScreen();
  display.drawCenteredText(wigle ? "WiGLE upload..." : "WDG upload...", true);
  File file = SD.open(path, FILE_READ);
  if (!file || file.isDirectory()) { return fail("SD open failed"); }
  String authorization;
  if (wigle) {
    String user = settings.loadSetting<String>("wu"), token = settings.loadSetting<String>("wt");
    if (user.isEmpty() || token.isEmpty()) { return fail("Missing credentials"); }
    authorization = "Authorization: Basic " + utils.base64Encode(user + ":" + token);
  } else {
    String key = settings.loadSetting<String>(WDG_KEY_NAME);
    if (key.isEmpty()) { return fail("Missing API key"); }
    authorization = "X-API-Key: " + key;
  }

  const uint32_t fileSize = file.size();
  uint32_t rawSize = fileSize;
  WigleUploadReader<File> source(file);
  if (!source.prepare(wigle, rawSize)) return fail("SD read failed");
  std::unique_ptr<tdefl_compressor, decltype(&free)> encoder(
    static_cast<tdefl_compressor*>(heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), &free);
  auto read = [&](uint8_t* dst, size_t n) { return source.read(dst, n); };
  uint64_t compressed = 0;
  uint32_t originalCrc = 0;
  bool gz = false;
  // Pace TLS writes for both services. Back-to-back 4 KiB records can stall
  // a large upload even after the connection and initial writes succeed.
  constexpr size_t writeLimit = 768;
  auto sendBytes = [&](const uint8_t* bytes, size_t length) {
    while (length) {
      const size_t count = std::min(length, writeLimit);
      const size_t written = client->write(bytes, count);
      if (!written || written > count) return false;
      bytes += written;
      length -= written;
      delay(25);
    }
    return true;
  };
  auto sendText = [&](const String& text) {
    return sendBytes(reinterpret_cast<const uint8_t*>(text.c_str()), text.length());
  };
  uint32_t body = 0;
  uint32_t sent = 0;
  int lastPercent = 0;
  auto send = [&](const uint8_t* data, size_t n) {
    if (n > body - sent || !sendBytes(data,n)) return false;
    sent += n;
    int percent = body ? int(uint64_t(sent) * 100 / body) : 100;
    if (percent != lastPercent) {
      lastPercent = percent;
      display.drawUploadProgress(percent);
    }
    return true;
  };
  bool measuring = true;
  auto compress = [&](uint32_t& crc) {
    auto sink = [&](const uint8_t* data, size_t n) {
      if (!measuring) return send(data, n);
      compressed += n;
      return true;
    };
    return gzipCsv(*encoder, rawSize, read, sink, crc);
  };
  if (encoder && rawSize) {
    if (!compress(originalCrc)) return fail("SD/gzip failed");
    gz = compressed < rawSize;
  }
  measuring = false;
  const String boundary = "----ESP32BOUNDARY";
  for (;;) {
    if (!source.rewind() || file.size() != fileSize) return fail("SD file changed");
    String name = path.substring(path.lastIndexOf('/') + 1);
    if (gz) {
      if (name.endsWith(".log")) name.remove(name.length() - 4);
      if (!name.endsWith(".csv")) name += ".csv";
      name += ".gz";
    } else encoder.reset();
    String pre = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + name +
                 "\"\r\nContent-Type: " + (gz ? "application/gzip" : "application/octet-stream") + "\r\n\r\n";
    String post = "\r\n--" + boundary;
    if (wigle) post += "\r\nContent-Disposition: form-data; name=\"donate\"\r\n\r\non\r\n--" + boundary;
    post += "--\r\n";
    sent = 0;
    lastPercent = 0;
    body = gz ? uint32_t(compressed) : rawSize;
    const uint64_t length = uint64_t(pre.length()) + body + post.length();
    String header = String("POST ") + endpoint + " HTTP/1.0\r\nHost: " + host +
                    "\r\nConnection: close\r\nUser-Agent: ESP32Uploader/1.0\r\nAccept: application/json\r\n" +
                    authorization + "\r\nContent-Type: multipart/form-data; boundary=" + boundary +
                    "\r\nContent-Length: " + String((unsigned long long)length) + "\r\n\r\n";

    client->setInsecure(); // Same TLS policy as the existing upload clients.
    if (!client->connect(host, 443)) {
      // Retry a transient connection failure before any file bytes have been sent.
      client->stop();
      delay(300);
      if (!client->connect(host, 443)) {
        char detail[64] = {};
        const int error = client->lastError(detail, sizeof(detail));
        Serial.printf("UPLOAD %s connect failed: TLS=%d %s largest=%u\n", host, error, detail,
          unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        client->stop();
        return fail(error == MBEDTLS_ERR_SSL_ALLOC_FAILED ? "TLS low memory" : "Connect failed");
      }
    }
    Serial.printf("UPLOAD %s %s source=%lu payload=%lu\n", host, gz ? "gzip" : "plain",
                  (unsigned long)rawSize, (unsigned long)body);
    display.drawUploadProgress(0);
    bool ok = sendText(header) && sendText(pre);
    if (ok && gz) {
      uint32_t crc = 0;
      ok = compress(crc) && crc == originalCrc;
    } else if (ok) {
      uint8_t block[1024];
      while (ok && sent < body) {
        size_t n = read(block,std::min(sizeof(block),size_t(body-sent)));
        ok = n && n <= sizeof(block) && send(block,n);
      }
    }
    ok = ok && sent == body && sendText(post);
    if (!ok) { client->stop(); return fail("Outcome unknown"); }

    display.clearScreen();
    display.drawCenteredText("Waiting for service", true);
    UploadReply<WiFiClientSecure> reply(*client);
    const int status = reply.headers();
    StaticJsonDocument<256> filter;
    StaticJsonDocument<512> result;
    filter[wigle ? "success" : "ok"] = true;
    if (wigle) filter["results"]["transids"][0]["transId"] = true;
    else filter["job_id"] = true;
    char error[256] = {};
    const bool formatError = status == 400 || status == 422;
    if (formatError) {
      reply.prefix = error;
      reply.prefixRemaining = sizeof(error) - 1;
      filter["message"] = true;
    }
    const bool parsed = (formatError || (status >= 200 && status < 300)) &&
      !deserializeJson(result, reply, DeserializationOption::Filter(filter)) && reply.finishJson();
    if (formatError) while (reply.prefixRemaining && reply.read() >= 0) {}
    const bool unsupported = status == 415 || (formatError &&
      (strstr(error, "unsupported") || strstr(error, "Unsupported")) &&
      (strstr(error, "format") || strstr(error, "extension") ||
       strstr(error, "media type") || strstr(error, "file type")));
    client->stop();
    if (gz && unsupported) {
      gz = false;
      continue;
    }
    uploadReceipt = "";
    const bool queued = !wigle && status == 202;
    if (parsed) {
      JsonVariantConst id = wigle ? result["results"]["transids"][0]["transId"].as<JsonVariantConst>()
                                  : result["job_id"].as<JsonVariantConst>();
      if (id.is<const char*>() || id.is<unsigned long>()) {
        String value = id.is<const char*>() ? String(id.as<const char*>()) : String(id.as<unsigned long>());
        if (value.length() <= 80 && value.indexOf('\n') < 0 && value.indexOf('\r') < 0)
          uploadReceipt = value;
      }
    }
    ok = parsed && status >= 200 && status < 300 &&
         (queued ? !uploadReceipt.isEmpty() && (result["ok"] | true)
                 : result[wigle ? "success" : "ok"].is<bool>() && result[wigle ? "success" : "ok"].as<bool>());
    if (ok) resultText = queued ? "Queued" : "Accepted";
    else if (!status) resultText = "Outcome unknown";
    else if (status == 401) resultText = "401 credentials";
    else if (status == 403) resultText = "403 forbidden";
    else if (status == 429) {
      const uint32_t seconds = reply.retryAfter ? std::min(reply.retryAfter, 2147483UL) : 60;
      rateLimitUntil[wigle ? WIGLE_UPLOAD : WDG_UPLOAD] = millis() + 1000U * seconds;
      resultText = "429 rate limited";
    }
    else if (status >= 200 && status < 300) resultText = "Outcome unknown";
    else resultText = String("HTTP ") + status;
    if (wigle && status == 400 && parsed) {
      const char* message = result["message"] | "";
      if (*message) resultText += " - ";
      // This text is also shown in the admin page. Keep it bounded and plain.
      for (unsigned i = 0; i < 80 && message[i]; ++i) {
        const char c = message[i];
        resultText += (c >= ' ' && c <= '~' && c != '<' && c != '>' && c != '&') ? c : ' ';
      }
    }
    Serial.printf("UPLOAD result service=%s encoding=%s http=%d confirmed=%u\n",
                  wigle ? "WiGLE" : "WDG", gz ? "gzip" : "plain", status, unsigned(ok));
    return ok;
  }
}

// Chunk 3: WDG Wars upload + sidecar tracking system
// ============================================================

// Hash the unchanged on-card bytes (WiGLE may add metadata to its outgoing stream).
static String logSignature(File& file, bool* hasRows = nullptr) {
  if (!file || !file.seek(0)) return "";
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  bool ok = mbedtls_sha256_starts(&ctx, 0) == 0;
  size_t left = file.size();
  uint8_t block[512], digest[32];
  unsigned headings = 0;
  if (hasRows) *hasRows = false;
  while (ok && left) {
    size_t n = file.read(block, std::min(left, sizeof(block)));
    ok = n && n <= left && mbedtls_sha256_update(&ctx, block, n) == 0;
    if (ok) {
      if (hasRows && !*hasRows) {
        for (size_t i = 0; i < n; ++i) {
          if (headings < 2) headings += block[i] == '\n';
          else if (block[i] > ' ') { *hasRows = true; break; }
        }
      }
      left -= n;
    }
  }
  ok = ok && mbedtls_sha256_finish(&ctx, digest) == 0;
  mbedtls_sha256_free(&ctx);
  if (!ok) return "";
  char hex[65];
  for (unsigned i = 0; i < sizeof(digest); ++i) snprintf(hex + 2*i, 3, "%02x", digest[i]);
  return String("sha256=") + hex;
}

WiFiOps::UploadMark WiFiOps::readUploadMark(const String& path, const char* service, const String& signature) {
  const String name = path + "." + service;
  File file = SD.open(name);
  if (file && file.size() <= 256) {
    const String first = file.readStringUntil('\n');
    if (first.startsWith("uploaded=")) return UploadMark::Legacy;
    if (!signature.isEmpty() && first == signature) return UploadMark::Matches;
  }
  return UploadMark::Missing;
}

bool WiFiOps::writeSidecar(const String& path, const char* service, const String& signature) {
  const String name = path + "." + service;
  const String pending = name + ".tmp";
  const String record = signature + "\nreceipt=" + uploadReceipt + "\n";
  File f = SD.open(pending, FILE_WRITE);
  if (!f) return false;
  const bool written = f.print(record) == record.length();
  f.close();
  f = SD.open(pending);
  if (!written || !f || f.size() != record.length() || f.readString() != record) return false;
  f.close();
  if (SD.exists(name) && !SD.remove(name)) return false;
  return SD.rename(pending, name) && readUploadMark(path, service, signature) == UploadMark::Matches;
}

// Upload a single file to both WiGLE and WDG Wars.
// Skips any service that already has a sidecar, unless retry=true.
// Writes sidecar for each service that succeeds.
// Returns true only if both uploads succeed (or were already done).
bool WiFiOps::uploadFile(String filePath, bool retry, uint8_t upload_type, bool* paused) {
  display.clearScreen();
  display.drawCenteredText(filePath, true);
  Logger::log(STD_MSG, filePath);

  uploadResult[0] = uploadResult[1] = "";
  const bool active = filePath == buffer.getFileName();
  if (active && !buffer.flushPending()) {
    uploadResult[0] = uploadResult[1] = "Log still active";
    display.drawCenteredText(uploadResult[0], true);
    return false;
  }
  File log = SD.open(filePath);
  bool hasRows = false;
  const String signature = logSignature(log, &hasRows);
  log.close();
  if (signature.isEmpty()) {
    uploadResult[0] = uploadResult[1] = "SD read failed";
    display.drawCenteredText(uploadResult[0], true);
    return false;
  }
  if (!hasRows) {
    uploadResult[0] = uploadResult[1] = "Empty log";
    display.drawCenteredText("Empty log - skipped", true);
    return true;
  }
  if (active && !startLog(LOG_FILE_NAME)) {
    uploadResult[0] = uploadResult[1] = "Log still active";
    display.drawCenteredText(uploadResult[0], true);
    return false;
  }
  bool allOk = true;
  for (uint8_t svc : {WIGLE_UPLOAD, WDG_UPLOAD}) {
    if (upload_type != BOTH_UPLOAD && upload_type != svc) continue;
    const char* service = svc == WIGLE_UPLOAD ? "wigle" : "wdg";
    const String pending = String(service) + ".pending";
    if (!retry && readUploadMark(filePath, pending.c_str(), signature) == UploadMark::Matches) {
      uploadResult[svc] = "Outcome unknown";
      allOk = false;
      continue;
    }
    const UploadMark mark = retry ? UploadMark::Missing : readUploadMark(filePath, service, signature);
    if (mark == UploadMark::Matches) {
      uploadResult[svc] = "Already uploaded";
      continue;
    }
    if (mark == UploadMark::Legacy) {
      uploadResult[svc] = "Legacy receipt";
      allOk = false;
      continue;
    }
    if ((paused && paused[svc]) ||
        (rateLimitUntil[svc] && int32_t(rateLimitUntil[svc] - millis()) > 0)) {
      uploadResult[svc] = "Service paused";
      allOk = false;
      continue;
    }
    rateLimitUntil[svc] = 0;
    uploadReceipt = "";
    if (!writeSidecar(filePath, pending.c_str(), signature)) {
      uploadResult[svc] = "SD receipt failed";
      allOk = false;
      continue;
    }
    const bool sent = sendCsvUpload(filePath, svc == WIGLE_UPLOAD);
    if (!sent) {
      allOk = false;
      if (paused && (uploadResult[svc] == "401 credentials" || uploadResult[svc] == "403 forbidden" ||
                     uploadResult[svc] == "429 rate limited")) paused[svc] = true;
      if (uploadResult[svc] == "Outcome unknown") continue;
    } else if (!writeSidecar(filePath, service, signature)) {
      uploadResult[svc] = "Receipt not saved";
      allOk = false;
      continue;
    }
    SD.remove(filePath + "." + pending);
  }

  display.clearScreen();
  display.tft->setTextSize(1);
  display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  display.tft->setCursor(0, 24);
  for (uint8_t service : {WIGLE_UPLOAD, WDG_UPLOAD}) {
    if (upload_type != BOTH_UPLOAD && upload_type != service) continue;
    const String line = String(service == WIGLE_UPLOAD ? "WiGLE: " : "WDG: ") + uploadResult[service];
    display.tft->println(line);
    Logger::log(STD_MSG, "[UPLOAD] " + line);
  }
  return allOk;
}

// Scan the SD card root for all .log files that are missing at least
// one service sidecar, and upload them. Used by dock mode (Chunk 6).
void WiFiOps::uploadAllPending(uint8_t service, bool menuFilesOnly) {
  File root = sd_obj.supported ? SD.open("/") : File();
  if (!root || !root.isDirectory()) {
    display.drawCenteredText("SD unavailable", true);
    return;
  }
  const String originalActive = buffer.getFileName();
  bool paused[2]{};
  unsigned pending[2]{}, accepted[2]{}, queued[2]{}, failed[2]{}, skipped[2]{};
  for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
    const String name = entry.name();
    if (entry.isDirectory() || !name.endsWith(".log") || name == "debug.log") continue;
    if (menuFilesOnly && !name.startsWith("wardrive_") && !name.startsWith("wigle-")) continue;
    entry.close();
    const String path = "/" + name;
    // Rolling the selected active log may add a new file to this directory.
    if (path == buffer.getFileName() && path != originalActive) continue;
    uploadFile(path, false, service, paused);
    for (unsigned svc = 0; svc < 2; ++svc) {
      if (service != BOTH_UPLOAD && service != svc) continue;
      if (uploadResult[svc] == "Already uploaded" || uploadResult[svc] == "Empty log") ++skipped[svc];
      else if (uploadResult[svc] == "Queued") ++queued[svc];
      else if (uploadResult[svc] == "Accepted") ++accepted[svc];
      else if (uploadResult[svc] == "Legacy receipt" || uploadResult[svc] == "Receipt not saved" ||
               uploadResult[svc] == "Outcome unknown" || uploadResult[svc] == "Service paused") ++pending[svc];
      else ++failed[svc];
    }
  }
  display.clearScreen();
  display.tft->setTextSize(1);
  display.tft->setCursor(0, 0);
  display.tft->println("Upload results");
  for (unsigned svc = 0; svc < 2; ++svc) {
    if (service != BOTH_UPLOAD && service != svc) continue;
    display.tft->print(svc == WIGLE_UPLOAD ? "WiGLE " : "WDG Wars ");
    display.tft->printf("Accepted %u\nQueued %u Failed %u\nSkipped %u Pending %u\n", accepted[svc], queued[svc], failed[svc], skipped[svc], pending[svc]);
  }
  display.tft->println(dock_ip);
}

// ============================================================
// Returns true if auth passes (or no password is set).
// Sends 401 and returns false if auth fails.
// ============================================================
bool WiFiOps::checkAuth() {
  String adminPass = settings.loadSetting<String>(ADMIN_PASS_NAME);
  if (adminPass.isEmpty()) return true; // no password set — open access

  // Expect "Authorization: Basic <base64("admin:<pass>")>"
  String expected = "Basic " + utils.base64Encode("admin:" + adminPass);
  if (server.hasHeader("Authorization") &&
      server.header("Authorization") == expected) {
    return true;
  }

  server.sendHeader("WWW-Authenticate", "Basic realm=\"C5 Wardriver\"");
  server.send(401, "text/plain", "Authentication required");
  return false;
}

// Keep the original UTF-8 bytes intact through the web server's form decoder.
static String filenameQuery(const char* filename) {
  static const char hex[] = "0123456789ABCDEF";
  String encoded;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(filename); *p; ++p) {
    const unsigned char c = *p;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') encoded += char(c);
    else {
      encoded += '%';
      encoded += hex[c >> 4];
      encoded += hex[c & 15];
    }
  }
  return encoded;
}

void WiFiOps::serveConfigPage() {

  // ---- GET / : main config page ----
  server.on("/", HTTP_GET, [this]() {
    if (!this->checkAuth()) return;
    this->last_web_client_activity = millis();

    // Load current values to pre-populate the form
    String cur_ssid        = settings.loadSetting<String>("s");
    String cur_wigle_user  = settings.loadSetting<String>("wu");
    String cur_wdg_key     = settings.loadSetting<String>(WDG_KEY_NAME);
    String cur_t_ssid      = settings.loadSetting<String>(TRIGGER_SSID_NAME);
    String cur_admin_ap_ssid = settings.loadSetting<String>(ADMIN_AP_SSID_NAME);
    String cur_core_mac = settings.loadSetting<String>(CORE_MAC_NAME);
    bool   cur_dbg_en      = settings.loadSetting<bool>(DEBUG_LOG_NAME);
    const int cur_mode = run_mode;
    if (cur_core_mac == "true" || cur_core_mac == "false") cur_core_mac = "";
    bool   cur_enc         = settings.loadSetting<bool>("e");
    const String device_mac = this->getDeviceMacAddress();

    String html = "<html><body>";
    html += "<h2>JCMK C5 Wardriver &mdash; Configuration</h2>"
            "<form action=\"/save\" method=\"POST\">";

    // ---- Network ----
    html += "<h3>Network</h3>"
            "<small>Network to connect at boot for web UI access (e.g. home WiFi) - separate from Trigger SSID</small><br><br>";
    html += "WiFi SSID: <input type=\"text\" name=\"ssid\" value=\"" + cur_ssid + "\"><br>";
    html += "WiFi Password: <input type=\"password\" name=\"password\" placeholder=\"leave blank to keep\"><br>";

    // ---- WiGLE ----
    html += "<h3>WiGLE</h3>";
    html += "API Name: <input type=\"text\" name=\"wigle_user\" value=\"" + cur_wigle_user + "\"><br>";
    html += "API Token: <input type=\"password\" name=\"wigle_token\" placeholder=\"leave blank to keep\"><br>";

    // ---- WDG Wars ----
    html += "<h3>WDG Wars</h3>"
            "API Key: <input type=\"password\" name=\"wdg_key\" placeholder=\"leave blank to keep\">";
    if (!cur_wdg_key.isEmpty()) html += " <em>(key saved)</em>";
    html += "<br>";

    // ---- Dock Mode ----
    html += "<h3>Dock Mode</h3>"
            "<small>The trigger SSID (e.g. K1T or a phone hotspot) causes the wardriver to pause, "
            "connect, and upload all pending logs to WiGLE and WDG Wars.</small><br><br>";
    html += "Trigger SSID: <input type=\"text\" name=\"trigger_ssid\" value=\"" + cur_t_ssid + "\"><br>";
    html += "Trigger Password: <input type=\"password\" name=\"trigger_pass\" placeholder=\"leave blank to keep\"><br>";

    // ---- Admin ----
    html += "<h3>Admin</h3>"
            "<small>Setting a password enables Basic Auth on the web UI. "
            "Recommended when using dock mode web server on a shared network.</small><br><br>"
            "Admin Password: <input type=\"password\" name=\"admin_pass\" placeholder=\"leave blank to keep current\"><br>"
            "<h4>Admin Access Point</h4>"
            "<small>Used when the saved WiFi network is unavailable. Password must be 8-63 characters.</small><br><br>";
    html += "AP SSID: <input type=\"text\" name=\"admin_ap_ssid\" maxlength=\"32\" value=\"" + cur_admin_ap_ssid + "\"><br>";
    html += "AP Password: <input type=\"password\" name=\"admin_ap_pass\" minlength=\"8\" maxlength=\"63\" placeholder=\"leave blank to keep current\"><br>"
            "<br>SD Debug Log: <input type=\"checkbox\" name=\"dbg_en\" value=\"true\"";
    if (cur_dbg_en) html += " checked";
    html += "> <small>Write all log entries to " + String(DEBUG_LOG_FILE) + " on SD card</small><br>";

    // ---- SSID Exclusions ----
    html += "<h3>SSID Exclusions (up to " + String(MAX_SSID_EXCLUSIONS) + ")</h3>";
    html += "<small>Networks matching these SSIDs will never be logged.</small><br><br>";
    for (int i = 0; i < MAX_SSID_EXCLUSIONS; i++) {
      String val = settings.loadSetting<String>("sx_" + String(i));
      html += "Exclusion " + String(i + 1) + ": <input type=\"text\" name=\"sx_" + String(i) +
              "\" value=\"" + val + "\"><br>";
    }

    // ---- Geofences ----
    html += "<h3>Geofences (up to " + String(MAX_GEOFENCES) + ")</h3>";
    html += "<small>Wardriving pauses while inside any geofenced zone. "
            "If the trigger SSID is visible inside a zone, upload is attempted.</small><br><br>";
    for (int i = 0; i < MAX_GEOFENCES; i++) {
      String geoStr = settings.loadSetting<String>("geo_" + String(i));
      float  gLat = 0.0, gLon = 0.0;
      int    gRad = 0;
      String gLabel = "";

      // Parse stored JSON geo string
      DynamicJsonDocument geoDoc(256);
      if (!geoStr.isEmpty() && deserializeJson(geoDoc, geoStr) == DeserializationError::Ok) {
        gLat   = geoDoc["lat"]   | 0.0f;
        gLon   = geoDoc["lon"]   | 0.0f;
        gRad   = geoDoc["rad"]   | 0;
        gLabel = geoDoc["label"] | "";
      }

      bool geofenceConfigured = gRad > 0 || gLat != 0.0f || gLon != 0.0f || !gLabel.isEmpty();
      String gLatValue = geofenceConfigured ? String(gLat, 6) : "";
      String gLonValue = geofenceConfigured ? String(gLon, 6) : "";
      String gRadValue = "";
      if (geofenceConfigured) {
        float gRadMiles = gRad / 1609.34f;
        char gRadMilesStr[10];
        dtostrf(gRadMiles, 4, 2, gRadMilesStr);
        gRadValue = String(gRadMilesStr);
      }

      html += "<strong>Zone ";
      html += i + 1;
      html += "</strong><br>";
      auto input = [&](const char* label, const char* type, const char* key,
                       const String& value, const char* tail) {
        html += label;
        html += ": <input type=\"";
        html += type;
        html += "\" name=\"geo_";
        html += i;
        html += key;
        html += "\" value=\"";
        html += value;
        html += tail;
      };
      input("&nbsp;&nbsp;Label", "text", "_label", gLabel, "\"> ");
      input("Radius (mi, min 0.10, max 1.00)", "number", "_rad", gRadValue,
            "\" min=\"0.10\" max=\"1.00\" step=\"0.05\" style=\"width:70px\"><br>");
      input("&nbsp;&nbsp;Lat", "text", "_lat", gLatValue, "\" style=\"width:110px\"> ");
      input("Lon", "text", "_lon", gLonValue, "\" style=\"width:110px\"><br><br>");
    }

    // ---- Device Mode ----
    html += "<h3>Device Mode</h3>";
    auto roleOption = [&](int role, const char* value, const char* label) {
      html += "<input type=\"radio\" name=\"device_mode\" value=\"";
      html += value;
      html += cur_mode == role ? "\" checked> " : "\"> ";
      html += label;
      html += "<br>";
    };
    roleOption(SOLO_MODE, "solo", "Solo");
    roleOption(CORE_MODE, "core", "Core");
    roleOption(NODE_MODE, "node", "Node");
    html += "<br>";
    html += "<strong>This Device / Core MAC:</strong> <code>" + device_mac + "</code><br>";
    html += "<small>Enter this address on each Node that should bind to this device.</small><br><br>";
    html += "Bound Core MAC: <input type=\"text\" name=\"core_mac\" value=\"" + cur_core_mac + "\" placeholder=\"AA:BB:CC:DD:EE:FF\" pattern=\"[0-9A-Fa-f]{2}([:-][0-9A-Fa-f]{2}){5}\"><br>";
    html += "<small>Used in Node mode to prevent communication with any other Core. Leave blank in Solo/Core mode.</small><br><br>";

    // ---- Encryption ----
    html += "<h3>Encryption (ESP-NOW)</h3>"
            "ENOW Key: <input type=\"text\" name=\"enow_key\" placeholder=\"leave blank to keep\"><br>"
            "Use Encryption: <input type=\"checkbox\" name=\"use_encryption\" value=\"true\"";
    if (cur_enc) html += " checked";
    html += "><br><br>";

    html += "<input type=\"submit\" value=\"Save Settings\">"
            "</form>";

    // ---- Files on SD Card ----
    html += "<h2>Files on SD Card</h2>";
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/html", html);
    html = String();
    File root = SD.open("/");
    if (root && root.isDirectory()) {
      File file = root.openNextFile();
      while (file) {
        if (!file.isDirectory()) {
          String filename = file.name();
          const String query = filenameQuery(filename.c_str());
          String label = filename;
          label.replace("&", "&amp;");
          label.replace("<", "&lt;");
          label.replace(">", "&gt;");
          if (filename.endsWith(".wigle") || filename.endsWith(".wdg") ||
              filename.endsWith(".pending") || filename.endsWith(".tmp")) {
            file = root.openNextFile();
            continue;
          }
          html = "<a href=\"/download?file=";
          html += query;
          html += "\">";
          html += label;
          html += "</a> ";
          html += file.size();
          html += " B";
          if (WiFi.status() == WL_CONNECTED && filename.endsWith(".log") && filename != "debug.log") {
            const String path = "/" + filename;
            const bool hasMark = SD.exists(path + ".wigle") || SD.exists(path + ".wdg");
            const String signature = hasMark ? logSignature(file) : String();
            const bool wigleDone = hasMark && readUploadMark(path, "wigle", signature) == UploadMark::Matches;
            const bool wdgDone = hasMark && readUploadMark(path, "wdg", signature) == UploadMark::Matches;
            auto link = [&](const char* service, const char* caption) {
              html += " | <a href=\"/upload?file=";
              html += query;
              html += "&amp;svc=";
              html += service;
              html += "\">";
              html += caption;
              html += "</a>";
            };
            if (wigleDone) html += " | <em>WiGLE&check;</em>";
            else link("wigle", "Upload WiGLE");
            if (wdgDone) html += " | <em>WDG&check;</em>";
            else link("wdg", "Upload WDG");
            if (!wigleDone || !wdgDone) link("both", "Upload Both");
            if (hasMark || SD.exists(path + ".wigle.pending") || SD.exists(path + ".wdg.pending")) {
              link("wigle&amp;retry=1", "Resend WiGLE");
              link("wdg&amp;retry=1", "Resend WDG");
            }
          }
          html += "<br>";
          server.sendContent(html);
          html = "";
        }
        file = root.openNextFile();
      }
    } else {
      html += "Unable to access SD card.<br>";
    }

    html += "<br><a href='/log'>&#128196; View Live Log</a>";
    html += "</body></html>";
    server.sendContent(html);
    server.sendContent("");
  });

  // ---- POST /save : save all settings ----
  server.on("/save", HTTP_POST, [this]() {
    if (!this->checkAuth()) return;
    this->last_web_client_activity = millis();

    int requestedMode = 0;
    if (server.hasArg("device_mode") && !server.arg("device_mode").isEmpty()) {
      const String mode = server.arg("device_mode");
      if (mode == "solo") requestedMode = SOLO_MODE;
      else if (mode == "core") requestedMode = CORE_MODE;
      else if (mode == "node") requestedMode = NODE_MODE;
      else { server.send(400, "text/plain", "Invalid device mode."); return; }
      if (roleRequestState == RoleRequestState::Pending) {
        server.send(409, "text/plain", "A mode change is already pending.");
        return;
      }
    }

    bool anyChange = false;

    if (server.hasArg("admin_ap_ssid")) {
      String candidate = server.arg("admin_ap_ssid");
      candidate.trim();
      if (candidate.isEmpty() || candidate.length() > 32) {
        server.send(400, "text/html", "<html><body><h3>Invalid admin AP SSID.</h3><p>SSID must be 1-32 characters.</p><a href=\"/\">Back</a></body></html>");
        return;
      }
    }
    if (server.hasArg("admin_ap_pass") && !server.arg("admin_ap_pass").isEmpty()) {
      const size_t length = server.arg("admin_ap_pass").length();
      if (length < 8 || length > 63) {
        server.send(400, "text/html", "<html><body><h3>Invalid admin AP password.</h3><p>Password must be 8-63 characters.</p><a href=\"/\">Back</a></body></html>");
        return;
      }
    }
    if (server.hasArg("core_mac") && !server.arg("core_mac").isEmpty()) {
      uint8_t parsed_core[6];
      if (!parseCoreMac(server.arg("core_mac").c_str(), parsed_core)) {
        server.send(400, "text/html", "<html><body><h3>Invalid Core MAC.</h3><p>Use AA:BB:CC:DD:EE:FF format and a unicast MAC.</p><a href=\"/\">Back</a></body></html>");
        return;
      }
    }

    // Validate every geofence before mutating settings. Empty slots are valid,
    // but once any field is provided the radius must satisfy the documented rule.
    for (int i = 0; i < MAX_GEOFENCES; i++) {
      String prefix = "geo_" + String(i);
      String latValue = server.hasArg(prefix + "_lat") ? server.arg(prefix + "_lat") : "";
      String lonValue = server.hasArg(prefix + "_lon") ? server.arg(prefix + "_lon") : "";
      String radValue = server.hasArg(prefix + "_rad") ? server.arg(prefix + "_rad") : "";
      String labelValue = server.hasArg(prefix + "_label") ? server.arg(prefix + "_label") : "";

      latValue.trim();
      lonValue.trim();
      radValue.trim();
      labelValue.trim();

      bool anyFieldProvided = !latValue.isEmpty() || !lonValue.isEmpty() ||
                              !radValue.isEmpty() || !labelValue.isEmpty();
      if (!anyFieldProvided) continue;

      char *end = nullptr;
      const char *radiusText = radValue.c_str();
      float radMiles = std::strtof(radiusText, &end);
      bool validRadius = !radValue.isEmpty() && end != radiusText && *end == '\0' &&
                         std::isfinite(radMiles) && radMiles >= 0.10f && radMiles <= 1.00f;
      if (!validRadius) {
        server.send(400, "text/html",
          "<html><body><h3>Invalid geofence.</h3>"
          "<p>Zone " + String(i + 1) + " radius must be between 0.10 and 1.00 miles.</p>"
          "<a href=\"/\">Back</a></body></html>");
        return;
      }
    }

    // Network
    if (server.hasArg("ssid") && server.arg("ssid") != "") {
      this->user_ap_ssid = server.arg("ssid");
      settings.saveSetting<bool>("s", this->user_ap_ssid);
      anyChange = true;
    }
    if (server.hasArg("password") && server.arg("password") != "") {
      this->user_ap_password = server.arg("password");
      settings.saveSetting<bool>("p", this->user_ap_password);
      anyChange = true;
    }

    if (server.hasArg("admin_ap_ssid")) {
      String candidate = server.arg("admin_ap_ssid");
      candidate.trim();
      settings.saveSetting<bool>(ADMIN_AP_SSID_NAME, candidate);
      anyChange = true;
    }
    if (server.hasArg("admin_ap_pass") && !server.arg("admin_ap_pass").isEmpty()) {
      settings.saveSetting<bool>(ADMIN_AP_PASS_NAME, server.arg("admin_ap_pass"));
      anyChange = true;
    }

    // WiGLE
    if (server.hasArg("wigle_user") && server.arg("wigle_user") != "") {
      this->wigle_user = server.arg("wigle_user");
      settings.saveSetting<bool>("wu", this->wigle_user);
      anyChange = true;
    }
    if (server.hasArg("wigle_token") && server.arg("wigle_token") != "") {
      this->wigle_token = server.arg("wigle_token");
      settings.saveSetting<bool>("wt", this->wigle_token);
      anyChange = true;
    }

    // WDG Wars
    if (server.hasArg("wdg_key") && server.arg("wdg_key") != "") {
      settings.saveSetting<bool>(WDG_KEY_NAME, server.arg("wdg_key"));
      anyChange = true;
    }

    // Dock Mode
    if (server.hasArg("trigger_ssid")) {
      settings.saveSetting<bool>(TRIGGER_SSID_NAME, server.arg("trigger_ssid"));
      anyChange = true;
    }
    if (server.hasArg("trigger_pass") && server.arg("trigger_pass") != "") {
      settings.saveSetting<bool>(TRIGGER_PASS_NAME, server.arg("trigger_pass"));
      anyChange = true;
    }

    // Admin password
    if (server.hasArg("admin_pass") && server.arg("admin_pass") != "") {
      settings.saveSetting<bool>(ADMIN_PASS_NAME, server.arg("admin_pass"));
      anyChange = true;
    }
    bool dbgEn = server.hasArg("dbg_en") && server.arg("dbg_en") == "true";
    settings.saveSetting<bool>(DEBUG_LOG_NAME, dbgEn);
    Logger::enableSDLog(dbgEn);
    anyChange = true;

    // SSID exclusions
    for (int i = 0; i < MAX_SSID_EXCLUSIONS; i++) {
      String key = "sx_" + String(i);
      if (server.hasArg(key)) {
        settings.saveSetting<bool>(key, server.arg(key));
        anyChange = true;
      }
    }

    // Geofences — reconstruct JSON string from individual form fields
    for (int i = 0; i < MAX_GEOFENCES; i++) {
      String latKey   = "geo_" + String(i) + "_lat";
      String lonKey   = "geo_" + String(i) + "_lon";
      String radKey   = "geo_" + String(i) + "_rad";
      String labelKey = "geo_" + String(i) + "_label";

      if (server.hasArg(latKey) || server.hasArg(lonKey) ||
          server.hasArg(radKey) || server.hasArg(labelKey)) {
        String latValue = server.arg(latKey);
        String lonValue = server.arg(lonKey);
        String radValue = server.arg(radKey);
        String label = server.arg(labelKey);

        String trimmedLat = latValue;
        String trimmedLon = lonValue;
        String trimmedRad = radValue;
        String trimmedLabel = label;
        trimmedLat.trim();
        trimmedLon.trim();
        trimmedRad.trim();
        trimmedLabel.trim();

        bool anyFieldProvided = !trimmedLat.isEmpty() || !trimmedLon.isEmpty() ||
                                !trimmedRad.isEmpty() || !trimmedLabel.isEmpty();
        float lat = anyFieldProvided ? latValue.toFloat() : 0.0f;
        float lon = anyFieldProvided ? lonValue.toFloat() : 0.0f;
        float radMiles = anyFieldProvided ? radValue.toFloat() : 0.0f;
        int rad = (int)(radMiles * 1609.34f); // convert to meters for storage
        if (!anyFieldProvided) label = "";

        DynamicJsonDocument geoDoc(256);
        geoDoc["lat"]   = lat;
        geoDoc["lon"]   = lon;
        geoDoc["rad"]   = rad;
        geoDoc["label"] = label;
        String geoStr;
        serializeJson(geoDoc, geoStr);

        settings.saveSetting<bool>("geo_" + String(i), geoStr);
        anyChange = true;
      }
    }

    if (server.hasArg("core_mac")) {
      String candidate = server.arg("core_mac");
      candidate.trim();
      if (!candidate.isEmpty()) {
        uint8_t parsed_core[6];
        char normalized_core[18];
        parseCoreMac(candidate.c_str(), parsed_core);
        formatCoreMac(parsed_core, normalized_core);
        candidate = normalized_core;
      }
      if (!settings.saveSetting<bool>(CORE_MAC_NAME, candidate)) {
        server.send(500, "text/plain", "Could not save Core MAC.");
        return;
      }
      anyChange = true;
    }

    // Encryption
    if (server.hasArg("enow_key") && server.arg("enow_key") != "") {
      this->esp_now_key = server.arg("enow_key");
      settings.saveSetting<bool>("ek", this->esp_now_key);
      anyChange = true;
    }
    if (server.hasArg("use_encryption")) {
      this->use_encryption = (server.arg("use_encryption") == "true");
      settings.saveSetting<bool>("e", this->use_encryption);
      anyChange = true;
    }

    const bool modeQueued = requestedMode && requestRole(requestedMode);
    if (requestedMode && !modeQueued) {
      server.send(409, "text/plain", "Mode request could not be queued.");
      return;
    }

    if (anyChange)
      Logger::log(GUD_MSG, "Settings saved successfully");
    else
      Logger::log(WARN_MSG, "Save called but no changes detected");

    // Chunk 5: invalidate geofence cache so changes take effect immediately
    this->reloadGeofenceCache();

    server.send(modeQueued ? 202 : 200, "text/html",
      modeQueued ? "<html><body><h3>Settings saved. Mode change pending.</h3>"
                   "<p>Check the device display for the mode-change result.</p></body></html>"
                 : "<html><body><h3>Settings saved.</h3><a href=\"/\">Back</a></body></html>");

    this->last_web_client_activity = 0;
    this->shutdownAccessPoint();
    if (modeQueued && dock_state != DOCK_STATE_NONE) {
      // The response is sent; let the main loop perform the checked transition.
      dock_state = DOCK_STATE_NONE;
      dock_connect_attempts = dock_depart_count = 0;
      dock_ip = "";
      dock_depart_time = millis();
    }
  });

  server.on("/download", HTTP_GET, [this]() {
    if (!this->checkAuth()) return;
    this->last_web_client_activity = millis();
    if (!server.hasArg("file")) {
      server.send(400, "text/plain", "Missing file parameter.");
      return;
    }

    String path = server.arg("file");
    Logger::log(GUD_MSG, "User downloading: " + path);
    if (!SD.exists("/" + path)) {
      server.send(404, "text/plain", "File not found.");
      return;
    }

    File downloadFile = SD.open("/" + path, FILE_READ);
    if (downloadFile) {
      server.sendHeader("Content-Disposition", "attachment; filename=\"" + path + "\"");
      server.streamFile(downloadFile, "application/octet-stream");
    }
    else
      Logger::log(GUD_MSG, "Failed to open file: " + path);
    downloadFile.close();
  });

  // ---- GET /upload : per-service upload with sidecar tracking ----
  server.on("/upload", HTTP_GET, [this]() {
    if (!this->checkAuth()) return;
    this->last_web_client_activity = millis();

    if (!server.hasArg("file")) {
      server.send(400, "text/plain", "Missing file parameter.");
      return;
    }

    String filePath = "/" + server.arg("file");
    if (!SD.exists(filePath)) {
      server.send(404, "text/plain", "File not found: " + filePath);
      return;
    }

    // ?svc=wigle|wdg|both  ?retry=1
    String svc   = server.hasArg("svc")   ? server.arg("svc")   : "both";
    bool   retry = server.hasArg("retry") && server.arg("retry") == "1";

    uint8_t service = svc == "wigle" ? WIGLE_UPLOAD : svc == "wdg" ? WDG_UPLOAD : BOTH_UPLOAD;
    uploadFile(filePath, retry, service);
    String result = "<html><body><h3>Upload result</h3>";
    if (service != WDG_UPLOAD) result += "WiGLE: " + uploadResult[WIGLE_UPLOAD] + "<br>";
    if (service != WIGLE_UPLOAD) result += "WDG Wars: " + uploadResult[WDG_UPLOAD] + "<br><br>";
    result += "<a href=\"/\">Back</a></body></html>";

    server.send(200, "text/html", result);
    this->last_web_client_activity = millis();
  });

  // ---- GET /log : live log viewer ----
  server.on("/log", HTTP_GET, [this]() {
    this->last_web_client_activity = millis();

    // Build log output oldest-first from the ring buffer
    String logHtml = "<!DOCTYPE html><html><head>";
    logHtml += "<meta charset='utf-8'>";
    logHtml += "<meta http-equiv='refresh' content='5'>";
    logHtml += "<title>C5 Wardriver Log</title>";
    logHtml += "<style>";
    logHtml += "body{background:#000;color:#0f0;font-family:monospace;font-size:12px;padding:8px;}";
    logHtml += ".warn{color:#ff0;} .good{color:#0f0;} .std{color:#aaa;}";
    logHtml += "a{color:#08f;}";
    logHtml += "</style></head><body>";
    logHtml += "<b>C5 Wardriver — Live Log</b> ";
    logHtml += "<a href='/'>&#8592; Back</a><br>";
    logHtml += "<small>Auto-refreshes every 5s. Showing last " +
    String(Logger::ring_count) + "/" +
    String(LOG_RING_SIZE) + " lines.</small><hr>";

    // Walk ring buffer oldest-first
    int start = (Logger::ring_count < LOG_RING_SIZE)
    ? 0
    : Logger::ring_head;

    for (int i = 0; i < Logger::ring_count; i++) {
      int idx = (start + i) % LOG_RING_SIZE;
      String line = Logger::ring[idx];

      String css = "std";
      if (line.startsWith("[!]")) css = "warn";
      else if (line.startsWith("[+]")) css = "good";

      logHtml += "<span class='" + css + "'>" + line + "</span><br>";
    }

    logHtml += "</body></html>";
    server.send(200, "text/html", logHtml);
  });
  server.begin();
}

bool WiFiOps::monitorAP(unsigned long timeoutMs) {
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    if (adminSelectPressed) return false;
    this->showCountdown();
    delay(10);
    if (WiFi.softAPgetStationNum() > 0) {
      Logger::log(GUD_MSG, "Client connected.");
      return true;
    }
  }

  Logger::log(STD_MSG, "Timeout reached with no client.");
  return false;
}

void WiFiOps::shutdownAccessPoint(bool ap_active) {
  if ((ap_active) && (WiFi.status() != WL_CONNECTED))
    Logger::log(STD_MSG, "Shutting down Access Point and Web Server...");
  else
    Logger::log(STD_MSG, "Shutting down Web Server...");

  server.stop();
  if (ap_active) {
    if (WiFi.status() != WL_CONNECTED)
      WiFi.softAPdisconnect(true);  // true = wipe SSID/password
  }
  delay(100);  // small delay for stability

  this->serving = false;
}

void WiFiOps::showCountdown() {
  if (millis() - this->last_timer > TIMER_UPDATE) {
    this->last_timer = millis();
    display.tft->fillRect(0, SMALL_CHAR_HEIGHT * 4, TFT_WIDTH, SMALL_CHAR_HEIGHT * 4, ST77XX_BLACK);
    display.tft->setCursor(0, SMALL_CHAR_HEIGHT * 4);
    display.tft->println("Wardriving starts...\n");
    display.tft->setTextSize(2);
    display.tft->println(60 - ((millis() - this->last_web_client_activity) / 1000));
    display.tft->setTextSize(1);
  }
}

void WiFiOps::runStartupAdmin() {
  initWiFi();
  if (adminSelectPressed) return;
  const bool connected = tryConnectToWiFi();
  if (adminSelectPressed) return;
  if (!connected) {
    const uint32_t start = millis();
    while (!adminSelectPressed && millis() - start < 1000) delay(10);
    if (adminSelectPressed) return;
    startAccessPoint();
  }

  serveConfigPage();
  serving = true;
  last_web_client_activity = millis();

  if (!connected) {
    if (monitorAP()) {
      // A station joined while the unattended countdown was running.
      display.tft->fillRect(0, SMALL_CHAR_HEIGHT * 4, TFT_WIDTH, SMALL_CHAR_HEIGHT * 4, ST77XX_BLACK);
      display.tft->setCursor(0, SMALL_CHAR_HEIGHT * 4);
      display.tft->print("Client connected");
      while (serving && !adminSelectPressed) {
        server.handleClient();
        AdminSerialAction action = pollAdminSerialAction();
        if (action != AdminSerialAction::NONE) {
          if (action == AdminSerialAction::CORE) {
            if (!requestRole(CORE_MODE)) {
              Logger::log(WARN_MSG, "Mode request busy; admin remains active");
              continue;
            }
          }
          Logger::log(GUD_MSG, "Serial command: leaving admin mode");
          break;
        }
        if (!WiFi.softAPgetStationNum()) {
          Logger::log(STD_MSG, "Client disconnected.");
          break;
        }
      }
    }
  } else {
    while (serving && !adminSelectPressed) {
      server.handleClient();
      battery.main(millis());
      AdminSerialAction action = pollAdminSerialAction();
      if (action != AdminSerialAction::NONE) {
        if (action == AdminSerialAction::CORE) {
          if (!requestRole(CORE_MODE)) {
            Logger::log(WARN_MSG, "Mode request busy; admin remains active");
            continue;
          }
        }
        Logger::log(GUD_MSG, "Serial command: leaving admin mode");
        break;
      }
      if (WiFi.status() != WL_CONNECTED) {
        Logger::log(WARN_MSG, "WiFi connection lost — resuming wardriving...");
        break;
      }
    }
  }
  if (serving) shutdownAccessPoint(!connected);
}

bool WiFiOps::begin(bool skip_admin) {
#if defined(CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC)
  if (psramFound()) mbedtls_platform_set_calloc_free(allocateTlsMemory, esp_mbedtls_mem_free);
#endif
#ifdef C5_BENCH_MODE
  skip_admin = true;
#endif
  this->current_scan_mode = WIFI_STANDBY;

  watch_dock_return = SPIFFS.exists("/dock.skip");
  dock_misses_needed = watch_dock_return ? DOCK_DEPART_SCANS : 0;
  this->run_mode = settings.loadSetting<int>("m");
  corePopularity.reset(scan_channels, NUM_SCAN_CHANNELS);

  if (!skip_admin) {
#if C_BTN >= 0
    attachInterrupt(C_BTN, onAdminSelect, C_PULL ? FALLING : RISING);
    if (digitalRead(C_BTN) == (C_PULL ? LOW : HIGH)) adminSelectPressed = true;
    display.adminExitHint = true;
    display.clearScreen();
#endif
    if (!adminSelectPressed) runStartupAdmin();
#if C_BTN >= 0
    detachInterrupt(C_BTN);
    if (adminSelectPressed) {
      // Consume a held Select so it cannot activate a menu after startup.
      c_btn.justPressed();
      Logger::log(GUD_MSG, "Select: leaving admin mode");
    }
    adminSelectPressed = false;
    display.adminExitHint = false;
#endif
  }

#if C_BTN >= 0
  display.clearScreen();
  display.drawCenteredText("Starting wardrive...", true);
#endif
  if (!skip_admin) WiFi.mode(WIFI_OFF); // Preserve stored SDK credentials on admin exit.

  // Sanity check for modes and keys
  if (this->esp_now_key != "") {
    if (!settings.saveSetting<bool>("ek", this->esp_now_key))
      Logger::log(WARN_MSG, "Failed to save setting");
  }
  else
    this->esp_now_key = settings.loadSetting<String>("ek");

  //this->run_mode = settings.loadSetting<int>("m");
  this->use_encryption = settings.loadSetting<bool>("e");

#ifndef C5_BENCH_MODE
  Logger::log(STD_MSG, "ESP-NOW key loaded");
#endif

  if (this->run_mode == SOLO_MODE)
    Logger::log(STD_MSG, "Mode: SOLO");
  if (this->run_mode == NODE_MODE)
    Logger::log(STD_MSG, "Mode: NODE");
  if (this->run_mode == CORE_MODE)
    Logger::log(STD_MSG, "Mode: CORE");

  if (this->use_encryption)
    Logger::log(STD_MSG, "Encryption: Enabled");
  else
    Logger::log(STD_MSG, "Encryption: Disabled");

  // Collection activation is deferred until setup finishes GPS initialization.
  // finishStartup() prepares the selected role's first log before its receiver.
  this->init_time = millis();

  // Chunk 5: load geofence cache now that settings are fully initialised
  this->loadGeofenceCache();

  // Force Screen 1 redraw to clear any AP/admin phase display remnants
  g_force_display_redraw = true;

  return true;
}

// ============================================================
// Chunk 6: Dock mode state machine
// ============================================================

// -1 means no completed observation, 0 means absent, 1 means present.
int WiFiOps::pollDockScan(uint32_t now, uint32_t interval) {
  if (!dock_scan_pending) {
    if (now - dock_last_scan_time < interval || !dockSearchAllowed(now)) return -1;
    dock_last_scan_time = now;
    if (settings.loadSetting<String>(TRIGGER_SSID_NAME).isEmpty()) return 0;
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return -1;
    dock_scan_pending = WiFi.scanNetworks(true, true, false, 100) == WIFI_SCAN_RUNNING;
    return -1;
  }

  const int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) return -1;
  dock_scan_pending = false;
  if (count < 0) return -1;
  const String trigger = settings.loadSetting<String>(TRIGGER_SSID_NAME);
  bool found = false;
  if (!trigger.isEmpty()) {
    for (int i = 0; i < count && !found; ++i) found = WiFi.SSID(i) == trigger;
  }
  WiFi.scanDelete();
  if (dock_misses_needed) {
    if (found) dock_misses_needed = DOCK_DEPART_SCANS;
    else if (--dock_misses_needed == 0 && SPIFFS.exists("/dock.skip") && !SPIFFS.remove("/dock.skip"))
      dock_misses_needed = 1;
    return 0;
  }
  return int(found);
}

void WiFiOps::skipDockWait(uint32_t now, bool select) {
  if (dock_state == DOCK_STATE_MONITORING && !select) return;
  if (dock_state != DOCK_STATE_MONITORING && dock_state != DOCK_STATE_CONNECTING &&
      dock_state != DOCK_STATE_WAITING && dock_state != DOCK_STATE_FAILED) return;

  // Keep the trigger configuration intact, including across power cycles.
  if (!SPIFFS.open("/dock.skip", FILE_WRITE))
    Logger::log(WARN_MSG, "Dock skip active until reboot");
  dock_misses_needed = DOCK_DEPART_SCANS;
  watch_dock_return = true;
  if (dock_state == DOCK_STATE_MONITORING) departDock();
  else {
    dock_state = DOCK_STATE_FAILED;
    dock_fail_time = now - DOCK_FAIL_DISPLAY_MS;
  }
}

static void showDockResumeHint() {
  display.tft->setTextSize(1);
  display.tft->setCursor(0, TFT_HEIGHT - 2 * SMALL_CHAR_HEIGHT);
#ifdef SINGLE_NAV_BUTTON
  display.tft->println("Press button to resume");
#else
  display.tft->println("Press Select to resume");
#endif
  display.tft->print("wardriving");
}

// Dispatcher — called from main() when dock_state != DOCK_STATE_NONE.
void WiFiOps::runDockMode(uint32_t currentTime) {
  switch (this->dock_state) {
    case DOCK_STATE_CONNECTING:
      this->handleDockConnecting();
      break;
    case DOCK_STATE_WAITING:
      pollDockConnection();
      break;
    case DOCK_STATE_UPLOADING:
      this->handleDockUploading();
      break;
    case DOCK_STATE_MONITORING:
      this->handleDockMonitoring(currentTime);
      break;
    case DOCK_STATE_FAILED:
      // Wait for failure display timeout then resume wardriving
      if (currentTime - this->dock_fail_time >= DOCK_FAIL_DISPLAY_MS) {
        Logger::log(STD_MSG, "[DOCK] Failure display expired — resuming wardrive");
        if (!this->resumeCollectionRadio()) {
          this->dock_fail_time = millis();
          Logger::log(WARN_MSG, "[DOCK] Radio resume failed; retrying after timeout");
          break;
        }
        if (roleUsesBle(run_mode) && !this->initBLE()) {
          this->dock_fail_time = millis();
          Logger::log(WARN_MSG, "[DOCK] BLE resume failed; collection remains paused");
          break;
        }
        this->dock_state            = DOCK_STATE_NONE;
        this->dock_connect_attempts = 0;
        dock_depart_time = millis();
        g_force_display_redraw = true;
        display.clearScreen();
      }
      break;
    default:
      this->dock_state = DOCK_STATE_NONE;
      break;
  }
}

// Start one connection attempt. Later loop passes check its deadline.
// Retries up to DOCK_CONNECT_ATTEMPTS times across successive main() cycles.
void WiFiOps::handleDockConnecting() {
  String trigSSID = settings.loadSetting<String>(TRIGGER_SSID_NAME);
  String trigPass = settings.loadSetting<String>(TRIGGER_PASS_NAME);
  watch_dock_return = false;

  char attempt[24];
  snprintf(attempt, sizeof(attempt), "Attempt %d/%d", dock_connect_attempts + 1, DOCK_CONNECT_ATTEMPTS);
  Logger::log(STD_MSG, "[DOCK] " + String(attempt) + " to: " + trigSSID);

  display.clearScreen();
  display.tft->setCursor(0, 0);
  display.tft->setTextSize(2);
  display.tft->setTextColor(ST77XX_CYAN, ST77XX_BLACK);
  display.tft->println("DOCK MODE");
  display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  display.tft->println("Connecting");
  display.tft->println(trigSSID);
  display.tft->setTextSize(1);
  display.tft->println(attempt);
  display.tft->println("Press button to skip");

  if (!stopCollectionTransport() || !deinitBLE() || !WiFi.mode(WIFI_OFF)) {
    this->dock_state = DOCK_STATE_FAILED;
    this->dock_fail_time = millis();
    return;
  }
  this->initWiFi();

  WiFi.mode(WIFI_STA);
  WiFi.begin(trigSSID.c_str(), trigPass.c_str());

  dock_connect_started = millis();
  dock_state = DOCK_STATE_WAITING;
}

void WiFiOps::pollDockConnection() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (!connected && millis() - dock_connect_started < DOCK_CONNECT_TIMEOUT) return;
  const String trigSSID = settings.loadSetting<String>(TRIGGER_SSID_NAME);
  if (connected) {
    this->dock_ip = WiFi.localIP().toString();
    Logger::log(GUD_MSG, "[DOCK] Connected! IP: " + this->dock_ip);

    // Show dock banner on TFT
    display.clearScreen();
    display.tft->setCursor(0, 0);
    display.tft->setTextColor(ST77XX_GREEN, ST77XX_BLACK);
    display.tft->println("DOCKED");
    display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
    display.tft->println(trigSSID);
    display.tft->setTextColor(ST77XX_YELLOW, ST77XX_BLACK);
    display.tft->println(this->dock_ip);
    display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
    display.tft->println("browse to config");

    // Start web server so you can access config/files while docked
    this->serveConfigPage();
    this->serving = true;
    this->last_web_client_activity = millis();

    if (sd_obj.supported) {
      this->dock_state = DOCK_STATE_UPLOADING;
    } else {
      display.tft->println("No SD - web UI only");
      showDockResumeHint();
      this->dock_last_scan_time = millis();
      this->dock_depart_count = 0;
      this->dock_state = DOCK_STATE_MONITORING;
    }

  } else {
    WiFi.disconnect(true);
    this->dock_connect_attempts++;
    Logger::log(WARN_MSG, "[DOCK] Attempt " +
                String(this->dock_connect_attempts) + " failed");

    if (this->dock_connect_attempts >= DOCK_CONNECT_ATTEMPTS) {
      Logger::log(WARN_MSG, "[DOCK] All connection attempts failed");

      display.clearScreen();
      display.tft->setCursor(0, 0);
      display.tft->setTextColor(ST77XX_RED, ST77XX_BLACK);
      display.tft->println("DOCK FAILED");
      display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
      display.tft->println(trigSSID);
      display.tft->println("Resuming in");
      display.tft->printf("%ds, or press a button", DOCK_FAIL_DISPLAY_MS / 1000);

      this->dock_state    = DOCK_STATE_FAILED;
      this->dock_fail_time = millis();
    } else {
      dock_state = DOCK_STATE_CONNECTING;
    }
  }
}

// Run once after successful connection: upload all pending files
// then transition to monitoring.
void WiFiOps::handleDockUploading() {
  Logger::log(STD_MSG, "[DOCK] Starting bulk upload of pending files");

  display.clearScreen();
  display.tft->setCursor(0, 0);
  display.tft->setTextColor(ST77XX_CYAN, ST77XX_BLACK);
  display.tft->println("UPLOADING");
  display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  display.tft->println(this->dock_ip);

  this->uploadAllPending();
  showDockResumeHint();

  this->dock_last_scan_time = millis();
  this->dock_depart_count   = 0;
  this->dock_state          = DOCK_STATE_MONITORING;
}

// Called every main() cycle while docked.
// Services web server and runs passive scan every DOCK_SCAN_INTERVAL.
// Departs when trigger SSID is absent for DOCK_DEPART_SCANS consecutive scans.
void WiFiOps::handleDockMonitoring(uint32_t currentTime) {
  // Service any web browser clients
  server.handleClient();
  if (dock_state != DOCK_STATE_MONITORING) return; // A mode request may have ended docking.
  // Keep battery main running so chargeRate sampling fires
  battery.main(currentTime);

  const int found = pollDockScan(currentTime, DOCK_SCAN_INTERVAL);
  if (found < 0) return;
  if (found) {
    Logger::log(STD_MSG, "[DOCK] Trigger SSID still visible — staying docked");
    this->dock_depart_count = 0;

  } else {
    this->dock_depart_count++;
    Logger::log(STD_MSG, "[DOCK] Trigger SSID absent (" +
                String(this->dock_depart_count) + "/" +
                String(DOCK_DEPART_SCANS) + ")");

    if (this->dock_depart_count >= DOCK_DEPART_SCANS)
      this->departDock();
  }
}

// Clean teardown: stop web server, disconnect WiFi,
// reinitialise for wardriving, start a fresh log file.
void WiFiOps::departDock() {
  Logger::log(STD_MSG, "[DOCK] Departing — tearing down dock mode");

  // Stop web server (keep STA mode, AP was never started)
  this->shutdownAccessPoint(false);

  // Reinitialise WiFi and BLE for wardriving
  if (!this->resumeCollectionRadio()) {
    this->dock_state = DOCK_STATE_FAILED;
    this->dock_fail_time = millis();
    Logger::log(WARN_MSG, "[DOCK] Radio resume failed; collection remains paused");
    return;
  }
  if (roleUsesBle(run_mode) && !this->initBLE()) {
    this->dock_state = DOCK_STATE_FAILED;
    this->dock_fail_time = millis();
    Logger::log(WARN_MSG, "[DOCK] BLE resume failed; collection remains paused");
    return;
  }
  if (this->run_mode == SOLO_MODE)
    this->resetSoloYieldScan();

  // Fresh log file so post-dock drive gets its own file
  this->startLog(LOG_FILE_NAME);

  // Reset all dock state
  this->dock_state            = DOCK_STATE_NONE;
  this->dock_connect_attempts = 0;
  this->dock_depart_count     = 0;
  this->dock_ip               = "";
  this->dock_depart_time       = millis();
  g_force_display_redraw = true;

  Logger::log(GUD_MSG, "[DOCK] Departed — wardriving resumed");

  display.clearScreen();
  display.tft->setCursor(0, 0);
  display.tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  display.tft->println("WARDRIVE");
  display.tft->println("RESUMED");
}

// ============================================================

void WiFiOps::main(uint32_t currentTime, bool in_sd_files) {
  serviceSoloBle(4);
  if (!startupComplete) {
    if (!finishStartup()) return;
    Logger::log(GUD_MSG, "Collection startup ready");
  }
  serviceCoreTx();
  this->drainClusterReceives();
  this->serviceNodeControl();
  this->serviceCoreDelivery();
  this->serviceNodeDelivery();
  this->drainNodeTxFailures();
  drainRecordAcks();
  serviceCoreTx(); // Start newly queued replies before role or storage work can block.
  this->serviceRoleRequest();
#ifdef C5_BENCH_MODE
  if (run_mode == NODE_MODE) {
    const int mode = Bench::nodeMode();
    if (mode == 2) {
      static uint32_t lastHeartbeat = 0;
      if (currentTime - lastHeartbeat >= 1000) {
        lastHeartbeat = currentTime;
        this->setFixedChannel(ESPNOW_CHANNEL);
        this->sendHeartbeat();
      }
      return;
    }
  }
#endif

  // Chunk 6: dock mode takes priority over normal wardrive cycle
  if (this->dock_state != DOCK_STATE_NONE) {
    this->runDockMode(currentTime);
    return;
  }

  // Retry only the failed initial open; rollover preserves its caller's counters.
  if (initialLogPending && currentTime - lastInitialLogAttempt >= 5000 &&
      settings.loadSetting<bool>("SavePCAP")
#if defined(HAS_SD)
      && sd_obj.supported
#endif
  ) {
    lastInitialLogAttempt = currentTime;
    this->startLog(LOG_FILE_NAME);
  }

  if (this->current_scan_mode == WIFI_WARDRIVING)
    this->runWardrive(currentTime);

  if ((this->run_mode == NODE_MODE) && (!g_have_core)) {
    if (currentTime - g_last_req_ms >= g_req_interval_ms) {
      g_last_req_ms = currentTime;
      this->sendCoreRequest();

      // simple backoff: double up to max
      uint32_t nextInterval = g_req_interval_ms * 2;
      g_req_interval_ms = (nextInterval > REQ_MAX_MS) ? REQ_MAX_MS : nextInterval;
    }
    return;
  }
#ifndef C5_BENCH_MODE
  // After startup admin, either log-owning role can dock while waiting for GPS.
  if (this->current_scan_mode == WIFI_STANDBY && !in_sd_files &&
      (this->run_mode == SOLO_MODE || this->run_mode == CORE_MODE) &&
      pollDockScan(currentTime, STANDBY_SCAN_INTERVAL) == 1) {
    Logger::log(STD_MSG, "[DOCK] Trigger SSID found in standby");
    dock_state = DOCK_STATE_CONNECTING;
    dock_connect_attempts = 0;
  }
#endif

  if (this->run_mode == CORE_MODE) {
    if (currentTime - g_last_debug_print >= DEBUG_OUTPUT_DELAY) {
      g_last_debug_print = currentTime;
      Logger::log(STD_MSG, "Timed Node Table Output: ");
      this->debugPrintNodeTable();
    }
    if (this->removeStaleNodes()) {
      this->handleNodeTopologyChange();
    }
  }
}
