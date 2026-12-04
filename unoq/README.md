# UNO Q 방향 계산 서버

현재 배포 경로: `/home/arduino/sound-compass/unoq`. 기존 `/home/arduino/unoq`는 원본으로 보존했다.
UNO Q Linux에서 `/home/arduino/venv/bin/python3`를 사용한다. ESP32와 UNO Q는 직접 Wi-Fi UDP로 통신하며 PC나 인터넷은 데이터 경로에 필요하지 않다.

## 현재 네트워크

- UNO Q AP: `SoundCompass-Q`, WPA2, 2.4GHz 채널 6
- NetworkManager 연결 이름: `sound-compass-direct`
- UNO Q 주소: `10.42.0.1/24`, mDNS: `csaq-04.local`
- UDP 포트: 4210. ESP32가 보낸 주소로 결과를 돌려보낸다.
- ESP32 비밀번호: Git 제외 파일 `mic3_stream/secrets.h`
- 네트워크 설정 원본: Git 제외 `build/network-profile.json` (권한 600)

새 UNO Q에서 설정할 때 기존 네트워크를 먼저 확인한다. `tools/setup_unoq_network.py`는 프로젝트 이름의 AP만 만들거나 수정하며 다른 프로필을 삭제하지 않는다. 실행에 필요한 JSON 키는 `connection`, `ssid`, `password`, `address`(`10.42.0.1/24`), `host`(`10.42.0.1`)다. 비밀번호 파일은 공개 저장소에 올리지 않는다.

## USB로 배포·실행

현재 ADB 장치 ID는 `1212224764`이다. 아래에서 `adb`가 PATH에 없으면 Mac의 `/Users/jw/Library/Android/sdk/platform-tools/adb`를 사용한다.

```sh
adb -s 1212224764 shell mkdir -p /home/arduino/sound-compass/unoq /home/arduino/sound-compass/tools
adb -s 1212224764 push unoq/doa_server.py unoq/test_doa.py unoq/test_receiver.py unoq/calibrate.py unoq/run-server.sh unoq/requirements.txt /home/arduino/sound-compass/unoq/
adb -s 1212224764 push tools/install_unoq_service.py tools/setup_unoq_network.py /home/arduino/sound-compass/tools/
adb -s 1212224764 shell /home/arduino/venv/bin/python3 /home/arduino/sound-compass/tools/install_unoq_service.py
adb -s 1212224764 shell tail -n 10 /home/arduino/sound-compass/server.log
```

현재 보드의 venv에는 NumPy가 설치되어 있다. 새 환경에서는 `python3 -m venv ~/venv`, `~/venv/bin/pip install -r requirements.txt`로 만든다.

설치 스크립트는 기존 crontab을 백업·보존하고 `@reboot` 한 줄을 등록한다. `run-server.sh`는 `flock`으로 중복 실행을 막는다. 설치를 다시 실행해도 이미 실행 중인 프로세스의 코드가 교체되지는 않는다. 업데이트 후에는 실행 중인 프로젝트 서버 PID와 작업 디렉터리를 확인하고 해당 프로세스만 종료한 뒤 설치 스크립트를 다시 실행한다. 다른 프로젝트까지 종료하는 `pkill -f`는 사용하지 않는다.

### 서버 끄기

이 프로젝트의 서버만 골라서 끝낸다. `pkill -f`는 쓰지 않는다.

```sh
pgrep -af doa_server.py          # PID 확인
readlink /proc/<PID>/cwd         # /home/arduino/sound-compass/unoq 인지 확인
kill <PID>
```

다시 켤 때는 `/home/arduino/venv/bin/python3 /home/arduino/sound-compass/tools/install_unoq_service.py`를 실행한다.

### 수동 실행 (시험할 때)

자동 실행된 서버를 끈 뒤 UNO Q에서 실행한다. 화면으로 보면서 같은 출력을 파일로도 남긴다(Ctrl+C로 종료).

