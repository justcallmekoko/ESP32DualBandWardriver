#include "../src/BenchDiagnostics.h"
#include <Arduino.h>
#include <thread>

MetricsSerialStub Serial;
int main() {
  using namespace Bench;
  assert(!bypassGeofence());
  add(RxQueueFull, 7);
  observeHighWater(RxQueueHighUpper, 4);
  observeHighWater(RxQueueHighUpper, 2);
  observeHighWater(BufferHighBytes, 96);
  observeHighWater(BufferHighBytes, 32);
  add(SdSyncFailed);
  add(SdCloseFailed, 2);
  add(SdCommitOk, 3);
  nodeTxRecovery(CompletionOverflow);
  for (unsigned e = 0; e < unsigned(NodeAdmissionEvent::Count); ++e) {
    nodeAdmission(false, NodeAdmissionEvent(e));
    nodeAdmission(true, NodeAdmissionEvent(e));
    assert(counterValue(Counter(NodeWifiOffered + e)) == 1);
    assert(counterValue(Counter(NodeBleOffered + e)) == 1);
  }
  nodeAdmission(false, NodeAdmissionEvent::Count); // Invalid event must not cross into BLE.
  assert(counterValue(NodeBleOffered) == 1);
  Serial.available = 0;
  poll(10000); // Capture a sample but never write into a full UART.
  assert(Serial.writes == 0);
  add(RxQueueFull);
  Serial.available = 112;
  for (unsigned n = 0; n < Count + NodeTxEventCount; ++n) {
    poll(10050 + n * 50);
    assert(Serial.writes == n + 1);
    poll(10051 + n * 50);
    assert(Serial.writes == n + 1); // At most one line per 50 ms.
  }
  assert(Serial.output.find("rx_queue_full=7 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("completion_overflow=1 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("rx_queue_high_upper=4 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("buffer_high_bytes=96 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("sd_sync_failed=1 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("sd_close_failed=2 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("sd_commit_ok=3 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("BENCH") == std::string::npos);
  assert(Serial.output.find("node_wifi_collection_blocked=1 sample_ms=10000") != std::string::npos);
  assert(Serial.output.find("node_ble_queue_accepted=1 sample_ms=10000") != std::string::npos);
  const auto previous = Serial.writes;
  poll(19999);
  assert(Serial.writes == previous);
  for (unsigned n = 0; n < Count + NodeTxEventCount; ++n) poll(20000 + n * 50);
  assert(Serial.output.find("rx_queue_full=8 sample_ms=20000") != std::string::npos);
  assert(counterValue(Count) == 0 && recoveryValue(NodeTxEventCount) == 0);

  // Model independent Wi-Fi callbacks and main-task updates to one counter.
  std::thread workers[4];
  for (unsigned worker = 0; worker < 4; ++worker) workers[worker] = std::thread([worker] {
    for (unsigned n = 0; n < 25000; ++n) {
      add(ParseFailed);
      observeHighWater(RxQueueHighUpper, worker * 25000 + n);
    }
  });
  for (auto& worker : workers) worker.join();
  assert(counterValue(ParseFailed) == 100000);
  assert(counterValue(RxQueueHighUpper) == 99999);
}
