// 소리나침반 모자: 소리가 나는 방향을 LED 로 표시한다. (ESP32-S3 SuperMini)
// 시리얼 115200, CSV: D,ms,angle,dbA,dbB,dbC,lag,conf   / 상태 줄은 '#' 로 시작
#include <Adafruit_NeoPixel.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "config.h"
#include "doa.h"

static Adafruit_NeoPixel strip(NUM_LEDS, PIN_LED, NEO_GRB + NEO_KHZ800);
static i2s_chan_handle_t rxAB = nullptr, rxC = nullptr;
static int32_t bufAB[2 * N_FFT], bufC[2 * N_FFT];
static float sigA[N_FFT], sigB[N_FFT], sigC[N_FFT];

struct Level { float db; bool dead; };

static float angle = 0;            // 마지막으로 감지한 방향
static float noiseDb = -60;        // 주변 소음 추정값
static float lastDb = DB_MIN;
static uint32_t lastHit = 0;
static bool everHit = false;

// ---------- 하드웨어 점검 ----------
// WS 는 점퍼(PIN_WS -> PIN_WS_IN)로 되돌아오므로, 구동한 값이 그대로 읽혀야 한다.
static bool wsLineOk() {
  pinMode(PIN_WS_IN, INPUT);
  pinMode(PIN_WS, OUTPUT);
  gpio_set_drive_capability((gpio_num_t)PIN_WS, GPIO_DRIVE_CAP_1);
  bool ok = true;
  for (int i = 0; i < 20 && ok; i++) {
    digitalWrite(PIN_WS, HIGH); delayMicroseconds(20);
    ok = digitalRead(PIN_WS_IN) == HIGH;
    digitalWrite(PIN_WS, LOW); delayMicroseconds(20);
    ok = ok && digitalRead(PIN_WS_IN) == LOW;
  }
  pinMode(PIN_WS, INPUT);
  return ok;
}

// 동작 중 검사: 약 1 ms 동안 WS 가 실제로 움직이는가
static bool wsToggling() {
  int edges = 0, last = gpio_get_level((gpio_num_t)PIN_WS_IN);
  const uint32_t t = micros();
  while (micros() - t < 1000) {
    const int v = gpio_get_level((gpio_num_t)PIN_WS_IN);
    edges += v != last; last = v;
  }
  return edges > 48;  // 정상이면 약 96
}

static void showFault() {
  strip.clear();
  if ((millis() / 250) % 2) {  // 양 끝 빨간 점멸
    strip.setPixelColor(0, strip.Color(120, 0, 0));
    strip.setPixelColor(NUM_LEDS - 1, strip.Color(120, 0, 0));
  }
  strip.show();
}

// ---------- I2S ----------
static bool openRx(int port, bool master, int sck, int ws, int sd, i2s_chan_handle_t& h) {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(port, master ? I2S_ROLE_MASTER : I2S_ROLE_SLAVE);
  cc.dma_desc_num = 8;
  cc.dma_frame_num = 256;
  if (i2s_new_channel(&cc, nullptr, &h) != ESP_OK) { h = nullptr; return false; }
  i2s_std_config_t sc = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(FS),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)sck,
      .ws = (gpio_num_t)ws,
      .dout = I2S_GPIO_UNUSED,
      .din = (gpio_num_t)sd,
      .invert_flags = { false, false, false },
    },
  };
  if (i2s_channel_init_std_mode(h, &sc) != ESP_OK) return false;
  gpio_set_pull_mode((gpio_num_t)sd, GPIO_PULLDOWN_ONLY);  // 선이 빠지면 0 으로 읽히게
  return true;
}

static void closeOne(i2s_chan_handle_t& h) {
  if (!h) return;
  i2s_channel_disable(h);
  i2s_del_channel(h);
  h = nullptr;
}
static void stopAudio() { closeOne(rxAB); closeOne(rxC); }

static bool startAudio() {
  // 슬레이브를 먼저 켜야 마스터의 첫 클럭부터 함께 시작한다.
  bool ok = openRx(1, false, PIN_SCK_IN, PIN_WS_IN, PIN_SD_C, rxC)
         && openRx(0, true, PIN_SCK, PIN_WS, PIN_SD_AB, rxAB);
  if (ok) {
    gpio_set_drive_capability((gpio_num_t)PIN_WS, GPIO_DRIVE_CAP_1);
    ok = i2s_channel_enable(rxC) == ESP_OK && i2s_channel_enable(rxAB) == ESP_OK;
  }
  if (!ok) { stopAudio(); return false; }
  delay(300);  // INMP441 기동
  size_t n;    // 기동 중 쌓인 데이터 버림
  for (int i = 0; i < 4; i++) {
    i2s_channel_read(rxAB, bufAB, sizeof bufAB, &n, 100);
    i2s_channel_read(rxC, bufC, sizeof bufC, &n, 100);
  }
  return true;
}

// 한 채널을 꺼내 평균(DC)을 빼고 크기를 잰다.
static Level extract(const int32_t* src, int slot, float* dst) {
  double sum = 0, sq = 0;
  int32_t lo = INT32_MAX, hi = INT32_MIN;
  for (int i = 0; i < N_FFT; i++) {
    const int32_t v = src[2 * i + slot] >> 8;  // 24비트
    lo = min(lo, v); hi = max(hi, v);
    dst[i] = (float)v;
    sum += v;
  }
  const float mean = sum / N_FFT;
  for (int i = 0; i < N_FFT; i++) { dst[i] -= mean; sq += (double)dst[i] * dst[i]; }
  return { (float)(20.0 * log10(sqrt(sq / N_FFT) / 8388608.0 + 1e-10)), lo == hi };
}

