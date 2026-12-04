# USB · 외부 LED 5V 재배선 회로도

2026-12-04 사용자가 선택한 전원 구성: ESP32-S3와 UNO Q는 각각 USB 전원, WS2812B 41개는 별도 5V 전원. GPIO는 `mic3_stream/config.h`와 대조했다.

- [전체 PDF — A3 가로 3쪽](sound-compass-usb-5v-wiring.pdf)
- 마이크·ESP·UNO Q: [PNG](01-microphones.png) / [SVG](01-microphones.svg)
- LED·전원: [PNG](02-led-power.png) / [SVG](02-led-power.svg)
- 연결·부품표: [PNG](03-connections-parts.png) / [SVG](03-connections-parts.svg)
- [연결표 CSV](connections.csv), [부품표 CSV](bom.csv), [핀별 연결 JSON](netlist.json), [인쇄용 HTML](schematic.html)

실물 보드의 핀 배치를 그린 도면이 아니라 GPIO·핀 이름 기준 연결도다. 마이크 SD와 SCK는 별개의 선이며, A/B만 SD를 공유하고 C는 분리한다. GPIO16은 SCK의 33Ω 저항 뒤, GPIO6은 WS 공통선에 연결한다. LED 입력은 DIN이다.

U1 74AHCT125와 추가 저항·커패시터는 재배선 권장안이며 실제 실장 여부를 확인한 것이 아니다. 마이크 모듈에 이미 실장된 0.1µF 커패시터도 확인한다. 근거 데이터시트와 제조사 안내 링크는 도면 3쪽 및 `netlist.json`에 포함했다.

## 생성

Python 3의 표준 라이브러리로 SVG·HTML·CSV·JSON을 생성한다. 현재 GPIO와 LED 개수, 핀 중복 연결, SD/클럭 분리, 전원 분리 및 U1 핀 할당을 검사한다.

```sh
python3 hardware/usb-5v-20261204/generate.py
```

PNG·PDF는 Node.js 환경에서 `playwright` 모듈과 Chromium을 사용할 수 있을 때 다음 명령으로 다시 만든다. 페이지 밖으로 나가는 글자를 검사하며, 회로 연결과 글자 겹침은 별도로 육안 검수한다.

```sh
node hardware/usb-5v-20261204/render.cjs
```

배포된 PNG는 2700×1910, PDF는 3쪽이다. SVG를 직접 수정한 뒤 생성기를 실행하면 수정 내용이 덮어써지므로 반복 수정은 `generate.py`에 반영한다.
