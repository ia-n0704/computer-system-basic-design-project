// sd_sweep - SCK 출력 세기 / I2S0 bit_shift 스윕 진단 (sd_dump 기반, mic3_doa와 같은 I2S 설정)
//   핀/16kHz/32bit 슬롯, I2S0 마스터(A=L, B=R, GPIO13) + I2S1 슬레이브(C=L, GPIO8)
//   LED 스트립은 쓰지 않음: GPIO1은 입력(high-Z), 보드 RGB LED(GPIO48)는 끔.
//
// 한 바퀴 = 설정 5개, 각 설정마다 마스터·슬레이브를 같이 재시작 -> 1초 버림 -> 5초 집계:
//   [SCK CAP0] [SCK CAP1] [SCK CAP2] [SCK CAP3]   WS(GPIO11)는 항상 CAP3, bit_shift = true
//   [SCK CAP3 noshift]                             I2S0만 slot_cfg.bit_shift = false (I2S1은 그대로)
// 끝나면 처음부터 반복. 바퀴마다 끝에 설정별 요약표를 한 번 더 출력합니다.
//
// 설정마다 출력 (s = raw>>8, FS = 2^23):
//   A/B/C: RMS dBFS(DC 포함), RMS dBFS(DC 제거), 1차 HPF(~200Hz) 후 RMS dBFS,
//          평균(DC), 최대 |s|, 하위 8비트 != 0 비율, |s| > 2^22 비율
//   A==B 원시값 일치 비율, 지연 0 정규화 상관 r(AB) r(AC) r(BC) (DC 제거)
//   비트 정렬: A.bit0 == 같은 프레임 B.bit31, B.bit0 == 다음 프레임 A.bit31, C.bit0 == 1 (각 %)
//   마지막 hop의 raw 32비트 8프레임 (16진수)
//
// DMA overflow가 나면 마스터·슬레이브를 같이 재시작합니다(정렬 유지, 현재 설정의 세기 재적용).
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include <math.h>

#define PIN_SD1      8    // Mic C(L)
#define PIN_BCLK     9
#define PIN_BCLK_IN  10   // GPIO9와 점퍼
#define PIN_WS       11
#define PIN_WS_IN    12   // GPIO11과 점퍼
#define PIN_SD0      13   // Mic A(L) + Mic B(R)
#define PIN_LED      1

#define FS          16000
#define HOP         256
#define DMA_DESC    8
#define SETTLE_FR   (FS * 1)   // 설정 바꾼 뒤 버리는 프레임 (1초)
#define MEASURE_FR  (FS * 5)   // 집계 프레임 (5초)
#define DUMP_N      8
#define HPF_FC      200.0f

// ---- 스윕 설정 ----
struct Phase { const char *name; gpio_drive_cap_t sckCap; bool shift0; };
static const Phase PHASES[] = {
  { "SCK CAP0",         GPIO_DRIVE_CAP_0, true  },
  { "SCK CAP1",         GPIO_DRIVE_CAP_1, true  },
  { "SCK CAP2",         GPIO_DRIVE_CAP_2, true  },
  { "SCK CAP3",         GPIO_DRIVE_CAP_3, true  },
  { "SCK CAP3 noshift", GPIO_DRIVE_CAP_3, false },
};
#define NPHASE (int)(sizeof(PHASES) / sizeof(PHASES[0]))

i2s_chan_handle_t rx0, rx1;
static i2s_std_config_t cfg0;                  // I2S0 설정 (bit_shift만 바꿔서 재설정)
static int32_t buf0[HOP * 2];  // A,B 교차
static int32_t buf1[HOP];      // C

static volatile uint32_t ovf0 = 0, ovf1 = 0;
static uint32_t lastOvf0 = 0, lastOvf1 = 0;

static int phase = 0;
static uint32_t cycle = 1;
static bool curShift0 = true;
static bool measuring = false;                 // false: 버리는 1초, true: 집계 5초
static uint32_t phaseFr = 0;                   // 현재 구간(버림/집계)에서 읽은 프레임
static uint32_t phaseOvf0 = 0, phaseOvf1 = 0, phaseResync = 0;

// ---- 버리는 1초 동안 DC 추정 (집계 구간 상관/분산 계산의 기준값) ----
static int64_t settleSum[3];
static uint32_t settleN = 0;
static int32_t off[3];

