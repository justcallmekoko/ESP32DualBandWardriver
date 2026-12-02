#pragma once
#include <stdint.h>

namespace Bench {
enum NodeTxEvent { CompletionQueued, CompletionReopened, CompletionStale,
                   CompletionOverflow, CompletionHistoryReset, NodeTxEventCount };
enum class NodeAdmissionEvent {
  Offered, CollectionBlocked, BleUnassigned, InvalidLength, Paused, NoSession, SequenceExhausted, Duplicate, QueueAccepted, QueueFull, QueueInvalid, QueueDuplicate, LegacyUnavailable, LegacyRejected, LegacyAccepted, Count
};
void nodeAdmission(bool ble, NodeAdmissionEvent event);
enum Counter {
  RxText, BadLength, GeoRejected, ParseFailed, Duplicate, NoGps, AppendAttempt,
  AckQueued, AckQueueFull, AdminQueued, AdminFailed, BufferFull, WriteDisabled,
  SdOpenFailed, SdBytesRequested, SdBytesWritten, SdShortWrite,
  SdSyncFailed, SdCloseFailed, SdCommitOk, BufferHighBytes,
  SoloBleOffered, SoloBleQueueFull, SoloBleQueueHighUpper, SoloBleIneligible,
  SoloBleDuplicate, SoloBleAppendFailed, SoloBleAppended,
  RxOffered, RxProcessed, RxQueueFull, RxInvalid, RxModeDropped,
  AckSendQueued, AckSendFailed, AckSendBusy, TxSucceeded, TxFailed,
  RxQueueHighUpper, NodeAckQueueHighUpper, RecordAckQueueHigh,
  NodeWifiDiscovered, NodeWifiHistoryFiltered, NodeWifiExcluded,
  NodeBleDiscovered, NodeBleHistoryFiltered,
  NodeWifiOffered, NodeWifiCollectionBlocked, NodeWifiBleUnassigned, NodeWifiInvalidLength, NodeWifiPaused, NodeWifiNoSession, NodeWifiSequenceExhausted, NodeWifiDuplicate, NodeWifiQueueAccepted, NodeWifiQueueFull, NodeWifiQueueInvalid, NodeWifiQueueDuplicate, NodeWifiLegacyUnavailable, NodeWifiLegacyRejected, NodeWifiLegacyAccepted,
  NodeBleOffered, NodeBleCollectionBlocked, NodeBleBleUnassigned, NodeBleInvalidLength, NodeBlePaused, NodeBleNoSession, NodeBleSequenceExhausted, NodeBleDuplicate, NodeBleQueueAccepted, NodeBleQueueFull, NodeBleQueueInvalid, NodeBleQueueDuplicate, NodeBleLegacyUnavailable, NodeBleLegacyRejected, NodeBleLegacyAccepted, Count
};
// Accounting is always enabled. Only commands, bypasses and bench UI are gated.
void add(Counter counter, uint32_t value = 1);
void observeHighWater(Counter counter, uint32_t value);
uint32_t counterValue(Counter counter);
const char* counterName(Counter counter);
void nodeTxRecovery(NodeTxEvent event);
uint32_t recoveryValue(NodeTxEvent event);
#ifdef C5_BENCH_MODE
void txResult(uint8_t type, bool succeeded);
void coreRxCallback();
void espNowRegistration(int receiveResult, int sendResult);
bool bypassGeofence();
int nodeMode(); // 0: scan normally, 1: Wi-Fi only, 2: hold on control channel
bool failLogCreateOnce();
bool consumeBleRoleTrigger();
bool consumeWifiRoleTrigger();
void begin();
void poll(uint32_t now);
void banner();
#else
void productionReport(uint32_t now);
inline bool bypassGeofence() { return false; }
inline void begin() {}
inline void poll(uint32_t now) { productionReport(now); }
inline void banner() {}
#endif
}
