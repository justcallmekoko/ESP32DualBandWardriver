#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

enum class ObservationKind : uint8_t { Wifi, Ble };
enum class HistorySource : uint8_t { Observation, LegacySend };

template<size_t Capacity> class ObservationHistory {
  static_assert(Capacity > 0, "Nonempty history for each radio");
  struct Entry {
    uint8_t mac[6] = {};
    bool used = false;
    HistorySource source = HistorySource::Observation;
    uint32_t when = 0, retain = 0, generation = 0;

    bool matches(const uint8_t* address) const {
      return used && !std::memcmp(mac, address, sizeof(mac));
    }
    bool active(uint32_t now) const { return used && uint32_t(now - when) < retain; }
  };
  struct Bank {
    Entry entries[Capacity];
    size_t cursor = 0;
  };
  Bank banks[2];
  static size_t index(ObservationKind kind) { return kind == ObservationKind::Ble ? 1 : 0; }
public:
  static constexpr uint32_t RetainMs = 120000;
  bool seen(const uint8_t* mac, ObservationKind kind, uint32_t now) const {
    for (const auto& entry : banks[index(kind)].entries)
      if (entry.matches(mac)) return entry.active(now);
    return false;
  }
  void remember(const uint8_t* mac, ObservationKind kind, uint32_t now, uint32_t generation = 0,
                HistorySource source = HistorySource::Observation) {
    auto& bank = banks[index(kind)];
    Entry* chosen = nullptr;
    for (auto& entry : bank.entries) {
      if (entry.matches(mac)) { chosen = &entry; break; }
      if (!chosen && !entry.active(now)) chosen = &entry;
    }
    if (!chosen) {
      chosen = &bank.entries[bank.cursor];
      bank.cursor = (bank.cursor + 1) % Capacity;
    }
    std::memcpy(chosen->mac, mac, sizeof(chosen->mac));
    chosen->when = now;
    chosen->retain = RetainMs;
    chosen->generation = generation;
    chosen->source = source;
    chosen->used = true;
  }
  // Legacy TX counters and v2 sequence numbers can have the same numeric value.
  bool reopen(uint32_t generation, uint32_t now, uint32_t cooldown = 0,
              HistorySource source = HistorySource::Observation) {
    if (!generation) return false;
    for (auto& bank : banks) for (auto& entry : bank.entries) {
      if (!entry.used || entry.generation != generation || entry.source != source) continue;
      entry.when = now;
      entry.retain = cooldown;
      entry.used = cooldown != 0;
      return true;
    }
    return false;
  }
  void clearLegacy() {
    for (auto& bank : banks) for (auto& entry : bank.entries)
      if (entry.source == HistorySource::LegacySend) entry.used = false;
  }
  void erase(const uint8_t* mac, ObservationKind kind) {
    for (auto& entry : banks[index(kind)].entries)
      if (entry.matches(mac)) entry.used = false;
  }
  void clear() {
    for (auto& bank : banks) {
      for (auto& entry : bank.entries) entry.used = false;
      bank.cursor = 0;
    }
  }
#ifdef C5_BENCH_MODE
  bool sample(uint8_t* mac, ObservationKind kind, uint32_t now) const {
    for (const auto& entry : banks[index(kind)].entries) if (entry.active(now)) {
      std::memcpy(mac, entry.mac, sizeof(entry.mac));
      return true;
    }
    return false;
  }
#endif
};
// A fixed budget across both radios. No per-observation allocation.
static_assert(sizeof(ObservationHistory<240>) <= 9700, "Bound both observation histories");
