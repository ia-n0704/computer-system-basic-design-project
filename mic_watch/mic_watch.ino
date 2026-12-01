// mic_watch - 1초마다: 각 채널이 받은 프레임 수, 마이크별 0 비율/레벨, GPIO10(SCK 점퍼)/GPIO12(WS 점퍼) 토글 수
// 읽기는 타임아웃 20ms라서 클럭이 끊겨도 멈추지 않고 "끊겼다"고 출력합니다.
#include "driver/i2s_std.h"
#include "driver/gpio.h"

#define PIN_SD1      8
#define PIN_BCLK     9
#define PIN_BCLK_IN  10
#define PIN_WS       11
#define PIN_WS_IN    12
#define PIN_SD0      13
#define FS           16000
#define N            256

i2s_chan_handle_t rx0, rx1;
static int32_t buf0[N * 2], buf1[N];
static volatile uint32_t ovf0 = 0, ovf1 = 0;
#define DRIVE_CAP 0   // GPIO9/11 출력 세기 0(약)~3(강)
static void setDrive() {
  gpio_set_drive_capability((gpio_num_t)PIN_BCLK, (gpio_drive_cap_t)DRIVE_CAP);
  gpio_set_drive_capability((gpio_num_t)PIN_WS, (gpio_drive_cap_t)DRIVE_CAP);
}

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

static int toggles(int pin, int reads) {
  int ch = 0, last = gpio_get_level((gpio_num_t)pin);
  for (int i = 0; i < reads; i++) { int v = gpio_get_level((gpio_num_t)pin); if (v != last) ch++; last = v; }
  return ch;
}

void setup() {
  Serial.begin(921600);
  Serial.setTxTimeoutMs(0);
  delay(1500);
  Serial.println("\n===== mic_watch =====");

  i2s_event_callbacks_t cb0 = {}, cb1 = {};
  cb0.on_recv_q_ovf = onOvf0; cb1.on_recv_q_ovf = onOvf1;

  i2s_chan_config_t cc1 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
  cc1.dma_frame_num = N;
  ESP_ERROR_CHECK(i2s_new_channel(&cc1, NULL, &rx1));
  i2s_std_config_t s1 = makeCfg(PIN_BCLK_IN, PIN_WS_IN, PIN_SD1, I2S_STD_SLOT_LEFT, I2S_SLOT_MODE_MONO);
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx1, &s1));
  i2s_channel_register_event_callback(rx1, &cb1, NULL);

  i2s_chan_config_t cc0 = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc0.dma_frame_num = N;
  ESP_ERROR_CHECK(i2s_new_channel(&cc0, NULL, &rx0));
  i2s_std_config_t s0 = makeCfg(PIN_BCLK, PIN_WS, PIN_SD0, I2S_STD_SLOT_BOTH, I2S_SLOT_MODE_STEREO);
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx0, &s0));
  i2s_channel_register_event_callback(rx0, &cb0, NULL);

  ESP_ERROR_CHECK(i2s_channel_enable(rx1));
  ESP_ERROR_CHECK(i2s_channel_enable(rx0));
  gpio_input_enable((gpio_num_t)PIN_BCLK_IN);
  gpio_input_enable((gpio_num_t)PIN_WS_IN);
  gpio_input_enable((gpio_num_t)PIN_BCLK);
  gpio_input_enable((gpio_num_t)PIN_WS);
  setDrive();
  Serial.printf("drive CAP%d on GPIO9/11\n", DRIVE_CAP);
}

static uint32_t resyncs = 0;
static void resync() {
  i2s_channel_disable(rx0); i2s_channel_disable(rx1);
  i2s_channel_enable(rx1);  i2s_channel_enable(rx0);
  setDrive();
  resyncs++;
}

void loop() {
  uint32_t f0 = 0, f1 = 0, z[3] = {0}, cnt[3] = {0};
  double sq[3] = {0};
  uint32_t t0 = millis();
  while (millis() - t0 < 1000) {
    size_t r0 = 0, r1 = 0;
    i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, 20);
    i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, 20);
    int n0 = r0 / 8, n1 = r1 / 4;
    f0 += n0; f1 += n1;
    for (int i = 0; i < n0; i++)
      for (int m = 0; m < 2; m++) {
        int32_t v = buf0[2 * i + m];
        if (v == 0) z[m]++;
        float f = (v >> 8) / 8388608.0f; sq[m] += f * f; cnt[m]++;
      }
    for (int i = 0; i < n1; i++) {
      if (buf1[i] == 0) z[2]++;
      float f = (buf1[i] >> 8) / 8388608.0f; sq[2] += f * f; cnt[2]++;
    }
  }
  int t9 = toggles(PIN_BCLK, 2000), t11 = toggles(PIN_WS, 20000);
  int l11 = gpio_get_level((gpio_num_t)PIN_WS), l12 = gpio_get_level((gpio_num_t)PIN_WS_IN);
  int tb = toggles(PIN_BCLK_IN, 2000), tw = toggles(PIN_WS_IN, 20000);
  bool dead = f1 < 1000 || (cnt[0] && z[0] * 10 > cnt[0] * 9);
  Serial.printf("%6lus fr0 %5lu fr1 %5lu |", (unsigned long)(millis() / 1000), (unsigned long)f0, (unsigned long)f1);
  const char nm[3] = { 'A', 'B', 'C' };
  for (int m = 0; m < 3; m++)
    Serial.printf(" %c 0:%3d%% %6.1fdB |", nm[m], cnt[m] ? (int)(100 * z[m] / cnt[m]) : 100,
                  cnt[m] ? 10 * log10(sq[m] / cnt[m] + 1e-20) : -200.0);
  Serial.printf(" tgl 9:%4d 10:%4d 11:%4d 12:%4d lv%d%d | ovf %lu/%lu rs %lu%s\n", t9, tb, t11, tw, l11, l12,
                (unsigned long)ovf0, (unsigned long)ovf1, (unsigned long)resyncs, dead ? " DEAD" : "");
  static int deadN = 0;
  if (dead) { deadN++; if (deadN == 3) { gpio_set_drive_capability((gpio_num_t)PIN_WS, GPIO_DRIVE_CAP_3); gpio_set_drive_capability((gpio_num_t)PIN_BCLK, GPIO_DRIVE_CAP_3); Serial.println("-> CAP3 now"); } else if (deadN < 3) resync(); }
}
