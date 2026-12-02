#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace CoreTx {
// Ten Nodes can each need an assignment and a delivery reply at rendezvous.
constexpr size_t SlotCount = 24;
constexpr size_t MaxWireSize = 250;
constexpr uint32_t MaxDiscoveryRetryMs = 5000;
enum class Kind : uint8_t { Reply, Assignment, RecordAck, DeliveryAck };
struct Frame {
  uint8_t destination[6] = {};
  // The largest control payload is a 36-byte assignment. Legacy replies
  // have a short payload in a full-sized, zero-padded text packet.
  uint8_t data[36] = {};
  uint16_t length = 0;
  uint8_t padding = 0;
  Kind kind = Kind::RecordAck;
  bool encrypted = false;
  bool encryptAfter = false;
  bool retireIfCreated = false;
  bool setPayload(const uint8_t* bytes, size_t size) {
    if (!bytes || !size || size > MaxWireSize) return false;
    const size_t stored = size < sizeof(data) ? size : sizeof(data);
    for (size_t i = stored; i < size; ++i)
      if (bytes[i] != 0) return false;
    std::memcpy(data, bytes, stored);
    length = stored;
    padding = size - stored;
    return true;
  }
  size_t wireSize() const { return length + padding; }
  const uint8_t* wireBytes(uint8_t (&scratch)[MaxWireSize]) const {
    if (!padding) return data;
    std::memcpy(scratch, data, length);
    std::memset(scratch + length, 0, padding);
    return scratch;
  }
};
struct Counts {
  uint32_t queued = 0, coalesced = 0, full = 0, sent = 0;
  uint32_t apiRejected = 0, completed = 0, failed = 0, expired = 0;
  uint32_t exhausted = 0, interrupted = 0;
};

