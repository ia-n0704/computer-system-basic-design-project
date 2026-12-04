#!/usr/bin/env python3
"""Generate reviewable SVG wiring sheets, a netlist, and the component list.

The drawing uses logical pin names, not the physical order of an ESP board.
No firmware or connected hardware is modified.
"""
from pathlib import Path
import csv
import html
import json
import re

OUT = Path(__file__).resolve().parent
ROOT = OUT.parents[1]
W, H = 1800, 1273
C = dict(ink='#17304b', muted='#60748a', edge='#cfdae6', pale='#f4f7fb',
         sck='#00856b', ws='#1479bf', ab='#7a42b5', c='#ba3d83',
         v3='#ce4844', v5='#c57405', gnd='#29384a', led='#9b6a00', wifi='#078c9c')
SOURCES = [
    ('TDK · INMP441, pp. 8 / 11 / 15', 'https://product.tdk.com/system/files/dam/doc/product/sw_piezo/mic/mems-mic/data_sheet/inmp441.pdf'),
    ('TI · SN74AHCT125, 14-pin pinout / supply', 'https://www.ti.com/lit/ds/symlink/sn74ahct125.pdf'),
    ('Adafruit · NeoPixel Best Practices', 'https://learn.adafruit.com/adafruit-neopixel-uberguide/best-practices'),
    ('Adafruit · Powering NeoPixels', 'https://learn.adafruit.com/adafruit-neopixel-uberguide/powering-neopixels'),
]

# Unique terminal memberships: separate electrical nets may never share a pin.
NETS = {
    'BCLK_DRV': ['ESP.GPIO15', 'R1.1'],
    'SCK': ['R1.2', 'ESP.GPIO16', 'A.SCK', 'B.SCK', 'C.SCK'],
    'WS': ['ESP.GPIO5', 'ESP.GPIO6', 'A.WS', 'B.WS', 'C.WS'],
    'SD_AB': ['ESP.GPIO2', 'A.SD', 'B.SD', 'R2.1'],
    'SD_C': ['ESP.GPIO1', 'C.SD', 'R3.1'],
    '+3V3': ['ESP.3V3', 'A.VDD', 'B.VDD', 'C.VDD', 'B.LR', 'C1.1', 'C2.1', 'C3.1'],
    'LED_DATA_3V3': ['ESP.GPIO4', 'U1.2', 'R5.1'],
    'LED_DATA_5V': ['U1.3', 'R4.1'],
    'LED_DIN': ['R4.2', 'STRIP.DIN'],
    '+5V_LED': ['PSU.+', 'STRIP.5V', 'U1.14', 'U1.4', 'U1.10', 'U1.13', 'C4.1', 'C5.+'],
    'GND': ['ESP.GND', 'A.GND', 'B.GND', 'C.GND', 'A.LR', 'C.LR',
            'R2.2', 'R3.2', 'R5.2', 'C1.2', 'C2.2', 'C3.2', 'C4.2', 'C5.-',
            'PSU.-', 'STRIP.GND', 'U1.1', 'U1.5', 'U1.7', 'U1.9', 'U1.12'],
}
NC = ['U1.6', 'U1.8', 'U1.11', 'STRIP.DOUT']
BOM = [
    ('R1', '33 Ω', '1', 'SCK 직렬 · ESP GPIO15 바로 옆'),
    ('R2, R3', '100 kΩ', '2', 'SD_AB / SD_C 각각 → GND'),
    ('R4', '330 Ω', '1', 'LED DIN 바로 앞 · U1 출력 직렬'),
    ('R5', '10 kΩ', '1', 'U1 입력 풀다운 → GND · 권장 추가'),
    ('C1–C3', '0.1 µF', '3', '각 마이크 VDD–GND · 실장 여부 확인'),
    ('C4', '0.1 µF', '1', 'U1의 14–7번 바로 옆 · 권장 추가'),
    ('C5', '1000 µF / 10 V', '1', 'LED 5V–GND · 극성 주의 · 권장 추가'),
    ('U1', 'SN74AHCT125', '1', '3.3V → 5V 변환 · 14핀 · 권장 추가'),
    ('PSU', '정전압 5 V DC', '1', 'LED 전용 · 3 A 이상 권장'),
]


