#include "BenchDiagnostics.h"
#include "Buffer.h"
#include "LogFileIndex.h"
#include "DeliveryJournal.h"
#include "RuntimeTiming.h"
#include <new>
#include <fcntl.h>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

Buffer::Buffer() {
  ensureAllocated();
}

Buffer::~Buffer() {
  if (writeStream) std::fclose(writeStream);
  std::free(bufA);
  std::free(bufB);
}

bool Buffer::ensureAllocated() {
  if (!bufA) bufA = static_cast<uint8_t*>(malloc(BUF_SIZE));
  if (!bufB) bufB = static_cast<uint8_t*>(malloc(BUF_SIZE));
  return bufA && bufB;
}

String Buffer::getFileName() {
  return this->fileName;
}

void Buffer::setFileName(String file_name) {
  this->fileName = file_name;
}

bool Buffer::createFile(String name, bool is_pcap){
#ifdef C5_BENCH_MODE
  if (!is_pcap && Bench::failLogCreateOnce()) { Bench::add(Bench::SdOpenFailed); return false; }
#endif
  const String prefix = "/" + name + "_";
  const char* suffix = is_pcap ? ".pcap" : ".log";
  auto filename = [&](uint32_t number) { return prefix + String(number) + suffix; };
  const char* mount = fs->mountpoint();
  uint32_t index;
  if (!mount || !*mount ||
      !availableLogIndex([&](uint32_t number) { const String path = filename(number);
        return fs->exists(path) || (!is_pcap && (fs->exists(path + ".wigle") || fs->exists(path + ".wdg")));
       }, index)) {
    Bench::add(Bench::SdOpenFailed);
    return false;
  }
  const String candidate = filename(index);
  const String path = String(mount) + candidate;
  // A stale negative exists() result must never truncate an earlier log.
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
  if (fd < 0 || ::close(fd) != 0) {
    Bench::add(Bench::SdOpenFailed);
    return false;
  }
  fileName = candidate;
  durableFileOffset = 0;
  Logger::log(GUD_MSG, fileName);
  return true;
}

void Buffer::open(bool is_pcap){
  bufSizeA = 0;
  bufSizeB = 0;

  bufSizeB = 0;

  writing = true;

  if (is_pcap) {
    write(uint32_t(0xa1b2c3d4)); // magic number
    write(uint16_t(2)); // major version number
    write(uint16_t(4)); // minor version number
    write(int32_t(0)); // GMT to local correction
    write(uint32_t(0)); // accuracy of timestamps
    write(uint32_t(SNAP_LEN)); // max length of captured packets, in octets
    write(uint32_t(105)); // data link type
  }
}

bool Buffer::openFile(String file_name, fs::FS* fs, bool serial, bool is_pcap, bool reliable) {
  bool save_pcap = settings.loadSetting<bool>("SavePCAP");
  if (!save_pcap || (!fs && !serial) || !bufA || !bufB) return false;
  // Preserve the old destination until every pending byte has been accepted.
  if (!flushPending()) return false;
  receiptCache.reset(); // Recovery or a change of destination can replace the on-card receipts.
  if (reliable && fs && !Delivery::Journal::recover(fs->mountpoint())) return false;
  fs::FS* oldFs = this->fs;
  this->fs = fs;
  if (this->fs && !createFile(file_name, is_pcap)) {
    this->fs = oldFs;
    return false;
  }
  this->serial = serial;
  reliableLog = reliable && fs;
  if (reliableLog) receiptCache.reset(new (std::nothrow) Delivery::ReceiptCache(reuseReceiptFiles));
  open(is_pcap);
  return true;
}

bool Buffer::pcapOpen(String file_name, fs::FS* fs, bool serial) {
  return openFile(file_name, fs, serial, true, false);
}

bool Buffer::logOpen(String file_name, fs::FS* fs, bool serial, bool reliable) {
  return openFile(file_name, fs, serial, false, reliable);
}

