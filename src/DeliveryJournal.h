#pragma once
#include "DeliveryReceipts.h"
#include "LogFileIndex.h"
#include <climits>

namespace Delivery {
namespace Journal {
constexpr unsigned MaxKeys = 128;
constexpr size_t MaxBytes = 4096;
struct Header {
  char magic[4], log[64];
  uint8_t offset[4], length[2], keys, reserved;
};
static_assert(sizeof(Header) == 76, "Journal format");

inline uint32_t crc(uint32_t value, const void* data, size_t n) {
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  while (n--) {
    value ^= *bytes++;
    for (unsigned i = 0; i < 8; ++i)
      value = (value >> 1) ^ ((value & 1) ? 0xedb88320U : 0U);
  }
  return value;
}
inline bool path(char (&out)[128], const char* mount, const char* suffix) {
  if (!mount || !*mount) return false;
  const int n = std::snprintf(out, sizeof(out), "%s%s", mount, suffix);
  return n > 0 && size_t(n) < sizeof(out);
}

// Only publish a complete, synced transaction. No CSV or receipts are changed
// before publication. There is one main-task writer per mounted card.
inline bool stage(const char* mount, const char* log, uint64_t offset,
                  const ReceiptKey* keys, unsigned count,
                  const uint8_t* const chunks[2], const size_t lengths[2]) {
  char temp[128], active[128];
  Header h{};
  if (!validRootLogName(log) || std::strlen(log) >= sizeof(h.log) ||
      !count || count > MaxKeys || lengths[0] > MaxBytes || lengths[1] > MaxBytes - lengths[0] ||
      !path(temp, mount, "/c5-delivery.tmp") || !path(active, mount, "/c5-delivery.wal")) return false;
  const size_t total = lengths[0] + lengths[1];
  if (!total || offset > uint64_t(INT32_MAX) - total) return false;
  FILE* existing = std::fopen(active, "rb");
  if (existing) { std::fclose(existing); return false; }
  if (errno != ENOENT) return false;
  std::memcpy(h.magic, "C5J1", 4);
  std::strcpy(h.log, log);
  put(h.offset, offset, 4); put(h.length, total, 2); h.keys = uint8_t(count);
  FILE* f = std::fopen(temp, "wb");
  if (!f) return false;
  uint32_t sum = UINT32_MAX;
  auto write = [&](const void* bytes, size_t n) {
    sum = crc(sum, bytes, n);
    return !n || std::fwrite(bytes, 1, n, f) == n;
  };
  bool ok = write(&h, sizeof(h)) && write(keys, sizeof(*keys) * count) &&
            write(chunks[0], lengths[0]) && write(chunks[1], lengths[1]);
  uint8_t tail[4]; put(tail, ~sum, 4);
  ok = ok && std::fwrite(tail, 1, sizeof(tail), f) == sizeof(tail) && syncFile(f);
  if (std::fclose(f)) ok = false;
  return ok && !std::rename(temp, active);
}

inline bool validate(FILE* wal, Header& h) {
  if (std::fread(&h, 1, sizeof(h), wal) != sizeof(h) || std::memcmp(h.magic, "C5J1", 4) ||
      h.log[sizeof(h.log)-1] || !validRootLogName(h.log) || !h.keys || h.keys > MaxKeys || h.reserved) return false;
  const unsigned length = unsigned(get(h.length, 2));
  if (!length || length > MaxBytes || get(h.offset, 4) + length > INT32_MAX) return false;
  uint32_t sum = crc(UINT32_MAX, &h, sizeof(h));
  size_t remaining = size_t(h.keys) * sizeof(ReceiptKey) + length;
  uint8_t scratch[256];
  while (remaining) {
    const size_t n = remaining < sizeof(scratch) ? remaining : sizeof(scratch);
    if (std::fread(scratch, 1, n, wal) != n) return false;
    sum = crc(sum, scratch, n);
    remaining -= n;
  }
  uint8_t tail[4];
  return std::fread(tail, 1, 4, wal) == 4 && get(tail, 4) == uint32_t(~sum) &&
         std::fgetc(wal) == EOF && !std::ferror(wal);
}

inline bool restoreLog(const char* mount, FILE* wal, const Header& h) {
  char target[128];
  if (!path(target, mount, h.log)) return false;
  FILE* log = std::fopen(target, "r+b");
  if (!log) return false;
  const long offset = long(get(h.offset, 4)), length = long(get(h.length, 2));
  const long end = std::fseek(log, 0, SEEK_END) ? -1 : std::ftell(log);
  bool ok = end >= offset && end <= offset + length && !std::fseek(log, offset, SEEK_SET) &&
            !std::fseek(wal, long(sizeof(Header) + h.keys * sizeof(ReceiptKey)), SEEK_SET);
  uint8_t wanted[256], actual[256];
  long at = offset;
  while (ok && at < end) {
    const size_t n = size_t(end-at) < sizeof(actual) ? size_t(end-at) : sizeof(actual);
    ok = std::fread(actual, 1, n, log) == n && std::fread(wanted, 1, n, wal) == n &&
         !std::memcmp(actual, wanted, n);
    at += long(n);
  }
  ok = ok && !std::fseek(log, end, SEEK_SET);
  while (ok && at < offset + length) {
    const size_t left = size_t(offset + length - at);
    const size_t n = left < sizeof(wanted) ? left : sizeof(wanted);
    ok = std::fread(wanted, 1, n, wal) == n && std::fwrite(wanted, 1, n, log) == n;
    at += long(n);
  }
  ok = ok && syncFile(log);
  if (std::fclose(log)) ok = false;
  return ok;
}

// A replay can run after any interrupted phase, including a previous replay.
// The outstanding journal remains until the CSV and every identity are synced.
enum class Replay { IfPresent, Required, CsvOnly };
inline bool recover(const char* mount, Replay mode = Replay::IfPresent) {
  char active[128];
  if (!path(active, mount, "/c5-delivery.wal")) return false;
  FILE* wal = std::fopen(active, "rb");
  if (!wal) return mode == Replay::IfPresent && errno == ENOENT;
  Header h{};
  bool ok = validate(wal, h) && restoreLog(mount, wal, h);
  if (ok && mode != Replay::CsvOnly) {
    ok = !std::fseek(wal, long(sizeof(Header)), SEEK_SET);
    for (unsigned i = 0; ok && i < h.keys; ++i) {
      ReceiptKey key;
      ok = std::fread(&key, 1, sizeof(key), wal) == sizeof(key) &&
           receipt(mount, key, true) == Receipt::Present;
    }
  }
  if (std::fclose(wal)) ok = false;
  return ok && (mode == Replay::CsvOnly || !std::remove(active));
}
} // namespace Journal
} // namespace Delivery
