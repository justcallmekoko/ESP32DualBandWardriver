"""Exercise Buffer::saveFs against a temporary file with injected sink failures."""
import argparse
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--out', required=True, type=Path)
parser.add_argument('--compiler', default='g++')
parser.add_argument('--compiler-arg', action='append', default=[])
args = parser.parse_args()
source = (root / 'src/Buffer.cpp').read_text()
body = source[source.index('size_t Buffer::saveFs()'):source.index('bool Buffer::saveSerial')]
body = body.replace('std::fflush(writeStream)', 'checkedFlush(writeStream)')
body = body.replace('::fsync(::fileno(writeStream))', 'checkedSync(writeStream)')
body = body.replace('std::fclose(writeStream)', 'checkedClose(writeStream)')
service = source[source.index('bool Buffer::flushPending()'):source.index('void Buffer::save()')]
reliable = source[source.index('size_t Buffer::saveReliable()'):source.index('void Buffer::write(int32_t')]
tracked = source[source.index('bool Buffer::appendTracked('):source.index('bool Buffer::appendReliable(')]

harness = r'''
#include "BenchDiagnostics.h"
#include "DeliveryJournal.h"
#include <cassert>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
struct String : std::string {
  using std::string::string;
  String(const std::string& s) : std::string(s) {}
  bool isEmpty() const { return empty(); }
};
struct Storage {
  const char* directory;
  const char* mountpoint() const { return directory; }
};
constexpr int WARN_MSG = 0;
struct Logger { static void log(int, const String&) {} };
static uint32_t counts[Bench::Count];
void Bench::add(Counter c, uint32_t n) { counts[c] += n; }
static bool flushError, syncError, closeError;
constexpr unsigned BUF_SIZE = 2048;
static uint32_t clockMs;
static uint32_t millis() { return clockMs; }
static int checkedFlush(FILE* f) { return std::fflush(f) || flushError; }
static int checkedSync(FILE*) { return syncError; }
static int checkedClose(FILE* f) { return std::fclose(f) || closeError; }
struct Buffer {
  Storage* fs;
  explicit Buffer(Storage* storage) : fs(storage) {}
  String fileName = "/sample.log";
  uint64_t durableFileOffset = 0, persistedBytes = 0;
  FILE* writeStream = nullptr;
  bool useA = true;
  uint8_t bufA[2] = {'A','B'}, bufB[1] = {};
  size_t bufSizeA = 2, bufSizeB = 0;
  unsigned receiptCount = 0, saves = 0;
  std::unique_ptr<Delivery::ReceiptKey[]> receiptKeys, indexingKeys;
  std::unique_ptr<Delivery::ReceiptCache> receiptCache{new Delivery::ReceiptCache};
  unsigned indexingCount = 0, indexCursor = 0;
  bool batchFrozen = false, journalPublished = false;
  bool reliableLog = true, writing = true;
  uint32_t firstReceiptMs = 0;
  bool reliableIoDue() const;
  void service();
  bool flushPending();
  void save() { ++saves; }
  size_t saveReliable();
  bool indexReceipts(bool drain);
  bool appendTracked(String log, uint64_t& ticket);
  Delivery::Receipt lookupReceipt(const Delivery::ReceiptKey& key) const;
  bool append(String log) {
    if (bufSizeA || log.size() != 1) return false;
    bufA[bufSizeA++] = log[0];
    return true;
  }
  size_t saveFs();
  size_t writeFsBytes(const uint8_t* p, size_t n) { return std::fwrite(p,1,n,writeStream); }
};
'''
checks = r'''
int main(int argc, char** argv) {
  assert(argc == 2);
  Storage storage{argv[1]};
  Buffer batch{&storage};
  batch.receiptCount = 1;
  batch.firstReceiptMs = UINT32_MAX - 99;
  clockMs = batch.firstReceiptMs;
  batch.service();
  clockMs = batch.firstReceiptMs + 249;
  batch.service();
  assert(batch.saves == 0);
  ++clockMs;
  batch.service();
  assert(batch.saves == 1);
  batch.firstReceiptMs = clockMs;
  assert(!batch.flushPending() && batch.saves == 2);
  batch.bufSizeA = BUF_SIZE;
  batch.service();
  batch.bufSizeA = 2;
  batch.batchFrozen = true;
  batch.service();
  batch.batchFrozen = false;
  batch.receiptCount = 0;
  batch.service();
  assert(batch.saves == 5);
  Buffer burst{&storage};
  burst.bufSizeA = 2;
  burst.firstReceiptMs = UINT32_MAX - 99;
  burst.receiptCount = 2;
  clockMs = burst.firstReceiptMs + 250;
  burst.service();
  clockMs = burst.firstReceiptMs + 999;
  burst.receiptCount++;
  burst.service();
  assert(burst.saves == 0);
  ++clockMs;
  burst.service();
  assert(burst.saves == 1);
  burst.firstReceiptMs = clockMs;
  burst.bufSizeA = BUF_SIZE;
  burst.service();
  assert(burst.saves == 2);
  const auto path = std::string(argv[1]) + "/sample.log";
  {
    FILE* empty = std::fopen(path.c_str(), "wb");
    assert(empty && !std::fclose(empty));
    Buffer writer(&storage);
    const uint8_t sender[6] = {2,0,0,0,0,1};
    Delivery::ReceiptKey first(sender,{1,1}), second(sender,{1,2});
    writer.receiptKeys.reset(new Delivery::ReceiptKey[2]{first,second});
    writer.receiptCount = 2;
    FILE* conflict = std::fopen(path.c_str(), "ab");
    assert(conflict && std::fputc('Z', conflict) == 'Z' && !std::fclose(conflict));
    assert(!writer.saveReliable() && writer.journalPublished && !writer.persistedBytes);
    assert(writer.lookupReceipt(first) == Delivery::Receipt::StorageError);
    empty = std::fopen(path.c_str(), "wb");
    assert(empty && !std::fclose(empty));
    assert(writer.saveReliable() == 2 && writer.indexingCount == 2 && !writer.receiptCount);
    assert(writer.persistedBytes == 2 && writer.durableFileOffset == 2);
    assert(Delivery::receipt(argv[1],first,false) == Delivery::Receipt::Missing);
    assert(writer.lookupReceipt(first) == Delivery::Receipt::Present);
    assert(writer.lookupReceipt(Delivery::ReceiptKey(sender,{1,3})) == Delivery::Receipt::Missing);
    writer.bufSizeA = 0; // save() consumed the two CSV bytes.
    uint64_t ticket = 0;
    assert(writer.appendTracked("X",ticket) && ticket == 3);
    storage.directory = "";
    writer.service();
    assert(!writer.indexCursor && writer.indexingCount == 2 && writer.persistedBytes == 2);
    assert(writer.lookupReceipt(second) == Delivery::Receipt::Present);
    storage.directory = argv[1];
    writer.service();
    assert(writer.indexCursor == 1 && writer.persistedBytes == 2);
    assert(Delivery::receipt(argv[1],first,false) == Delivery::Receipt::Present);
    assert(Delivery::receipt(argv[1],second,false) == Delivery::Receipt::Present);
    assert(std::filesystem::exists(std::filesystem::path(argv[1]) / "c5-delivery.wal"));
    writer.service();
    assert(!writer.indexingCount && writer.persistedBytes == 2);
    assert(writer.bufSizeA == 1 && writer.bufA[0] == 'X' && writer.saves == 0);
    assert(Delivery::Journal::recover(argv[1]));
  }
  for (unsigned flags = 0; flags < 8; ++flags) {
    FILE* empty = std::fopen(path.c_str(), "wb");
    assert(empty && !std::fclose(empty));
    Buffer buffer{&storage};
    std::memset(counts, 0, sizeof(counts));
    flushError = flags & 1;
    syncError = flags & 2;
    closeError = flags & 4;
    assert(buffer.saveFs() == (flags ? 0u : 2u));
    assert(counts[Bench::SdSyncFailed] == unsigned(flushError || syncError));
    assert(counts[Bench::SdCloseFailed] == unsigned(closeError));
    assert(counts[Bench::SdCommitOk] == unsigned(!flags));
    assert(buffer.persistedBytes == (flags ? 0u : 2u));
    assert(buffer.persistedBytes == buffer.durableFileOffset);
    if (flags) {
      flushError = syncError = closeError = false;
      assert(buffer.saveFs() == 2);
    }
    assert(counts[Bench::SdCommitOk] == 1 && counts[Bench::SdBytesWritten] == 2);
    assert(buffer.persistedBytes == 2 && buffer.durableFileOffset == 2);
    FILE* check = std::fopen(path.c_str(), "rb");
    assert(check && std::fgetc(check) == 'A' && std::fgetc(check) == 'B');
    assert(std::fgetc(check) == EOF && !std::fclose(check));
  }
  for (const char* tail : {"", "P", "PA", "PAB", "Q", "PAX", "PABC"}) {
    const std::string original = std::string("header") + tail;
    FILE* seed = std::fopen(path.c_str(), "wb");
    assert(seed && std::fwrite(original.data(), 1, original.size(), seed) == original.size());
    assert(!std::fclose(seed));
    Buffer buffer{&storage};
    buffer.durableFileOffset = 6;
    buffer.bufB[0] = 'P';
    buffer.bufSizeB = 1;
    const bool matches = std::string("PAB").find(tail) == 0;
    assert(buffer.saveFs() == (matches ? 3u : 0u));
    assert(buffer.durableFileOffset == (matches ? 9u : 6u));
    const std::string expected = matches ? "headerPAB" : original;
    FILE* readback = std::fopen(path.c_str(), "rb");
    assert(readback);
    for (char c : expected) assert(std::fgetc(readback) == c);
    assert(std::fgetc(readback) == EOF && !std::fclose(readback));
  }
}
'''
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
cpp = out / 'test_sd_commit.cpp'
exe = out / 'test_sd_commit.exe'
cpp.write_text(harness + body + reliable + tracked + service + checks)
subprocess.run([args.compiler, *args.compiler_arg, '-std=c++17', '-Wall', '-Wextra',
                '-Werror', '-I', str(root / 'src'), str(cpp), '-o', str(exe)], check=True)
with tempfile.TemporaryDirectory(dir=out) as folder:
    subprocess.run([str(exe), '.'], cwd=folder, check=True)
print('PASS all eight flush/sync/close combinations, retry offsets, counters and exact readback')