// ---- 5초 집계 ----
struct ChStat {
  int64_t sum, sumSq;            // s = raw>>8 (5초 x 2^46 < 2^63 이라 정확)
  double dSS;                    // (s - off)^2 합
  double hpSS;                   // HPF 출력^2 합
  int64_t dS;                    // (s - off) 합
  int32_t maxAbs;
  uint32_t lo8, nearFs;
};
static ChStat st[3];
static double cXY[3];                          // (s-off) 쌍 곱합: AB, AC, BC
static uint32_t eqAB, nFr;
static uint32_t alAB, alBA, nBA, cBit0;        // 비트 정렬 카운트
static const int PAIR[3][2] = { {0, 1}, {0, 2}, {1, 2} };

// 이전 hop 마지막 B (B.bit0 == 다음 프레임 A.bit31 검사용)
static uint32_t prevB = 0;
static bool prevBValid = false;

// 1차 HPF: y = a * (y + x - xPrev)
static float hpA;
static float hpX[3], hpY[3];
static bool hpInit = false;

// 마지막 hop 원시값 (16진수 출력용)
static uint32_t lastRaw[3][DUMP_N];
static int lastRawN = 0;

// 바퀴 요약용
struct Summary {
  bool valid;
  float hpDb[3], acDb[3], lo8[3], nearFs[3], alAB, alBA, cBit0, rAB;
  uint32_t resync;
};
static Summary sumTab[NPHASE];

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

static void micsDrive() {                      // SCK는 현재 설정, WS는 항상 CAP3 (HANDOVER 3장)
  gpio_set_drive_capability((gpio_num_t)PIN_BCLK, PHASES[phase].sckCap);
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
  cfg0 = makeCfg(PIN_BCLK, PIN_WS, PIN_SD0, I2S_STD_SLOT_BOTH, I2S_SLOT_MODE_STEREO);
  curShift0 = cfg0.slot_cfg.bit_shift;         // Philips 기본값 = true
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx0, &cfg0));
  ESP_ERROR_CHECK(i2s_channel_register_event_callback(rx0, &cb0, NULL));

  ESP_ERROR_CHECK(i2s_channel_enable(rx1));   // 슬레이브 먼저
  ESP_ERROR_CHECK(i2s_channel_enable(rx0));
  micsDrive();
}

// 마스터·슬레이브 같이 재시작. 현재 설정의 bit_shift가 다르면 I2S0 슬롯만 재설정.
static void micsRestart() {
  i2s_channel_disable(rx0);
  i2s_channel_disable(rx1);
  bool want = PHASES[phase].shift0;
  if (want != curShift0) {
    cfg0.slot_cfg.bit_shift = want;
    ESP_ERROR_CHECK(i2s_channel_reconfig_std_slot(rx0, &cfg0.slot_cfg));
    curShift0 = want;
  }
  i2s_channel_enable(rx1);
  i2s_channel_enable(rx0);
  micsDrive();
  prevBValid = false;
  hpInit = false;
  lastOvf0 = ovf0; lastOvf1 = ovf1;          // 재시작 전 넘침은 무시
}

static int micsRead() {
  size_t r0 = 0, r1 = 0;
  i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, portMAX_DELAY);
  i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, portMAX_DELAY);
  return min((int)(r0 / 8), (int)(r1 / 4));
}

static void startPhase() {
  micsRestart();
  measuring = false;
  phaseFr = 0;
  phaseOvf0 = phaseOvf1 = phaseResync = 0;
  memset(settleSum, 0, sizeof(settleSum));
  settleN = 0;
}

static void startMeasure() {
  for (int m = 0; m < 3; m++) off[m] = settleN ? (int32_t)(settleSum[m] / (int64_t)settleN) : 0;
  memset(st, 0, sizeof(st));
  memset(cXY, 0, sizeof(cXY));
  eqAB = nFr = 0;
  alAB = alBA = nBA = cBit0 = 0;
  measuring = true;
  phaseFr = 0;
}

static double toDb(double ms) {
  return ms > 0 ? 10.0 * log10(ms / (8388608.0 * 8388608.0)) : -999.0;
}

static double corr(int p) {                    // NAN = 한쪽이 상수
  int i = PAIR[p][0], j = PAIR[p][1];
  double n = nFr;
  double vi = st[i].dSS - (double)st[i].dS * st[i].dS / n;
  double vj = st[j].dSS - (double)st[j].dS * st[j].dS / n;
  double cv = cXY[p] - (double)st[i].dS * st[j].dS / n;
  if (vi <= 0 || vj <= 0) return NAN;
  return cv / sqrt(vi * vj);
}

