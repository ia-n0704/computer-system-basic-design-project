# UNO Q 통합·검수 기록 — 2026-12-03

## 작업 범위와 보존

요청: 현재 ESP 펌웨어/설계 파악, UNO Q에서 방향 계산 후 ESP32의 LED 41개로 표시, 코드 검수·개선.

- 기준 소스: `origin/main`의 `2c1c2b4` (GitHub `ia-n0704/computer-system-basic-design-project`).
- 작업 트리: `/Users/jw/Documents/sound-compass-unoq`, 브랜치 `codex/unoq-integration-20261203`.
- 기존 `/Users/jw/Documents/sound-compass-cap`의 작업 중 변경은 보존했다.
- 작업 시작 시 ESP에서 `mic3_doa`가 실행되고 있었고 UART에서 A/B/C 레벨과 각도를 확인했다. 실행 바이너리에서 원래 C++ 소스 전체를 복원한 것은 아니다. GitHub 소스, 실행 로그, 보드의 별도 UNO Q 소스를 비교했다.
- UNO Q 원본 `/home/arduino/unoq`는 보존했다. 현재 배포는 `/home/arduino/sound-compass/unoq`다.
- UNO Q 원본은 기존 작업 트리 `build/unoq-original-20261203/`에도 백업했다.

## 현재 하드웨어 및 구조

ESP32-S3 rev0.2, flash 16MB, embedded PSRAM 8MB. 현재 펌웨어는 PSRAM을 사용하지 않는다.
ESP USB-UART: `/dev/cu.usbmodem57640397601`, 921600bps, CH343.
UNO Q ADB: `1212224764`, Linux aarch64, Python 3.13 + NumPy venv.

사용자 확인 GPIO: SCK 15↔16, WS 5↔6, A/B SD 2, C SD 1, LED DIN 4.
LED 41개, A=첫 칸(0), B=21번째(20), C=마지막(40), C→A 구간에는 LED 없음.
실제 거리의 새 측정은 하지 않았고 저장소의 AB18/BC18/CA20.5cm를 사용한다.

ESP는 같은 SCK/WS에 동기화된 I2S0(A/B)와 I2S1(C)을 읽고 HPF 후 int16 3채널 오디오를 보낸다.
UNO Q가 GCC-PHAT/SRP를 계산하고 0..359°와 신뢰도를 응답한다.
UNO Q가 WPA2 AP `SoundCompass-Q`를 제공한다. 서버 주소 `10.42.0.1:4210/UDP`.
PC 없이 두 보드 사이에서 직접 통신한다.

## 검수에서 수정한 부분

| 문제 | 수정 |
|---|---|
| 현재 배선과 저장소의 GPIO가 다름 | 현재 핀·41개 설정을 `config.h`에 모음 |
| 현재 16MB USB-UART 보드에 이전 4MB/USB CDC 빌드 안내 | 보드 확인 후 16MB, CDC 비활성, PSRAM 미사용으로 빌드 |
| I2S 부분 읽기를 짧은 쪽 길이로 합쳐 C와 A/B 시간축이 틀어질 수 있음 | 양쪽 모두 정확한 hop 길이일 때만 사용, 시간 제한과 동시 재시작 |
| 패킷 누락 뒤 SRP 누적값이 남음 | 분석 창·상관 누적·대기 패킷을 함께 초기화하고 새 창을 채움 |
| 중복·역순·재시작 시퀀스 처리 | wrap, 명시적 재시작, 중단 후 재연결을 구분 |
| 죽은 한 채널이나 포화 신호에서 그럴듯한 방향 출력 가능 | 채널별 상수 검사, SAT/CLIP/BAD_AUDIO 무효화, -2 응답으로 표시 즉시 해제 |
| 오래되거나 잘못된 결과 패킷을 LED에 표시 | 발신 IP/포트·정확한 길이·범위·신뢰도·시퀀스·300ms 신선도 검사 |
| 태스크 사이 결과 필드가 따로 갱신됨 | 결과 전체를 critical section으로 공유, 카운터/시간 최대값 atomic 처리 |
| 송신 대기 지연 | 큐 32→8패킷(64ms), Wi-Fi 재연결 시 소켓 재생성 |
| 중복 서버가 같은 UDP 포트를 공유 | 재사용 옵션 제거, 실행기 flock 적용 |
| 불량 보정표로 기존 파일을 덮어씀 | 보정 순서·유한값·중복 검증 후에만 백업·원자적 교체 |
| 소리 감지와 LED 출력 문제 구분 어려움 | 소리를 계속 처리하는 12초 강제 LED 시험과 실제 표시 각도 로그 추가 |

