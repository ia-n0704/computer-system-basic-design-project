// 방향 계산. Arduino 에 의존하지 않아 PC 에서도 테스트한다(test/test_doa.cpp).
#pragma once
#include <math.h>
#include "config.h"

namespace doa {

constexpr float kPi = 3.14159265358979f;

// 물리적으로 가능한 최대 지연(샘플), 올림
constexpr int ceilPos(float x) { return (int)x + ((float)(int)x < x ? 1 : 0); }
constexpr int maxLag(float d) { return ceilPos(d * FS / SOUND_SPEED); }

// 도착 시간차(초) -> 방향 각도(도, -90~+90)
// 정수 지연 반올림·잡음 때문에 입력이 [-1, 1] 을 넘을 수 있어 정의역으로 제한한다.
inline float angleFromDt(float dt, float d = MIC_DISTANCE) {
  float x = dt * SOUND_SPEED / d;
  if (x > 1.0f) x = 1.0f;
  if (x < -1.0f) x = -1.0f;
  return asinf(x) * 180.0f / kPi;
}

// 앞쪽 기준 각도 + 앞/뒤 -> -180~+180
inline float mergeFrontBack(float angle, bool back) {
  if (!back) return angle;
  return angle >= 0 ? 180.0f - angle : -180.0f - angle;
}

inline void fft(float* re, float* im, bool inv) {
  static float cs[N_FFT / 2], sn[N_FFT / 2];
  static bool ready = false;
  if (!ready) {
    for (int i = 0; i < N_FFT / 2; i++) {
      cs[i] = cosf(2 * kPi * i / N_FFT);
      sn[i] = sinf(2 * kPi * i / N_FFT);
    }
    ready = true;
  }
  for (int i = 1, j = 0; i < N_FFT; i++) {
    int bit = N_FFT >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      float t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  for (int len = 2; len <= N_FFT; len <<= 1) {
    const int half = len / 2, step = N_FFT / len;
    for (int i = 0; i < N_FFT; i += len) {
      for (int k = 0; k < half; k++) {
        const float c = cs[k * step], s = inv ? sn[k * step] : -sn[k * step];
        const int p = i + k, q = p + half;
        const float vr = re[q] * c - im[q] * s, vi = re[q] * s + im[q] * c;
        re[q] = re[p] - vr; im[q] = im[p] - vi;
        re[p] += vr; im[p] += vi;
      }
    }
  }
  if (inv) for (int i = 0; i < N_FFT; i++) { re[i] /= N_FFT; im[i] /= N_FFT; }
}

struct Lag { int lag; float conf; };

// GCC-PHAT. lag > 0 이면 A 가 B 보다 늦게 도착(소리가 B 쪽). a, b 는 시간 신호이고
// 스펙트럼을 ar/ai/br/bi 에 만든다.
inline Lag estimateLag(const float* a, const float* b, int limit) {
  static float ar[N_FFT], ai[N_FFT], br[N_FFT], bi[N_FFT];
  const int lo = BAND_LO_HZ * N_FFT / FS, hi = BAND_HI_HZ * N_FFT / FS;
  for (int i = 0; i < N_FFT; i++) { ar[i] = a[i]; br[i] = b[i]; ai[i] = bi[i] = 0; }
  fft(ar, ai, false);
  fft(br, bi, false);
  int used = 0;
  for (int k = 0; k < N_FFT; k++) {
    const int f = (k <= N_FFT / 2) ? k : N_FFT - k;
    if (f < lo || f > hi) { ar[k] = 0; ai[k] = 0; continue; }
    const float xr = ar[k] * br[k] + ai[k] * bi[k];
    const float xi = ai[k] * br[k] - ar[k] * bi[k];
    const float mag = sqrtf(xr * xr + xi * xi) + 1e-9f;
    ar[k] = xr / mag; ai[k] = xi / mag;
    used++;
  }
  fft(ar, ai, true);
  Lag r = {0, -1e30f};
  for (int lag = -limit; lag <= limit; lag++) {
    const float v = ar[(lag + N_FFT) % N_FFT];
    if (v > r.conf) { r.conf = v; r.lag = lag; }
  }
  r.conf *= (float)N_FFT / used;  // 완전히 같은 신호면 1
  return r;
}

}  // namespace doa
