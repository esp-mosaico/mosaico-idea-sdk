#!/usr/bin/env python3
"""The GSP port's surface gate (M4c): the seam's larger surfaces on GSP, held to their pinned frames.

A sibling of tools/gsp_chrome_gate.py, which it imports: the states and the
pinned frames are this gate's, while the machinery - the GSP run and the
GSP-side baseline - is the chrome gate's. It covers the status bar, the boot
and provisioning overlay and the gesture guide.

A script of UI-seam calls (private/mosaico_ui.h) drives the GSP
implementation: sim/gsp/surface_gate.c (target mosaico_gsp_surface_gate), the
GSP implementation as a backend of the pinned simulator at 1000 frames per
second, on the system scene linked over the gate's backdrop
(sim/gsp/gate_backdrop.json).

Every settled state's frame must be the one parity/surface_baseline.json pins,
after masking the spinner, joining dot and guide's idle loop. The gate taps
the overlay's and the guide's controls through GSP's pointer input and
requires exactly the events their scene `call`s raise.

`--prove-bugs` applies fifteen deliberate defects to the GSP frames (labels,
shapes and a level one pixel off, missing icons and labels, pixels a few levels
off, a QR module flipped, the language highlight on the wrong half, and defects
in the guide label and device name). Each one has to fail. Motion sheets
show masked areas separately. `--motion DIR` writes the
owner's contact sheets (O9): the connecting pulse, the overlay's fades, the
joining dot's breathing, the guide's fade-in, idle loop and key hold; there is
no pass or fail for them.

--quick runs a subset (the fast test ui_gsp_surface_quick). Exit status 77
means skipped: the pinned GSP tools or the esp-gsp package are not installed.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import gsp_chrome_gate as chrome  # noqa: E402
import gsp_sim_run as simrun  # noqa: E402
import gsp_baseline  # noqa: E402

SKIP = simrun.SKIP
W = H = 480
BASELINE = ROOT / "parity" / "surface_baseline.json"
SCENARIO = "surface_gate"
TOOL = "tools/gsp_surface_gate.py"

GateError = chrome.GateError
State = chrome.State


# --- the states -------------------------------------------------------------------------------

class Script(chrome.Script):
    """Seam calls, their settling time and captures, and a model of what each captured
    state shows, from which the boxes that never settle follow."""

    def __init__(self):
        super().__init__()
        self.model = {"accent": 0xF39B62, "lang": "zh", "status": None, "name": False,
                      "boot": None, "guide": None}
        # The boot model the next boot call passes (mosaico_ui_boot_t).
        self.boot_model = {"step": 0, "identity": False}
        # What the surfaces must report, in order (runtime_ui_event()): the taps'
        # events and the boot overlay's end of fade.
        self.events: list[tuple[str, int]] = []

    def tap(self, x: int, y: int, event: str, arg: int = 0) -> "Script":
        """A tap GSP routes (the GSP side only), and the event it must raise."""
        self.events.append((event, arg))
        self.t += 120
        return self.cmd(f"tap {x} {y}")

    def drag(self, x0: int, y0: int, x1: int, y1: int) -> "Script":
        """A stroke GSP routes (the GSP side only) that must raise no event."""
        self.t += 200
        return self.cmd(f"drag {x0} {y0} {x1} {y1}")

    def lang(self, language: str) -> "Script":
        self.model["lang"] = language
        return self.cmd(f"lang {language}")

    def status(self, visible: bool) -> "Script":
        if not visible:
            self.model["status"] = None
        return self.cmd(f"status {int(visible)}")

    def name(self, text: str | None) -> "Script":
        self.model["name"] = text is not None
        return self.cmd("status_name_hide" if text is None else f"status_name {text}")

    # --- the boot overlay (S9) and the guide (S10) ------------------------------------------

    def model_boot(self, step=0, identity=False) -> "Script":
        self.boot_model = {"step": step, "identity": identity}
        return self.cmd(f"boot_model {step} {int(identity)}")

    def _boot(self, stage: str | None, **extra) -> None:
        if stage is None:
            self.model["boot"] = None
            return
        m = self.boot_model
        self.model["boot"] = {"stage": stage, "lang": self.model["lang"],
                              "identity": m["identity"], "retry_hidden": False,
                              "accent": self.model["accent"], **extra}

    def setup_stage(self) -> str:
        m = self.boot_model
        return {0: "scan" if m["identity"] else "prep", 1: "phone", 2: "join", 3: "ok"}.get(m["step"], "fail")

    def boot(self, call: str) -> "Script":
        """One boot seam call with the current model; the model follows what it shows."""
        if call == "boot_form":
            self._boot(self.setup_stage())
        elif call == "boot_retry_hide":
            self.model["boot"] = {**self.model["boot"], "retry_hidden": True}
        elif call == "boot_breathe_stop":
            self.model["boot"] = {**self.model["boot"], "still": True}
        elif call.startswith("boot_hide"):
            self._boot(None)
            self.events.append(("BOOT_HIDDEN", 0))
        return self.cmd(call)

    def guide(self, call: str, **fields) -> "Script":
        # A drawn page runs its idle loop until a stroke is practised.
        if call.startswith("guide_render"):
            fields.setdefault("loop", True)
        elif call.startswith(("guide_practice", "guide_complete")):
            fields["loop"] = False
        if call == "guide_hide":
            self.model["guide"] = None
        else:
            self.model["guide"] = {**(self.model["guide"] or {}), "lang": self.model["lang"],
                                   "accent": self.model["accent"], **fields}
        return self.cmd(call)

    def sample(self, hour=9, minute=41, wifi_online=False, wifi_connecting=False, ai_ready=False,
               ai_connecting=False, battery=-1, power=False, visible=True) -> "Script":
        if visible:
            self.model["status"] = {
                "hour": hour, "minute": minute, "wifi_online": wifi_online,
                "wifi_connecting": wifi_connecting, "ai_ready": ai_ready,
                "ai_connecting": ai_connecting, "battery": battery, "power": power,
                "accent": self.model["accent"]}
        return self.cmd(f"status_sample {hour} {minute} {int(wifi_online)} {int(wifi_connecting)} "
                        f"{int(ai_ready)} {int(ai_connecting)} {battery} {int(power)}")


# The pulse repeats every 2 x 700 ms and both sides start it at its low end, so
# a connecting state settles only at a multiple of 700 ms: there the two
# animations meet (110 and 255). In between they follow different curves (D14),
# which the contact sheets carry.
PULSE_MS = 700
# GSP's `progress` tweens its value itself, as its widgets do (the framework
# owns that motion, docs/GSP-UI-ARCHITECTURE.md). A settled frame is therefore
# taken after the tween has ended, not one refresh after the write.
SETTLE_MS = 400
# The battery's steps: the reference's fill widths are (16 * pct + 50) / 100, at
# least 1, so these percentages cover every distinct fill including its floor.
BATTERY_PCT = (-1, 0, 1, 3, 4, 20, 21, 50, 97, 100)
# mosaico_spec.h MOSAICO_SPEC_KEY_HOLD_MS: the key page's hold.
KEY_HOLD_MS = 550


def build_states(quick: bool) -> Script:
    s = Script()
    build_status_states(s, quick)
    build_boot_states(s, quick)
    build_guide_states(s, quick)
    return s


def build_status_states(s: Script, quick: bool) -> None:
    s.theme(0xF39B62).lang("zh")
    s.capture("base", SETTLE_MS)
    # The bar hidden, then shown with an unknown clock and an unknown battery.
    s.status(True).sample(hour=-1, minute=-1, battery=-1).capture("status_unknown", SETTLE_MS)
    # The clock: every digit shape, and the unknown clock again.
    for name, (hour, minute) in {"0000": (0, 0), "0941": (9, 41), "1238": (12, 38),
                                 "2359": (23, 59)}.items():
        if quick and name not in ("0941", "2359"):
            continue
        s.sample(hour=hour, minute=minute, battery=50).capture(f"status_clock_{name}", SETTLE_MS)
    # Wi-Fi and AI: offline, online/ready, and connecting at both ends of the
    # pulse. A connecting indicator is the accent's colour.
    states = {
        "off": {},
        "wifi_on": {"wifi_online": True},
        "ai_on": {"ai_ready": True},
        "both_on": {"wifi_online": True, "ai_ready": True},
    }
    for name, fields in states.items():
        if quick and name not in ("off", "both_on"):
            continue
        s.sample(battery=50, **fields).capture(f"status_{name}", SETTLE_MS)
    # Connecting: the pulse's low end (the sample starts it) and its high end.
    s.sample(battery=50, wifi_connecting=True, ai_connecting=True)
    s.capture("status_connecting_low", 0)
    s.capture("status_connecting_high", PULSE_MS)
    if not quick:
        s.capture("status_connecting_low2", PULSE_MS)
        # Connecting on one side only, and connecting while already online (an
        # online indicator does not pulse).
        s.sample(battery=50, wifi_connecting=True).capture("status_wifi_connecting", 0)
        s.sample(battery=50, wifi_online=True, wifi_connecting=True, ai_connecting=True)
        s.capture("status_wifi_online_connecting", 0)
        # A theme change repaints a connecting indicator.
        s.theme(0xBDA3F2).sample(battery=50, wifi_connecting=True, ai_connecting=True)
        s.capture("status_connecting_theme", 0).theme(0xF39B62)
    # The battery: every distinct level, the low colour, the unknown dash and
    # external power with its badge.
    for pct in (BATTERY_PCT if not quick else (-1, 0, 50, 100)):
        s.sample(battery=pct, wifi_online=True, ai_ready=True)
        s.capture(f"status_battery_{'unknown' if pct < 0 else pct}", SETTLE_MS)
    if not quick:
        for pct in (0, 50, 100):
            s.sample(battery=pct, power=True, wifi_online=True, ai_ready=True)
            s.capture(f"status_charging_{pct}", SETTLE_MS)
        s.sample(battery=-1, power=True).capture("status_charging_unknown", SETTLE_MS)
    # The mode name is the product's text, centred in the bar, then hidden. The
    # sample is set again so that the two states do not depend on which battery
    # states the subset ran before them.
    s.sample(battery=50, wifi_online=True, ai_ready=True).advance(SETTLE_MS)
    s.name("Home").capture("status_name", 200)
    s.name(None).capture("status_name_hidden", 250)
    # English changes no status text (the bar has none), but the gate covers it.
    s.lang("en").sample(hour=7, minute=5, battery=42, wifi_online=True, ai_ready=True)
    s.capture("status_en", SETTLE_MS)
    # A product's full-bleed scene: the bar's fill goes and comes back (the backend
    # checks the fill's visibility; the gate's backdrop is black behind the bar).
    s.cmd("status_transparent 1").capture("status_transparent", SETTLE_MS)
    s.cmd("status_transparent 0")
    # Hidden again: a connecting indicator stops pulsing with the bar.
    s.sample(battery=50, wifi_connecting=True, ai_connecting=True).advance(20)
    s.status(False).capture("status_hidden", SETTLE_MS)


# The joining dot breathes 102..255 over 550 ms each way on both sides, from its
# low end: a multiple of 1100 ms is a settled low, an odd multiple of 550 ms a
# settled high. The guide's idle loop runs 1400 ms from its resting pose (the
# reference's guide_idle 0 at the page's first frame); a multiple of 1400 ms is that pose.
BREATHE_MS = 550
GUIDE_LOOP_MS = 1400
FLOW_SETTLE_MS = 60
SSID = "Mosaico-8F3A"


def build_boot_states(s: Script, quick: bool) -> None:
    """Every stage of the boot overlay in both languages, in the runtime's call order
    (mosaico_runtime_wifi_setup.c, mosaico_runtime_chrome.c)."""
    s.theme(0xF39B62).cmd("boot_theme")
    for language in ("zh", "en"):
        s.lang(language)
        s.model_boot(0).boot("boot_form").cmd("boot_show")
        # Setup: the form before the hotspot has its identity, then step 0 with it.
        s.capture(f"boot_prep_{language}", FLOW_SETTLE_MS)
        s.model_boot(0, identity=True).cmd(f"boot_identity {SSID}").boot("boot_form")
        s.capture(f"boot_scan_{language}", FLOW_SETTLE_MS)
        s.model_boot(1, identity=True).boot("boot_form").capture(f"boot_phone_{language}", FLOW_SETTLE_MS)
        s.model_boot(2, identity=True).boot("boot_form")
        s.capture(f"boot_join_{language}", 2 * BREATHE_MS)
        if not quick:
            s.capture(f"boot_join_high_{language}", BREATHE_MS)
            s.boot("boot_breathe_stop").capture(f"boot_join_still_{language}", FLOW_SETTLE_MS)
        s.model_boot(3, identity=True).boot("boot_form").capture(f"boot_ok_{language}", FLOW_SETTLE_MS)
        s.model_boot(4, identity=True).boot("boot_form").capture(f"boot_fail_{language}", FLOW_SETTLE_MS)
        if not quick:
            s.boot("boot_retry_hide").capture(f"boot_retry_hidden_{language}", FLOW_SETTLE_MS)
            # A failure before the hotspot had its identity has no QR code.
            s.model_boot(4).boot("boot_form").capture(f"boot_fail_no_qr_{language}", FLOW_SETTLE_MS)
        if language == "zh":
            boot_taps(s, quick)
        s.boot("boot_hide 200").capture(f"boot_hidden_{language}", 300)
    if not quick:
        # A theme change repaints the accent parts (chrome_theme_apply()), then
        # the step is drawn again.
        s.lang("zh").theme(0xBDA3F2).cmd("boot_theme")
        s.model_boot(0, identity=True).boot("boot_form")
        s.cmd("boot_show").capture("boot_theme_panel", 300)
        s.theme(0xF39B62).cmd("boot_theme")
        s.boot("boot_hide 200").advance(300)


def boot_taps(s: Script, quick: bool) -> None:
    """The overlay's controls report through their scene `call`s: each tap raises its
    event (mosaico_ui_gsp_boot_event()). The state's answers are the script's own calls."""
    s.model_boot(0, identity=True).boot("boot_form").advance(FLOW_SETTLE_MS)
    s.tap(275, 41, "LANG_SELECT", 1).tap(200, 41, "LANG_SELECT", 0)
    s.tap(240, 430, "PROV_PRIMARY")
    if not quick:
        s.model_boot(4, identity=True).boot("boot_form").advance(FLOW_SETTLE_MS)
        s.tap(357, 430, "PROV_RETRY").tap(123, 430, "PROV_PRIMARY")
        s.model_boot(3, identity=True).boot("boot_form").advance(FLOW_SETTLE_MS)
        s.tap(240, 430, "PROV_PRIMARY")
    s.model_boot(0, identity=True).boot("boot_form").advance(FLOW_SETTLE_MS)


def check_events(script: Script, gsp_dir: Path) -> list[str]:
    """What the surfaces reported must be exactly what the script's taps and hides ask for."""
    path = gsp_dir / "events.txt"
    seen = []
    if path.exists():
        for line in path.read_text(encoding="utf-8").splitlines():
            _, name, arg = line.split()
            seen.append((name, int(arg)))
    if seen != script.events:
        return [f"the surfaces reported {seen}, the script expects {script.events}"]
    return []


