// BSidesKC Badge - ESP32Marauder Port
// Phase 2: Display & Input — uses DisplayAdapter for badge-specific backlight

#include <Arduino.h>
#include <rom/rtc.h>
#include "configs.h"  // our shim → marauder_config.h

// Pull in upstream Marauder headers
#include "WiFiScan.h"
#include "CommandLine.h"
#include "Buffer.h"
#include "settings.h"
#include "EvilPortal.h"
#include "LedInterface.h"
#include "lang_var.h"

#ifdef HAS_SCREEN
  #include "Display.h"
  #include "MenuFunctions.h"
  #include "hardware/display_adapter.h"
  #include "hardware/splash_screen.h"
#endif

#ifdef HAS_SD
  #include "SDInterface.h"
#endif

#ifdef HAS_GPS
  #include "GpsInterface.h"
#endif

#ifdef HAS_BATTERY
  #include "BatteryInterface.h"
#endif

#ifdef HAS_BUTTONS
  #include "Switches.h"
  #include "hardware/button_handler.h"
#endif

#include "hardware/encoder_handler.h"
#include "debug/bp_debug.h"
#include "hardware/buzzer.h"
#include "hardware/battery_monitor.h"
#include "hardware/input_test.h"
#include "hardware/wifi_scan_test.h"
#include "hardware/led_feedback.h"
#ifdef HAS_SCREEN
  #include "hardware/badge_menu.h"
#endif
#include "hardware/power_manager.h"
#include "hardware/wifi_patch.h"

// ---- Upstream global objects (must match esp32_marauder.ino externs) ----
WiFiScan wifi_scan_obj;
EvilPortal evil_portal_obj;
Buffer buffer_obj;
Settings settings_obj;
CommandLine cli_obj;

#ifdef HAS_GPS
  GpsInterface gps_obj;
#endif

#ifdef HAS_BATTERY
  BatteryInterface battery_obj;
#endif

#ifdef HAS_SCREEN
  Display display_obj;
  MenuFunctions menu_function_obj;
#endif

#ifdef HAS_BUTTONS
  #if (C_BTN >= 0)
    Switches c_btn = Switches(C_BTN, 1000, C_PULL);
  #endif
  #if (D_BTN >= 0)
    Switches d_btn = Switches(D_BTN, 1000, D_PULL);
  #endif
#endif

#ifdef HAS_NEOPIXEL_LED
  LedInterface led_obj;
  Adafruit_NeoPixel strip = Adafruit_NeoPixel(Pixels, PIN, NEO_GRB + NEO_KHZ800);
#endif

// SD card uses dedicated SPI bus (MOSI:35, SCK:36, MISO:37, CS:47).
// HAS_CYD_TOUCH path in SDInterface::initSD() creates its own SPIClass
// using SD_SCK/SD_MISO/SD_MOSI/SD_CS pins — no external SPI object needed.
#ifdef HAS_SD
  SDInterface sd_obj;
#endif

// Note: PROGMEM on Arduino String is a no-op on ESP32, but kept for upstream compat
const String PROGMEM version_number = MARAUDER_VERSION;

// ---- Brightness functions (delegate to DisplayAdapter) ----
void brightnessInit() {
  #ifdef HAS_SCREEN
    badge_display.begin();
  #endif
}

void brightnessCycle() {
  #ifdef HAS_SCREEN
    badge_display.backlightCycle();
  #endif
}

uint8_t getBrightnessLevel() {
  #ifdef HAS_SCREEN
    return badge_display.backlightLevel();
  #else
    return 0;
  #endif
}

void brightnessSave(uint8_t level) {
  #ifdef HAS_SCREEN
    badge_display.backlightSet(level);
    badge_display.backlightSave();
  #endif
}

void backlightOn() {
  #ifdef HAS_SCREEN
    badge_display.backlightOn();
  #endif
}

void backlightOff() {
  #ifdef HAS_SCREEN
    badge_display.backlightOff();
  #endif
}

