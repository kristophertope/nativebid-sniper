import hashlib
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

from make_settings import ROOT, read_env

HOST = "nativebid-sniper.local"
FIRMWARE = os.path.join(ROOT, "firmware", ".pio", "build", "esp32dev", "firmware.bin")


def fetch(address, password, path, timeout=15):
    url = f"http://{address}{path}"
    passwords = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    passwords.add_password(None, url, "sniper", password)
    opener = urllib.request.build_opener(
        urllib.request.ProxyHandler({}), urllib.request.HTTPDigestAuthHandler(passwords)
    )
    with opener.open(url, timeout=timeout) as reply:
        return reply.read().decode("utf-8", errors="replace")


def update(address, password):
    if not os.path.exists(FIRMWARE):
        sys.exit("no firmware built; run pio run first")
    state = fetch(address, password, "/status").strip()
    if state != "ready":
        sys.exit(f"the board isn't taking updates right now: {state}")
    with open(FIRMWARE, "rb") as f:
        checksum = hashlib.md5(f.read()).hexdigest()
    config = f'user = "sniper:{password}"\n'
    result = subprocess.run(
        ["curl", "-sS", "-K", "-", "--digest", "--noproxy", "*", "-m", "180", "-w", "%{http_code}",
         "-H", "Expect:", "-H", "Content-Type: application/octet-stream", "-H", f"X-MD5: {checksum}",
         "--data-binary", "@" + FIRMWARE, f"http://{address}/update"],
        input=config, capture_output=True, text=True,
    )
    if result.returncode or not result.stdout.endswith("200"):
        sys.exit("the update failed; the board keeps its current firmware: " + (result.stdout + result.stderr).strip())
    print("Sent; waiting for the board to restart")
    deadline = time.time() + 180
    while time.time() < deadline:
        time.sleep(3)
        try:
            if fetch(address, password, "/status", 5).strip() != "restarting":
                print("The board is back")
                return
        except OSError:
            pass
    sys.exit("the board hasn't come back after 3 minutes")


def main():
    if len(sys.argv) not in (2, 3) or sys.argv[1] not in ("log", "status", "update"):
        sys.exit("usage: wireless.py log|status|update [board address]")
    password = read_env(os.path.join(ROOT, ".env")).get("OTA_PASS")
    if not password:
        sys.exit("OTA_PASS is missing from .env")
    host = sys.argv[2] if len(sys.argv) == 3 else HOST
    try:
        address = socket.gethostbyname(host)
        if sys.argv[1] == "update":
            update(address, password)
        else:
            print(fetch(address, password, "/" + sys.argv[1]), end="")
    except urllib.error.HTTPError as e:
        sys.exit("wrong password" if e.code == 401 else f"the board answered HTTP {e.code}")
    except OSError as e:
        sys.exit(f"couldn't reach {host}: {e}")


if __name__ == "__main__":
    main()
