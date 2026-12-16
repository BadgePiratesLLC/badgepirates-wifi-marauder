#pragma once
// Serial debug hooks - pure core (Nexus 51bc8ad9).
//
// No Arduino/LVGL dependency on purpose: the command parser, base64 and CRC
// below are compiled by tests/host/test_bp_debug_core.cpp on the dev machine.
// Everything that touches hardware lives in src/debug/bp_debug.cpp and is only
// built when BP_DEBUG_HOOKS is defined (env:bsideskc-badge-cc14-debug).
//
// Wire protocol (host -> badge): one line per command, always starting with
// '@' so upstream Marauder's own CLI (which also reads Serial) never sees it:
//     @press A|B|BOOT|UP|DOWN|SEL [ms]   tap a button / encoder action
//     @hold  A|B|BOOT [ms]               hold a button down for ms
//     @tap   X Y [ms]                    touch at badge_menu coordinates
//     @state                             one-line JSON snapshot
//     @shot                              LVGL framebuffer dump
//     @ping                              liveness check
//     @help
// Badge -> host: machine lines start with "@@" (EVT/ACK/ERR/STATE/SHOT...);
// everything else on the port is Marauder's own output, left untouched.

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

enum BpCmdType : uint8_t {
  BPC_NONE = 0, BPC_PRESS, BPC_HOLD, BPC_TAP, BPC_STATE, BPC_SHOT, BPC_PING, BPC_HELP, BPC_BAD
};

enum BpTarget : uint8_t {
  BPT_NONE = 0,
  BPT_A,      // ENTER button (GPIO38, Marauder C_BTN)
  BPT_B,      // BACK  button (GPIO39, Marauder D_BTN)
  BPT_BOOT,   // BOOT  button (GPIO0)
  BPT_UP,     // encoder CCW
  BPT_DOWN,   // encoder CW
  BPT_SEL     // encoder push
};

struct BpCmd {
  BpCmdType type = BPC_NONE;
  BpTarget target = BPT_NONE;
  uint32_t ms = 0;     // 0 = use default
  int x = 0, y = 0;    // @tap
};

static const uint32_t BP_DEFAULT_PRESS_MS = 120;  // > BOOT's 50ms debounce
static const uint32_t BP_MAX_HOLD_MS = 60000;

static inline const char* bpTargetName(BpTarget t) {
  switch (t) {
    case BPT_A: return "A"; case BPT_B: return "B"; case BPT_BOOT: return "BOOT";
    case BPT_UP: return "UP"; case BPT_DOWN: return "DOWN"; case BPT_SEL: return "SEL";
    default: return "?";
  }
}

static inline BpTarget bpParseTarget(const char* s) {
  char u[8]; size_t i = 0;
  for (; s[i] && i < sizeof(u) - 1; i++) u[i] = (char)toupper((unsigned char)s[i]);
  u[i] = 0;
  if (s[i]) return BPT_NONE;  // too long
  if (!strcmp(u, "A") || !strcmp(u, "ENTER")) return BPT_A;
  if (!strcmp(u, "B") || !strcmp(u, "BACK")) return BPT_B;
  if (!strcmp(u, "BOOT")) return BPT_BOOT;
  if (!strcmp(u, "UP")) return BPT_UP;
  if (!strcmp(u, "DOWN")) return BPT_DOWN;
  if (!strcmp(u, "SEL") || !strcmp(u, "SELECT") || !strcmp(u, "KNOB")) return BPT_SEL;
  return BPT_NONE;
}

static inline bool bpParseUint(const char* s, uint32_t* out) {
  if (!s || !*s) return false;
  char* end = nullptr;
  unsigned long v = strtoul(s, &end, 10);
  if (*end || v > 0x7fffffffUL) return false;
  *out = (uint32_t)v;
  return true;
}

