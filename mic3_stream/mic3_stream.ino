// mic3_stream - 3x INMP441 -> Wi-Fi UDP -> UNO Q (unoq/doa_server.py) -> angle back -> LED
//
// The ESP32-S3 only captures and shows; the direction is computed on the Arduino UNO Q
// (Linux, Python + numpy) with the same GCC-PHAT/SRP algorithm as mic3_doa.
//
//   I2S (A,B,C) -> 150 Hz HPF -> int16 x STREAM_GAIN -> UDP "SC" packets (128 frames each)
//   UDP "SR" result packets  -> ledShow(angle)
//
// Copied unchanged from mic3_doa: I2S setup (I2S0 bit_shift = false, I2S1 default),
// micsDrive() CAP3, restart on DMA overflow / mostly-zero data, 150 Hz biquad HPF,
// clip watch, ledShow() with the measured-layout LED mapping, HOLD_MS.
//
// Tasks (so Wi-Fi never blocks the I2S reads):
//   audioTask (core 1, prio 10): I2S read -> HPF -> int16 packet -> xQueueSend(.., 0)
//                                (queue full = packet dropped and counted, never waits)
//   netTask   (core 0, prio 5) : queue -> sendto() (non-blocking socket), poll results
//   mdnsTask  (core 0, prio 2) : resolves UNOQ_HOST.local; until then UNOQ_IP_FALLBACK
//   loop()    (core 1, prio 1) : LED, serial stats once per second, serial commands
//
// Diagnostics (2026-12-03: on the bench the stream had DMA overflows ~2-3/s, resyncs ~3/s and
// B/C at -12..-23 dBFS with clips and zeros, while mic3_doa without Wi-Fi was clean).
// Serial commands, one character, no reboot (each mode change zeroes the counters):
//   '0' Wi-Fi off (WiFi.mode(WIFI_OFF))       '1' Wi-Fi connected, nothing sent
//   '2' send at the lowest TX power (2 dBm)    '3' normal (send at the default TX power)
//   'z' toggle "0.5 s of mostly-zero data -> restart I2S" (default on)
// The audio task builds and queues packets the same way in every mode; in modes 0/1 the
// net task just empties the queue ("held"), so only the radio activity changes.
// [stat] adds resync causes, per-stage max time over the last second, raw clip / zero share,
// and the minimum free stack of each task.
//
// Boot trace (2026-12-03: after uploading 06a7b15 the USB port never came back): setup() waits
// 2 s first (so the port can enumerate even if a later step resets the chip), prints
// esp_reset_reason() and "[boot] step N" before each init step. The last step reached is kept
// in RTC memory and printed on the next boot. After a brownout reset the sketch starts with
// Wi-Fi off (mode 0) so a Wi-Fi-current reset loop cannot repeat; press '3' to turn it on.
//
// Wi-Fi credentials and the UNO Q host live in secrets.h (git-ignored).
// Copy secrets.example.h to secrets.h and fill it in.
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_attr.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <Adafruit_NeoPixel.h>
#include "lwip/sockets.h"
#include <math.h>
#include <atomic>
#include "config.h"
#include "result_guard.h"
#include "dma_neopixel.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "mic3_stream: copy secrets.example.h to secrets.h and fill in WIFI_SSID / WIFI_PASS"
#endif

// what drawDirection() lit, for the 'r' test printout. Defined above every function so the
// prototypes Arduino generates for the .ino can use it.
struct LedFrame { float mirror; int lit[5]; int n; };

static_assert(REAR_MODE >= 0 && REAR_MODE <= 2, "REAR_MODE must be 0, 1 or 2");
static_assert(NUM_LED == 41, "LED mapping requires A=0, B=20, C=40 on a 41-pixel strip");

// ---------------- audio ----------------
#define FS          16000
#define HOP         256        // frames per I2S read (16 ms) = 2 packets
#define DMA_DESC    8          // 8 x 256 frames = 128 ms of slack before overflow
#define HPF_FC      150.0f     // Hz, 2nd-order Butterworth high-pass (Q = 0.7071)
#define CLIP_LEVEL  8000000    // |raw>>8| at or above this counts as clipped (FS = 8388608)
#define CLIP_PCT    1.0f       // warn when clipped share in a 100 ms window exceeds this
#define WATCH_FR    (FS / 10)  // 100 ms window for clip / zero watch

// ---------------- stream ----------------
// int16 scale: s16 = HPF output (full scale 1.0) x 32768 x STREAM_GAIN, saturated.
// Gain 4 clipped real clap/voice peaks even when FLAG_CLIP was clear. Gain 1 keeps
// the input headroom; quiet -66dBFS is still about 16 RMS counts in int16.
// doa_server.py must use the same gain to recover the original input levels.
#define STREAM_GAIN  1.0f
#define PKT_FRAMES   128       // 8 ms per packet
#define PKT_VERSION  1
#define FLAG_RESYNC  0x01      // first packet after an I2S (re)start: stream discontinuity
#define FLAG_SAT     0x02      // at least one int16 sample saturated in this packet
#define FLAG_CLIP    0x04      // at least one raw sample >= CLIP_LEVEL in this packet
#define FLAG_BAD_AUDIO 0x08    // at least one raw channel is constant/missing
#define QUEUE_PKTS   8         // bound queued audio latency to 64 ms
#define UDP_PORT     4210      // doa_server.py listens here; the ESP32 binds the same port
#define LINK_LOST_MS 3000      // no result for this long -> clear LEDs and log link loss
#define RERESOLVE_MS 10000     // no result for this long -> query mDNS again (IP may change)
#define RESULT_MAX_AGE_MS 300

// little-endian on both ends (ESP32 and the UNO Q's ARM64 are both little-endian)
struct __attribute__((packed)) AudioPkt {
  char magic[2];               // "SC"
  uint8_t version;             // PKT_VERSION
  uint8_t flags;               // FLAG_*
  uint32_t seq;                // +1 per packet produced (dropped packets leave a gap)
  int16_t s[PKT_FRAMES * 3];   // A,B,C interleaved, same instant per triple
};
static_assert(sizeof(AudioPkt) == 776, "audio packet must be 776 bytes");

