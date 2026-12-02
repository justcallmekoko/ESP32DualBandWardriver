#pragma once
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
struct MetricsSerialStub {
  int available = 112;
  unsigned writes = 0;
  std::string output;
  int availableForWrite() const { return available; }
  size_t write(const uint8_t* bytes, size_t length) {
    assert(length <= size_t(available));
    ++writes;
    output.append(reinterpret_cast<const char*>(bytes), length);
    return length;
  }
};
extern MetricsSerialStub Serial;
