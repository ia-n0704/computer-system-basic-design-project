#!/usr/bin/env python3
"""시리얼의 방향 데이터를 CSV로 저장하고 방향 일치율(%)을 계산한다.

  pip install pyserial
  python3 tools/log_csv.py /dev/cu.usbmodem2101 left.csv --expected left --seconds 30
"""
import argparse
import csv
import time

FIELDS = ["ms", "angle", "dbA", "dbB", "dbC", "lag", "conf"]


def parse(line):
    """'D,...' 줄을 dict 로. 방향 줄이 아니면 None."""
    p = line.strip().split(",")
    if len(p) != len(FIELDS) + 1 or p[0] != "D":
        return None
    try:
        return dict(zip(FIELDS, (float(x) for x in p[1:])))
    except ValueError:
        return None


def direction(angle):
    if abs(angle) > 120:
        return "back"
    if angle < -30:
        return "left"
    if angle > 30:
        return "right"
    return "front"


def accuracy(rows, expected):
    """(맞은 수, 전체 수, 비율%). 데이터가 없으면 비율은 None."""
    hit = sum(direction(r["angle"]) == expected for r in rows)
    return hit, len(rows), (100.0 * hit / len(rows) if rows else None)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("out")
    ap.add_argument("--expected", choices=["left", "front", "right", "back"], help="실제 소리 방향")
    ap.add_argument("--seconds", type=float, default=30)
    a = ap.parse_args()
    import serial

    rows = []
    with serial.Serial(a.port, 115200, timeout=0.5) as s, open(a.out, "w", newline="") as f:
        w = csv.DictWriter(f, FIELDS + ["direction", "expected"])
        w.writeheader()
        end = time.time() + a.seconds
        while time.time() < end:
            line = s.readline().decode("utf-8", "replace")
            if line.startswith("#"):
                print(line.strip())
            r = parse(line)
            if r:
                rows.append(r)
                w.writerow({**r, "direction": direction(r["angle"]), "expected": a.expected or ""})
    print(f"{len(rows)}건 저장: {a.out}")
    if a.expected:
        hit, n, rate = accuracy(rows, a.expected)
        print("감지 없음" if rate is None else f"방향 일치율: {hit}/{n} = {rate:.1f}%")


if __name__ == "__main__":
    main()