def build_guide_states(s: Script, quick: bool) -> None:
    """Every page of the guide in both languages, the practice feedback, the key hold."""
    for language in ("zh", "en"):
        s.lang(language)
        s.guide("guide_accent").guide("guide_render 0 0", step=0, right=False, feedback="hint", pose=0,
                                          key=0)
        s.guide("guide_show").capture(f"guide_0_{language}", GUIDE_LOOP_MS)
        for step in range(1, 5):
            if quick and step in (2, 4) and language == "en":
                continue
            s.guide(f"guide_render {step} 0", step=step, right=False, feedback="hint", pose=0, key=0)
            s.capture(f"guide_{step}_{language}", GUIDE_LOOP_MS)
        if not quick or language == "zh":
            # A stroke at the right edge moves the finger there (right_edge).
            s.guide("guide_render 3 0", step=3, right=False, feedback="hint", pose=0, key=0)
            s.advance(GUIDE_LOOP_MS)
            s.guide("guide_practice 5 1 1 0", right=True, feedback="keep", pose=5)
            s.capture(f"guide_3_right_{language}", FLOW_SETTLE_MS)
        # Practice on the swipe page: under way, ready, and done.
        s.guide("guide_render 0 0", step=0, right=False, feedback="hint", pose=0, key=0)
        s.advance(GUIDE_LOOP_MS)
        s.guide("guide_practice 5 0 1 0", feedback="keep", pose=5).capture(f"guide_keep_{language}", FLOW_SETTLE_MS)
        s.guide("guide_practice 10 0 2 1", feedback="release", pose=10)
        s.capture(f"guide_release_{language}", FLOW_SETTLE_MS)
        s.guide("guide_complete", feedback="done").capture(f"guide_done_{language}", FLOW_SETTLE_MS)
        if not quick:
            # A stroke outside the page's origin keeps the scene and shows the hint.
            s.guide("guide_render 1 0", step=1, right=False, feedback="hint", pose=0, key=0)
            s.advance(GUIDE_LOOP_MS)
            s.guide("guide_practice 6 0 1 0", feedback="keep", pose=6).capture(f"guide_1_keep_{language}",
                                                                              FLOW_SETTLE_MS)
            s.guide("guide_practice -1 0 0 0", feedback="hint").capture(f"guide_1_hint_{language}",
                                                                        FLOW_SETTLE_MS)
        # The key page: the hold fills the key over MOSAICO_SPEC_KEY_HOLD_MS (the
        # runtime's tick samples it every 10 ms), the practice completes.
        s.guide("guide_render 4 0", step=4, right=False, feedback="hint", pose=0, key=0).advance(20)
        for held in range(0, KEY_HOLD_MS, 10):
            s.cmd(f"guide_key_fill {held}").advance(10)
        s.cmd(f"guide_key_fill {KEY_HOLD_MS}")
        s.guide("guide_complete", feedback="done", key=100).capture(f"guide_key_done_{language}", FLOW_SETTLE_MS)
        if not quick:
            s.guide("guide_render 4 0", step=4, right=False, feedback="hint", pose=0, key=0).advance(20)
            for held in range(0, 200, 10):
                s.cmd(f"guide_key_fill {held}").advance(10)
            s.guide("guide_key_release", key=0).capture(f"guide_key_released_{language}", FLOW_SETTLE_MS)
    # The footer's calls.
    s.lang("zh").guide("guide_render 0 0", step=0, right=False, feedback="hint", pose=0, key=0)
    s.advance(FLOW_SETTLE_MS)
    # A practice stroke that starts on a footer button is the state's, not the
    # button's (mosaico_runtime_guide.c chrome_guide_touch()): GSP must not
    # turn it into the button's click. (A horizontal stroke would also move the
    # The guide must own these drags over the Home page flow.
    s.drag(123, 430, 123, 300).drag(357, 430, 357, 300)
    s.tap(357, 430, "GUIDE_NEXT").tap(123, 430, "GUIDE_SKIP")
    s.guide("guide_hide").capture("guide_hidden", FLOW_SETTLE_MS)


