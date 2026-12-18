// Serial debug hooks (Nexus 51bc8ad9). See include/debug/bp_debug_core.h for
// the protocol. Compiled only with -DBP_DEBUG_HOOKS.
#include "configs.h"
#ifdef BP_DEBUG_HOOKS

#include <stdarg.h>
#include <esp_system.h>
#include <esp_log.h>
#include "debug/bp_debug.h"
#include "debug/bp_debug_core.h"
#include "bsideskc_pins.h"
#include "badge_nav.h"
#include "MenuFunctions.h"
#ifdef HAS_SCREEN
#include <lvgl.h>
#include "hardware/badge_menu.h"
#endif

extern WiFiScan wifi_scan_obj;

// ---------- injected button state ----------
struct VBtn { uint8_t pin; const char* name; bool held; uint32_t releaseAt; bool lastLevelLow; };
static VBtn s_btn[] = {
  { BTN_ENTER, "A",    false, 0, false },
  { BTN_BACK,  "B",    false, 0, false },
  { BTN_BOOT,  "BOOT", false, 0, false },
};
static VBtn* btnForTarget(BpTarget t) {
  switch (t) { case BPT_A: return &s_btn[0]; case BPT_B: return &s_btn[1]; case BPT_BOOT: return &s_btn[2]; default: return nullptr; }
}

// ---------- injected encoder / touch state ----------
static volatile bool s_encInj[3] = {false, false, false};
static bool s_touchActive = false; static int s_touchX = 0, s_touchY = 0; static uint32_t s_touchUntil = 0;
static bool s_touchLogged = false;

// ---------- screenshot state ----------
static bool s_shotArmed = false; static uint32_t s_shotCrc = 0; static uint32_t s_shotBytes = 0;
static uint32_t s_shotDeadline = 0;

// ---------- state-change tracking ----------
static const char* s_lastTitle = nullptr; static int s_lastScan = -1; static bool s_lastOwns = false;
static uint32_t s_lastHeapLog = 0; static uint32_t s_minHeap = 0xFFFFFFFF;
static char s_lastErr[96] = "";

static char s_line[64]; static size_t s_lineLen = 0;

static void vlogLine(const char* tag, const char* fmt, va_list ap) {
  char msg[160];
  vsnprintf(msg, sizeof(msg), fmt, ap);
  Serial.printf("@@%s %lu %s\n", tag, (unsigned long)millis(), msg);
}
void bpDebugEvent(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vlogLine("EVT", fmt, ap); va_end(ap); }
void bpDebugError(const char* src, const char* fmt, ...) {
  char msg[96]; va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof(msg), fmt, ap); va_end(ap);
  snprintf(s_lastErr, sizeof(s_lastErr), "%s: %s", src, msg);
  Serial.printf("@@ERR %lu %s %s\n", (unsigned long)millis(), src, msg);
}

// ESP-IDF/Arduino log lines (E-level) mirrored as @@ERR so the host can grep them.
// Original output still goes to the UART unchanged.
static int bpLogVprintf(const char* fmt, va_list ap) {
  va_list ap2; va_copy(ap2, ap);
  char buf[160]; int n = vsnprintf(buf, sizeof(buf), fmt, ap2); va_end(ap2);
  int r = vprintf(fmt, ap);
  // IDF format: "E (1234) tag: text"
  if (n > 2 && buf[0] == 'E' && buf[1] == ' ') {
    for (char* p = buf; *p; p++) if (*p == '\n' || *p == '\r') *p = 0;
    snprintf(s_lastErr, sizeof(s_lastErr), "%s", buf);
    Serial.printf("\n@@ERR %lu idf %s\n", (unsigned long)millis(), buf);
  }
  return r;
}

// ---------- digitalRead interposer (linker --wrap, see platformio.ini) ----------
// Covers upstream Switches (A/B) and button_handler (BOOT) without editing
// either: every digitalRead() of a badge button pin goes through here, so this
// is also where physical presses get their timestamped log line.
extern "C" int __real_digitalRead(uint8_t pin);
extern "C" int __wrap_digitalRead(uint8_t pin) {
  for (auto& b : s_btn) {
    if (b.pin != pin) continue;
    bool low = b.held || (__real_digitalRead(pin) == LOW);
    if (low != b.lastLevelLow) {
      b.lastLevelLow = low;
      bpDebugEvent("BTN %s %s %s", b.name, low ? "down" : "up", b.held ? "inj" : "phys");
    }
    return low ? LOW : HIGH;
  }
  return __real_digitalRead(pin);
}