struct __attribute__((packed)) ResultPkt {
  char magic[2];               // "SR"
  uint32_t seq;                // seq of the newest audio packet the server had used
  int16_t angle;               // deg 0..359, -1 = nothing
  uint8_t conf;                // confidence x 100
};
static_assert(sizeof(ResultPkt) == 9, "result packet must be 9 bytes");

// ---------------- geometry (only for the LED mapping) ----------------
#define D_AB_CM   18.0f        // measured hole-center chords (mics glued on the cap, 2026-12-02)
#define D_BC_CM   18.0f
#define D_CA_CM   20.5f

// ---------------- LED ----------------
#define HOLD_MS   1500         // LED hold after last detection

i2s_chan_handle_t rx0, rx1;
static int32_t buf0[HOP * 2];  // A,B interleaved
static int32_t buf1[HOP];      // C

struct Biquad { float x1, x2, y1, y2; bool primed; };
static Biquad hpf[3];
static float hb0, hb1, hb2, ha1, ha2;
static float micAng[3];

static QueueHandle_t pktQ;
static int sock = -1;
static volatile uint32_t targetIp = 0;         // network byte order, 0 = none yet
static volatile bool targetFromMdns = false;
static volatile bool resolveNow = true;

// ---------------- diagnostics state ----------------
static volatile int netMode = 3;               // '0'..'3', see header
static volatile uint32_t wifiEpoch = 0;        // +1 on every mode change
static volatile bool txPowerApplied = false;   // net task applies the mode's TX power once connected
static volatile int defaultTxPower = 0;        // quarter-dBm, captured at the first connection
// failed setTxPower(), printed by loop() as a "[mode N]" line
static volatile bool txPowerFailed = false;
static volatile int txFailMode = 0, txFailWanted = 0, txFailActual = 0;   // powers in quarter-dBm
static volatile bool autoZeroRestart = true;   // 'z'

// counters: each index has one writer task; [stat] prints value - base (base = at mode change)
enum { C_MADE, C_QDROP, C_NETDROP, C_HELD, C_SENT, C_ERR, C_RES, C_SAT,
       C_RS_OVF, C_RS_ZERO, C_RS_OTHER, C_SHORT, C_REJECTED_RES, C_LINKLOSS, NCNT };
static std::atomic<uint32_t> cnt[NCNT];
static uint32_t cntBase[NCNT], ovfBase = 0;
static inline void bump(int i) { cnt[i].fetch_add(1, std::memory_order_relaxed); }

// per-stage max time in microseconds over the current 1 s window (loop() reads and clears)
enum { T_READ, T_CYCLE, T_PROC, T_SEND, T_RECV, T_LED, T_SER, NT };
static std::atomic<uint32_t> tMax[NT];
static inline void tNote(int i, uint32_t us) {
  uint32_t old = tMax[i].load(std::memory_order_relaxed);
  while (us > old && !tMax[i].compare_exchange_weak(old, us, std::memory_order_relaxed)) {}
}
static inline uint32_t nowUs() { return (uint32_t)esp_timer_get_time(); }

// boot trace kept across resets (RTC memory; lost on power-on, maybe on brownout)
#define BOOT_MAGIC 0x5C0B0071u
#define BOOT_RUNNING 100                       // step value once loop() ran 5 s
RTC_NOINIT_ATTR static uint32_t rtcMagic, rtcStep, rtcBoots;
static uint32_t prevStep = 0, prevBoots = 0;
static bool prevValid = false;

static TaskHandle_t hAudio = NULL, hNet = NULL, hMdns = NULL, hLoop = NULL;

static volatile uint32_t ovf0 = 0, ovf1 = 0;
static std::atomic<uint32_t> lastSentSeq{0}, lastSentMs{0}, minimumResultSeq{0};
// Owned only by netTask. Match each response to its actual send time, rather than
// mistaking the age of the last 100ms report for the network round-trip time.
struct SendStamp { uint32_t seq = 0, ms = 0; bool valid = false; };
static SendStamp sendStamps[64];
static std::atomic<bool> audioFault{true};
static volatile float lvlDb[3] = { -999, -999, -999 };
static volatile float clip1s[3], zero1s[3];   // raw clip / exact-zero share over the last 1 s, %
// events for loop() to print
static volatile float clipPct[3];
static volatile bool clipEvent = false, zeroEvent = false;
// A complete response is published atomically to the LED and resolver tasks.
using soundcap::ResultState;
static ResultState resultState;
static portMUX_TYPE resultMux = portMUX_INITIALIZER_UNLOCKED;
static soundcap::ResultState getResult() {
  portENTER_CRITICAL(&resultMux);
  ResultState r = resultState;
  portEXIT_CRITICAL(&resultMux);
  return r;
}

DmaNeoPixel strip(NUM_LED, PIN_LED, LED_PIXEL_TYPE);
static bool ledTestActive = false;
static uint32_t ledTestStarted = 0;
static int ledTestStep = -1;
static bool ledUniversalTest = false;
static bool rearTestActive = false;           // 'r' rear display test
static int rearTestStep = -1;                 // step drawn so far, -1 = none yet
static uint32_t rearTestStarted = 0;
static uint32_t lastWhiteRefresh = 0;

// ---------------- I2S (same as mic3_doa) ----------------
static bool IRAM_ATTR onOvf0(i2s_chan_handle_t h, i2s_event_data_t *e, void *u) { ovf0 = ovf0 + 1; return false; }
static bool IRAM_ATTR onOvf1(i2s_chan_handle_t h, i2s_event_data_t *e, void *u) { ovf1 = ovf1 + 1; return false; }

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

