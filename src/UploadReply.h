#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <strings.h>

// HTTP/1.0 with Connection: close is requested. Also accept explicitly sized
// and chunked replies. The idle and total deadlines apply to the whole parser.
template<class Client> class UploadReply {
  Client& client;
  uint32_t started = millis(), lastByte = started;
  uint32_t wireBytes = 0, remaining = 0;
  bool sized = false, chunked = false, betweenChunks = false, ended = false;
  uint8_t buffer[256];
  size_t pos = 0, used = 0;

  int nextByte() {
    while (pos == used) {
      if (millis() - started >= 120000 || millis() - lastByte >= (wireBytes ? 30000U : 60000U) ||
          wireBytes >= 256U * 1024) return -2;
      const int available = client.available();
      if (available > 0) {
        const int n = client.read(buffer, std::min<size_t>(available, sizeof(buffer)));
        if (n > 0) {
          pos = 0; used = n; wireBytes += n; lastByte = millis();
          break;
        }
      } else if (!client.connected()) return -1;
      delay(5);
    }
    return buffer[pos++];
  }

  // Ignore the tail of long irrelevant headers (e.g. cookies).
  bool line(char* dst, size_t capacity, bool& truncated) {
    size_t n = 0;
    truncated = false;
    for (;;) {
      const int c = nextByte();
      if (c < 0 || c == 0) return false;
      if (c == '\n') { dst[n] = 0; return true; }
      if (c == '\r') continue;
      if (n + 1 < capacity) dst[n++] = char(c);
      else truncated = true;
    }
  }

public:
  explicit UploadReply(Client& socket) : client(socket) {}
  unsigned long retryAfter = 0;
  int headers() {
    char field[128];
    bool cut;
    if (!line(field,sizeof(field),cut) || strncmp(field,"HTTP/1.",7)) return 0;
    const char* space = strchr(field,' ');
    const int status = space ? atoi(space + 1) : 0;
    if (status < 200 || status > 599) return 0;
    while (wireBytes < 16384 && line(field,sizeof(field),cut)) {
      if (!*field) return (sized && chunked) ? 0 : status;
      char* value = strchr(field,':');
      if (!value) continue;
      *value++ = 0;
      while (*value == ' ' || *value == '\t') ++value;
      if (!strcasecmp(field,"Content-Length")) {
        char* end;
        unsigned long n = strtoul(value,&end,10);
        if (cut || end == value || *end || *value == '-' || n > 256U*1024 || (sized && n != remaining)) return 0;
        sized = true; remaining = n;
      } else if (!strcasecmp(field,"Transfer-Encoding")) {
        if (cut || strcasecmp(value,"chunked")) return 0;
        chunked = true;
      } else if (!strcasecmp(field,"Retry-After") && !cut) retryAfter = strtoul(value,nullptr,10);
    }
    return 0;
  }

  int bodyByte() {
    if (ended) return -1;
    if (chunked && !remaining) {
      if (betweenChunks && (nextByte() != '\r' || nextByte() != '\n')) return -1;
      char size[48]; bool cut;
      if (!line(size,sizeof(size),cut) || cut) return -1;
      char* end;
      unsigned long n = strtoul(size,&end,16);
      if (end == size || (*end && *end != ';') || n > 256U*1024) return -1;
      remaining = n;
      if (!remaining) {
        while (line(size,sizeof(size),cut)) {
          if (!*size) { ended = true; break; }
        }
        return -1;
      }
      betweenChunks = true;
    }
    if (sized && !remaining) { ended = true; return -1; }
    const int c = nextByte();
    if (c < 0) { ended = c == -1 && !sized && !chunked; return -1; }
    if (sized || chunked) --remaining;
    return c;
  }
  char* prefix = nullptr;
  size_t prefixRemaining = 0;
  int read() {
    const int c = bodyByte();
    if (c >= 0 && prefixRemaining) {
      *prefix++ = char(c);
      *prefix = 0;
      --prefixRemaining;
    }
    return c;
  }
  size_t readBytes(char* dst, size_t count) {
    size_t n = 0;
    while (n < count) { const int c = read(); if (c < 0) break; dst[n++] = char(c); }
    return n;
  }
  bool finishJson() {
    for (int c; (c = read()) >= 0;) {
      if (c != ' ' && c != '\r' && c != '\n' && c != '\t') return false;
    }
    return ended;
  }
};
