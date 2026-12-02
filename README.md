# 소리나침반 모자 (Sound Compass Cap)

소리를 듣기 어려운 사람이 **소리가 나는 방향을 빛으로** 알 수 있게 하는 모자.
2026 컴퓨터시스템기초설계 4조 프로젝트.

ESP32-S3 SuperMini + INMP441 마이크 3개 + WS2812B LED 41개 + 3.7V 리튬폴리머 배터리

## 동작

1. 마이크 3개를 모자에 본드로 고정했다. 구멍 중심 간 실측 직선거리는 A–B 18cm, B–C 18cm, C–A 20.5cm이다. 펌웨어가 이 세 거리로 좌표를 계산하고, 무게중심에서 본 각도는 A 0°, B 약 115.7°, C 약 231.4°이다.
2. I2S0(마스터)가 A·B를 스테레오로, I2S1(슬레이브)이 같은 SCK/WS를 점퍼로 받아 C를 읽는다. 세 마이크가 같은 순간에 샘플링된다 (16 kHz).
3. 세 쌍(A-B, A-C, B-C)의 GCC-PHAT 상관을 구하고, 360°를 1° 간격으로 훑어 가장 잘 맞는 방향을 고른다.
4. LED 0·20·40번이 각각 A·B·C 위치다. 0~20번은 0°~B 각도, 20~40번은 B 각도~C 각도에 선형으로 대응한다 (LED 하나 약 5.8°). C→A 구간(약 231°~360°)은 LED가 없어 가까운 끝을 빨간색으로 켠다.

**무선 구조 (2026-12-03):** ESP32-S3(`mic3_stream`)는 소리를 Wi-Fi UDP로 보낸다. Arduino UNO Q(`unoq/doa_server.py`)가 같은 방법으로 방향을 계산해 돌려보내면 ESP32가 LED에 표시한다. 자세한 내용은 `HANDOVER.md` 8장에 있다.

## 폴더

| 폴더 | 내용 |
|---|---|
| `mic3_doa/` | **메인 펌웨어** (ESP32 단독으로 방향 계산) |
| `mic3_stream/` | 무선 구조의 ESP32 쪽: 마이크 3개를 UDP로 UNO Q에 보내고 돌아온 각도를 LED로 표시 (`secrets.example.h` → `secrets.h`) |
| `unoq/` | 무선 구조의 UNO Q 쪽: 방향 계산 서버 `doa_server.py`, 합성 시험 `test_doa.py`, 실행 방법 `README.md` |
| `mic3_test/` | 3채널 동기 수음 검증 스케치, 배선 문서 `MIC3_SETUP.md` |
| `board_test/`, `esp32s3_supermini_test/` | 보드 기본 점검 |
| `led_test/` | LED 스트립 단독 테스트 |
| `load_test/`, `mic_diag/`, `mic_watch/` | 마이크 선 진단 (부하, 출력 세기, 토글 수) |
| `records/` | 측정값·문제 이력·배선표·감시 기록 (CSV), 원본 시리얼 로그 |
| `tools/serial_monitor.ps1` | Windows 시리얼 모니터 |
| `HANDOVER.md` | 인수인계: 현재 상태, 주의사항, 남은 작업 |

## 빌드

```sh
F=esp32:esp32:esp32s3:CDCOnBoot=cdc,USBMode=hwcdc,UploadMode=default,FlashSize=4M,PSRAM=enabled
arduino-cli lib install "Adafruit NeoPixel"
arduino-cli compile --fqbn $F mic3_doa
arduino-cli upload -p <포트> --fqbn $F mic3_doa
```

시리얼은 921600 bps. 배선은 `mic3_test/MIC3_SETUP.md`, 현재 상태와 주의사항은 `HANDOVER.md`를 본다.