static void printR(const char *name, double r) {
  if (isnan(r)) Serial.printf("  r(%s)    --  ", name);
  else Serial.printf("  r(%s) %+.4f", name, r);
}

static void report() {
  const char nm[3] = { 'A', 'B', 'C' };
  const Phase &P = PHASES[phase];
  double n = nFr;
  Summary &S = sumTab[phase];
  S.valid = true;
  S.resync = phaseResync;

  Serial.printf("\n==== [%s]  cycle %lu  (SCK CAP%d, WS CAP3, I2S0 bit_shift=%d, I2S1 bit_shift=1)\n",
                P.name, (unsigned long)cycle, (int)P.sckCap, P.shift0 ? 1 : 0);
  Serial.printf("     n=%lu (%.1fs)  ovf %lu/%lu  resync %lu\n", (unsigned long)nFr, n / FS,
                (unsigned long)phaseOvf0, (unsigned long)phaseOvf1, (unsigned long)phaseResync);
  Serial.println("        rms     rms-dc   hp200      dc(mean)     max|s|   lo8!=0    >2^22");
  for (int m = 0; m < 3; m++) {
    double mean = (double)st[m].sum / n;
    double rms = toDb((double)st[m].sumSq / n);
    double dm = (double)st[m].dS / n;
    double var = st[m].dSS / n - dm * dm;      // 기준값(off)을 뺀 값으로 계산 -> 상쇄 오차 작음
    double ac = toDb(var);
    double hp = toDb(st[m].hpSS / n);
    double lo8 = 100.0 * st[m].lo8 / n, nfs = 100.0 * st[m].nearFs / n;
    Serial.printf("  %c  %7.2f  %7.2f  %7.2f  %+12.1f  %8ld  %6.2f%%  %6.3f%%\n",
                  nm[m], rms, ac, hp, mean, (long)st[m].maxAbs, lo8, nfs);
    S.acDb[m] = ac; S.hpDb[m] = hp; S.lo8[m] = lo8; S.nearFs[m] = nfs;
  }
  double rAB = corr(0), rAC = corr(1), rBC = corr(2);
  S.rAB = rAB;
  Serial.printf("  A==B raw %6.2f%%", 100.0 * eqAB / n);
  printR("AB", rAB); printR("AC", rAC); printR("BC", rBC);
  Serial.println();

  S.alAB = 100.0 * alAB / n;
  S.alBA = nBA ? 100.0 * alBA / nBA : NAN;
  S.cBit0 = 100.0 * cBit0 / n;
  Serial.printf("  align  A.b0==B.b31 %6.2f%%   B.b0==nextA.b31 %6.2f%%   C.b0==1 %6.2f%%\n",
                S.alAB, S.alBA, S.cBit0);

  for (int m = 0; m < 3; m++) {
    Serial.printf("  raw %c:", nm[m]);
    for (int i = 0; i < lastRawN; i++) Serial.printf(" %08lX", (unsigned long)lastRaw[m][i]);
    Serial.println();
  }
}

static void printSummary() {
  Serial.printf("\n######## cycle %lu summary  (dBFS; %%)\n", (unsigned long)cycle);
  Serial.println("  setting            hp200 A  B      C     | rms-dc A B    C     | lo8!=0 A  B     C     | A.b0=B.b31 B.b0=A'.b31 C.b0=1 | r(AB)   rsync");
  for (int p = 0; p < NPHASE; p++) {
    const Summary &S = sumTab[p];
    if (!S.valid) continue;
    Serial.printf("  %-17s  %6.1f %6.1f %6.1f | %6.1f %6.1f %6.1f | %5.1f %5.1f %5.1f | %6.2f     %6.2f      %6.2f | %+.3f  %lu\n",
                  PHASES[p].name,
                  S.hpDb[0], S.hpDb[1], S.hpDb[2], S.acDb[0], S.acDb[1], S.acDb[2],
                  S.lo8[0], S.lo8[1], S.lo8[2], S.alAB, S.alBA, S.cBit0, S.rAB, (unsigned long)S.resync);
  }
  Serial.println("########");
}

