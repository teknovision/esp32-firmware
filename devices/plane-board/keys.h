// Plane board keys (KEY1 GPIO2, KEY2 GPIO3, KEY3 GPIO5, pressed = low).
//
// Why not ESPHome's gpio binary_sensor: its interrupt keeps only the latest pin state, so a press AND release that
// both happen while the main loop is blocked (a plane fetch blocks it for 1 to 9 s) leave nothing behind and the
// press is lost. Seen 2026-11-30 as "I have to press KEY2 twice". Here the interrupt counts falling edges, and a
// 20 ms tick debounces and turns them into presses, so a press during a fetch is acted on when the fetch ends.
#pragma once
#include "driver/gpio.h"
#include "esp_timer.h"

namespace plane_keys {

static const gpio_num_t PINS[3] = {GPIO_NUM_2, GPIO_NUM_3, GPIO_NUM_5};
static volatile uint32_t falls[3] = {0, 0, 0};    // falling edges seen by the interrupt (bounces included)
// 32-bit microseconds: one 32-bit read cannot tear when the ISR fires mid-read; unsigned maths handles wrap
static volatile uint32_t last_edge_us[3] = {0, 0, 0};
// Set at the end of setup(). Before that the pins are not configured and read low, which once looked like three
// presses at boot and drew the screen before it existed (StoreProhibited crash, OTA rollback, 2026-11-30).
static bool ready = false;
// A key was down when setup() ran: read by the kit file for the night sleep maintenance hold
static bool held_at_setup = false;
static bool stable_low[3] = {false, false, false};
static uint32_t seen_falls[3] = {0, 0, 0};
// Long hold of KEY1 (Wi-Fi reset): when the settled key went down, and whether this hold already fired
static const uint32_t HOLD_US = 10000000;   // 10 s
static uint32_t down_since_us = 0;
static bool hold_fired = false;
// Hold of KEY2 for 3 s: the "About this board" info screen (3 Dec 2026). Same rules as the KEY1 hold.
static const uint32_t HOLD2_US = 3000000;   // 3 s
static uint32_t down2_since_us = 0;
static bool hold2_fired = false;

static void IRAM_ATTR isr(void *arg) {
  const int i = (int) (intptr_t) arg;
  last_edge_us[i] = (uint32_t) esp_timer_get_time();
  if (gpio_get_level(PINS[i]) == 0) falls[i] = falls[i] + 1;
}

// Called once at boot. Same ISR service flags as ESPHome's own esp32 gpio code, so either may install it first.
inline void setup() {
  esp_err_t r = gpio_install_isr_service(ESP_INTR_FLAG_LEVEL3);
  if (r != ESP_OK && r != ESP_ERR_INVALID_STATE) ESP_LOGE("keys", "isr service failed: %d", r);
  for (int i = 0; i < 3; i++) {
    gpio_config_t c = {};
    c.pin_bit_mask = 1ULL << PINS[i];
    c.mode = GPIO_MODE_INPUT;
    c.pull_up_en = GPIO_PULLUP_ENABLE;
    c.intr_type = GPIO_INTR_ANYEDGE;
    gpio_config(&c);
    gpio_isr_handler_add(PINS[i], isr, (void *) (intptr_t) i);
  }
  // Start from the real levels, so a key held during boot is not taken as a press
  for (int i = 0; i < 3; i++) {
    stable_low[i] = gpio_get_level(PINS[i]) == 0;
    seen_falls[i] = falls[i];
  }
  // Read by the kit file for the maintenance hold: a key held at start keeps the board out of night deep sleep
  held_at_setup = stable_low[0] || stable_low[1] || stable_low[2];
  // A KEY1 held (or stuck) at power-up must not count as a 10 s hold: that would forget the Wi-Fi about 10 s after
  // every boot, a reboot loop. A Wi-Fi reset needs a fresh press after boot.
  hold_fired = stable_low[0];
  down_since_us = (uint32_t) esp_timer_get_time();
  // Same for KEY2: a key held at power-up (or the key that woke the board from deep sleep) opens no info screen
  hold2_fired = stable_low[1];
  down2_since_us = down_since_us;
  ready = true;
}

// Called every 20 ms. Returns a bit per key that was pressed since the last call (bits 0 to 2), bit 3 once per hold
// when KEY1 has been held down for 10 s, and bit 4 once per hold when KEY2 has been held down for 3 s. The press
// itself still fires when the key goes down, so a long hold also zooms in (KEY1) or out (KEY2) once first (kept:
// firing zoom on release would make every normal press feel late).
// A key is only looked at once it has had no edge for 30 ms (bounce settled). Then: down and not down before =
// press; up, not down before, but new falling edges = a press and release that happened while the loop was busy.
// Release (down before, up now) and a held key count nothing.
inline uint8_t tick() {
  if (!ready) return 0;
  uint8_t pressed = 0;
  const uint32_t now = (uint32_t) esp_timer_get_time();
  for (int i = 0; i < 3; i++) {
    if ((uint32_t) (now - last_edge_us[i]) <= 30000) continue;
    const uint32_t f = falls[i];
    const bool low = gpio_get_level(PINS[i]) == 0;
    if (low && !stable_low[i]) {
      pressed |= 1 << i;
      if (i == 0) { down_since_us = now; hold_fired = false; }
      if (i == 1) { down2_since_us = now; hold2_fired = false; }
    } else if (!low && !stable_low[i] && f != seen_falls[i]) {
      pressed |= 1 << i;
    }
    // A hold is the settled key staying down; any release (or bounce, which skips this key above) ends it
    if (i == 0 && low && stable_low[i] && !hold_fired && (uint32_t) (now - down_since_us) >= HOLD_US) {
      hold_fired = true;
      pressed |= 1 << 3;
    }
    if (i == 1 && low && stable_low[i] && !hold2_fired && (uint32_t) (now - down2_since_us) >= HOLD2_US) {
      hold2_fired = true;
      pressed |= 1 << 4;
    }
    stable_low[i] = low;
    seen_falls[i] = f;
  }
  return pressed;
}

}  // namespace plane_keys
