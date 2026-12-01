// mic3_doa - 3x INMP441 sound direction finder (ESP32-S3 SuperMini)
//
// Geometry: mics glued on a cap; measured hole-center chords A-B 18, B-C 18, C-A 20.5 cm
//   (D_*_CM). geomInit() builds the triangle (law of cosines), moves the centroid to the
//   origin and prints each mic's angle/radius: A 0 deg, B ~115.7 deg, C ~231.4 deg,
//   r A/C ~11.4 cm, B ~9.9 cm.
//   Output angle 0 = direction of Mic A (from the centroid), increases toward Mic B, then C.
//
// Method: GCC-PHAT on pairs (A,B) (A,C) (B,C) -> fractional-lag correlation
//         -> SRP scan over 360 deg (1 deg steps).
//
// Pre-filter: 2nd-order high-pass (biquad, ~150 Hz) per channel. Level bars, noise floor
//   and GCC-PHAT all use the filtered signal (A/B carry large <200 Hz energy, sd_sweep 2026-12-02).
// I2S0 (A/B) uses bit_shift = false; I2S1 (C) keeps true. See micsBegin().
// Clip watch: share of |raw>>8| >= 8,000,000 per channel; "!! clip A 2.3%" when > 1 %.
//
// Memory: all large buffers are static globals (loop task stack is only 8 KB).
// Overflow: I2S on_recv_q_ovf callback counts dropped DMA buffers; printed in stats.
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include <Adafruit_NeoPixel.h>
#include <math.h>

// ---------------- pins (see mic3_test/MIC3_SETUP.md) ----------------
#define PIN_SD1      8    // Mic C(L)
#define PIN_BCLK     9
#define PIN_BCLK_IN  10   // jumper to 9
#define PIN_WS       11
#define PIN_WS_IN    12   // jumper to 11
#define PIN_SD0      13   // Mic A(L) + Mic B(R)
#define PIN_LED      1
#define USE_LED      1   // 0 = strip off (test: does the strip on B+/B- knock out the mics?)
#define NUM_LED      41   // 0=Mic A, 20=Mic B, 40=Mic C

// ---------------- audio ----------------
#define FS        16000
#define HOP       256          // frames per I2S read (16 ms)
#define NFFT      512          // analysis window (32 ms, 50% overlap)
#define DMA_DESC  8            // 8 x 256 frames = 128 ms of slack before overflow

// ---------------- geometry ----------------
#define SOUND_C   343.0f
// measured straight-line distances between mic hole centers (mics glued on the cap, 2026-12-02)
#define D_AB_CM   18.0f
#define D_BC_CM   18.0f
#define D_CA_CM   20.5f
#define D_MAX_CM  (D_AB_CM > D_BC_CM ? (D_AB_CM > D_CA_CM ? D_AB_CM : D_CA_CM) \
                                     : (D_BC_CM > D_CA_CM ? D_BC_CM : D_CA_CM))

// ---------------- DOA params ----------------
#define F_LO      200.0f       // Hz, band used for GCC-PHAT
#define F_HI      4000.0f
#define LAG_STEP  0.25f
// lag search range = longest chord delay + LAG_MARGIN, rounded up to a LAG_STEP multiple so
// that lag 0 sits on the grid (20.5 cm -> 9.56 + 2 = 11.56 -> 11.75 samples, NLAG 95).
// Margin 2 (was 1): claps from the A and C sides gave A-C lags of 10.0..10.75 on the cap,
// above the straight-line 9.56, and 10.75 was the old range edge, so the true lag may be
// larger (sound bending around the cap). 2026-12-02.
#define LAG_MARGIN 2.0f
constexpr float LAG_RAW   = D_MAX_CM * 0.01f * FS / SOUND_C + LAG_MARGIN;
constexpr int   LAG_NSTEP = (int)(LAG_RAW / LAG_STEP) + ((int)(LAG_RAW / LAG_STEP) * LAG_STEP < LAG_RAW ? 1 : 0);
constexpr float LAG_MAX   = LAG_NSTEP * LAG_STEP;
constexpr int   NLAG      = 2 * LAG_NSTEP + 1;
#define NANG      360
#define TRIG_DB   10.0f        // frame energy above noise floor to trigger
#define REPORT_MS 100          // print/LED update period while sound active
#define HOLD_MS   1500         // LED hold after last detection
#define CONF_MIN  0.20f        // drop estimates below this confidence

