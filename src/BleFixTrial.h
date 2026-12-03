#pragma once
#include <stdint.h>

// Optional Core-only A/B trial. With no marker, these calls leave normal behavior alone.
namespace BleFixTrial {
void begin(bool coreWithSd);
bool allowBle();
void applied(bool enabled);
void observeFix(bool valid, unsigned satellites);
void service();
}
