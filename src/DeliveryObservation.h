#pragma once
#include "DeliveryProtocol.h"
namespace Delivery {
inline bool decimal(const uint8_t* text, size_t size, int& value) {
  if (!size || size > 4) return false;
  const bool negative = text[0] == '-';
  size_t i = negative ? 1 : 0;
  if (i == size) return false;
  value = 0;
  for (; i < size; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
    value = value * 10 + text[i] - '0';
  }
  if (negative) value = -value;
  return true;
}
// The SSID is the only free-text field. Locate the four fixed trailing fields
// from the end so literal commas in an SSID survive the node-to-core hop.
inline bool splitObservation(const uint8_t* text, size_t size, size_t (&start)[6], size_t (&length)[6]) {
  if (!text || size > MaxPayload) return false;
  size_t end = size;
  for (unsigned field = 5; field >= 2; --field) {
    size_t pos = end;
    while (pos && text[pos - 1] != ',') --pos;
    if (!pos) return false;
    start[field] = pos;
    length[field] = end - pos;
    end = pos - 1;
  }
  size_t first = 0;
  while (first < end && text[first] != ',') ++first;
  if (first == end) return false;
  start[0] = 0;
  length[0] = first;
  start[1] = first + 1;
  length[1] = end - start[1];
  for (size_t i = 0; i < size; ++i) {
    if (text[i] >= 32 && text[i] != 127) continue;
    if (i >= start[1] && i < end && (text[i] == '\r' || text[i] == '\n')) continue;
    return false;
  }
  return true;
}

inline bool validObservation(const uint8_t* text, size_t size) {
  size_t start[6], length[6];
  if (!splitObservation(text, size, start, length)) return false;
  if (length[0] != 17) return false;
  for (size_t i = 0; i < 17; ++i) {
    const uint8_t c = text[i];
    if (i % 3 == 2) { if (c != ':') return false; }
    else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) return false;
  }
  int channel, rssi;
  if (!decimal(text + start[3], length[3], channel) ||
      !decimal(text + start[4], length[4], rssi) || rssi < -128 || rssi > 0) return false;
  const uint8_t* type = text + start[5];
  if (length[5] == 1 && type[0] == 'B') return channel == 0;
  if (length[5] == 1 && type[0] == 'W') return channel >= 1 && channel <= 177;
  if (length[5] == 2 && type[0] == 'W' && type[1] == '6')
    return channel == 2 || (channel >= 1 && channel <= 233 && channel % 4 == 1);
  return false;
}
}
