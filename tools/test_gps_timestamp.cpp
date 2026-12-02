#include "../src/GpsTimestamp.h"
#include <cassert>
#include <cstring>

int main() {
  char out[20];
  auto check = [&](unsigned y, unsigned m, unsigned d, unsigned h, unsigned min,
                   unsigned s, const char* expected) {
    assert(formatGpsTimestamp(out, true, y, m, d, h, min, s));
    assert(std::strcmp(out, expected) == 0);
  };
  check(2026, 1, 2, 3, 4, 5, "2026-01-02 03:04:05");
  check(2026, 12, 31, 23, 59, 59, "2026-12-31 23:59:59");
  check(2027, 1, 1, 0, 0, 0, "2027-01-01 00:00:00");
  check(2028, 2, 29, 23, 59, 59, "2028-02-29 23:59:59");
  check(2028, 3, 1, 0, 0, 0, "2028-03-01 00:00:00");
  check(2000, 2, 29, 0, 0, 0, "2000-02-29 00:00:00");
  assert(!formatGpsTimestamp(out, false, 2026, 1, 1, 0, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 0, 1, 1, 0, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2100, 2, 29, 0, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2026, 4, 31, 0, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2026, 0, 1, 0, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2026, 13, 1, 0, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2026, 1, 1, 24, 0, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2026, 1, 1, 0, 60, 0) && !out[0]);
  assert(!formatGpsTimestamp(out, true, 2026, 1, 1, 0, 0, 60) && !out[0]);
}
