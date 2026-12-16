#!/usr/bin/env python3
"""Bench driver for the badge serial debug hooks (Nexus 51bc8ad9).

Runs a scripted test against a BENCH badge flashed with
`pio run -e bsideskc-badge-cc14-debug -t upload`, over USB serial.
NEVER point this at a badge someone carries: the debug firmware lets anything
on the serial port press its buttons.

Script format (one step per line, '#' comments):
    press A|B|BOOT|UP|DOWN|SEL [ms]
    hold  A|B|BOOT ms
    tap   X Y [ms]
    wait  MS                      sleep, still logging
    state                         request @state, record the JSON
    shot  NAME                    LVGL screenshot -> NAME.png (CRC-checked)
    still NAME                    webcam still via --webcam-cmd ('{out}' = png path)
    expect REGEX [TIMEOUT_MS]     wait for a serial line matching REGEX (default 3000)
    raw   TEXT                    send TEXT verbatim as a line (e.g. a Marauder CLI cmd)

Outputs in --out: serial.log (host-timestamped, every line), events.jsonl,
errors.txt (@@ERR + anything error-shaped from Marauder), *.png, result.json.
Exit code 0 = every step ran and every `expect`/`shot` succeeded.
"""
import argparse, base64, json, os, re, struct, subprocess, sys, time, zlib

ERR_RE = re.compile(r"(@@ERR|\berror\b|\bfail(ed|ure)?\b|panic|guru meditation|abort\(\)|assert|brownout|"
                    r"backtrace|task_wdt|stack overflow|esp_wifi_80211_tx|E \(\d+\))", re.I)


def write_png(path, w, h, rgb):
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


class ShotAssembler:
    """Reassembles @@SHOT begin / SHOTA / SHOTD... / @@SHOT end into an RGB image."""
    def __init__(self):
        self.reset()

    def reset(self):
        self.w = self.h = 0
        self.fb = None
        self.area = None
        self.crc = 0
        self.nbytes = 0
        self.active = False
        self.done = None   # ("ok", rgb) | ("fail", reason)

    def feed(self, line):
        p = line.split()
        if line.startswith("@@SHOT fail"):
            self.done = ("fail", " ".join(p[2:]))
            self.active = False
        elif line.startswith("@@SHOT begin"):
            self.reset()
            self.w, self.h = int(p[3]), int(p[4])
            self.fb = bytearray(self.w * self.h * 3)
            self.active = True
        elif line.startswith("@@SHOTA") and self.active:
            x, y, w, h, total = map(int, p[1:6])
            self.area = (x, y, w, h)
        elif line.startswith("@@SHOTD") and self.active and self.area:
            off = int(p[1])
            data = base64.b64decode(p[2])
            self.crc = zlib.crc32(data, self.crc) & 0xFFFFFFFF
            self.nbytes += len(data)
            x, y, w, h = self.area
            for i in range(0, len(data) - 1, 2):
                idx = (off + i) // 2
                px, py = x + idx % w, y + idx // w
                if px >= self.w or py >= self.h:
                    continue
                v = data[i] | (data[i + 1] << 8)   # RGB565 little-endian (LVGL native)
                r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
                o = (py * self.w + px) * 3
                self.fb[o:o + 3] = bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
        elif line.startswith("@@SHOT end") and self.active:
            self.active = False
            nbytes, crc = int(p[3]), int(p[4], 16)
            if nbytes != self.nbytes or crc != self.crc:
                self.done = ("fail", f"corrupt transfer: got {self.nbytes}B crc {self.crc:08x}, badge sent {nbytes}B crc {crc:08x}")
            else:
                self.done = ("ok", bytes(self.fb))


class SerialTransport:
    def __init__(self, port, baud):
        import serial  # pip install pyserial
        self.s = serial.Serial(port, baud, timeout=0.05)
        self.buf = b""

    def write_line(self, text):
        self.s.write((text + "\n").encode())

    def read_lines(self):
        self.buf += self.s.read(4096)
        out = []
        while b"\n" in self.buf:
            ln, self.buf = self.buf.split(b"\n", 1)
            out.append(ln.decode("utf-8", "replace").rstrip("\r"))
        return out