// ---------------- serial level bars ----------------
#define BAR_MS      100        // one line per 100 ms
#define BAR_LEN     20         // chars per mic
#define BAR_MIN_DB  -70.0f     // empty bar (quiet room after HPF: A -66, B -66.5, C -60.5 dBFS)
#define BAR_MAX_DB  -30.0f     // full bar (2 dB per char)

// ---------------- pre-filter / clip watch ----------------
#define HPF_FC      150.0f     // Hz, 2nd-order Butterworth high-pass (Q = 0.7071)
#define CLIP_LEVEL  8000000    // |raw>>8| at or above this counts as clipped (FS = 8388608)
#define CLIP_PCT    1.0f       // warn when clipped share in a bar period exceeds this

// ---------------- diagnostics ----------------
#define DEBUG_LAGS  1          // 1 = "LAG AB=.. AC=.. BC=.. conf=.. ang=.." per accepted estimate
                               //     + "LVL A=.. B=.. C=.." (HPF output, dBFS) every LVL_MS
#define LVL_MS      1000

i2s_chan_handle_t rx0, rx1;
static int32_t buf0[HOP * 2];  // A,B interleaved
static int32_t buf1[HOP];      // C

static float win[3][NFFT];     // sliding time windows A,B,C
static float re[3][NFFT], im[3][NFFT];
static float hannW[NFFT];
static float twc[NFFT / 2], tws[NFFT / 2];
static uint16_t brev[NFFT];
static float gr[NFFT / 2], gi[NFFT / 2];
static float corr[3][NLAG];
static float tauTab[NANG][3];
static float srpAcc[NANG];
#if DEBUG_LAGS
static float corrAcc[3][NLAG];  // corr[p][] summed over the report period (like srpAcc)
static double lvlSq[3];         // HPF output power over LVL_MS
static uint32_t lvlN = 0, lastLvl = 0;
#endif
static const int PAIR[3][2] = { {0, 1}, {0, 2}, {1, 2} };
static int k0, k1;
static float micX[3], micY[3];   // cm, centroid at origin, Mic A on +x
static float micAng[3], micRad[3];   // deg (0..360), cm
static float pairMaxLag[3];      // samples, |t_i - t_j| max for AB, AC, BC

static volatile uint32_t ovf0 = 0, ovf1 = 0;
static float noiseFloor = -1;
static int accN = 0;
static uint32_t lastReport = 0, lastHit = 0, lastStats = 0;
static uint32_t procMaxUs = 0, frames = 0, hits = 0;
static int ledAngle = -1;
static uint32_t lastBar = 0, lastResyncs = 0;
static double sq[3]; static uint32_t zc[3], resyncs = 0, lastOvf0 = 0, lastOvf1 = 0;
static uint32_t clipN[3];

// biquad high-pass, direct form I (robust in float with poles near z = 1)
struct Biquad { float x1, x2, y1, y2; bool primed; };
static Biquad hpf[3];
static float hb0, hb1, hb2, ha1, ha2;

Adafruit_NeoPixel strip(NUM_LED, PIN_LED, NEO_GRB + NEO_KHZ800);

// ---------------- I2S ----------------
static bool IRAM_ATTR onOvf0(i2s_chan_handle_t h, i2s_event_data_t *e, void *u) { ovf0++; return false; }
static bool IRAM_ATTR onOvf1(i2s_chan_handle_t h, i2s_event_data_t *e, void *u) { ovf1++; return false; }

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

// WS line is loaded (3 mics + long wires): at weak drive GPIO11 stops toggling and all
// mics output 0 (mic_watch, 2026-12-02). Max drive keeps it alive. Re-apply after resync.
// SCK drive CAP0..CAP3 made no difference to the data (sd_sweep, 2026-12-02); keep CAP3.
static void micsDrive() {
  gpio_set_drive_capability((gpio_num_t)PIN_BCLK, GPIO_DRIVE_CAP_3);
  gpio_set_drive_capability((gpio_num_t)PIN_WS, GPIO_DRIVE_CAP_3);
}

