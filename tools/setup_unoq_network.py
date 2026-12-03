#!/usr/bin/env python3
"""Configure this project's protected UNO Q access point from a private JSON file.

Run on UNO Q: python3 setup_unoq_network.py /path/to/network-profile.json
Existing Wi-Fi profiles are retained. Passwords are never printed.
"""
import argparse
import json
import subprocess
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("profile", type=Path)
    args = ap.parse_args()
    profile = json.loads(args.profile.read_text())
    name, ssid, password = (profile[k] for k in ("connection", "ssid", "password"))
    if name != "sound-compass-direct" or not 1 <= len(ssid.encode()) <= 32 or not 8 <= len(password) <= 63:
        raise ValueError("invalid project network profile")

    def run(*words):
        p = subprocess.run(["nmcli", *words], text=True, capture_output=True, timeout=45)
        if p.returncode:
            raise RuntimeError(p.stderr.replace(password, "[redacted]"))
        return p.stdout

    run("radio", "wifi", "on")
    existing = run("-t", "-f", "NAME", "connection", "show").splitlines()
    if name not in existing:
        run("connection", "add", "type", "wifi", "ifname", "wlan0", "con-name", name, "ssid", ssid)
    run("connection", "modify", name, "802-11-wireless.mode", "ap",
        "802-11-wireless.ssid", ssid, "802-11-wireless.band", "bg", "802-11-wireless.channel", "6",
        "802-11-wireless-security.key-mgmt", "wpa-psk", "802-11-wireless-security.psk", password,
        "ipv4.method", "shared", "ipv4.addresses", profile["address"], "ipv6.method", "disabled",
        "connection.autoconnect", "yes", "connection.autoconnect-priority", "10")
    run("connection", "up", name)
    print(f"Project access point ready: {ssid}, UNO Q {profile['host']}, WPA2 protected")


if __name__ == "__main__":
    main()