// ---------------- high-pass pre-filter (same as mic3_doa) ----------------
// RBJ cookbook HPF, Q = 1/sqrt(2) (Butterworth), direct form I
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
// cause: C_RS_OVF (DMA overflow), C_RS_ZERO (0.5 s mostly zero), C_RS_OTHER (anything else)
static void micsResync(int cause) {
  i2s_channel_disable(rx0);                   // master off -> clocks stop
  i2s_channel_disable(rx1);
  i2s_channel_enable(rx1);                    // slave first
  i2s_channel_enable(rx0);
  micsDrive();
  hpfReset();
  bump(cause);
}

// reads one hop; returns frames read (A,B,C aligned)
static int micsRead() {
  size_t r0 = 0, r1 = 0;
  esp_err_t a = i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, 100);
  esp_err_t c = i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, 100);
  // Never concatenate unmatched channel counts: it silently shifts C against A/B.
  return a == ESP_OK && c == ESP_OK && r0 == sizeof(buf0) && r1 == sizeof(buf1) ? HOP : 0;
}

// ---------------- geometry (mic angles for the LED mapping; same math as mic3_doa) ----------------
static void geomInit() {
  float x[3], y[3];
  x[0] = 0; y[0] = 0;
  x[1] = D_AB_CM; y[1] = 0;
  x[2] = (D_AB_CM * D_AB_CM + D_CA_CM * D_CA_CM - D_BC_CM * D_BC_CM) / (2.0f * D_AB_CM);
  y[2] = sqrtf(D_CA_CM * D_CA_CM - x[2] * x[2]);
  float gx = (x[0] + x[1] + x[2]) / 3.0f, gy = (y[0] + y[1] + y[2]) / 3.0f;
  float rot = atan2f(y[0] - gy, x[0] - gx);   // Mic A at 0 deg, increasing toward B
  for (int m = 0; m < 3; m++) {
    float deg = (atan2f(y[m] - gy, x[m] - gx) - rot) * 180.0f / (float)M_PI;
    while (deg < 0) deg += 360.0f;
    while (deg >= 360.0f) deg -= 360.0f;
    micAng[m] = deg;
  }
  micAng[0] = 0.0f;
}

// ---------------- LED (same mapping as mic3_doa) ----------------
// strip runs A(0) -> B(20) -> C(40). LEDs 0..20 map linearly to 0..micAng[B] and
// LEDs 20..40 to micAng[B]..micAng[C] (green, 5-pixel spread). C -> A (micAng[C]..360) has no
// LEDs; how that rear arc is shown depends on REAR_MODE (config.h). One angle at a time, so
// green (front) and red (rear) are never lit together.
// No idle markers or link-status colors: normal operation displays only sound direction.
static void spread5(float pos, bool red, LedFrame &f) {  // centre 80, +-1 20, +-2 4
  int c = (int)lroundf(pos);
  for (int o = -2; o <= 2; o++) {
    int i = c + o; if (i < 0 || i >= NUM_LED) continue;
    int v = o == 0 ? 80 : (abs(o) == 1 ? 20 : 4);
    if (red) strip.setPixelColor(i, v, 0, 0); else strip.setPixelColor(i, 0, v, 0);
    f.lit[f.n++] = i;
  }
}

static float angleToPos(float ang) {           // 0..micAng[C] -> LED position 0..40
  float aB = micAng[1], aC = micAng[2];
  return ang <= aB ? 20.0f * ang / aB : 20.0f + 20.0f * (ang - aB) / (aC - aB);
}

// draws one direction into the cleared strip (no show); returns what was lit
static LedFrame drawDirection(float ang) {
  LedFrame f = { -1.0f, {0}, 0 };
  if (ang < 0) return f;
  float aC = micAng[2];
  if (ang <= aC) { spread5(angleToPos(ang), false, f); return f; }
#if REAR_MODE == 1
  float aB = micAng[1];
  // behind the wearer: mirror front/back across the left-right axis (perpendicular to B)
  f.mirror = fmodf(2.0f * aB + 180.0f - ang + 720.0f, 360.0f);
  spread5(angleToPos(f.mirror), true, f);
#elif REAR_MODE == 2
  strip.setPixelColor(20, 60, 0, 0); f.lit[f.n++] = 20;
#else
  int end = ang < (aC + 360.0f) / 2.0f ? 40 : 0;   // nearer end, split at the middle of the gap
  strip.setPixelColor(end, 60, 0, 0); f.lit[f.n++] = end;
#endif
  return f;
}

static void ledShow(int ang) {
  if (!USE_LED || ledTestActive || rearTestActive || LED_SOLID_WHITE_TEST) return;
  uint32_t t0 = nowUs();
  strip.clear();
  drawDirection((float)ang);
  strip.show();
  tNote(T_LED, nowUs() - t0);
}

// 'r': rear display test, 2 s each. Audio capture and UNO Q processing continue; incoming
// directions are not drawn until the test ends.
static const float REAR_TEST_DEG[3] = { 295.7f, 235.0f, 355.0f };   // straight behind, near C end, near A end
static void rearTestTick() {
  if (!rearTestActive) return;
  int step = (millis() - rearTestStarted) / 2000;
  if (step == rearTestStep) return;
  if (step >= 3) {
    rearTestActive = false;
    ledShow(-1);
    Serial.println("[rear-test] done; sound direction display resumed");
    return;
  }
  rearTestStep = step;
  strip.clear();
  LedFrame f = drawDirection(REAR_TEST_DEG[step]);
  strip.show();
  char lit[40]; int p = 0;
  for (int i = 0; i < f.n; i++) p += snprintf(lit + p, sizeof(lit) - p, i ? ",%d" : "%d", f.lit[i]);
  Serial.printf("[rear-test] step %d: input %.1f deg | mirror %s | REAR_MODE %d | LEDs %s (red)\n",
                step + 1, REAR_TEST_DEG[step], f.mirror >= 0 ? String(f.mirror, 1).c_str() : "-",
                REAR_MODE, lit);
}

