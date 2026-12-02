#pragma once
#include <cerrno>
#include <cstdio>
#include <unistd.h>

namespace SettingsStorage {
// Caller validates the current settings and candidate JSON before publishing.
// A retained backup supports startup recovery; directory metadata power-loss
// atomicity is not promised by this checked file-level transaction.
inline bool commitRoleSettings(const char* live, const char* temporary,
                               const char* backup, const char* candidate, size_t length) {
  if (!candidate || !length) return false;
  FILE* current = std::fopen(live, "rb");
  if (!current) return false;
  if (std::fclose(current) != 0) return false;
  FILE* output = std::fopen(temporary, "wb");
  if (!output) return false;
  bool written = std::fwrite(candidate, 1, length, output) == length;
  if (std::fflush(output) != 0) written = false;
  if (fsync(fileno(output)) != 0) written = false;
  if (std::fclose(output) != 0) written = false;
  if (!written) return false;

  FILE* verify = std::fopen(temporary, "rb");
  if (!verify) return false;
  bool exact = true;
  for (size_t i = 0; i < length; ++i)
    if (std::fgetc(verify) != static_cast<unsigned char>(candidate[i])) { exact = false; break; }
  if (exact && std::fgetc(verify) != EOF) exact = false;
  if (std::ferror(verify)) exact = false;
  if (std::fclose(verify) != 0) exact = false;
  if (!exact) return false;

  if (std::remove(backup) != 0 && errno != ENOENT) return false;
  if (std::rename(live, backup) != 0) return false;
  if (std::rename(temporary, live) != 0) {
    // If restoration also fails, startup must read the validated backup.
    std::rename(backup, live);
    return false;
  }
  return true;
}
}
