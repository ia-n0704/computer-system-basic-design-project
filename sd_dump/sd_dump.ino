// sd_dump - I2S 원시 데이터 진단 (mic3_doa와 같은 I2S 설정)
//   핀/16kHz/32bit 슬롯/CAP3, I2S0 마스터(A=L, B=R, GPIO13) + I2S1 슬레이브(C=L, GPIO8)
//   LED 스트립은 쓰지 않음: GPIO1은 입력(high-Z), 보드 RGB LED(GPIO48)는 끔.
//
// 1초(16000 프레임)마다:
//   A/B/C 각각: RMS dBFS(raw>>8, DC 포함), 평균(DC), 최대 |값|,
//               하위 8비트(raw & 0xFF) != 0 비율, |raw>>8| > 2^22 비율
//   A==B 원시값 완전 일치 비율, 지연 0 정규화 상관계수 r(AB) r(AC) r(BC) (DC 제거)
// 5초마다: A/B/C raw 32비트 값을 연속 8프레임씩 16진수로.
//
// DMA overflow가 나면 mic3_doa처럼 마스터·슬레이브를 같이 재시작합니다(정렬 유지).
// 0만 나와도 자동 재시작하지 않습니다(진단이 상태를 바꾸지 않도록).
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

#define FS        16000
#define HOP       256
#define DMA_DESC  8
#define DUMP_EVERY 5      // 초
#define DUMP_N     8      // 프레임

i2s_chan_handle_t rx0, rx1;
static int32_t buf0[HOP * 2];  // A,B 교차
static int32_t buf1[HOP];      // C

static volatile uint32_t ovf0 = 0, ovf1 = 0;
static uint32_t lastOvf0 = 0, lastOvf1 = 0, resyncs = 0;

// ---- 1초 누적 (int64로 정확하게; 상관용 합은 지난 1초 평균만큼 빼서 상쇄 오차 감소) ----
struct ChStat {
  int64_t sum, sumSq;          // s = raw>>8
  int32_t maxAbs;
  uint32_t lo8, nearFs;
};
static ChStat st[3];
static int32_t off[3] = { 0, 0, 0 };          // 상관 계산용 기준값(지난 1초 DC)
static int64_t cS[3], cSS[3], cXY[3];          // 기준값을 뺀 값의 합, 제곱합, 쌍 곱합 (AB, AC, BC)
static uint32_t eqAB = 0, nFrames = 0, secs = 0;
static const int PAIR[3][2] = { {0, 1}, {0, 2}, {1, 2} };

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

static void micsDrive() {                      // WS 선 부하 때문에 CAP3 필수 (HANDOVER 3장)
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
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx0, &s0));
  ESP_ERROR_CHECK(i2s_channel_register_event_callback(rx0, &cb0, NULL));

  ESP_ERROR_CHECK(i2s_channel_enable(rx1));   // 슬레이브 먼저
  ESP_ERROR_CHECK(i2s_channel_enable(rx0));
  micsDrive();
}

static void micsResync() {
  i2s_channel_disable(rx0);
  i2s_channel_disable(rx1);
  i2s_channel_enable(rx1);
  i2s_channel_enable(rx0);
  micsDrive();
  resyncs++;
}

static int micsRead() {
  size_t r0 = 0, r1 = 0;
  i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, portMAX_DELAY);
  i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, portMAX_DELAY);
  return min((int)(r0 / 8), (int)(r1 / 4));
}

static void resetStats() {
  memset(st, 0, sizeof(st));
  memset(cS, 0, sizeof(cS)); memset(cSS, 0, sizeof(cSS)); memset(cXY, 0, sizeof(cXY));
  eqAB = 0; nFrames = 0;
}

static void printCorr(const char *name, int p) {
  int i = PAIR[p][0], j = PAIR[p][1];
  double n = nFrames;
  double vi = (double)cSS[i] - (double)cS[i] * cS[i] / n;
  double vj = (double)cSS[j] - (double)cS[j] * cS[j] / n;
  double cv = (double)cXY[p] - (double)cS[i] * cS[j] / n;
  if (vi <= 0 || vj <= 0) Serial.printf("  r(%s)    --  ", name);   // 한쪽이 상수(예: 전부 0)
  else Serial.printf("  r(%s) %+.4f", name, cv / sqrt(vi * vj));
}

