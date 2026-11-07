#!/usr/bin/env python3
"""OTA flash + log monitor over WiFi.

Uploads the built firmware to the device's POST /ota endpoint, waits for it to
reboot, then polls GET /log and prints the output (Ctrl+C to stop).

Usage:
    python tools/ota.py <device-ip> [--bin build/app.bin] [--no-monitor] [--monitor-only]

Standard library only, so it runs on any Python 3.
"""
import argparse
import http.client
import json
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
CHUNK = 4096


def find_bin() -> Path:
    desc = PROJECT_DIR / "build" / "project_description.json"
    if not desc.exists():
        sys.exit(f"No {desc} found - build the project first (or pass --bin).")
    info = json.loads(desc.read_text())
    return Path(info["build_dir"]) / info["app_bin"]


def upload(host: str, port: int, bin_path: Path) -> None:
    data = bin_path.read_bytes()
    size = len(data)
    print(f"Uploading {bin_path.name} ({size / 1024:.0f} KiB) to http://{host}:{port}/ota")

    conn = http.client.HTTPConnection(host, port, timeout=30)
    conn.putrequest("POST", "/ota")
    conn.putheader("Content-Type", "application/octet-stream")
    conn.putheader("Content-Length", str(size))
    conn.endheaders()

    start = time.time()
    for off in range(0, size, CHUNK):
        conn.send(data[off:off + CHUNK])
        done = min(off + CHUNK, size)
        pct = done * 100 // size
        bar = "#" * (pct // 4)
        print(f"\r  [{bar:<25}] {pct:3d}%  {done / 1024 / max(time.time() - start, 0.001):.0f} KiB/s",
              end="", flush=True)
    print()

    # device validates the image after receiving it, so allow some time
    conn.sock.settimeout(60)
    resp = conn.getresponse()
    resp.read()
    conn.close()
    if resp.status != 200:
        sys.exit(f"OTA failed: HTTP {resp.status} {resp.reason}")
    print("OTA accepted, device is rebooting...")


def fetch_log(host: str, port: int, timeout: float = 2.0) -> str:
    with urllib.request.urlopen(f"http://{host}:{port}/log", timeout=timeout) as r:
        return r.read().decode("utf-8", errors="replace")


def wait_online(host: str, port: int, max_wait: float = 60) -> None:
    time.sleep(3)  # device waits ~2 s before esp_restart()
    deadline = time.time() + max_wait
    while time.time() < deadline:
        try:
            fetch_log(host, port)
            print("Device is back online.\n")
            return
        except (urllib.error.URLError, OSError, http.client.HTTPException):
            print(".", end="", flush=True)
            time.sleep(1)
    print()
    sys.exit(f"Device did not come back within {max_wait:.0f} s")


def monitor(host: str, port: int, interval: float) -> None:
    print(f"--- monitoring http://{host}:{port}/log (Ctrl+C to quit) ---")
    offline = False
    while True:
        try:
            text = fetch_log(host, port)
            if offline:
                print("--- reconnected ---")
                offline = False
            if text:
                sys.stdout.write(text)
                sys.stdout.flush()
        except (urllib.error.URLError, OSError, http.client.HTTPException):
            if not offline:
                print("--- device unreachable, retrying ---")
                offline = True
        time.sleep(interval)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="device IP or hostname")
    ap.add_argument("--port", type=int, default=80)
    ap.add_argument("--bin", type=Path, help="firmware .bin (default: from build/project_description.json)")
    ap.add_argument("--no-monitor", action="store_true", help="exit after flashing")
    ap.add_argument("--monitor-only", action="store_true", help="skip flashing, only show the log")
    ap.add_argument("--interval", type=float, default=0.5, help="log poll interval in seconds")
    args = ap.parse_args()

    try:
        if not args.monitor_only:
            bin_path = args.bin or find_bin()
            if not bin_path.exists():
                sys.exit(f"{bin_path} not found - build first.")
            upload(args.host, args.port, bin_path)
            wait_online(args.host, args.port)
        if not args.no_monitor:
            monitor(args.host, args.port, args.interval)
    except KeyboardInterrupt:
        print()


if __name__ == "__main__":
    main()
