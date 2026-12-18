#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "gsp/runtime_capture_policy.h"

typedef struct {
  uint64_t now, phase_at, activation_at;
  uint32_t capture_ms;
  unsigned frames[3], publications, captures;
  bool moving;
} fixture_t;

static uint64_t now(void *context) { return ((fixture_t *)context)->now; }
static uint32_t phase(void *context) {
  fixture_t *f = context;
  return f->now >= f->phase_at;
}
static bool wait(void *context, uint32_t ms) {
  ((fixture_t *)context)->now += ms;
  return true;
}
static bool capture(void *context, unsigned slot) {
  fixture_t *f = context;
  /* The render activation fence completes before the first framebuffer read. */
  if (f->now < f->activation_at) f->now = f->activation_at;
  f->now += f->capture_ms;
  f->captures++;
  f->frames[slot] = f->now >= f->phase_at ? 99u
                    : f->moving ? (unsigned)f->now : 7u;
  return true;
}
static bool equal(void *context, unsigned a, unsigned b) {
  fixture_t *f = context;
  return f->frames[a] == f->frames[b];
}
static bool publish(void *context, unsigned slot) {
  fixture_t *f = context;
  f->frames[0] = f->frames[slot];
  f->publications++;
  return true;
}
static const mosaico_sim_capture_ops_t ops = {now, phase, wait, capture, equal, publish};

int main(void) {
  fixture_t f = {.phase_at = UINT64_MAX, .activation_at = 80, .capture_ms = 20};
  assert(mosaico_sim_capture_settle(&ops, &f, 300, 40) == MOSAICO_SIM_CAPTURE_SETTLED);
  assert(f.frames[0] == 7 && f.publications == 1 && f.captures == 2);
  assert(f.now == 160); /* Activation latency is separate from stability polling. */

  f = (fixture_t){.phase_at = UINT64_MAX, .capture_ms = 70, .moving = true};
  assert(mosaico_sim_capture_settle(&ops, &f, 180, 40) == MOSAICO_SIM_CAPTURE_DEADLINE);
  assert(f.frames[0] == 70 && f.publications == 0 && f.captures == 2);
  assert(f.now == 180); /* A probe finishing exactly at the deadline is discarded. */

  f = (fixture_t){.phase_at = 130, .capture_ms = 70, .moving = true};
  assert(mosaico_sim_capture_settle(&ops, &f, 1600, 40) == MOSAICO_SIM_CAPTURE_PHASE_CHANGED);
  assert(f.frames[0] == 70 && f.frames[1] == 99 && f.publications == 0);

  f = (fixture_t){.phase_at = UINT64_MAX, .capture_ms = 120, .moving = true};
  assert(mosaico_sim_capture_settle(&ops, &f, 100, 40) == MOSAICO_SIM_CAPTURE_DEADLINE);
  assert(f.captures == 1 && f.publications == 0); /* A slow initial fence gets no probes. */
  puts("runtime capture policy: PASS");
  return 0;
}
