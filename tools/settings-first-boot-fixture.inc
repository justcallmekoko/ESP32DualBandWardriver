#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#include <map>
#include <string>
#define ARDUINOJSON_EMBEDDED_MODE 1
#define ARDUINOJSON_ENABLE_STD_STRING 1
#include <ArduinoJson.h>

// CONFIG DEFINITIONS
using String = std::string;
const char* FILE_READ = "r";
const char* FILE_WRITE = "w";
std::map<std::string, std::string> files;
struct File {
  std::string* data;
  size_t pos = 0;
  bool shortWrite = false;
  explicit operator bool() const { return data != nullptr; }
  bool isDirectory() const { return false; }
  void flush() {}
  void close() {}
  bool getWriteError() const { return shortWrite; }
  size_t size() const { return data->size(); }
  size_t write(const uint8_t* bytes, size_t n) {
    if (shortWrite) return 0;
    data->append(reinterpret_cast<const char*>(bytes), n);
    return n;
  }
  size_t print(const String& s) { return write(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
  size_t write(uint8_t b) { return write(&b, 1); }
  int read() { return pos < size() ? uint8_t((*data)[pos++]) : -1; }
  size_t readBytes(char* out, size_t n) {
    size_t count = std::min(n, size() - pos);
    memcpy(out, data->data() + pos, count);
    pos += count;
    return count;
  }
};

constexpr int ESP_OK = 0, ESP_PARTITION_TYPE_DATA = 1, ESP_PARTITION_SUBTYPE_DATA_SPIFFS = 0x82;
constexpr int WARN_MSG = 0;
struct Logger { static void log(int, const char*) {} };
struct esp_partition_t { size_t size; bool encrypted; };
esp_partition_t partition;
std::vector<uint8_t> flash;
bool present, readable, formatted, defaultsWritable;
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
  File open(const char* path, const char* mode) {
    if (mode == FILE_WRITE) {
      ++writes;
      files[path].clear();
      return {&files[path], 0, !defaultsWritable};
    }
    auto it = files.find(path);
    return {it == files.end() ? nullptr : &it->second};
  }
  bool rename(const char* from, const char* to) {
    if (!files.count(from) || files.count(to)) return false;
    files[to] = files.at(from);
    files.erase(from);
    return true;
  }
  bool begin(bool autoFormat) { assert(!autoFormat); return formatted; }
  bool format() {
    assert(std::all_of(flash.begin(), flash.end(), [](uint8_t b) { return b == 0xff; }));
    ++formats;
    flash[0] = 0;
    return formatted = true;
  }
} SPIFFS;
namespace fs { using FS = Filesystem; }
struct Settings {
  String json_settings_string;
  template<class T> T saveSetting(String,String);
  bool begin();
  bool loadFile(Filesystem&, const char*);
  bool loadWithBackup(Filesystem&, const char*);
  bool writeFactoryDefaults(Filesystem&);
};

// PRODUCTION STARTUP

void resetFlash() {
  flash.assign(128 * 1024, 0xff);
  partition = {flash.size(), false};
  present = readable = defaultsWritable = true;
  formatted = false;
  files.clear();
  formats = writes = 0;
}
int main() {
  Settings s;
  resetFlash();
#ifdef C5_BENCH_MODE
  assert(!s.begin() && !formats && !writes);
#else
  assert(s.begin() && formats == 1 && writes == 1 && files.size() == 1);
  const auto original = files.at(WIFI_CONFIG);
  assert(original == s.json_settings_string && original.find("t_ssid") != String::npos);
  {
    Settings probe;
    for (const char* old : {"true", "false", "\"D0:00:00:00:00:01\""}) {
      probe.json_settings_string = String(R"({"Settings":[{"name":"core_mac","type":"bool","value":)") + old + R"(},{"name":"m","type":"Int","value":3}]})";
      assert(probe.saveSetting<bool>(CORE_MAC_NAME, String("")));
      DynamicJsonDocument doc(4096);
      assert(!deserializeJson(doc, files.at(WIFI_CONFIG)));
      assert(doc["Settings"][0]["value"].is<const char*>() && doc["Settings"][0]["value"]=="");
      assert(doc["Settings"][0]["type"]=="String" && doc["Settings"][1]["value"]==3);
    }
    probe.json_settings_string=R"({"Settings":[]})";
    assert(probe.saveSetting<bool>(CORE_MAC_NAME, String("D0:00:00:00:00:01")));
    DynamicJsonDocument doc(4096);
    assert(!deserializeJson(doc, files.at(WIFI_CONFIG)) && doc["Settings"][0]["value"]=="D0:00:00:00:00:01");
    files[WIFI_CONFIG]=original; writes=1;
  }
  Settings rebooted;
  assert(rebooted.begin() && rebooted.json_settings_string == original && writes == 1 && formats == 1);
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
  files[WIFI_CONFIG] = "{";
  assert(!s.begin() && files.at(WIFI_CONFIG) == "{" && !formats && !writes);
  const String saved = R"({"Settings":[{"name":"t_ssid","type":"String","value":"saved"}]})";
  files[WIFI_CONFIG ".role.bak"] = saved;
  assert(s.begin() && s.json_settings_string == saved && files.at(WIFI_CONFIG) == "{");
  files[WIFI_CONFIG] = saved;
  assert(s.begin() && !formats && !writes);
}