static void micsBegin() {
  i2s_event_callbacks_t cb1 = {}; cb1.on_recv_q_ovf = onOvf1;
  i2s_event_callbacks_t cb0 = {}; cb0.on_recv_q_ovf = onOvf0;

  i2s_chan_config_t cc1 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
  cc1.dma_frame_num = HOP; cc1.dma_desc_num = DMA_DESC;
  ESP_ERROR_CHECK(i2s_new_channel(&cc1, NULL, &rx1));
  i2s_std_config_t s1 = makeCfg(PIN_BCLK_IN, PIN_WS_IN, PIN_SD1, I2S_STD_SLOT_LEFT, I2S_SLOT_MODE_MONO);
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx1, &s1));
  ESP_ERROR_CHECK(i2s_channel_register_event_callback(rx1, &cb1, NULL));

  i2s_chan_config_t cc0 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc0.dma_frame_num = HOP; cc0.dma_desc_num = DMA_DESC;
  ESP_ERROR_CHECK(i2s_new_channel(&cc0, NULL, &rx0));
  i2s_std_config_t s0 = makeCfg(PIN_BCLK, PIN_WS, PIN_SD0, I2S_STD_SLOT_BOTH, I2S_SLOT_MODE_STEREO);
  // I2S0 only: no 1-bit Philips delay. With bit_shift = true, A's bit0 matched the next
  // B sample's bit31 in 94-100 % of samples (A/B words captured 1 bit off). With false it is
  // ~50 % (unrelated) and the low 8 bits are 0 in 0 % -> correctly aligned (sd_sweep, 2026-12-02).
  // I2S1 (slave, C) stays at the Philips default bit_shift = true.
  s0.slot_cfg.bit_shift = false;
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx0, &s0));
  ESP_ERROR_CHECK(i2s_channel_register_event_callback(rx0, &cb0, NULL));

  ESP_ERROR_CHECK(i2s_channel_enable(rx1));   // slave first
  ESP_ERROR_CHECK(i2s_channel_enable(rx0));

  micsDrive();
}

// ---------------- high-pass pre-filter ----------------
// RBJ cookbook HPF, Q = 1/sqrt(2) (Butterworth)
static void hpfInit() {
  float w0 = 2.0f * (float)M_PI * HPF_FC / FS;
  float cw = cosf(w0), al = sinf(w0) / (2.0f * 0.70710678f);
  float a0 = 1.0f + al;
  hb0 = (1.0f + cw) / 2.0f / a0;
  hb1 = -(1.0f + cw) / a0;
  hb2 = hb0;
  ha1 = -2.0f * cw / a0;
  ha2 = (1.0f - al) / a0;
  memset(hpf, 0, sizeof(hpf));
}

static void hpfReset() { for (int m = 0; m < 3; m++) hpf[m].primed = false; }

static inline float hpfRun(Biquad &f, float x) {
  if (!f.primed) {                             // start from DC steady state (output 0): no step transient
    f.x1 = f.x2 = x; f.y1 = f.y2 = 0.0f; f.primed = true;
  }
  float y = hb0 * x + hb1 * f.x1 + hb2 * f.x2 - ha1 * f.y1 - ha2 * f.y2;
  f.x2 = f.x1; f.x1 = x;
  f.y2 = f.y1; f.y1 = y;
  return y;
}

// overflow on either side shifts C vs A/B -> restart both so they stay aligned
static void micsResync() {
  i2s_channel_disable(rx0);                   // master off -> clocks stop
  i2s_channel_disable(rx1);
  i2s_channel_enable(rx1);                    // slave first
  i2s_channel_enable(rx0);
  micsDrive();
  memset(win, 0, sizeof(win));
  hpfReset();
  resyncs++;
}

// reads one hop; returns frames read (A,B,C aligned)
static int micsRead() {
  size_t r0 = 0, r1 = 0;
  i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, portMAX_DELAY);
  i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, portMAX_DELAY);
  return min((int)(r0 / 8), (int)(r1 / 4));
}

// ---------------- FFT (radix-2, in place) ----------------
static void fftInit() {
  int bits = 0; while ((1 << bits) < NFFT) bits++;
  for (int i = 0; i < NFFT; i++) {
    int r = 0; for (int b = 0; b < bits; b++) if (i & (1 << b)) r |= 1 << (bits - 1 - b);
    brev[i] = r;
    hannW[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / NFFT);
  }
  for (int k = 0; k < NFFT / 2; k++) {
    twc[k] = cosf(2.0f * (float)M_PI * k / NFFT);
    tws[k] = -sinf(2.0f * (float)M_PI * k / NFFT);
  }
}

