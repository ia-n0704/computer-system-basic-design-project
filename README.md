# 소리나침반 모자 (Sound Compass Cap)

소리 방향을 LED로 표시하는 2026 컴퓨터시스템기초설계 4조 프로젝트.

> **현재 실기 모드 (2026-12-04):** 교체한 A·B 마이크에 맞춰 I2S0의 `bit_shift=false` 보정을 제거하고 Philips I2S 기본값으로 복구한 방향 표시 펌웨어를 ESP에 업로드했다. 사용자도 소리 위치를 따라 LED가 움직이는 것을 확인했다. LED는 GPIO4 / 41개 / `REAR_MODE=1`, ESP·UNO Q 전송 증폭은 1배다. [정렬 비교와 검증 기록](records/i2s-alignment-repair-20261204.md)을 참고한다.

현재 실행 경로는 **ESP32-S3 `mic3_stream` → Arduino UNO Q `unoq/doa_server.py` → ESP32 LED 41개**다. UNO Q의 Linux/Python이 GCC-PHAT와 SRP로 방향을 계산한다. PC는 개발·USB 전원용이며, 데이터 중계에는 필요하지 않다.

## 현재 연결 (2026-12-03 사용자 확인)

| 신호 | ESP32 GPIO | 연결 |
|---|---|---|
| SCK 출력 / 슬레이브 입력 | 15 / 16 | 15↔16 점퍼, 세 마이크 SCK 공통 |
| WS 출력 / 슬레이브 입력 | 5 / 6 | 5↔6 점퍼, 세 마이크 WS 공통 |
| A·B SD | 2 | A·B 데이터 공용 |
| C SD | 1 | C 데이터 |
| LED DIN | 4 | WS2812B 41개 |

핀과 LED 개수는 [`mic3_stream/config.h`](mic3_stream/config.h)에 모았다. L/R은 A=GND, B=3.3V, C=GND 기준이다.

마이크 배치는 저장소의 실측값 AB=18cm, BC=18cm, CA=20.5cm를 사용한다. A=0°, B≈115.7°, C≈231.4°. LED는 A(0번)→B(20번)→C(40번) 순서이며 사용자도 이 배치를 확인했다. 소리 방향 주변 최대 5개가 초록색으로 켜진다. C→A 사이(착용자 뒤쪽)에는 LED가 없어, 앞뒤를 뒤집은 각도(2×B+180−각도)를 같은 매핑·5칸 퍼짐으로 빨갛게 표시한다(`config.h`의 `REAR_MODE`: 0 끝 LED, 1 앞뒤 뒤집기(기본), 2 20번만). 감지된 방향이 없거나 표시 유지 시간이 끝나면 모두 꺼진다. 파란 위치 표시와 통신 경고 깜빡임은 제거했다. 결과 통신이 3초 끊기면 표시를 끄고 시리얼 로그에만 기록한다.

**배포 상태:** ESP의 A/B·C 모두 Philips I2S 정렬(1비트 지연)을 사용한다. 이전 보드용 A/B 정렬 보정이 교체한 마이크의 지속적인 A 포화를 만들었으며, 같은 배선에서 정렬만 바꿔 재현·해소를 확인했다. 수정 후 확보한 23.77초 통합 기록에서는 A 클리핑 0.00%, I2S overflow/resync 0이었고 실물 방향 반응도 확인됐다. USB 연결이 끊겨 장시간 검증은 완료하지 않았다. 파란 위치·통신 표시는 사용하지 않는다.

## 재배선 회로도

현재 USB·외부 LED 5V 구성의 [회로도 PDF](hardware/usb-5v-20261204/sound-compass-usb-5v-wiring.pdf), [PNG·SVG·연결표와 부품표](hardware/usb-5v-20261204/README.md)를 제공한다. 74AHCT125·커패시터 등은 권장 추가안이며 실물 설치 여부는 별도 확인해야 한다.

## 무선 통신과 빌드

UNO Q가 `SoundCompass-Q`라는 WPA2 AP를 열고 `10.42.0.1:4210/UDP`에서 수신한다. ESP32는 16kHz 3채널을 128프레임씩 전송한다. 비밀번호는 Git에서 제외한 `mic3_stream/secrets.h`에만 넣는다. 새 장비 설치는 [`unoq/README.md`](unoq/README.md)를 따른다.

현재 연결한 보드는 **ESP32-S3, flash 16MB, USB-UART(CH343)**다. USB CDC를 켜면 현재 UART 모니터 설정과 맞지 않는다. PSRAM은 사용하지 않는다.

