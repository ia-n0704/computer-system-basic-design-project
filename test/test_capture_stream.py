"""Exercise the capture CLI with a fake UART/clock; never opens a physical device."""
from contextlib import redirect_stderr, redirect_stdout
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location('capture_stream', Path(__file__).resolve().parents[1] / 'tools/capture_stream.py')
capture = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(capture)


class FakeUART:
    def __init__(self, lines):
        self.events = iter(lines)
        self.pending = next(self.events, None)
        self.now = 0.0
        self.is_open = False
        self.writes = []

    def open(self):
        assert self.dtr is False and self.rts is False
        self.is_open = True

    def reset_input_buffer(self):
        pass

    def close(self):
        self.is_open = False

    def write(self, value):
        self.writes.append(value)

    def readline(self):
        self.now += 0.25
        if self.pending and self.now >= self.pending[0]:
            line = self.pending[1]
            self.pending = next(self.events, None)
            return (line + '\n').encode()
        return b''


class CaptureTests(unittest.TestCase):
    def run_capture(self, options, events):
        uart = FakeUART([(1, '[stat m3 z1] tx 125/s rx 30/s | LED -1 audio-fault 0')] + events)
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'capture.json'
            with patch.object(capture.serial, 'Serial', return_value=uart), \
                    patch.object(capture.time, 'monotonic', side_effect=lambda: uart.now), \
                    redirect_stdout(io.StringIO()):
                code = capture.main(['fake-port', '--output', str(output)] + options)
            report = json.loads(output.read_text())
        self.assertFalse(uart.is_open)
        return code, report, uart.writes

    def test_grb_command_is_g_and_requires_completion(self):
        steps = [(6.5 + step * 3, f'[led-test] step {step}: test') for step in range(4)]
        options = ['--led-test', '--led-format', 'grb', '--seconds', '20']
        code, report, writes = self.run_capture(options, steps)
        self.assertEqual(writes, [b'g'])  # b'r' would start the rear test instead
        self.assertEqual(code, 2)
        self.assertFalse(report['led_test_completed'])
        code, report, writes = self.run_capture(options, steps + [(18.5, '[led-test] done; sound direction display resumed')])
        self.assertEqual(code, 0)
        self.assertTrue(report['led_test_completed'])

    def test_rear_command_and_all_three_steps(self):
        events = [(6.5 + (step - 1) * 2, f'[rear-test] step {step}: test (red)') for step in range(1, 4)]
        events.append((12.5, '[rear-test] done; sound direction display resumed'))
        code, report, writes = self.run_capture(['--rear-test', '--seconds', '15'], events)
        self.assertEqual(code, 0)
        self.assertEqual(writes, [b'r'])
        self.assertEqual(len(report['rear_test_steps']), 3)
        self.assertTrue(report['rear_test_completed'])

    def test_rear_missing_duplicate_or_reordered_steps_fail(self):
        for steps in ([1, 2], [1, 1, 3], [3, 2, 1]):
            with self.subTest(steps=steps):
                events = [(6.5 + i, f'[rear-test] step {step}: test (red)') for i, step in enumerate(steps)]
                events.append((12.5, '[rear-test] done; sound direction display resumed'))
                code, _, _ = self.run_capture(['--rear-test', '--seconds', '15'], events)
                self.assertEqual(code, 2)

    def test_rear_unfinished_or_blocked_test_fails(self):
        events = [(6.5 + step, f'[rear-test] step {step}: test (red)') for step in range(1, 4)]
        code, report, _ = self.run_capture(['--rear-test', '--seconds', '15'], events)
        self.assertEqual(code, 2)
        self.assertFalse(report['rear_test_completed'])
        code, _, _ = self.run_capture(['--rear-test'], [(6.5, '[rear-test] LED output unavailable')])
        self.assertEqual(code, 2)

    def test_other_format_commands(self):
        for fmt, command in ((None, b'l'), ('grbw', b'w'), ('universal', b'u')):
            with self.subTest(fmt=fmt):
                options = ['--led-test', '--seconds', '70']
                if fmt:
                    options += ['--led-format', fmt]
                if fmt == 'universal':
                    events = [(6.5, '[led-test] universal WHITE: test'),
                              (66.5, '[led-test] universal test done; configured format restored')]
                else:
                    events = [(6.5 + step * 3, f'[led-test] step {step}: test') for step in range(4)]
                    events.append((18.5, '[led-test] done; sound direction display resumed'))
                code, _, writes = self.run_capture(options, events)
                self.assertEqual(code, 0)
                self.assertEqual(writes, [command])

    def test_dma_errors_fail_even_with_complete_steps(self):
        events = [(6.5 + step, f'[rear-test] step {step}: test (red)') for step in range(1, 4)]
        events += [(11, '!! LED DMA send failed: ESP_ERR_TIMEOUT'), (12.5, '[rear-test] done; resumed')]
        code, report, _ = self.run_capture(['--rear-test', '--seconds', '15'], events)
        self.assertEqual(code, 2)
        self.assertEqual(len(report['led_errors']), 1)

    def test_invalid_options_do_not_open_uart(self):
        for options in (['--rear-test', '--led-test'], ['--rear-test', '--expect-solid-white'],
                        ['--led-format', 'grb'], ['--led-test', '--expect-solid-white'],
                        ['--rear-test', '--seconds', '12'], ['--led-test', '--seconds', '18'],
                        ['--led-test', '--led-format', 'universal', '--seconds', '60']):
            with self.subTest(options=options), patch.object(capture.serial, 'Serial') as serial_factory, \
                    redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                try:
                    capture.main(['fake-port', '--output', '/unused.json'] + options)
                finally:
                    serial_factory.assert_not_called()
            self.assertEqual(error.exception.code, 2)


if __name__ == '__main__':
    unittest.main()
