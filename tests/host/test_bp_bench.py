"""Host test for tools/bench/bp_bench.py using a fake badge (no hardware).
Run: python3 tests/host/test_bp_bench.py"""
import base64, json, os, struct, sys, tempfile, zlib
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "bench"))
import bp_bench


class FakeBadge:
    """Answers the @-protocol like the firmware; screen is 8x4 solid red/green halves in 2 flush areas."""
    def __init__(self, corrupt=False, lvgl=True):
        self.out, self.corrupt, self.lvgl = [], corrupt, lvgl

    def write_line(self, t):
        c = t.strip()
        if c == "@ping": self.out.append("@@PONG 100")
        elif c.startswith("@press") or c.startswith("@tap") or c.startswith("@hold"):
            self.out.append(f"@@ACK 110 {c[1:]}")
            self.out.append("@@EVT 111 BTN A down inj")
            self.out.append("@@ERR 130 idf E (130) wifi: esp_wifi_80211_tx failed")
        elif c == "@state":
            self.out.append('@@STATE 120 {"screen":"Settings","scan_mode":0,"heap":1000}')
        elif c == "@shot":
            if not self.lvgl:
                self.out.append("@@SHOT fail not-lvgl 140"); return
            self.out.append("@@SHOT begin 140 8 4 rgb565le")
            crc, n = 0, 0
            for (x, y, v) in ((0, 0, 0xF800), (0, 2, 0x07E0)):   # red top half, green bottom half
                data = struct.pack("<H", v) * 16
                self.out.append(f"@@SHOTA {x} {y} 8 2 {len(data)}")
                for off in range(0, len(data), 8):
                    ch = data[off:off + 8]
                    self.out.append(f"@@SHOTD {off} {base64.b64encode(ch).decode()}")
                    crc = zlib.crc32(ch, crc) & 0xFFFFFFFF; n += len(ch)
            if self.corrupt: crc ^= 1
            self.out.append(f"@@SHOT end 150 {n} {crc:08x}")
        else:
            self.out.append("E (200) cli: unknown command")

    def read_lines(self):
        o, self.out = self.out, []
        return o


def run(badge, steps):
    d = tempfile.mkdtemp()
    ok = bp_bench.Bench(badge, d).run(steps)
    return ok, d


ok, d = run(FakeBadge(), ["press A", "state", "shot s1", "expect @@ERR 500", "raw nope", "wait 50"])
assert ok, open(os.path.join(d, "result.json")).read()
png = open(os.path.join(d, "s1.png"), "rb").read()
assert png[:8] == b"\x89PNG\r\n\x1a\n"
# decode our own PNG: top row red, bottom row green
raw = zlib.decompress(png[png.index(b"IDAT") + 4:png.index(b"IEND") - 8])
assert raw[1:4] == bytes((255, 0, 0)), raw[1:4]
assert raw[(1 + 8 * 3) * 3 + 1: (1 + 8 * 3) * 3 + 4] == bytes((0, 255, 0))
assert "esp_wifi_80211_tx" in open(os.path.join(d, "errors.txt")).read()
assert json.load(open(os.path.join(d, "result.json")))["all_ok"]

ok, d = run(FakeBadge(corrupt=True), ["shot bad"])
assert not ok and not os.path.exists(os.path.join(d, "bad.png"))
ok, d = run(FakeBadge(lvgl=False), ["shot x"])
assert not ok
ok, d = run(FakeBadge(), ["still cam"])
assert not ok   # no webcam configured -> honest failure, not silent skip
print("all ok")
