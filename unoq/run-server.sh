#!/bin/sh
# One instance, including when invoked by cron and manually at the same time.
set -eu
cd /home/arduino/sound-compass/unoq
exec 9>/home/arduino/sound-compass/server.lock
flock -n 9 || exit 0
exec /home/arduino/venv/bin/python3 -u doa_server.py --log
