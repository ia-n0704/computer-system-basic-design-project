#!/usr/bin/env python3
"""Run on UNO Q after copying unoq/: install one user-owned @reboot service and start it."""
from pathlib import Path
import subprocess

root = Path('/home/arduino/sound-compass')
launcher = root / 'unoq/run-server.sh'
launcher.chmod(0o700)
previous = subprocess.run(['crontab', '-l'], capture_output=True, text=True)
if previous.returncode not in (0, 1):
    raise RuntimeError(previous.stderr)
cron = previous.stdout if previous.returncode == 0 else ''
backup = root / 'crontab.before'
if not backup.exists():
    backup.write_text(cron)
entry = f'@reboot /bin/sh {launcher} >>{root}/server.log 2>&1'
if entry not in cron.splitlines():
    subprocess.run(['crontab', '-'], input=cron.rstrip() + '\n' + entry + '\n', text=True, check=True)
with (root / 'server.log').open('ab') as output:
    p = subprocess.Popen(['/bin/sh', str(launcher)], stdin=subprocess.DEVNULL,
                         stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
print(f'Server launch requested (PID {p.pid}); startup entry installed, duplicate instances prevented by flock.')
