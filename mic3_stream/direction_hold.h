#pragma once
#include "result_guard.h"

namespace soundcap {
// Loop-owned state; it keeps advancing while a manual LED test owns the strip.
struct DirectionHold {
  int angle = -1;
  uint32_t lastHit = 0, sequence = 0, seenCount = 0;

  void update(const ResultState &result, uint32_t now, bool audioFault,
              uint32_t minimumSequence, uint32_t holdMs, uint32_t maxResultAgeMs) {
    if (result.count != seenCount) {
      seenCount = result.count;
      if (result.angle == -2) angle = -1;
      else if (result.angle >= 0 && resultValueValid(result.angle, result.conf) &&
               !audioFault && now - result.ms <= maxResultAgeMs &&
               static_cast<int32_t>(result.seq - minimumSequence) >= 0) {
        angle = result.angle;
        lastHit = result.ms;  // processing a delayed reply must not extend its hold
        sequence = result.seq;
      }
      // -1 (silence) keeps the last detection until its original hold expires.
    }
    if (angle >= 0 && (audioFault || now - lastHit >= holdMs ||
                      static_cast<int32_t>(sequence - minimumSequence) < 0))
      angle = -1;
  }
};
}  // namespace soundcap
