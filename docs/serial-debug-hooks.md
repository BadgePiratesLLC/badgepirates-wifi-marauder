# Serial debug hooks (Nexus 51bc8ad9)

Lets an agent (or you) drive a **bench** badge over USB: press buttons, tap the
screen, read a timestamped event log, dump an LVGL screenshot.

> **Bench badges only.** The debug firmware lets anything on the serial port
> press the badge's buttons. Never flash it to a badge anyone carries.
> Production envs are untouched: `bsideskc-badge-cc14` has zero debug symbols
> (checked with `nm`).

## Build / flash

    pio run -e bsideskc-badge-cc14-debug -t upload --upload-port <port>

Compiled in by `-D BP_DEBUG_HOOKS`; `-Wl,--wrap=digitalRead` intercepts button
reads so upstream `Switches.cpp` is not edited.

## Commands (host -> badge, one line each, always start with `@`)

| Command | Effect |
|---|---|
| `@press A\|B\|BOOT [ms]` | tap a button (default 120 ms). A = ENTER (GPIO38), B = BACK (GPIO39) |
| `@press UP\|DOWN\|SEL` | encoder CCW / CW / knob push (one-shot) |
| `@hold A\|B\|BOOT ms` | hold down (e.g. `@hold BOOT 1200` for the long-press path) |
| `@tap X Y [ms]` | touch at badge_menu coordinates (LVGL menu screens only) |
| `@state` | `@@STATE` JSON: nav title, LVGL ownership, scan mode, heap, last error |
| `@shot` | LVGL screenshot, streamed as base64 chunks with a CRC |
| `@ping`, `@help` | liveness / usage |

Lines not starting with `@` still go to Marauder's own CLI.

## Badge -> host (`@@` lines; everything else is Marauder's normal output)

`@@EVT <ms> ...` button/encoder/touch edges (physical **and** injected, tagged
`phys`/`inj`), `SCREEN` title changes, `SCAN` mode changes, `OWNER`
(lvgl-menu vs upstream-screen), `HEAP` every 5 s. `@@ERR <ms> ...` any
ESP-IDF `E`-level log (IDF log level is forced to ERROR in this build) and
explicit errors. `@@ACK/@@NAK/@@PONG/@@STATE/@@SHOT*` are command replies.

## Host driver

    pip install pyserial
    python3 tools/bench/bp_bench.py tools/bench/scripts/marauder_error_repro.txt --port /dev/cu.usbmodemXXXX

Writes `serial.log` (host-timestamped), `events.jsonl`, `errors.txt` (all
`@@ERR` + error-shaped Marauder output), `shot` PNGs, `result.json`.
`still NAME` calls `--webcam-cmd` (placeholder until bench webcam 9483826b lands).

## Known limits

* **Screenshot is LVGL-only.** Upstream Marauder scan/attack screens are drawn
  straight through TFT_eSPI, which has no readback here, so `@shot` answers
  `fail not-lvgl` there; use the webcam for those.
* `@tap` feeds `TapDetector` (badge_menu screens). Upstream's own touch
  screens call `Display::updateTouch()` directly and are not injectable;
  drive those with `@press`.
* 115200 baud: a full-frame `@shot` is roughly 20-30 s.
* Not yet exercised on real hardware - see the PR for status.

## Tests (no hardware)

    g++ -std=c++17 -Iinclude tests/host/test_bp_debug_core.cpp -o /tmp/t && /tmp/t
    python3 tests/host/test_bp_bench.py
