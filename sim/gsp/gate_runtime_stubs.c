/* The state callbacks the GSP seam files name, for the seam gates, which
 * drive the seam's surfaces without the runtime (chrome_gate.c,
 * surface_gate.c). The gates never navigate; what the surfaces report goes to
 * the gate's hook, if it set one (the surface gate records the events its
 * taps raise). */
#include "gate_runtime_stubs.h"

#include "mosaico_runtime.h"

gate_ui_event_hook_t gate_ui_event_hook;

void runtime_ui_event(mosaico_ui_event_t event, int32_t arg) {
  if (gate_ui_event_hook) gate_ui_event_hook(event, arg);
}
uint8_t runtime_nav_mode(void) { return 0; }
void runtime_nav_mode_committed(uint32_t now) { (void)now; }
void runtime_nav_style_committed(uint32_t now) { (void)now; }
void mosaico_rt_go_home(void) {}
