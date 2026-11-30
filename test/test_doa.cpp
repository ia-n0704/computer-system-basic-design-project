// c++ -std=c++17 -O2 -Wall test/test_doa.cpp -o /tmp/test_doa && /tmp/test_doa
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include "../firmware/sound_compass/doa.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static double rnd() { return (rand() + 0.5) / (RAND_MAX + 1.0); }
static double gauss() { return sqrt(-2 * log(rnd())) * cos(2 * M_PI * rnd()); }

static float A[N_FFT], B[N_FFT];
static void synth(double dt, double snr) {  // A 가 dt 초 늦음
  const int M = 60; double f[M], p[M], g = sqrt(M / 2.0) * pow(10, -snr / 20);
  for (int m = 0; m < M; m++) { f[m] = 300 + rnd() * 5700; p[m] = 2 * M_PI * rnd(); }
  for (int i = 0; i < N_FFT; i++) {
    double a = 0, b = 0, t = (double)i / FS;
    for (int m = 0; m < M; m++) { a += cos(2*M_PI*f[m]*(t-dt)+p[m]); b += cos(2*M_PI*f[m]*t+p[m]); }
    A[i] = a + g * gauss(); B[i] = b + g * gauss();
  }
}

int main() {
  srand(1);
  // 각도 함수: 경계와 범위 밖
  CHECK(doa::angleFromDt(0) == 0);
  CHECK(fabs(doa::angleFromDt(0.5f * MIC_DISTANCE / SOUND_SPEED) - 30) < 0.01);
  CHECK(doa::angleFromDt(1) == 90 || fabs(doa::angleFromDt(1) - 90) < 1e-3);
  CHECK(fabs(doa::angleFromDt(-1) + 90) < 1e-3);
  CHECK(doa::maxLag(MIC_DISTANCE) >= MIC_DISTANCE * FS / SOUND_SPEED);
  float prev = -91;
  for (int i = -20000; i <= 20000; i++) {
    float a = doa::angleFromDt(i * 1e-4f * MIC_DISTANCE / SOUND_SPEED);
    CHECK(std::isfinite(a) && fabsf(a) <= 90.001f && a >= prev);
    prev = a;
  }
  CHECK(doa::mergeFrontBack(30, false) == 30);
  CHECK(doa::mergeFrontBack(30, true) == 150);
  CHECK(doa::mergeFrontBack(-30, true) == -150);
  // 지연 추정 + 각도
  int n = 0, side = 0; double err = 0;
  for (int d = -90; d <= 90; d += 5) for (int r = 0; r < 20; r++) {
    synth(MIC_DISTANCE * sin(d * M_PI / 180) / SOUND_SPEED, 10);
    doa::Lag l = doa::estimateLag(A, B, doa::maxLag(MIC_DISTANCE));
    float a = doa::angleFromDt((float)l.lag / FS);
    CHECK(std::isfinite(a));
    if (abs(d) <= 60) { err += fabs(a - d); n++; }
    if (abs(d) >= 15) side += (a > 0) != (d > 0);
  }
  printf("MAE(|angle|<=60) = %.2f deg, wrong side = %d\n", err / n, side);
  CHECK(err / n < 3 && side == 0);
  // 같은 신호는 신뢰도 1, 무관한 잡음은 낮다
  synth(0, 60); CHECK(doa::estimateLag(A, A, 14).conf > 0.9);
  double mx = 0; for (int r = 0; r < 200; r++) { for (int i = 0; i < N_FFT; i++) { A[i] = gauss(); B[i] = gauss(); }
    mx = fmax(mx, doa::estimateLag(A, B, 14).conf); }
  printf("max conf on independent noise = %.3f\n", mx);
  printf(fails ? "%d FAILED\n" : "ALL PASS\n", fails);
  return fails != 0;
}