bool Buffer::add(const uint8_t* buf, uint32_t len, bool is_pcap){
  if (!writing || !bufA || !bufB) { Bench::add(Bench::WriteDisabled); return false; }
  while (saving) delay(10);
  if (batchFrozen) { Bench::add(Bench::BufferFull); return false; }
  const uint32_t overhead = is_pcap ? 16 : 0;
  if (len > BUF_SIZE - overhead) { Bench::add(Bench::BufferFull); return false; }
  const uint32_t required = len + overhead;
  const uint32_t active = useA ? bufSizeA : bufSizeB;
  const uint32_t other = useA ? bufSizeB : bufSizeA;
  if (required > BUF_SIZE - active && other != 0) {
    Bench::add(Bench::BufferFull);
    return false;
  }
  if (required > BUF_SIZE - active) useA = !useA;

  uint32_t microSeconds = micros(); // e.g. 45200400 => 45s 200ms 400us
  uint32_t seconds = (microSeconds/1000)/1000; // e.g. 45200400/1000/1000 = 45200 / 1000 = 45s

  microSeconds -= seconds*1000*1000; // e.g. 45200400 - 45*1000*1000 = 45200400 - 45000000 = 400us (because we only need the offset)
  
  if (is_pcap) {
    write(seconds); // ts_sec
    write(microSeconds); // ts_usec
    write(len); // incl_len
    write(len); // orig_len
  }
  
  write(buf, len); // packet payload
  return true;
}

bool Buffer::append(wifi_promiscuous_pkt_t *packet, int len) {
  bool save_packet = settings.loadSetting<bool>("SavePCAP");
  if (save_packet) {
    return packet && len >= 0 && add(packet->payload, len, true);
  }
  Bench::add(Bench::WriteDisabled);
  return false;
}

bool Buffer::append(String log) {
  bool save_packet = settings.loadSetting<bool>("SavePCAP");
  if (save_packet) {
    return add((const uint8_t*)log.c_str(), log.length(), false);
  } else { Bench::add(Bench::WriteDisabled); }
  return false;
}

bool Buffer::appendTracked(String log, uint64_t& ticket) {
  ticket = 0;
  if (!fs || log.isEmpty() || !append(log)) return false; // UART is not a persistent sink.
  ticket = persistedBytes + uint64_t(bufSizeA) + bufSizeB;
  return true;
}

Delivery::Receipt Buffer::lookupReceipt(const Delivery::ReceiptKey& key) const {
  if (!reliableLog || !writing || batchFrozen) return Delivery::Receipt::StorageError;
  for (unsigned i = 0; i < indexingCount; ++i)
    if (!std::memcmp(indexingKeys[i].bytes, key.bytes, sizeof(key.bytes)))
      return Delivery::Receipt::Present;
#ifdef C5_BENCH_MODE
  RuntimeTiming::Scope timing(RuntimeTiming::ReceiptLookup, true);
#endif
  return Delivery::receipt(fs->mountpoint(), key, false, receiptCache.get());
}

bool Buffer::appendReliable(const String& log, const Delivery::ReceiptKey& key, uint64_t& ticket) {
  ticket = 0;
  if (!reliableLog || batchFrozen) return false;
  if (!receiptKeys)
    receiptKeys.reset(new (std::nothrow) Delivery::ReceiptKey[Delivery::Journal::MaxKeys]);
  if (!receiptKeys || receiptCount == Delivery::Journal::MaxKeys || !appendTracked(log, ticket)) return false;
  if (!receiptCount) firstReceiptMs = millis();
  receiptKeys[receiptCount++] = key;
  return true;
}

size_t Buffer::saveReliable() {
  static_assert(2 * BUF_SIZE <= Delivery::Journal::MaxBytes, "Journal must hold both buffers");
  const uint8_t* chunks[] = {useA ? bufB : bufA, useA ? bufA : bufB};
  const size_t lengths[] = {useA ? bufSizeB : bufSizeA, useA ? bufSizeA : bufSizeB};
  batchFrozen = true;
  const char* mount = fs->mountpoint();
  if (!journalPublished) {
#ifdef C5_BENCH_MODE
    RuntimeTiming::Scope timing(RuntimeTiming::JournalStage, true);
#endif
    journalPublished = Delivery::Journal::stage(mount, fileName.c_str(), durableFileOffset,
                                               receiptKeys.get(), receiptCount, chunks, lengths);
  }
  bool csvSynced = false;
  if (journalPublished) {
#ifdef C5_BENCH_MODE
    RuntimeTiming::Scope timing(RuntimeTiming::JournalCsv, true);
#endif
    csvSynced = Delivery::Journal::recover(mount, Delivery::Journal::Replay::CsvOnly);
  }
  if (!csvSynced) {
    Bench::add(Bench::SdSyncFailed);
    return 0;
  }
  const size_t bytes = lengths[0] + lengths[1];
  durableFileOffset += bytes;
  // The validated, synced WAL contains every key, and CSV sync/close succeeded.
  // Startup replays this WAL before accepting records in a new log.
  persistedBytes += bytes;
  Bench::add(Bench::SdBytesRequested, bytes);
  Bench::add(Bench::SdBytesWritten, bytes);
  Bench::add(Bench::SdCommitOk);
  indexingKeys.swap(receiptKeys);
  indexingCount = receiptCount;
  receiptCount = 0;
  batchFrozen = journalPublished = false;
  return bytes;
}

