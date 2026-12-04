#pragma once
#include <math.h>
#include <stdint.h>

namespace soundcap {
constexpr int kDirectionPixels = 41;

struct LedFrame {
  float mirror = -1.0f;
  int lit[5] = {};
  uint8_t level[5] = {};
  int n = 0;
  bool red = false;
};

inline bool micAnglesFromTriangle(float ab, float bc, float ca, float (&angles)[3]) {
  angles[0] = angles[1] = angles[2] = 0;
  if (!isfinite(ab) || !isfinite(bc) || !isfinite(ca) ||
      ab <= 0 || bc <= 0 || ca <= 0 || ab + bc <= ca || ab + ca <= bc || bc + ca <= ab)
    return false;
  const float x[3] = {0, ab, (ab * ab + ca * ca - bc * bc) / (2 * ab)};
  const float heightSquared = ca * ca - x[2] * x[2];
  if (!isfinite(heightSquared) || heightSquared <= 0) return false;
  const float y[3] = {0, 0, sqrtf(heightSquared)};
  const float gx = (x[0] + x[1] + x[2]) / 3, gy = y[2] / 3;
  const float rot = atan2f(-gy, -gx);
  for (int m = 1; m < 3; ++m) {
    const float deg = (atan2f(y[m] - gy, x[m] - gx) - rot) * 180.0f / 3.14159265358979323846f;
    angles[m] = fmodf(deg + 360.0f, 360.0f);
  }
  return isfinite(angles[1]) && isfinite(angles[2]) &&
         angles[1] > 0 && angles[1] < angles[2] && angles[2] < 360;
}

// Input angles are protocol values in [0, 360), not values to wrap. In particular,
// -1/-2, NaN and infinity must never reach lroundf() or a pixel index conversion.
inline LedFrame directionFrame(float angle, float aB, float aC, int rearMode) {
  LedFrame frame;
  if (!isfinite(angle) || angle < 0 || angle >= 360 ||
      !isfinite(aB) || !isfinite(aC) || aB <= 0 || aB >= aC || aC >= 360 ||
      rearMode < 0 || rearMode > 2) return frame;
  frame.red = angle > aC;
  if (frame.red && rearMode != 1) {
    frame.lit[0] = rearMode == 2 ? 20 : (angle < (aC + 360) / 2 ? 40 : 0);
    frame.level[0] = 60;
    frame.n = 1;
    return frame;
  }
  if (frame.red) {
    // Reflect front/back about the left-right axis, with Mic B facing forward.
    angle = fmodf(2 * aB + 180 - angle + 720, 360);
    // A changed/asymmetric geometry may reflect outside the populated LED arc.
    // Fail dark instead of extrapolating to an out-of-range LED position.
    if (angle < 0 || angle > aC) return frame;
    frame.mirror = angle;
  }
  const float pos = angle <= aB ? 20 * angle / aB : 20 + 20 * (angle - aB) / (aC - aB);
  const int centre = static_cast<int>(lroundf(pos));
  for (int offset = -2; offset <= 2; ++offset) {
    const int pixel = centre + offset;
    if (pixel < 0 || pixel >= kDirectionPixels) continue;
    frame.lit[frame.n] = pixel;
    frame.level[frame.n++] = offset == 0 ? 80 : (offset == -1 || offset == 1 ? 20 : 4);
  }
  return frame;
}

// Clear every channel, including RGBW's white byte, before changing direction.
template <class Strip>
inline void renderDirection(Strip &strip, const LedFrame &frame) {
  strip.clear();
  for (int i = 0; i < frame.n; ++i)
    strip.setPixelColor(frame.lit[i], frame.red ? frame.level[i] : 0,
                        frame.red ? 0 : frame.level[i], 0, 0);
}

// Clear using BOTH frame lengths: e.g. interrupting a 164-byte RGBW test with a
// 123-byte RGB frame must not leave the physical strip's tail latched white.
template <class Strip, class Format>
inline void resetPixelFormat(Strip &strip, Format format) {
  strip.clear();
  strip.show();
  strip.updateType(format);
  strip.clear();
  strip.show();
}
}  // namespace soundcap
