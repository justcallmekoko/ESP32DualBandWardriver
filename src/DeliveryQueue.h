#pragma once
#include "DeliveryProtocol.h"

namespace Delivery {
enum class Admission { Accepted, Full, Invalid, Duplicate };
enum class AckResult { Unknown, Received, Backpressure, Persisted, Rejected, Suppressed };
enum class Expiry { Age, Attempts };

struct QueueCounts {
  uint32_t admitted = 0, full = 0, invalid = 0, duplicate = 0, sent = 0;
  uint32_t received = 0, backpressure = 0, persisted = 0, rejected = 0;
  uint32_t suppressed = 0, expiredAge = 0, expiredAttempts = 0;
  uint32_t expiredUnsent = 0;
};

// Callers serialize access; incoming ACKs are marshalled from the Wi-Fi callback
// before using this queue. No allocation or Arduino dependency.
template<size_t Capacity> class RetryQueue {
  static_assert(Capacity > 0 && Capacity <= 40, "Bound Node queue memory");
public:
  // Each record gets at most one window to start and one to finish. No retry
  // extends the second window beyond the Core's terminal-status retention.
  static constexpr uint32_t MaxAgeMs = 60000;
  static constexpr uint8_t MaxAttempts = 8;
  // Driver completion only means that a radio send finished. Bound records
  // awaiting a Core response independently of the number of retained records.
  static constexpr size_t MaxUnacknowledged = 2;
  Admission enqueue(const Frame& frame, uint32_t now) {
    if (frame.type != Observation || !valid(frame)) { ++counts.invalid; return Admission::Invalid; }
    if (find(frame.id)) { ++counts.duplicate; return Admission::Duplicate; }
    for (auto& slot : slots) if (!slot.used) {
      slot = Slot{};
      slot.frame = frame; slot.created = slot.due = now; slot.used = true;
      ++depth; ++counts.admitted;
      if (depth > highWater) highWater = depth;
      return Admission::Accepted;
    }
    ++counts.full;
    return Admission::Full;
  }
  bool next(uint32_t now, Frame& out) {
    const bool windowAvailable = unacknowledged() < MaxUnacknowledged;
    for (size_t n = 0; n < Capacity; ++n) {
      size_t i = (cursor + n) % Capacity;
      auto& slot = slots[i];
      if (slot.used && uint32_t(now - slot.windowStart()) < MaxAgeMs &&
          slot.attempts < MaxAttempts && due(now, slot.due) &&
          (slot.awaitingAck || windowAvailable)) {
        // At a due retry, give an unsent observation one turn if both credits
        // are occupied and this ID has already had four sends. Keep the ID
        // eligible for further retries and late ACKs. Honor explicit pressure.
        const bool offerCredit = !windowAvailable && slot.attempts >= 4 && !slot.backpressured;
        if (offerCredit || (windowAvailable && !slot.awaitingAck)) {
          const size_t first = nextForCredit(i, now, offerCredit);
          if (first != Capacity) {
            if (offerCredit) slot.awaitingAck = false;
            i = first;
          }
        }
        out = slots[i].frame;
        cursor = (i + 1) % Capacity;
        return true;
      }
    }
    return false;
  }
  // Count attempts only after esp_now_send accepts the frame. Driver-busy
  // rejection uses defer(), without claiming that a radio attempt occurred.
  bool sent(RecordId id, uint32_t now, uint32_t jitter) {
    Slot* slot = find(id);
    if (!slot || slot->attempts >= MaxAttempts) return false;
    // Waiting for the first radio turn must not consume the time available
    // for Core storage, backpressure retries and the final acknowledgment.
    if (!slot->attempts) slot->firstSent = now;
    ++slot->attempts; ++counts.sent;
    slot->awaitingAck = true;
    slot->backpressured = false;
    const unsigned shift = slot->attempts > 5 ? 4 : slot->attempts - 1;
    slot->due = now + (250U << shift) + jitter % 101U;
    return true;
  }
  bool defer(RecordId id, uint32_t now, uint32_t jitter) {
    Slot* slot = find(id);
    if (!slot) return false;
    slot->due = now + 25U + jitter % 101U;
    return true;
  }
  AckResult acknowledge(const Frame& ack, uint32_t now) {
    if (ack.type != Ack || !valid(ack)) return AckResult::Unknown;
    Slot* slot = find(ack.id);
    if (!slot) return AckResult::Unknown;
    if (ack.status == Status::Received) {
      ++counts.received;
      slot->awaitingAck = false;
      slot->due = now + 2000U;
      return AckResult::Received;
    }
    if (ack.status == Status::RejectedFull || ack.status == Status::RejectedStorage) {
      ++counts.backpressure;
      // Retain occupied credit through congestion backoff. A Received ACK
      // may have released it earlier; do not manufacture another credit here.
      slot->backpressured = true;
      slot->due = now + 2000U;
      return AckResult::Backpressure;
    }
    slot->used = false; --depth;
    if (Delivery::persisted(ack.status)) { ++counts.persisted; return AckResult::Persisted; }
    if (ack.status == Status::SuppressedObservation) { ++counts.suppressed; return AckResult::Suppressed; }
    ++counts.rejected;
    return AckResult::Rejected;
  }
  // Return each expired ID for production accounting. Exhaustion means outcome
  // unconfirmed, not proof the Core lost a record (the terminal ACK may be lost).
  bool expire(uint32_t now, Frame& out, Expiry& reason) {
    for (auto& slot : slots) if (slot.used) {
      const bool aged = due(now, slot.windowStart() + MaxAgeMs);
      const bool exhausted = slot.attempts >= MaxAttempts;
      if (!aged) {
        // After the last response backoff, release radio credit for other work.
        // Keep the ID until the fixed first-send response deadline.
        if (exhausted && due(now, slot.due)) slot.awaitingAck = false;
        continue;
      }
      out = slot.frame; reason = exhausted ? Expiry::Attempts : Expiry::Age;
      if (exhausted) ++counts.expiredAttempts; else ++counts.expiredAge;
      if (!slot.attempts) ++counts.expiredUnsent;
      slot.used = false; --depth;
      return true;
    }
    return false;
  }
  size_t size() const { return depth; }
  bool waitForCredit(uint32_t now, uint32_t windowStart) const {
    // An ACK heard on channel 6 can release a slot for a waiting observation.
    // Bound the whole rendezvous so discovery continues during congestion.
    constexpr uint32_t MaxCreditListenMs = 1200;
    return uint32_t(now - windowStart) < MaxCreditListenMs &&
      depth > MaxUnacknowledged && unacknowledged() == MaxUnacknowledged;
  }
  size_t unacknowledged() const {
    size_t count = 0;
    for (const auto& slot : slots) if (slot.used && slot.awaitingAck) ++count;
    return count;
  }
  size_t highWaterMark() const { return highWater; }
  uint32_t oldestAge(uint32_t now) const {
    uint32_t age = 0;
    for (const auto& slot : slots) {
      if (!slot.used || !due(now, slot.created)) continue;
      const uint32_t elapsed = now - slot.created;
      if (elapsed > age) age = elapsed;
    }
    return age;
  }
  QueueCounts counts;
private:
  // A free credit goes to the earliest deadline among eligible first sends
  // and retries. A credit lent by a due retry is reserved for a first send.
  size_t nextForCredit(size_t start, uint32_t now, bool firstSendOnly) const {
    size_t oldest = Capacity;
    uint32_t longestWait = 0;
    for (size_t offset = 0; offset < Capacity; ++offset) {
      const size_t i = (start + offset) % Capacity;
      const auto& slot = slots[i];
      const uint32_t age = now - slot.windowStart();
      if (slot.used && !slot.awaitingAck && slot.attempts < MaxAttempts &&
          (!firstSendOnly || !slot.attempts) && age < MaxAgeMs && due(now, slot.due) &&
          (oldest == Capacity || age > longestWait)) {
        oldest = i;
        longestWait = age;
      }
    }
    return oldest;
  }
  struct Slot {
    Frame frame;
    uint32_t created = 0, firstSent = 0, due = 0;
    uint8_t attempts = 0;
    bool used = false, awaitingAck = false, backpressured = false;
    uint32_t windowStart() const { return attempts ? firstSent : created; }
  };
  Slot slots[Capacity];
  size_t depth = 0, highWater = 0, cursor = 0;
  static bool due(uint32_t now, uint32_t deadline) { return int32_t(now - deadline) >= 0; }
  Slot* find(RecordId id) {
    for (auto& slot : slots) if (slot.used && sameRecord(slot.frame.id, id)) return &slot;
    return nullptr;
  }
};
// The joint Wi-Fi/BLE resume filled 24 slots and refused nine more observations.
// Extra slots retain that burst while the existing two-record radio window drains.
constexpr size_t NodeQueueCapacity = 40;
using NodeQueue = RetryQueue<NodeQueueCapacity>;
static_assert(sizeof(NodeQueue) <= 10240, "Bound the Node retry queue to 10 KiB");
} // namespace Delivery