// ---- Touch Test Mode ----
// Hold BTN_ENTER during boot to enter touch test (draws dots + coords)
#if defined(HAS_CYD_TOUCH) && !defined(PRODUCTION_BUILD)
void runTouchTest() {
  display_obj.tft.fillScreen(TFT_BLACK);
  display_obj.tft.setTextColor(TFT_GREEN, TFT_BLACK);
  display_obj.tft.drawCentreString("Touch Test - tap screen", TFT_WIDTH / 2, 4, 2);
  display_obj.tft.drawCentreString("Hold BACK to exit", TFT_WIDTH / 2, TFT_HEIGHT - 20, 1);

  while (true) {
    uint16_t tx, ty;
    if (display_obj.updateTouch(&tx, &ty)) {
      display_obj.tft.fillCircle(tx, ty, 3, TFT_CYAN);
      // Show coords in top-right
      display_obj.tft.fillRect(TFT_WIDTH - 90, 0, 90, 16, TFT_BLACK);
      display_obj.tft.setCursor(TFT_WIDTH - 88, 4);
      display_obj.tft.setTextColor(TFT_YELLOW, TFT_BLACK);
      display_obj.tft.printf("%d,%d", tx, ty);
      Serial.printf("[Touch] x=%d y=%d\n", tx, ty);
    }
    if (digitalRead(D_BTN) == LOW) break; // BACK button exits
    delay(10);
  }
}
#endif

uint32_t currentTime = 0;

