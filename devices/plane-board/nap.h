// Plane board naps: light sleep between two plane checks ("Battery life" Medium and Long, owner decision 18 Dec 2026).
//
// Why: between checks the board used to stay awake with the Wi-Fi on, which is where the battery went (measured
// 13 to 17 Dec 2026: about 1.7 to 2.0 points per hour awake on Long, about 0 in night deep sleep). A nap keeps the
// memory and the picture on the e-paper, so nothing on screen changes; only the chip and the radio rest.
//
// Why light sleep and not deep sleep: a deep-sleep wake is a restart, which loses the plane list, trails and caches
// and would send a firmware on trial back (fwguard.h). Light sleep keeps the RAM and the CPU state. esp_timer is set
// forward by the time slept (esp_light_sleep_start() calls esp_timer_private_set(), sleep_modes.c:1626 in ESP-IDF
// 5.5.5), so ESPHome's own intervals and delays see that much time gone. millis() does NOT move in a nap (it is
// the tick count): rules that mean time on the wall use plane_clock::wall_ms() (clock.h, found 21 Dec 2026).
//
// ESPHome 2026.9.1 has no light sleep of its own, so this calls ESP-IDF directly, the way its own example does
// (examples/system/light_sleep/main/gpio_wakeup.c): gpio_wakeup_enable() with a LOW level per key, then
// esp_sleep_enable_gpio_wakeup(). The Wi-Fi must be stopped first (Sleep Modes, "Wi-Fi/Bluetooth and Sleep Modes",
// docs.espressif.com esp32s3 v5.5); the yaml does that with wifi.disable, which ends in esp_wifi_stop()
// (wifi_component_esp_idf.cpp, wifi_mode_).
//
// What could break it: the pins that must hold their level in a nap are listed by number below (HOLD), and
// gpio_wakeup_enable() overwrites the pin's interrupt type with the level type (gpio.c:667),
// so each key's interrupt is switched off for the nap and set back to "any edge" after it (keys.h counts edges). A
// key still down at the wake is then seen by keys.h as a normal press. A change of the key pins in keys.h must be
// made here too.
#pragma once
#include <algorithm>
#include <cstdint>

namespace plane_nap {

static constexpr uint32_t MIN_MS = 30000UL;        // shorter is not worth the Wi-Fi join that follows
static constexpr uint32_t MAX_MS = 15UL * 60000UL; // never longer, whatever the settings say

// Pure, tested on a computer. How long to nap now, in ms; 0 = no nap.
// now_ms: millis(). last_ms: millis() when the last plane check started (0 = none yet). period_s: seconds between
// plane checks. The nap ends when the next check is due; the Wi-Fi join after it makes that check a few seconds late.
// hold_left_ms: time until the last plane picture must go (pass_hold_left_ms in common.yaml), UINT32_MAX = none. The
// nap ends then at the latest, so the picture does not stay up until the next check.
inline uint32_t nap_ms(uint32_t now_ms, uint32_t last_ms, uint32_t period_s, uint32_t hold_left_ms) {
  if (last_ms == 0 || period_s == 0 || period_s > 86400UL) return 0;
  const uint32_t period = period_s * 1000UL;
  const uint32_t gone = now_ms - last_ms;   // unsigned: right across the 49 day wrap of millis()
  if (gone >= period) return 0;
  const uint32_t left = std::min(period - gone, hold_left_ms);
  if (left < MIN_MS) return 0;
  return std::min(left, MAX_MS);
}

// What a nap did. cause: 0 the timer ended it, 1 a key did, 2 something else did; -1 it could not start (error),
// -2 it was not started (a key was down, or the caller saw a reason). slept_ms: time really slept. keys: one bit
// per key that read low right after the wake (bit 0 KEY1, bit 1 KEY2, bit 2 KEY3).
struct Result {
  int cause;
  uint32_t slept_ms;
  uint8_t keys;
};

// Pure, tested on a computer. A nap that could not start, or that ended at once without a key, is a bad one; three
// bad ones in a row switch napping off until the next restart (the yaml counts them), so a fault can never turn
// into an endless Wi-Fi off and on.
// A key wake with no key down right after it counts as bad too: a wake line that fires by itself would otherwise
// wake the board, fetch and nap again every few seconds without end.
inline bool bad_nap(const Result &r, uint32_t asked_ms) {
  if (r.cause == -1) return true;
  if (r.cause == -2) return false;
  if (r.cause == 1) return r.keys == 0;
  return r.slept_ms + 2000UL < std::min(asked_ms, MIN_MS);
}

}  // namespace plane_nap

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_timer.h"

