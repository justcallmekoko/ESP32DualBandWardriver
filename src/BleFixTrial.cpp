#include "BleFixTrial.h"
#include <Arduino.h>
#include <SD.h>
#include <esp_system.h>

namespace BleFixTrial {
namespace {
char mode;
uint32_t runId, started;
enum Event { Start, Assignment, BleEnabled, FirstFix, Count };
const char* const names[] = {"start", "assignment_applied", "ble_enabled_applied", "first_fix"};
uint32_t elapsed[Count];
unsigned fixSats;
unsigned seen, written;
void mark(Event e) {
  if (mode && !(seen & (1u << e))) {
    elapsed[e] = millis() - started;
    seen |= 1u << e;
  }
}
}

void begin(bool coreWithSd) {
  if (!coreWithSd || !SD.exists("/BLE-GPS.TXT")) return;
  File marker = SD.open("/BLE-GPS.TXT");
  if (!marker) return;
  String value = marker.readStringUntil('\n');
  value.trim();
  if (value != "A" && value != "B") return;
  mode = value[0];
  runId = esp_random();
  started = millis();
  mark(Start);
}

bool allowBle() { return mode != 'B' || (seen & (1u << FirstFix)); }

void applied(bool enabled) {
  mark(Assignment);
  if (enabled) mark(BleEnabled);
}

void observeFix(bool valid, unsigned satellites) {
  if (mode && valid && !(seen & (1u << FirstFix))) {
    fixSats = satellites;
    mark(FirstFix);
  }
}

void service() {
  if (written == seen) return;
  static uint32_t lastTry;
  if (lastTry && uint32_t(millis() - lastTry) < 1000) return;
  lastTry = millis();
  File file = SD.open("/BLE-GPS.CSV", FILE_APPEND);
  if (!file) return;
  if (!file.size() && !file.println("run_id,arm,event,ms_since_gps_start,satellites")) return;
  for (unsigned i = 0; i < Count; ++i) {
    if ((seen & ~written) & (1u << i)) {
      char line[96];
      int n = snprintf(line,sizeof(line),"%08lx,%c,%s,%lu,%u\n",
                       (unsigned long)runId,mode,names[i],(unsigned long)elapsed[i],
                       i == FirstFix ? fixSats : 0);
      if (n <= 0 || size_t(n) >= sizeof(line) || file.write((const uint8_t*)line,n) != size_t(n)) break;
      written |= 1u << i;
    }
  }
  file.close();
}
}