void setup() {
  // Status LED on GPIO 21 — blink immediately to confirm code execution
  pinMode(21, OUTPUT);
  for (int i = 0; i < 5; i++) {
    digitalWrite(21, HIGH); delay(100);
    digitalWrite(21, LOW);  delay(100);
  }

  Serial.begin(115200);
  delay(3000);
  #if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
  #endif
  Serial.flush();
  #ifdef HAS_PSRAM
    Serial.println(F("ERROR: HAS_PSRAM IS DEFINED!"));
  #endif

  disableCore0WDT();
  disableCore1WDT();

  randomSeed(esp_random());

  Serial.println(F("[BSidesKC] Booting ESP32 Marauder..."));

  #ifdef HAS_SCREEN
    pinMode(TFT_BL, OUTPUT);
  #endif
  backlightOff();

  #ifdef HAS_SCREEN
    digitalWrite(TFT_CS, HIGH);
  #endif

  #if defined(HAS_SD)
    pinMode(SD_CS, OUTPUT);
    delay(10);
    digitalWrite(SD_CS, HIGH);
    delay(10);
  #endif

  // PSRAM disabled — likely cause of RTC_SW_SYS_RST boot loop on ESP32-S3
  #ifdef HAS_PSRAM
    // if (!psramInit())
    //   Serial.println(F("PSRAM not available"));
  #endif

  #ifdef HAS_SIMPLEX_DISPLAY
    #ifdef HAS_SD
      if (!sd_obj.initSD())
        Serial.println(F("SD Card NOT Supported"));
    #endif
  #endif

  // Display init — upstream RunSetup handles tft.init() + rotation + clear
  #ifdef HAS_SCREEN
    if (&display_obj != nullptr) {
      display_obj.RunSetup();
      display_obj.tft.setTextColor(TFT_WHITE, TFT_BLACK);
    }
  #endif

  // Badge backlight PWM init (after display so ledcAttach overrides TFT_eSPI's pinMode)
  brightnessInit();
  backlightOff();

  // Boot splash (Nexus 176cc276): paint the complete LVGL frame to the
  // panel FIRST, then raise the backlight - display_adapter.cpp's begin()
  // holds the backlight off for exactly this ("start dark, caller turns
  // on after splash"). No partial/progressive draw is ever visible.
  #ifdef HAS_SCREEN
    lv_obj_t* splashScreen = splashShow();
    uint32_t splashStartMs = millis();
  #endif

  backlightOn();

  // Initialize badge button handler (BOOT pin; ENTER/BACK handled by Switches)
  #ifdef HAS_BUTTONS
    buttonHandlerInit();
  #endif

  // Initialize rotary encoder (A:45, B:48, Button:20)
  encoder_init();

  // Initialize buzzer (GPIO 19)
  buzzerInit();

  #ifndef PRODUCTION_BUILD
  // WiFi scan test: hold ENTER + BACK during boot (check combo FIRST)
  #if defined(HAS_SCREEN) && defined(HAS_BUTTONS)
  if (digitalRead(C_BTN) == LOW && digitalRead(D_BTN) == LOW) {
    runWifiScanTest();
    display_obj.clearScreen();
  }
  else
  #endif
  // Input validation test: hold BOOT during boot
  #ifdef HAS_SCREEN
  if (digitalRead(BTN_BOOT) == LOW) {
    runInputValidationTest();
    display_obj.clearScreen();
  }
  else
  #endif
  // Encoder test: hold BACK during boot
  #ifdef HAS_BUTTONS
  if (digitalRead(D_BTN) == LOW) {
    display_obj.tft.fillScreen(TFT_BLACK);
    display_obj.tft.setTextColor(TFT_GREEN, TFT_BLACK);
    display_obj.tft.drawCentreString("Encoder Test", TFT_WIDTH / 2, 4, 2);
    display_obj.tft.drawCentreString("Rotate / Press knob", TFT_WIDTH / 2, 30, 1);
    display_obj.tft.drawCentreString("Hold ENTER to exit", TFT_WIDTH / 2, TFT_HEIGHT - 20, 1);
    int pos = 0;
    while (true) {
      if (encoder_turned_up())   { pos--; Serial.printf("[Enc] UP   pos=%d\n", pos); }
      if (encoder_turned_down()) { pos++; Serial.printf("[Enc] DOWN pos=%d\n", pos); }
      if (encoder_button_pressed()) { Serial.println(F("[Enc] BUTTON")); }
      display_obj.tft.fillRect(0, 80, TFT_WIDTH, 40, TFT_BLACK);
      display_obj.tft.setTextColor(TFT_CYAN, TFT_BLACK);
      display_obj.tft.drawCentreString("Pos: " + String(pos), TFT_WIDTH / 2, 90, 2);
      if (digitalRead(C_BTN) == LOW) break;
      delay(50);
    }
    display_obj.clearScreen();
  }
  else
  #endif
  #ifdef HAS_CYD_TOUCH
  if (digitalRead(C_BTN) == LOW) {
    runTouchTest();
    display_obj.clearScreen();
  }
  else
  #endif
  { /* no test mode */ }
  #endif // !PRODUCTION_BUILD

  settings_obj.begin();
  buffer_obj = Buffer();

  #ifndef HAS_SIMPLEX_DISPLAY
    #ifdef HAS_SD
      if (!sd_obj.initSD())
        Serial.println(F("SD Card NOT Supported"));
    #endif
  #endif

  patch_wifi_config_no_psram(&wifi_scan_obj.cfg);
  wifi_scan_obj.RunSetup();

  // No raw TFT_eSPI draw here (Nexus 176cc276 QA fail #5): the LVGL splash
  // screen painted above is still the logically "active" screen until
  // splashDismissWait() runs below, and display_obj.tft writes straight to
  // the panel's GRAM without LVGL's knowledge - two renderers touching the
  // same panel in the same window is the exact failure mode "LVGL owns the
  // panel" (Nexus 84f4e52c) exists to prevent.

  evil_portal_obj.setup();

  #ifdef HAS_BATTERY
    battery_obj.RunSetup();
    battery_obj.battery_level = battery_obj.getBatteryLevel();
    batteryMonitorInit();
  #endif

  #ifdef HAS_NEOPIXEL_LED
    led_obj.RunSetup();
  #endif

  // Badge NeoPixel feedback (6× ring + status LED)
  led_feedback_init();
  led_feedback_start_task();

  #ifdef HAS_GPS
    gps_obj.begin();
  #endif

  #ifdef HAS_SCREEN
    display_obj.tft.setTextColor(TFT_WHITE, TFT_BLACK);
    menu_function_obj.RunSetup();

    // Nexus 0e69352a: RunSetup()'s internal changeMenu(&mainMenu, true)
    // (upstream MenuFunctions.cpp ~2929) unconditionally raw-draws
    // upstream's own thin-text menu list straight to the panel via
    // TFT_eSPI, bypassing LVGL entirely - the same "changeMenu() redraws
    // unconditionally regardless of who called it" overwrite 78e62be0
    // fixed for in-app navigation, just landing here at boot instead,
    // where it clobbers the still-active splash for the whole
    // splashDismissWait() hold below (up to 1.5s) until badgeMenuSetup()
    // finally paints over it. This is the "old upstream menu flash before
    // the touch-first UI buttons render" Kevin reported on real hardware.
    // LVGL's dirty-tracking has no idea a non-LVGL draw call just wrote
    // over its buffer, so a plain lv_refr_now() alone would no-op -
    // invalidate the splash object first so LVGL actually re-flushes it,
    // same "resync immediately instead of waiting for a redraw that isn't
    // coming" fix adaptedResyncNow() already uses for the in-app case.
    lv_obj_invalidate(splashScreen);
    lv_refr_now(nullptr);

    // Dismiss the splash now: setup()'s real init work (SD, WiFi, battery,
    // GPS, LED) already ran above, consuming most/all of the 1.2-1.8s hold
    // budget - this only waits out whatever's left, or skips it instantly
    // on a touch. Never a delay() stacked on top of boot work.
    splashDismissWait(splashStartMs, splashScreen);

    badgeMenuSetup();
  #endif

  wifi_scan_obj.StartScan(WIFI_SCAN_OFF);
  cli_obj.RunSetup();

  Serial.println(F("[BSidesKC] Marauder ready."));

  // Initialize power management (auto-sleep, backlight dimming)
  powerManagerInit();
  bpDebugInit();  // no-op unless BP_DEBUG_HOOKS (Nexus 51bc8ad9)
}

