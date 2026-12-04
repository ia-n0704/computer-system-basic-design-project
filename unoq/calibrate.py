#!/usr/bin/env python3
"""calibrate.py - 착용 상태 방향 보정: 12방향 박수로 calib.json을 만든다.

    cd /home/arduino/sound-compass/unoq
    /home/arduino/venv/bin/python3 calibrate.py

서버가 UDP 4210을 쓰고 있으면 먼저 이 프로젝트의 서버만 끈다(unoq/README.md "서버 끄기").

doa_server.py의 수신·계산 코드(Receiver, DoaEngine)를 그대로 쓴다. 실행 중에는 이 스크립트가
서버 대신 UDP 4210을 받고, ESP32에 결과(보정 전 각도)를 계속 돌려보내 LED가 동작한다.

각도: 착용자는 Mic B가 정면(12시)이 되게 쓴다. 시계 방향은 위에서 본 착용자 기준(3시 = 오른쪽).
마이크 좌표계는 A(0) -> B(115.7) -> C(231.4)로 커진다.
    A가 왼쪽:   정면 B에서 오른쪽(시계 방향)으로 돌면 C 쪽 -> 각도가 커진다 -> B + 시계각
    A가 오른쪽: 정면 B에서 오른쪽(시계 방향)으로 돌면 A 쪽 -> 각도가 작아진다 -> B - 시계각
"""
import argparse
import csv
import errno
import json
import math
import os
import shutil
import socket
import sys
import termios
import threading
import time

import doa_server as ds

CLOCKS = (12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11)
COLLECT_S = 6.0            # seconds of detections per direction
CLAPS = 5
DIST_CM = 50
MIN_DET = 3                # fewer detections than this -> ask retry / skip
MIN_POINTS = 3             # fewer measured directions than this -> calib.json is left alone


def circ_diff(a, b):
    """a - b on the circle, -180..180."""
    return (a - b + 180.0) % 360.0 - 180.0


def circ_median(angles):
    """Circular median: the sample with the smallest summed circular distance to all the others.
    Ties (e.g. the two middle samples of an even count) -> their circular mean."""
    cost = [sum(abs(circ_diff(a, b)) for b in angles) for a in angles]
    lo = min(cost)
    best = [math.radians(a) for a, c in zip(angles, cost) if c <= lo + 1e-9]
    m = math.degrees(math.atan2(sum(map(math.sin, best)), sum(map(math.cos, best))))
    return round(m % 360.0, 1) % 360.0


def true_angle(clock, b_deg, a_side):
    """Clock direction -> angle in the mic frame. a_side: 'L' or 'R' (Mic A, seen by the wearer)."""
    sign = 1 if a_side == "L" else -1
    return (b_deg + sign * (clock % 12) * 30.0) % 360.0


def order_problems(rows):
    """Neighbouring directions whose measured angles are equal or swapped (the map folds there)."""
    pts = sorted(rows, key=lambda r: r["true"])
    bad = []
    if len(pts) < 2:
        return bad
    for p, q in zip(pts, pts[1:] + pts[:1]):
        if circ_diff(q["meas"], p["meas"]) <= 0 and (q["true"] - p["true"]) % 360.0 < 180.0:
            bad.append((p["clock"], q["clock"]))
    return bad


class Collector(threading.Thread):
    """Keeps receiving (and answering the ESP32) in the background while the user is prompted."""

    def __init__(self, sock):
        super().__init__(daemon=True)
        self.sock = sock
        self.eng = ds.DoaEngine()
        self.rcv = ds.Receiver(sock, self.eng)          # no calibration: results are raw angles
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.on = False
        self.det = []
        self.packets = 0
        self.error = None

    def run(self):
        try:
            while not self.stop.is_set():
                try:
                    data, addr = self.sock.recvfrom(2048)
                except socket.timeout:
                    continue
                res = self.rcv.handle(data, addr)
                with self.lock:
                    self.packets = self.packets + 1
                    if self.on and res is not None and res["detect"]:
                        self.det.append((res["raw"], res["conf"]))
                if len(self.rcv.st["proc"]) > 1000:     # nothing prints the stats here
                    self.rcv.reset_stats()
        except Exception as e:                          # shown by collect(), not lost in the thread
            self.error = e

    def collect(self, seconds):
        """-> (detections [(raw, conf)], packets received) during the next `seconds`."""
        with self.lock:
            self.det, self.on, n0 = [], True, self.packets
        time.sleep(seconds)
        with self.lock:
            self.on = False
            det, n = list(self.det), self.packets - n0
        if self.error is not None:
            raise RuntimeError(f"수신 스레드 오류: {self.error!r}")
        return det, n


