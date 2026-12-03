"""Execute the real BLE lifecycle method bodies with controllable SDK failures."""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', default='g++')
    parser.add_argument('--compiler-arg', action='append', default=[])
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    source = (ROOT / 'src/WiFiOps.cpp').read_text()
    start = source.index(' WiFiOps::deinitBLE() {')
    start = source.rfind('\n', 0, start) + 1
    init_start = source.index('bool WiFiOps::initBLE() {', start)
    end = source.index('\n}', init_start) + 2
    methods = source[start:end]
    harness = r'''
#include <cassert>
#include <cstdint>
static uint32_t clockMs = 0;
uint32_t millis() { return clockMs; }
void delay(unsigned ms) { clockMs += ms; assert(clockMs < 20000); }
void esp_task_wdt_reset() {}
enum { STD_MSG, WARN_MSG };
struct Logger { static void log(int, const char*) {} };
static int ble_scan_callbacks;
struct NimBLEScan {
  bool scanning = false, stopOk = true, neverStops = false;
  int clears = 0;
  void* callbacks = nullptr;
  bool isScanning() { return scanning; }
  bool stop() { if (stopOk && !neverStops) scanning = false; return stopOk; }
  void clearResults() { ++clears; }
  void setScanCallbacks(void* p, bool = false) { callbacks = p; }
  void setActiveScan(bool) {}
  void setDuplicateFilter(bool) {}
  void setMaxResults(int) {}
};
struct NimBLEDevice {
  static inline NimBLEScan scan;
  static inline bool initialized = false, initOk = true, deinitOk = true, nullScan = false;
  static inline unsigned inits = 0, deinits = 0;
  static bool init(const char*) { ++inits; initialized = initOk; return initOk; }
  static bool deinit(bool clearAll) { assert(!clearAll); ++deinits; if(deinitOk) initialized = false; return deinitOk; }
  static bool isInitialized() { return initialized; }
  static NimBLEScan* getScan() { return nullScan ? nullptr : &scan; }
};
struct WiFiOps {
  NimBLEScan* pBLEScan = nullptr;
  bool ble_initialized = false;
  bool initBLE();
  bool deinitBLE();
};
'''
    tests = r'''
int main() {
  WiFiOps w;
  assert(w.deinitBLE());
  assert(NimBLEDevice::deinits == 0);
  NimBLEDevice::initOk = false;
  assert(!w.initBLE() && !w.ble_initialized && !w.pBLEScan);
  NimBLEDevice::initOk = true;
  NimBLEDevice::nullScan = true;
  assert(!w.initBLE() && !w.ble_initialized && !w.pBLEScan);
  NimBLEDevice::deinitOk = false;
  assert(!w.initBLE() && w.ble_initialized && !w.pBLEScan);
  assert(!w.initBLE());
  NimBLEDevice::deinitOk = true;
  assert(w.deinitBLE() && !w.ble_initialized);
  NimBLEDevice::nullScan = false;
  assert(w.initBLE() && w.ble_initialized && w.pBLEScan);
  unsigned before = NimBLEDevice::inits;
  assert(w.initBLE() && NimBLEDevice::inits == before);
  w.pBLEScan->scanning = true;
  w.pBLEScan->stopOk = false;
  before = NimBLEDevice::deinits;
  assert(!w.deinitBLE() && w.ble_initialized && w.pBLEScan);
  assert(NimBLEDevice::deinits == before && w.pBLEScan->callbacks == &ble_scan_callbacks);
  w.pBLEScan->stopOk = true;
  w.pBLEScan->neverStops = true;
  assert(!w.deinitBLE() && clockMs >= 1000 && clockMs <= 10000);
  assert(w.ble_initialized && w.pBLEScan->callbacks == &ble_scan_callbacks);
  w.pBLEScan->neverStops = false;
  NimBLEDevice::deinitOk = false;
  assert(!w.deinitBLE() && w.ble_initialized && w.pBLEScan);
  assert(w.pBLEScan->callbacks == &ble_scan_callbacks);
  NimBLEDevice::deinitOk = true;
  assert(w.deinitBLE() && !w.ble_initialized && !w.pBLEScan);
  before = NimBLEDevice::deinits;
  assert(w.deinitBLE() && NimBLEDevice::deinits == before);
  assert(w.initBLE() && w.pBLEScan->callbacks == &ble_scan_callbacks);
}
'''
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    cpp = out / 'ble_lifecycle_runtime.cpp'
    exe = out / 'ble_lifecycle_runtime.exe'
    cpp.write_text(harness + methods + tests)
    subprocess.run([args.compiler, *args.compiler_arg, '-std=c++17', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    print('PASS BLE lifecycle failure, timeout, retry and idempotence cases')


if __name__ == '__main__':
    main()