# --- what never settles ----------------------------------------------------------------------------

SPINNER = {"prep": (212, 146, 56), "phone": (212, 146, 56),
           "join": (212, 146, 56), "wifi": (226, 252, 28), "ai": (226, 252, 28)}
STATUS_DOT = {"phone": {"zh": 181, "en": 151}, "join": {"zh": 171, "en": 135},
              "fail": {"zh": 125, "en": 85}}   # 9 x 9 circles, y 221 (fail: 307)
# The guide's illustration is at (24, 126); the origin markers its idle loop pulses.
ORIGINS = {1: ((193, 4, 94, 5),), 2: ((204, 464, 72, 4),), 3: ((4, 164, 4, 112), (472, 164, 4, 112))}


def box_region(x, y, w, h, margin=0):
    return (x - margin, y - margin, x + w - 1 + margin, y + h - 1 + margin)


def loop_boxes(m: dict) -> list[tuple[str, tuple]]:
    """What the page's idle loop moves, while it runs: the finger and the moving card over
    their whole travel (offset 0..10), and the lit origin markers' pulse."""
    step = m["step"]
    if not m.get("loop") or step >= 4:
        return []
    boxes = []
    (x0, y0), (x1, y1) = finger_at(step, 0, False), finger_at(step, 10, False)
    boxes.append(("finger", (min(x0, x1) - 1, min(y0, y1) - 1, max(x0, x1) + 16, max(y0, y1) + 16)))
    if step == 0:
        boxes.append(("swipe card", (189, 133, 190 + 5 + 104, 134 + 126)))
    elif step == 1:
        boxes.append(("pull card", (159, 141, 160 + 160, 142 + 10 + 100)))
    for x, y, w, h in ORIGINS.get(step, ()):
        boxes.append(("origin", box_region(x, y, w, h, 1)))
    return boxes


