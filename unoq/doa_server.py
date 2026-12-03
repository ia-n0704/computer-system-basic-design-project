#!/usr/bin/env python3
"""doa_server.py - sound direction server for the UNO Q (Linux side).

Receives the 3-mic audio stream from the ESP32-S3 (mic3_stream) over UDP, estimates the
direction with the same algorithm as mic3_doa's doaFrame() (GCC-PHAT on 3 pairs + 360 deg
SRP scan) and sends the angle back to the address the audio came from.

    ~/venv/bin/python3 doa_server.py            # listen on UDP 4210
    ~/venv/bin/python3 doa_server.py --log      # also write detections to doa_log_<time>.csv

Only numpy is needed. The ESP32 already applies the 150 Hz high-pass filter.

Packets (little-endian):
    audio  "SC" | version u8 | flags u8 | seq u32 | int16 x 3 x 128 (A,B,C interleaved) = 776 B
    result "SR" | seq u32 | angle i16 (-1 = none) | conf u8 (x100)                       =   9 B
"""
import argparse
import csv
import json
import math
import os
import socket
import struct
import sys
import time

import numpy as np

# ============================== settings ==============================
UDP_PORT = 4210
FS = 16000                 # Hz
NFFT = 512                 # analysis window (32 ms)
HOP = 256                  # window step = 2 packets (16 ms)
PKT_FRAMES = 128           # frames per audio packet
STREAM_GAIN = 1.0          # must match mic3_stream; keep headroom for clap/voice peaks

SOUND_C = 343.0            # m/s
D_AB_CM = 18.0             # measured hole-center chords (mics glued on the cap, 2026-12-02)
D_BC_CM = 18.0
D_CA_CM = 20.5

F_LO = 200.0               # Hz, GCC-PHAT band
F_HI = 4000.0
LAG_STEP = 0.25            # samples
LAG_MARGIN = 2.0           # samples added to the longest chord delay (sound bends around the cap)
NANG = 360                 # 1 deg SRP grid
TRIG_DB = 10.0             # frame energy above noise floor to run DOA
REPORT_MS = 32             # direction result period: two 16ms hops
HEARTBEAT_MS = 100         # wall-clock liveness even when no full audio window is available
CONF_MIN = 0.25            # drop estimates below this confidence (mic3_doa still uses 0.20)
# 0.20 -> 0.25 from records/raw_logs/doa_log_20261203_024958.csv: removes 74 of the 81 false
# detections in a row around 137 deg (+-5) and keeps the clap detections: A 8/9, B 4/5, C 7/9
# (counted in ~100 ms report rows, not in single claps).
STATS_S = 5.0              # console stats period

HERE = os.path.dirname(os.path.abspath(__file__))
CALIB_FILE = os.path.join(HERE, "calib.json")

PKT_VERSION = 1
FLAG_RESYNC = 0x01         # ESP32 restarted I2S before this packet: stream discontinuity
FLAG_SAT = 0x02            # int16 saturation in this packet
FLAG_CLIP = 0x04           # raw sample near full scale in this packet
FLAG_BAD_AUDIO = 0x08      # constant/missing raw channel; never estimate a direction
KNOWN_FLAGS = FLAG_RESYNC | FLAG_SAT | FLAG_CLIP | FLAG_BAD_AUDIO
STREAM_TIMEOUT_S = 1.0
HDR = struct.Struct("<2sBBI")
RES = struct.Struct("<2sIhB")
PKT_BYTES = HDR.size + PKT_FRAMES * 3 * 2          # 776
PAIRS = ((0, 1), (0, 2), (1, 2))                    # AB, AC, BC
# ======================================================================