static void fft(float *xr, float *xi) {
  for (int i = 0; i < NFFT; i++) {
    int j = brev[i];
    if (j > i) { float t = xr[i]; xr[i] = xr[j]; xr[j] = t; t = xi[i]; xi[i] = xi[j]; xi[j] = t; }
  }
  for (int len = 2; len <= NFFT; len <<= 1) {
    int half = len >> 1, step = NFFT / len;
    for (int i = 0; i < NFFT; i += len) {
      for (int k = 0; k < half; k++) {
        float wr = twc[k * step], wi = tws[k * step];
        int a = i + k, b = a + half;
        float tr = xr[b] * wr - xi[b] * wi;
        float ti = xr[b] * wi + xi[b] * wr;
        xr[b] = xr[a] - tr; xi[b] = xi[a] - ti;
        xr[a] += tr;        xi[a] += ti;
      }
    }
  }
}

// ---------------- geometry tables ----------------
// t_i - t_j in samples for a far-field source in direction thDeg (nearer mic first -> negative)
static float pairTau(int p, float thDeg) {
  int i = PAIR[p][0], j = PAIR[p][1];
  float th = thDeg * (float)M_PI / 180.0f;
  return -((micX[i] - micX[j]) * cosf(th) + (micY[i] - micY[j]) * sinf(th)) * 0.01f * FS / SOUND_C;
}

#if DEBUG_LAGS
static float noNegZero(float v) { return fabsf(v) < 0.05f ? 0.0f : v; }   // print 0.0, not -0.0
#endif

static void geomInit() {
  // triangle from the 3 chords: A at (0,0), B on +x, C above the x axis so A->B->C runs
  // counter-clockwise (angles increase A -> B -> C)
  float x[3], y[3];
  x[0] = 0; y[0] = 0;
  x[1] = D_AB_CM; y[1] = 0;
  x[2] = (D_AB_CM * D_AB_CM + D_CA_CM * D_CA_CM - D_BC_CM * D_BC_CM) / (2.0f * D_AB_CM);
  y[2] = sqrtf(D_CA_CM * D_CA_CM - x[2] * x[2]);
  float gx = (x[0] + x[1] + x[2]) / 3.0f, gy = (y[0] + y[1] + y[2]) / 3.0f;
  float rot = atan2f(y[0] - gy, x[0] - gx);   // rotate so Mic A is at 0 deg
  for (int m = 0; m < 3; m++) {
    float dx = x[m] - gx, dy = y[m] - gy;
    micRad[m] = sqrtf(dx * dx + dy * dy);
    float a = atan2f(dy, dx) - rot;
    micX[m] = micRad[m] * cosf(a); micY[m] = micRad[m] * sinf(a);
    float deg = a * 180.0f / (float)M_PI;
    while (deg < 0) deg += 360.0f;
    while (deg >= 360.0f) deg -= 360.0f;
    micAng[m] = deg;
  }
  micAng[0] = 0.0f;
  for (int p = 0; p < 3; p++) {
    int i = PAIR[p][0], j = PAIR[p][1];
    float dx = micX[i] - micX[j], dy = micY[i] - micY[j];
    pairMaxLag[p] = sqrtf(dx * dx + dy * dy) * 0.01f * FS / SOUND_C;
  }
  for (int d = 0; d < NANG; d++)
    for (int p = 0; p < 3; p++) tauTab[d][p] = pairTau(p, (float)d);
  k0 = (int)(F_LO * NFFT / FS); if (k0 < 1) k0 = 1;
  k1 = (int)(F_HI * NFFT / FS); if (k1 > NFFT / 2 - 1) k1 = NFFT / 2 - 1;
}