// Main-task owned. The radio callback must marshal completion into main;
// neither a timeout nor queue pressure may retire an in-flight frame.
template<size_t Capacity, void (*onDiscard)(const Frame&) = nullptr> class Queue {
  static_assert(Capacity >= 3, "Reserve two slots for pairing/assignment control");
public:
  static constexpr uint32_t MaxAgeMs = 2000;
  static constexpr uint8_t MaxAttempts = 3;
  bool enqueue(const Frame& frame, uint32_t now) {
    if (!frame.length || frame.length > sizeof(frame.data) || frame.wireSize() > MaxWireSize) return false;
    if (frame.kind == Kind::Assignment) {
      size_t first = inFlight ? 1 : 0;
      for (size_t n = 0; n < depth; ++n)
        if (at(n).frame.kind == Kind::Reply &&
            !std::memcmp(at(n).frame.destination, frame.destination, 6)) first = n + 1;
      // A newly queued pairing reply is an ordering barrier. Do not replace
      // an older assignment ahead of it with an assignment for the new bind.
      for (size_t n = first; n < depth; ++n) {
        auto& slot = slots[(head + n) % Capacity];
        if (slot.frame.kind == Kind::Assignment &&
            !std::memcmp(slot.frame.destination, frame.destination, 6)) {
          if (slot.frame.length != frame.length || slot.frame.padding != frame.padding ||
              std::memcmp(slot.frame.data, frame.data, frame.length)) {
            slot.created = slot.due = now;
            slot.attempts = 0;
          }
          slot.frame = frame;
          ++counts.coalesced;
          return true;
        }
      }
    }
    const bool control = frame.kind == Kind::Reply || frame.kind == Kind::Assignment;
    if (depth >= Capacity || (!control && depth >= Capacity - 2)) {
      ++counts.full;
      return false;
    }
    auto& slot = slots[(head + depth) % Capacity];
    slot = Slot{};
    slot.frame = frame; slot.created = slot.due = now;
    ++depth; ++counts.queued;
    if (depth > highWater) highWater = depth;
    return true;
  }
  const Frame* next(uint32_t now) {
    if (inFlight || memoryStarved(now)) return nullptr;
    // Coalescing can refresh an earlier assignment while later frames age.
    // Reclaim all expired pending slots, without touching callback-owned data.
    for (size_t n = 0; n < depth;) {
      if (uint32_t(now - at(n).created) >= MaxAgeMs) {
        discarded(at(n).frame);
        ++counts.expired; erase(n);
      } else ++n;
    }
    size_t control = depth, data = depth;
    for (size_t n = 0; n < depth; ++n) {
      if (int32_t(now - at(n).due) < 0 || blockedByEarlierControl(n)) continue;
      if (isControl(at(n).frame.kind)) {
        if (control == depth) control = n;
      } else if (data == depth) data = n;
    }
    // Give control prompt service, but leave a turn for ready data after four
    // control completions. Unrelated retry backoffs never stall the whole queue.
    const size_t chosen = control != depth && (controlRun < 4 || data == depth)
      ? control : data;
    if (chosen == depth) return nullptr;
    if (chosen) {
      const Slot selected = at(chosen);
      for (size_t n = chosen; n; --n) at(n) = at(n - 1);
      at(0) = selected;
    }
    return &at(0).frame;
  }
  bool begin(uint32_t now) {
    if (!next(now)) return false;
    inFlight = true; started = now;
    ++slots[head].attempts; ++counts.sent;
    return true;
  }
  // A rejected API call has no callback and is not an accepted radio send.
  void reject(uint32_t now) {
    if (!inFlight) return;
    inFlight = false;
    --slots[head].attempts; --counts.sent; ++counts.apiRejected;
    slots[head].due = now + 25;
  }
  void complete(bool success, uint32_t now) {
    if (!inFlight) return;
    recordTurn();
    inFlight = false; ++counts.completed;
    if (success) { pop(); return; }
    ++counts.failed;
    if (slots[head].attempts >= MaxAttempts) exhaust();
    else slots[head].due = now + 50 * slots[head].attempts;
  }
  // Legal only after driver deinitialization guarantees no further callbacks.
  void transportStopped(uint32_t now) {
    noMemory = false;
    pairingRefused = false;
    if (!inFlight) return;
    recordTurn();
    inFlight = false; ++counts.interrupted;
    if (slots[head].attempts >= MaxAttempts) exhaust();
    else slots[head].due = now;
  }
  const Frame* active() const { return inFlight ? &slots[head].frame : nullptr; }
  void noteSendResult(uint32_t now, bool refusedForMemory) {
    if (refusedForMemory) {
      if (!noMemory || uint32_t(now - lastRefusal) > MaxAgeMs) firstRefusal = now;
      lastRefusal = now;
    }
    noMemory = refusedForMemory;
    // A node still seeking a binding may only ask every five seconds.
    // Successful replies to other peers do not resolve its driver refusals.
    if (pairingRefused && uint32_t(now - lastPairingRefusal) > MaxDiscoveryRetryMs + MaxAgeMs)
      pairingRefused = false;
    const Frame* frame = active();
    if (!frame || frame->kind != Kind::Reply) return;
    if (refusedForMemory && !pairingRefused) {
      std::memcpy(pairingPeer, frame->destination, sizeof(pairingPeer));
      firstPairingRefusal = now;
      pairingRefused = true;
    }
    if (pairingRefused && !std::memcmp(pairingPeer, frame->destination, sizeof(pairingPeer))) {
      pairingRefused = refusedForMemory;
      if (refusedForMemory) lastPairingRefusal = now;
    }
  }
  bool pairingMemoryStarved(uint32_t now) const {
    return pairingRefused && uint32_t(now - lastPairingRefusal) <= MaxAgeMs &&
           uint32_t(lastPairingRefusal - firstPairingRefusal) >= MaxDiscoveryRetryMs;
  }
  bool stalled(uint32_t now) const {
    return inFlight ? uint32_t(now - started) >= MaxAgeMs : memoryStarved(now);
  }
  bool pending() const { return inFlight; }
  size_t size() const { return depth; }
  size_t high() const { return highWater; }
  Counts counts;
private:
  static void discarded(const Frame& frame) {
    if constexpr (onDiscard != nullptr) onDiscard(frame);
  }
  void exhaust() {
    discarded(slots[head].frame);
    ++counts.exhausted;
    pop();
  }
  struct Slot { Frame frame; uint32_t created = 0, due = 0; uint8_t attempts = 0; };
  Slot slots[Capacity];
  size_t head = 0, depth = 0, highWater = 0;
  uint32_t started = 0;
  uint32_t firstRefusal = 0, lastRefusal = 0;
  bool noMemory = false;
  uint8_t pairingPeer[6] = {};
  uint32_t firstPairingRefusal = 0, lastPairingRefusal = 0;
  bool pairingRefused = false;
  bool memoryStarved(uint32_t now) const {
    // A refused call has no completion callback. Only a sustained sequence
    // of driver memory refusals should restart the collection radio.
    return pairingMemoryStarved(now) || (noMemory && uint32_t(now - lastRefusal) <= MaxAgeMs &&
           uint32_t(lastRefusal - firstRefusal) >= 5000);
  }
  bool inFlight = false;
  uint8_t controlRun = 0;
  Slot& at(size_t n) { return slots[(head + n) % Capacity]; }
  static bool isControl(Kind kind) { return kind == Kind::Reply || kind == Kind::Assignment; }
  bool blockedByEarlierControl(size_t n) {
    for (size_t i = 0; i < n; ++i) {
      const auto& earlier = at(i).frame;
      if (std::memcmp(earlier.destination, at(n).frame.destination, 6)) continue;
      // Pairing replies can establish encryption before subsequent traffic.
      // Preserve control order for a Node even while serving other Nodes.
      if (earlier.kind == Kind::Reply ||
          (isControl(earlier.kind) && isControl(at(n).frame.kind))) return true;
    }
    return false;
  }
  void recordTurn() {
    if (!isControl(slots[head].frame.kind)) controlRun = 0;
    else if (controlRun < 4) ++controlRun;
  }
  void erase(size_t n) {
    for (size_t i = n; i + 1 < depth; ++i) at(i) = at(i + 1);
    --depth;
  }
  void pop() { head = (head + 1) % Capacity; --depth; }
};
static_assert(sizeof(Queue<SlotCount>) + MaxWireSize <= 2400, "Bound Core TX queue and wire scratch RAM");
}
