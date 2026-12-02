#pragma once
#include <stdint.h>

#define NODE_FLAG_ACTIVE       0x01
#define NODE_FLAG_ADMIN_DIRTY  0x04
#define NODE_FLAG_DISCOVERING  0x10

namespace NodeMembership {
// Keep a provisional slot for the pairing reply and driver peer cleanup.
// Only a heartbeat (or a separately declared scan-only external Node) joins.
inline bool observe(uint8_t& flags, uint32_t& lastSeen, uint32_t now, bool joined) {
  if (!joined && (flags & NODE_FLAG_ACTIVE)) return false;
  lastSeen = now;
  if (!joined || !(flags & NODE_FLAG_DISCOVERING)) return false;
  flags = (flags & ~NODE_FLAG_DISCOVERING) | NODE_FLAG_ACTIVE | NODE_FLAG_ADMIN_DIRTY;
  return true;
}
}
