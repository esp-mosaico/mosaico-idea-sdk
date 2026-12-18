/* What the seam gates' GSP sides share (chrome_gate.c, surface_gate.c,
 * voice_gate.c, panel_gate.c; tools/gsp_*_gate.py): the command line, the
 * pinned simulator's API channel, the render fence, the captures and their
 * frames.json, pointer input, and the script loop that hands each line to the
 * gate.
 *
 * Every gate runs as a backend of the simulator:
 *
 *   <gate> --endpoint tcp://127.0.0.1:PORT --api UNIX-SOCKET <script> <output-dir>
 *
 * Seam calls go through the backend channel (the esp-gsp package's
 * sim_bridge); waits, screenshots and pointer input through the simulator's
 * API channel. The simulator runs at --fps 1000, so a frame is a millisecond
 * of GSP time. A script holds one command per line; a line starting with '#'
 * is a comment. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_gsp.h"

typedef struct {
  /* The gate's name in its messages, e.g. "panel_gate". */
  const char *name;
  /* Builds the gate's surfaces on the bridge handle and opens the gate's own
   * outputs (gate_sim_output()); false: the running bundle is not the system
   * scene, or an output cannot be opened. */
  bool (*build)(esp_gsp_handle_t ui);
  /* GSP time: waits this many milliseconds and runs what the gate's UI does
   * at its tick; gate_sim_tap() and gate_sim_drag() advance with it. */
  bool (*advance)(uint32_t ms);
  /* One script line: the command and the rest of the line ("" if none). */
  bool (*execute)(char *command, char *args);
  /* After the script, whatever its outcome: closes the gate's own outputs.
   * May be NULL. */
  void (*finish)(void);
} gate_sim_t;

/* The bridge handle, and the GSP time the gate has advanced. */
extern esp_gsp_handle_t gate_ui;
extern uint32_t gate_now;

/* One call on the simulator's API channel (notifications are skipped). */
bool gate_sim_call(const char *method, const char *params);
/* The bridge's queued events are handled. */
bool gate_sim_poll(void);
/* The render has caught up with every write (poll, then fence). */
bool gate_sim_settle(void);
/* Waits this many simulator frames (milliseconds); 0 waits for none. */
bool gate_sim_wait(uint32_t frames);
/* Settles, saves <output-dir>/<name>.rgb565 as a raw screenshot and lists it
 * in frames.json with the gate's time. */
bool gate_sim_capture(const char *name);
/* Saves the frame the simulator shows now as <output-dir>/<file>, without
 * settling first (a frame of a transition, not a state). */
bool gate_sim_screenshot(const char *file);
/* One pointer sample through the simulator's input, which GSP routes. */
bool gate_sim_feed(int x, int y, bool pressed);
/* A tap: pressed, and released 60 ms later; 60 ms more to settle. */
bool gate_sim_tap(int x, int y);
/* A stroke: pressed at the start, moved in six steps 20 ms apart, released at
 * the end 60 ms after the last; 200 ms in all. */
bool gate_sim_drag(int x0, int y0, int x1, int y1);
/* A file of the output directory, opened for writing (NULL: it cannot be),
 * or for reading, and removed. */
FILE *gate_sim_output(const char *file);
FILE *gate_sim_input(const char *file);
void gate_sim_remove(const char *file);
/* "0" or "1". */
bool gate_sim_flag(const char *arg, bool *out);
/* Parses the command line, opens the outputs and both channels, builds the
 * gate and runs its script: 0 when every line ran, 1 when one failed, 2 on
 * wrong usage. */
int gate_sim_main(int argc, char **argv, const gate_sim_t *gate);