bool Buffer::indexReceipts(bool drain) {
#ifdef C5_BENCH_MODE
  RuntimeTiming::Scope timing(RuntimeTiming::ReceiptIndex, true);
#endif
  const char* mount = fs->mountpoint();
  while (indexCursor < indexingCount) {
    const auto& key = indexingKeys[indexCursor];
    unsigned prior = 0;
    while (prior < indexCursor && !key.sameBucket(indexingKeys[prior])) ++prior;
    if (prior < indexCursor) {
      ++indexCursor; // This file was already synced for the entire WAL batch.
      continue;
    }
    if (Delivery::receiptBucket(mount, &key, indexingCount - indexCursor, true, receiptCache.get()) !=
        Delivery::Receipt::Present) {
      Bench::add(Bench::SdSyncFailed);
      return false;
    }
    ++indexCursor;
    if (!drain) return true;
  }
  char wal[128];
  if (!Delivery::Journal::path(wal, mount, "/c5-delivery.wal") || std::remove(wal)) {
    Bench::add(Bench::SdSyncFailed);
    return false;
  }
  indexCursor = indexingCount = 0;
  return true;
}

void Buffer::write(int32_t n){
  uint8_t buf[4];
  buf[0] = n;
  buf[1] = n >> 8;
  buf[2] = n >> 16;
  buf[3] = n >> 24;
  write(buf,4);
}

void Buffer::write(uint32_t n){
  uint8_t buf[4];
  buf[0] = n;
  buf[1] = n >> 8;
  buf[2] = n >> 16;
  buf[3] = n >> 24;
  write(buf,4);
}

void Buffer::write(uint16_t n){
  uint8_t buf[2];
  buf[0] = n;
  buf[1] = n >> 8;
  write(buf,2);
}

void Buffer::write(const uint8_t* buf, uint32_t len){
  if(!writing) { Bench::add(Bench::WriteDisabled); return; }
  while(saving) delay(10);
  
  if(useA){
    memcpy(&bufA[bufSizeA], buf, len);
    bufSizeA += len;
  }else{
    memcpy(&bufB[bufSizeB], buf, len);
    bufSizeB += len;
  }
  Bench::observeHighWater(Bench::BufferHighBytes, bufSizeA + bufSizeB);
}

