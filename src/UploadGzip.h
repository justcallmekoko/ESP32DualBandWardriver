#pragma once

#include <miniz.h>
#include <stdint.h>

// Both passes read exactly the same source extent. No compressed file is written to SD.
template<class Reader, class Sink>
bool gzipCsv(tdefl_compressor& encoder, uint32_t bytes, Reader read, Sink sink, uint32_t& crc) {
  const uint8_t header[] = {31,139,8,0,0,0,0,0,0,255};
  auto output = [](const void* data, int length, void* context) -> mz_bool {
    return (*static_cast<Sink*>(context))(static_cast<const uint8_t*>(data), size_t(length));
  };
  if (tdefl_init(&encoder, output, &sink, 64) != TDEFL_STATUS_OKAY ||
      !sink(header, sizeof(header))) return false;
  uint8_t block[1024];
  crc = 0;
  for (uint32_t left = bytes; left;) {
    size_t want = left < sizeof(block) ? left : sizeof(block);
    size_t n = read(block, want);
    if (!n || n > want) return false;
    crc = mz_crc32(crc, block, n);
    if (tdefl_compress_buffer(&encoder, block, n, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY) return false;
    left -= n;
  }
  if (tdefl_compress_buffer(&encoder, nullptr, 0, TDEFL_FINISH) != TDEFL_STATUS_DONE) return false;
  uint8_t trailer[8];
  for (unsigned i = 0; i < 4; ++i) {
    trailer[i] = uint8_t(crc >> (8 * i));
    trailer[4+i] = uint8_t(bytes >> (8 * i));
  }
  return sink(trailer, sizeof(trailer));
}