// ---------------- DOA on current window ----------------
static void doaFrame() {
  for (int c = 0; c < 3; c++) {
    float m = 0;
    for (int i = 0; i < NFFT; i++) m += win[c][i];
    m /= NFFT;
    for (int i = 0; i < NFFT; i++) { re[c][i] = (win[c][i] - m) * hannW[i]; im[c][i] = 0; }
    fft(re[c], im[c]);
  }
  const float nb = (float)(k1 - k0 + 1);
  for (int p = 0; p < 3; p++) {
    int i = PAIR[p][0], j = PAIR[p][1];
    for (int k = k0; k <= k1; k++) {           // PHAT-weighted cross spectrum Xi * conj(Xj)
      float cr = re[i][k] * re[j][k] + im[i][k] * im[j][k];
      float ci = im[i][k] * re[j][k] - re[i][k] * im[j][k];
      float mg = sqrtf(cr * cr + ci * ci) + 1e-20f;
      gr[k] = cr / mg; gi[k] = ci / mg;
    }
    for (int l = 0; l < NLAG; l++) {           // R(tau) = sum Re(G_k e^{j w_k tau})
      float tau = -LAG_MAX + l * LAG_STEP;
      float dth = 2.0f * (float)M_PI * tau / NFFT;
      float wr = cosf(dth * k0), wi = sinf(dth * k0), sr = cosf(dth), si = sinf(dth);
      float s = 0;
      for (int k = k0; k <= k1; k++) {
        s += gr[k] * wr - gi[k] * wi;
        float t = wr * sr - wi * si; wi = wr * si + wi * sr; wr = t;
      }
      corr[p][l] = s / nb;
#if DEBUG_LAGS
      corrAcc[p][l] += corr[p][l];
#endif
    }
  }
  for (int d = 0; d < NANG; d++) {
    float s = 0;
    for (int p = 0; p < 3; p++) {
      float f = (tauTab[d][p] + LAG_MAX) / LAG_STEP;
      int l = (int)f; float fr = f - l;
      if (l < 0) { l = 0; fr = 0; }
      if (l >= NLAG - 1) { l = NLAG - 2; fr = 1; }
      s += corr[p][l] * (1 - fr) + corr[p][l + 1] * fr;
    }
    srpAcc[d] += s / 3.0f;
  }
  accN++;
}

// ---------------- LED ----------------
// strip runs A(0) -> B(20) -> C(40). LEDs 0..20 map linearly to 0..micAng[B] and
// LEDs 20..40 to micAng[B]..micAng[C]. C -> A (micAng[C]..360) has no LEDs: the nearer end
// (40 or 0, split at the middle of that gap) lights red.
static void ledShow(int ang) {
  if (!USE_LED) return;
  strip.clear();
  strip.setPixelColor(0, 0, 0, 6); strip.setPixelColor(20, 0, 0, 6); strip.setPixelColor(40, 0, 0, 6);
  if (ang >= 0) {
    float aB = micAng[1], aC = micAng[2];
    if (ang <= aC) {
      float pos = ang <= aB ? 20.0f * ang / aB : 20.0f + 20.0f * (ang - aB) / (aC - aB);
      int c = (int)lroundf(pos);
      for (int o = -2; o <= 2; o++) {
        int i = c + o; if (i < 0 || i >= NUM_LED) continue;
        int v = o == 0 ? 80 : (abs(o) == 1 ? 20 : 4);
        strip.setPixelColor(i, 0, v, 0);
      }
    } else {                                    // in the gap: light nearer end in red
      int end = ang < (aC + 360.0f) / 2.0f ? 40 : 0;
      strip.setPixelColor(end, 60, 0, 0);
    }
  }
  strip.show();
}

