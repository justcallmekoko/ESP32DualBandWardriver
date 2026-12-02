#include "../src/QueueHighWater.h"
#include <cassert>

int main() {
  for (unsigned capacity = 1; capacity <= 64; ++capacity) {
    for (unsigned before = 0; before <= capacity; ++before) {
      for (unsigned removed = 0; removed <= before; ++removed) {
        const unsigned atPush = before - removed;
        if (atPush == capacity) continue; // Push would fail; no bound update.
        const unsigned after = atPush + 1;
        const unsigned actualPeak = before > after ? before : after;
        const unsigned upper = QueueMetrics::afterAcceptedPushUpper(before, capacity);
        assert(actualPeak <= upper && upper <= capacity);
        assert(upper - actualPeak <= 1);
      }
    }
  }
}
