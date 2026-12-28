// Plane board wake stopwatch (28 Dec 2026, owner decision: measure before building "deep sleep between checks").
//
// How long does a restart out of deep sleep take? Both boards do one every morning, so nothing about the sleep
// changes: this only measures. The one thing it writes is the snapshot bit rtc_time_get() sets to read the RTC
// timer (rtc_cntl_ll_get_rtc_time, same file), which changes no setting. The chip keeps the alarm time of the last sleep in two RTC registers, written by
// rtc_cntl_ll_set_wakeup_timer() (hal/esp32s3/include/hal/rtc_cntl_ll.h:22-29, ESP-IDF 5.5.5), and the RTC timer
// runs on through the sleep. So at the start: RTC timer now minus that alarm = time since the wake, including the
// ROM, the bootloader and the memory test, which esp_timer cannot see because it starts after them.
//
// Read only on a timer wake: after a key wake the alarm still lies in the future.
#pragma once
#include <cstdint>
#include "esp_private/esp_clk.h"
#include "esp_timer.h"
#include "esphome/core/hal.h"
#include "soc/rtc.h"
#include "soc/rtc_cntl_reg.h"

namespace plane_wake {

inline int32_t before_ms = -1;   // from the wake to the start of esp_timer, -1 = no timer wake (or no sane value)
inline uint32_t setup_ms = 0;    // esp_timer when the wake code ran (setup priority 700)
inline uint32_t wifi_ms = 0;     // esp_timer when the Wi-Fi was first seen up (0.5 s steps, later when a request blocks the loop)
inline uint32_t check_ms = 0;    // esp_timer when the first plane check started (from its own time stamp, fetch_last_ms)

inline uint32_t now_ms() { return (uint32_t) (esp_timer_get_time() / 1000); }

// Once, in deep_sleep on_wake, on a timer wake
inline void start() {
  setup_ms = now_ms();
  const uint64_t alarm = ((uint64_t) (REG_READ(RTC_CNTL_SLP_TIMER1_REG) & RTC_CNTL_SLP_VAL_HI_V) << 32) |
                         REG_READ(RTC_CNTL_SLP_TIMER0_REG);
  const uint64_t now = rtc_time_get();
  if (alarm == 0 || now < alarm) return;
  const uint64_t late_ms = rtc_time_slowclk_to_us(now - alarm, esp_clk_slowclk_cal_get()) / 1000;
  if (late_ms > 60000 || late_ms < setup_ms) return;
  before_ms = (int32_t) (late_ms - setup_ms);
}

// Every 0.5 s. check_start = fetch_last_ms: millis() at the start of the last plane check, 0 = none yet. The request
// blocks the loop, so the start is worked out from the stamp instead of the moment this runs. millis() counts
// FreeRTOS ticks here (esphome/components/esp32/hal.cpp at 1000 Hz), not esp_timer, so only its difference is used.
inline void tick(bool wifi_up, uint32_t check_start) {
  if (before_ms < 0) return;
  if (wifi_ms == 0 && wifi_up) wifi_ms = now_ms();
  if (check_ms == 0 && check_start != 0) check_ms = now_ms() - (esphome::millis() - check_start);
}

}  // namespace plane_wake
