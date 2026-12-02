#pragma once

#ifndef Buffer_h
#define Buffer_h

#include "Arduino.h"
#include "FS.h"
#include "settings.h"
#include "esp_wifi_types.h"
#include "configs.h"
#include "logger.h"
#include <cstdio>
#include <memory>
#include "DeliveryReceipts.h"
//#include "utils.h"

//#define BUF_SIZE 2 * 1024 // Had to reduce buffer size to save RAM. GG @spacehuhn
//#define SNAP_LEN 2324 // max len of each recieved packet

//extern bool useSD;

extern Settings settings;

class Buffer {
  public:
    Buffer();
    ~Buffer();
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    bool ensureAllocated();
    bool pcapOpen(String file_name, fs::FS* fs, bool serial);
    bool logOpen(String file_name, fs::FS* fs, bool serial, bool reliable = false);
    bool append(wifi_promiscuous_pkt_t *packet, int len);
    bool append(String log);
    // Ticket is an end offset in the lifetime SD byte stream, across log rolls.
    bool appendTracked(String log, uint64_t& ticket);
    bool appendReliable(const String& log, const Delivery::ReceiptKey& key, uint64_t& ticket);
    Delivery::Receipt lookupReceipt(const Delivery::ReceiptKey& key) const;
    uint64_t persistedThrough() const { return persistedBytes; }
    bool reliableIoDue() const;
    void setReceiptFileReuse(bool enabled) { reuseReceiptFiles = enabled; }
    void service();
    void save();
    // Call after stopping producers; false leaves unsaved bytes available to retry.
    bool flushPending();
    String getFileName();
    void setFileName(String file_name);
#ifdef C5_BENCH_MODE
    static void debugStorageTest(fs::FS& storage);
    static void debugRolloverTest(fs::FS& storage);
#endif
  private:
    bool createFile(String name, bool is_pcap);
    void open(bool is_pcap);
    bool openFile(String file_name, fs::FS* fs, bool serial, bool is_pcap, bool reliable);
    bool add(const uint8_t* buf, uint32_t len, bool is_pcap);
    void write(int32_t n);
    void write(uint32_t n);
    void write(uint16_t n);
    void write(const uint8_t* buf, uint32_t len);
    size_t saveFs();
    size_t saveReliable();
    bool indexReceipts(bool drain);
    bool saveSerial(size_t length);
    size_t writeFsBytes(const uint8_t* data, size_t length);
#ifdef C5_BENCH_MODE
    bool benchFailOpen = false;
    bool benchFailSync = false;
    size_t benchWriteLimit = SIZE_MAX;
    unsigned benchWritesBeforeLimit = 0;
#endif
    
    uint8_t* bufA = nullptr;
    uint8_t* bufB = nullptr;

    uint32_t bufSizeA = 0;
    uint32_t bufSizeB = 0;

    bool writing = false; // acceppting writes to buffer
    bool useA = true; // writing to bufA or bufB
    bool saving = false; // currently saving onto the SD card

    String fileName = "/0.pcap";
    FILE* writeStream = nullptr;
    uint64_t durableFileOffset = 0;
    uint64_t persistedBytes = 0;
    std::unique_ptr<Delivery::ReceiptKey[]> receiptKeys;
    std::unique_ptr<Delivery::ReceiptCache> receiptCache;
    std::unique_ptr<Delivery::ReceiptKey[]> indexingKeys;
    unsigned indexingCount = 0, indexCursor = 0;
    unsigned receiptCount = 0;
    uint32_t firstReceiptMs = 0;
    bool batchFrozen = false, journalPublished = false;
    bool reliableLog = false;
    bool reuseReceiptFiles = false;
    fs::FS* fs = nullptr;
    bool serial = false;
};

#endif
