#include "WigleUploadReader.h"
#include <cassert>
#include <string>

struct MemoryFile {
  std::string data;
  size_t pos = 0;
  size_t read(uint8_t* out, size_t count) {
    count = std::min(count, data.size() - pos);
    data.copy(reinterpret_cast<char*>(out), count, pos);
    pos += count;
    return count;
  }
  bool seek(size_t at) { pos = at; return true; }
};

static void check(const std::string& input, bool wigle, const std::string& output) {
  MemoryFile file{input};
  WigleUploadReader<MemoryFile> reader(file);
  uint32_t length = input.size();
  assert(reader.prepare(wigle, length) && length == output.size());
  for (size_t chunk : {1, 25, 1024}) {
    assert(reader.rewind());
    std::string result;
    uint8_t block[1024];
    while (size_t n = reader.read(block, chunk)) result.append(reinterpret_cast<char*>(block), n);
    assert(result == output && file.data == input);
  }
}

int main() {
  const std::string fixed = WIGLE_CSV_PREHEADER("v2.5.1", "Test");
  const std::string old = fixed.substr(0, fixed.find(WIGLE_EARTH_FIELDS));
  for (const std::string nl : {"\n", "\r\n"}) {
    for (const std::string rows : {"", "an observation\n"}) {
      const std::string tail = nl + WIGLE_CSV_COLUMNS + nl + rows;
      check(old + tail, true, fixed + tail);
      check(fixed + tail, true, fixed + tail);
      check(old + tail, false, old + tail);
    }
  }
  check("", true, "");
  check(old, true, old);
  check(old + "\nMAC,SSID\n", true, old + "\nMAC,SSID\n");
}
