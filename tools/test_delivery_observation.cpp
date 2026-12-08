#include "../src/DeliveryObservation.h"
#include <cassert>
#include <string>
#include "../src/WigleFormat.h"
bool valid(const char* text) {
  return Delivery::validObservation(reinterpret_cast<const uint8_t*>(text), std::strlen(text));
}
int main() {
  assert(valid("02:03:04:05:06:07,ssid,[WPA2],6,-45,W"));
  assert(valid("02:03:04:05:06:07,,[BLE],0,-128,B"));
  assert(valid("02:03:04:05:06:07,,[OPEN],233,0,W6"));
  assert(!valid("02:03:04:05:06:07,,[BLE],0,abc,B"));
  assert(!valid("02:03:04:05:06:07,,[BLE],0,-129,B"));
  assert(!valid("02:03:04:05:06:07,,[BLE],1,-40,B"));
  assert(!valid("02:03:04:05:06:07,,[OPEN],6,-40,W,tail"));
  assert(!valid("02:03:04:05:06:GG,,[OPEN],6,-40,W"));
  assert(!valid("02:03:04:05:06:07,,[OPEN],6,-40,X"));
  assert(!valid("02:03:04:05:06:07,,[OPEN],6x,-40,W"));
  assert(!valid("02:03:04:05:06:07,,[OPEN],6,-40,W\n"));
  assert(!valid("02:03:04:05:06:07,,[OPEN],4,-40,W6"));
  assert(!valid(""));
  const std::string ssid = "Cafe, \"WiFi\"\r\nGuest";
  const std::string wire = "02:03:04:05:06:07," + ssid + ",[OPEN],6,-45,W";
  size_t start[6], length[6];
  assert(valid(wire.c_str()));
  assert(Delivery::splitObservation(reinterpret_cast<const uint8_t*>(wire.data()), wire.size(), start, length));
  assert(wire.substr(start[1], length[1]) == ssid);
  assert(wigleCsvField(ssid) == "\"Cafe, \"\"WiFi\"\"\r\nGuest\"");
  assert(wigleCsvField(std::string("plain")) == "plain");
  assert(wigleCsvField(std::string()).empty());
}