```sh
cd /home/arduino/sound-compass/unoq
/home/arduino/venv/bin/python3 doa_server.py --log 2>&1 | tee -a /home/arduino/sound-compass/unoq/server_$(date -u +%Y%m%d_%H%M).log
```

`server_<날짜_시각>.log`에는 `[stat]` 줄(처리 시간·손실률)이, `doa_log_<날짜_시각>.csv`에는 감지 결과가 남는다. UNO Q 시계는 UTC라서 파일 이름의 시각은 한국 시각보다 9시간 느리다. 측정이 끝나면 `adb -s 1212224764 pull <파일> records/raw_logs/`로 가져온다.

등록 확인:
```sh
adb -s 1212224764 shell crontab -l
adb -s 1212224764 shell systemctl is-active cron
```

등록과 현재 실행은 확인했지만, 실제 전원 재부팅 후 자동 실행 시험 여부는 통합 기록을 따른다. 이 스크립트는 부팅 시 실행용이며 프로세스 장애 감시자는 아니다.

## 시험

UNO Q에서:
```sh
cd /home/arduino/sound-compass/unoq
/home/arduino/venv/bin/python3 -m unittest test_receiver.py
/home/arduino/venv/bin/python3 test_doa.py --step 5
```

5° 간격 72개 합성 방향 시험은 지연 부호와 추정 알고리즘을 검증한다. 실제 모자의 회절·반사·마이크 오차를 포함한 정확도를 뜻하지 않는다. 한 hop은 16ms이며 계산 시간은 이 간격보다 작아야 한다.

## 프로토콜과 고장 처리

오디오: `SC | version:u8 | flags:u8 | seq:u32 | PCM:int16[128][3]` = 776바이트.
결과: `SR | seq:u32 | angle:int16 | confidence:u8` = 9바이트. 모두 little-endian이다.

`STREAM_GAIN`은 ESP와 서버가 같아야 한다. 현재 ESP·UNO Q 모두 **1배**, 응답 간격은 **32ms**이다. A·B 교체 후 원시 A 포화가 반복됐던 문제는 2026-12-04 ESP의 I2S0 정렬을 Philips 기본값으로 복구해 해결했다. 서버 알고리즘과 무효 오디오 거부 기준은 변경하지 않았고 사용자가 실제 방향 반응을 확인했다. 상세 검증 범위는 `records/i2s-alignment-repair-20261204.md`를 따른다.

- 플래그: 1 I2S 재시작, 2 int16 포화, 4 원시 샘플 클리핑, 8 상수/누락 채널.
- 각도 0..359는 방향, -1은 유효한 방향 없음, -2는 오디오 무효다.
- 신뢰도는 0..100. 방향은 최소 25 이상에서만 전송·표시한다.
- 패킷 누락·재시작·장시간 중단 시 분석 창과 누적 상관을 함께 초기화한다. 새 분석 창이 채워진 후 계산한다.
- 포화·클리핑·상수 채널은 계산하지 않고 -2로 이전 방향 표시를 지운다.
- ESP32는 발신 주소·길이·값 범위·시퀀스·300ms 신선도를 검사한다.
- ESP32 대기 큐는 8패킷(64ms)이며 송신이 수음을 막지 않는다.
- 방향 결과 전송 간격은 32ms(2 hop)다. 패킷이 끊겨 분석 창을 채우지 못해도, 유효한 패킷을 받는 동안에는 실제 경과 시간 기준 약 100ms마다 상태를 응답한다. 분석 창이 불완전할 때는 -2로 이전 방향을 지우며 방향을 추측하지 않는다.

