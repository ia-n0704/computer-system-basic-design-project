// INMP441 x3 sync test - ESP32-S3 SuperMini
// I2S0 master (Mic A=L, Mic B=R on SD0), I2S1 slave (Mic C=L on SD1)
// Prints levels every ~256ms. Clap near the mics -> prints sample lag A-B, A-C.
#include "driver/i2s_std.h"
#include <math.h>

#define PIN_SD1      8    // Mic C(L)
#define PIN_BCLK     9
#define PIN_BCLK_IN  10   // jumper to 9
#define PIN_WS       11
#define PIN_WS_IN    12   // jumper to 11
#define PIN_SD0      13   // Mic A(L) + Mic B(R)

#define FS        16000
#define N         256          // frames per read
#define CAP_BLK   8            // blocks captured after clap (2048 frames)
#define CAP_N     (N * CAP_BLK)
#define MAX_LAG   40
#define CLAP_TH   0.20f        // peak (0..1 full scale) that triggers capture

i2s_chan_handle_t rx0, rx1;
int32_t buf0[N * 2];
int32_t buf1[N];

float capA[CAP_N], capB[CAP_N], capC[CAP_N];
int capBlk = -1;               // -1 = not capturing
uint32_t lastClapMs = 0;

double sumA, sumB, sumC; float pkA, pkB, pkC; uint32_t cnt, zeroC;
uint32_t lastPrint = 0;

static i2s_std_config_t makeCfg(int bclk, int ws, int din, i2s_std_slot_mask_t mask, i2s_slot_mode_t mode) {
  i2s_std_config_t c = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(FS),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, mode),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED, .bclk = (gpio_num_t)bclk, .ws = (gpio_num_t)ws,
      .dout = I2S_GPIO_UNUSED, .din = (gpio_num_t)din,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  c.slot_cfg.slot_mask = mask;
  return c;
}

static float db(double sumsq, uint32_t n) {
  double rms = sqrt(sumsq / (n ? n : 1));
  return rms > 1e-9 ? 20.0f * log10f((float)rms) : -200.0f;
}

static void removeMean(float *x, int n) {
  double m = 0; for (int i = 0; i < n; i++) m += x[i];
  m /= n; for (int i = 0; i < n; i++) x[i] -= m;
}

// returns lag (samples) where y best matches x: positive = y is later than x
static int xcorrLag(const float *x, const float *y, int n, float *bestNorm) {
  double ex = 0, ey = 0;
  for (int i = 0; i < n; i++) { ex += x[i] * x[i]; ey += y[i] * y[i]; }
  double best = -1e30; int bestLag = 0;
  for (int lag = -MAX_LAG; lag <= MAX_LAG; lag++) {
    double s = 0;
    for (int i = MAX_LAG; i < n - MAX_LAG; i++) s += x[i] * y[i + lag];
    if (s > best) { best = s; bestLag = lag; }
  }
  *bestNorm = (float)(best / sqrt(ex * ey + 1e-30));
  return bestLag;
}

void setup() {
  Serial.begin(921600);
  delay(500);
  Serial.println("\n[mic3_test] start");

  i2s_chan_config_t cc1 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
  cc1.dma_frame_num = N;
  ESP_ERROR_CHECK(i2s_new_channel(&cc1, NULL, &rx1));
  i2s_std_config_t s1 = makeCfg(PIN_BCLK_IN, PIN_WS_IN, PIN_SD1, I2S_STD_SLOT_LEFT, I2S_SLOT_MODE_MONO);
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx1, &s1));

  i2s_chan_config_t cc0 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc0.dma_frame_num = N;
  ESP_ERROR_CHECK(i2s_new_channel(&cc0, NULL, &rx0));
  i2s_std_config_t s0 = makeCfg(PIN_BCLK, PIN_WS, PIN_SD0, I2S_STD_SLOT_BOTH, I2S_SLOT_MODE_STEREO);
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx0, &s0));

  ESP_ERROR_CHECK(i2s_channel_enable(rx1));   // slave first
  ESP_ERROR_CHECK(i2s_channel_enable(rx0));

  // discard startup (~100ms)
  size_t r;
  for (int i = 0; i < 7; i++) {
    i2s_channel_read(rx0, buf0, sizeof(buf0), &r, portMAX_DELAY);
    i2s_channel_read(rx1, buf1, sizeof(buf1), &r, portMAX_DELAY);
  }
  Serial.println("[mic3_test] running. Levels in dBFS. Clap near mics for sync check.");
}

void loop() {
  size_t r0 = 0, r1 = 0;
  i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, portMAX_DELAY);
  i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, portMAX_DELAY);
  int n = min((int)(r0 / 8), (int)(r1 / 4));

  float blkPk = 0;
  for (int i = 0; i < n; i++) {
    float a = (buf0[2 * i] >> 8) / 8388608.0f;
    float b = (buf0[2 * i + 1] >> 8) / 8388608.0f;
    float c = (buf1[i] >> 8) / 8388608.0f;
    sumA += a * a; sumB += b * b; sumC += c * c;
    pkA = fmaxf(pkA, fabsf(a)); pkB = fmaxf(pkB, fabsf(b)); pkC = fmaxf(pkC, fabsf(c));
    if (buf1[i] == 0) zeroC++;
    blkPk = fmaxf(blkPk, fabsf(a));
    if (capBlk >= 0) {
      int k = capBlk * N + i;
      if (k < CAP_N) { capA[k] = a; capB[k] = b; capC[k] = c; }
    }
  }
  cnt += n;

  if (capBlk >= 0) {
    if (++capBlk >= CAP_BLK) {
      capBlk = -1;
      removeMean(capA, CAP_N); removeMean(capB, CAP_N); removeMean(capC, CAP_N);
      float nb, nc;
      int lb = xcorrLag(capA, capB, CAP_N, &nb);
      int lc = xcorrLag(capA, capC, CAP_N, &nc);
      Serial.printf(">> CLAP  lag A->B: %+d smp (corr %.2f)   lag A->C: %+d smp (corr %.2f)\n", lb, nb, lc, nc);
    }
  } else if (blkPk > CLAP_TH && millis() - lastClapMs > 1500) {
    lastClapMs = millis();
    capBlk = 0;
    // current block becomes block 0
    for (int i = 0; i < n; i++) {
      capA[i] = (buf0[2 * i] >> 8) / 8388608.0f;
      capB[i] = (buf0[2 * i + 1] >> 8) / 8388608.0f;
      capC[i] = (buf1[i] >> 8) / 8388608.0f;
    }
    capBlk = 1;
  }

  if (millis() - lastPrint >= 256) {
    lastPrint = millis();
    Serial.printf("A %6.1f dB pk %.3f | B %6.1f dB pk %.3f | C %6.1f dB pk %.3f | C zeros %lu/%lu\n",
                  db(sumA, cnt), pkA, db(sumB, cnt), pkB, db(sumC, cnt), pkC,
                  (unsigned long)zeroC, (unsigned long)cnt);
    sumA = sumB = sumC = 0; pkA = pkB = pkC = 0; cnt = 0; zeroC = 0;
  }
}
