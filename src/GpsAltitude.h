#pragma once
#include <cstdint>
#include <cstring>
#include <climits>

// GGA field 9 is receiver-reported MSL height; do not substitute geoid separation.
class GpsAltitude {
public:
  static constexpr uint32_t MaxAgeMs = 10000;
  void observe(const char* sentence, uint32_t now) {
    if (!sentence || std::strlen(sentence) < 7 || sentence[0] != '$' ||
        sentence[1] != 'G' || std::memcmp(sentence + 3, "GGA,", 4)) return;
    valid = false;
    const char* end = std::strchr(sentence, '*');
    if (!end || std::strlen(end) != 3) return;
    const int high = hex(end[1]), low = hex(end[2]);
    if (high < 0 || low < 0) return;
    uint8_t sum = 0;
    for (const char* p = sentence + 1; p < end; ++p) sum ^= uint8_t(*p);
    if (sum != uint8_t(high * 16 + low)) return;
    const char* fields[12] = {};
    fields[0] = sentence;
    unsigned count = 1;
    for (const char* p = sentence; p < end && count < 12; ++p)
      if (*p == ',') fields[count++] = p + 1;
    if (count < 12 || fields[7] - fields[6] != 2 ||
        fields[6][0] < '1' || fields[6][0] > '5' ||
        fields[11] - fields[10] != 2 || fields[10][0] != 'M') return;
    const char* p = fields[9];
    const char* stop = fields[10] - 1;
    bool negative = p < stop && *p == '-';
    if (negative) ++p;
    if (p == stop || *p < '0' || *p > '9') return;
    int64_t whole = 0, fraction = 0;
    while (p < stop && *p >= '0' && *p <= '9') {
      whole = whole * 10 + (*p++ - '0');
      if (whole > INT32_MAX / 1000) return;
    }
    unsigned digits = 0;
    if (p < stop && *p == '.') {
      ++p;
      if (p == stop) return;
      while (p < stop && *p >= '0' && *p <= '9') {
        if (digits < 3) fraction = fraction * 10 + (*p - '0');
        ++digits; ++p;
      }
    }
    if (p != stop) return;
    while (digits++ < 3) fraction *= 10;
    const int64_t value = whole * 1000 + fraction;
    if (value > INT32_MAX) return;
    millimetres = int32_t(negative ? -value : value);
    updated = now; valid = true;
  }
  bool get(uint32_t now, int32_t& out) const {
    if (!valid || uint32_t(now - updated) >= MaxAgeMs) return false;
    out = millimetres; return true;
  }
private:
  static int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  }
  int32_t millimetres = 0;
  uint32_t updated = 0;
  bool valid = false;
};
