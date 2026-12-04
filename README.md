# 소리나침반 모자 (Sound Compass Cap)

소리 방향을 LED로 표시하는 2026 컴퓨터시스템기초설계 4조 프로젝트.

> **이전 배포 버전 보존 브랜치:** 2026-12-04 비교용으로 ESP에 업로드한 소스와 함께 복원한 UNO Q 서버를 보관한다. 양쪽 `STREAM_GAIN=4`, 응답 간격 32ms, 파란 위치·통신 표시를 사용한다. 소스와 빌드·배포 기록은 [버전 기록](records/previous-deployed-20261204.md)을 따른다. 최신 개발은 `main`에서 계속하며 이 브랜치는 당시 실행 상태를 비교하기 위한 것이다.

> **현재 실기 모드:** 납땜 수정 후 사용자 요청으로 `LED_SOLID_WHITE_TEST=0` — UNO Q가 계산한 방향을 GPIO4의 WS2812B에 표시한다. 실물은 약 30개까지 점등된다고 확인했으며, 좌표는 전체 41개 배치(A=0, B=20, C=40)를 유지한다. 아직 켜지지 않는 C 쪽 구간은 방향이 계산되어도 빛으로 보이지 않을 수 있다. 전체 흰색 시험은 `mic3_stream/config.h`에서 이 값을 1로 바꾼 뒤 다시 빌드·업로드한다.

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

마이크 배치는 저장소의 실측값 AB=18cm, BC=18cm, CA=20.5cm를 사용한다. A=0°, B≈115.7°, C≈231.4°. LED는 A(0번)→B(20번)→C(40번) 순서다. 소리 방향 주변 최대 5개를 초록색으로 표시하고, LED가 없는 C→A 구간은 가까운 끝(40번 또는 0번)을 빨갛게 표시한다. 평소 0·20·40번의 어두운 파란색은 마이크 위치 표시다. 결과 통신이 3초 끊기면 0번 LED가 파란색으로 깜빡인다.

**보존 기준:** `54a7ca9`에서 증폭 4배와 파란 표시를 복원해 2026-12-04 업로드한 비교용 소스다. 12월 3일 원본 ESP 바이너리가 없어 당시 바이너리와 동일하다고 주장하지 않는다. 기록된 업로드 해시 검증은 통과했으나, 복원 후에도 입력 고장과 I2S 읽기 실패가 발생해 실제 방향 감지는 회복되지 않았다.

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

시리얼 921600bps, DTR/RTS=false. `l`은 12초 LED 출력 시험, `r`/`w`는 GRB/GRBW 형식 시험, `u`는 범용 흰색 시험, `0` Wi-Fi 끄기, `1` 연결만 유지, `2` 저전력 송신 설정 시도, `3` 정상 송신, `z` 무음 데이터 재시작 기능 전환이다. 이 버전의 `r`은 최신 버전의 뒤쪽 빨강 표시 시험과 다르다. 모드 2의 -1dBm 설정 문제도 이전 코드 그대로 남아 있으며 실제 저전력 적용 성공을 보장하지 않는다.

## 검증

```sh
python3 -m venv .venv
.venv/bin/pip install -r unoq/requirements.txt
.venv/bin/python -m unittest discover -s unoq -p 'test_receiver.py'
.venv/bin/python unoq/test_doa.py --step 5
c++ -std=c++17 -O2 -Wall -Wextra test/test_result_guard.cpp -o /private/tmp/test-soundcap-result
/private/tmp/test-soundcap-result
```

합성 방향 시험 72개와 C++ 결과 검사는 통과했다. 수신 회귀는 15개 중 14개 통과하며, 최신 1배 전송의 큰 입력 보존을 요구하는 `test_transport_preserves_loud_peak_and_marks_actual_overload`는 이 4배 보존 버전에서 실패한다(0.6 입력이 약 0.25로 포화). 이 실패를 숨기도록 코드나 시험을 변경하지 않았다. 합성 시험은 실물 방향 정확도 검증이 아니다.

## 폴더

| 경로 | 용도 |
|---|---|
| `mic3_stream/` | 현재 ESP32 펌웨어: 동기 수음·전송·방향 LED |
| `unoq/` | 현재 UNO Q 계산 서버·수신 회귀 시험·방향 보정 도구 |
| `tools/` | UNO Q AP/자동 실행 설치, UART 기록, 업로드 전송 보완 |
| `test/` | ESP32 결과 신선도·값 범위 검증 |
| `mic3_doa/` | 보관한 ESP32 단독 계산 버전, 이전 GPIO 설정 |
| `mic3_test/`, `sd_dump/`, `sd_sweep/`, 기타 진단 폴더 | 과거 하드웨어 시험. 현재 배선에 맞추기 전 업로드하지 않는다 |
| `records/` | 배선·실측·통합 검수 기록 |
| `HANDOVER.md` | 최신 상태 안내와 기존 문제 해결 이력 |
