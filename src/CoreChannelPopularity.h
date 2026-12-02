#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "WigleFormat.h"

// Ordered by band and channel. The Core receives Wi-Fi reports on its main loop.
class CoreChannelPopularity {
public:
  void reset(const uint8_t* scanChannels, size_t count) {
    size_ = 0;
    for (size_t i = 0; i < count; ++i) {
      if (wigleFrequencyMHz(scanChannels[i])) addChannel(scanChannels[i], false);
    }
  }

  void observe(int channel, bool sixGHz) {
    if (channel < 1 || channel > 233) return;
    if (!(sixGHz ? wigle6GHzFrequencyMHz(channel) : wigleFrequencyMHz(channel))) return;
    const size_t index = addChannel(channel, sixGHz);
    if (hits_[index] < UINT32_MAX) ++hits_[index];
  }

  size_t size() const { return size_; }
  uint8_t channel(size_t i) const { return i < size_ ? keys_[i] & 0xff : 0; }
  bool sixGHz(size_t i) const { return i < size_ && keys_[i] >= 256; }
  uint32_t hits(size_t i) const { return i < size_ ? hits_[i] : 0; }

private:
  // All channel values accepted by WigleFormat, including overlapping 6 GHz numbers.
  static constexpr size_t capacity = 14 + (177 - 32 + 1) + 59;
  uint16_t keys_[capacity] = {};
  uint32_t hits_[capacity] = {};
  size_t size_ = 0;

  size_t addChannel(uint16_t channel, bool sixGHz) {
    const uint16_t key = channel + (sixGHz ? 256 : 0);
    size_t i = 0;
    while (i < size_ && keys_[i] < key) ++i;
    if (i == size_ || keys_[i] != key) {
      memmove(keys_ + i + 1, keys_ + i, (size_ - i) * sizeof(keys_[0]));
      memmove(hits_ + i + 1, hits_ + i, (size_ - i) * sizeof(hits_[0]));
      keys_[i] = key;
      hits_[i] = 0;
      ++size_;
    }
    return i;
  }
};
