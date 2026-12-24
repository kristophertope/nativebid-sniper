import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OFFSET = 0x9000
SIZE = 0x5000
PAGE = 4096
ESPTOOL = os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool.py")
PYTHON = os.path.expanduser("~/.platformio/penv/bin/python")


def entries(image):
    for base in range(0, len(image), PAGE):
        page = image[base:base + PAGE]
        if struct.unpack_from("<I", page, 0)[0] not in (0xFFFFFFFE, 0xFFFFFFFC):
            continue
        bitmap = page[32:64]
        i = 0
        while i < 126:
            state = (bitmap[i // 4] >> ((i % 4) * 2)) & 3
            if state != 2:
                i += 1
                continue
            at = 64 + i * 32
            ns, kind, span, chunk = page[at], page[at + 1], page[at + 2], page[at + 3]
            key = page[at + 8:at + 24].split(b"\0")[0].decode(errors="replace")
            data = page[at + 24:at + 32]
            payload = page[at + 32:at + span * 32]
            yield ns, kind, chunk, key, data, payload
            i += max(span, 1)


def read_state(image, namespace="sniper", name="state"):
    found = list(entries(image))
    index = next((d[0] for ns, kind, _, key, d, _ in found if ns == 0 and kind == 0x01 and key == namespace), None)
    if index is None:
        return None
    blob = next((d for ns, kind, _, key, d, _ in found if ns == index and kind == 0x48 and key == name), None)
    if blob is None:
        return None
    size, count, start = struct.unpack_from("<IBB", blob, 0)
    chunks = {}
    for ns, kind, chunk, key, data, payload in found:
        if ns == index and kind == 0x42 and key == name and start <= chunk < start + count:
            chunks[chunk] = payload[:struct.unpack_from("<H", data, 0)[0]]
    if len(chunks) != count:
        sys.exit(f"state is incomplete: {len(chunks)} of {count} chunks")
    out = b"".join(chunks[c] for c in sorted(chunks))
    if len(out) != size:
        sys.exit(f"state is {len(out)} bytes, expected {size}")
    return out


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit("usage: pull_state.py <serial port> [image .bin to read instead of the board]")
    port = sys.argv[1]
    if len(sys.argv) == 3:
        with open(sys.argv[2], "rb") as f:
            image = f.read()
    else:
        fd, path = tempfile.mkstemp(suffix=".bin")
        os.close(fd)
        try:
            result = subprocess.run(
                [PYTHON, ESPTOOL, "--port", port, "read_flash", hex(OFFSET), hex(SIZE), path],
                capture_output=True, text=True,
            )
            if result.returncode:
                sys.exit("reading the board failed:\n" + result.stdout[-800:] + result.stderr[-800:])
            with open(path, "rb") as f:
                image = f.read()
        finally:
            os.remove(path)
    state = read_state(image)
    if state is None:
        sys.exit("no saved state on the board")
    json.loads(state)
    out = os.path.join(ROOT, "snipes.json")
    if os.path.exists(out):
        shutil.copy2(out, out + ".bak")
    with open(out, "wb") as f:
        f.write(state)
    os.chmod(out, 0o600)
    print(f"Wrote {out} ({len(state)} bytes)" + (" and kept the old one as snipes.json.bak" if os.path.exists(out + ".bak") else ""))


if __name__ == "__main__":
    main()
