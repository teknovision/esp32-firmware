// Makes CLOCK_MONOTONIC start near zero for the emulated board, like millis() on the real chip after power-on.
// PB_T0 (ms, optional) is the start value, so a scenario can pick where the demo planes are when it starts.
#include <stdlib.h>
#include <time.h>
static int inited = 0;
static struct timespec base;
static long long t0_ms = 0;
static int my_clock_gettime(clockid_t id, struct timespec *tp) {
  int r = clock_gettime(id, tp);
  if (r != 0 || id != CLOCK_MONOTONIC) return r;
  if (!inited) { base = *tp; const char *e = getenv("PB_T0"); t0_ms = e ? atoll(e) : 0; inited = 1; }
  long long ns = (tp->tv_sec - base.tv_sec) * 1000000000LL + (tp->tv_nsec - base.tv_nsec) + t0_ms * 1000000LL + 1000000LL;
  tp->tv_sec = ns / 1000000000LL; tp->tv_nsec = ns % 1000000000LL;
  return 0;
}
__attribute__((used)) static struct { const void *n; const void *o; } interposers[]
  __attribute__((section("__DATA,__interpose"))) = {{(const void *) my_clock_gettime, (const void *) clock_gettime}};