void setup() {
  Serial.setTxBufferSize(8192);                // 설정 하나 출력(~1.5KB)이 버려지지 않게
  Serial.begin(921600);
  Serial.setTxTimeoutMs(0);                    // 시리얼이 읽기를 막지 않게
  pinMode(PIN_LED, INPUT);                     // LED 스트립 DIN high-Z (역류 방지)
  rgbLedWrite(48, 0, 0, 0);                    // 보드 RGB LED 끔
  delay(500);
  Serial.println("\n[sd_sweep] start  (A=I2S0 L, B=I2S0 R, C=I2S1 L; s = raw>>8, FS = 2^23)");
  Serial.println("[sd_sweep] each setting: restart both I2S, discard 1s, measure 5s");

  hpA = 1.0f / (1.0f + 2.0f * (float)M_PI * HPF_FC / FS);   // RC/(RC+dt) ~= 0.927
  memset(sumTab, 0, sizeof(sumTab));

  phase = 0;
  micsBegin();
  startPhase();
}

void loop() {
  int n = micsRead();
  if (n <= 0) return;

  if (ovf0 != lastOvf0 || ovf1 != lastOvf1) {  // 넘침 -> A/B와 C 어긋남 -> 둘 다 재시작, 이 hop 버림
    phaseOvf0 += ovf0 - lastOvf0; phaseOvf1 += ovf1 - lastOvf1;
    lastOvf0 = ovf0; lastOvf1 = ovf1;
    micsRestart();
    phaseResync++;
    return;
  }

  if (!measuring) {                            // 버리는 1초: DC만 추정
    for (int i = 0; i < n; i++) {
      settleSum[0] += buf0[2 * i] >> 8;
      settleSum[1] += buf0[2 * i + 1] >> 8;
      settleSum[2] += buf1[i] >> 8;
    }
    settleN += n;
    phaseFr += n;
    if (phaseFr >= SETTLE_FR) startMeasure();
    return;
  }

  for (int i = 0; i < n; i++) {
    int32_t raw[3] = { buf0[2 * i], buf0[2 * i + 1], buf1[i] };
    uint32_t ua = (uint32_t)raw[0], ub = (uint32_t)raw[1], uc = (uint32_t)raw[2];

    // 비트 정렬
    if ((ua & 1u) == (ub >> 31)) alAB++;
    if (i > 0 || prevBValid) {
      uint32_t pb = i > 0 ? (uint32_t)buf0[2 * i - 1] : prevB;
      if ((pb & 1u) == (ua >> 31)) alBA++;
      nBA++;
    }
    if (uc & 1u) cBit0++;

    if (!hpInit) {
      for (int m = 0; m < 3; m++) { hpX[m] = (float)(raw[m] >> 8); hpY[m] = 0.0f; }
      hpInit = true;
    }

    double d[3];
    for (int m = 0; m < 3; m++) {
      int32_t s = raw[m] >> 8;
      int32_t a = s < 0 ? -s : s;
      st[m].sum += s;
      st[m].sumSq += (int64_t)s * s;
      if (a > st[m].maxAbs) st[m].maxAbs = a;
      if (raw[m] & 0xFF) st[m].lo8++;
      if (a > (1 << 22)) st[m].nearFs++;
      int32_t di = s - off[m];
      st[m].dS += di;
      d[m] = di;
      st[m].dSS += d[m] * d[m];

      float x = (float)s;
      hpY[m] = hpA * (hpY[m] + x - hpX[m]);
      hpX[m] = x;
      st[m].hpSS += (double)hpY[m] * hpY[m];
    }
    cXY[0] += d[0] * d[1]; cXY[1] += d[0] * d[2]; cXY[2] += d[1] * d[2];
    if (raw[0] == raw[1]) eqAB++;
  }
  prevB = (uint32_t)buf0[2 * n - 1];
  prevBValid = true;
  nFr += n;
  phaseFr += n;

  lastRawN = n < DUMP_N ? n : DUMP_N;
  for (int i = 0; i < lastRawN; i++) {
    lastRaw[0][i] = (uint32_t)buf0[2 * i];
    lastRaw[1][i] = (uint32_t)buf0[2 * i + 1];
    lastRaw[2][i] = (uint32_t)buf1[i];
  }

  if (phaseFr >= MEASURE_FR) {
    report();
    if (phase == NPHASE - 1) {
      printSummary();
      cycle++;
    }
    phase = (phase + 1) % NPHASE;
    startPhase();                              // 출력이 막아도 여기서 재시작하므로 넘침 무관
  }
}
