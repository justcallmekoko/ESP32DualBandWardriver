#include "../src/DeliveryJournal.h"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using namespace Delivery;

static void write(const fs::path& p, const std::string& s) {
  std::ofstream f(p, std::ios::binary);
  f.write(s.data(), s.size());
  f.close();
  assert(f);
}
static std::string read(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  assert(f);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int main() {
  const std::string root = "c5-journal-test-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  assert(fs::create_directory(root));
  const fs::path log = fs::path(root)/"wardrive_10.log", wal = fs::path(root)/"c5-delivery.wal";
  const uint8_t a[] = {1,2,3,4,5,6}, b[] = {6,5,4,3,2,1};
  const ReceiptKey keys[] = {{a, {51, 256}}, {a, {51, 257}}, {b, {51, 256}}};
  const ReceiptKey otherSession(a, {52, 256}), otherPage(a, {51, 512});
  {
    ReceiptCache cache(true);
    assert(receipt(root.c_str(), keys[0], true, &cache) == Receipt::Present);
    FILE* writer = cache.get(root.c_str(), keys[0])->writer;
    assert(writer);
    assert(receipt(root.c_str(), keys[1], true, &cache) == Receipt::Present);
    assert(cache.get(root.c_str(), keys[1])->writer == writer);
    assert(receipt(root.c_str(), keys[1], false, &cache) == Receipt::Present);
    assert(!cache.get(root.c_str(), keys[1])->writer);
    assert(receipt(root.c_str(), keys[2], true, &cache) == Receipt::Present);
    const auto otherMount = (fs::path(root) / "second").string();
    assert(fs::create_directory(otherMount));
    assert(receipt(otherMount.c_str(), keys[2], false, &cache) == Receipt::Missing);
    assert(receipt(otherMount.c_str(), keys[2], true, &cache) == Receipt::Present);
    for (unsigned page = 1; page <= ReceiptCache::Slots; ++page)
      assert(receipt(otherMount.c_str(), ReceiptKey(b, {57, page*256}), true, &cache) == Receipt::Present);
    assert(!cache.get(otherMount.c_str(), keys[2])->writer);
    assert(cache.closeWriters());
    assert(receipt(otherMount.c_str(), keys[2], false) == Receipt::Present);
    assert(receipt(root.c_str(), keys[1], false) == Receipt::Present);
    fs::remove_all(otherMount);
    fs::remove_all(fs::path(root)/"c5-receipts");
  }
  const std::string prefix = "header\n", first = "one\n", second = "two\nthree\n", batch = first+second;
  const uint8_t* chunks[] = {reinterpret_cast<const uint8_t*>(first.data()),
                             reinterpret_cast<const uint8_t*>(second.data())};
  const size_t sizes[] = {first.size(), second.size()};
  auto stage = [&] {
    return Journal::stage(root.c_str(), "/wardrive_10.log", prefix.size(), keys, 3, chunks, sizes);
  };
  assert(Journal::recover(root.c_str()));
  assert(receipt(root.c_str(), keys[0], false) == Receipt::Missing);
  // Reset between any two cooperative index updates. Startup must replay the
  // original CSV and every key before opening the next log.
  for (unsigned indexed = 0; indexed <= 3; ++indexed) {
    fs::remove_all(fs::path(root)/"c5-receipts");
    write(log, prefix);
    assert(stage() && Journal::recover(root.c_str(), Journal::Replay::CsvOnly));
    assert(read(log) == prefix+batch && fs::exists(wal));
    for (unsigned i = 0; i < indexed; ++i)
      assert(receipt(root.c_str(), keys[i], true) == Receipt::Present);
    assert(!stage() && Journal::recover(root.c_str()));
    assert(read(log) == prefix+batch && !fs::exists(wal));
    for (const auto& key : keys) assert(receipt(root.c_str(),key,false) == Receipt::Present);
  }
  for (size_t cut = 0; cut <= batch.size(); ++cut) {
    fs::remove_all(fs::path(root)/"c5-receipts");
    write(log, prefix + batch.substr(0, cut));
    assert(stage() && !stage());
    const std::string published = read(wal);
    assert(Journal::recover(root.c_str(), Journal::Replay::Required));
    assert(read(log) == prefix+batch && !fs::exists(wal));
    for (const auto& key : keys) assert(receipt(root.c_str(), key, false) == Receipt::Present);
    assert(receipt(root.c_str(), otherSession, false) == Receipt::Missing);
    assert(receipt(root.c_str(), otherPage, false) == Receipt::Missing);
    // Reset between syncing all receipts and removing the outstanding journal.
    write(wal, published);
    assert(Journal::recover(root.c_str(), Journal::Replay::Required) && read(log) == prefix+batch);
  }
  const fs::path bucket = fs::path(root)/"c5-receipts"/"010203040506-0000000000000033-000001.idx";
  const auto entries = read(bucket);
  assert(entries.size() == 8);
  // Interleaved keys from other buckets stay untouched. A replay completes
  // any torn final entry in WAL order, without duplicating earlier writes.
  const ReceiptKey mixed[] = {keys[0], otherPage, otherSession, keys[1], keys[0]};
  for (size_t cut = 0; cut <= entries.size(); ++cut) {
    write(bucket, entries.substr(0, cut));
    assert(receiptBucket(root.c_str(), mixed, 5, true) == Receipt::Present);
    assert(read(bucket) == entries);
    assert(receipt(root.c_str(), otherPage, false) == Receipt::Missing);
    assert(receipt(root.c_str(), otherSession, false) == Receipt::Missing);
  }
  write(bucket, entries.substr(0, 4) + "X");
  assert(receiptBucket(root.c_str(), mixed, 5, true) == Receipt::StorageError);
  assert(read(bucket) == entries.substr(0, 4) + "X");
  write(bucket, entries);
  {
    ReceiptCache cache;
    const ReceiptKey next(a,{51,258}), following(a,{51,259});
    assert(receipt(root.c_str(), next, false, &cache) == Receipt::Missing);
    assert(receipt(root.c_str(), keys[0], false, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), otherPage, false, &cache) == Receipt::Missing);
    assert(receipt(root.c_str(), otherSession, false, &cache) == Receipt::Missing);
    assert(receipt(root.c_str(), keys[2], false, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), next, true, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), next, false, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), following, false, &cache) == Receipt::Missing);
    // Filling a gap after a higher sequence was indexed must update its cached absence.
    const ReceiptKey ahead(a,{51,319});
    assert(receipt(root.c_str(), ahead, true, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), following, false, &cache) == Receipt::Missing);
    assert(receipt(root.c_str(), following, true, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), following, false, &cache) == Receipt::Present);
    write(bucket, entries + "X");
    assert(receipt(root.c_str(), following, true, &cache) == Receipt::StorageError);
    assert(receipt(root.c_str(), following, false, &cache) == Receipt::StorageError);
    // A valid earlier receipt beside a torn tail cannot establish missing identities.
    assert(receipt(root.c_str(), keys[0], false, &cache) == Receipt::Present);
    assert(receipt(root.c_str(), following, false, &cache) == Receipt::StorageError);
    write(bucket, entries);
    // Force eviction and reload a bucket first seen as empty.
    for (unsigned i = 1; i <= 16; ++i)
      assert(receipt(root.c_str(), ReceiptKey(a,{52,256*i}), false, &cache) == Receipt::Missing);
    assert(receipt(root.c_str(), keys[1], false, &cache) == Receipt::Present);
  }
  for (size_t cut = 0; cut < entries.size(); ++cut) {
    write(bucket, entries.substr(0,cut));
    assert(stage() && Journal::recover(root.c_str(), Journal::Replay::Required));
    assert(read(bucket) == entries && read(log) == prefix+batch);
  }
  for (const auto& conflict : {prefix+"xyz", prefix+batch+"other", std::string("bad")}) {
    write(log, conflict);
    assert(stage() && !Journal::recover(root.c_str(), Journal::Replay::Required));
    assert(read(log) == conflict && fs::exists(wal));
    fs::remove(wal);
  }
  write(log, prefix);
  assert(stage());
  const std::string published = read(wal);
  for (size_t cut = 0; cut < published.size(); ++cut) {
    write(wal, published.substr(0,cut));
    assert(!Journal::recover(root.c_str(), Journal::Replay::Required) && read(log) == prefix);
  }
  std::string corrupt = published;
  corrupt[corrupt.size()-5] ^= 1;
  write(wal, corrupt);
  assert(!Journal::recover(root.c_str(), Journal::Replay::Required) && read(log) == prefix);
  fs::remove(wal);
  // Torn or duplicate receipt metadata cannot become a successful lookup.
  write(bucket, entries + entries.substr(0,4));
  assert(receipt(root.c_str(), keys[0], false) == Receipt::StorageError);
  write(bucket, entries.substr(0,4) + "X");
  assert(receipt(root.c_str(), keys[1], true) == Receipt::StorageError);
  assert(read(bucket) == entries.substr(0,4) + "X");
  write(bucket, entries);
  // Cross both buffer and check-block boundaries, up to the actual SD batch limit.
  const std::string bigA(2048, 'a'), bigB(2048, 'b');
  const uint8_t* big[] = {reinterpret_cast<const uint8_t*>(bigA.data()),
                          reinterpret_cast<const uint8_t*>(bigB.data())};
  const size_t both[] = {bigA.size(), bigB.size()};
  write(log, prefix+bigA+bigB.substr(0,129));
  assert(Journal::stage(root.c_str(), "/wardrive_10.log", prefix.size(), keys, 3, big, both));
  assert(Journal::recover(root.c_str(), Journal::Replay::Required) && read(log) == prefix+bigA+bigB);
  fs::remove_all(root);
}