// Parses one command line (leading '@' optional, trailing CR/LF tolerated).
// Returns BPC_BAD for an unrecognised/malformed command, BPC_NONE for blank.
static inline BpCmd bpParse(const char* line) {
  BpCmd c;
  char buf[64];
  while (*line == '@' || *line == ' ') line++;
  size_t n = strlen(line);
  while (n && (line[n-1] == '\r' || line[n-1] == '\n' || line[n-1] == ' ')) n--;
  if (n == 0) return c;
  if (n >= sizeof(buf)) { c.type = BPC_BAD; return c; }
  memcpy(buf, line, n); buf[n] = 0;

  char* tok[5]; int nt = 0;
  for (char* p = strtok(buf, " \t"); p && nt < 5; p = strtok(nullptr, " \t")) tok[nt++] = p;
  if (nt == 0) return c;
  for (char* p = tok[0]; *p; p++) *p = (char)tolower((unsigned char)*p);

  c.type = BPC_BAD;
  if (!strcmp(tok[0], "state") && nt == 1) c.type = BPC_STATE;
  else if (!strcmp(tok[0], "shot") && nt == 1) c.type = BPC_SHOT;
  else if (!strcmp(tok[0], "screenshot") && nt == 1) c.type = BPC_SHOT;
  else if (!strcmp(tok[0], "ping") && nt == 1) c.type = BPC_PING;
  else if (!strcmp(tok[0], "help") && nt == 1) c.type = BPC_HELP;
  else if (!strcmp(tok[0], "press") && (nt == 2 || nt == 3)) {
    c.target = bpParseTarget(tok[1]);
    if (c.target == BPT_NONE) return c;
    if (nt == 3 && !bpParseUint(tok[2], &c.ms)) return c;
    if (c.ms > BP_MAX_HOLD_MS) return c;
    c.type = BPC_PRESS;
  }
  else if (!strcmp(tok[0], "hold") && (nt == 2 || nt == 3)) {
    c.target = bpParseTarget(tok[1]);
    // hold only makes sense for real buttons; encoder actions are momentary
    if (c.target != BPT_A && c.target != BPT_B && c.target != BPT_BOOT) return c;
    if (nt == 3) {
      // accept "1500" or "1500ms"
      size_t l = strlen(tok[2]);
      if (l > 2 && !strcmp(tok[2] + l - 2, "ms")) tok[2][l - 2] = 0;
      if (!bpParseUint(tok[2], &c.ms)) return c;
    } else c.ms = 1000;
    if (c.ms == 0 || c.ms > BP_MAX_HOLD_MS) return c;
    c.type = BPC_HOLD;
  }
  else if (!strcmp(tok[0], "tap") && (nt == 3 || nt == 4)) {
    uint32_t x, y;
    if (!bpParseUint(tok[1], &x) || !bpParseUint(tok[2], &y) || x > 4095 || y > 4095) return c;
    c.x = (int)x; c.y = (int)y;
    if (nt == 4 && !bpParseUint(tok[3], &c.ms)) return c;
    if (c.ms > BP_MAX_HOLD_MS) return c;
    c.type = BPC_TAP;
  }
  return c;
}

// ---- base64 (RFC 4648, padded). out needs 4*ceil(n/3)+1 bytes. ----
static inline size_t bpBase64(const uint8_t* in, size_t n, char* out) {
  static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)in[i] << 16;
    if (i + 1 < n) v |= (uint32_t)in[i+1] << 8;
    if (i + 2 < n) v |= in[i+2];
    out[o++] = T[(v >> 18) & 63];
    out[o++] = T[(v >> 12) & 63];
    out[o++] = (i + 1 < n) ? T[(v >> 6) & 63] : '=';
    out[o++] = (i + 2 < n) ? T[v & 63] : '=';
  }
  out[o] = 0;
  return o;
}

// ---- CRC32 (IEEE, same as zlib.crc32) - incremental: feed previous result back in ----
static inline uint32_t bpCrc32(uint32_t crc, const uint8_t* d, size_t n) {
  crc = ~crc;
  while (n--) {
    crc ^= *d++;
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
