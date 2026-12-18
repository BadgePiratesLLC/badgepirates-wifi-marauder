// Host test for include/debug/bp_debug_core.h:  g++ -std=c++17 -Iinclude tests/host/test_bp_debug_core.cpp && ./a.out
#include <cstdio>
#include <string>
#include "debug/bp_debug_core.h"
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
int main() {
  BpCmd c = bpParse("@press A");     CHECK(c.type == BPC_PRESS && c.target == BPT_A && c.ms == 0);
  c = bpParse("press back 250\r\n"); CHECK(c.type == BPC_PRESS && c.target == BPT_B && c.ms == 250);
  c = bpParse("@PRESS up");          CHECK(c.type == BPC_PRESS && c.target == BPT_UP);
  c = bpParse("@press knob");        CHECK(c.type == BPC_PRESS && c.target == BPT_SEL);
  c = bpParse("@hold A 1500ms");     CHECK(c.type == BPC_HOLD && c.target == BPT_A && c.ms == 1500);
  c = bpParse("@hold BOOT");         CHECK(c.type == BPC_HOLD && c.ms == 1000);
  c = bpParse("@hold UP 100");       CHECK(c.type == BPC_BAD);   // encoder can't be held
  c = bpParse("@hold A 0");          CHECK(c.type == BPC_BAD);
  c = bpParse("@hold A 999999");     CHECK(c.type == BPC_BAD);
  c = bpParse("@tap 120 80");        CHECK(c.type == BPC_TAP && c.x == 120 && c.y == 80);
  c = bpParse("@tap 10 -5");         CHECK(c.type == BPC_BAD);
  c = bpParse("@press Z");           CHECK(c.type == BPC_BAD);
  c = bpParse("@press A abc");       CHECK(c.type == BPC_BAD);
  c = bpParse("@state");             CHECK(c.type == BPC_STATE);
  c = bpParse("@screenshot");        CHECK(c.type == BPC_SHOT);
  c = bpParse("@");                  CHECK(c.type == BPC_NONE);
  c = bpParse("@frobnicate 1");      CHECK(c.type == BPC_BAD);
  c = bpParse("@press A A A A A A A A A A A A A A A A A A A A A A A A A A A A A A A A A A"); CHECK(c.type == BPC_BAD);
  char out[64];
  bpBase64((const uint8_t*)"", 0, out);       CHECK(std::string(out) == "");
  bpBase64((const uint8_t*)"f", 1, out);      CHECK(std::string(out) == "Zg==");
  bpBase64((const uint8_t*)"fo", 2, out);     CHECK(std::string(out) == "Zm8=");
  bpBase64((const uint8_t*)"foobar", 6, out); CHECK(std::string(out) == "Zm9vYmFy");
  // zlib.crc32(b"123456789") == 0xCBF43926 ; incremental must match one-shot
  CHECK(bpCrc32(0, (const uint8_t*)"123456789", 9) == 0xCBF43926u);
  CHECK(bpCrc32(bpCrc32(0, (const uint8_t*)"1234", 4), (const uint8_t*)"56789", 5) == 0xCBF43926u);
  printf(fails ? "FAILED\n" : "all ok\n");
  return fails != 0;
}