// A non-blocking output test: audio capture and UNO Q processing continue throughout.
static void ledTestTick() {
  if (LED_SOLID_WHITE_TEST) {
    if (millis() - lastWhiteRefresh >= 100) {
      lastWhiteRefresh = millis();
      strip.fill(strip.Color(LED_WHITE_LEVEL, LED_WHITE_LEVEL, LED_WHITE_LEVEL));
      strip.show();
    }
    return;
  }
  if (!ledTestActive) return;
  if (ledUniversalTest) {
    if (ledTestStep < 0) {
      // 164 identical bytes also fill all 41 RGB pixels: independent of RGB/W byte order.
      strip.updateType(NEO_GRBW + NEO_KHZ800);
      strip.fill(strip.Color(8, 8, 8, 8));
      strip.show();
      ledTestStep = 0;
      Serial.println("[led-test] universal WHITE: 164 identical bytes, hold 60 seconds");
    }
    if (millis() - ledTestStarted < 60000) return;
    ledUniversalTest = false; ledTestActive = false;
    strip.clear(); strip.show();
    strip.updateType(LED_PIXEL_TYPE);
    ledShow(-1);
    Serial.println("[led-test] universal test done; configured format restored");
    return;
  }
  int step = (millis() - ledTestStarted) / 3000;
  if (step == ledTestStep) return;
  ledTestStep = step;
  if (step >= 4) {
    ledTestActive = false;
    ledShow(-1);
    Serial.println("[led-test] done; sound direction display resumed");
    return;
  }
  strip.clear();
  if (step == 0) strip.setPixelColor(0, 60, 0, 0);
  if (step == 1) strip.setPixelColor(20, 0, 60, 0);
  if (step == 2) strip.setPixelColor(40, 0, 0, 60);
  if (step == 3) strip.fill(strip.Color(8, 8, 8));
  strip.show();
  Serial.printf("[led-test] step %d: %s\n", step,
      step == 0 ? "first pixel RED" : step == 1 ? "middle pixel GREEN" :
      step == 2 ? "last pixel BLUE" : "all 41 pixels dim WHITE");
}

// ---------------- audio task ----------------
static inline int16_t toS16(float y, bool &sat) {
  float v = y * (32768.0f * STREAM_GAIN);
  if (v > 32767.0f) { sat = true; return 32767; }
  if (v < -32768.0f) { sat = true; return -32768; }
  return (int16_t)lrintf(v);
}

static void audioTask(void *) {
  static AudioPkt pkt;
  pkt.magic[0] = 'S'; pkt.magic[1] = 'C'; pkt.version = PKT_VERSION;
  uint32_t seq = 0;
  int fi = 0;                                  // frames filled in pkt
  uint8_t flags = FLAG_RESYNC;                 // first packet starts a new stream
  double lvlSq[3] = { 0, 0, 0 }; uint32_t lvlN = 0;
  uint32_t zc[3] = { 0, 0, 0 }, clipN[3] = { 0, 0, 0 }, winN = 0;
  uint32_t zc1[3] = { 0, 0, 0 }, clip1[3] = { 0, 0, 0 };   // 1 s raw clip / zero per channel
  int zeroWins = 0;
  uint32_t lastOvf0 = ovf0, lastOvf1 = ovf1;
  uint32_t lastReadStart = 0;

  for (;;) {
    uint32_t tr = nowUs();
    if (lastReadStart) tNote(T_CYCLE, tr - lastReadStart);   // read start to read start (16 ms nominal)
    lastReadStart = tr;
    int n = micsRead();
    uint32_t tp = nowUs();
    tNote(T_READ, tp - tr);                    // includes waiting for the DMA: ~16 ms is normal
    if (n != HOP) {
      bump(C_SHORT);                           // (that would starve loop() and IDLE on core 1)
      audioFault = true;
      minimumResultSeq = seq;
      xQueueReset(pktQ);
      micsResync(C_RS_OTHER);
      lastOvf0 = ovf0; lastOvf1 = ovf1;
      fi = 0; flags = FLAG_RESYNC;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (ovf0 != lastOvf0 || ovf1 != lastOvf1) {  // DMA overflow -> resync, drop this hop
      audioFault = true;
      minimumResultSeq = seq;
      xQueueReset(pktQ);
      micsResync(C_RS_OVF);
      lastOvf0 = ovf0; lastOvf1 = ovf1;
      fi = 0; flags = FLAG_RESYNC;
      continue;
    }

    bool bad = false;
    for (int m = 0; m < 3; m++) {
      int32_t lo = INT32_MAX, hi = INT32_MIN;
      for (int i = 0; i < n; i++) {
        int32_t s = (m == 2 ? buf1[i] : buf0[2 * i + m]) >> 8;
        lo = min(lo, s); hi = max(hi, s);
      }
      bad |= lo == hi;
    }
    audioFault = bad;
    if (bad) minimumResultSeq = seq;

    for (int i = 0; i < n; i++) {
      if (bad) flags |= FLAG_BAD_AUDIO;
      int32_t s[3] = { buf0[2 * i] >> 8, buf0[2 * i + 1] >> 8, buf1[i] >> 8 };
      bool sat = false;
      for (int m = 0; m < 3; m++) {
        if (s[m] >= CLIP_LEVEL || s[m] <= -CLIP_LEVEL) { clipN[m]++; clip1[m]++; flags |= FLAG_CLIP; }
        float y = hpfRun(hpf[m], s[m] / 8388608.0f);
        lvlSq[m] += y * y;
        pkt.s[fi * 3 + m] = toS16(y, sat);
      }
      if (sat) { flags |= FLAG_SAT; bump(C_SAT); }
      if (buf0[2 * i] == 0) { zc[0]++; zc1[0]++; }
      if (buf0[2 * i + 1] == 0) { zc[1]++; zc1[1]++; }
      if (buf1[i] == 0) { zc[2]++; zc1[2]++; }

      if (++fi == PKT_FRAMES) {
        pkt.flags = flags;
        pkt.seq = seq++;
        bump(C_MADE);
        if (xQueueSend(pktQ, &pkt, 0) != pdTRUE) bump(C_QDROP);   // never wait
        fi = 0; flags = 0;
      }
    }
    lvlN += n;
    winN += n;

    if (winN >= WATCH_FR) {                    // 100 ms: clip and dead-mic watch
      bool clip = false;
      for (int m = 0; m < 3; m++) {
        float pct = 100.0f * clipN[m] / winN;
        clipPct[m] = pct;
        if (pct > CLIP_PCT) clip = true;
      }
      if (clip) clipEvent = true;
      if (zc[0] > winN * 0.95f || zc[1] > winN * 0.95f || zc[2] > winN * 0.95f || bad) {
        zeroEvent = true;
        if (!autoZeroRestart) zeroWins = 0;
        else if (++zeroWins >= 5) {            // 0.5 s mostly 0 -> restart I2S ('z' turns this off)
          zeroWins = 0;
          audioFault = true;
          minimumResultSeq = seq;
          xQueueReset(pktQ);
          micsResync(C_RS_ZERO);
          lastOvf0 = ovf0; lastOvf1 = ovf1;
          fi = 0; flags = FLAG_RESYNC;
        }
      } else zeroWins = 0;
      memset(zc, 0, sizeof(zc)); memset(clipN, 0, sizeof(clipN)); winN = 0;
    }
    if (lvlN >= FS) {                          // 1 s levels and raw clip / zero share for [stat]
      for (int m = 0; m < 3; m++) {
        lvlDb[m] = 10.0f * log10f(lvlSq[m] / lvlN + 1e-20);
        clip1s[m] = 100.0f * clip1[m] / lvlN;
        zero1s[m] = 100.0f * zc1[m] / lvlN;
      }
      lvlSq[0] = lvlSq[1] = lvlSq[2] = 0; lvlN = 0;
      memset(zc1, 0, sizeof(zc1)); memset(clip1, 0, sizeof(clip1));
    }
    tNote(T_PROC, nowUs() - tp);               // filter + int16 packing + queue (+ zero-restart resync)
  }
}

// ---------------- network ----------------
static void sockOpen() {
  sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock < 0) return;
  struct sockaddr_in a = {};
  a.sin_family = AF_INET; a.sin_port = htons(UDP_PORT); a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(sock, (struct sockaddr *)&a, sizeof(a)) < 0) { close(sock); sock = -1; return; }
  fcntl(sock, F_SETFL, O_NONBLOCK);
}

