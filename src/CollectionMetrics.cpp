#include "BenchDiagnostics.h"
#include <atomic>
#include <Arduino.h>

namespace Bench {
static std::atomic<uint32_t> counters[Count] = {};
static std::atomic<uint32_t> recoveries[NodeTxEventCount] = {};
static const char* const names[] = {
  "rx_text", "bad_length", "geo_rejected", "parse_failed", "duplicate", "no_gps", "append_attempt",
  "ack_queued", "ack_queue_full", "admin_queued", "admin_failed", "buffer_full", "write_disabled",
  "sd_open_failed", "sd_bytes_requested", "sd_bytes_written", "sd_short_write",
  "sd_sync_failed", "sd_close_failed", "sd_commit_ok", "buffer_high_bytes",
  "solo_ble_offered", "solo_ble_queue_full", "solo_ble_queue_high_upper", "solo_ble_ineligible",
  "solo_ble_duplicate", "solo_ble_append_failed", "solo_ble_appended",
  "rx_offered", "rx_processed", "rx_queue_full", "rx_invalid", "rx_mode_dropped",
  "ack_send_queued", "ack_send_failed", "ack_send_busy", "tx_succeeded", "tx_failed",
  "rx_queue_high_upper", "node_ack_queue_high_upper", "record_ack_queue_high",
  "node_wifi_discovered", "node_wifi_history_filtered", "node_wifi_excluded",
  "node_ble_discovered", "node_ble_history_filtered",
  "node_wifi_offered", "node_wifi_collection_blocked", "node_wifi_ble_unassigned", "node_wifi_invalid_length", "node_wifi_paused", "node_wifi_no_session", "node_wifi_sequence_exhausted", "node_wifi_duplicate", "node_wifi_queue_accepted", "node_wifi_queue_full", "node_wifi_queue_invalid", "node_wifi_queue_duplicate", "node_wifi_legacy_unavailable", "node_wifi_legacy_rejected", "node_wifi_legacy_accepted",
  "node_ble_offered", "node_ble_collection_blocked", "node_ble_ble_unassigned", "node_ble_invalid_length", "node_ble_paused", "node_ble_no_session", "node_ble_sequence_exhausted", "node_ble_duplicate", "node_ble_queue_accepted", "node_ble_queue_full", "node_ble_queue_invalid", "node_ble_queue_duplicate", "node_ble_legacy_unavailable", "node_ble_legacy_rejected", "node_ble_legacy_accepted"
};
static_assert(sizeof(names) / sizeof(names[0]) == Count, "Name every production counter");
void add(Counter counter, uint32_t value) {
  if (unsigned(counter) < Count) counters[counter].fetch_add(value, std::memory_order_relaxed);
}
void nodeAdmission(bool ble, NodeAdmissionEvent event) {
  constexpr unsigned width = unsigned(NodeAdmissionEvent::Count);
  static_assert(NodeBleOffered - NodeWifiOffered == width, "Match typed admission counters");
  static_assert(Count - NodeBleOffered == width, "Name every admission outcome");
  if (unsigned(event) < width)
    add(Counter(unsigned(NodeWifiOffered) + (ble ? width : 0) + unsigned(event)));
}
void observeHighWater(Counter counter, uint32_t value) {
  if (unsigned(counter) >= Count) return;
  uint32_t previous = counters[counter].load(std::memory_order_relaxed);
  while (previous < value && !counters[counter].compare_exchange_weak(
      previous, value, std::memory_order_relaxed)) {}
}
uint32_t counterValue(Counter counter) {
  return unsigned(counter) < Count ? counters[counter].load(std::memory_order_relaxed) : 0;
}
const char* counterName(Counter counter) {
  return unsigned(counter) < Count ? names[counter] : "invalid";
}
void nodeTxRecovery(NodeTxEvent event) {
  if (unsigned(event) < NodeTxEventCount) recoveries[event].fetch_add(1, std::memory_order_relaxed);
}
uint32_t recoveryValue(NodeTxEvent event) {
  return unsigned(event) < NodeTxEventCount ? recoveries[event].load(std::memory_order_relaxed) : 0;
}

#ifndef C5_BENCH_MODE
// Normal reporting contains no command parser, radio mutation or bypass.
// Spread output across main-loop iterations instead of another UART burst.
void productionReport(uint32_t now) {
  static const char* const recoveryNames[] = {
    "completion_queued", "completion_reopened", "completion_stale",
    "completion_overflow", "completion_history_reset"
  };
  static_assert(sizeof(recoveryNames) / sizeof(recoveryNames[0]) == NodeTxEventCount,
                "Name every recovery counter");
  static uint32_t snapshot[Count + NodeTxEventCount] = {};
  static uint32_t sampledAt = 0, lastLine = 0;
  static unsigned index = Count + NodeTxEventCount;
  if (index == Count + NodeTxEventCount) {
    if (uint32_t(now - sampledAt) < 10000) return;
    sampledAt = now;
    // Individually atomic observations, not a transaction across all counters.
    for (unsigned i = 0; i < Count; ++i) snapshot[i] = counterValue(Counter(i));
    for (unsigned i = 0; i < NodeTxEventCount; ++i) snapshot[Count + i] = recoveryValue(NodeTxEvent(i));
    index = 0;
  }
  if (uint32_t(now - lastLine) < 50) return;
  char line[112];
  const char* name = index < Count ? counterName(Counter(index)) : recoveryNames[index - Count];
  const int length = snprintf(line, sizeof(line), "METRIC count %s=%lu sample_ms=%lu\n",
    name, (unsigned long)snapshot[index], (unsigned long)sampledAt);
  if (length <= 0 || size_t(length) >= sizeof(line) || Serial.availableForWrite() < length) return;
  Serial.write(reinterpret_cast<const uint8_t*>(line), size_t(length));
  lastLine = now;
  ++index;
}
#endif
}
