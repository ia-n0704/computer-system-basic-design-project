# 소리나침반 모자 (Sound Compass Cap)

소리를 듣기 어려운 사람이 **소리가 나는 방향을 빛으로** 알 수 있게 하는 모자.
2026 컴퓨터시스템기초설계 4조 프로젝트.

ESP32-S3 SuperMini + INMP441 마이크 + WS2812 LED

## 동작

1. 마이크 A·B를 48 kHz로 동시에 읽고 평균(DC)을 제거한다.
2. 주변 소음보다 충분히 큰 소리만 GCC-PHAT으로 도착 시간차를 구한다.
3. 시간차를 각도로 바꾼다. 입력을 [-1, 1]로 제한해 NaN이 나오지 않는다.

   $$\theta=\sin^{-1}\left(\max\left(-1,\min\left(1,\frac{\Delta t\cdot 343}{d}\right)\right)\right)$$

4. 각도에 해당하는 LED를 켠다. 색은 소리 크기(초록→빨강).

WS선이 끊기거나 단락되거나 마이크 데이터가 없으면 방향을 표시하지 않고 **양 끝 LED를 빨간색으로 점멸**한다.

## 배선

| 신호 | GPIO | 비고 |
|---|---|---|
| SCK | 9 | 마이크 전부 + 점퍼로 GPIO10 |
| WS | 11 | 마이크 전부 + 점퍼로 GPIO12 |
| SD (A·B) | 13 | A: L/R=GND(왼쪽), B: L/R=3V3(오른쪽) |
| SD (C) | 8 | 앞/뒤 구분용(기본 꺼짐) |
| LED DIN | 4 | 발표자료 회로도 기준, 실물 확인 필요 |

설정은 모두 `firmware/sound_compass/config.h`에 있다. `MIC_DISTANCE`는 **실제 간격을 재서** 넣는다.

## 빌드

```sh
arduino-cli core install esp32:esp32
arduino-cli lib install "Adafruit NeoPixel"
F=esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=4M,PSRAM=disabled
arduino-cli compile -b $F firmware/sound_compass
arduino-cli upload -b $F -p <포트> firmware/sound_compass
```

## 테스트와 기록

```sh
c++ -std=c++17 -O2 test/test_doa.cpp -o /tmp/test_doa && /tmp/test_doa
python3 test/test_log_csv.py
python3 tools/log_csv.py <포트> left.csv --expected left   # 방향 일치율(%)
```

## 현재 상태 (2026-11-30)

- [x] 계산부 PC 테스트 통과, ESP32-S3 빌드·업로드 확인
- [ ] WS선(GPIO11·12)이 GND에 간헐 단락 → 수리 필요. 자세한 내용은 [docs/hardware.md](docs/hardware.md)
- [ ] 실제 소리로 좌우·각도·LED 확인
- [ ] 마이크 C 동기화·위치 확인 후 `USE_MIC_C` 켜기(360도)
