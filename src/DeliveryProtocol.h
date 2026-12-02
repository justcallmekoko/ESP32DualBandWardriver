#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Application protocol version, independent of ESP-NOW's radio frame version.
// Types 1..6 remain the legacy protocol (including Pager receipt ACKs).
namespace Delivery {
constexpr uint8_t Version = 2;
constexpr uint8_t Observation = 16;
constexpr uint8_t Ack = 17;
constexpr size_t HeaderSize = 22;
constexpr size_t MaxPayload = 200;
constexpr size_t MaxFrame = HeaderSize + MaxPayload;
static_assert(MaxFrame <= 250, "Keep frames compatible with ESP-NOW v1 MTU");

enum class Status : uint8_t {
  None = 0, Received = 1, Persisted = 2, DuplicatePersisted = 3,
  RejectedGps = 4, RejectedGeofence = 5, RejectedFull = 6,
  RejectedInvalid = 7, RejectedStorage = 8, SuppressedObservation = 9
};

struct RecordId {
  uint64_t session;
  uint32_t sequence;
};
inline bool sameRecord(RecordId a, RecordId b) {
  return a.session == b.session && a.sequence == b.sequence;
}
inline bool persisted(Status s) {
  return s == Status::Persisted || s == Status::DuplicatePersisted;
}
inline bool validStatus(uint8_t s) {
  return s >= uint8_t(Status::Received) && s <= uint8_t(Status::SuppressedObservation);
}
struct Frame {
  uint8_t type = 0;
  Status status = Status::None;
  RecordId id = {};
  uint16_t length = 0;
  uint8_t payload[MaxPayload] = {};
};

// Explicit little-endian encoding avoids packed-struct alignment/ABI assumptions.
inline void put(uint8_t* dst, uint64_t value, size_t bytes) {
  for (size_t i = 0; i < bytes; ++i) dst[i] = uint8_t(value >> (8 * i));
}
inline uint64_t get(const uint8_t* src, size_t bytes) {
  uint64_t value = 0;
  for (size_t i = 0; i < bytes; ++i) value |= uint64_t(src[i]) << (8 * i);
  return value;
}
inline bool valid(const Frame& frame) {
  if (!frame.id.session || !frame.id.sequence || frame.length > MaxPayload) return false;
  if (frame.type == Observation)
    return frame.status == Status::None && frame.length > 0;
  return frame.type == Ack && validStatus(uint8_t(frame.status)) && frame.length == 0;
}
inline size_t encode(const Frame& frame, uint8_t* out, size_t capacity) {
  if (!out || !valid(frame) || capacity < HeaderSize + frame.length) return 0;
  std::memcpy(out, "ENOW", 4);
  out[4] = frame.type;
  out[5] = Version;
  out[6] = uint8_t(frame.status);
  out[7] = 0; // Reserved; reject unsupported flags rather than silently ignoring them.
  put(out + 8, frame.id.session, 8);
  put(out + 16, frame.id.sequence, 4);
  put(out + 20, frame.length, 2);
  std::memcpy(out + HeaderSize, frame.payload, frame.length);
  return HeaderSize + frame.length;
}
inline bool decode(const uint8_t* data, size_t size, Frame& out) {
  out = Frame{};
  if (!data || size < HeaderSize || size > MaxFrame ||
      std::memcmp(data, "ENOW", 4) || data[5] != Version || data[7] != 0) return false;
  Frame candidate;
  candidate.type = data[4];
  candidate.status = Status(data[6]);
  candidate.id = {get(data + 8, 8), uint32_t(get(data + 16, 4))};
  candidate.length = uint16_t(get(data + 20, 2));
  if (!valid(candidate) || size != HeaderSize + candidate.length) return false;
  std::memcpy(candidate.payload, data + HeaderSize, candidate.length);
  out = candidate;
  return true;
}
} // namespace Delivery
