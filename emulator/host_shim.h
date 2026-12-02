// Host-only stand-ins for two ESP-IDF heap calls that common.yaml uses in weather log lines only
// (nothing on screen depends on them). Not part of the firmware.
#pragma once
#include <cstddef>
#ifndef MALLOC_CAP_INTERNAL
#define MALLOC_CAP_INTERNAL 0
static inline size_t heap_caps_get_free_size(unsigned) { return 0; }
static inline size_t heap_caps_get_largest_free_block(unsigned) { return 0; }
#endif
