// Plane board empty-battery sleep (owner decision 18 Dec 2026).
//
// Why: an empty board ("Battery empty" on screen, 3 % or less) used to stay awake with the Wi-Fi on until the cell
// gave out, restarting on the way (monitor, 15 Dec 2026: 0 % at 16:00, a BROWNOUT restart at 18:03). Now it draws
// the message once, sends one report and deep sleeps. Every 10 minutes the timer wakes the chip for about a second
// to read the battery, with no Wi-Fi and no screen refresh; any key wakes it too.
//
// How a wake decides (the yaml's deep_sleep on_wake calls this, before the Wi-Fi and the display are set up):
// - Timer wake, voltage not rising: back to sleep at once.
// - Voltage rising (the USB cable went in): the board starts up fully and the screen says "Charging".
// - Key wake: the board starts up fully and stays up for "Stay awake after a button press".
//
// "Rising" compares readings taken the same way (chip just woken, Wi-Fi off), so the load of the Wi-Fi does not
// count. The first two wakes (20 minutes) only settle: with the load gone a flat cell creeps upwards by itself, so
// the reference follows it and only a jump of 100 mV or more counts. After that, a reading 30 mV above the lowest
// one counts, but only when the look before it was that high too and this one is not lower (reviewer, 18 Dec 2026):
// charging keeps climbing, a cell that only recovers at rest levels off. The empty band is narrow (0 % at about
// 3.30 V, 5 % at 3.34 V, plane-board.yaml), so 30 mV is a clear gain.
// A reading of 3.65 V or more at rest is no empty battery at all (the board went "empty" on a sag under load): the
// board starts up fully, so a board far away cannot sleep on a good battery until someone presses a key.
//
// The state lives in RTC memory (RTC_DATA_ATTR): kept through deep sleep, set back to its start value by any other
// restart (power on, RESET, brownout, update), so a board that lost power never thinks it is in an empty sleep.
// No flash is written for it.
//
// The battery is read here with ESP-IDF's ADC calls, not ESPHome's sensor: the wake code runs at setup priority 700
// and the sensor is set up later (600). Same pin, attenuation, calibration and 8 averaged samples as the sensor
// (adc_sensor_esp32.cpp in 2026.9.1), so the numbers match. The ADC unit is given back before returning, so the
// sensor can take it when the board starts up fully.
//
// What could break it: the pin numbers below (battery divider switch GPIO6, battery ADC GPIO1, keys GPIO2/3/5) must
// match plane-board.yaml and keys.h.
#pragma once
#include <cmath>
#include <cstdint>

namespace plane_empty {

static constexpr uint32_t MAGIC = 0x454D5459UL;   // "EMTY"
static constexpr uint32_t SLEEP_S = 600;          // one battery reading every 10 minutes
static constexpr uint32_t SETTLE_WAKES = 2;       // the first wakes only settle
static constexpr float JUMP_V = 0.10f;            // counts as charging even while settling
static constexpr float RISE_V = 0.03f;            // counts as charging after that, on two looks in a row
static constexpr float FINE_V = 3.65f;            // at rest this is no empty battery: start up fully

struct State {
  uint32_t magic;   // MAGIC while the board is in an empty sleep
  float v_low;      // lowest battery voltage read on a wake, 0 = none yet
  uint32_t wakes;   // wakes of this empty sleep so far
  float v_prev;     // the reading of the look before, 0 = none
};

inline bool fine(float v) { return !std::isnan(v) && v >= FINE_V; }

// One wake's reading. True = the voltage rose (charging). Updates the reference and counts the wake.
inline bool rising(State &s, float v) {
  const uint32_t n = s.wakes++;
  if (std::isnan(v) || v <= 0.0f) return false;   // no reading: sleep on
  const float prev = s.v_prev;
  s.v_prev = v;
  if (s.v_low <= 0.0f) {
    s.v_low = v;
    return false;
  }
  if (n < SETTLE_WAKES) {
    if (v >= s.v_low + JUMP_V) return true;
    s.v_low = v;
    return false;
  }
  if (v < s.v_low) {
    s.v_low = v;
    return false;
  }
  return v >= s.v_low + RISE_V && prev >= s.v_low + RISE_V && v >= prev;
}

}  // namespace plane_empty

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>
#include <string>

