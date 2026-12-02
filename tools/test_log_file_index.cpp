#include "LogFileIndex.h"
#include <cassert>
#include <initializer_list>

int main() {
  for (uint32_t count : {0u, 1u, 64u, 230u, 8192u, UINT32_MAX}) {
    unsigned probes = 0;
    uint32_t selected = 0;
    assert(availableLogIndex([&](uint32_t i) { ++probes; return i < count; }, selected));
    assert(selected == count && probes <= 65);
    if (count == 230) assert(probes <= 18);
  }
  uint32_t selected;
  for (unsigned mask = 0; mask < 256; ++mask) {
    auto occupied = [&](uint32_t i) { return i < 8 && (mask & (1u << i)); };
    assert(availableLogIndex(occupied, selected) && !occupied(selected));
  }
  assert(!availableLogIndex([](uint32_t) { return true; }, selected));
}