def validate():
    config = (ROOT / 'mic3_stream/config.h').read_text()
    expected = dict(PIN_BCLK=15, PIN_BCLK_IN=16, PIN_WS=5, PIN_WS_IN=6,
                    PIN_SD0=2, PIN_SD1=1, PIN_LED=4, NUM_LED=41)
    for key, value in expected.items():
        assert re.search(rf'^#define\s+{key}\s+{value}\b', config, re.M), key
    seen = {}
    for net, pins in NETS.items():
        for pin in pins:
            assert pin not in seen, (pin, seen.get(pin), net)
            seen[pin] = net
    assert seen['A.SD'] == seen['B.SD'] == 'SD_AB'
    assert seen['C.SD'] == 'SD_C'
    assert all(seen[f'{m}.SCK'] == 'SCK' for m in 'ABC')
    assert all(seen[f'{m}.WS'] == 'WS' for m in 'ABC')
    assert all(seen[f'{m}.VDD'] == '+3V3' for m in 'ABC')
    assert seen['A.LR'] == seen['C.LR'] == 'GND' and seen['B.LR'] == '+3V3'
    assert seen['ESP.GPIO16'] == 'SCK' and seen['ESP.GPIO6'] == 'WS'
    assert all(pin not in seen for pin in NC)
    assert all('ESP.' not in p for p in NETS['+5V_LED'])
    assert set(f'U1.{n}' for n in range(1, 15)) == {p for p in seen if p.startswith('U1.')} | set(NC[:3])
    return expected


class SVG:
    def __init__(self, title, subtitle, page):
        self.parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" role="img">',
                      f'<title>{html.escape(title)}</title><desc>{html.escape(subtitle)}</desc>',
                      '<style>text{font-family:"Apple SD Gothic Neo","Noto Sans KR",Arial,sans-serif} .mono{font-family:Menlo,Consolas,monospace}</style>',
                      '<rect width="1800" height="1273" fill="white"/>']
        self.rect(0, 0, W, 12, C['ink'], 'none', 0)
        self.text(70, 67, title, 36, bold=True)
        self.text(70, 107, subtitle, 19, C['muted'])
        self.text(1730, 66, f'{page} / 3', 24, C['muted'], anchor='end')
        self.line([(70, 132), (1730, 132)], C['edge'], 2, halo=False)
        self.line([(70, 1224), (1730, 1224)], C['edge'], 2, halo=False)
        self.text(70, 1255, 'SOUND COMPASS  ·  2026-12-04  ·  USB / EXTERNAL LED 5V  ·  Rev. A', 16, C['muted'])
        self.text(1730, 1255, '논리 핀 회로도 · 실제 보드의 핀 배치와 다름', 16, C['muted'], anchor='end')

    def text(self, x, y, text, size=20, color=None, bold=False, anchor='start', mono=False):
        class_attr = ' class="mono"' if mono else ''
        self.parts.append(f'<text x="{x}" y="{y}" font-size="{size}" fill="{color or C["ink"]}" font-weight="{700 if bold else 400}" text-anchor="{anchor}"{class_attr}>{html.escape(str(text))}</text>')

    def rect(self, x, y, w, h, fill='white', stroke=None, r=12, dash=False):
        self.parts.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{r}" fill="{fill}" stroke="{stroke or C["edge"]}" stroke-width="2"'+(' stroke-dasharray="8 6"' if dash else '')+'/>')

    def line(self, points, color=None, width=4, dash=False, halo=True):
        coords = ' '.join(f'{x},{y}' for x, y in points)
        if halo and not dash:
            self.parts.append(f'<polyline points="{coords}" fill="none" stroke="white" stroke-width="{width+6}" stroke-linejoin="round"/>')
        self.parts.append(f'<polyline points="{coords}" fill="none" stroke="{color or C["ink"]}" stroke-width="{width}" stroke-linejoin="round" stroke-linecap="round"'+(' stroke-dasharray="10 8"' if dash else '')+'/>')

    def dot(self, x, y, color=None, radius=6):
        self.parts.append(f'<circle cx="{x}" cy="{y}" r="{radius}" fill="{color or C["ink"]}"/>')

    def arrow(self, x, y, direction, color):
        pts = [(x-10,y-6),(x,y),(x-10,y+6)] if direction=='right' else [(x+10,y-6),(x,y),(x+10,y+6)]
        self.line(pts,color,3,halo=False)

    def gnd(self, x, y):
        self.line([(x,y),(x,y+12)],C['gnd'],3)
        for d, width in ((12,28),(19,18),(26,8)):
            self.line([(x-width/2,y+d),(x+width/2,y+d)],C['gnd'],3,halo=False)

    def tag(self,x,y,label,color):
        self.line([(x,y),(x,y-10)],color,3)
        self.text(x,y-18,label,19,color,bold=True,anchor='middle')

    def resistor_h(self,x1,x2,y,label,color):
        mid=(x1+x2)/2
        self.line([(x1,y),(mid-35,y)],color)
        self.rect(mid-35,y-12,70,24,'white',color,0)
        self.line([(mid+35,y),(x2,y)],color)
        self.text(mid,y-27,label,19,color,bold=True,anchor='middle')

    def resistor_v(self,x,y1,y2,label,color):
        mid=(y1+y2)/2
        self.line([(x,y1),(x,mid-22)],color)
        self.rect(x-11,mid-22,22,44,'white',color,0)
        self.line([(x,mid+22),(x,y2)],C['gnd'])
        self.text(x+22,mid+6,label,18,color,bold=True)

    def cap(self,x,y1,y2,label,color,polar=False,labelx=None):
        mid=(y1+y2)/2
        self.line([(x,y1),(x,mid-5)],color,3)
        self.line([(x-15,mid-5),(x+15,mid-5)],color,3,halo=False)
        self.line([(x-15,mid+5),(x+15,mid+5)],C['gnd'],3,halo=False)
        self.line([(x,mid+5),(x,y2)],C['gnd'],3)
        if polar: self.text(x-32,mid-9,'+',18,color,bold=True)
        self.text(labelx if labelx is not None else x+24,mid+5,label,17,C['muted'])

    def save(self,name):
        p=OUT/name
        p.write_text('\n'.join(self.parts)+ '\n</svg>\n')
        return p