size_t Buffer::saveFs(){
  // Arduino File.close()/flush() discard errors. Use checked stdio + fsync
  // against the mounted VFS, retrying at the last confirmed byte offset.
  const char* mount = fs->mountpoint();
  if (!mount || !*mount || fileName.isEmpty() || durableFileOffset > LONG_MAX) {
    Bench::add(Bench::SdOpenFailed);
    return 0;
  }
  const String path = String(mount) + fileName;
#ifdef C5_BENCH_MODE
  writeStream = benchFailOpen ? nullptr : std::fopen(path.c_str(), "r+b");
#else
  writeStream = std::fopen(path.c_str(), "r+b");
#endif
  if (!writeStream) {
    Bench::add(Bench::SdOpenFailed);
    Logger::log(WARN_MSG, "Failed to open file " + fileName + "'");
    return 0;
  }
  const bool foundEnd = std::fseek(writeStream, 0, SEEK_END) == 0;
  const long end = foundEnd ? std::ftell(writeStream) : -1;
  const uint8_t* chunks[] = {useA ? bufB : bufA, useA ? bufA : bufB};
  const size_t lengths[] = {useA ? bufSizeB : bufSizeA, useA ? bufSizeA : bufSizeB};
  // A failed sync or close may already have written part of this batch.
  // Verify those bytes before acknowledging them or appending the suffix.
  bool matches = end >= 0 && uint64_t(end) >= durableFileOffset &&
                 uint64_t(end) - durableFileOffset <= lengths[0] + lengths[1];
  size_t existing = matches ? size_t(uint64_t(end) - durableFileOffset) : 0;
  if (existing) {
    matches = std::fseek(writeStream, long(durableFileOffset), SEEK_SET) == 0;
    uint8_t scratch[128];
    size_t remaining = existing;
    for (unsigned i = 0; matches && remaining && i < 2; ++i) {
      size_t offset = 0;
      while (matches && remaining && offset < lengths[i]) {
        size_t n = lengths[i] - offset;
        if (n > remaining) n = remaining;
        if (n > sizeof(scratch)) n = sizeof(scratch);
        matches = std::fread(scratch, 1, n, writeStream) == n &&
                  std::memcmp(scratch, chunks[i] + offset, n) == 0;
        remaining -= n;
        offset += n;
      }
    }
    matches = matches && std::fseek(writeStream, end, SEEK_SET) == 0;
  }
  if (!matches) {
    std::fclose(writeStream);
    writeStream = nullptr;
    Bench::add(Bench::SdOpenFailed);
    return 0;
  }

  size_t accepted = existing;
  for (unsigned i = 0; i < 2; ++i) {
    const size_t skip = existing < lengths[i] ? existing : lengths[i];
    existing -= skip;
    const size_t length = lengths[i] - skip;
    if (!length) continue;
    const size_t written = writeFsBytes(chunks[i] + skip, length);
    Bench::add(Bench::SdBytesRequested, length);
    accepted += written;
    // A short prefix must be completed before writing any newer bytes.
    if (written != length) { Bench::add(Bench::SdShortWrite); break; }
  }
  bool synced = std::fflush(writeStream) == 0;
  if (synced) synced = ::fsync(::fileno(writeStream)) == 0;
#ifdef C5_BENCH_MODE
  if (benchFailSync) synced = false;
#endif
  const bool closed = std::fclose(writeStream) == 0;
  writeStream = nullptr;
  if (!synced) Bench::add(Bench::SdSyncFailed);
  if (!closed) Bench::add(Bench::SdCloseFailed);
  if (!synced || !closed) {
    // Keep the bytes in memory until their contents and sync are confirmed.
    Logger::log(WARN_MSG, "SD sync/close failed; retaining pending bytes");
    return 0;
  }
  durableFileOffset += accepted;
  persistedBytes += accepted;
  // Count a committed byte prefix even if a short write left pending bytes.
  if (accepted) Bench::add(Bench::SdCommitOk);
  Bench::add(Bench::SdBytesWritten, accepted);
  return accepted;
}

bool Buffer::saveSerial(size_t length) {
  // Saves to main console UART, user-facing app will ignore these markers
  // Uses / and ] in markers as they are illegal characters for SSIDs
  const char* mark_begin = "[BUF/BEGIN]";
  const size_t mark_begin_len = strlen(mark_begin);
  const char* mark_close = "[BUF/CLOSE]";
  const size_t mark_close_len = strlen(mark_close);

  // Additional buffer and memcpy's so that a single Serial.write() is called
  // This is necessary so that other console output isn't mixed into buffer stream
  uint8_t* buf = (uint8_t*)malloc(mark_begin_len + length + mark_close_len);
  if (!buf) return false;
  uint8_t* it = buf;
  memcpy(it, mark_begin, mark_begin_len);
  it += mark_begin_len;

  const uint8_t* chunks[] = {useA ? bufB : bufA, useA ? bufA : bufB};
  const size_t lengths[] = {useA ? bufSizeB : bufSizeA, useA ? bufSizeA : bufSizeB};
  for (unsigned i = 0; i < 2; ++i) {
    const size_t count = length < lengths[i] ? length : lengths[i];
    memcpy(it, chunks[i], count);
    it += count;
    length -= count;
  }

  memcpy(it, mark_close, mark_close_len);
  it += mark_close_len;
  const bool complete = Serial.write(buf, it - buf) == size_t(it - buf);
  free(buf);
  return complete;
}

bool Buffer::flushPending() {
  if (indexingCount && !indexReceipts(true)) return false;
  save();
  return bufSizeA == 0 && bufSizeB == 0 && (!indexingCount || indexReceipts(true)) &&
         (!receiptCache || receiptCache->closeWriters());
}

bool Buffer::reliableIoDue() const {
  // The first record sets the deadline; subsequent arrivals do not postpone it.
  const uint32_t batchWaitMs = receiptCount > 1 ? 1000 : 250;
  return indexingCount || (receiptCount && (batchFrozen || bufSizeA + bufSizeB >= BUF_SIZE ||
    uint32_t(millis() - firstReceiptMs) >= batchWaitMs));
}

void Buffer::service() {
  if (indexingCount) {
    indexReceipts(false);
    return;
  }
  if (receiptCount && !reliableIoDue()) return;
  save();
}

