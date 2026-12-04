# 교체한 A·B 마이크의 I2S 정렬 수정 — 2026-12-04

기준: `d3343cf`의 ESP32-S3 `mic3_stream`. 사용자는 A·B 마이크를 모두 교체했다고 확인했다. GPIO와 LED 41개 배치는 유지한다.

## 증상과 원인 확인

방향 표시가 꺼져 있고 UNO Q가 `angle=-2`를 반환했다. ESP 원시 입력에서 A 클리핑이 반복됐으며, ADC 뒤의 전송 증폭을 줄이는 것으로는 이 원시 데이터 오류를 해결할 수 없다.

먼저 기존 펌웨어에서 Wi-Fi 켜짐 → 완전히 꺼짐 → 다시 켜짐을 비교했다. 안정 구간의 A 클리핑 중앙값은 각각 5.20%, 5.77%, 5.37%였다. 무선 송신만으로 생기는 현상은 아니었다.

이어서 Wi-Fi와 C 수신기를 끈 진단 펌웨어에서 A/B 공용 SD를 스테레오로 읽었다. 같은 배선에서 I2S0 `bit_shift`만 0 → 1 → 0 → 1로 바꿨다. A 음량만 LED에 표시했고, B 데이터도 통계로 확인했다. 물리적으로 B를 분리한 시험은 아니다.

| 설정 | 1초 집계 수 | A 클리핑 중앙값 | A 클리핑 최대 | DMA overflow / 부분 읽기 |
|---|---:|---:|---:|---:|
| 기존 `bit_shift=false` | 24 | 4.23% | 7.16% | 0 / 0 |
| Philips `bit_shift=true` | 33 | 0.00% | 0.01% | 0 / 0 |

기존 설정으로 되돌릴 때 포화가 재발했고 표준 설정에서 다시 사라졌다. 이번 장비에서는 이전 마이크·보드에 적용했던 I2S0 전용 `bit_shift=false` 보정이 원시 값의 큰 스파이크를 만들었다. 이 결과를 마이크가 타거나 고장 났다는 증거로 해석하지 않는다.

## 수정

`mic3_stream/mic3_stream.ino`의 I2S0 `bit_shift=false` 강제를 제거했다. A/B와 C 모두 `I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG`의 1비트 지연을 사용하고 부팅 시 실제 설정을 출력한다. 16kHz, 32비트 슬롯, 스테레오 64클럭, 핀, HPF, 전송 증폭 1배 및 방향 계산 기준은 유지한다.

[INMP441 데이터시트 11쪽](https://product.tdk.com/system/files/dam/doc/product/sw_piezo/mic/mems-mic/data_sheet/inmp441.pdf#page=11)은 WS 경계 후 한 클럭 늦게 최상위 비트를 출력하는 I2S 형식을 명시한다. [ESP-IDF의 Standard Mode 설명](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/i2s.html#standard-mode)도 Philips 형식의 1비트 지연을 구분한다. 비활성 시간에 tri-state가 되는 SD의 미사용 하위 비트만 보고 정렬을 판단하지 않는다.

## 배포·검증

- ESP32-S3 / 16MB / USB CDC default / PSRAM disabled 빌드 성공. 프로그램 1,015,216바이트, 앱 파일 1,015,376바이트.
- 앱 SHA256: `cad0ce1fa52b572f02267236381b319d356f0aa8777e23c1c209e150b83a987a`.
- 115200bps paced 쓰기 120.5초 및 플래시 해시 검증 통과. 부팅 로그에서 `AB=1 C=1`을 확인했다.
- Wi-Fi·3마이크 통합 기록은 USB 연결이 끊길 때까지 23.77초 / 상태 22개를 확보했다. 이 구간 A 클리핑은 모두 0.00%, B 최대 0.01%, C 0.00%였다. I2S overflow/resync·LED DMA 오류는 0이었다. 포화 샘플은 드물게 발생해도 기존대로 제외하며 감지 기준을 완화하지 않았다.
- 사용자가 “소리 위치에 따라 움직임”이라고 실물 동작을 확인했다. 직후 USB 연결 해제 원인은 아직 확인되지 않았으며 80초 연속 시험 완료로 기록하지 않는다.
- 로컬 원본 증거: `build/audio-repair-20261204-170053/`의 `radio-compare`, `alignment-compare`, `alignment-summary` 파일. 앱 바이너리와 개인 Wi-Fi 설정은 게시하지 않는다.