완전한 하드웨어 고장 자동 진단이나 실시간 운영체제의 모든 실패를 보장하는 것은 아니다. 기존 진단/단독 펌웨어는 이력 보존용이며 현재 GPIO를 일괄 적용하지 않았다.

## 확인한 시험

- ESP32 빌드 성공, 업로드 후 esptool SHA 검증 통과.
- C++ 결과 패킷 검증 시험 통과: 미래/중복/역순/오래된 시퀀스, 재동기화 이전 결과, 시퀀스 wrap, 각도·신뢰도 범위.
- Python 수신/보정 회귀 시험 11개 통과: Mac 및 실제 UNO Q(0.132초).
- UNO Q에서 72개 합성 방향(5° 간격): 최대 오차 0°, 누락 0. 처리 평균 약 1.27ms, 최대 약 6.87ms / hop 16ms. **실제 착용 정확도를 뜻하지 않는다.**
- 초기 90초 UART 기록: `build/live-integration-20261203.log/.json`.
  - 연결 후 송신 대체로 124~126패킷/초, 응답 약 8~12개/초.
  - I2S overflow=0, resync=0, short read=0.
  - 초기 Wi-Fi 연결 중 q-drop 100/net-drop 191 이후 해당 누적값은 증가하지 않았다.
  - 큰 소리 구간에 C 클리핑과 int16 포화가 발생해 해당 패킷은 무효화했다. 모든 샘플이 깨끗했다고 판정하지 않는다.
- 실제 UNO Q 로그에서 3채널 레벨·방향 판정·ESP 시리얼의 수신 방향/LED 각도 변화를 확인했다.
- cron 서비스 active, 프로젝트 `@reboot` 등록, 실행 중 프로세스 작업 경로 확인. **실제 UNO Q 전원 재부팅 시험은 하지 않았다.**

### LED 실물 확인 진행