void Buffer::save() {
  if (indexingCount && !indexReceipts(true)) return;
  saving = true;

  if((bufSizeA + bufSizeB) == 0){
    saving = false;
    return;
  }

  size_t accepted = this->fs ? (receiptCount ? saveReliable() : saveFs()) : 0;
  if (this->serial) {
    if (this->fs) {
      // Serial mirrors only the SD-accepted prefix; it is not a durable sink.
      if (accepted) saveSerial(accepted);
    } else if (saveSerial(bufSizeA + bufSizeB)) accepted = bufSizeA + bufSizeB;
  }
  uint8_t* chunks[] = {useA ? bufB : bufA, useA ? bufA : bufB};
  uint32_t* lengths[] = {useA ? &bufSizeB : &bufSizeA, useA ? &bufSizeA : &bufSizeB};
  for (unsigned i = 0; i < 2; ++i) {
    const size_t consumed = accepted < *lengths[i] ? accepted : *lengths[i];
    *lengths[i] -= consumed;
    if (consumed && *lengths[i]) memmove(chunks[i], chunks[i] + consumed, *lengths[i]);
    accepted -= consumed;
  }

  saving = false;
}

size_t Buffer::writeFsBytes(const uint8_t* data, size_t length) {
#ifdef C5_BENCH_MODE
  if (benchWritesBeforeLimit) --benchWritesBeforeLimit;
  else if (length > benchWriteLimit) length = benchWriteLimit;
#endif
  return std::fwrite(data, 1, length, writeStream);
}

#ifdef C5_BENCH_MODE
void Buffer::debugRolloverTest(fs::FS& storage) {
  Buffer probe;
  const String oldLine = "BEFORE-ROLLOVER\n";
  const String newLine = "AFTER-ROLLOVER\n";
  if (!probe.logOpen("bench-roll-old", &storage, false)) return;
  const String oldName = probe.getFileName();
  probe.append(oldLine);
  probe.benchFailOpen = true;
  probe.logOpen("bench-roll-new", &storage, false);
  const bool blocked = probe.getFileName() == oldName && probe.bufSizeA + probe.bufSizeB == oldLine.length();
  probe.benchFailOpen = false;
  if (!probe.logOpen("bench-roll-new", &storage, false)) return;
  const String newName = probe.getFileName();
  probe.append(newLine);
  probe.save();
  auto exactFile = [&storage](String name, String expected) {
    File check = storage.open(name, FILE_READ);
    bool exact = check && check.size() == expected.length();
    for (unsigned i = 0; exact && i < expected.length(); ++i) exact = check.read() == (uint8_t)expected[i];
    check.close();
    return exact;
  };
  Serial.printf("BENCH rollover blocked=%u old_exact=%u new_exact=%u switched=%u\n",
    blocked, exactFile(oldName, oldLine), exactFile(newName, newLine), oldName != newName);
  const bool missing = !storage.exists("/bench-roll-missing");
  const bool rejected = missing && !probe.logOpen("bench-roll-missing/next", &storage, false);
  const bool preserved = probe.getFileName() == newName;
  const String tail = "AFTER-CREATE-FAIL\n";
  const bool admitted = probe.append(tail);
  probe.save();
  Serial.printf("BENCH rollover create_rejected=%u destination_preserved=%u continued=%u\n",
    rejected, preserved, admitted && exactFile(newName, newLine + tail));

  if (!probe.logOpen("bench-capacity", &storage, false)) return;
  String fill;
  fill.reserve(BUF_SIZE + 1);
  for (unsigned i = 0; i < BUF_SIZE; ++i) fill += 'p';
  const bool first = probe.append(fill);
  const bool second = probe.append(fill);
  const bool fullRejected = !probe.append(String("x"));
  probe.save();
  const bool oversizeRejected = !probe.append(fill + "x") && probe.bufSizeA + probe.bufSizeB == 0;
  Serial.printf("BENCH capacity exact=%u full_rejected=%u oversize_rejected=%u\n",
    first && second && exactFile(probe.getFileName(), fill + fill), fullRejected, oversizeRejected);
}

