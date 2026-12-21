// Plane board wall clock: millis() plus the time spent in naps.
//
// Why: on the ESP32, ESPHome's millis() is the FreeRTOS tick count (esphome/components/esp32/hal.cpp, 2026.9.1),
// and a light sleep started by hand does not move the ticks: esp_light_sleep_start() only sets esp_timer forward
// (sleep_modes.c:1626, ESP-IDF 5.5.5); ticks are stepped only by automatic power management (pm_impl.c:890), which
// is off here. So millis() counts awake time only, about 10 s per 5 minute nap. Rules of the kind "every hour" then
// ran about 30 times too slow on a napping board: on 18 to 20 Dec 2026 the home board sent no hourly report between
// its wake report and its sleep report, because "55 minutes since the last stored report" never came true.
//
// Not fixed by moving the ticks: xTaskCatchUpTicks() only unwinds on core 0 (tasks.c:2648-2652) and the ESPHome
// loop runs on core 1 (esp32/core.cpp), and it would walk 300000 ticks in one critical section.
//
// So: rules that mean time on the wall use wall_ms(). Rules about the time the board was awake (holds after a key,
// the gap after a plane check, waits at the start) stay on millis(). A stamp and its comparison always use the same
// clock. With naps off slept_ms stays 0 and wall_ms() is millis(): nothing changes for such a board.
#pragma once

#include <cstdint>
#include "esphome/core/hal.h"

namespace plane_clock {

inline uint32_t slept_ms = 0;   // sum of all naps since the start (nap_go adds each one)

inline uint32_t wall_ms() { return esphome::millis() + slept_ms; }

}  // namespace plane_clock
