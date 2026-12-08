#pragma once

#include <stdint.h>

#define WIGLE_EARTH_FIELDS ",star=Sol,body=3,subBody=0"
#define WIGLE_CSV_PREHEADER(version, model) \
  "WigleWifi-1.6,appRelease=" version ",model=" model ",release=" version \
  ",device=" model ",display=SPI TFT,board=ESP32-C5-DevKit,brand=JustCallMeKoko" \
  WIGLE_EARTH_FIELDS

static const char WIGLE_CSV_COLUMNS[] =
  "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,"
  "CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,"
  "RCOIs,MfgrId,Type";

constexpr uint16_t wigleFrequencyMHz(uint16_t channel) {
  if (channel >= 1 && channel <= 13)
    return 2407 + (channel * 5);
  if (channel == 14)
    return 2484;
  if (channel >= 32 && channel <= 177)
    return 5000 + (channel * 5);
  return 0;
}

constexpr uint16_t wigle6GHzFrequencyMHz(uint16_t channel) {
  return channel >= 1 && channel <= 233 && (channel - 1) % 4 == 0
    ? 5950 + (channel * 5) : 0;
}