def geometry():
    """Mic positions from the 3 measured chords, same as mic3_doa geomInit().

    A at (0,0), B on +x, C on the side that makes A->B->C counter-clockwise, centroid moved to
    the origin, rotated so Mic A is at 0 deg (angles increase toward B).
    Returns (xy[3,2] in cm, angle_deg[3], radius_cm[3], pair_max_lag[3] in samples).
    """
    x = np.array([0.0, D_AB_CM, (D_AB_CM ** 2 + D_CA_CM ** 2 - D_BC_CM ** 2) / (2 * D_AB_CM)])
    y = np.array([0.0, 0.0, 0.0])
    y[2] = math.sqrt(D_CA_CM ** 2 - x[2] ** 2)
    x -= x.mean()
    y -= y.mean()
    rot = math.atan2(y[0], x[0])
    ang = np.arctan2(y, x) - rot
    rad = np.hypot(x, y)
    xy = np.stack([rad * np.cos(ang), rad * np.sin(ang)], axis=1)
    deg = np.degrees(ang) % 360.0
    deg[0] = 0.0
    maxlag = np.array([np.linalg.norm(xy[i] - xy[j]) * 0.01 * FS / SOUND_C for i, j in PAIRS])
    return xy, deg, rad, maxlag


def pair_tau(xy, deg):
    """t_i - t_j in samples for a far-field source at deg (nearer mic first -> negative)."""
    th = np.radians(np.asarray(deg, dtype=float))
    u = np.stack([np.cos(th), np.sin(th)], axis=-1)
    return np.stack([-((xy[i] - xy[j]) @ u.T) * 0.01 * FS / SOUND_C for i, j in PAIRS], axis=-1)


def lag_range(maxlag):
    """Longest delay + LAG_MARGIN, rounded up to a LAG_STEP multiple (lag 0 stays on the grid)."""
    raw = float(maxlag.max()) + LAG_MARGIN
    nstep = int(math.ceil(raw / LAG_STEP - 1e-9))
    return nstep * LAG_STEP, 2 * nstep + 1


class Calibration:
    """Measured angle -> true angle, linear interpolation on the circle (0/360 wrap)."""

    def __init__(self, pairs):
        pts = [(float(m), float(a)) for m, a in pairs]
        if not all(math.isfinite(m) and math.isfinite(a) for m, a in pts):
            raise ValueError("calibration angles must be finite")
        pts = sorted(((m % 360.0, a % 360.0) for m, a in pts), key=lambda p: p[0])
        if not pts:
            raise ValueError("calibration needs at least one pair")
        self.meas = [p[0] for p in pts]
        self.act = [p[1] for p in pts]
        if len(set(self.meas)) != len(self.meas):
            raise ValueError("duplicate measured calibration angle")
        if len(pts) > 1:
            spans = [(self.act[(i + 1) % len(pts)] - self.act[i]) % 360 for i in range(len(pts))]
            if any(s == 0 for s in spans) or not math.isclose(sum(spans), 360.0, abs_tol=1e-6):
                raise ValueError("calibration must preserve one complete turn in angle order")

    @classmethod
    def load(cls, path):
        if not os.path.exists(path):
            return None
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
        pairs = data["pairs"] if isinstance(data, dict) else data
        return cls(pairs)

    def __call__(self, deg):
        m, a = self.meas, self.act
        n = len(m)
        if n == 1:                                     # one point: constant offset
            return (deg + (a[0] - m[0])) % 360.0
        deg %= 360.0
        # segment i -> i+1 (circular) that contains deg
        i = n - 1
        for k in range(n):
            if m[k] <= deg:
                i = k
        j = (i + 1) % n
        span = (m[j] - m[i]) % 360.0
        if span == 0.0:
            return a[i]
        t = ((deg - m[i]) % 360.0) / span
        da = (a[j] - a[i]) % 360.0  # preserve orientation, including sparse arcs > 180 degrees
        return (a[i] + t * da) % 360.0


