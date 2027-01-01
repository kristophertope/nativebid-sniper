import http.client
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


def newer(lines, last):
    if last in lines:
        return lines[len(lines) - lines[::-1].index(last):]
    return (["--- gap: older lines were lost ---"] if last else []) + lines


def ping(host):
    out = subprocess.run(["ping", "-c", "20", "-i", "0.5", host], capture_output=True, text=True).stdout
    return " ".join(line.strip() for line in out.splitlines()[-2:] if "packet" in line or "round-trip" in line)


def record(host, password):
    folder = os.path.join(ROOT, "firmware", "logs")
    os.makedirs(folder, mode=0o700, exist_ok=True)
    path = os.path.join(folder, time.strftime("board-%Y%m%d-%H%M%S.log"))
    last = ""
    address = None
    print(f"Saving to {path}", flush=True)
    while True:
        stamp = time.strftime("%Y-%m-%d %H:%M:%S")
        out = []
        try:
            address = socket.gethostbyname(host)
        except OSError as e:
            out.append(f"### {stamp} name lookup failed: {e}")
        if address:
            out.append(f"### {stamp} ping: {ping(address)}")
            try:
                lines = fetch(address, password, "/log").splitlines()
                fresh = newer(lines, last)
                out += fresh
                last = lines[-1] if lines else last
            except (OSError, http.client.HTTPException) as e:
                out.append(f"### {stamp} log fetch failed: {e}")
        with open(path, "a") as f:
            f.write("\n".join(out) + "\n")
        os.chmod(path, 0o600)
        time.sleep(170)


def main():
    if len(sys.argv) not in (2, 3) or sys.argv[1] not in ("log", "status", "update", "record"):
        sys.exit("usage: wireless.py log|status|update|record [board address]")
    password = read_env(os.path.join(ROOT, ".env")).get("OTA_PASS")
    if not password:
        sys.exit("OTA_PASS is missing from .env")
    host = sys.argv[2] if len(sys.argv) == 3 else HOST
    try:
        if sys.argv[1] == "record":
            return record(host, password)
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
