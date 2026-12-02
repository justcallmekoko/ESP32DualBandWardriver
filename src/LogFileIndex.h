#pragma once
#include <cstdint>
#include <cstring>

inline bool validRootLogName(const char* path) {
  if (!path || *path++ != '/') return false;
  const char* start = path;
  while ((*path >= 'A' && *path <= 'Z') || (*path >= 'a' && *path <= 'z') ||
         (*path >= '0' && *path <= '9') || *path == '_' || *path == '-' || *path == '+') ++path;
  return path != start && !std::strcmp(path, ".log");
}

// Search for an available suffix. Deleted files can leave holes, so keep a
// known free upper endpoint even when the occupied indices are sparse.
template<class Exists>
bool availableLogIndex(Exists exists, uint32_t& index) {
  if (!exists(0)) {
    index = 0;
    return true;
  }
  uint32_t occupied = 0;
  uint32_t freeIndex = 1;
  while (exists(freeIndex)) {
    if (freeIndex == UINT32_MAX) return false;
    occupied = freeIndex;
    freeIndex = freeIndex > UINT32_MAX / 2 ? UINT32_MAX : freeIndex * 2;
  }
  while (freeIndex - occupied > 1) {
    const uint32_t middle = occupied + (freeIndex - occupied) / 2;
    if (exists(middle)) occupied = middle;
    else freeIndex = middle;
  }
  index = freeIndex;
  return true;
}
