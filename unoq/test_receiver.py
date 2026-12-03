"""Regression tests for stream faults, stale estimates, and protocol validation."""
import unittest
import tempfile
from pathlib import Path
from unittest.mock import patch
import numpy as np
import doa_server as ds
import calibrate
from test_doa import synth


class Socket:
    def __init__(self):
        self.sent = []

    def sendto(self, data, addr):
        self.sent.append((ds.RES.unpack(data), addr))


class ReceiverTests(unittest.TestCase):
    def setUp(self):
        self.sock = Socket()
        self.eng = ds.DoaEngine()
        self.rcv = ds.Receiver(self.sock, self.eng)
        self.peer = ("10.42.0.10", 4210)
        self.samples = np.random.default_rng(10).normal(0, 0.001, (ds.PKT_FRAMES, 3))

    def send(self, seq, flags=0, samples=None, peer=None):
        return self.rcv.handle(ds.make_packet(seq, flags, self.samples if samples is None else samples), peer or self.peer)

    def test_gap_clears_pending_and_accumulated_direction(self):
        self.send(0)
        self.eng.srp_acc[120] = 10
        self.eng.corr_acc[:] = 20
        self.eng.acc_n = 2
        self.send(2)
        self.assertEqual(self.rcv.st["lost"], 1)
        self.assertEqual(len(self.rcv.pend), 1)
        self.assertEqual(self.eng.acc_n, 0)
        self.assertFalse(np.any(self.eng.srp_acc))
        self.assertFalse(np.any(self.eng.corr_acc))
        self.send(3)
        self.assertEqual(self.eng.filled, ds.HOP)
        self.send(4)
        self.send(5)
        self.assertEqual(self.eng.filled, ds.NFFT)

    def test_small_sequence_restart_is_accepted_with_resync(self):
        self.send(10)
        self.send(11)
        self.send(0, ds.FLAG_RESYNC)
        self.assertEqual(self.rcv.expect, 1)
        self.assertEqual(self.eng.filled, 0)
        self.assertEqual(self.rcv.st["resync"], 1)

    def test_duplicate_reordered_and_foreign_sender_do_not_mix(self):
        self.send(100)
        self.send(100)
        self.send(2)
        self.assertEqual(self.rcv.expect, 101)
        self.assertEqual(self.rcv.st["stale"], 2)
        self.send(101, peer=("10.42.0.11", 4210))
        self.assertEqual(self.rcv.peer, self.peer)
        self.assertEqual(len(self.rcv.pend), 1)

    def test_sequence_wrap(self):
        self.send(0xFFFFFFFF)
        self.send(0)
        self.assertEqual(self.rcv.expect, 1)
        self.assertEqual(self.rcv.st["lost"], 0)

    def test_idle_timeout_discards_old_window_and_noise_floor(self):
        with patch.object(ds.time, "monotonic", side_effect=[1, 1.01, 3]):
            self.send(0)
            self.send(1)
            self.send(2)
        self.assertEqual(self.eng.filled, 0)
        self.assertEqual(self.eng.noise_floor, -1)
        self.assertEqual(len(self.rcv.pend), 1)

    def test_invalid_audio_clears_led_without_a_fake_direction(self):
        for flags in (ds.FLAG_SAT, ds.FLAG_CLIP, ds.FLAG_BAD_AUDIO):
            with self.subTest(flags=flags):
                self.setUp()
                self.send(0)
                res = self.send(1, flags)
                self.assertFalse(res["detect"])
                self.assertEqual(res["sent"], -2)
                self.assertEqual(self.sock.sent[-1][0][2], -2)
                self.assertEqual(self.eng.filled, 0)
                self.assertEqual(self.rcv.pend, [])

    def test_missing_one_channel_even_without_flag(self):
        samples = self.samples.copy()
        samples[:, 1] = 0
        res = self.send(0, samples=samples)
        self.assertEqual(res["sent"], -2)
        self.assertEqual(self.rcv.st["invalid"], 1)

    def test_bad_packets_and_results(self):
        packet = ds.make_packet(0, 0, self.samples)
        for bad in (packet[:-1], packet + b"x", b"XX" + packet[2:], packet[:3] + b"\x80" + packet[4:]):
            self.assertIsNone(ds.parse_packet(bad))
        self.assertEqual(ds.RES.unpack(ds.make_result(0, 359, 2))[3], 100)
        for angle, conf in ((360, 0.5), (-3, 0), (0, float("nan"))):
            with self.assertRaises(ValueError):
                ds.make_result(0, angle, conf)

    def test_send_error_keeps_receiver_alive(self):
        with patch.object(self.sock, "sendto", side_effect=OSError("link down")):
            self.send(0, ds.FLAG_BAD_AUDIO)
        self.assertEqual(self.rcv.st["send_err"], 1)

    def test_fragmented_stream_has_wall_clock_heartbeat_without_false_direction(self):
        replied_at = []
        # Every other packet is lost: no pair can form a hop, so the audio clock
        # never advances. The connected receiver still must acknowledge liveness.
        with patch.object(ds.time, 'monotonic') as clock:
            for i in range(250):
                now = 1.0 + i * 0.016
                clock.return_value = now
                before = len(self.sock.sent)
                res = self.send(i * 2)
                if len(self.sock.sent) > before:
                    replied_at.append(now)
                    self.assertEqual(res['sent'], -2)
                    self.assertFalse(res['detect'])
        self.assertEqual(self.eng.filled, 0)
        self.assertEqual(self.eng.t_ms, 0)
        self.assertGreater(len(replied_at), 30)
        self.assertLessEqual(max(b - a for a, b in zip(replied_at, replied_at[1:])), 0.12)
        self.assertEqual(self.rcv.st['det'], 0)

    def test_heartbeat_does_not_clear_partial_good_audio(self):
        self.send(0)
        self.assertEqual(len(self.rcv.pend), 1)
        self.send(1)
        self.send(2)
        self.send(3)
        self.assertEqual(self.eng.filled, ds.NFFT)
        self.assertEqual(self.rcv.st['gaps'], 0)

    def test_clean_sound_onset_and_direction_update_latency(self):
        for angle, source_db in ((0, -35), (116, -35), (231, -35), (0, -15), (116, -15), (231, -15)):
            with self.subTest(angle=angle, source_db=source_db):
                self.setUp()
                quiet = ds.FS * 3 // 10
                sig = synth(self.eng.xy, angle, quiet, ds.FS * 3 // 10,
                            source_db, -66, np.random.default_rng(angle + 1))
                detections = []
                with patch.object(ds.time, 'monotonic') as clock:
                    for seq in range(len(sig) // ds.PKT_FRAMES):
                        end = (seq + 1) * ds.PKT_FRAMES
                        clock.return_value = 1 + end / ds.FS
                        res = self.send(seq, samples=sig[end-ds.PKT_FRAMES:end])
                        if res is not None and res['detect']:
                            detections.append(end / ds.FS)
                self.assertGreaterEqual(len(detections), 6)
                self.assertEqual(self.rcv.st['sat'], 0)
                self.assertLessEqual(detections[0] - quiet / ds.FS, 0.064)
                self.assertLessEqual(max(b-a for a, b in zip(detections, detections[1:])), 0.049)

    def test_transport_preserves_loud_peak_and_marks_actual_overload(self):
        samples = np.full((ds.PKT_FRAMES, 3), 0.6)
        seq, flags, decoded = ds.parse_packet(ds.make_packet(2, 0, samples))
        self.assertEqual(flags & ds.FLAG_SAT, 0)
        np.testing.assert_allclose(decoded, samples, atol=1 / 32768)
        seq, flags, decoded = ds.parse_packet(ds.make_packet(3, 0, samples * 2))
        self.assertTrue(flags & ds.FLAG_SAT)

    def test_calibration_validation_and_large_arc(self):
        for pairs in ([], [[0, 0], [360, 90]], [[0, float("nan")]], [[0, 0], [120, 240], [240, 120]]):
            with self.assertRaises(ValueError):
                ds.Calibration(pairs)
        self.assertAlmostEqual(ds.Calibration([[0, 0], [270, 270]])(135), 135)

    def test_invalid_calibration_preserves_existing_file(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'calib.json'
            original = '{"pairs": [[0, 0], [120, 120], [240, 240]]}\n'
            path.write_text(original)
            rows = [{'meas': 0, 'true': 0}, {'meas': 0, 'true': 120}, {'meas': 240, 'true': 240}]
            with self.assertRaises(ValueError):
                calibrate.save_calib(str(path), 'test', rows, 'L')
            self.assertEqual(path.read_text(), original)
            self.assertEqual(len(list(Path(directory).iterdir())), 1)


if __name__ == "__main__":
    unittest.main()
