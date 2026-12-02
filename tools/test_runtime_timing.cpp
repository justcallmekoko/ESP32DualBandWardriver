#include "../src/RuntimeTiming.h"
#include <cassert>
int main() {
  RuntimeTiming::Summary s;
  s.add(0); s.add(9999); s.add(10000); s.add(30000);
  assert(s.samples == 4 && s.total == 49999 && s.maximum == 30000 && s.over10ms == 2);
  const uint32_t started = 0xfffffff0U, ended = 0x20;
  s.add(uint32_t(ended - started));
  assert(s.total == 50047 && s.samples == 5);
  s.add(0xffffffffU); s.add(0xffffffffU);
  assert(s.total == 8589984637ULL && s.maximum == 0xffffffffU);
}