def page1():
    s=SVG('01  마이크 · ESP32 · UNO Q', '현재 GPIO 기준 · 마이크 3개는 SCK/WS를 공유하고, 데이터선은 A·B / C 두 개로 분리',1)
    s.rect(70,170,850,100,C['pale'])
    s.text(95,206,'배선 읽는 법',22,bold=True)
    s.text(95,240,'●가 있는 교차점만 접속합니다. 같은 이름의 전원·GND 라벨은 같은 선입니다.',18)
    s.rect(1100,170,500,100,'#eef8f9')
    s.text(1125,208,'ARDUINO UNO Q',24,bold=True)
    s.text(1125,242,'USB-C 별도 전원 · 오디오 수신 / 방향 계산',19)
    s.line([(1100,220),(1000,220),(1000,290),(240,290),(240,330)],C['wifi'],3,dash=True)
    s.text(500,317,'Wi-Fi / UDP 4210 · 오디오 전송 ↔ 방향 응답',18,C['wifi'])
    s.rect(70,330,340,740,C['pale'],C['edge'])
    s.text(95,375,'ESP32-S3',31,bold=True)
    s.text(95,402,'USB-C 전원 · GPIO 논리 기호',18,C['muted'])
    pins=[('3V3',440,C['v3']),('GND',490,C['gnd']),('GPIO15 · OUT',550,C['sck']),
          ('GPIO16 · IN',600,C['sck']),('GPIO5 · OUT',670,C['ws']),('GPIO6 · IN',725,C['ws']),
          ('GPIO2 · IN',810,C['ab']),('GPIO1 · IN',960,C['c']),('GPIO4 · OUT',1030,C['led'])]
    for name,y,color in pins:
        s.text(385,y+6,name,20,color,anchor='end',bold=True)
        s.dot(410,y,color,5)
    s.line([(410,440),(545,440)],C['v3']);s.tag(545,440,'+3V3',C['v3'])
    s.line([(410,490),(460,490)],C['gnd']);s.gnd(460,490)
    s.resistor_h(410,650,550,'R1 · 33 Ω',C['sck'])
    s.line([(650,550),(910,550)],C['sck'])
    s.line([(410,600),(640,600),(640,550)],C['sck']);s.dot(640,550,C['sck'])
    s.text(440,639,'GPIO16은 R1 뒤 SCK 공통선에 연결',17,C['sck'])
    s.line([(410,670),(850,670)],C['ws'])
    s.line([(410,725),(610,725),(610,670)],C['ws']);s.dot(610,670,C['ws'])
    s.text(440,758,'5 ↔ 6 피드백 점퍼',17,C['ws'])
    s.line([(410,810),(790,810),(790,450)],C['ab'])
    s.dot(660,810,C['ab']);s.resistor_v(660,810,890,'R2 · 100 kΩ',C['ab']);s.gnd(660,890)
    s.line([(410,960),(750,960),(750,990),(1050,990)],C['c'])
    s.dot(750,990,C['c']);s.resistor_v(750,990,1080,'R3 · 100 kΩ',C['c']);s.gnd(750,1080)
    s.line([(410,1030),(535,1030)],C['led']);s.text(445,1010,'LED_DATA_3V3',17,C['led'],bold=True)
    s.text(445,1060,'→ 2쪽 LED 회로',18,C['led'])
    s.line([(910,350),(910,890)],C['sck'])
    s.line([(850,400),(850,940)],C['ws'])
    for i,m in enumerate('ABC'):
        top=300+i*270; sy=top+50; wy=top+100; dy=top+150
        s.rect(1050,top,420,210,'white',C['edge'])
        s.text(1260,top+35,f'MIC {m}  ·  INMP441',25,bold=True,anchor='middle')
        s.line([(910,sy),(1050,sy)],C['sck']);s.dot(910,sy,C['sck'])
        s.line([(850,wy),(1050,wy)],C['ws']);s.dot(850,wy,C['ws'])
        if m in 'AB':
            s.line([(790,dy),(1050,dy)],C['ab']);s.dot(790,dy,C['ab'])
        for pin,y,col in [('SCK',sy,C['sck']),('WS',wy,C['ws']),('SD',dy,C['c'] if m=='C' else C['ab'])]:
            s.dot(1050,y,col,5);s.text(1072,y+7,pin,20,col,bold=True)
        for pin,y,col in [('VDD',sy,C['v3']),('GND',wy,C['gnd']),('L/R',dy,C['v3'] if m=='B' else C['gnd'])]:
            s.dot(1470,y,col,5);s.text(1448,y+7,pin,20,col,bold=True,anchor='end')
        s.line([(1470,sy),(1585,sy)],C['v3']);s.tag(1585,sy,'+3V3',C['v3'])
        s.line([(1470,wy),(1640,wy)],C['gnd']);s.gnd(1640,wy)
        s.cap(1585,sy,wy,f'C{i+1}  0.1 µF',C['v3'],labelx=1610)
        s.dot(1585,sy,C['v3'])
        s.dot(1585,wy,C['gnd'])
        if m=='B':
            s.line([(1470,dy),(1690,dy),(1690,sy),(1585,sy)],C['v3']);s.dot(1585,sy,C['v3'])
        else:
            s.line([(1470,dy),(1520,dy),(1520,wy)],C['gnd']);s.dot(1520,wy,C['gnd'])
        s.text(1260,top+190,'L/R = 3V3 · 오른쪽 슬롯' if m=='B' else 'L/R = GND · 왼쪽 슬롯',19,C['muted'],anchor='middle')
    for y in (550,):s.dot(910,y,C['sck'])
    s.dot(850,670,C['ws'])
    s.dot(660,810,C['ab']);s.dot(750,990,C['c'])
    s.text(920,335,'SCK',18,C['sck'],bold=True)
    s.text(860,385,'WS',18,C['ws'],bold=True)
    s.text(800,435,'SD_AB',18,C['ab'],bold=True)
    s.text(800,976,'SD_C',18,C['c'],bold=True)
    s.rect(70,1130,1660,70,'#fff8e9','#e9d4aa')
    s.text(92,1158,'마이크 VDD는 3.3V입니다. SD_AB · SD_C · SCK는 서로 별개의 선입니다.',21,bold=True)
    s.text(92,1186,'C1–C3는 각 모듈 바로 옆에 배치합니다. 모듈에 0.1 µF가 이미 실장되어 있으면 중복 추가는 선택입니다.',18)
    return s.save('01-microphones.svg')