// ---------- LED ----------
static void addPixel(int i, uint16_t hue, float w) {
  if (i < 0 || i >= NUM_LEDS || w <= 0) return;
  const int idx = REVERSE_LEDS ? NUM_LEDS - 1 - i : i;
  strip.setPixelColor(idx, strip.gamma32(strip.ColorHSV(hue, 255, (uint8_t)(255 * min(w, 1.0f)))));
}

static void showDirection() {
  const uint32_t age = millis() - lastHit;
  float vis = 0;
  if (everHit) vis = age <= HOLD_MS ? 1.0f : 1.0f - (float)(age - HOLD_MS) / FADE_MS;
  strip.clear();
  if (vis > 0) {
    const float t = constrain((lastDb - DB_MIN) / (DB_MAX - DB_MIN), 0.0f, 1.0f);
    const uint16_t hue = (uint16_t)(21845 * (1.0f - t));  // 작은 소리 초록 -> 큰 소리 빨강
    if (fabsf(angle) <= 90.0f) {
      const float pos = (angle + 90.0f) / 180.0f * (NUM_LEDS - 1);
      for (int i = 0; i < NUM_LEDS; i++) addPixel(i, hue, vis * (1.0f - fabsf(i - pos)));
    } else {  // 뒤쪽: 양 끝을 함께 켠다
      addPixel(0, hue, vis);
      addPixel(NUM_LEDS - 1, hue, vis);
    }
  }
  strip.show();
}

// ---------- 메인 ----------
void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);  // PC 가 없어도 멈추지 않게
  strip.begin();
  strip.setBrightness(LED_BRIGHTNESS);
  strip.clear();
  strip.show();
  delay(500);
  Serial.println("# sound_compass start");
  Serial.println("# D,ms,angle,dbA,dbB,dbC,lag,conf");
}

void loop() {
  static uint32_t lastRetry = 0, lastStat = 0;
  static bool faultPrinted = false;

  if (!rxAB) {
    showFault();
    if (millis() - lastRetry < 1000) { delay(20); return; }
    lastRetry = millis();
    if (!wsLineOk()) {
      Serial.println("# FAULT WS line stuck: check GPIO11/12 and mic WS wiring for a short to GND");
      return;
    }
    if (!startAudio()) { Serial.println("# FAULT I2S init"); return; }
    Serial.println("# audio started");
  }

  size_t nAB = 0, nC = 0;
  const bool okAB = i2s_channel_read(rxAB, bufAB, sizeof bufAB, &nAB, 200) == ESP_OK && nAB == sizeof bufAB;
  const bool okC = i2s_channel_read(rxC, bufC, sizeof bufC, &nC, 200) == ESP_OK && nC == sizeof bufC;
  if (!wsToggling()) {
    Serial.println("# FAULT WS lost while running");
    stopAudio();
    lastRetry = millis();
    return;
  }
  if (!okAB) return;

  Level la = extract(bufAB, 0, sigA), lb = extract(bufAB, 1, sigB);
  Level c0 = { -200, true };
  if (okC) {  // C 의 L/R 설정에 따라 데이터가 있는 슬롯을 쓴다
    c0 = extract(bufC, 0, sigC);
    if (c0.dead) c0 = extract(bufC, 1, sigC);
  }

  if (millis() - lastStat >= 1000) {
    lastStat = millis();
    Serial.printf("# level A %.1f%s B %.1f%s C %.1f%s noise %.1f\n", la.db, la.dead ? " DEAD" : "",
                  lb.db, lb.dead ? " DEAD" : "", c0.db, c0.dead ? " DEAD" : "", noiseDb);
  }
  if (la.dead || lb.dead) {  // 한쪽이라도 죽으면 방향을 만들어내지 않는다
    if (!faultPrinted) Serial.println("# FAULT mic A or B has no data");
    faultPrinted = true;
    showFault();
    return;
  }
  faultPrinted = false;

  const float db = max(la.db, lb.db);
  const bool loud = db > DB_MIN && db > noiseDb + DB_OVER_NOISE;
  // 조용해지면 빨리, 시끄러워지면 천천히 따라간다
  noiseDb += (db - noiseDb) * (db < noiseDb ? 0.1f : 0.005f);

  if (loud) {
    const int limit = doa::maxLag(MIC_DISTANCE);
    doa::Lag r = doa::estimateLag(sigA, sigB, limit);
    if (r.conf >= MIN_CONF) {
      const int lag = SWAP_AB ? -r.lag : r.lag;
      float a = doa::angleFromDt((float)lag / FS);
#if USE_MIC_C
      if (okC && !c0.dead) {
        // C 가 A,B 평균보다 먼저 도착하면 C 쪽 소리
        const int lim = doa::maxLag(fabsf(MIC_C_FORWARD) + MIC_DISTANCE / 2);
        const doa::Lag ca = doa::estimateLag(sigC, sigA, lim), cb = doa::estimateLag(sigC, sigB, lim);
        if (ca.conf >= MIN_CONF && cb.conf >= MIN_CONF) {
          const bool onCSide = ca.lag + cb.lag < 0;
          a = doa::mergeFrontBack(a, onCSide != (MIC_C_FORWARD > 0));
        }
      }
#endif
      angle = a;
      lastDb = db;
      lastHit = millis();
      everHit = true;
      Serial.printf("D,%lu,%.1f,%.1f,%.1f,%.1f,%d,%.2f\n", (unsigned long)lastHit, angle, la.db, lb.db, c0.db, lag, r.conf);
    }
  }
  showDirection();
}