static void pollResults() {
  uint8_t b[32];
  for (;;) {
    sockaddr_in source = {}; socklen_t size = sizeof(source);
    int len = recvfrom(sock, b, sizeof(b), MSG_DONTWAIT, (sockaddr*)&source, &size);
    if (len <= 0) return;
    if (len != (int)sizeof(ResultPkt) || b[0] != 'S' || b[1] != 'R' ||
        source.sin_addr.s_addr != targetIp || source.sin_port != htons(UDP_PORT)) continue;
    ResultPkt r; memcpy(&r, b, sizeof(r));
    const ResultState previous = getResult();
    const SendStamp stamp = sendStamps[r.seq % 64];
    uint32_t receivedAt = millis();
    if (!soundcap::resultValueValid(r.angle, r.conf) ||
        !stamp.valid || stamp.seq != r.seq || receivedAt - stamp.ms > RESULT_MAX_AGE_MS ||
        receivedAt - lastSentMs.load() > RESULT_MAX_AGE_MS ||
        !soundcap::resultFresh(r.seq, lastSentSeq.load(), minimumResultSeq.load(),
                              previous.count != 0, previous.seq, RESULT_MAX_AGE_MS * FS / PKT_FRAMES / 1000)) {
      bump(C_REJECTED_RES);
      continue;
    }
    portENTER_CRITICAL(&resultMux);
    resultState.angle = r.angle; resultState.conf = r.conf; resultState.seq = r.seq;
    resultState.ms = receivedAt; resultState.count++;
    resultState.rttMs = receivedAt - stamp.ms;
    portEXIT_CRITICAL(&resultMux);
    bump(C_RES);
  }
}

static void netTask(void *) {
  static AudioPkt pkt;
  uint32_t lastReconnect = 0;
  for (;;) {
    int mode = netMode;
    if (mode == 0) {                           // Wi-Fi off: just keep the queue empty
      if (xQueueReceive(pktQ, &pkt, pdMS_TO_TICKS(10)) == pdTRUE) bump(C_HELD);
      continue;
    }
    if (WiFi.status() != WL_CONNECTED) {
      if (sock >= 0) { close(sock); sock = -1; }
      while (xQueueReceive(pktQ, &pkt, 0) == pdTRUE) bump(C_NETDROP);
      if (millis() - lastReconnect > 10000) { lastReconnect = millis(); WiFi.reconnect(); }
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    if (!txPowerApplied) {                     // once per connection / mode change
      txPowerApplied = true;                   // clear the request first, then read the mode: a mode
      int m = netMode;                         // change during this block is applied on the next pass
      if (m == 0) continue;                    // Wi-Fi is being switched off: nothing to set
      if (defaultTxPower == 0) defaultTxPower = (int)WiFi.getTxPower();
      // 2 dBm is the lowest value esp_wifi_set_max_tx_power() accepts (8..84 quarter-dBm).
      // WIFI_POWER_MINUS_1dBm (-4) is rejected, so mode 2 used to stay at 20 dBm (2026-12-03 14:52 log).
      wifi_power_t want = m == 2 ? WIFI_POWER_2dBm : (wifi_power_t)defaultTxPower;
      if (!WiFi.setTxPower(want)) {
        txFailMode = m; txFailWanted = (int)want; txFailActual = (int)WiFi.getTxPower();
        txPowerFailed = true;
      }
    }
    if (sock < 0) { sockOpen(); if (sock < 0) { vTaskDelay(pdMS_TO_TICKS(500)); continue; } }

    if (xQueueReceive(pktQ, &pkt, pdMS_TO_TICKS(10)) == pdTRUE) {
      uint32_t ip = targetIp;
      if (mode == 1) bump(C_HELD);             // connected, nothing sent
      else if (ip == 0) bump(C_NETDROP);
      else {
        struct sockaddr_in to = {};
        to.sin_family = AF_INET; to.sin_port = htons(UDP_PORT); to.sin_addr.s_addr = ip;
        uint32_t t0 = nowUs();
        uint32_t sentAt = millis();
        int r = sendto(sock, &pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to));
        tNote(T_SEND, nowUs() - t0);
        if (r == (int)sizeof(pkt)) {
          sendStamps[pkt.seq % 64] = {pkt.seq, sentAt, true};
          bump(C_SENT); lastSentSeq = pkt.seq; lastSentMs = sentAt;
        }
        else bump(C_ERR);                      // e.g. lwIP out of buffers: drop, keep going
      }
    }
    uint32_t t1 = nowUs();
    pollResults();
    tNote(T_RECV, nowUs() - t1);
  }
}

