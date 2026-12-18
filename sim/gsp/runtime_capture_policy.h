/* Host-only capture policy. Rendering fences belong to capture(), while
 * stability probes may only publish within the requested timeline phase. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
  MOSAICO_SIM_CAPTURE_ERROR,
  MOSAICO_SIM_CAPTURE_SETTLED,
  MOSAICO_SIM_CAPTURE_DEADLINE,
  MOSAICO_SIM_CAPTURE_PHASE_CHANGED,
} mosaico_sim_capture_result_t;

typedef struct {
  uint64_t (*now)(void *context);
  uint32_t (*phase)(void *context);
  bool (*wait)(void *context, uint32_t milliseconds);
  /* Slot 0 is the requested frame. Slots 1 and 2 are disposable probes.
   * capture() must fence pending GSP writes before reading the framebuffer. */
  bool (*capture)(void *context, unsigned slot);
  bool (*equal)(void *context, unsigned first, unsigned second);
  bool (*publish)(void *context, unsigned slot);
} mosaico_sim_capture_ops_t;

static inline mosaico_sim_capture_result_t mosaico_sim_capture_settle(
    const mosaico_sim_capture_ops_t *ops, void *context, uint64_t deadline,
    uint32_t poll_ms) {
  const uint32_t phase = ops->phase(context);
  if (!ops->capture(context, 0)) return MOSAICO_SIM_CAPTURE_ERROR;
  unsigned previous = 0;
  for (unsigned probe = 1;; probe = probe == 1 ? 2 : 1) {
    const uint64_t now = ops->now(context);
    if (ops->phase(context) != phase) return MOSAICO_SIM_CAPTURE_PHASE_CHANGED;
    if (now >= deadline || deadline - now < poll_ms)
      return MOSAICO_SIM_CAPTURE_DEADLINE;
    if (!ops->wait(context, poll_ms) || !ops->capture(context, probe))
      return MOSAICO_SIM_CAPTURE_ERROR;
    /* A slow render fence or screenshot can cross either boundary. Never
     * replace the requested frame with a later screen, even if it is stable. */
    if (ops->phase(context) != phase) return MOSAICO_SIM_CAPTURE_PHASE_CHANGED;
    if (ops->now(context) >= deadline) return MOSAICO_SIM_CAPTURE_DEADLINE;
    if (ops->equal(context, previous, probe))
      return ops->publish(context, probe) ? MOSAICO_SIM_CAPTURE_SETTLED
                                        : MOSAICO_SIM_CAPTURE_ERROR;
    previous = probe;
  }
}