def drop_typed():
    """Forget keys pressed while collecting, so a stray Enter does not start the next direction."""
    if sys.stdin.isatty():
        termios.tcflush(sys.stdin, termios.TCIFLUSH)


def ask(prompt, choices):
    while True:
        a = input(prompt).strip().lower()
        if a in choices:
            return a
        print(f"  {' / '.join(choices)} 중 하나를 입력하세요.")


def measure(col, clock, k, b_deg, a_side, seconds):
    """One direction. Returns a row dict, or None if skipped."""
    while True:
        input(f"\n[{k}/{len(CLOCKS)}] {clock}시 방향 {DIST_CM}cm에서 박수 {CLAPS}번 → Enter ")
        print(f"  지금 박수! ({seconds:g}초 동안 수집)", flush=True)
        det, pkts = col.collect(seconds)
        drop_typed()
        raws = [d[0] for d in det]
        print(f"  감지 {len(det)}개" + (f": {raws}" if raws else ""), flush=True)
        if pkts == 0:
            print("  !! ESP32 패킷이 오지 않습니다. 전원·Wi-Fi·ESP32 시리얼 [stat]을 확인하세요.")
        if len(det) >= MIN_DET:
            break
        if ask(f"  감지가 {MIN_DET}개 미만입니다. 다시(r) / 건너뛰기(s): ", ("r", "s")) == "s":
            return None
    meas, true = circ_median(raws), true_angle(clock, b_deg, a_side)
    print(f"  측정 {meas:.1f}°  실제 {true:.1f}°  오차 {circ_diff(meas, true):+.1f}°")
    return {"clock": clock, "true": round(true, 1), "meas": meas,
            "err": round(circ_diff(meas, true), 1), "n": len(det), "raws": raws,
            "conf": sum(d[1] for d in det) / len(det)}


def print_table(rows, skipped):
    print("\n시계   실제(°)  측정(°)  오차(°)  감지 수")
    for r in rows:
        print(f"{r['clock']:>2}시   {r['true']:7.1f}  {r['meas']:7.1f}  {r['err']:+7.1f}  {r['n']:6d}")
    if skipped:
        print("측정 안 함: " + ", ".join(f"{c}시" for c in skipped))


def free_path(stem, ext):
    """stem + ext, or stem_2 + ext, ... so an earlier file of the same minute is never overwritten."""
    path, i = stem + ext, 2
    while os.path.exists(path):
        path, i = f"{stem}_{i}{ext}", i + 1
    return path


def save_csv(out_dir, stamp, rows, a_side):
    path = free_path(os.path.join(out_dir, f"calib_{stamp}"), ".csv")
    with open(path, "w", newline="", encoding="utf-8-sig") as f:      # BOM like records/*.csv (Excel)
        w = csv.writer(f)
        w.writerow(["시각(UNO Q)", "Mic A 위치", "시계", "실제 각도", "측정 각도", "오차", "감지 수",
                    "평균 신뢰도", "감지 각도(보정 전)"])
        for r in rows:
            w.writerow([stamp, "왼쪽" if a_side == "L" else "오른쪽", f"{r['clock']}시", r["true"],
                        r["meas"], r["err"], r["n"], f"{r['conf']:.3f}", " ".join(map(str, r["raws"]))])
    return path


