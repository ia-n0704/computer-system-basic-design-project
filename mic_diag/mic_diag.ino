// mic_diag - why do the INMP441s output only 0?
// Same I2S setup as MIC3_SETUP.md, then repeats 3 phases (4 s each):
//   P1 normal          : counts samples ==0, ==-1(all ones), other, per mic
//   P2 pull-up on SD   : internal pull-up on GPIO8 / GPIO13
//        - still 0      -> mic is actively driving 0 (powered + clocked, but outputs 0)
//        - becomes -1   -> nobody drives SD (mic asleep: no/bad SCK or WS, or dead)
//   P3 strong clocks   : pull-ups off, GPIO9/11 drive strength max (signal integrity test)
// Also samples GPIO9/10/11/12 levels to show the clocks really toggle at the pins.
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

static void toggleCheck() {
  const int pins[4] = { PIN_BCLK, PIN_BCLK_IN, PIN_WS, PIN_WS_IN };
  for (int k = 0; k < 4; k++) gpio_input_enable((gpio_num_t)pins[k]);
  Serial.print("  pin toggles (2000 reads):");
  for (int k = 0; k < 4; k++) {
    int ch = 0, last = gpio_get_level((gpio_num_t)pins[k]);
    for (int i = 0; i < 2000; i++) { int v = gpio_get_level((gpio_num_t)pins[k]); if (v != last) ch++; last = v; }
    Serial.printf("  GPIO%d=%d", pins[k], ch);
  }
  Serial.println();
}

static void measure(const char *name, uint32_t ms) {
  uint32_t z[3] = {0}, ones[3] = {0}, oth[3] = {0}, big[3] = {0}, tot = 0;
  int32_t ex[3] = {0}; double sq[3] = {0};
  uint32_t t0 = millis();
  size_t r0, r1;
  while (millis() - t0 < ms) {
    i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, portMAX_DELAY);
    i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, portMAX_DELAY);
    int n = min((int)(r0 / 8), (int)(r1 / 4));
    for (int i = 0; i < n; i++) {
      int32_t v[3] = { buf0[2 * i], buf0[2 * i + 1], buf1[i] };
      for (int m = 0; m < 3; m++) {
        if (v[m] == 0) z[m]++;
        else if ((v[m] >> 8) == -1) ones[m]++;
        else { oth[m]++; ex[m] = v[m]; }
        float f = (v[m] >> 8) / 8388608.0f;
        sq[m] += f * f;
        if (fabsf(f) > 0.25f) big[m]++;          // > -12 dBFS sample: garbage unless very loud
      }
    }
    tot += n;
  }
  Serial.printf("%s:", name);
  const char nm[3] = { 'A', 'B', 'C' };
  for (int m = 0; m < 3; m++)
    Serial.printf("  %c zero%5.1f%% big%5.1f%% %6.1fdB |", nm[m],
                  100.0 * z[m] / tot, 100.0 * big[m] / tot, 10 * log10(sq[m] / tot + 1e-20));
  Serial.println();
}

void setup() {
  Serial.begin(921600);
  delay(1500);
  Serial.println("\n===== mic_diag =====");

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

  ESP_ERROR_CHECK(i2s_channel_enable(rx1));
  ESP_ERROR_CHECK(i2s_channel_enable(rx0));
  measure("startup (discard)", 200);
}

void loop() {
  // sweep drive strength on SCK/WS: CAP_0 (weakest) .. CAP_3 (strongest)
  for (int cap = 0; cap <= 3; cap++) {
    gpio_set_drive_capability((gpio_num_t)PIN_BCLK, (gpio_drive_cap_t)cap);
    gpio_set_drive_capability((gpio_num_t)PIN_WS, (gpio_drive_cap_t)cap);
    char nm[16]; snprintf(nm, sizeof(nm), "CAP%d", cap);
    measure(nm, 3000);
  }
}