// mDNS lookup runs here so a 1.5 s query never stalls the audio stream
static void mdnsTask(void *) {
  bool mdnsUp = false;
  uint32_t lastTry = 0, epoch = wifiEpoch;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(200));
    if (epoch != wifiEpoch) { epoch = wifiEpoch; resolveNow = true; }
    if (netMode == 0 || WiFi.status() != WL_CONNECTED) { resolveNow = true; continue; }
    if (!mdnsUp) mdnsUp = MDNS.begin("soundcap");
    const ResultState reply = getResult();
    uint32_t now = millis();  // sample AFTER the shared reply timestamp; avoid unsigned underflow
    bool stale = now - reply.ms > RERESOLVE_MS;
    if (netMode == 1) stale = false;           // nothing sent in mode 1, so no results expected
    if (!(resolveNow || (stale && now - lastTry > RERESOLVE_MS))) continue;
    lastTry = now;
    resolveNow = false;
    IPAddress ip = mdnsUp ? MDNS.queryHost(UNOQ_HOST, 1500) : IPAddress();
    if ((uint32_t)ip != 0) {
      targetIp = (uint32_t)ip; targetFromMdns = true;
    } else if (!targetFromMdns || targetIp == 0) {
      IPAddress fb;
      if (fb.fromString(UNOQ_IP_FALLBACK)) { targetIp = (uint32_t)fb; targetFromMdns = false; }
    }
  }
}

// ---------------- diagnostics: modes and counters ----------------
static const char *modeName(int m) {
  switch (m) {
    case 0: return "Wi-Fi off";
    case 1: return "Wi-Fi connected, no send";
    case 2: return "send at lowest TX power (2 dBm)";
    default: return "normal (send at default TX power)";
  }
}

static void zeroCounters() {
  for (int i = 0; i < NCNT; i++) cntBase[i] = cnt[i];
  ovfBase = ovf0 + ovf1;
}
static inline uint32_t since(int i) { return cnt[i] - cntBase[i]; }

static void setMode(int m) {
  if (m == 0) {
    netMode = 0;                               // net task stops touching the radio first
    delay(30);
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  } else {
    if (WiFi.getMode() != WIFI_STA) {          // from mode 0 or a safe start (Wi-Fi never started)
      WiFi.mode(WIFI_STA);
      WiFi.setSleep(false);
      WiFi.setAutoReconnect(true);
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    netMode = m;
    txPowerApplied = false;                    // after netMode: net task sets the TX power once connected
  }
  wifiEpoch = wifiEpoch + 1;
  zeroCounters();
  Serial.printf("[mode %d] %s\n", m, modeName(m));
}

static void serialCommands() {
  while (Serial.available() > 0) {
    int ch = Serial.read();
    if (ch >= '0' && ch <= '3') setMode(ch - '0');
    else if (ch == 'r' || ch == 'R') {
      if (LED_SOLID_WHITE_TEST || ledTestActive) {
        Serial.println("[rear-test] another LED test is running; try again after it ends");
        continue;
      }
      rearTestActive = true; rearTestStep = -1; rearTestStarted = millis();   // first tick draws step 1
      Serial.printf("[rear-test] REAR_MODE %d: 295.7 (behind) -> 235 (near C end) -> 355 (near A end), 2 s each\n",
                    REAR_MODE);
    }
    else if (ch == 'u' || ch == 'l' || ch == 'L' || ch == 'w' || ch == 'g') {
      if (LED_SOLID_WHITE_TEST) {
        Serial.println("[led-test] continuous WHITE mode active; change LED_SOLID_WHITE_TEST to resume other displays");
        continue;
      }
      ledUniversalTest = ch == 'u';
      rearTestActive = false;                    // an LED test overrides the rear test
      if (ch == 'w' || ch == 'g') {
        strip.clear(); strip.show();
        strip.updateType((ch == 'w' ? NEO_GRBW : NEO_GRB) + NEO_KHZ800);
        Serial.printf("[led-test] format %s\n", ch == 'w' ? "GRBW (4 bytes/pixel)" : "GRB (3 bytes/pixel)");
      }
      ledTestActive = true; ledTestStarted = millis(); ledTestStep = -1;
      Serial.printf("[led-test] %d seconds, GPIO%d, %d pixels; microphones keep running\n",
                    ledUniversalTest ? 60 : 12, PIN_LED, NUM_LED);
    }
    else if (ch == 'z' || ch == 'Z') {
      autoZeroRestart = !autoZeroRestart;
      Serial.printf("[zero-restart %s] 0.5 s of mostly-zero data %s restart I2S\n",
                    autoZeroRestart ? "on" : "off", autoZeroRestart ? "will" : "will NOT");
    }
  }
}

// ---------------- boot trace ----------------
static const char *resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:    return "POWERON";
    case ESP_RST_EXT:        return "EXT";
    case ESP_RST_SW:         return "SW (esp_restart / upload)";
    case ESP_RST_PANIC:      return "PANIC (exception)";
    case ESP_RST_INT_WDT:    return "INT_WDT (interrupt watchdog)";
    case ESP_RST_TASK_WDT:   return "TASK_WDT (task watchdog)";
    case ESP_RST_WDT:        return "WDT (other watchdog)";
    case ESP_RST_DEEPSLEEP:  return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:   return "BROWNOUT (supply dropped)";
    case ESP_RST_USB:        return "USB";
    case ESP_RST_JTAG:       return "JTAG";
    case ESP_RST_PWR_GLITCH: return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP: return "CPU_LOCKUP";
    default:                 return "UNKNOWN";
  }
}

