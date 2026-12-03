# UNO Q 방향 계산 서버 (`unoq/`)

ESP32-S3(`mic3_stream`)가 Wi-Fi UDP로 보내는 마이크 3개의 소리를 받아서 방향을 계산합니다. 계산한 각도는 UDP로 ESP32에 돌려보냅니다. 알고리즘은 `mic3_doa`의 `doaFrame()`과 같습니다(GCC-PHAT + 360° SRP). 전체 구조는 `HANDOVER.md` 8장에 있습니다.

| 파일 | 내용 |
|---|---|
| `doa_server.py` | 서버. UDP 4210에서 받고, 결과는 오디오를 보낸 주소로 돌려보냅니다. 거리·상수는 파일 맨 위 설정에 모여 있습니다 |
| `test_doa.py` | 네트워크 없이 하는 자체 시험. 실측 배치로 잡음 소리를 합성해 여러 각도에서 추정 오차를 확인합니다 |
| `calibrate.py` | 착용 상태 방향 보정. 12방향 박수를 안내하고 `calib.json`을 만듭니다(4장) |
| `calib.example.json` | 보정표 형식 예시입니다(값을 바꾸지 않는 항등표) |
| `calib.json` | (`calibrate.py`가 만듦) 착용 상태 보정표. 있으면 서버가 자동으로 적용합니다 |

UNO Q 환경: Debian, Python 3.13, numpy는 `~/venv`에 있습니다. **sudo를 쓸 수 없으므로** apt와 systemd는 쓰지 않습니다. 항상 `~/venv/bin/python3`로 실행합니다.

## 1. 맥에서 복사

맥은 아이폰 핫스팟에 IPv6로만 붙습니다. 그래서 `172.20.10.x` 주소로는 접속이 안 되고, **`csaq-04.local`** 이름으로 접속합니다.

UNO Q에는 rsync가 없고, sudo를 쓸 수 없어 설치도 안 됩니다. 그래서 scp로 필요한 파일만 나열해서 복사합니다.

```sh
# 저장소 루트에서 (처음 한 번: 폴더 만들기)
ssh arduino@csaq-04.local mkdir -p unoq
scp unoq/doa_server.py unoq/calibrate.py unoq/test_doa.py unoq/calib.example.json unoq/README.md arduino@csaq-04.local:~/unoq/
```

- **덮어쓰지 않는 파일:** 로그(`*.log`, `doa_log_*.csv`)는 UNO Q에서 만들어지므로 맥에서 보내지 않습니다.
- **보정표:** `calib.json`은 새로 만들었거나 고쳤을 때만 따로 보냅니다.

  ```sh
  scp unoq/calib.json arduino@csaq-04.local:~/unoq/
  ```

## 2. 시험과 실행

```sh
ssh arduino@csaq-04.local
cd ~/unoq
~/venv/bin/python3 test_doa.py                 # 0~355° 5° 간격. 마지막 줄이 PASS인지 확인
# 서버 실행 (Ctrl+C로 종료). 화면 출력과 감지 결과 CSV를 모두 파일로 남김
~/venv/bin/python3 doa_server.py --log 2>&1 | tee -a ~/unoq/server_$(date -u +%Y%m%d_%H%M).log
```

실행할 때마다 파일 두 개가 `~/unoq`에 생깁니다. 이름의 시각은 둘 다 UTC입니다.
- `server_<날짜_시각>.log`: 서버 화면 출력(`[stat]` 줄 포함). 처리 시간과 손실률은 여기에만 남습니다.
- `doa_log_<날짜_시각>.csv`: 감지 결과(`--log`).

측정이 끝나면 맥에서 가져와 기록에 넣습니다(저장소 루트에서).

```sh
scp 'arduino@csaq-04.local:~/unoq/server_*.log' 'arduino@csaq-04.local:~/unoq/doa_log_*.csv' records/raw_logs/
```

**`test_doa.py` 결과 보는 법**
- 기준: 마지막 줄이 `PASS`이고, 처리 시간이 hop(16ms)보다 훨씬 작아야 합니다.
- 맥에서 numpy 2.0으로 돌린 결과:
  - 1° 간격 360방향에서 최대 오차 1°
  - 처리 시간 평균 0.04ms/hop

**서버 출력**
- 시작할 때: 마이크 각도·반지름, 쌍별 최대 지연, 탐색 범위(±11.75), 보정표 사용 여부를 출력합니다.
- 5초마다 `[stat]` 한 줄을 출력합니다:

| 항목 | 의미 |
|---|---|
| `rx` | 받은 패킷 수. 정상은 5초에 약 625개(8ms마다 1개) |
| `loss` | 빠진 패킷 비율. 손실이 생기면 분석 창을 0으로 초기화합니다 |
| `esp-resync` | ESP32가 I2S를 재시작한 횟수 |
| `sat` | int16 포화가 생긴 패킷 수 |
| `proc` | hop 하나 처리 시간(평균/최대) |
| `A/B/C dBFS` | HPF 후 채널별 레벨. 기준은 mic3_doa와 같습니다 |
| `det` / `last` | 감지 횟수, 최근 각도와 신뢰도 |
| `peer` | ESP32 주소 |

ESP32 쪽 시리얼(921600)에는 1초마다 `[stat] tx .. rx .. | ... | -> 172.20.10.x (mDNS) | lag .. ms` 한 줄이 나옵니다.
- `rx`가 0이면 결과가 오지 않는 것입니다. LED 0번이 파란색으로 깜빡입니다.
- `(fallback)`이 보이면 mDNS로 `csaq-04.local`을 찾지 못해서 `secrets.h`의 `UNOQ_IP_FALLBACK`으로 보내는 중입니다. UNO Q에서 `hostname -I`로 실제 주소를 확인합니다.

