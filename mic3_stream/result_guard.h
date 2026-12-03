#pragma once
#include <stdint.h>

namespace soundcap {
struct ResultState { int16_t angle = -1; uint8_t conf = 0; uint32_t seq = 0, ms = 0, count = 0, rttMs = 0; };
// Sequence arithmetic must remain correct when the uint32 counter wraps.
inline bool resultFresh(uint32_t seq, uint32_t sent, uint32_t minimum,
                        bool havePrevious, uint32_t previous, uint32_t maxLag) {
  if ((int32_t)(sent - seq) < 0 || sent - seq > maxLag) return false;
  if ((int32_t)(seq - minimum) < 0) return false;
  return !havePrevious || (int32_t)(seq - previous) > 0;
}
inline bool resultValueValid(int angle, unsigned confidence) {
  return angle >= -2 && angle < 360 && confidence <= 100 && (angle < 0 || confidence >= 25);
}
}  // namespace soundcap