def finger_at(step: int, offset: int, right: bool) -> tuple[int, int]:
    """Where the illustration's finger is at a loop offset, on the overlay."""
    if step == 0:
        return 24 + 170 + offset * 6, 126 + 96
    if step == 1:
        return 24 + 208, 126 + 38 + offset * 4
    return 24 + (260 if right else 156) if step == 3 else 24 + 208, 126 + 108 - offset * 4


# --- negative controls ----------------------------------------------------------------------------

def prove_bugs(script: Script, work: Path, baseline: dict) -> int:
    """Deliberate defects in the GSP frames, each of which the gate must fail: a label or a
    shape one pixel off, a level one step wide, a missing icon, pixels a few levels off, a
    QR module flipped, the language highlight on the wrong half, a progress mark missing,
    and defects in the key label and device name. A defect
    inside a box that never settles (the guide's idle loop moves the step 0 card over its
    arrow) is cleared with the box; the motion sheets show those boxes."""
    import numpy as np
    roll, bump, erase = chrome.roll, chrome.bump, chrome.restore

    def invert(image, box):
        x0, y0, x1, y1 = box
        image[y0:y1 + 1, x0:x1 + 1] = ~image[y0:y1 + 1, x0:x1 + 1]

    def frame_of(state_name):
        return np.fromfile(work / "gsp" / f"{state_name}.rgb565", dtype="<u2").reshape(H, W)

    # The gate's backdrop without any surface: the first state's frame.
    base = frame_of("base")
    bugs = [
        ("clock one pixel right", "status_clock_0941", lambda f: roll(f, (24, 10, 84, 38), 1, 0)),
        ("battery level one pixel wider", "status_battery_50",
         lambda f: roll(f, (422, 20, 437, 29), 1, 0)),
        ("Wi-Fi icon missing", "status_both_on", lambda f: erase(f, base, (336, 12, 361, 37))),
        ("AI icon pixel +3 green", "status_both_on", lambda f: bump(f, 388, 24, (0, 3, 0))),
        ("charge badge missing", "status_charging_50", lambda f: erase(f, base, (446, 17, 461, 32))),
        ("the bar's own black +1 red", "status_off", lambda f: bump(f, 200, 24, (1, 0, 0))),
        ("unknown-level dash one pixel low", "status_battery_unknown",
         lambda f: roll(f, (427, 23, 433, 27), 0, 1)),
        ("a QR module flipped", "boot_scan_zh", lambda f: invert(f, (200, 200, 204, 204))),
        ("the success title one pixel low", "boot_ok_zh", lambda f: roll(f, (24, 240, 455, 290), 0, 1)),
        ("the primary button's label missing", "boot_prep_zh",
         lambda f: erase(f, base, (192, 416, 287, 443))),
        ("the language highlight on the other half", "boot_scan_zh",
         lambda f: erase(f, frame_of("boot_scan_en"), (167, 20, 312, 62))),
        ("a done progress mark missing", "guide_2_zh", lambda f: erase(f, base * 0, (202, 33, 211, 36))),
        ("the feedback line one pixel right", "guide_done_zh",
         lambda f: roll(f, (24, 357, 455, 380), 1, 0)),
        ("the key's label one pixel right (inside P9)", "guide_key_done_zh",
         lambda f: roll(f, (214, 180, 268, 207), 1, 0)),
        ("the device name one pixel low (inside P5)", "boot_scan_zh",
         lambda f: roll(f, (24, 295, 455, 324), 0, 1)),
    ]

    def check(state, directory):
        return "baseline" if judge([state], directory, baseline, None, False)["status"] == "FAIL" else ""
    caught, total = chrome.frame_bugs(script.states, bugs, work, check)
    print(f"SURFACE GATE bugs caught: {caught} of {total}")
    return 0 if caught == total else 1


