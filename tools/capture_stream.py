#!/usr/bin/env python3
"""Capture ESP32 UART with DTR/RTS disabled; some adapters still reset on open (pyserial)."""
import argparse
import json
from pathlib import Path
import re
import time
import serial


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('port')
    ap.add_argument('--seconds', type=float, default=60)
    ap.add_argument('--baud', type=int, default=921600)
    ap.add_argument('--output', type=Path, required=True)
    ap.add_argument('--led-test', action='store_true', help='run the 12-second LED output test')
    ap.add_argument('--rear-test', action='store_true', help='run the 6-second rear direction display test')
    ap.add_argument('--led-format', choices=('grb', 'grbw', 'universal'), help='select pixel format, or universal 60-second white test')
    ap.add_argument('--expect-solid-white', action='store_true', help='require successful DMA initialization and continuous-white boot message')
    ap.add_argument('--pause-stream-at', type=float, help='pause transmission at this second, then restore it')
    ap.add_argument('--pause-seconds', type=float, default=8)
    args = ap.parse_args(argv)
    if args.rear_test and (args.led_test or args.led_format or args.expect_solid_white):
        ap.error('--rear-test cannot be combined with other LED tests')
    if args.led_format and not args.led_test:
        ap.error('--led-format requires --led-test')
    if args.led_test and args.expect_solid_white:
        ap.error('--led-test cannot run in continuous-white mode')
    if not 0 < args.seconds <= 3600:
        ap.error('--seconds must be between 0 and 3600')
    test_duration = 6 if args.rear_test else (60 if args.led_format == 'universal' else 12)
    if (args.led_test or args.rear_test) and args.seconds < 6 + test_duration + 1:
        ap.error(f'--seconds must be at least {6 + test_duration + 1} to capture test completion')
    if args.pause_stream_at is not None and not (0 <= args.pause_stream_at and
            0 < args.pause_seconds and args.pause_stream_at + args.pause_seconds + 5 < args.seconds):
        ap.error('pause must end at least 5 seconds before the capture ends')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    port = serial.Serial()
    port.port, port.baudrate, port.timeout = args.port, args.baud, 0.25
    port.dtr = port.rts = False
    stat = []
    channel_rows = []
    started = time.monotonic()
    printed = -10
    paused = resumed = False
    led_requested = False
    led_steps = []
    rear_steps = []
    led_done = rear_done = False
    led_dma_ready = white_mode = False
    led_errors = []
    serial_error = None
    try:
        port.open()
        port.reset_input_buffer()
        with args.output.with_suffix('.log').open('w') as out:
            while time.monotonic() - started < args.seconds:
                elapsed = time.monotonic() - started
                # Some USB-UART adapters reset the ESP on open despite DTR/RTS=false.
                # Wait for setup() and its UART initialization before sending commands.
                if (args.led_test or args.rear_test) and not led_requested and elapsed >= 6:
                    command = b'r' if args.rear_test else {'grbw': b'w', 'grb': b'g', 'universal': b'u'}.get(args.led_format, b'l')
                    port.write(command)
                    led_requested = True
                if args.pause_stream_at is not None:
                    if not paused and elapsed >= args.pause_stream_at:
                        port.write(b'1')
                        paused = True
                        out.write('[capture] transmission paused\n')
                    if paused and not resumed and elapsed >= args.pause_stream_at + args.pause_seconds:
                        port.write(b'3')
                        resumed = True
                        out.write('[capture] transmission restored\n')
                line = port.readline().decode('utf-8', 'replace').strip()
                if not line:
                    continue
                out.write(line + '\n')
                out.flush()
                if line.startswith('[stat '):
                    row = {}
                    for name, pattern in {
                        'mode': r'\[stat m(\d+)',
                        'tx': r'tx (\d+)/s', 'rx': r'rx (\d+)/s',
                        'ovf': r'ovf (\d+) resync', 'resync': r'resync (\d+)',
                        'q_drop': r'q-drop (\d+)', 'net_drop': r'net-drop (\d+)',
                        'angle': r'ang (-?\d+)', 'conf': r'conf ([\d.]+)',
                        'led': r'LED (-?\d+)', 'audio_fault': r'audio-fault (\d+)',
                        'rtt_ms': r'rtt (\d+) ms', 'reply_age_ms': r'reply-age (\d+) ms',
                        'rejected_res': r'rejected-res (\d+)',
                        'link_lost': r'link-lost (\d+)',
                    }.items():
                        m = re.search(pattern, line)
                        if m:
                            row[name] = float(m[1]) if name == 'conf' else int(m[1])
                    stat.append(row)
                    if time.monotonic() - started - printed >= 5:
                        print(line, flush=True)
                        printed = time.monotonic() - started
                elif line.startswith('[ch]'):
                    channel_rows.append(line)
                elif line.startswith(('[boot]', '[mic3_stream]', '[led]', '[led-test]', '[rear-test]', '[link]', '[mode', '!!', 'E (')):
                    print(line, flush=True)
                    led_dma_ready |= line.startswith('[led] RMT DMA ready:')
                    white_mode |= line.startswith('[led] continuous WHITE:')
                    if line.startswith('!! LED'):
                        led_errors.append(line)
                    if line.startswith(('[led-test] step', '[led-test] universal WHITE')):
                        led_steps.append(line)
                    if line.startswith(('[led-test] done;', '[led-test] universal test done;')):
                        led_done = True
                    if line.startswith('[rear-test] step'):
                        rear_steps.append(line)
                    if line.startswith('[rear-test] done;'):
                        rear_done = True
    except serial.SerialException as error:
        serial_error = str(error)
        print(f'[capture] serial connection lost: {serial_error}', flush=True)
    finally:
        if port.is_open and paused and not resumed:
            try:
                port.write(b'3')
            except serial.SerialException:
                pass  # device is gone; normal mode is the firmware's boot default
        port.close()
    keys = ('tx', 'rx', 'ovf', 'resync', 'q_drop', 'net_drop', 'rtt_ms', 'reply_age_ms', 'rejected_res', 'link_lost')
    report = {'elapsed_seconds': round(time.monotonic() - started, 2),
              'stat_rows': len(stat), 'last': stat[-1] if stat else None,
              'ranges': {k: {'min': min(r[k] for r in stat if k in r),
                             'max': max(r[k] for r in stat if k in r)}
                         for k in keys if any(k in r for r in stat)},
              'last_channel_levels': channel_rows[-1] if channel_rows else None}
    report.update(led_dma_ready=led_dma_ready, continuous_white_mode=white_mode,
                  led_errors=led_errors, serial_error=serial_error)
    if args.led_test:
        report['led_test_steps'] = led_steps
        report['led_test_completed'] = led_done
    if args.rear_test:
        report.update(rear_test_steps=rear_steps, rear_test_completed=rear_done)
    if args.pause_stream_at is not None:
        report['pause_observed'] = any(r.get('mode') == 1 and r.get('tx') == 0 and r.get('rx') == 0 for r in stat)
        report['recovered'] = bool(stat and stat[-1].get('mode') == 3 and stat[-1].get('rx', 0) > 0)
    args.output.with_suffix('.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))
    good = bool(stat and any(r.get('rx', 0) > 0 for r in stat))
    good = good and not led_errors and serial_error is None
    if args.expect_solid_white:
        good = good and led_dma_ready and white_mode
    if args.led_test:
        steps = [int(m[1]) for line in led_steps if (m := re.match(r'\[led-test\] step (\d+):', line))]
        complete = (len(led_steps) == 1 and led_steps[0].startswith('[led-test] universal WHITE')
                    if args.led_format == 'universal' else steps == [0, 1, 2, 3])
        good = good and complete and led_done
    if args.rear_test:
        steps = [int(m[1]) for line in rear_steps if (m := re.match(r'\[rear-test\] step (\d+):', line))]
        good = good and steps == [1, 2, 3] and rear_done
    if args.pause_stream_at is not None:
        good = good and report['pause_observed'] and report['recovered']
    return 0 if good else 2


if __name__ == '__main__':
    raise SystemExit(main())