void setup() {
  Serial.begin(921600);
  Serial.setTxTimeoutMs(0);                    // never block audio loop on USB
  delay(500);
  Serial.println("\n[mic3_doa] start");

  fftInit();
  geomInit();
  hpfInit();
  rgbLedWrite(48, 0, 0, 0);                    // SuperMini onboard RGB LED (GPIO48) off
  if (USE_LED) { strip.begin(); ledShow(-1); }
  else pinMode(PIN_LED, INPUT);                // high-Z: don't back-power the strip through DIN
  micsBegin();

  for (int i = 0; i < 8; i++) micsRead();      // drop ~128 ms startup zeros
  ovf0 = ovf1 = 0;
  const char nm[3] = { 'A', 'B', 'C' };
  Serial.printf("[mic3_doa] mics (measured chords AB %.1f  BC %.1f  CA %.1f cm, centroid origin):\n",
                D_AB_CM, D_BC_CM, D_CA_CM);
  for (int m = 0; m < 3; m++)
    Serial.printf("[mic3_doa]   %c  angle %6.1f deg  radius %5.2f cm\n", nm[m], micAng[m], micRad[m]);
  Serial.printf("[mic3_doa] max lag  A-B %.2f  A-C %.2f  B-C %.2f smp  (search +-%.2f, %d lags)\n",
                pairMaxLag[0], pairMaxLag[1], pairMaxLag[2], LAG_MAX, NLAG);
#if DEBUG_LAGS
  Serial.println("[mic3_doa] expected lag t_i - t_j (smp) for sound from each mic direction:");
  for (int m = 0; m < 3; m++)
    Serial.printf("[mic3_doa]   from %c (%5.1f deg):  A-B %+5.1f  A-C %+5.1f  B-C %+5.1f\n", nm[m], micAng[m],
                  noNegZero(pairTau(0, micAng[m])), noNegZero(pairTau(1, micAng[m])), noNegZero(pairTau(2, micAng[m])));
#endif
  Serial.printf("[mic3_doa] band %d-%d Hz (bins %d-%d)  HPF %d Hz  free heap %u\n",
                (int)F_LO, (int)F_HI, k0, k1, (int)HPF_FC, (unsigned)ESP.getFreeHeap());
}