```sh
cp mic3_stream/secrets.example.h mic3_stream/secrets.h  # 최초 설정 때만, 비밀번호 수정
arduino-cli lib install "Adafruit NeoPixel"
arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=default,FlashSize=16M,PSRAM=disabled --build-path /private/tmp/sound-compass-unoq-build mic3_stream
arduino-cli upload -p /dev/cu.usbmodem57640397601 --fqbn esp32:esp32:esp32s3:CDCOnBoot=default,FlashSize=16M,PSRAM=disabled --input-dir /private/tmp/sound-compass-unoq-build mic3_stream
```

이 Mac/CH343 조합에서는 일반 esptool 쓰기가 checksum/invalid-format 오류로 실패했다. 성공한 대체 업로드 명령과 원본 백업 위치는 [`records/unoq-integration-20261203.md`](records/unoq-integration-20261203.md)를 본다. 다른 보드에는 flash 크기와 USB 설정을 그대로 적용하지 않는다.

LED 전송은 전체 프레임을 담는 ESP32-S3 RMT DMA를 사용한다.

시리얼 921600bps, DTR/RTS=false. `l`은 12초 LED 출력 시험(첫 칸 빨강→가운데 초록→마지막 파랑→41개 약한 흰색), `r`은 뒤쪽 빨강 표시 시험(295.7°→235°→355°, 각 2초), `g`/`w`는 GRB/GRBW 형식으로 바꾼 뒤 LED 시험, `0` Wi-Fi 끄기, `1` 연결만 유지, `2` 저전력 송신, `3` 정상 송신, `z` 무음 데이터 재시작 기능 전환이다. LED 시험 중에도 마이크와 UNO Q 계산은 계속된다.

`u`는 60초간 모든 채널에 같은 값을 보내는 흰색 시험이다. `l`은 설정된 기본 형식을 사용하며, `g`/`w`/`u`가 끝나면 `LED_PIXEL_TYPE`으로 복원한다. 시험을 마치면 아직 유효한 최근 방향을 표시하고, 1.5초 유지 시간이 지났거나 수음 오류·재시작이 있었다면 끈다. 2026-12-04 코드 검수 결과와 수리 후 확인 순서는 [`records/rear-led-review-20261204.md`](records/rear-led-review-20261204.md)를 참고한다.

## 검증

```sh
python3 -m venv .venv
.venv/bin/pip install -r unoq/requirements.txt
.venv/bin/python -m unittest discover -s unoq -p 'test_receiver.py'
.venv/bin/python unoq/test_doa.py --step 5
c++ -std=c++17 -O2 -Wall -Wextra test/test_result_guard.cpp -o /private/tmp/test-soundcap-result
/private/tmp/test-soundcap-result
c++ -std=c++17 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -g test/test_led_direction.cpp -o /private/tmp/test-soundcap-led
/private/tmp/test-soundcap-led
.venv/bin/pip install pyserial
.venv/bin/python -m unittest discover -s test -p 'test_capture_stream.py' -v
```

합성 방향 시험은 알고리즘과 좌표 부호 검증이며 실제 모자의 각도 정확도 시험을 대신하지 않는다. 실제 동작 결과와 남은 확인 사항은 통합 기록에 별도로 적는다.

LED 회귀 시험은 0.01° 간격으로 세 표시 모드의 108,000개 프레임, 경계·잘못된 각도, RGB/RGBW 전환, 유지 시간·수음 오류·카운터 순환을 검사한다. UART 도구 시험은 가짜 시리얼 장치와 시계를 사용하므로 ESP를 연결하거나 재시작하지 않는다.

## 폴더

| 경로 | 용도 |
|---|---|
| `mic3_stream/` | 현재 ESP32 펌웨어: 동기 수음·전송·방향 LED |
| `unoq/` | 현재 UNO Q 계산 서버·수신 회귀 시험·방향 보정 도구 |
| `tools/` | UNO Q AP/자동 실행 설치, UART 기록, 업로드 전송 보완 |
| `test/` | ESP32 결과·LED 매핑·표시 유지·UART 진단 도구 회귀 시험 |
| `mic3_doa/` | 보관한 ESP32 단독 계산 버전, 이전 GPIO 설정 |
| `mic3_test/`, `sd_dump/`, `sd_sweep/`, 기타 진단 폴더 | 과거 하드웨어 시험. 현재 배선에 맞추기 전 업로드하지 않는다 |
| `records/` | 배선·실측·통합 검수 기록 |
| `HANDOVER.md` | 최신 상태 안내와 기존 문제 해결 이력 |
