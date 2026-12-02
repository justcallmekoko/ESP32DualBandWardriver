#include "../src/GpsAltitude.h"
#include <cassert>
#include <cstdio>
#include <string>

static std::string gga(const char* altitude, const char* quality = "1", const char* unit = "M") {
  std::string body = std::string("GNGGA,120000.00,4807.038,N,01131.000,E,") + quality +
    ",08,0.9," + altitude + "," + unit + ",46.9,M,,";
  unsigned char sum = 0;
  for (char c : body) sum ^= static_cast<unsigned char>(c);
  char check[4]; std::snprintf(check, sizeof(check), "*%02X", unsigned(sum));
  return "$" + body + check;
}
int main() {
  GpsAltitude value; int32_t mm = 777;
  assert(!value.get(0, mm) && mm == 777);
  value.observe(gga("12.345").c_str(), 100);
  assert(value.get(100, mm) && mm == 12345);
  value.observe("$GPRMC,ignored", 200);
  assert(value.get(200, mm) && mm == 12345);
  assert(value.get(10099, mm) && !value.get(10100, mm));
  value.observe(gga("0").c_str(), 300);
  assert(value.get(300, mm) && mm == 0);
  value.observe(gga("-0.600").c_str(), 400);
  assert(value.get(400, mm) && mm == -600); // Not the 46.9m geoid separation.
  value.observe(gga("12.3456").c_str(), 500);
  assert(value.get(500, mm) && mm == 12345);
  for (const char* bad : {"", "-", ".5", "12x", "1.", "nan", "999999999999999"}) {
    value.observe(gga("1").c_str(), 600);
    value.observe(gga(bad).c_str(), 601);
    assert(!value.get(601, mm));
  }
  value.observe(gga("0", "0").c_str(), 700);
  assert(!value.get(700, mm));
  value.observe(gga("1", "1", "F").c_str(), 700);
  assert(!value.get(700, mm));
  auto corrupt = gga("8"); corrupt[10] ^= 1;
  value.observe(gga("1").c_str(), 700);
  value.observe(corrupt.c_str(), 701);
  assert(!value.get(701, mm));
  value.observe(gga("8").c_str(), 0xfffffff0U);
  assert(value.get(0x20, mm) && mm == 8000);
  assert(!value.get(uint32_t(0xfffffff0U + GpsAltitude::MaxAgeMs), mm));
}