bool bpDbgEncoder(int kind, bool real) {
  static const char* N[3] = {"UP", "DOWN", "SEL"};
  bool inj = s_encInj[kind]; s_encInj[kind] = false;
  if (real) bpDebugEvent("ENC %s phys", N[kind]);
  if (inj)  bpDebugEvent("ENC %s inj", N[kind]);
  return real || inj;
}

bool bpDbgTouch(uint16_t* x, uint16_t* y, bool realTouched) {
  if (s_touchActive) {
    if (!s_touchLogged) { s_touchLogged = true; bpDebugEvent("TOUCH down %d,%d inj", s_touchX, s_touchY); }
    *x = (uint16_t)s_touchX; *y = (uint16_t)s_touchY;
    return true;
  }
  return realTouched;
}

// ---------- screenshot (LVGL only; partial-render chunks streamed) ----------
void bpDbgShotFlush(int x1, int y1, int w, int h, const uint8_t* px) {
  if (!s_shotArmed) return;
  size_t total = (size_t)w * h * 2;
  Serial.printf("@@SHOTA %d %d %d %d %u\n", x1, y1, w, h, (unsigned)total);
  const size_t CH = 96;  // raw bytes per line -> 128 base64 chars
  char b64[4 * ((CH + 2) / 3) + 1];
  for (size_t off = 0; off < total; off += CH) {
    size_t n = (total - off < CH) ? (total - off) : CH;
    bpBase64(px + off, n, b64);
    Serial.printf("@@SHOTD %u %s\n", (unsigned)off, b64);
    Serial.flush();  // setTxTimeoutMs(0) in setup() drops bytes if the FIFO is full
    s_shotCrc = bpCrc32(s_shotCrc, px + off, n);
    s_shotBytes += (uint32_t)n;
  }
}

static void startShot() {
#ifdef HAS_SCREEN
  if (!badgeMenuOwnsScreen() || !lv_display_get_default()) {
    bpDebugError("shot", "screen not LVGL-owned (scan/attack screen is drawn by upstream TFT_eSPI) - use the webcam");
    Serial.printf("@@SHOT fail not-lvgl %lu\n", (unsigned long)millis());
    return;
  }
  s_shotArmed = true; s_shotCrc = 0; s_shotBytes = 0;
  Serial.printf("@@SHOT begin %lu %d %d rgb565le\n", (unsigned long)millis(), (int)lv_display_get_horizontal_resolution(nullptr), (int)lv_display_get_vertical_resolution(nullptr));
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
  s_shotArmed = false;
  Serial.printf("@@SHOT end %lu %u %08lx\n", (unsigned long)millis(), (unsigned)s_shotBytes, (unsigned long)s_shotCrc);
#else
  Serial.printf("@@SHOT fail no-screen %lu\n", (unsigned long)millis());
#endif
}

static void emitState() {
  const char* title = badgeNavCurrentTitle();
  Serial.printf("@@STATE %lu {\"screen\":\"%s\",\"lvgl_owns\":%s,\"scan_mode\":%d,\"heap\":%u,\"min_heap\":%u,\"last_err\":\"%s\"}\n",
    (unsigned long)millis(), title ? title : "", 
#ifdef HAS_SCREEN
    badgeMenuOwnsScreen() ? "true" : "false",
#else
    "false",
#endif
    (int)wifi_scan_obj.currentScanMode, (unsigned)ESP.getFreeHeap(), (unsigned)s_minHeap, s_lastErr);
}