namespace plane_empty {

RTC_DATA_ATTR static State rtc = {0, 0.0f, 0, 0.0f};

// Report log: what became of the last report, kept through a deep sleep (night or empty battery), because the
// counters in RAM are gone after it. Any other restart clears it. report_before() is the text the last sleep left
// behind; it is read once, before note_report() writes the first text of this start over it.
RTC_DATA_ATTR static char report_rtc[72] = "";

inline const std::string &report_before() {
  static const std::string s(report_rtc, strnlen(report_rtc, sizeof(report_rtc)));
  return s;
}

inline void note_report(const std::string &t) {
  report_before();
  strlcpy(report_rtc, t.c_str(), sizeof(report_rtc));
}

inline bool armed() { return rtc.magic == MAGIC; }
inline void arm() {
  rtc.magic = MAGIC;
  rtc.v_low = 0.0f;
  rtc.wakes = 0;
  rtc.v_prev = 0.0f;
}
inline void disarm() { rtc.magic = 0; }

// Battery volts, NAN when anything fails
inline float read_volts() {
  adc_unit_t unit_id;
  adc_channel_t chan;
  if (adc_oneshot_io_to_channel(1, &unit_id, &chan) != ESP_OK) return NAN;
  adc_oneshot_unit_init_cfg_t ucfg = {};
  ucfg.unit_id = unit_id;
  ucfg.ulp_mode = ADC_ULP_MODE_DISABLE;
  adc_oneshot_unit_handle_t unit = nullptr;
  if (adc_oneshot_new_unit(&ucfg, &unit) != ESP_OK) return NAN;
  float out = NAN;
  adc_oneshot_chan_cfg_t ccfg = {};
  ccfg.atten = ADC_ATTEN_DB_12;
  ccfg.bitwidth = ADC_BITWIDTH_DEFAULT;
  adc_cali_curve_fitting_config_t kcfg = {};
  kcfg.unit_id = unit_id;
  kcfg.chan = chan;
  kcfg.atten = ADC_ATTEN_DB_12;
  kcfg.bitwidth = ADC_BITWIDTH_DEFAULT;
  adc_cali_handle_t cali = nullptr;
  if (adc_oneshot_config_channel(unit, chan, &ccfg) == ESP_OK &&
      adc_cali_create_scheme_curve_fitting(&kcfg, &cali) == ESP_OK) {
    // The divider on, 200 ms to settle, read, the divider off (as battery_read in the yaml)
    gpio_set_direction(GPIO_NUM_6, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_6, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
    int sum = 0, n = 0;
    for (int i = 0; i < 8; i++) {
      int raw = -1;
      if (adc_oneshot_read(unit, chan, &raw) == ESP_OK && raw >= 0) {
        sum += raw;
        n++;
      }
    }
    gpio_set_level(GPIO_NUM_6, 0);
    int mv = 0;
    if (n > 0 && adc_cali_raw_to_voltage(cali, (sum + n / 2) / n, &mv) == ESP_OK) out = mv / 1000.0f * 2.0f;
    adc_cali_delete_scheme_curve_fitting(cali);
  }
  adc_oneshot_del_unit(unit);
  return out;
}

// Back to deep sleep for SLEEP_S, straight from the wake code. The timer or any key (low) wakes it, the same keys as
// the night sleep (ext1, any low; the kit pulls each key up with its own resistor). Does not return.
inline void sleep_again() {
  esp_sleep_enable_timer_wakeup((uint64_t) SLEEP_S * 1000000ULL);
  esp_sleep_enable_ext1_wakeup((1ULL << 2) | (1ULL << 3) | (1ULL << 5), ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

}  // namespace plane_empty
#endif  // ESP_PLATFORM
