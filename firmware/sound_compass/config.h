// 보드·배선·동작 설정. 배선이 바뀌면 이 파일만 고친다.
#pragma once

// ---- I2S 마이크 (INMP441) : 실제 보드에서 확인한 배선 ----
// I2S0 마스터: 마이크 A(왼쪽, L/R=GND) + 마이크 B(오른쪽, L/R=3V3)
#define PIN_SCK      9
#define PIN_WS       11
#define PIN_SD_AB    13
// I2S1 슬레이브: 마이크 C. SCK/WS 는 점퍼로 9->10, 11->12 연결
#define PIN_SCK_IN   10
#define PIN_WS_IN    12
#define PIN_SD_C     8

// ---- LED (WS2812) : 배선 확인 필요 ----
#define PIN_LED      4      // 발표자료 회로도 기준
#define NUM_LEDS     10
#define REVERSE_LEDS false  // LED 0번이 착용자 오른쪽이면 true
#define LED_BRIGHTNESS 80

// ---- 음향 ----
#define FS           48000
#define N_FFT        1024   // 블록 21.3 ms
#define SOUND_SPEED  343.0f // m/s
#define MIC_DISTANCE 0.100f // A-B 중심 간격(m). 반드시 실측값으로 바꿀 것
#define SWAP_AB      false  // 좌우가 반대로 나오면 true
#define BAND_LO_HZ   300
#define BAND_HI_HZ   6000

// ---- 감지 ----
#define DB_MIN       -55.0f // 이보다 작으면 무시 (dBFS)
#define DB_MAX       -10.0f // LED 색이 가장 붉어지는 크기
#define DB_OVER_NOISE 8.0f  // 주변 소음보다 이만큼 커야 감지
#define MIN_CONF     0.30f  // GCC-PHAT 최고값(0~1). 무관한 잡음은 최대 약 0.25
#define HOLD_MS      600    // 감지 후 표시 유지
#define FADE_MS      400    // 이후 어두워지는 시간

// ---- 앞/뒤 구분 (마이크 C) ----
// 마이크 C 위치를 실측하고 동기화를 확인하기 전까지 0 으로 둔다.
#define USE_MIC_C    0
#define MIC_C_FORWARD 0.080f // A-B 중점에서 앞쪽(+)/뒤쪽(-) 거리(m)