def page2():
    s=SVG('02  LED 41개 · 전원', 'ESP와 UNO Q는 USB 전원 · LED는 외부 5V 전원 · GND 공통 · U1과 보호 부품은 권장 추가안',2)
    s.rect(70,175,970,130,'#fff8e9','#e9d4aa')
    s.text(95,214,'5V와 3.3V는 분리하고, GND만 공통으로 연결합니다.',24,bold=True)
    s.text(95,249,'외부 LED +5V를 ESP의 3V3 / 5V / USB VBUS에 연결하지 않습니다.',19)
    s.text(95,279,'LED의 화살표 시작쪽 DIN에 입력합니다. 마지막 DOUT는 연결하지 않습니다.',19)
    s.rect(1220,175,470,145,'#fff8ee','#e2bb7b')
    s.text(1245,215,'LED 전용 · 정전압 5V DC',25,bold=True)
    s.text(1245,248,'3 A 이상 권장 · 출력 극성 확인',20)
    s.text(1380,301,'+',24,C['v5'],bold=True,anchor='middle')
    s.text(1620,301,'− / GND',20,C['gnd'],bold=True,anchor='middle')
    s.dot(1380,320,C['v5']);s.dot(1620,320,C['gnd'])
    s.rect(70,490,340,360,C['pale'])
    s.text(95,533,'ESP32-S3',29,bold=True)
    s.text(95,564,'1쪽과 같은 보드 · USB-C 전원',17,C['muted'])
    s.text(385,657,'GPIO4',23,C['led'],bold=True,anchor='end')
    s.text(240,825,'GND',20,C['gnd'],bold=True,anchor='middle')
    s.dot(410,650,C['led'],5);s.dot(240,850,C['gnd'],5)
    s.rect(650,490,380,360,'#fffaf1','#e2bb7b')
    s.text(840,535,'U1 · 74AHCT125',26,bold=True,anchor='middle')
    s.text(840,565,'3.3V → 5V 레벨 변환',20,C['muted'],anchor='middle')
    s.text(840,515,'',18)
    s.text(840,475,'14 · VCC',19,C['v5'],bold=True,anchor='middle')
    s.text(674,657,'2 · 1A',21,C['led'],bold=True)
    s.text(1006,657,'3 · 1Y',21,C['led'],bold=True,anchor='end')
    s.text(674,768,'1 · /OE',20,C['gnd'],bold=True)
    s.text(840,826,'7 · GND',20,C['gnd'],bold=True,anchor='middle')
    for x,y,col in [(650,650,C['led']),(1030,650,C['led']),(650,760,C['gnd']),(840,490,C['v5']),(840,850,C['gnd'])]:s.dot(x,y,col,5)
    s.line([(410,650),(650,650)],C['led'])
    s.text(470,624,'3.3V DATA',18,C['led'],bold=True)
    s.dot(520,650,C['led']);s.resistor_v(520,650,815,'R5',C['led']);s.text(548,763,'10 kΩ',18,C['led']);s.gnd(520,815)
    s.line([(650,760),(600,760),(600,900)],C['gnd'])
    s.text(625,795,'항상 활성',17,C['muted'])
    s.resistor_h(1030,1320,650,'R4 · 330 Ω',C['led'])
    s.text(1100,695,'첫 LED DIN 가까이',18,C['led'])
    s.arrow(1305,650,'right',C['led'])
    s.rect(1320,490,400,360,'#f4f7fb')
    s.text(1520,535,'WS2812B × 41',26,bold=True,anchor='middle')
    for pin,y,col in [('+5V',550,C['v5']),('DIN',650,C['led']),('GND',780,C['gnd'])]:
        s.dot(1320,y,col,5);s.text(1342,y+7,pin,21,col,bold=True)
    s.text(1520,595,'입력 → LED 0 → … → LED 40',18,anchor='middle')
    for j,x in enumerate((1460,1535,1610)):
        s.rect(x-20,670,40,40,'white',C['edge'],4);s.dot(x,690,'#aab9c9',12)
        s.text(x,736,('A · 0','B · 20','C · 40')[j],16,anchor='middle')
    s.text(1520,818,'마지막 DOUT: 미연결',18,C['muted'],anchor='middle')
    s.line([(1380,320),(1380,420),(840,420),(840,490)],C['v5'],5)
    s.line([(1380,420),(1540,420)],C['v5'],5)
    s.line([(1240,420),(1240,550),(1320,550)],C['v5'],5)
    s.dot(1240,420,C['v5']);s.dot(1380,420,C['v5'])
    s.text(870,398,'+5V_LED',21,C['v5'],bold=True)
    s.cap(1090,420,476,'C4 · 0.1 µF',C['v5'],labelx=950);s.gnd(1090,476);s.dot(1090,420,C['v5'])
    s.cap(1540,420,476,'C5 · 1000 µF / 10 V',C['v5'],polar=True,labelx=1320);s.gnd(1540,476)
    s.text(1540,384,'전해 커패시터 +는 5V 쪽',17,C['v5'],anchor='middle')
    s.line([(1620,320),(1760,320),(1760,900),(240,900),(240,850)],C['gnd'],5)
    s.line([(840,850),(840,900)],C['gnd'],4);s.dot(840,900,C['gnd'])
    s.line([(1320,780),(1260,780),(1260,900)],C['gnd'],6);s.dot(1260,900,C['gnd'])
    s.dot(600,900,C['gnd']);s.gnd(1760,900)
    s.dot(520,650,C['led'])
    s.text(875,936,'공통 GND · LED 전류는 전원공급기 (−)로 직접 돌아가도록 굵고 짧게 배선',19,C['gnd'],anchor='middle')
    s.rect(70,980,530,210,C['pale'])
    s.text(95,1018,'USB 전원',24,bold=True)
    s.text(95,1053,'ESP32-S3: USB-C → 보드',20)
    s.text(95,1088,'UNO Q: USB-C → 보드',20)
    s.text(95,1123,'두 보드의 데이터 통신: Wi-Fi',20)
    s.text(95,1161,'이 도면에는 LiPo 배터리를 연결하지 않습니다.',18,C['muted'])
    s.rect(630,980,1090,210,'#fffaf1','#e2bb7b')
    s.text(655,1018,'U1 배선 · 14핀 PDIP / SOIC 상면 기준',24,bold=True)
    s.text(655,1053,'사용 채널: 1번 /OE → GND, 2번 A ← GPIO4, 3번 Y → R4 → DIN',20)
    s.text(655,1088,'전원: 14번 → +5V_LED, 7번 → GND · C4는 두 전원 핀 가까이',20)
    s.text(655,1123,'미사용: 4·10·13번 → +5V_LED / 5·9·12번 → GND / 6·8·11번 → 미연결',19)
    s.text(655,1161,'전원 순서: LED 5V 먼저 → ESP USB. 작업·배선 변경은 모든 전원을 끈 상태에서.',18,C['muted'])
    return s.save('02-led-power.svg')