# --- motion evidence ------------------------------------------------------------------------------

# The status bar's one motion, the boot overlay's and the guide's. Everything
# else they show is a state.
SETTLED = "status_sample 9 41 1 0 1 0 50 0"
CONNECTING = "status_sample 9 41 0 1 0 1 50 0"
BOOT_SETUP = ["theme 0xF39B62", "boot_theme", "lang zh",
              f"boot_identity {SSID}", "boot_model 0 1", "boot_form"]
GUIDE_SETUP = ["theme 0xF39B62", "lang zh", "guide_accent"]


TRANSITIONS = {
    "connecting_pulse": dict(setup=["status 1", SETTLED], trigger=[CONNECTING], duration=1400, every=10,
                             crop=(326, 6, 406, 44), reset=[SETTLED, "advance 400"]),
    "boot_fade_out": dict(setup=BOOT_SETUP + ["boot_show"], trigger=["boot_hide 200"], duration=260,
                          every=10, crop=(100, 60, 380, 300), reset=["advance 300"]),
    "joining_dot_breathing": dict(
        setup=BOOT_SETUP + ["boot_show", "boot_model 2 1"], trigger=["boot_form"], duration=1100,
        every=20, crop=(130, 205, 350, 245), reset=["boot_breathe_stop", "boot_hide 0", "advance 100"]),
    "guide_fade_in": dict(setup=GUIDE_SETUP + ["guide_render 0 0"], trigger=["guide_show"],
                          duration=300, every=10, crop=(60, 10, 420, 300), reset=["guide_hide", "advance 50"]),
    "guide_idle_loop": dict(setup=GUIDE_SETUP + ["guide_render 1 0", "guide_show"], trigger=["guide_render 1 0"],
                            duration=1400, every=20, crop=(140, 0, 340, 300),
                            reset=["guide_hide", "advance 50"]),
    "guide_key_hold": dict(setup=GUIDE_SETUP + ["guide_render 4 0", "guide_show"],
                           trigger=["guide_key_fill 0"], duration=600, every=10, crop=(160, 130, 320, 260),
                           reset=["guide_key_release", "guide_hide", "advance 50"]),
}
MAPPING = {
    "connecting_pulse": "LVGL fades each indicator's mask (text_opa 110..255, 700 ms ease-in-out, "
                        "playback, infinite) over the bar's black; GSP plays the indicator's theme "
                        "colour between the pre-blended colour at 110 and the colour itself "
                        "(700 ms, alternate, iterations 0, EASE_IN_OUT). The two meet at every "
                        "multiple of 700 ms, which is where the gate's settled states sit; in "
                        "between the curves differ (D14)",
    "boot_fade_out": "LVGL fades the whole overlay (style opa, 200 ms ease-out); GSP fades the overlay's "
                     "black ground (200 ms EASE_OUT) and switches its content off at the start (O10, D15)",
    "joining_dot_breathing": "The joining dot: LVGL's lv_anim 102..255, 550 ms each way, ease-in-out, "
                             "infinite; GSP's play_opacity with the same values, alternate, EASE_IN_OUT",
    "guide_fade_in": "LVGL fades the guide in (250 ms ease-out); GSP fades its ground and shows the "
                     "page at once (D15)",
    "guide_idle_loop": "The illustration's idle loop: LVGL's C timer sets offset (now / 70) % 20 every "
                       "66 ms; GSP plays the finger, the pull card and the top marker's pulse, 700 ms "
                       "each way, linear, alternate, from the page's first frame (the phases differ)",
    "guide_key_hold": "The key hold: LVGL sets the fill's width every 10 ms tick; GSP's progress runs one "
                      "linear value tween to full over the hold (550 ms) from the first sample",
}



