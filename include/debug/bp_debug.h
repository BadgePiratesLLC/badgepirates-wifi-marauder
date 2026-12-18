#pragma once
// Serial debug hooks for agent-driven bench testing (Nexus 51bc8ad9).
// Entire module compiles to nothing unless BP_DEBUG_HOOKS is defined, which
// only env:bsideskc-badge-cc14-debug does - production/field builds are
// byte-identical to before. Protocol: see debug/bp_debug_core.h.
//
// SAFETY: this lets anything on the USB serial port press the badge's
// buttons. Flash it to BENCH badges only, never a badge someone carries.

#ifdef BP_DEBUG_HOOKS
#include <Arduino.h>

void bpDebugInit();            // end of setup()
void bpDebugPoll();            // top of loop(), before cli_obj.main()

// Log a timestamped event line ("@@EVT <ms> <what>"). printf-style.
void bpDebugEvent(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void bpDebugError(const char* src, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

// Encoder hooks: OR injected action into the real getters' result and log it.
bool bpDbgEncoder(int kind /*0=up 1=down 2=sel*/, bool real);
// Touch hook: returns true (and fills x,y) if an injected touch is active.
bool bpDbgTouch(uint16_t* x, uint16_t* y, bool realTouched);
// LVGL flush hook: streams the area when a @shot is armed.
void bpDbgShotFlush(int x1, int y1, int w, int h, const uint8_t* px565);
#else
#define bpDebugInit()  ((void)0)
#define bpDebugPoll()  ((void)0)
#endif
