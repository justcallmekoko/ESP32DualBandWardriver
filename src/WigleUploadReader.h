#pragma once

#include "WigleFormat.h"
#include <algorithm>
#include <cstring>

// Insert the missing metadata into the upload stream of an existing JCMK log.
// Only recognize files with the current data-column layout. The SD file stays intact.
template<class FileType> class WigleUploadReader {
  FileType& file;
  size_t insertAt = 0;
  uint32_t offset = 0;
  static constexpr size_t extra = sizeof(WIGLE_EARTH_FIELDS) - 1;

public:
  explicit WigleUploadReader(FileType& source) : file(source) {}

  bool prepare(bool wigle, uint32_t& size) {
    if (!wigle) return true;
    char headers[512];
    const size_t n = std::min<size_t>(size, sizeof(headers) - 1);
    if (file.read(reinterpret_cast<uint8_t*>(headers), n) != n || !file.seek(0)) return false;
    headers[n] = 0;
    const char prefix[] = "WigleWifi-1.6,appRelease=";
    const char brand[] = ",brand=JustCallMeKoko";
    const char* line = std::strchr(headers, '\n');
    if (!line || std::strncmp(headers, prefix, sizeof(prefix) - 1)) return true;
    const char* end = line;
    if (end > headers && end[-1] == '\r') --end;
    const size_t len = end - headers;
    if (len < sizeof(brand) - 1 || std::memcmp(end - (sizeof(brand) - 1), brand, sizeof(brand) - 1) ||
        std::strncmp(line + 1, WIGLE_CSV_COLUMNS, sizeof(WIGLE_CSV_COLUMNS) - 1)) return true;
    const char terminator = line[sizeof(WIGLE_CSV_COLUMNS)];
    if (terminator != '\r' && terminator != '\n') return true;
    if (size > UINT32_MAX - extra) return false;
    insertAt = len;
    size += extra;
    return true;
  }

  bool rewind() { offset = 0; return file.seek(0); }

  size_t read(uint8_t* out, size_t count) {
    if (insertAt && offset < insertAt) count = std::min<size_t>(count, insertAt - offset);
    else if (insertAt && offset - insertAt < extra) {
      const size_t at = offset - insertAt;
      count = std::min(count, extra - at);
      std::memcpy(out, &WIGLE_EARTH_FIELDS[at], count);
      offset += count;
      return count;
    }
    const size_t n = file.read(out, count);
    if (n > count) return 0;
    offset += n;
    return n;
  }
};