static void report() {
  secs++;
  const char nm[3] = { 'A', 'B', 'C' };
  double n = nFrames;
  Serial.printf("[%lus] n=%lu  ovf %lu/%lu  resync %lu\n", (unsigned long)secs, (unsigned long)nFrames,
                (unsigned long)ovf0, (unsigned long)ovf1, (unsigned long)resyncs);
  for (int m = 0; m < 3; m++) {
    double mean = (double)st[m].sum / n;
    double ms = (double)st[m].sumSq / n;
    double rmsDb = ms > 0 ? 10.0 * log10(ms / (8388608.0 * 8388608.0)) : -999.0;
    Serial.printf("  %c  rms %7.2f dBFS  dc %+11.1f  max|s| %7ld  lo8!=0 %6.2f%%  >2^22 %6.3f%%\n",
                  nm[m], rmsDb, mean, (long)st[m].maxAbs,
                  100.0 * st[m].lo8 / n, 100.0 * st[m].nearFs / n);
    off[m] = (int32_t)lround(mean);            // 다음 1초 상관 계산의 기준값
  }
  Serial.printf("  A==B raw %6.2f%%", 100.0 * eqAB / n);
  printCorr("AB", 0); printCorr("AC", 1); printCorr("BC", 2);
  Serial.println();
}

static void dumpHex(int n) {
  int k = n < DUMP_N ? n : DUMP_N;
  const char nm[3] = { 'A', 'B', 'C' };
  for (int m = 0; m < 3; m++) {
    Serial.printf("  raw %c:", nm[m]);
    for (int i = 0; i < k; i++) {
      uint32_t v = m == 0 ? (uint32_t)buf0[2 * i] : m == 1 ? (uint32_t)buf0[2 * i + 1] : (uint32_t)buf1[i];
      Serial.printf(" %08lX", (unsigned long)v);
    }
    Serial.println();
  }
}

void setup() {
  Serial.begin(921600);
  Serial.setTxTimeoutMs(0);                    // 시리얼이 읽기를 막지 않게
  pinMode(PIN_LED, INPUT);                     // LED 스트립 DIN high-Z (역류 방지)
  rgbLedWrite(48, 0, 0, 0);                    // 보드 RGB LED 끔
  delay(500);
  Serial.println("\n[sd_dump] start  (A=I2S0 L, B=I2S0 R, C=I2S1 L; s = raw>>8, FS = 2^23)");

  micsBegin();
  for (int i = 0; i < 8; i++) micsRead();      // 시작 직후 0 구간 버림
  ovf0 = ovf1 = 0;
  resetStats();
}

void loop() {
  int n = micsRead();
  if (n <= 0) return;

  if (ovf0 != lastOvf0 || ovf1 != lastOvf1) {  // 넘침 -> A/B와 C 어긋남 -> 둘 다 재시작, 이 hop 버림
    lastOvf0 = ovf0; lastOvf1 = ovf1;
    micsResync();
    return;
  }

  for (int i = 0; i < n; i++) {
    int32_t raw[3] = { buf0[2 * i], buf0[2 * i + 1], buf1[i] };
    int64_t d[3];
    for (int m = 0; m < 3; m++) {
      int32_t s = raw[m] >> 8;
      int32_t a = s < 0 ? -s : s;
      st[m].sum += s;
      st[m].sumSq += (int64_t)s * s;
      if (a > st[m].maxAbs) st[m].maxAbs = a;
      if (raw[m] & 0xFF) st[m].lo8++;
      if (a > (1 << 22)) st[m].nearFs++;
      d[m] = (int64_t)s - off[m];
      cS[m] += d[m];
      cSS[m] += d[m] * d[m];
    }
    cXY[0] += d[0] * d[1]; cXY[1] += d[0] * d[2]; cXY[2] += d[1] * d[2];
    if (raw[0] == raw[1]) eqAB++;
  }
  nFrames += n;

  if (nFrames >= FS) {
    report();
    if (secs % DUMP_EVERY == 0) dumpHex(n);    // 방금 읽은 hop의 앞 8프레임
    resetStats();
  }
}
