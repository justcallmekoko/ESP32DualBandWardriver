#include "RuntimeTiming.h"
#include <Arduino.h>

namespace RuntimeTiming {
static Summary summaries[Count];
static const char* const names[Count] = {"loop", "wifi", "settings", "battery", "gps",
  "sd", "buffer", "ui", "bench", "rx", "radio_callback", "callback_service",
#ifdef C5_BENCH_MODE
  "receipt_lookup", "receipt_index", "wal_stage", "wal_csv",
  "receipt_open", "receipt_read", "receipt_append", "receipt_sync", "receipt_close",
#endif
};
void record(Stage stage, uint32_t elapsed) { summaries[stage].add(elapsed); }
Scope::Scope(Stage stage, bool enabled) : stage(stage), enabled(enabled), started(enabled ? micros() : 0) {}
Scope::~Scope() { if (enabled) record(stage, uint32_t(micros() - started)); }
#ifdef C5_BENCH_MODE
void Scope::nextStage(Stage next) {
  if (!enabled) return;
  const uint32_t now = micros();
  record(stage, now - started);
  stage = next;
  started = now;
}
#endif
void report(uint32_t now) {
  static uint32_t last = 0;
  if (uint32_t(now - last) < 10000) return;
  last = now;
  for (unsigned i = 0; i < Count; ++i) {
    const Summary s = summaries[i]; summaries[i] = Summary{};
    if (s.samples) Serial.printf("TIMING stage=%s samples=%lu mean_us=%lu max_us=%lu over10ms=%lu\n",
      names[i], (unsigned long)s.samples, (unsigned long)(s.total / s.samples),
      (unsigned long)s.maximum, (unsigned long)s.over10ms);
  }
}
}
