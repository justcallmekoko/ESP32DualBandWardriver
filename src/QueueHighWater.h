#pragma once
#include <stdint.h>

namespace QueueMetrics {
// For one serialized producer and any consumer interleaving: sample depth
// immediately before a successful push. Consumers can only lower that depth.
// The bound may overstate the actual peak by one, but cannot hide a full queue.
// Do not use this bound with concurrent producers or a failed push.
constexpr uint32_t afterAcceptedPushUpper(uint32_t before, uint32_t capacity) {
  return before < capacity ? before + 1 : capacity;
}
}
