#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

constexpr int ESP_OK = 0, ESP_PARTITION_TYPE_DATA = 1, ESP_PARTITION_SUBTYPE_DATA_SPIFFS = 0x82;
constexpr int WARN_MSG = 0;
constexpr const char* WIFI_CONFIG = "/settings.json";
struct Logger { static void log(int, const char*) {} };
struct esp_partition_t { size_t size; bool encrypted; };
esp_partition_t partition;
std::vector<uint8_t> flash;
bool present, readable, formatted, primary, backup, defaultsWritable;
unsigned formats, writes;
const esp_partition_t* esp_partition_find_first(int type, int subtype, const char*) {
  assert(type == ESP_PARTITION_TYPE_DATA && subtype == ESP_PARTITION_SUBTYPE_DATA_SPIFFS);
  return present ? &partition : nullptr;
}
int esp_partition_read_raw(const esp_partition_t*, size_t offset, void* data, size_t length) {
  assert(offset + length <= flash.size());
  if (!readable && offset + length == flash.size()) return -1;
  memcpy(data, flash.data() + offset, length);
  return ESP_OK;
}
struct Filesystem {
  bool begin(bool autoFormat) { assert(!autoFormat); return formatted; }
  bool format() {
    assert(std::all_of(flash.begin(), flash.end(), [](uint8_t b) { return b == 0xff; }));
    ++formats;
    flash[0] = 0;
    return formatted = true;
  }
} SPIFFS;
struct Settings {
  bool begin();
  bool loadWithBackup(Filesystem&, const char*) { return primary || backup; }
  bool writeFactoryDefaults(Filesystem&) { ++writes; return primary = defaultsWritable; }
};

// PRODUCTION STARTUP

void resetFlash() {
  flash.assign(128 * 1024, 0xff);
  partition = {flash.size(), false};
  present = readable = defaultsWritable = true;
  formatted = primary = backup = false;
  formats = writes = 0;
}
int main() {
  Settings s;
  resetFlash();
#ifdef C5_BENCH_MODE
  assert(!s.begin() && !formats && !writes);
#else
  assert(s.begin() && formats == 1 && writes == 1);
  assert(s.begin() && formats == 1 && writes == 1);
  for (size_t location : {size_t(0), flash.size()/2, flash.size()-1}) {
    resetFlash();
    flash[location] = 0xfe;
    assert(!s.begin() && !formats && !writes);
  }
  resetFlash(); readable = false; assert(!s.begin() && !formats && !writes);
  resetFlash(); present = false; assert(!s.begin() && !formats && !writes);
  resetFlash(); partition.encrypted = true; assert(!s.begin() && !formats && !writes);
  resetFlash(); defaultsWritable = false; assert(!s.begin());
#endif
  resetFlash(); formatted = true;
  assert(!s.begin() && !formats && !writes);
  backup = true; assert(s.begin() && !formats && !writes);
  primary = true; assert(s.begin() && !formats && !writes);
}