void loop() {
  currentTime = millis();

  bpDebugPoll();  // before cli_obj: consumes only "@..." lines (Nexus 51bc8ad9)
  cli_obj.main(currentTime);
  wifi_scan_obj.main(currentTime);

  #ifdef HAS_GPS
    gps_obj.main();
  #endif

  buffer_obj.save();

  #ifdef HAS_BATTERY
    battery_obj.main(currentTime);
    batteryMonitorUpdate(currentTime);
  #endif

  // ---- Screen ownership (Nexus 78e62be0 half 2 hardware failure) ----
  // Half 2 called menu_function_obj.main() and badgeMenuLoop()
  // unconditionally, every tick - both read touch, both drew to the same
  // panel, with nothing to say which one should win. That's what produced
  // "cards overlay upstream menu" and double/wrong-fired taps on the real
  // badge (Kevin, 2026-09-24), reproduced headless and proven in the
  // simulator (Nexus 0f35e128, sim/README.md) before this fix was written.
  //
  // badgeMenuOwnsScreen() is the single source of truth for who owns the
  // display this tick: badgeMenuLoop() when it's true (a menu, not a
  // scan/attack screen), upstream's own menu_function_obj.main() when it's
  // false. Exactly one of the two ever touches touch/screen state per tick
  // now - not a guess, not a timing accident.
  #ifdef HAS_SCREEN
    if (!badgeMenuOwnsScreen()) {
      menu_function_obj.main(currentTime);
    }
    badgeMenuLoop();
  #endif

  // BOOT button: short press cycles backlight
  #ifdef HAS_BUTTONS
  {
    ButtonEvent evt = buttonBootPoll();
    if (evt == BTN_EVT_RELEASE) {
      powerManagerResetActivity();
      buzzerPlay(TONE_BUTTON_PRESS);
      brightnessCycle();
    }
  }
  #endif

  // Advance async buzzer patterns
  buzzerUpdate();

  // Sync badge LED feedback with Marauder scan state
  {
    uint8_t mode = wifi_scan_obj.currentScanMode;
    if (mode == WIFI_SCAN_OFF || mode == WIFI_CONNECTED ||
        mode == OTA_UPDATE || mode == SHOW_INFO || mode == ESP_UPDATE)
      led_feedback_set(LED_IDLE);
    else if (mode <= BT_SCAN_SKIMMERS || mode == WIFI_SCAN_ESPRESSIF ||
             mode == WIFI_SCAN_TARGET_AP || mode == WIFI_SCAN_TARGET_AP_FULL ||
             mode == WIFI_SCAN_STATION || mode == WIFI_SCAN_SIG_STREN ||
             mode == WIFI_SCAN_GPS_DATA || mode == WIFI_SCAN_WAR_DRIVE ||
             mode == BT_SCAN_WAR_DRIVE || mode == BT_SCAN_AIRTAG ||
             mode == BT_SCAN_FLIPPER || mode == WIFI_SCAN_CHAN_ANALYZER ||
             mode == BT_SCAN_ANALYZER || mode == WIFI_SCAN_PINESCAN)
      led_feedback_set(LED_SCANNING);
    else
      led_feedback_set(LED_ATTACK);

    // Reset activity timer during active scans/attacks
    if (mode != WIFI_SCAN_OFF && mode != WIFI_CONNECTED)
      powerManagerResetActivity();
  }
  // led_feedback_update() now runs on Core 0 task

  // Power management: auto-dim and auto-sleep
  powerManagerUpdate(currentTime);

  #ifdef HAS_NEOPIXEL_LED
    led_obj.main(currentTime);
  #endif

  #ifdef HAS_SCREEN
    delay(1);
  #else
    delay(50);
  #endif
}