void loop() {
  int n = micsRead();
  if (n <= 0) return;
  uint32_t t0 = micros();

  // slide window and append new hop
  memmove(&win[0][0], &win[0][n], (NFFT - n) * sizeof(float));
  memmove(&win[1][0], &win[1][n], (NFFT - n) * sizeof(float));
  memmove(&win[2][0], &win[2][n], (NFFT - n) * sizeof(float));
  float e = 0;
  for (int i = 0; i < n; i++) {
    int32_t s[3] = { buf0[2 * i] >> 8, buf0[2 * i + 1] >> 8, buf1[i] >> 8 };
    for (int m = 0; m < 3; m++)                // clip watch on the raw (unfiltered) value
      if (s[m] >= CLIP_LEVEL || s[m] <= -CLIP_LEVEL) clipN[m]++;
    // everything below (window -> GCC-PHAT, energy -> noise floor, level bars) is high-passed
    float a = hpfRun(hpf[0], s[0] / 8388608.0f);
    float b = hpfRun(hpf[1], s[1] / 8388608.0f);
    float c = hpfRun(hpf[2], s[2] / 8388608.0f);
    win[0][NFFT - n + i] = a; win[1][NFFT - n + i] = b; win[2][NFFT - n + i] = c;
    e += a * a + b * b + c * c;
    sq[0] += a * a; sq[1] += b * b; sq[2] += c * c;
#if DEBUG_LAGS
    lvlSq[0] += a * a; lvlSq[1] += b * b; lvlSq[2] += c * c;
#endif
    if (buf0[2 * i] == 0) zc[0]++;
    if (buf0[2 * i + 1] == 0) zc[1]++;
    if (buf1[i] == 0) zc[2]++;
  }
  e /= 3 * n;
  frames++;
#if DEBUG_LAGS
  lvlN += n;
#endif

  if (ovf0 != lastOvf0 || ovf1 != lastOvf1) {  // DMA overflow -> resync and skip
    micsResync();
    lastOvf0 = ovf0; lastOvf1 = ovf1;
    return;
  }

  // adaptive noise floor: fast down, slow up
  if (noiseFloor < 0) noiseFloor = e;
  else if (e < noiseFloor) noiseFloor = 0.9f * noiseFloor + 0.1f * e;
  else noiseFloor *= 1.005f;
  if (noiseFloor < 1e-9f) noiseFloor = 1e-9f;   // -90 dBFS min, never stuck at 0

  float snr = 10 * log10f((e + 1e-20f) / (noiseFloor + 1e-20f));
  if (snr > TRIG_DB) { doaFrame(); hits++; }

  uint32_t now = millis();
  if (accN > 0 && now - lastReport >= REPORT_MS) {
    lastReport = now;
    int best = 0; float bv = srpAcc[0], mean = 0;
    for (int d = 0; d < NANG; d++) { mean += srpAcc[d]; if (srpAcc[d] > bv) { bv = srpAcc[d]; best = d; } }
    mean /= NANG;
    float peak = bv / accN, conf = (bv - mean) / accN;
    if (conf >= CONF_MIN) { ledAngle = best; lastHit = now; ledShow(ledAngle); }
#if DEBUG_LAGS
    if (conf >= CONF_MIN) {
      // peak of the period-summed GCC-PHAT per pair; lag index uses the same axis as tauTab
      // (t_i - t_j in samples: the nearer mic hears it first -> negative)
      float lag[3];
      for (int q = 0; q < 3; q++) {
        int bl = 0;
        for (int l = 1; l < NLAG; l++) if (corrAcc[q][l] > corrAcc[q][bl]) bl = l;
        lag[q] = -LAG_MAX + bl * LAG_STEP;
      }
      Serial.printf("LAG AB=%+.2f AC=%+.2f BC=%+.2f conf=%.2f ang=%d  (max AB %.2f AC %.2f BC %.2f)\n",
                    lag[0], lag[1], lag[2], conf, best, pairMaxLag[0], pairMaxLag[1], pairMaxLag[2]);
    }
    memset(corrAcc, 0, sizeof(corrAcc));
#endif
    memset(srpAcc, 0, sizeof(srpAcc)); accN = 0;
  }
  if (ledAngle >= 0 && now - lastHit > HOLD_MS) { ledAngle = -1; ledShow(-1); }

  uint32_t dt = micros() - t0;
  if (dt > procMaxUs) procMaxUs = dt;
  // level bars every BAR_MS:  A####------ B##-------- C#---------  [120 deg]
  if (now - lastBar >= BAR_MS && frames > 0) {
    lastBar = now;
    uint32_t ns = frames * HOP;
    char line[3 * (BAR_LEN + 2) + 32]; int p = 0;
    const char nm[3] = { 'A', 'B', 'C' };
    for (int m = 0; m < 3; m++) {
      float db = 10 * log10f(sq[m] / ns + 1e-20f);
      int fill = (int)((db - BAR_MIN_DB) / (BAR_MAX_DB - BAR_MIN_DB) * BAR_LEN + 0.5f);
      fill = fill < 0 ? 0 : (fill > BAR_LEN ? BAR_LEN : fill);
      line[p++] = nm[m];
      for (int i = 0; i < BAR_LEN; i++) line[p++] = i < fill ? '#' : '-';
      line[p++] = ' ';
    }
    if (ledAngle >= 0) p += snprintf(line + p, sizeof(line) - p, " [%3d deg]", ledAngle);
    line[p] = 0;
    Serial.println(line);
    // only speak up about buffers / dead mics when something is wrong
    static int zeroBars = 0;
    if (zc[0] + zc[1] + zc[2] > ns / 2) {
      Serial.println("!! mic data mostly 0");
      if (++zeroBars >= 5) { zeroBars = 0; micsResync(); }   // 0.5 s dead -> restart I2S
    } else zeroBars = 0;
    for (int m = 0; m < 3; m++) {
      float pct = 100.0f * clipN[m] / ns;
      if (pct > CLIP_PCT) Serial.printf("!! clip %c %.1f%%\n", nm[m], pct);
    }
    frames = 0; sq[0] = sq[1] = sq[2] = 0; zc[0] = zc[1] = zc[2] = 0;
    clipN[0] = clipN[1] = clipN[2] = 0;
  }
#if DEBUG_LAGS
  // HPF output level per mic, for re-tuning BAR_MIN_DB / BAR_MAX_DB
  if (now - lastLvl >= LVL_MS && lvlN > 0) {
    lastLvl = now;
    float d[3];
    for (int m = 0; m < 3; m++) d[m] = 10 * log10f(lvlSq[m] / lvlN + 1e-20f);
    Serial.printf("LVL A=%.1f B=%.1f C=%.1f\n", d[0], d[1], d[2]);
    lvlSq[0] = lvlSq[1] = lvlSq[2] = 0; lvlN = 0;
  }
#endif
  if (resyncs != lastResyncs) {
    lastResyncs = resyncs;
    Serial.printf("!! I2S overflow -> resync (ovf0 %lu ovf1 %lu, proc max %lu us)\n",
                  (unsigned long)ovf0, (unsigned long)ovf1, (unsigned long)procMaxUs);
  }
}