## 3. 부팅 시 자동 실행 (sudo 없이)

### crontab `@reboot`

```sh
crontab -e
```

맨 아래에 한 줄을 추가합니다. 경로는 절대 경로로 씁니다(`arduino` 사용자의 홈은 `/home/arduino`).

```
@reboot sleep 20 && cd /home/arduino/unoq && /home/arduino/venv/bin/python3 -u doa_server.py --log >> /home/arduino/unoq/doa_server.log 2>&1
```

- `sleep 20`: 네트워크가 올라올 때까지 기다립니다.
- `-u`: 출력이 버퍼에 쌓이지 않고 로그 파일에 바로 기록됩니다.
- **로그 위치**
  - 서버 출력: `~/unoq/doa_server.log`
  - 감지 결과 CSV: `~/unoq/doa_log_<시각>.csv`
- 확인: `crontab -l`로 등록을 보고, 재부팅한 뒤 `tail -f ~/unoq/doa_server.log`로 출력을 봅니다.
- 끄기: `crontab -e`에서 그 줄을 지우고, `pkill -f doa_server.py`로 실행 중인 서버를 끝냅니다.
- **cron 동작 확인:** cron 데몬이 동작해야 `@reboot`가 실행됩니다. `command -v crontab`과 `systemctl is-active cron`(조회만이라 sudo 불필요)으로 확인합니다. cron이 없으면 아래 nohup 방법을 씁니다.

### nohup (지금 바로 백그라운드로)

```sh
cd ~/unoq
nohup ~/venv/bin/python3 -u doa_server.py --log >> doa_server.log 2>&1 &
tail -f doa_server.log          # 보기 (Ctrl+C는 tail만 끝냄)
pkill -f doa_server.py          # 서버 끝내기
```

nohup으로 띄운 서버는 SSH 접속을 끊어도 계속 돕니다. 다만 재부팅하면 다시 띄워야 합니다.

## 4. 보정표 (`calib.json`)

착용 상태에서는 모자를 돌아가는 소리 때문에 측정각이 실제 방향과 어긋납니다. 2026-12-02 착용하지 않은 상태로 박수를 친 결과:

| 박수 방향 | 측정각 | 기대각 |
|---|---|---|
| A | 13~17° | 0° |
| B | 116~122° | 115.7° |
| C | 195~203° | 231.4° |

### 만드는 법: `calibrate.py`

모자를 **Mic B가 정면**에 오게 쓰고, UNO Q에서 실행합니다. 박수 칠 사람이 한 명 더 있으면 편합니다.

```sh
ssh arduino@csaq-04.local
cd ~/unoq
pkill -f doa_server.py                # 서버가 돌고 있으면 먼저 끕니다 (같은 UDP 4210을 씀)
~/venv/bin/python3 calibrate.py
```

1. `착용자 기준 Mic A는 왼쪽(L)/오른쪽(R)?`에 `l` 또는 `r`로 답합니다.
2. `[3/12] 2시 방향 50cm에서 박수 5번 → Enter`처럼 12시부터 11시까지 차례로 안내합니다. 시계는 위에서 본 착용자 기준입니다(12시 = 정면, 3시 = 오른쪽).
3. **Enter를 먼저 누르고**, `지금 박수!`가 나오면 6초 안에 박수를 5번 칩니다.
4. 감지가 3개 미만이면 다시(`r`)나 건너뛰기(`s`)를 고릅니다.
5. 끝나면 표를 출력하고 저장합니다. 그다음 `doa_server.py`를 다시 시작하면 적용됩니다.

| 저장 파일 (`~/unoq`) | 내용 |
|---|---|
| `calib.json` | 새 보정표. 서버가 읽습니다 |
| `calib_<날짜_시각>.json` | 기존 `calib.json`의 백업 |
| `calib_<날짜_시각>.csv` | 기록용 표(실제·측정 각도, 오차, 감지 수, 감지 각도 전체). 파일 이름의 시각은 UTC입니다 |

맥으로 가져와 기록에 넣습니다(저장소 루트에서).

```sh
scp 'arduino@csaq-04.local:~/unoq/calib_*.csv' records/
scp arduino@csaq-04.local:~/unoq/calib.json unoq/
```

**계산 방법**
- 실제 각도(마이크 좌표계) = B 각도(115.7°) ± 시계각. A가 왼쪽이면 +, 오른쪽이면 −입니다.
- 측정 각도 = 6초 동안 감지된 보정 전 각도의 원형 중앙값. 가짜 감지가 몇 개 섞여도 덜 흔들립니다.
- 감지 수는 박수 횟수가 아니라 약 100ms마다 나오는 감지 결과의 수입니다.

**알아 둘 점**
- 실행 중에도 ESP32에 결과를 돌려보내므로 LED가 동작합니다. 이때 LED 각도는 보정 전 값입니다.
- Ctrl+C로 중단하거나 측정한 방향이 3개 미만이면 CSV만 저장하고 `calib.json`은 바꾸지 않습니다.
- 이웃한 방향의 측정각이 같거나 순서가 뒤집히면 경고합니다. 그 구간은 보정이 꼬이므로 다시 재는 것이 좋습니다.

보정은 원 위에서 선형보간합니다(0°/360° 경계를 넘어 이어짐). 측정각이 같은 쌍이 여러 개 있으면 보간이 꼬이므로 방향마다 한 쌍만 넣습니다.