// one line per init step; the step is also kept in RTC memory for the next boot
static void bootStep(uint32_t n, const char *what) {
  rtcStep = n;
  Serial.printf("[boot] step %lu %s (t=%lu ms, heap %u)\n", (unsigned long)n, what,
                (unsigned long)millis(), (unsigned)ESP.getFreeHeap());
  delay(10);                                   // let the line leave before the next step
}

static uint32_t stackFree(TaskHandle_t h) { return h ? (uint32_t)uxTaskGetStackHighWaterMark(h) : 0; }

// ---------------- main ----------------
static int ledAngle = -1;
static uint32_t lastHit = 0, lastSeenRes = 0, lastStats = 0;
static bool linkWasLost = false;

void setup() {
  // previous boot's trail (RTC memory survives SW/WDT/panic resets)
  prevValid = rtcMagic == BOOT_MAGIC;
  prevStep = prevValid ? rtcStep : 0;
  prevBoots = prevValid ? rtcBoots : 0;
  rtcMagic = BOOT_MAGIC;
  rtcBoots = prevBoots + 1;
  rtcStep = 0;

  Serial.setTxBufferSize(4096);                // boot lines + [stat] must not be cut off
  Serial.begin(921600);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);                    // never block on USB
#endif
  delay(2000);                                 // port enumerates before any step that could reset
  esp_reset_reason_t rr = esp_reset_reason();
  Serial.printf("\n[mic3_stream] start | reset reason %d %s\n", (int)rr, resetName(rr));
  if (prevValid)
    Serial.printf("[boot] previous boot reached step %lu%s | boots since power-on %lu\n",
                  (unsigned long)prevStep, prevStep == BOOT_RUNNING ? " (running)" : "",
                  (unsigned long)rtcBoots);
  else
    Serial.println("[boot] no previous trail (power-on or RTC memory cleared)");
  bool safeStart = rr == ESP_RST_BROWNOUT;
  if (safeStart) {
    netMode = 0;
    Serial.println("[boot] previous reset was BROWNOUT -> starting with Wi-Fi off (mode 0). Press '3' to start Wi-Fi.");
  }

  bootStep(1, "geometry + HPF");
  geomInit();
  hpfInit();

  bootStep(2, "onboard RGB off + LED strip");
  rgbLedWrite(48, 0, 0, 0);                    // SuperMini onboard RGB LED (GPIO48) off
  rmtDeinit(48);                              // release Arduino's temporary RMT channel before DMA init
  if (USE_LED) {
    bool ready = strip.beginDma();
    if (!ready) Serial.println("!! LED output unavailable; microphone capture will continue");
    else if (LED_SOLID_WHITE_TEST) {
      ledTestTick();
      Serial.printf("[led] continuous WHITE: all %d pixels, GRB, level %d; direction display paused\n",
                    NUM_LED, LED_WHITE_LEVEL);
    } else ledShow(-1);
  }
  else pinMode(PIN_LED, INPUT);                // high-Z: don't back-power the strip through DIN

  if (!safeStart) {
    bootStep(3, "Wi-Fi STA begin");
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);                      // modem sleep adds 100 ms-scale latency and drops
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  } else bootStep(3, "Wi-Fi skipped (safe start)");

  bootStep(4, "packet queue");
  pktQ = xQueueCreate(QUEUE_PKTS, sizeof(AudioPkt));
  if (!pktQ) { Serial.println("!! packet queue alloc failed"); while (true) delay(1000); }

  bootStep(5, "I2S begin");
  micsBegin();

  bootStep(6, "drop startup reads");
  for (int i = 0; i < 8; i++) micsRead();      // drop ~128 ms startup zeros
  ovf0 = 0; ovf1 = 0;

  Serial.printf("[mic3_stream] mics A %.1f  B %.1f  C %.1f deg | packet %u B, %d frames, gain x%.0f | UNO Q %s.local (fallback %s):%d\n",
                micAng[0], micAng[1], micAng[2], (unsigned)sizeof(AudioPkt), PKT_FRAMES, STREAM_GAIN,
                UNOQ_HOST, UNOQ_IP_FALLBACK, UDP_PORT);
  Serial.printf("[mic3_stream] pins: SCK %d->%d WS %d->%d SD AB=%d C=%d LED=%d (%d pixels)\n",
                PIN_BCLK, PIN_BCLK_IN, PIN_WS, PIN_WS_IN, PIN_SD0, PIN_SD1, PIN_LED, NUM_LED);
  Serial.println("[mic3_stream] keys: 0 Wi-Fi off | 1 connect only | 2 send at 2 dBm | 3 normal | z zero-restart on/off | l LED test | w GRBW test | g GRB test | r rear test | u universal white");

  bootStep(7, "tasks audio/net/mdns");
  if (xTaskCreatePinnedToCore(audioTask, "audio", 4096, NULL, 10, &hAudio, 1) != pdPASS) Serial.println("!! audio task failed");
  if (xTaskCreatePinnedToCore(netTask, "net", 4096, NULL, 5, &hNet, 0) != pdPASS) Serial.println("!! net task failed");
  if (xTaskCreatePinnedToCore(mdnsTask, "mdns", 4096, NULL, 2, &hMdns, 0) != pdPASS) Serial.println("!! mdns task failed");
  hLoop = xTaskGetCurrentTaskHandle();
  zeroCounters();

  bootStep(8, "setup done");
  Serial.printf("[mode %d] %s\n", (int)netMode, modeName(netMode));
}