class Bench:
    def __init__(self, transport, outdir, webcam_cmd=None):
        self.t = transport
        self.out = outdir
        os.makedirs(outdir, exist_ok=True)
        self.t0 = time.monotonic()
        self.log = open(os.path.join(outdir, "serial.log"), "w")
        self.events = open(os.path.join(outdir, "events.jsonl"), "w")
        self.errors = open(os.path.join(outdir, "errors.txt"), "w")
        self.webcam_cmd = webcam_cmd
        self.shot = ShotAssembler()
        self.states = []
        self.pending = []   # lines not yet consumed by an expect
        self.results = []
        self.n_errors = 0

    def now(self):
        return int((time.monotonic() - self.t0) * 1000)

    def pump(self, dur_ms=0):
        end = time.monotonic() + dur_ms / 1000.0
        while True:
            for ln in self.t.read_lines():
                self.on_line(ln)
            if time.monotonic() >= end:
                break

    def on_line(self, ln):
        h = self.now()
        self.log.write(f"{h:8d} {ln}\n")
        self.log.flush()
        if ln.startswith("@@SHOT"):
            self.shot.feed(ln)
            return
        rec = {"host_ms": h, "line": ln}
        if ln.startswith("@@"):
            m = re.match(r"@@(\w+) (\d+) ?(.*)", ln)
            if m:
                rec.update(kind=m.group(1), badge_ms=int(m.group(2)), msg=m.group(3))
                if m.group(1) == "STATE":
                    try:
                        self.states.append(json.loads(m.group(3)))
                    except ValueError:
                        pass
            self.events.write(json.dumps(rec) + "\n")
            self.events.flush()
        if ERR_RE.search(ln):
            self.n_errors += 1
            self.errors.write(f"{h:8d} {ln}\n")
            self.errors.flush()
        self.pending.append(ln)

    def step(self, line):
        parts = line.split()
        cmd = parts[0].lower()
        ok, note = True, ""
        if cmd in ("press", "hold", "tap"):
            self.t.write_line("@" + line)
            self.pump(150)
            self.pump(int(parts[-1]) if cmd == "hold" and parts[-1].isdigit() else 0)
        elif cmd == "wait":
            self.pump(int(parts[1]))
        elif cmd == "raw":
            self.t.write_line(line[len("raw"):].strip())
            self.pump(200)
        elif cmd == "state":
            n = len(self.states)
            self.t.write_line("@state")
            ok = self._wait(lambda: len(self.states) > n, 3000)
            note = json.dumps(self.states[-1]) if ok else "no @@STATE reply"
        elif cmd == "shot":
            name = parts[1] if len(parts) > 1 else "shot"
            self.shot.reset()
            self.t.write_line("@shot")
            ok = self._wait(lambda: self.shot.done is not None, 90000)
            if ok and self.shot.done[0] == "ok":
                path = os.path.join(self.out, name + ".png")
                write_png(path, self.shot.w, self.shot.h, self.shot.done[1])
                note = path
            else:
                ok, note = False, self.shot.done[1] if self.shot.done else "timeout waiting for screenshot"
        elif cmd == "still":
            if not self.webcam_cmd:
                ok, note = False, "no --webcam-cmd configured (webcam ticket 9483826b not wired yet)"
            else:
                path = os.path.join(self.out, (parts[1] if len(parts) > 1 else "still") + ".png")
                r = subprocess.run(self.webcam_cmd.replace("{out}", path), shell=True, capture_output=True, text=True)
                ok, note = r.returncode == 0, path if r.returncode == 0 else r.stderr.strip()[:200]
        elif cmd == "expect":
            rx = re.compile(parts[1])
            tmo = int(parts[2]) if len(parts) > 2 else 3000
            hit = []
            def seen():
                for ln in self.pending:
                    if rx.search(ln):
                        hit.append(ln); return True
                return False
            ok = self._wait(seen, tmo)
            note = hit[0] if ok else f"no line matching /{parts[1]}/ within {tmo}ms"
        else:
            ok, note = False, f"unknown step '{cmd}'"
        self.results.append({"step": line, "ok": ok, "note": note, "host_ms": self.now()})
        print(f"[{'ok' if ok else 'FAIL'}] {line}" + (f"  -> {note}" if note else ""))
        return ok

    def _wait(self, pred, tmo_ms):
        end = time.monotonic() + tmo_ms / 1000.0
        while time.monotonic() < end:
            self.pump(20)
            if pred():
                return True
        return pred()

    def run(self, steps):
        self.t.write_line("@ping")
        if not self._wait(lambda: any("@@PONG" in l for l in self.pending), 4000):
            print("FAIL: badge did not answer @ping - is the debug firmware flashed and the port right?")
            self.results.append({"step": "@ping", "ok": False, "note": "no PONG", "host_ms": self.now()})
            return False
        self.pending.clear()
        all_ok = True
        for s in steps:
            all_ok &= self.step(s)
        self.pump(500)
        summary = {"all_ok": all_ok, "n_error_lines": self.n_errors, "steps": self.results}
        with open(os.path.join(self.out, "result.json"), "w") as f:
            json.dump(summary, f, indent=2)
        print(f"done: all_ok={all_ok} error_lines={self.n_errors} out={self.out}")
        return all_ok


def load_script(path):
    return [l.strip() for l in open(path) if l.strip() and not l.strip().startswith("#")]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("script")
    ap.add_argument("--port", required=True, help="e.g. /dev/cu.usbmodem1101 or COM7 - a BENCH badge")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--out", default=None)
    ap.add_argument("--webcam-cmd", default=None, help="shell cmd that writes a still to '{out}'")
    a = ap.parse_args()
    out = a.out or time.strftime("bench_%Y%m%d_%H%M%S")
    ok = Bench(SerialTransport(a.port, a.baud), out, a.webcam_cmd).run(load_script(a.script))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