def save_calib(path, stamp, rows, a_side):
    """Back up the old file, then replace it atomically. Returns the backup path or None."""
    # Use the same validation as the server before touching a previously working file.
    ds.Calibration([[r["meas"], r["true"]] for r in rows])
    backup = None
    if os.path.exists(path):
        backup = free_path(os.path.join(os.path.dirname(path), f"calib_{stamp}"), ".json")
        shutil.copy2(path, backup)
    data = {"note": f"calibrate.py {stamp} (UNO Q clock), worn, Mic B = front, Mic A = "
                    f"{'left' if a_side == 'L' else 'right'}; pairs are [measured_deg, true_deg]",
            "pairs": [[r["meas"], r["true"]] for r in rows]}
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
        f.write("\n")
    os.replace(tmp, path)
    return backup


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=ds.UDP_PORT)
    ap.add_argument("--seconds", type=float, default=COLLECT_S, help="방향당 수집 시간 (기본 6초)")
    ap.add_argument("--calib", default=ds.CALIB_FILE, help="저장할 보정표 (기본: 이 폴더의 calib.json)")
    args = ap.parse_args()
    if not math.isfinite(args.seconds) or args.seconds <= 0:
        ap.error('--seconds must be a positive finite number')
    calib_path = os.path.abspath(args.calib)

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        # no SO_REUSEADDR: with it, Linux would let this and a running doa_server.py share the
        # port and only one of them would get the packets
        sock.bind(("0.0.0.0", args.port))
    except OSError as e:
        if e.errno != errno.EADDRINUSE:
            raise
        print(f"UDP {args.port}이 사용 중입니다. 이 프로젝트의 doa_server.py를 먼저 끄세요 (unoq/README.md의 '서버 끄기').")
        return 1
    sock.settimeout(0.5)
    col = Collector(sock)
    b_deg = float(col.eng.mic_deg[1])
    col.start()

    rows, aborted, a_side = [], False, None
    try:
        print(f"[calib] UDP {args.port} 수신 중. Mic B({b_deg:.1f}°)가 모자 정면(12시)입니다.")
        print("[calib] 시계 방향은 위에서 본 착용자 기준입니다 (3시 = 착용자의 오른쪽).")
        a_side = ask("착용자 기준 Mic A는 왼쪽(L)/오른쪽(R)? ", ("l", "r")).upper()
        if col.packets == 0:
            print("!! 아직 ESP32 패킷이 없습니다. ESP32 전원·Wi-Fi와 시리얼 [stat]의 tx 수치를 확인하세요.")
        for k, clock in enumerate(CLOCKS, 1):
            row = measure(col, clock, k, b_deg, a_side, args.seconds)
            if row is not None:
                rows.append(row)
    except (KeyboardInterrupt, EOFError):
        aborted = True
        print("\n[calib] 중단했습니다.")
    finally:
        col.stop.set()
        col.join(timeout=2)
        sock.close()

    if not rows:
        print("[calib] 측정한 방향이 없어 저장하지 않았습니다.")
        return 1
    done = {r["clock"] for r in rows}
    print_table(rows, [c for c in CLOCKS if c not in done])
    stamp = time.strftime("%Y%m%d_%H%M")
    print(f"\n[calib] CSV 저장: {save_csv(os.path.dirname(calib_path), stamp, rows, a_side)}")

    bad = order_problems(rows)
    if bad:
        print("!! 이웃한 방향의 측정각이 같거나 순서가 뒤집혔습니다: "
              + ", ".join(f"{p}시-{q}시" for p, q in bad))
        print("   이 구간은 보정이 꼬일 수 있습니다. 박수를 다시 재는 것을 권장합니다.")
    if aborted or len(rows) < MIN_POINTS:
        why = "중간에 중단해서" if aborted else f"측정한 방향이 {MIN_POINTS}개 미만이라"
        print(f"[calib] {why} calib.json은 바꾸지 않았습니다.")
        return 1
    try:
        backup = save_calib(calib_path, stamp, rows, a_side)
    except ValueError as e:
        print(f"[calib] 보정표 검증 실패: {e}; 기존 calib.json은 유지했습니다. CSV를 보고 다시 측정하세요.")
        return 1
    if backup:
        print(f"[calib] 기존 보정표 백업: {backup}")
    print(f"[calib] 보정표 저장: {calib_path} ({len(rows)}방향)")
    print("[calib] doa_server.py를 다시 시작하면 적용됩니다.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