def table(s,x,y,width,headers,rows,col_widths,rowh=44,fontsize=18):
    s.rect(x,y,width,rowh,C['ink'],C['ink'],0)
    for i,head in enumerate(headers):s.text(x+sum(col_widths[:i])+14,y+29,head,fontsize,'white',True)
    for n,row in enumerate(rows):
        top=y+(n+1)*rowh
        s.rect(x,top,width,rowh,'white' if n%2 else C['pale'],C['edge'],0)
        for i,value in enumerate(row):s.text(x+sum(col_widths[:i])+14,top+29,value,fontsize)


def page3():
    s=SVG('03  연결표 · 부품표 · 조립 기준', '핀 이름으로 납땜 위치를 확인하세요. 모듈마다 핀 배열·방향이 다르므로 그림의 위치를 그대로 복사하지 마세요.',3)
    s.text(70,185,'연결표',26,bold=True)
    rows=[
        ('GPIO15','R1 33Ω → SCK 공통선','마이크 A/B/C SCK'),
        ('GPIO16','R1 뒤 SCK 공통선','슬레이브 클럭 입력'),
        ('GPIO5 + GPIO6','WS 공통선','마이크 A/B/C WS'),
        ('GPIO2','A SD + B SD','R2 100kΩ → GND'),
        ('GPIO1','C SD만 연결','R3 100kΩ → GND'),
        ('3V3','A/B/C VDD + B L/R','마이크에 5V 연결 금지'),
        ('GND','A/B/C GND + A/C L/R','LED 전원 (−)와도 공통'),
        ('GPIO4','U1 2번 → 3번 → R4','WS2812B의 DIN으로'),
        ('외부 +5V','LED +5V + U1 VCC','ESP의 전원 (+)와 분리'),
        ('UNO Q','USB-C 전원 / Wi-Fi','ESP와 GPIO 배선 없음'),
    ]
    table(s,70,210,1000,['출발 / 기준','연결','확인 사항'],rows,[200,400,400])
    s.text(1120,185,'부품표 · 실장 여부 확인',26,bold=True)
    for i,(ref,value,qty,note) in enumerate(BOM):
        y=215+i*57
        s.text(1120,y,f'{ref}   {value}   ×{qty}',20,bold=True)
        s.text(1120,y+25,note,17,C['muted'])
    s.rect(70,755,1660,205,'#fff8e9','#e9d4aa')
    s.text(95,794,'재배선 시 먼저 확인할 내용',25,bold=True)
    for i,txt in enumerate([
        '1. 전원은 모두 끈 상태에서 작업합니다. 손상·합선이 의심되는 A/B 모듈은 확인 후 다시 연결합니다.',
        '2. SCK, WS, SD_AB, SD_C는 서로 연결하면 안 됩니다. A/B는 L/R이 서로 달라야 SD 한 선을 공유할 수 있습니다.',
        '3. 33Ω은 SCK 직렬, 330Ω은 LED DIN 직렬입니다. 100kΩ은 데이터선과 GND 사이의 풀다운입니다.',
        '4. 41개 전체 흰색은 보수적으로 41×60mA ≈ 2.46A로 계산했습니다. 공급기는 5V / 3A 이상을 권장합니다.',
    ]):s.text(95,832+i*33,txt,19)
    s.text(70,1005,'설계 근거',24,bold=True)
    for i,(title,url) in enumerate(SOURCES):
        y=1040+i*31
        s.parts.append(f'<a href="{html.escape(url,quote=True)}" target="_blank">')
        s.text(70,y,f'[{i+1}] {title}',19,'#166fa9')
        s.parts.append('</a>')
    s.text(970,1040,'GPIO: mic3_stream/config.h와 대조 완료',19)
    s.text(970,1072,'U1·보호 부품은 재배선용 권장안이며 현재 실장 여부는 미확인',18,C['muted'])
    s.text(970,1104,'이 도면은 배터리 회로·PCB 제작용 실물 풋프린트를 포함하지 않음',18,C['muted'])
    s.text(70,1184,'연결표와 netlist.json의 핀·네트워크를 기준으로 확인하세요. 마이크 3.3V와 LED 5V를 같은 전원선으로 묶지 않습니다.',18,C['muted'])
    return s.save('03-connections-parts.svg'), rows