static void runCmd(const BpCmd& c, const char* raw) {
  uint32_t now = millis();
  switch (c.type) {
    case BPC_PRESS: case BPC_HOLD: {
      if (VBtn* b = btnForTarget(c.target)) {
        uint32_t ms = c.ms ? c.ms : BP_DEFAULT_PRESS_MS;
        b->held = true; b->releaseAt = now + ms;
        Serial.printf("@@ACK %lu %s\n", (unsigned long)now, raw);
      } else if (c.type == BPC_PRESS) {
        int k = (c.target == BPT_UP) ? 0 : (c.target == BPT_DOWN) ? 1 : 2;
        s_encInj[k] = true;
        Serial.printf("@@ACK %lu %s\n", (unsigned long)now, raw);
      }
      break;
    }
    case BPC_TAP:
      s_touchActive = true; s_touchLogged = false; s_touchX = c.x; s_touchY = c.y;
      s_touchUntil = now + (c.ms ? c.ms : BP_DEFAULT_PRESS_MS);
      Serial.printf("@@ACK %lu %s\n", (unsigned long)now, raw);
      break;
    case BPC_STATE: emitState(); break;
    case BPC_SHOT: Serial.printf("@@ACK %lu %s\n", (unsigned long)now, raw); startShot(); break;
    case BPC_PING: Serial.printf("@@PONG %lu\n", (unsigned long)now); break;
    case BPC_HELP:
      Serial.println(F("@@HELP press A|B|BOOT|UP|DOWN|SEL [ms] | hold A|B|BOOT ms | tap X Y [ms] | state | shot | ping"));
      break;
    default:
      Serial.printf("@@NAK %lu %s\n", (unsigned long)now, raw);
  }
}

static void pollSerial() {
  // Only consume a line if it begins with '@' - anything else belongs to
  // upstream's CLI (cli_obj.main(), called right after us in loop()).
  while (Serial.available()) {
    if (s_lineLen == 0 && Serial.peek() != '@') return;
    int ch = Serial.read();
    if (ch < 0) return;
    if (ch == '\n' || ch == '\r') {
      if (s_lineLen) {
        s_line[s_lineLen] = 0;
        BpCmd c = bpParse(s_line);
        runCmd(c, s_line + 1);
        s_lineLen = 0;
      }
      continue;
    }
    if (s_lineLen < sizeof(s_line) - 1) s_line[s_lineLen++] = (char)ch;
    else { s_lineLen = 0; Serial.printf("@@NAK %lu line-too-long\n", (unsigned long)millis()); }
  }
}

void bpDebugInit() {
  esp_log_set_vprintf(bpLogVprintf);
  esp_log_level_set("*", ESP_LOG_ERROR);  // surface IDF-side errors; CORE_DEBUG_LEVEL=0 hides them otherwise
  bpDebugEvent("BOOT hooks=on reset_reason=%d free_heap=%u", (int)esp_reset_reason(), (unsigned)ESP.getFreeHeap());
  Serial.println(F("@@READY bp_debug v1 - send @help"));
}

void bpDebugPoll() {
  pollSerial();
  uint32_t now = millis();
  for (auto& b : s_btn) {
    if (b.held && (int32_t)(now - b.releaseAt) >= 0) b.held = false;
  }
  if (s_touchActive && (int32_t)(now - s_touchUntil) >= 0) {
    s_touchActive = false;
    // leave one more poll with touch-down still reported? TapDetector sees
    // !touched next frame and fires the tap - that IS the touch-up.
    bpDebugEvent("TOUCH up %d,%d inj", s_touchX, s_touchY);
  }
  // Make sure Switches/boot-poll actually observe a release (they only call
  // digitalRead while polling; this logs the edge even if nobody read it).
  for (auto& b : s_btn) (void)__wrap_digitalRead(b.pin);

  // Screen / state changes
  const char* t = badgeNavCurrentTitle();
  if (t != s_lastTitle) { s_lastTitle = t; bpDebugEvent("SCREEN title=%s", t ? t : ""); }
  int sm = (int)wifi_scan_obj.currentScanMode;
  if (sm != s_lastScan) { bpDebugEvent("SCAN mode %d -> %d", s_lastScan, sm); s_lastScan = sm; }
#ifdef HAS_SCREEN
  bool owns = badgeMenuOwnsScreen();
  if (owns != s_lastOwns) { s_lastOwns = owns; bpDebugEvent("OWNER %s", owns ? "lvgl-menu" : "upstream-screen"); }
#endif
  uint32_t heap = ESP.getFreeHeap();
  if (heap < s_minHeap) s_minHeap = heap;
  if (now - s_lastHeapLog > 5000) {
    s_lastHeapLog = now;
    bpDebugEvent("HEAP free=%u min=%u", (unsigned)heap, (unsigned)s_minHeap);
  }
}

#endif  // BP_DEBUG_HOOKS
