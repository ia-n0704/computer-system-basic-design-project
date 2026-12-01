# INMP441 ×3 동기 수음 — ESP32-S3 SuperMini 정리

> 하드웨어 배선 완료 · 3채널 수음 정상 · 동기화 확인 완료 (2026-11)
> 검증용 스케치: `mic3_test/mic3_test.ino`

## 1. 동기화 방식

- I2S 버스 하나에는 INMP441을 최대 2개(L/R)까지만 달 수 있습니다. 그래서 컨트롤러 2개를 씁니다.
- **I2S0 = 마스터 (스테레오).** SCK/WS를 만들어 내보내고, Mic A(L)와 Mic B(R)를 SD0 한 선으로 받습니다.
- **I2S1 = 슬레이브 (모노 L).** I2S0이 만든 SCK/WS를 점퍼로 받아서 Mic C(L)를 SD1로 받습니다.
- 마이크 3개가 같은 SCK/WS 프레임으로 샘플링하므로 클럭 드리프트가 없습니다.

## 2. 배선

| INMP441 핀 | Mic A | Mic B | Mic C |
|---|---|---|---|
| VDD | 3V3 | 3V3 | 3V3 |
| GND | GND | GND | GND |
| L/R | GND | **3V3** | GND |
| SCK | GPIO9 | GPIO9 | GPIO9 |
| WS | GPIO11 | GPIO11 | GPIO11 |
| SD | GPIO13 | GPIO13 | **GPIO8** |

```
GPIO8  ── SD (C)
GPIO9  ── SCK (A,B,C 공통) ─┐
GPIO10 ─────────────────────┘ 점퍼 (BCLK → I2S1 입력)
GPIO11 ── WS  (A,B,C 공통) ─┐
GPIO12 ─────────────────────┘ 점퍼 (WS → I2S1 입력)
GPIO13 ── SD (A+B) ── 100kΩ ── GND
3V3    ── VDD ×3, Mic B L/R
GND    ── GND ×3, Mic A·C L/R
GPIO1  ── WS2812B DIN (41개: 0번=Mic A, 20번=Mic B, 40번=Mic C)
```

### LED 스트립

| 항목 | 내용 |
|---|---|
| 데이터 핀 | **GPIO1** |
| LED 개수 | **41개** (인덱스 0 ~ 40) |
| 종류 | **WS2812B** (주소 지정형, GRB 순서) |
| 마이크 위치 | 0번 = **Mic A**, 20번(가운데) = **Mic B**, 40번 = **Mic C** |

- 마이크 핀(8~13)과 겹치지 않습니다.

## 3. 소프트웨어 설정 (ESP-IDF 5 `driver/i2s_std.h`, Arduino ESP32 core 4.0.0)

| 항목 | 값 |
|---|---|
| 샘플레이트 | 16000 Hz |
| 포맷 | Philips (I2S standard) |
| 데이터/슬롯 폭 | 32bit (프레임당 64 BCLK) |
| 유효 비트 | 상위 24bit → `sample >> 8`, ±8388608 = full scale |
| I2S0 | `I2S_ROLE_MASTER`, STEREO, `I2S_STD_SLOT_BOTH`, bclk=9, ws=11, din=13 |
| I2S1 | `I2S_ROLE_SLAVE`, MONO, `I2S_STD_SLOT_LEFT`, bclk=10, ws=12, din=8 |
| DMA | 양쪽 같은 `dma_frame_num` (256으로 검증) |

