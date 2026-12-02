#pragma once
#include "DeliveryProtocol.h"
#if defined(C5_BENCH_MODE) && defined(ARDUINO)
#include "RuntimeTiming.h"
#endif
#include <cerrno>
#include <cstdio>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Delivery {
// On-card encoding, independent of the compiler's RecordId padding.
struct ReceiptKey {
  uint8_t bytes[18]{};
  ReceiptKey() = default;
  ReceiptKey(const uint8_t* source, RecordId id) {
    std::memcpy(bytes, source, 6);
    put(bytes + 6, id.session, 8);
    put(bytes + 14, id.sequence, 4);
  }
  bool sameBucket(const ReceiptKey& other) const {
    return !std::memcmp(bytes, other.bytes, 14) && !std::memcmp(bytes + 15, other.bytes + 15, 3);
  }
};
static_assert(sizeof(ReceiptKey) == 18, "Receipt key format");

inline bool syncFile(FILE* file) {
  if (std::fflush(file)) return false;
#ifdef _WIN32
  return _commit(_fileno(file)) == 0;
#else
  return ::fsync(::fileno(file)) == 0;
#endif
}

enum class Receipt { Missing, Present, StorageError };

// Each entry describes one fully checked on-card bucket. Only use the cache
// to rule out a receipt. Confirmations still require persistent evidence.
class ReceiptCache {
public:
  static constexpr unsigned Slots = 12;
  struct Bucket {
    ReceiptKey key;
    uint8_t possible[32]{};
    FILE* writer = nullptr;
    bool closeWriter() {
      if (!writer) return true;
      FILE* stream = writer;
      writer = nullptr;
      if (std::fclose(stream) == 0) return true;
      std::memset(possible, 0xff, sizeof(possible));
      return false;
    }
  };
  explicit ReceiptCache(bool reuse = false) : reuseWriters(reuse) {}
  ReceiptCache(const ReceiptCache&) = delete;
  ReceiptCache& operator=(const ReceiptCache&) = delete;
  ~ReceiptCache() { closeWriters(); }
  const bool reuseWriters;
  bool closeWriters() {
    bool ok = true;
    for (auto& bucket : buckets) if (!bucket.closeWriter()) ok = false;
    return ok;
  }
  Bucket* get(const char* mount, const ReceiptKey& key) {
    if (std::strcmp(mountedAt, mount)) {
      if (std::strlen(mount) >= sizeof(mountedAt) || !closeWriters()) return nullptr;
      for (auto& bucket : buckets) bucket = Bucket{};
      std::strcpy(mountedAt, mount);
      next = 0;
    }
    for (auto& bucket : buckets)
      if (bucket.key.sameBucket(key))
        return &bucket;
    auto& bucket = buckets[next];
    std::memset(bucket.possible, 0xff, sizeof(bucket.possible));
    if (!bucket.closeWriter()) return nullptr;
    next = (next + 1) % Slots;
    bucket.key = key;
    return &bucket;
  }
private:
  char mountedAt[80]{};
  Bucket buckets[Slots];
  unsigned next = 0;
};

