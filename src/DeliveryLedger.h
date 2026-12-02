#pragma once
#include "DeliveryProtocol.h"

namespace Delivery {
// Main-task-only recent record identities. The SD receipt remains authoritative
// for persisted records after their in-memory entries are reused.
template<size_t Capacity> class Ledger {
public:
  static constexpr uint32_t RetainMs = 65000;
  struct Entry {
    RecordId id = {};
    uint64_t ticket = 0;
    uint32_t changed = 0, nextAck = 0;
    uint8_t source[6] = {};
    Status status = Status::None;
    bool used = false, ackNeeded = false, retryOnContact = false;
  };
  Entry entries[Capacity];
  Entry* find(const uint8_t* source, RecordId id) {
    for (auto& entry : entries)
      if (entry.used && sameRecord(entry.id, id) && !std::memcmp(entry.source, source, 6)) return &entry;
    return nullptr;
  }
  bool cachedGpsRejection(const uint8_t* source, RecordId id, uint32_t now) {
    auto* page = gpsPage(source, id);
    return page && uint32_t(now - page->changed) < RetainMs && (page->known & bitFor(id));
  }
  void setGpsRetry(const uint8_t* source, RecordId id, bool needed) {
    auto* page = gpsPage(source, id);
    const uint64_t bit = bitFor(id);
    if (page && (page->known & bit)) {
      if (needed) page->retry |= bit;
      else page->retry &= ~bit;
    }
  }
  void ackQueued(Entry& entry, uint32_t now) {
    entry.ackNeeded = entry.retryOnContact = false;
    if (entry.status != Status::RejectedGps) return;
    auto* page = gpsPage(entry.source, entry.id);
    if (!page || uint32_t(now - page->changed) >= RetainMs) {
      if (!page) {
        for (auto& candidate : gpsPages) {
          if (!candidate.known || uint32_t(now - candidate.changed) >= RetainMs) {
            page = &candidate;
            break;
          }
        }
      }
      if (!page) return; // Keep the original entry until its retention time elapses.
      *page = {};
      std::memcpy(page->source, entry.source, 6);
      page->session = entry.id.session;
      page->group = entry.id.sequence >> 6;
    }
    const uint64_t bit = bitFor(entry.id);
    page->known |= bit;
    page->retry &= ~bit;
    page->changed = now;
    entry.used = false;
  }
  Entry* reserve(const uint8_t* source, RecordId id, uint32_t now) {
    if (Entry* old = find(source, id)) return old;
    Entry* slot = nullptr;
    for (auto& entry : entries) {
      if (!entry.used || (entry.status != Status::Received && uint32_t(now - entry.changed) >= RetainMs)) {
        slot = &entry;
        break;
      }
      // Prefer free/expired slots. If every slot is recent, reclaim the
      // oldest durable result whose ACK no longer needs service.
      if (persisted(entry.status) && !entry.ackNeeded && !entry.retryOnContact &&
          (!slot || uint32_t(now - entry.changed) > uint32_t(now - slot->changed)))
        slot = &entry;
    }
    if (!slot) return nullptr;
    *slot = Entry{};
    std::memcpy(slot->source, source, 6);
    slot->id = id; slot->used = true; slot->status = Status::Received; slot->changed = slot->nextAck = now;
    return slot;
  }
  void completeThrough(uint64_t watermark, uint32_t now) {
    for (auto& entry : entries) {
      if (entry.used && entry.status == Status::Received && entry.ticket && entry.ticket <= watermark) {
        entry.status = Status::Persisted; entry.changed = now; entry.ackNeeded = true;
      }
    }
  }
  Entry* nextPendingAck(uint32_t now) {
    // Advance even if the radio queue refuses the reply. A repeatedly retried
    // early slot must leave other eligible records a turn.
    for (size_t i = 0; i < Capacity; ++i) {
      auto& entry = entries[ackCursor];
      ackCursor = (ackCursor + 1) % Capacity;
      if (entry.used && entry.ackNeeded && int32_t(now - entry.nextAck) >= 0)
        return &entry;
    }
    return nullptr;
  }
  void noteMissedAck(const uint8_t* source, const uint8_t* data, size_t length) {
    Frame ack;
    if (!decode(data, length, ack) || ack.type != Ack) return;
    auto* entry = find(source, ack.id);
    if (!entry) {
      if (ack.status == Status::RejectedGps) setGpsRetry(source, ack.id, true);
      return;
    }
    const bool stored = persisted(ack.status) && persisted(entry->status);
    const bool finalDecision = ack.status == Status::SuppressedObservation ||
      ack.status == Status::RejectedGps || ack.status == Status::RejectedGeofence ||
      ack.status == Status::RejectedInvalid;
    if (stored || (finalDecision && entry->status == ack.status))
      entry->retryOnContact = true;
  }
  Entry* missedReplyFor(const uint8_t* source, uint32_t now) {
    for (size_t i = 0; i < Capacity; ++i) {
      auto& entry = entries[contactCursor];
      contactCursor = (contactCursor + 1) % Capacity;
      if (entry.used && entry.retryOnContact && uint32_t(now - entry.changed) < RetainMs &&
          !std::memcmp(entry.source, source, 6)) return &entry;
    }
    for (auto& page : gpsPages) {
      if (!page.retry || uint32_t(now - page.changed) >= RetainMs || std::memcmp(page.source, source, 6)) continue;
      unsigned offset = 0;
      while (!(page.retry & (uint64_t(1) << offset))) ++offset;
      const RecordId id{page.session, (page.group << 6) | offset};
      auto* entry = reserve(source, id, now);
      if (entry) {
        entry->status = Status::RejectedGps;
        entry->retryOnContact = true;
        page.retry &= ~bitFor(id);
      }
      return entry;
    }
    return nullptr;
  }
private:
  // Each bit preserves one exact GPS decision for a source, boot session and sequence.
  struct GpsPage {
    uint64_t session = 0, known = 0, retry = 0;
    uint32_t group = 0, changed = 0;
    uint8_t source[6]{};
  } gpsPages[20]{};
  static_assert(sizeof(gpsPages) <= 1024, "Bound recent GPS decisions to 1 KiB");
  static uint64_t bitFor(RecordId id) { return uint64_t(1) << (id.sequence & 63); }
  GpsPage* gpsPage(const uint8_t* source, RecordId id) {
    for (auto& page : gpsPages)
      if (page.known && page.session == id.session && page.group == (id.sequence >> 6) &&
          !std::memcmp(page.source, source, 6)) return &page;
    return nullptr;
  }
  size_t ackCursor = 0;
  size_t contactCursor = 0;
};
} // namespace Delivery