**설정할 때 꼭 지킬 것**
1. 채널 생성과 init은 I2S1(슬레이브)부터 합니다. enable 순서도 **I2S1 먼저, I2S0 나중**입니다.
2. INMP441은 켜진 직후 0을 출력하므로 시작 후 약 100ms 데이터는 버립니다.
3. 매 루프에서 I2S0과 I2S1을 같은 프레임 수만큼 읽습니다. I2S0은 프레임당 int32 2개(A,B 인터리브)이고 I2S1은 int32 1개(C)입니다.
4. 같은 인덱스 `i`의 A, B, C 샘플은 같은 시점에 찍힌 값입니다.
5. **I2S enable 직후와 재시작 후마다 `gpio_set_drive_capability(GPIO9/GPIO11, GPIO_DRIVE_CAP_3)`로 출력 세기를 최대로 설정합니다.** WS 선에는 마이크 3개와 긴 선이 함께 물려 있어서, 출력이 약하면(CAP0) GPIO11이 토글하지 못하고 마이크 3개가 모두 0을 출력합니다. CAP3에서는 안정적입니다(mic_watch, 2026-12-02).
   - 첫 번째 Mic B는 WS 입력이 손상돼 WS를 GND 쪽으로 끌어내렸습니다(WS↔GND 80Ω). 2026-12-02에 교체했고, 교체하면서 SCK의 33Ω 직렬 저항은 뺐습니다.
   - mic3_doa는 0이 0.5초 동안 이어지면 I2S를 다시 시작합니다.
   - 진단 스케치: `load_test/`(선 전압), `mic_watch/`(1초마다 핀 토글 수와 마이크별 0 비율)

### 핀 정의 / 초기화 코드

```cpp
#include "driver/i2s_std.h"

#define PIN_SD1      8    // Mic C(L)
#define PIN_BCLK     9
#define PIN_BCLK_IN  10   // GPIO9와 점퍼
#define PIN_WS       11
#define PIN_WS_IN    12   // GPIO11과 점퍼
#define PIN_SD0      13   // Mic A(L) + Mic B(R)
#define FS           16000
#define N            256

i2s_chan_handle_t rx0, rx1;
int32_t buf0[N * 2];   // A,B
int32_t buf1[N];       // C

static i2s_std_config_t makeCfg(int bclk, int ws, int din,
                                i2s_std_slot_mask_t mask, i2s_slot_mode_t mode) {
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

void micsBegin() {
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
}

// 한 블록 읽기: a[i], b[i], c[i] = 같은 시점
int micsRead(float *a, float *b, float *c) {
  size_t r0 = 0, r1 = 0;
  i2s_channel_read(rx0, buf0, sizeof(buf0), &r0, portMAX_DELAY);
  i2s_channel_read(rx1, buf1, sizeof(buf1), &r1, portMAX_DELAY);
  int n = min((int)(r0 / 8), (int)(r1 / 4));
  for (int i = 0; i < n; i++) {
    a[i] = (buf0[2 * i]     >> 8) / 8388608.0f;
    b[i] = (buf0[2 * i + 1] >> 8) / 8388608.0f;
    c[i] = (buf1[i]         >> 8) / 8388608.0f;
  }
  return n;
}
```

## 4. 빌드 / 업로드

- Arduino IDE는 Store 버전이라 셸에서 실행할 수 없습니다. 대신 로컬 arduino-cli를 씁니다.
- 보드: ESP32-S3 SuperMini, **COM3** (2026-12-01 교체한 2번째 보드. 첫 보드는 COM4였음), 플래시 4MB, QSPI PSRAM 2MB
- 툴체인은 esp-x32 **2512** 하나만 남겨 둡니다. 더 새 버전 폴더가 있으면 컴파일이 실패합니다.

```powershell
$cli="C:\Users\strai\Documents\02_CAP\tools\arduino-cli"; $fqbn="esp32:esp32:esp32s3:CDCOnBoot=cdc,USBMode=hwcdc,UploadMode=default,FlashSize=4M,PSRAM=enabled"; & "$cli\arduino-cli.exe" --config-file "$cli\arduino-cli.yaml" compile --fqbn $fqbn <스케치폴더>; & "$cli\arduino-cli.exe" --config-file "$cli\arduino-cli.yaml" upload -p COM3 --fqbn $fqbn <스케치폴더>
```

- 시리얼은 921600bps입니다. `arduino-cli monitor`는 바로 종료되므로 .NET SerialPort로 읽습니다(DtrEnable=true, RtsEnable=false).

## 5. 검증 결과 (mic3_test)

- 조용할 때 A/B/C 모두 약 -45 dBFS, 소리가 나면 -31 dBFS까지 올라감
- C 채널 0 샘플 0개 → 슬레이브가 클럭을 정상으로 받음
- A와 B의 레벨이 따로 움직임 → L/R 슬롯 분리 정상
- 박수 상호상관으로 동기화 확인 완료 (사용자 확인)