ESP32 상태 로그의 `rtt`는 해당 시퀀스의 실제 송신부터 응답 수신까지 걸린 시간(UNO Q 계산 포함)이다. `reply-age`는 마지막 응답을 받은 뒤의 경과 시간, `lag`는 현재 오디오와 마지막 응답의 시퀀스 차이이므로 결과 전송 주기도 포함한다. `rtt`만으로 소리가 난 순간부터 LED가 보일 때까지의 전체 지연을 판단하지 않는다. `rejected-res`는 오래됐거나 순서가 맞지 않는 결과를 거부한 수다. `link-lost`는 마지막 카운터 초기화 이후 3초 응답 부재 상태에 들어간 횟수다.

정상 방향 모드에서는 파란 위치 표시와 통신 경고 깜빡임을 사용하지 않는다. 초록색은 새 방향을 받으면 바로 갱신하고, 유효한 새 방향이 없으면 최대 1.5초 유지한다. 3초 이상 유효한 응답이 없으면 표시를 끄고 `[link]` 로그와 `link-lost` 카운터로 기록한다. 수동 `l` 색상 시험에는 마지막 LED의 파란색 시험 단계가 남아 있다. 이 동작은 현재 ESP에 적용됐다.

5초마다 출력하는 `[stat]`에서 `rx`는 약 625패킷, `loss`는 누락 비율, `invalid`는 무효 오디오, `proc`는 hop 계산 시간이다. `det`는 방향 판정 횟수이고 `last`는 최근 판정이다. 마이크 바로 앞의 큰 박수나 접촉 충격은 포화되어 제외될 수 있다.

로그:
- 서버 상태: `/home/arduino/sound-compass/server.log` (자동 실행), `/home/arduino/sound-compass/unoq/server_*.log` (수동 실행)
- 방향 기록: `/home/arduino/sound-compass/unoq/doa_log_*.csv`
- PCM 음성 자체는 기본 서버가 저장하지 않는다.
- 로그는 자동 순환하지 않으므로 장기 사용 시 보관·정리 정책을 추가한다.

## 실제 방향 보정

`calibrate.py`는 보드에 있던 원본을 가져와 현재 서버의 수신·계산 코드를 공유하도록 유지했다. 기존 서버를 종료한 뒤(위 "서버 끄기") 터미널에서 실행하면 12방향을 안내한다. UDP 4210을 동시에 사용하는 서버 두 개는 실행할 수 없다.

```sh
cd /home/arduino/sound-compass/unoq
/home/arduino/venv/bin/python3 calibrate.py
```

Mic B를 정면으로 쓰고 A의 착용자 기준 좌우를 입력한다. 방향마다 **Enter를 먼저 누르고**, `지금 박수!`가 나오면 6초 안에 50cm 거리에서 박수를 5번 친다. 측정 CSV는 보존한다. 중단·샘플 부족·뒤집힌 보정 순서·중복 측정각이면 기존 `calib.json`을 덮어쓰지 않는다. 정상 보정표도 기존 파일을 백업한 뒤 원자적으로 교체한다. 완료 후 서버를 다시 시작해야 보정이 적용된다. 이번 통합에서 실제 착용 보정은 아직 하지 않았다.

- 시계 방향은 위에서 본 착용자 기준이다(12시 = 정면, 3시 = 오른쪽).
- 실제 각도 = B 각도(115.7°) ± 시계각. A가 왼쪽이면 +, 오른쪽이면 −다.
- 측정 각도 = 6초 동안 감지된 보정 전 각도의 원형 중앙값. 감지가 3개 미만이면 다시(`r`)나 건너뛰기(`s`)를 고른다. 감지 수는 박수 횟수가 아니라 방향 결과의 수다.
- 보정 중 LED에는 보정 전 각도가 표시된다.

| 저장 파일 | 내용 |
|---|---|
| `calib.json` | 새 보정표. 서버가 읽는다. Git에는 올리지 않는다(`.gitignore`) |
| `calib_<날짜_시각>.json` | 기존 `calib.json`의 백업 |
| `calib_<날짜_시각>.csv` | 기록용 표. `adb pull`로 가져와 `records/`에 넣는다 |