class DoaEngine:
    """Sliding window, noise floor trigger, GCC-PHAT, SRP, 32ms direction reports."""

    def __init__(self):
        self.xy, self.mic_deg, self.mic_rad, self.pair_max = geometry()
        self.lag_max, self.nlag = lag_range(self.pair_max)
        self.k0 = max(1, int(F_LO * NFFT / FS))
        self.k1 = min(NFFT // 2 - 1, int(F_HI * NFFT / FS))
        k = np.arange(self.k0, self.k1 + 1)
        self.nb = float(len(k))
        self.hann = 0.5 - 0.5 * np.cos(2 * np.pi * np.arange(NFFT) / NFFT)
        self.lags = -self.lag_max + np.arange(self.nlag) * LAG_STEP
        # R(tau) = sum_k Re(G_k exp(j 2 pi k tau / NFFT)) / nb, as a (NLAG x nb) matrix
        self.steer = np.exp(1j * 2 * np.pi * np.outer(self.lags, k) / NFFT)
        # SRP: linear interpolation of corr at tauTab[d][p] (same clamping as mic3_doa)
        self.tau_tab = pair_tau(self.xy, np.arange(NANG))           # (360, 3)
        f = (self.tau_tab + self.lag_max) / LAG_STEP
        li = np.floor(f).astype(int)
        fr = f - li
        fr[li < 0] = 0.0
        li[li < 0] = 0
        top = li >= self.nlag - 1
        li[top] = self.nlag - 2
        fr[top] = 1.0
        self.srp_l, self.srp_fr = li, fr
        self.win = np.zeros((3, NFFT))
        self.noise_floor = -1.0
        self.srp_acc = np.zeros(NANG)
        self.corr_acc = np.zeros((3, self.nlag))
        self.acc_n = 0
        self.t_ms = 0.0                  # audio time
        self.last_report = -1e9
        self.last_sent = -1e9
        self.filled = 0

    def reset_window(self, reset_noise=False):
        """Discard all estimates spanning a stream discontinuity, then refill a full window."""
        self.win[:] = 0.0
        self.srp_acc[:] = 0.0
        self.corr_acc[:] = 0.0
        self.acc_n = 0
        self.filled = 0
        if reset_noise:
            self.noise_floor = -1.0

    def doa_frame(self):
        x = self.win - self.win.mean(axis=1, keepdims=True)
        X = np.fft.rfft(x * self.hann, axis=1)[:, self.k0:self.k1 + 1]
        corr = np.empty((3, self.nlag))
        for p, (i, j) in enumerate(PAIRS):
            g = X[i] * np.conj(X[j])                    # PHAT-weighted cross spectrum
            g /= np.abs(g) + 1e-20
            corr[p] = (self.steer * g).sum(axis=1).real / self.nb   # elementwise: no BLAS needed
        self.corr_acc += corr
        p_idx = np.arange(3)
        s = corr[p_idx, self.srp_l] * (1 - self.srp_fr) + corr[p_idx, self.srp_l + 1] * self.srp_fr
        self.srp_acc += s.sum(axis=1) / 3.0
        self.acc_n += 1

    def push_hop(self, hop):
        """hop: (n, 3) float, full scale 1.0. Returns a result dict every REPORT_MS, else None."""
        hop = np.asarray(hop, dtype=np.float64)
        if hop.shape != (HOP, 3) or not np.isfinite(hop).all():
            raise ValueError(f"hop must contain {HOP} finite three-channel frames")
        n = hop.shape[0]
        self.win = np.roll(self.win, -n, axis=1)
        self.win[:, -n:] = hop.T
        e = float(np.sum(hop * hop)) / (3 * n)
        self.t_ms += 1000.0 * n / FS
        self.filled = min(NFFT, self.filled + n)

        # adaptive noise floor: fast down, slow up
        if self.noise_floor < 0:
            self.noise_floor = e
        elif e < self.noise_floor:
            self.noise_floor = 0.9 * self.noise_floor + 0.1 * e
        else:
            self.noise_floor *= 1.005
        self.noise_floor = max(self.noise_floor, 1e-9)

        snr = 10 * math.log10((e + 1e-20) / (self.noise_floor + 1e-20))
        if self.filled == NFFT and snr > TRIG_DB:
            self.doa_frame()

        if self.acc_n > 0 and self.t_ms - self.last_report >= REPORT_MS:
            self.last_report = self.last_sent = self.t_ms
            best = int(np.argmax(self.srp_acc))
            conf = (self.srp_acc[best] - self.srp_acc.mean()) / self.acc_n
            lags = self.lags[np.argmax(self.corr_acc, axis=1)]
            self.srp_acc[:] = 0.0
            self.corr_acc[:] = 0.0
            self.acc_n = 0
            ok = conf >= CONF_MIN
            return {"angle": best if ok else -1, "raw": best, "conf": float(conf), "lags": lags,
                    "detect": ok}
        if self.t_ms - self.last_sent >= REPORT_MS:      # heartbeat so the ESP32 sees the link
            self.last_sent = self.t_ms
            return {"angle": -1, "raw": -1, "conf": 0.0, "lags": None, "detect": False}
        return None


def parse_packet(data):
    """-> (seq, flags, samples (128, 3) float full scale 1.0) or None if not an audio packet."""
    if len(data) != PKT_BYTES:
        return None
    magic, ver, flags, seq = HDR.unpack_from(data)
    if magic != b"SC" or ver != PKT_VERSION or flags & ~KNOWN_FLAGS:
        return None
    s16 = np.frombuffer(data, dtype="<i2", offset=HDR.size).reshape(PKT_FRAMES, 3)
    return seq, flags, s16.astype(np.float64) / (32768.0 * STREAM_GAIN)


def make_packet(seq, flags, samples):
    """Encode like mic3_stream (used by test_doa.py). samples: (128, 3) float full scale 1.0."""
    scaled = samples * 32768.0 * STREAM_GAIN
    if np.any(scaled > 32767) or np.any(scaled < -32768):
        flags |= FLAG_SAT
    v = np.clip(np.rint(scaled), -32768, 32767).astype("<i2")
    return HDR.pack(b"SC", PKT_VERSION, flags, seq & 0xFFFFFFFF) + v.tobytes()


def make_result(seq, angle, conf):
    if angle not in range(-2, 360) or not math.isfinite(conf):
        raise ValueError("invalid result angle/confidence")
    return RES.pack(b"SR", seq & 0xFFFFFFFF, int(angle), max(0, min(100, int(round(conf * 100)))))


def db(ms):
    return 10 * math.log10(ms + 1e-20)


class Receiver:
    """Audio packets in, result packets out. Shared by doa_server.py and calibrate.py."""

    def __init__(self, sock, eng, calib=None):
        self.sock, self.eng, self.calib = sock, eng, calib
        self.expect = None       # next expected seq
        self.pend = []           # packets waiting to fill one hop
        self.peer = None
        self.last_input = None
        self.last_invalid = -math.inf
        self.last_reply = -math.inf
        self.last_resync = None
        self.reset_stats()

    def reset_stats(self):
        self.st = dict(rx=0, lost=0, gaps=0, resync=0, bad=0, sat=0, clip=0, dead=0, invalid=0, stale=0, hops=0, det=0, send_err=0, heartbeat=0,
                       sq=np.zeros(3), n=0, proc=[])

    def send_result(self, seq, res, now):
        ang = res["angle"]
        if ang >= 0 and self.calib is not None:
            ang = int(round(self.calib(ang))) % 360
        res["sent"] = ang
        try:
            self.sock.sendto(make_result(seq, ang, res["conf"]), self.peer)
            self.last_reply = now
        except OSError:
            self.st["send_err"] += 1
        if res["detect"]:
            self.st["det"] += 1
        return res

    def heartbeat(self, seq, now):
        # Packet loss can prevent push_hop() from being called for seconds. Liveness
        # must use elapsed wall time, independently of the engine's audio clock.
        if now - self.last_reply < HEARTBEAT_MS / 1000:
            return None
        self.st["heartbeat"] += 1
        angle = -1 if self.eng.filled == NFFT else -2
        return self.send_result(seq, {"angle": angle, "raw": -1, "conf": 0.0,
                                     "lags": None, "detect": False}, now)

    def invalid_result(self, seq, now):
        """-2 clears a stale LED immediately; -1 is an ordinary quiet heartbeat."""
        self.eng.reset_window()
        self.pend = []
        if now - self.last_invalid < HEARTBEAT_MS / 1000:
            return None
        self.last_invalid = now
        return self.send_result(seq, {"angle": -2, "raw": -1, "conf": 0.0,
                                     "lags": None, "detect": False}, now)

    def handle(self, data, addr):
        """One UDP datagram. Returns the result dict (+ "sent" = angle sent to the ESP32) or None."""
        st = self.st
        pkt = parse_packet(data)
        if pkt is None:
            st["bad"] += 1
            return None
        seq, flags, x = pkt
        now = time.monotonic()
        expired = self.last_input is not None and now - self.last_input > STREAM_TIMEOUT_S
        if self.peer is not None and addr != self.peer and not expired:
            st["bad"] += 1  # do not combine audio from two ESP32 senders
            return None
        if expired or (self.peer is not None and addr != self.peer):
            self.expect = None
            self.pend = []
            self.eng.reset_window(reset_noise=True)
            self.last_resync = None
        self.peer = addr
        st["rx"] += 1
        gap = False
        explicit_resync = bool(flags & FLAG_RESYNC)
        if explicit_resync and self.last_resync == seq and self.expect == ((seq + 1) & 0xFFFFFFFF):
            st["stale"] += 1
            return None
        if self.expect is not None and not explicit_resync:
            d = (seq - self.expect) & 0xFFFFFFFF
            if d >= 0x80000000:                 # older than expected
                st["stale"] += 1
                return None                    # restart must use RESYNC or a timed-out session
            elif d > 0:
                st["lost"] += d
                gap = True
        if explicit_resync:
            st["resync"] += 1
            self.last_resync = seq
            gap = True
        if gap:
            st["gaps"] += 1
            self.eng.reset_window()
            self.pend = []
        self.last_input = now
        if flags & FLAG_SAT:
            st["sat"] += 1
        if flags & FLAG_CLIP:
            st["clip"] += 1
        if flags & FLAG_BAD_AUDIO:
            st["dead"] += 1
        self.expect = (seq + 1) & 0xFFFFFFFF
        st["sq"] += np.sum(x * x, axis=0)
        st["n"] += x.shape[0]
        if flags & (FLAG_SAT | FLAG_CLIP | FLAG_BAD_AUDIO) or np.any(np.ptp(x, axis=0) == 0):
            st["invalid"] += 1
            return self.invalid_result(seq, now)
        self.pend.append(x)
        if len(self.pend) * PKT_FRAMES < HOP:
            return self.heartbeat(seq, now)
        hop = np.concatenate(self.pend)
        self.pend = []
        t0 = time.perf_counter()
        res = self.eng.push_hop(hop)
        st["proc"].append(time.perf_counter() - t0)
        st["hops"] += 1
        if res is None:
            return self.heartbeat(seq, now)
        return self.send_result(seq, res, now)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=UDP_PORT)
    ap.add_argument("--bind", default="0.0.0.0", help="local interface address to listen on")
    ap.add_argument("--log", nargs="?", const="auto", metavar="CSV",
                    help="write detections to CSV (default name doa_log_<time>.csv next to this script)")
    ap.add_argument("--calib", default=CALIB_FILE, help="calibration JSON (default: calib.json here)")
    args = ap.parse_args()

    eng = DoaEngine()
    calib = Calibration.load(args.calib)
    print(f"[doa] mics A {eng.mic_deg[0]:.1f}  B {eng.mic_deg[1]:.1f}  C {eng.mic_deg[2]:.1f} deg | "
          f"radius {eng.mic_rad[0]:.2f}/{eng.mic_rad[1]:.2f}/{eng.mic_rad[2]:.2f} cm")
    print(f"[doa] max lag A-B {eng.pair_max[0]:.2f}  A-C {eng.pair_max[1]:.2f}  B-C {eng.pair_max[2]:.2f} smp | "
          f"search +-{eng.lag_max:.2f} ({eng.nlag} lags) | band {F_LO:.0f}-{F_HI:.0f} Hz")
    print(f"[doa] calibration: {args.calib + f' ({len(calib.meas)} points)' if calib else 'none (angles sent as measured)'}")

    log_f = log_w = None
    if args.log:
        path = args.log if args.log != "auto" else os.path.join(
            HERE, time.strftime("doa_log_%Y%m%d_%H%M%S.csv"))
        log_f = open(path, "a", newline="", encoding="utf-8")
        log_w = csv.writer(log_f)
        if log_f.tell() == 0:
            log_w.writerow(["time", "angle", "raw_angle", "conf", "lag_ab", "lag_ac", "lag_bc"])
        print(f"[doa] logging detections to {path}")

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    # An accidental second server must fail rather than silently stealing datagrams.
    sock.bind((args.bind, args.port))
    sock.settimeout(0.5)
    print(f"[doa] listening on UDP {args.port}")

    rcv = Receiver(sock, eng, calib)
    t_stat = time.monotonic()
    last = {"angle": -1, "conf": 0.0, "t": None}

    try:
        while True:
            try:
                data, addr = sock.recvfrom(2048)
            except socket.timeout:
                data = None
            now = time.monotonic()

            res = rcv.handle(data, addr) if data is not None else None
            if res is not None and res["detect"]:
                last = {"angle": res["sent"], "conf": res["conf"], "t": now}
                if log_w is not None:
                    lg = res["lags"]
                    log_w.writerow([time.strftime("%Y-%m-%d %H:%M:%S"), res["sent"], res["raw"],
                                    f"{res['conf']:.3f}", f"{lg[0]:+.2f}", f"{lg[1]:+.2f}",
                                    f"{lg[2]:+.2f}"])
                    log_f.flush()

            if now - t_stat >= STATS_S:
                st, peer = rcv.st, rcv.peer
                total = st["rx"] + st["lost"]
                loss = 100.0 * st["lost"] / total if total else 0.0
                lv = [db(v / st["n"]) if st["n"] else -999.0 for v in st["sq"]]
                pr = st["proc"]
                pavg = 1000 * sum(pr) / len(pr) if pr else 0.0
                pmax = 1000 * max(pr) if pr else 0.0
                age = f"{now - last['t']:.1f}s ago" if last["t"] is not None else "never"
                print(f"[stat] rx {st['rx']} pkt  loss {loss:.1f}% ({st['lost']} lost, {st['gaps']} resets, "
                      f"{st['resync']} esp-resync)  sat {st['sat']} clip {st['clip']} dead {st['dead']} invalid {st['invalid']} stale {st['stale']} bad {st['bad']} send-err {st['send_err']} heartbeat {st['heartbeat']} | proc avg {pavg:.2f} "
                      f"max {pmax:.2f} ms/hop | A {lv[0]:.1f} B {lv[1]:.1f} C {lv[2]:.1f} dBFS | "
                      f"det {st['det']}  last {last['angle']} deg conf {last['conf']:.2f} ({age}) | "
                      f"peer {peer[0] + ':' + str(peer[1]) if peer else '-'}", flush=True)
                rcv.reset_stats()
                t_stat = now
    except KeyboardInterrupt:
        print("\n[doa] stop")
    finally:
        if log_f is not None:
            log_f.close()
        sock.close()


if __name__ == "__main__":
    sys.exit(main())
