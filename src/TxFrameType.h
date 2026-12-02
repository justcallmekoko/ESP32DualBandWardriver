#pragma once
#include <stddef.h>
#include <stdint.h>

// Plaintext ESP-NOW action-frame layout; unknown/protected frames stay type 0.
constexpr uint8_t wardriverTxType(const uint8_t* frame, size_t size) {
  if (!frame || size < 44 || (frame[0] & 0xfc) != 0xd0 || (frame[1] & 0xc3)) return 0;
  if (frame[24] != 127 || frame[25] != 0x18 || frame[26] != 0xfe || frame[27] != 0x34) return 0;
  if (frame[32] != 221 || frame[33] < 10 || size_t(34 + frame[33]) > size) return 0;
  if (frame[34] != 0x18 || frame[35] != 0xfe || frame[36] != 0x34 || frame[37] != 4) return 0;
  const uint8_t version = frame[38] & 0x0f;
  if ((version != 1 && version != 2) || (frame[38] & 0xf0)) return 0;
  if (frame[39] != 'E' || frame[40] != 'N' || frame[41] != 'O' || frame[42] != 'W') return 0;
  return frame[43] >= 1 && frame[43] <= 6 ? frame[43] : 0;
}

constexpr bool txFrameTypeSelfTest() {
  uint8_t frame[44] = {};
  frame[0] = 0xd0;
  frame[24] = 127;
  frame[25] = frame[34] = 0x18;
  frame[26] = frame[35] = 0xfe;
  frame[27] = frame[36] = 0x34;
  frame[32] = 221; frame[33] = 10; frame[37] = 4; frame[38] = 1;
  frame[39] = 'E'; frame[40] = 'N'; frame[41] = 'O'; frame[42] = 'W';
  for (uint8_t type = 1; type <= 6; ++type) {
    frame[43] = type;
    if (wardriverTxType(frame, sizeof(frame)) != type) return false;
  }
  for (size_t size = 0; size < sizeof(frame); ++size)
    if (wardriverTxType(frame, size)) return false;
  if (wardriverTxType(nullptr, sizeof(frame))) return false;
  frame[38] = 2;
  if (wardriverTxType(frame, sizeof(frame)) != 6) return false;
  frame[1] = 0x40;
  if (wardriverTxType(frame, sizeof(frame))) return false;
  frame[1] = 0;
  frame[33] = 11;
  if (wardriverTxType(frame, sizeof(frame))) return false;
  frame[33] = 10;
  frame[39] = 'X';
  if (wardriverTxType(frame, sizeof(frame))) return false;
  frame[39] = 'E'; frame[43] = 7;
  return wardriverTxType(frame, sizeof(frame)) == 0;
}
static_assert(txFrameTypeSelfTest(), "Bounded TX frame classification");

constexpr uint32_t wardriverFailedTextCounter(const uint8_t* frame, size_t size) {
  if (wardriverTxType(frame, size) != 4 || frame[33] < 14 || size < 48) return 0;
  return uint32_t(frame[44]) | (uint32_t(frame[45]) << 8) |
         (uint32_t(frame[46]) << 16) | (uint32_t(frame[47]) << 24);
}

constexpr bool failedTextCounterSelfTest() {
  uint8_t frame[48] = {};
  frame[0] = 0xd0; frame[24] = 127;
  frame[25] = frame[34] = 0x18; frame[26] = frame[35] = 0xfe;
  frame[27] = frame[36] = 0x34;
  frame[32] = 221; frame[33] = 14; frame[37] = 4; frame[38] = 1;
  frame[39] = 'E'; frame[40] = 'N'; frame[41] = 'O'; frame[42] = 'W'; frame[43] = 4;
  frame[44] = 0x78; frame[45] = 0x56; frame[46] = 0x34; frame[47] = 0x12;
  if (wardriverFailedTextCounter(frame, sizeof(frame)) != 0x12345678) return false;
  if (wardriverFailedTextCounter(frame, 47)) return false;
  frame[43] = 3;
  if (wardriverFailedTextCounter(frame, sizeof(frame))) return false;
  frame[43] = 4; frame[1] = 0x40;
  return wardriverFailedTextCounter(frame, sizeof(frame)) == 0;
}
static_assert(failedTextCounterSelfTest(), "Reject unrelated and protected failure notices");