def main():
    pins=validate()
    sheets=[page1(),page2()]
    p3, rows=page3();sheets.append(p3)
    doc={'title':'Sound Compass USB + LED 5V wiring Rev A','date':'2026-12-04','status':'proposed rewiring design; hardware implementation not verified',
         'firmware_pins':pins,'nets':NETS,'no_connect':NC,'parts':BOM,'sources':SOURCES}
    (OUT/'netlist.json').write_text(json.dumps(doc,ensure_ascii=False,indent=2)+'\n')
    with (OUT/'connections.csv').open('w',newline='',encoding='utf-8-sig') as f:
        writer=csv.writer(f,lineterminator='\n');writer.writerow(['출발 / 기준','연결','확인 사항']);writer.writerows(rows)
    with (OUT/'bom.csv').open('w',newline='',encoding='utf-8-sig') as f:
        writer=csv.writer(f,lineterminator='\n');writer.writerow(['부품','값','수량','배치']);writer.writerows(BOM)
    body='\n'.join(f'<section class="sheet" id="sheet{i}">{p.read_text()}</section>' for i,p in enumerate(sheets,1))
    (OUT/'schematic.html').write_text('''<!doctype html><html lang="ko"><meta charset="utf-8"><title>소리나침반 재배선 회로도</title>
<style>body{margin:0;background:#e7edf3}.sheet{width:1800px;height:1273px;margin:0 0 24px;background:white}.sheet svg{display:block;width:100%;height:100%}
@page{size:A3 landscape;margin:0}@media print{body{background:white}.sheet{width:420mm;height:297mm;margin:0;break-after:page}.sheet:last-child{break-after:auto}}</style>'''+body+'</html>')
    print('Generated 3 SVG sheets, printable HTML, netlist, BOM, and connection table.')
    print('Validated current GPIO mapping, unique pin membership, separated SD/clock nets, voltage rails, and all 14 U1 pins.')


if __name__=='__main__':main()
