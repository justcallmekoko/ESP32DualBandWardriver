#include "NodeMembership.h"
#include <cassert>
#include <initializer_list>

int main() {
  uint8_t flags = NODE_FLAG_DISCOVERING;
  uint32_t last = 0;
  for (uint32_t t : {1u, 1000u, 57000u}) {
    assert(!NodeMembership::observe(flags, last, t, false));
    assert(last == t && flags == NODE_FLAG_DISCOVERING);
  }
  constexpr uint8_t encrypted = 0x02;
  flags |= encrypted;
  assert(NodeMembership::observe(flags, last, 58000, true));
  assert(last == 58000 && flags == (NODE_FLAG_ACTIVE | NODE_FLAG_ADMIN_DIRTY | encrypted));
  flags &= ~NODE_FLAG_ADMIN_DIRTY;
  assert(!NodeMembership::observe(flags, last, 59500, false));
  assert(last == 58000 && flags == (NODE_FLAG_ACTIVE | encrypted));
  assert(!NodeMembership::observe(flags, last, 60000, true));
  assert(last == 60000 && flags == (NODE_FLAG_ACTIVE | encrypted));
  flags = NODE_FLAG_DISCOVERING;
  assert(NodeMembership::observe(flags, last, 0, true));
  assert(last == 0 && flags == (NODE_FLAG_ACTIVE | NODE_FLAG_ADMIN_DIRTY));
}