RGB(`NEO_GRB`, 3바이트/픽셀) 강제 시험은 로그상 4단계 모두 실행됐지만, 사용자는 색/위치가 예상과 다르다고 응답했다.
RGBW(`NEO_GRBW`, 4바이트/픽셀) 비교 시험에서도 사용자는 위치/색이 맞지 않는다고 응답했다. RGBW 형식 불일치로 확정할 수 없으며 전체 동작이 완료됐다고 판정하지 않는다. LED 모델·전압 확인을 요청하고, 형식/색상 순서에 무관한 흰색 바이트열로 전체 점등을 추가 확인한다.
Adafruit 자료에 따르면 RGBW는 32비트/픽셀을 사용하므로 RGB 24비트 설정으로 41개를 보내면 약 30.75픽셀 분량이다.
참고: [Adafruit RGBW 설명](https://www.adafruit.com/product/4776), [공식 라이브러리 픽셀 형식](https://adafruit.github.io/Adafruit_NeoPixel/html/_adafruit___neo_pixel_8h_source.html).

## 업로드 오류와 복구 방법

이 Mac/CH343에서 일반 esptool은 stub 업로드 checksum 0107, ROM 직접 쓰기는 invalid-format 0105로 실패했다.
`tools/paced_esptool.py`는 직렬 쓰기를 64바이트씩 나누고 실제 wire 시간과 4ms 여유를 둔다.
esptool의 이미지 검증·쓰기 후 hash 검증은 유지한다. 이 방식으로 정상 업로드했다.
참고: [Espressif 문제 해결](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/troubleshooting.html), [Mac USB-UART 관련 이슈](https://github.com/espressif/esptool/issues/1058).

현재 Mac에서 전체 이미지 업로드:

```sh
/opt/homebrew/Cellar/esptool/5.7.0/libexec/bin/python tools/paced_esptool.py --chip esp32s3 --port /dev/cu.usbmodem57640397601 --baud 460800 write-flash --no-progress 0x0 /private/tmp/sound-compass-unoq-build/mic3_stream.ino.bootloader.bin 0x8000 /private/tmp/sound-compass-unoq-build/mic3_stream.ino.partitions.bin 0xe000 /Users/jw/Library/Arduino15/packages/esp32/hardware/esp32/4.0.0/tools/partitions/boot_app0.bin 0x10000 /private/tmp/sound-compass-unoq-build/mic3_stream.ino.bin
```

같은 파티션 구성에서 앱만 갱신할 때는 `write-flash --no-progress 0x10000 .../mic3_stream.ino.bin`으로 쓴다.
포트를 사용하는 모니터는 먼저 닫는다. 이 USB-UART에서는 포트 열 때 부팅 로그가 다시 보이는 현상이 있어서 진단 명령은 최소 6초 기다려 전송한다.

### 원래 펌웨어 백업

기존 작업 트리:
`/Users/jw/Documents/sound-compass-cap/build/esp-original-20261203-partitions-4m.bin`

- flash 전체 16MB가 아니라 **구성된 모든 파티션을 포함하는 앞 4MiB**를 백업했다.
- SHA256: `b26d08d87ef16082b3a88426f41703173473fcc488edf35ac8dbc3e219707b52`
- 원본 파티션: nvs 0x9000, otadata 0xe000, app0 0x10000, app1 0x150000, spiffs 0x290000, coredump 0x3f0000.
- 새 빌드 파티션 테이블이 원본과 byte 단위로 같은 것을 확인했다.
- 복원 시 위 paced writer로 원본 파일을 **0x0부터** 기록한다. NVS도 원본 시점으로 되돌아간다.
- 바이너리와 네트워크 비밀번호는 Git 제외, 파일 권한 600으로 보관한다.

## 남은 확인

- LED 형식을 실물 시험으로 확정하고 41개 위치가 맞는지 확인.
- A/B/C를 구분한 실제 소리 위치와 LED 방향 대조, 필요한 경우 착용 보정.
- 최종 연결 중단·자동 회복 시험 및 연속 운전 결과 추가.
- 배터리 전원/전원 재부팅은 이번 USB 시험과 별개다.

## 추가 실기 결과와 현재 요청

- 사용자 확인: LED 제품은 **WS2812B**, VCC는 **5V 전원**. 따라서 기본 형식은 GRB(3바이트)로 확정했다. RGBW 시험은 원인 해결이 아니었다.
- 색상 순서와 무관한 164바이트 동일 값 흰색 시험에서 사용자는 **8개만 켜진다**고 보고했다. 41개 출력 완료로 판정하지 않는다.
- 8초 송신 중단/재개 실기 시험: `build/universal-and-recovery-20261203.json`의 `pause_observed=true`, `recovered=true`. I2S overflow/resync는 0이었다. 중단 전 일시적인 UDP 송신 오류 16회가 있었고 이후 수신·송신이 회복됐다.
- 기존 Adafruit/Arduino 경로는 non-DMA RMT 1블록과 인터럽트 재충전 방식이다. 전체 41픽셀 프레임을 담는 DMA 방식 `dma_neopixel.h`를 추가해 경쟁에 의한 반복/잘못된 신호 가능성을 줄였다. 원인 확정은 실물 재시험이 필요하다. [Espressif RMT FAQ](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/rmt.html#faq)
- **최신 사용자 요청:** 모든 LED를 흰색으로 계속 켜 둘 것. `LED_SOLID_WHITE_TEST=1`, RGB 각 채널 8/255, 100ms마다 전체 프레임 재전송. 방향 표시를 일시 중지하고 마이크와 UNO Q는 유지한다. 전원을 다시 켜도 이 시험 상태로 시작한다.
- 첫 DMA 실기에서 드라이버가 2048심볼 버퍼를 거부했다(`mem_block_symbols can't exceed 2047`). 1536심볼로 줄이고 컴파일 시 프레임 크기/하드웨어 한계를 검사하도록 수정했다. 41픽셀 RGB는 985심볼(리셋 포함), RGBW 진단은 1313심볼이므로 전체 프레임이 버퍼 안에 들어간다.
- **최종 흰색 펌웨어 업로드 검증 통과.** 앱 SHA256 `38cf2752ed59836a80205b8bb3a5f81c64c157edf2a657964f27c02ac0f00a04`. 실기 로그 `build/continuous-white-final-20261203.log`에 `RMT DMA ready: GPIO4, 41 pixels, 1536 symbols`와 `continuous WHITE`를 확인했다. 관찰한 상태 출력 31개 동안 LED DMA 오류와 I2S overflow/resync는 0이었다.
- **사용자 실물 확인: 여전히 입력 쪽 첫 8개만 연속으로 점등.** 따라서 전체 41개 실물 출력은 해결되지 않았다. 우선 8번째 DOUT→9번째 DIN 연결, 9번째 이후 5V/GND, 8번째 출력/9번째 LED 소자를 점검해야 한다. 소프트웨어 로그만으로 이 중 하나를 확정할 수 없다.
- 요청한 70초 연속 기록은 USB가 사라지면서 `Device not configured`로 중단되었다. 이후 ESP 포트가 없고 UNO Q 수신도 0인 것을 확인했다. 70초 시험 통과로 기록하지 않는다. 펌웨어는 재연결 시 흰색 고정 상태로 시작한다.

## 납땜 수정 후 방향 시험 재개

- 사용자가 납땜을 수정한 뒤 약 30개까지 점등된다고 확인했다. 전체 41개 점등은 아직 복구됐다고 판정하지 않는다.
- ESP USB와 UNO Q 서버 연결을 다시 확인했다. UNO Q가 5초당 약 625패킷을 받고 세 채널 레벨·방향 판정을 출력한다.
- 사용자 요청에 따라 `LED_SOLID_WHITE_TEST=0`으로 변경해 방향 표시를 재개한다. LED 좌표는 A=0, B=20, C=40으로 유지하므로 미점등 구간을 앞쪽 LED로 임의 압축하지 않는다.
- 우선 A/B 쪽 실제 소리와 LED 위치를 비교한다. C 쪽은 미점등 구간 때문에 시각적으로 확인되지 않을 수 있어 수신 각도 로그를 함께 본다.
- 빌드 완료 후 USB가 다시 끊겨 첫 업로드 시도는 포트 열기 전에 실패했다. 사용자가 재연결한 뒤 방향 펌웨어 업로드와 flash hash 검증을 완료했다. 앱 SHA256: `2c6bfbabc907b651d8d99ca066047a25c859675c2f324ed7bddd2d2cd42b0c70`.
- 재업로드 후 60.15초 기록 완료: `build/direction-after-solder-20261203.log/.json`. DMA 초기화 정상, 흰색 고정 비활성, LED 전송 오류/USB 오류/I2S overflow/resync 모두 0. 세 채널 레벨과 UNO Q 응답, 표시 각도 변화를 확인했다. 연결 후 송신은 대체로 124~126패킷/초였다.
- C 입력 클리핑 경고와 int16 포화가 일부 기록되어 해당 패킷은 방향 계산에서 제외했다. 약한 박수로 먼저 비교하도록 안내했다. 실제 A/B 소리 위치와 LED 표시의 일치 여부는 사용자 확인이 필요하며 각도 정확도 검증 완료로 간주하지 않는다.

## 늦은 반응·파란 깜빡임 분석 및 수정

- 사용자: 소리보다 초록 LED가 늦게 켜지고 끝의 파란 LED가 깜빡임.
- UNO Q 5초 단위 로그에 음성 패킷 손실 9.5%, 64.6%, 26.1% 구간이 있었다. 이 기록만으로 무선 구간 손실과 ESP 송신 전 손실을 구분하지는 못한다. UNO Q hop 계산은 대체로 1ms 안팎이며 Linux UDP 수신 버퍼 오류는 0이었다.
- 수정 전 60초 ESP 기록: `build/latency-baseline-20261203.log/.json`. 당시에는 연결 후 약 124~126패킷/초, I2S 재시작 0, LED 오류 0이었다. 이 구간에서도 일부 int16 포화는 있었다.
- 시간 비교 경쟁 오류: loop가 `now`를 읽은 뒤 netTask가 더 새로운 응답 시각을 저장하면 `now - result.ms`가 unsigned 정수에서 크게 뒤집혀 잘못된 통신 두절 판단을 할 수 있었다. 공유 응답 스냅샷을 먼저 읽고 현재 시간을 뒤에 읽도록 loop와 mDNS 경로를 수정했다. 이 버그가 사용자가 본 모든 깜빡임의 원인이라고 단정하지 않는다.
- 정상적인 분석 hop을 만들지 못하면 오디오 시간도 진행하지 않아 상태 응답이 멈추는 구조를 수정했다. 연속 오디오가 불완전해도 새 패킷이 오면 실제 경과 시간 기준 상태 응답을 보낸다. 이때는 무효 방향(-2)으로 표시를 지운다.
- 방향 결과 간격 100→32ms. 신뢰도 기준과 소리 크기 감지 기준, 마지막 표시 유지 시간 1.5초는 유지했다. 유지 시간은 새로운 방향의 표시를 지연시키는 대기 시간이 아니다.
- ESP에 시퀀스별 실제 송신 시각 기록을 추가했다. `rtt`/`reply-age`/거부된 응답/통신 두절 횟수를 분리해 기록하고 실제 송신 이후 300ms를 넘긴 결과를 거부한다. 기존 `lag`는 보고 주기까지 포함하므로 실제 왕복 지연과 구분한다.
- Mac 및 실제 UNO Q에서 회귀 시험 14개 통과. 매번 한 패킷씩 빠져 분석 hop이 4초 동안 하나도 생기지 않는 조건에서도 약 100ms 상태 응답과 방향 무효화를 검증했다. 깨끗한 합성 입력에서는 첫 감지 지연 64ms 이내 및 반복 갱신 간격 49ms 이내를 확인했다(실제 하드웨어 전체 지연 시험 아님).
- UNO Q 합성 방향 72개 모두 통과, 최대 오차 0°/누락 0. 이번 실행의 hop 계산 평균 1.34ms, 최대 3.86ms.
- 이전 UNO Q 서버 파일은 `doa_server.before-latency-20261203.py`로 보존하고 프로젝트 서버만 교체했다.

### 지연 개선 적용 후 확인과 입력 포화 개선 대기

- `build/latency-fixed-20261203.log/.json`: 지연 개선 펌웨어와 서버를 실제 연결해 100초 관찰했다. 정상 구간 응답은 초당 약 31~35회, 초당 상태 로그에 표본으로 찍힌 왕복 시간은 주로 10~20ms, 최대 105ms였다. 이는 소리 발생부터 LED 점등까지의 전체 지연이나 모든 응답의 분포를 측정한 것은 아니다.
- I2S overflow/resync 0, LED 오류 0, USB 오류 없음. 부팅 후 AP 연결 전 경고 한 차례 외에 정상 연결 구간의 추가 통신 두절 경고는 없었다. 의도적으로 8초 송신을 멈추자 3003ms 후 경고가 발생하고 송신 재개 후 복구했다. 부팅 전 연결 대기의 큐/송신 drop 카운터와 의도적인 중단을 정상 수신 구간의 장애로 해석하지 않는다.
- 원시 입력 CLIP과 죽은 채널 표시는 0인데 int16 SAT가 발생한 구간이 있었다. 전송 증폭 4배가 입력 피크를 잘라 해당 소리를 계산에서 제외할 수 있으므로 ESP·서버 소스의 STREAM_GAIN을 1배로 맞췄다. 원시 마이크 자체의 클리핑은 이 변경으로 해결되지 않는다.
- 개선 소스 회귀 시험은 Mac과 실제 UNO Q에서 15개 통과했다. 합성 입력의 정상 크기(-35dB)와 큰 소리(-15dB) 조건에서 첫 감지 64ms 이내 및 갱신 간격 49ms 이내를 확인했다. 실제 UNO Q에서 작은 소리(-45dB) 합성 방향 72개 시험도 누락 0, 최대 오차 1°로 통과했다(실제 환경 정확도 검증 아님). ESP 빌드도 성공했다.
- **1배 펌웨어 업로드는 포트가 없어서 쓰기 시작 전에 실패했다.** 사용자는 LED 중간이 다시 끊겨 납땜을 수정하려고 USB를 직접 분리했다고 확인했다. 이 USB 분리를 자발적인 통신 장애의 증거로 사용하지 않는다.
- UNO Q 서버는 `doa_server.before-gain-20261203.py`에서 복구해 **현재 실제 ESP와 UNO Q 모두 4배, 결과 간격 32ms**로 일치시켰다. 재시작 PID는 1437이다. 1배 서버 준비본은 UNO Q의 `doa_server.gain1-ready-20261203.py`와 로컬 소스에 보존했다. 다음 연결 시 1배 ESP 업로드 성공·해시 검증 후 서버를 1배로 교체하고 실시간 시험해야 한다.

## 파란 표시 제거 및 GitHub 반영

- 사용자 요청에 따라 정상 방향 모드의 A/B/C 파란 위치 표시와 통신 두절 시 첫 LED 파란 깜빡임을 제거했다. 방향이 없거나 유효하지 않으면 꺼지고, 통신 두절 시에도 꺼진 상태를 유지한다. 초록 방향 표시와 C→A 구간의 빨간 표시, 41개 좌표는 유지한다.
- 통신 두절 검출, `[link]` 시리얼 로그와 `link-lost` 카운터는 유지한다. 수동으로 실행하는 `l` 색상 시험의 파란 단계는 그대로다.
- 보정 도구 안내도 LED 깜빡임 대신 전원·Wi-Fi·시리얼 tx 확인으로 수정했다.
- ESP는 LED 납땜 수리로 분리된 상태이므로 이번 변경을 장비에 업로드하지 않았다. GitHub 소스와 실제 장비의 차이는 루트 README에 명시한다.
- 반영 전 검증: ESP 빌드 성공(프로그램 1,012,208바이트), Python 회귀 시험 15개 통과, 합성 방향 72개 최대 오차 0°·누락 0, C++ 결과 검증 시험 통과, `git diff --check` 통과. 게시 대상 21개 파일에서 프로젝트 비밀번호·인증 토큰·펌웨어 바이너리가 포함되지 않은 것을 확인했다.
