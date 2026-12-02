#pragma once
#include <stddef.h>
#include <string.h>

// Fixed-size, newline-framed console input. Discard the entire oversized line.
class BenchCommand {
 public:
  const char* feed(char ch) {
    if (ch == '\r') return nullptr;
    if (ch == '\n') {
      line[used] = 0;
      const bool valid = !overflow && used != 0;
      used = 0;
      overflow = false;
      return valid ? line : nullptr;
    }
    if (used < sizeof(line) - 1 && !overflow) line[used++] = ch;
    else overflow = true;
    return nullptr;
  }
 private:
  char line[64] = {};
  size_t used = 0;
  bool overflow = false;
};

inline bool benchCommandSelfTest() {
  BenchCommand parser;
  for (char ch : "bench status\r") if (ch && parser.feed(ch)) return false;
  const char* line = parser.feed('\n');
  if (!line || strcmp(line, "bench status")) return false;
  if (parser.feed('\n')) return false;
  for (unsigned i = 0; i < 80; ++i) if (parser.feed('x')) return false;
  if (parser.feed('\n')) return false;
  for (char ch : "bench geofence enforce") if (ch && parser.feed(ch)) return false;
  line = parser.feed('\n');
  return line && !strcmp(line, "bench geofence enforce");
}