namespace plane_nap {

// The same three pins as keys.h (KEY1, KEY2, KEY3; pressed = low)
static const gpio_num_t KEYS[3] = {GPIO_NUM_2, GPIO_NUM_3, GPIO_NUM_5};
// Output pins that must keep their level through a nap: the e-paper's reset, data/command, chip select, clock and
// data (GPIO38, 10, 44, 7, 9) and the battery divider switch (GPIO6), as set in plane-board.yaml. Why: this build
// has CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND=y (the ESP32-S3 default), so at start ESP-IDF sets every pin to be
// switched off (no input, no output, no pull) for the length of a light sleep (esp_sleep_startup_init in
// sleep_gpio.c:222-231, ESP-IDF 5.5.5). A floating reset line could reset the panel's controller, and the driver
// sets the panel up only once, at boot (WaveshareEPaper7P5InV2P::initialize(), waveshare_epaper.cpp in ESPHome
// 2026.9.1), so every later draw would fail until a restart. gpio_sleep_sel_dis() takes a pin out of that
// switching, so it stays driven as it is. A change of those pins in plane-board.yaml must be made here too.
// GPIO43 is the kit's power switch for the panel (net PWR_EN on XIAO pin D6, load switch U16 with a 100 kOhm
// pull-down, Seeed's kit schematic page 4). It must be held together with the panel's other pins: left floating
// (by the schematic the switch then opens) while those pins stayed driven, the battery fell about 25 mV in 100
// minutes of light sleep instead of about 2 (24 Dec 2026, README "What a nap costs"). panel_power_on() drives it.
static const gpio_num_t PANEL_POWER = GPIO_NUM_43;
static const gpio_num_t HOLD[7] = {GPIO_NUM_38, GPIO_NUM_10, GPIO_NUM_44, GPIO_NUM_7, GPIO_NUM_9, GPIO_NUM_6, PANEL_POWER};

// Once at boot, before the display is set up. Until now the pin was only high because it is the chip's idle UART0
// TX after a start. In deep sleep the pin floats, so the panel is off then, as before.
inline void panel_power_on() {
  gpio_reset_pin(PANEL_POWER);   // off the UART, a plain GPIO
  gpio_set_level(PANEL_POWER, 1);
  gpio_set_direction(PANEL_POWER, GPIO_MODE_OUTPUT);
}

// Light sleep for ms, or until a key goes down. The caller has stopped the Wi-Fi. Blocks until the wake.
// chips_off (README "Chip test", the night test on the home board only): also cuts the supply of the flash and the
// PSRAM (VDD_SPI). The PSRAM has forgotten everything after it and is no longer set up, so the caller must not touch
// anything kept there and must restart the chip. Espressif advises against it: a key that wakes the chip while the
// flash is still losing its supply can leave the flash not working (ESP-IDF 5.5.5, "Sleep Modes", power-down of flash).
inline Result sleep_ms(uint32_t ms, bool chips_off = false) {
  for (int i = 0; i < 3; i++)
    if (gpio_get_level(KEYS[i]) == 0) return {-2, 0, 0};
  bool ok = true;
  for (gpio_num_t pin : HOLD) ok = gpio_sleep_sel_dis(pin) == ESP_OK && ok;
  for (int i = 0; i < 3; i++) {
    gpio_intr_disable(KEYS[i]);
    ok = gpio_wakeup_enable(KEYS[i], GPIO_INTR_LOW_LEVEL) == ESP_OK && ok;
  }
  ok = esp_sleep_enable_gpio_wakeup() == ESP_OK && ok;
  ok = esp_sleep_enable_timer_wakeup((uint64_t) ms * 1000ULL) == ESP_OK && ok;
  if (chips_off) {
    // AUTO first: an earlier light sleep has left the option on ON with a count of 0, and OFF is then refused
    // (sleep_modes.c:2527-2540 and :2727-2729, ESP-IDF 5.5.5)
    esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_AUTO);
    ok = esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_OFF) == ESP_OK && ok;
  }
  Result r = {-1, 0, 0};
  if (ok) {
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t err = esp_light_sleep_start();
    r.slept_ms = (uint32_t) ((esp_timer_get_time() - t0) / 1000);
    // Read the keys before anything else: the key interrupts were off, so a short tap that woke the board leaves
    // no edge behind. The caller hands these to keys.h as presses.
    for (int i = 0; i < 3; i++)
      if (gpio_get_level(KEYS[i]) == 0) r.keys |= 1 << i;
    if (err == ESP_OK) {
      const esp_sleep_wakeup_cause_t c = esp_sleep_get_wakeup_cause();
      r.cause = c == ESP_SLEEP_WAKEUP_TIMER ? 0 : c == ESP_SLEEP_WAKEUP_GPIO ? 1 : 2;
    }
  }
  if (chips_off) esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_AUTO);
  // Always undone, also after an error: the night deep sleep sets its own wake sources, and the keys need their
  // edge interrupt back
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
  for (int i = 0; i < 3; i++) {
    gpio_wakeup_disable(KEYS[i]);
    gpio_set_intr_type(KEYS[i], GPIO_INTR_ANYEDGE);
    gpio_intr_enable(KEYS[i]);
  }
  return r;
}

// Result of the last night nap test (night_sleep_go in plane-board.yaml), saved in flash under TEST_KEY so an update
// or a crash does not lose it.
struct TestText {
  char t[120];
};
static const char *const TEST_KEY = "plane-board nap test result";
// The switch-off before the test is really in flash; without it a crash in the test could repeat every night
static bool test_armed = false;

}  // namespace plane_nap
#endif