// The path binds source, sender boot session and the upper 24 sequence bits.
// One bucket contains at most 256 four-byte entries. A warm or cold lookup
// costs at most 1 KiB regardless of how long the Core or sender has run.
inline Receipt receiptBucket(const char* mount, const ReceiptKey* keys, size_t keyCount,
                             bool mark, ReceiptCache* cache = nullptr) {
  if (!mount || !*mount || !keys || !keyCount || (!mark && keyCount != 1)) return Receipt::StorageError;
  const ReceiptKey& key = keys[0];
  char directory[80], path[128];
  int n = std::snprintf(directory, sizeof(directory), "%s/c5-receipts", mount);
  if (n < 0 || size_t(n) >= sizeof(directory)) return Receipt::StorageError;
  const uint8_t* b = key.bytes;
  const auto session = static_cast<unsigned long long>(get(b + 6, 8));
  const uint32_t sequence = uint32_t(get(b + 14, 4));
  if (!session || !sequence) return Receipt::StorageError;
  const uint8_t low = uint8_t(sequence);
  uint8_t seen[32]{};
  auto* bucket = cache ? cache->get(mount, key) : nullptr;
  if (cache && !bucket) return Receipt::StorageError;
  uint8_t* possible = bucket ? bucket->possible : nullptr;
  if (possible) {
    // Retries arrive out of sequence. A checked bucket proves every absent
    // number, including gaps below the highest entry. Recheck positives on SD.
    if (!mark && !(possible[low / 8] & (1U << (low % 8)))) return Receipt::Missing;
    std::memset(possible, 0xff, sizeof(seen)); // Invalidate on failure or a torn tail.
    // A positive lookup still reopens and verifies the physical file.
    if (!mark && !bucket->closeWriter()) return Receipt::StorageError;
  }
  n = std::snprintf(path, sizeof(path), "%s/%02x%02x%02x%02x%02x%02x-%016llx-%06lx.idx",
                    directory, b[0], b[1], b[2], b[3], b[4], b[5], session,
                    static_cast<unsigned long>(sequence >> 8));
  if (n < 0 || size_t(n) >= sizeof(path)) return Receipt::StorageError;
#if defined(C5_BENCH_MODE) && defined(ARDUINO)
  RuntimeTiming::Scope io(RuntimeTiming::ReceiptOpen, mark);
#endif
  FILE* f = bucket ? bucket->writer : nullptr;
  if (!f) f = std::fopen(path, mark ? "a+b" : "rb");
  if (!f && errno == ENOENT && mark) {
#ifdef _WIN32
    const int made = _mkdir(directory);
#else
    const int made = ::mkdir(directory, 0777);
#endif
    if (made == 0 || errno == EEXIST) f = std::fopen(path, "a+b");
    if (!f) return Receipt::StorageError;
  }
  if (!f) {
    if (mark || errno != ENOENT) return Receipt::StorageError;
    if (possible) std::memset(possible, 0, sizeof(seen));
    return Receipt::Missing;
  }
  const uint8_t entry[] = {0xC5, low, uint8_t(~low), 0x5C};
#if defined(C5_BENCH_MODE) && defined(ARDUINO)
  io.nextStage(RuntimeTiming::ReceiptRead);
#endif
  bool ok = std::fseek(f, 0, SEEK_SET) == 0;
  bool found = false;
  unsigned count = 0;
  uint8_t part[sizeof(entry)];
  size_t size = 0;
  while (ok && (size = std::fread(part, 1, sizeof(part), f)) == sizeof(part)) {
    ok = ++count <= 256 && part[0] == entry[0] && part[3] == entry[3] &&
         part[1] == uint8_t(~part[2]) && !(seen[part[1] / 8] & (1U << (part[1] % 8)));
    seen[part[1] / 8] |= uint8_t(1U << (part[1] % 8));
    if (part[1] == low) found = true;
  }
  ok = ok && !std::ferror(f);
#if defined(C5_BENCH_MODE) && defined(ARDUINO)
  io.nextStage(RuntimeTiming::ReceiptAppend);
#endif
  if (ok && mark) {
    bool appending = false;
    // Preserve WAL order within this file so replay can finish a torn tail.
    for (size_t i = 0; ok && i < keyCount; ++i) {
      if (!key.sameBucket(keys[i])) continue;
      const uint8_t number = keys[i].bytes[14];
      if (seen[number / 8] & (1U << (number % 8))) continue;
      const uint8_t record[] = {0xC5, number, uint8_t(~number), 0x5C};
      ok = get(keys[i].bytes + 14, 4) != 0 && count < 256 &&
           !std::memcmp(part, record, size) && (appending || !std::fseek(f, 0, SEEK_END)) &&
           std::fwrite(record + size, 1, sizeof(record) - size, f) == sizeof(record) - size;
      if (ok) {
        appending = true;
        size = 0;
        ++count;
        seen[number / 8] |= uint8_t(1U << (number % 8));
      }
    }
    found = ok;
  } else if (size && !found) {
    ok = false;
  }
#if defined(C5_BENCH_MODE) && defined(ARDUINO)
  io.nextStage(RuntimeTiming::ReceiptSync);
#endif
  if (mark && ok) ok = syncFile(f);
#if defined(C5_BENCH_MODE) && defined(ARDUINO)
  io.nextStage(RuntimeTiming::ReceiptClose);
#endif
  if (mark && ok && bucket && cache->reuseWriters) {
    bucket->writer = f; // Each batch has already passed fflush and fsync.
  } else {
    if (bucket) bucket->writer = nullptr;
    if (std::fclose(f)) ok = false;
  }
  if (!ok) return Receipt::StorageError;
  if (possible && !size) std::memcpy(possible, seen, sizeof(seen));
  return found ? Receipt::Present : Receipt::Missing;
}

inline Receipt receipt(const char* mount, const ReceiptKey& key, bool mark, ReceiptCache* cache = nullptr) {
  return receiptBucket(mount, &key, 1, mark, cache);
}
} // namespace Delivery
