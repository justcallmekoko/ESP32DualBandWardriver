#pragma once
#include <cstdint>

namespace RuntimeTiming {
enum Stage { Loop, Wifi, Settings, Battery, Gps, Sd, Buffer, Ui, Bench, Rx,
             RadioCallback, CallbackService,
#ifdef C5_BENCH_MODE
             ReceiptLookup, ReceiptIndex, JournalStage, JournalCsv,
             ReceiptOpen, ReceiptRead, ReceiptAppend, ReceiptSync, ReceiptClose,
#endif
             Count };
struct Summary {
  uint64_t total = 0;
  uint32_t samples = 0, maximum = 0, over10ms = 0;
  void add(uint32_t elapsed) {
    total += elapsed; ++samples;
    if (elapsed > maximum) maximum = elapsed;
    if (elapsed >= 10000) ++over10ms;
  }
};
// Main-task owned; callbacks only publish timestamps through atomics.
void record(Stage stage, uint32_t elapsed);
void report(uint32_t now);
class Scope {
public:
  Scope(Stage stage, bool enabled);
  ~Scope();
#ifdef C5_BENCH_MODE
  void nextStage(Stage next);
#endif
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
private:
  Stage stage;
  bool enabled;
  uint32_t started;
};
}