void Buffer::debugStorageTest(fs::FS& storage) {
  // Separate instance and uniquely named files: never fault the live log buffer.
  Buffer probe;
  if (!probe.bufA || !probe.bufB) {
    Serial.println("BENCH storage allocation_failed");
    return;
  }
  probe.fs = &storage;
  probe.serial = false;
  const char older[] = "OLDER-0123456789\n";
  const char newer[] = "NEWER-abcdefghij\n";
  const char tail[] = "TAIL\n";
  const String expected = String(older) + newer + tail;
  unsigned passed = 0;
  for (unsigned order = 0; order < 2; ++order) {
    for (unsigned fault = 0; fault < 4; ++fault) {
      if (!probe.createFile("bench-storage", false)) return;
      probe.open(false);
      probe.useA = order == 0;
      uint8_t* first = probe.useA ? probe.bufB : probe.bufA;
      uint8_t* second = probe.useA ? probe.bufA : probe.bufB;
      memcpy(first, older, sizeof(older) - 1);
      memcpy(second, newer, sizeof(newer) - 1);
      probe.bufSizeA = probe.useA ? sizeof(newer) - 1 : sizeof(older) - 1;
      probe.bufSizeB = probe.useA ? sizeof(older) - 1 : sizeof(newer) - 1;
      probe.benchFailOpen = fault == 0;
      probe.benchWriteLimit = fault == 1 ? 0 : 3;
      probe.benchWritesBeforeLimit = fault == 3 ? 1 : 0;
      const bool faultFlushed = probe.flushPending();
      const size_t accepted = fault < 2 ? 0 : (fault == 2 ? 3 : sizeof(older) - 1 + 3);
      const size_t pending = sizeof(older) + sizeof(newer) - 2 - accepted;
      const bool retained = probe.bufSizeA + probe.bufSizeB == pending;
      probe.benchFailOpen = false;
      probe.benchWriteLimit = SIZE_MAX;
      probe.benchWritesBeforeLimit = 0;
      probe.append(String(tail));
      const bool retryFlushed = probe.flushPending();
      File check = storage.open(probe.fileName, FILE_READ);
      bool exact = check && check.size() == expected.length();
      for (unsigned i = 0; exact && i < expected.length(); ++i)
        exact = check.read() == (uint8_t)expected[i];
      check.close();
      const bool empty = probe.bufSizeA + probe.bufSizeB == 0;
      passed += retained && exact && empty && !faultFlushed && retryFlushed;
      Serial.printf("BENCH storage order=%u fault=%u retained=%u exact=%u empty=%u file=%s\n",
        order, fault, retained, exact, empty, probe.fileName.c_str());
    }
  }
  Serial.printf("BENCH storage result=%u/8\n", passed);
  // A sync failure can leave bytes on disk despite retaining the whole buffer.
  // On retry the existing prefix must match and the row must appear once.
  if (!probe.createFile("bench-storage-sync", false)) return;
  probe.open(false);
  uint64_t ticket = 0;
  const uint64_t before = probe.persistedThrough();
  const bool admitted = probe.appendTracked(expected, ticket);
  probe.benchFailSync = true;
  const bool syncFlushed = probe.flushPending();
  const bool retained = probe.bufSizeA + probe.bufSizeB == expected.length();
  const bool unconfirmed = probe.persistedThrough() == before && ticket > before;
  probe.benchFailSync = false;
  const bool syncRetryFlushed = probe.flushPending();
  File check = storage.open(probe.fileName, FILE_READ);
  bool exact = check && check.size() == expected.length();
  for (unsigned i = 0; exact && i < expected.length(); ++i)
    exact = check.read() == (uint8_t)expected[i];
  check.close();
  Serial.printf("BENCH storage sync admitted=%u retained=%u unconfirmed=%u exact=%u confirmed=%u\n",
    admitted, retained, unconfirmed, exact, probe.persistedThrough() == ticket);
  Serial.printf("BENCH storage flush fault_rejected=%u retry_complete=%u empty_complete=%u\n",
    !syncFlushed, syncRetryFlushed, probe.flushPending());
  const uint64_t confirmed = probe.persistedThrough();
  uint64_t nextTicket = 0;
  const bool nextAdmitted = probe.appendTracked(String(tail), nextTicket);
  File truncated = storage.open(probe.fileName, FILE_WRITE);
  const bool opened = bool(truncated);
  truncated.close();
  probe.save();
  File empty = storage.open(probe.fileName, FILE_READ);
  Serial.printf("BENCH storage truncated injected=%u retained=%u unconfirmed=%u no_gap=%u\n",
    opened && nextAdmitted, probe.bufSizeA + probe.bufSizeB == sizeof(tail) - 1,
    probe.persistedThrough() == confirmed && nextTicket > confirmed, empty && empty.size() == 0);
  empty.close();
}
#endif