def motion(gsp, work: Path, out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    (out / "index.txt").write_text(
        "Motion contact sheets of the status bar, the boot overlay and the guide "
        "(tools/gsp_surface_gate.py --motion): GSP from the seam call, for review (O9); no "
        "pass or fail. GSP replays the transition once per sample at 1000 fps. What each "
        "transition does (and did in the LVGL UI):\n\n"
        + "".join(f"{name}.png: {text}\n" for name, text in MAPPING.items()), encoding="utf-8")
    for name, t in TRANSITIONS.items():
        every, duration = t["every"], t["duration"]
        frames = duration // every + 4
        lines = []
        for k in range(frames):
            lines += t["setup"] + ["advance 400"] + t["trigger"] + [f"advance {every * k}",
                                                                    f"capture m_{k:03d}"] + t["reset"]
        gsp.run(lines, work / "motion" / name / "gsp")
        chrome.motion_sheet(name, duration, frames, t["crop"], work / "motion" / name / "gsp", out)


# --- running --------------------------------------------------------------------------------------

def unsettled_boxes(state: State) -> list[tuple]:
    """The boxes of a state that never settle: the spinner turns (P4), the joining dot
    breathes and the guide's idle loop plays, so where each is at a capture follows the
    moment the simulator's frames met the seam call (a frame either way)."""
    boxes = []
    if state.model.get("guide"):
        boxes += [region for _, region in loop_boxes(state.model["guide"])]
    m = state.model.get("boot")
    if not m:
        return boxes
    stage = m["stage"]
    if stage in SPINNER or (stage == "fail" and not m["identity"]):
        x, y, size = SPINNER.get(stage, SPINNER["prep"])
        boxes.append(box_region(x, y, size, size, 1))
    if stage == "join" and not m.get("still"):
        boxes.append(box_region(STATUS_DOT["join"][m["lang"]], 221, 9, 9, 1))
    return boxes


def baseline_view(states, gsp_dir: Path) -> Path:
    """The GSP frames the baseline pins: each frame with its unsettled boxes cleared."""
    import numpy as np
    out = gsp_dir.parent / f"{gsp_dir.name}_baseline_view"
    out.mkdir(parents=True, exist_ok=True)
    for state in states:
        frame = np.fromfile(gsp_dir / f"{state.name}.rgb565", dtype="<u2").reshape(H, W).copy()
        for x0, y0, x1, y1 in unsettled_boxes(state):
            frame[y0:y1 + 1, x0:x1 + 1] = 0
        frame.astype("<u2").tofile(out / f"{state.name}.rgb565")
    return out


def judge(states, gsp_dir: Path, baseline: dict, sheets, verbose) -> dict:
    """The chrome gate's judgement over the frames with their unsettled boxes cleared."""
    view = baseline_view(states, gsp_dir)
    verdict = chrome.judge(states, view, baseline, None, verbose, baseline_path=BASELINE)
    if sheets is not None and verdict["baseline"]:
        chrome.write_sheets([state for state in states
                             if any(p.startswith(f"{state.name}:") for p in verdict["baseline"])],
                            gsp_dir, sheets)
    return verdict


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--quick", action="store_true", help="a subset (the fast test)")
    parser.add_argument("--build-dir", type=Path, default=simrun.DEFAULT_BUILD_DIR,
                        help="CMake build directory of sim/gsp")
    parser.add_argument("--work-dir", type=Path, help="keep the frames and logs here")
    parser.add_argument("--sheets", type=Path, help="write the frames of states that changed here")
    parser.add_argument("--report", type=Path, help="write the JSON report here")
    parser.add_argument("--write-baseline", action="store_true",
                        help=f"pin this full run's GSP frames in {BASELINE.relative_to(ROOT)}")
    parser.add_argument("--motion", type=Path, help="write the contact sheets here (no gate)")
    parser.add_argument("--prove-bugs", action="store_true",
                        help="apply deliberate defects to the GSP frames; pass only if each one fails")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    gsp_baseline.add_reason_argument(parser)
    args = parser.parse_args(argv)
    gsp_baseline.validate_arguments(parser, args)
    if args.write_baseline and (args.quick or args.prove_bugs):
        parser.error("--write-baseline records a full run")
    temporary = None
    work = args.work_dir
    if work is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsp-surface-gate-")
        work = Path(temporary.name)
    work.mkdir(parents=True, exist_ok=True)
    gsp = None
    started = time.monotonic()
    try:
        _, simulator = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, args.jobs)
        if "surface_gate" not in built:
            raise GateError("sim/gsp has no surface gate target; reconfigure it")
        gsp = chrome.GspRun(simulator, built, work, target="surface_gate")
        if args.motion:
            motion(gsp, work, args.motion)
            return 0
        script = build_states(args.quick)
        gsp.run(script.lines, work / "gsp")
        if args.write_baseline:
            chrome.write_baseline(script.states, baseline_view(script.states, work / "gsp"), BASELINE,
                                  TOOL, reason=args.reason)
            print(f"baseline written: {BASELINE.relative_to(ROOT)} ({len(script.states)} frames)")
        baseline = chrome.load_baseline(BASELINE)
        if args.prove_bugs:
            return prove_bugs(script, work, baseline)
        verdict = judge(script.states, work / "gsp", baseline, args.sheets, verbose=True)
        event_problems = check_events(script, work / "gsp")
        for problem in event_problems:
            print(f"EVENTS: {problem}")
        if event_problems:
            verdict["status"] = "FAIL"
        else:
            print(f"events: the {len(script.events)} taps and fade ends reported what they must")
        if args.report:
            args.report.write_text(json.dumps({
                "status": verdict["status"], "states": [state.name for state in script.states],
                "baseline_problems": verdict["baseline"], "event_problems": event_problems}, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"SURFACE GATE {verdict['status']}: {verdict['states']} states, "
              f"{verdict['failing']} differ from the baseline, in {time.monotonic() - started:.1f}s")
        return 1 if verdict["status"] == "FAIL" else 0
    except simrun.Skip as exc:
        print(f"gsp_surface_gate: skipped, {exc}", file=sys.stderr)
        return SKIP
    except (GateError, simrun.RunError) as exc:
        print(f"gsp_surface_gate: FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        if gsp:
            gsp.close()
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
