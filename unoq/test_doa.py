#!/usr/bin/env python3
"""test_doa.py - offline check of doa_server.py with synthetic sound (no network, no ESP32).

For each test angle a broadband noise burst is delayed to each mic as a far-field plane wave
on the measured layout (A-B 18, B-C 18, C-A 20.5 cm), mixed with independent mic noise, encoded
into the real 776-byte packets, decoded again and fed to the same DoaEngine the server uses.

    ~/venv/bin/python3 test_doa.py                 # 0..355 deg every 5 deg
    ~/venv/bin/python3 test_doa.py --step 1        # every degree
    ~/venv/bin/python3 test_doa.py --src-db -45    # quieter source

Exit code 0 if every angle is within --tol degrees, else 1.
"""
import argparse
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import doa_server as ds  # noqa: E402


def synth(xy, deg, n_quiet, n_src, src_db, mic_db, rng):
    """(n_quiet + n_src, 3) float: quiet lead-in (mic noise only), then the delayed source."""
    th = np.radians(deg)
    u = np.array([np.cos(th), np.sin(th)])
    # arrival time of each mic relative to the centroid, in samples: nearer mic -> earlier
    t = -(xy @ u) * 0.01 * ds.FS / ds.SOUND_C
    n = n_src + 1024                                    # padding for the circular shift
    src = rng.standard_normal(n)
    S = np.fft.rfft(src)
    f = np.fft.rfftfreq(n)                              # cycles per sample
    band = (f * ds.FS >= 100) & (f * ds.FS <= 6000)     # like a clap after the 150 Hz HPF
    S *= band
    out = np.empty((n_src, 3))
    for m in range(3):
        y = np.fft.irfft(S * np.exp(-2j * np.pi * f * t[m]), n)[512:512 + n_src]
        out[:, m] = y
    out *= 10 ** (src_db / 20) / np.sqrt(np.mean(out ** 2))
    quiet = np.zeros((n_quiet, 3))
    sig = np.concatenate([quiet, out])
    sig += rng.standard_normal(sig.shape) * 10 ** (mic_db / 20)
    return sig


def run_angle(eng, sig):
    """Push sig through packet encode/decode + DoaEngine. Returns (detections, proc times)."""
    det, proc = [], []
    pend = []
    for k in range(sig.shape[0] // ds.PKT_FRAMES):
        blk = sig[k * ds.PKT_FRAMES:(k + 1) * ds.PKT_FRAMES]
        pkt = ds.make_packet(k, ds.FLAG_RESYNC if k == 0 else 0, blk)
        assert len(pkt) == 776
        seq, flags, x = ds.parse_packet(pkt)
        assert seq == k
        pend.append(x)
        if len(pend) * ds.PKT_FRAMES >= ds.HOP:
            t0 = time.perf_counter()
            r = eng.push_hop(np.concatenate(pend))
            proc.append(time.perf_counter() - t0)
            pend = []
            if r is not None and r["detect"]:
                det.append(r)
    return det, proc


def circ_err(a, b):
    return (a - b + 180) % 360 - 180


def test_calibration():
    c = ds.Calibration([[15, 0], [119, 116], [199, 231]])
    checks = [(15, 0), (119, 116), (199, 231), (67, 58), (300, (231 + (300 - 199) / (375 - 199) * 129) % 360)]
    for m, want in checks:
        got = c(m)
        assert abs(circ_err(got, want)) < 1e-6, (m, got, want)
    assert abs(circ_err(c(5), 360 - 10 / 176 * 129)) < 1e-6      # wraps through 0/360
    one = ds.Calibration([[10, 0]])
    assert abs(circ_err(one(100), 90)) < 1e-6
    print("[test] calibration interpolation OK (circular, wraps at 0/360)")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--step", type=int, default=5, help="angle step in degrees (default 5)")
    ap.add_argument("--src-db", type=float, default=-35.0, help="source level after HPF, dBFS (clap ~ -35)")
    ap.add_argument("--mic-db", type=float, default=-66.0, help="independent mic noise, dBFS (quiet ~ -66)")
    ap.add_argument("--tol", type=float, default=3.0, help="max allowed error in degrees")
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()

    test_calibration()
    rng = np.random.default_rng(args.seed)
    eng0 = ds.DoaEngine()
    print(f"[test] mics A {eng0.mic_deg[0]:.1f} B {eng0.mic_deg[1]:.1f} C {eng0.mic_deg[2]:.1f} deg, "
          f"max lag {eng0.pair_max.round(2).tolist()}, search +-{eng0.lag_max} ({eng0.nlag} lags)")
    print(f"[test] source {args.src_db} dBFS, mic noise {args.mic_db} dBFS, step {args.step} deg")

    errs, rows, proc_all, miss = [], [], [], []
    for deg in range(0, 360, args.step):
        eng = ds.DoaEngine()
        sig = synth(eng.xy, deg, n_quiet=ds.FS * 3 // 10, n_src=ds.FS * 3 // 10,
                    src_db=args.src_db, mic_db=args.mic_db, rng=rng)
        det, proc = run_angle(eng, sig)
        proc_all += proc
        if not det:
            miss.append(deg)
            continue
        est = det[-1]["raw"]
        e = circ_err(est, deg)
        errs.append(abs(e))
        theory = ds.pair_tau(eng.xy, deg)
        rows.append((deg, est, e, det[-1]["conf"], det[-1]["lags"], theory))

    worst = sorted(rows, key=lambda r: -abs(r[2]))[:5]
    print("[test] worst angles:  true -> est (err)  conf | lag AB AC BC (theory)")
    for deg, est, e, conf, lags, th in worst:
        print(f"         {deg:3d} -> {est:3d} ({e:+4d})  {conf:.2f} | "
              f"{lags[0]:+6.2f} {lags[1]:+6.2f} {lags[2]:+6.2f} ({th[0]:+.2f} {th[1]:+.2f} {th[2]:+.2f})")
    pr = np.array(proc_all) * 1000
    print(f"[test] {len(errs)} angles  mean |err| {np.mean(errs):.2f}  max |err| {np.max(errs):.0f} deg  "
          f"missed {len(miss)} {miss if miss else ''}")
    print(f"[test] processing per hop: avg {pr.mean():.2f} ms  max {pr.max():.2f} ms  (hop = 16 ms of audio)")
    ok = not miss and np.max(errs) <= args.tol
    print("[test] PASS" if ok else f"[test] FAIL (tolerance {args.tol} deg)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
