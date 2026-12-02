#pragma once
#include <cstdio>

// UTC calendar fields from GPS. Invalid fixes must never produce a log timestamp.
inline bool formatGpsTimestamp(char (&out)[20], bool valid, unsigned year,
                               unsigned month, unsigned day, unsigned hour,
                               unsigned minute, unsigned second) {
  out[0] = '\0';
  if (!valid || year == 0 || year > 9999 || month < 1 || month > 12 ||
      day < 1 || hour > 23 || minute > 59 || second > 59) return false;
  const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  if (day > days[month - 1] + (month == 2 && leap ? 1U : 0U)) return false;
  return std::snprintf(out, sizeof(out), "%04u-%02u-%02u %02u:%02u:%02u",
                       year, month, day, hour, minute, second) == 19;
}