void loop() {
  uint32_t now = millis();
  if (rtcStep != BOOT_RUNNING && now > 7000) {  // ran ~5 s after setup: mark the boot as good
    rtcStep = BOOT_RUNNING;
    rtcBoots = 0;
    Serial.println("[boot] running (5 s after setup)");
  }
  serialCommands();

  // results from the UNO Q
  const ResultState result = getResult();
  now = millis();  // netTask may publish a reply while serialCommands() or audio preempts us
  uint32_t rc = result.count;
  if (rc != lastSeenRes) {
    lastSeenRes = rc;
    int a = result.angle;
    if (a == -2) { ledAngle = -1; ledShow(-1); }
    if (a >= 0 && a < 360 && !audioFault) { ledAngle = a; lastHit = now; ledShow(ledAngle); }
    if (linkWasLost) { linkWasLost = false; Serial.println("[link] replies resumed"); ledShow(ledAngle); }
  }
  if (ledAngle >= 0 && (now - lastHit > HOLD_MS || audioFault)) { ledAngle = -1; ledShow(-1); }

  // Link loss clears the direction; diagnostics stay in the serial log.
  if (now - result.ms > LINK_LOST_MS) {
    ledAngle = -1;
    if (!linkWasLost) {
      bump(C_LINKLOSS);
      Serial.printf("[link] no fresh reply for %lu ms\n", (unsigned long)(now - result.ms));
      ledShow(-1);
    }
    linkWasLost = true;
  }

  if (clipEvent) {
    clipEvent = false;
    const char nm[3] = { 'A', 'B', 'C' };
    for (int m = 0; m < 3; m++)
      if (clipPct[m] > CLIP_PCT) Serial.printf("!! clip %c %.1f%%\n", nm[m], clipPct[m]);
  }
  if (zeroEvent) { zeroEvent = false; Serial.println("!! mic data mostly 0"); }
  ledTestTick();
  rearTestTick();

  if (txPowerFailed) {
    txPowerFailed = false;
    Serial.printf("[mode %d] !! setTxPower(%.1f dBm) FAILED, TX power is still %.1f dBm\n",
                  (int)txFailMode, txFailWanted / 4.0f, txFailActual / 4.0f);
  }

  // stats once per second (counters are since the last mode change; tx/rx are per second)
  if (now - lastStats >= 1000) {
    lastStats = now;
    uint32_t t0 = nowUs();
    static uint32_t pSent = 0, pRes = 0;
    uint32_t sent = cnt[C_SENT], res = cnt[C_RES];
    uint32_t tm[NT];
    for (int i = 0; i < NT; i++) tm[i] = tMax[i].exchange(0, std::memory_order_relaxed);
    IPAddress ip((uint32_t)targetIp);
    uint32_t lagPackets = lastSentSeq.load() - result.seq;
    long lat = res && lagPackets < 0x80000000u ? (long)lagPackets * PKT_FRAMES * 1000 / FS : -1;
    bool up = netMode != 0 && WiFi.status() == WL_CONNECTED;
    Serial.printf("[stat m%d z%d] tx %lu/s rx %lu/s held %lu | q-drop %lu net-drop %lu err %lu sat %lu | "
                  "ovf %lu resync %lu (ovf %lu zero %lu other %lu) short %lu | RSSI %d txp %.1f dBm | "
                  "-> %s (%s) | lag %ld ms rtt %lu ms reply-age %lu ms rejected-res %lu link-lost %lu | ang %d conf %.2f | LED %d audio-fault %d\n",
                  (int)netMode, autoZeroRestart ? 1 : 0,
                  (unsigned long)(sent - pSent), (unsigned long)(res - pRes), (unsigned long)since(C_HELD),
                  (unsigned long)since(C_QDROP), (unsigned long)since(C_NETDROP), (unsigned long)since(C_ERR),
                  (unsigned long)since(C_SAT), (unsigned long)(ovf0 + ovf1 - ovfBase),
                  (unsigned long)(since(C_RS_OVF) + since(C_RS_ZERO) + since(C_RS_OTHER)),
                  (unsigned long)since(C_RS_OVF), (unsigned long)since(C_RS_ZERO), (unsigned long)since(C_RS_OTHER),
                  (unsigned long)since(C_SHORT),
                  up ? (int)WiFi.RSSI() : 0, up ? (int)WiFi.getTxPower() / 4.0f : 0.0f,
                  targetIp ? ip.toString().c_str() : "-", targetFromMdns ? "mDNS" : "fallback",
                  lat, (unsigned long)result.rttMs, (unsigned long)(now - result.ms),
                  (unsigned long)since(C_REJECTED_RES), (unsigned long)since(C_LINKLOSS), (int)result.angle, result.conf / 100.0f,
                  ledAngle, audioFault.load() ? 1 : 0);
    Serial.printf("[time] max ms (1 s): i2s-read %.2f cycle %.2f proc %.2f | udp-send %.2f recv %.2f | "
                  "led %.2f serial %.2f\n",
                  tm[T_READ] / 1000.0f, tm[T_CYCLE] / 1000.0f, tm[T_PROC] / 1000.0f,
                  tm[T_SEND] / 1000.0f, tm[T_RECV] / 1000.0f, tm[T_LED] / 1000.0f, tm[T_SER] / 1000.0f);
    Serial.printf("[ch] A %.1f B %.1f C %.1f dBFS | raw clip A %.2f%% B %.2f%% C %.2f%% | "
                  "zero A %.2f%% B %.2f%% C %.2f%%\n",
                  lvlDb[0], lvlDb[1], lvlDb[2], clip1s[0], clip1s[1], clip1s[2],
                  zero1s[0], zero1s[1], zero1s[2]);
    Serial.printf("[stack] min free B: audio %lu net %lu mdns %lu loop %lu | heap %u (min %u)\n",
                  (unsigned long)stackFree(hAudio), (unsigned long)stackFree(hNet),
                  (unsigned long)stackFree(hMdns), (unsigned long)stackFree(hLoop),
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap());
    pSent = sent; pRes = res;
    tNote(T_SER, nowUs() - t0);               // shown in the next [time] line
  }
  delay(5);
}
