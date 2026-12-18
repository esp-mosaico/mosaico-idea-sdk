#!/usr/bin/env python3
"""The GSP port's panel gate: the control centre on GSP, held to its pinned frames, events and view.

A sibling of tools/gsp_chrome_gate.py, tools/gsp_surface_gate.py and
tools/gsp_voice_gate.py: the states and the pinned frames are this gate's,
while the machinery - the GSP run and the GSP-side baseline - is the chrome
gate's.

A script of UI-seam calls (private/mosaico_ui.h, S8) drives the GSP
implementation: sim/gsp/panel_gate.c (target mosaico_gsp_panel_gate), the GSP
implementation (src/gsp/mosaico_ui_gsp_panel.c) and the Home stage under it as
a backend of the pinned simulator at 1000 frames per second, on the system
scene linked over the gate's backdrop.

On GSP the main page is the top drawer's and every other page a layer of the
detail layer above it, over the drawer closed and hidden (GSP's open drawer,
hidden or not, takes every vertical drag inside it). The script reaches every
page the way a user does: it taps the row or Back through the simulator's
pointer input, the row reports its `call`, and the GSP side answers as the
runtime does, with the page it shows. It scrolls the Settings list and the
notifications with strokes. Every tap and stroke must raise exactly the seam
events the scene's `call`s stand for (events.txt), in order; a stroke on a
list, across a detail page or from the top edge over it raises none. The
factory-reset hold's heartbeat (RESET_HOLDING, one per GSP tick while the
finger rests) counts once per run.

Every settled state - every page and every control state, in both languages,
the lists scrolled - must show the frame parity/panel_baseline.json pins (the
handle's animated hint masked).

GSP's view is checked three ways:

- at each state, what GSP shows (view.txt): the drawer visible and open on the
  main page, closed and hidden under a detail page, visible and closed when the
  panel is closed; the detail layer with exactly the state's page; the Home page
  flow on its page;
- the order of C's view writes (the backend's trace): replayed from the closed
  panel, no prefix may show the Home screen or an empty sheet while the panel is
  open - the detail layer hides only over the drawer shown open, shows only with
  a page, never loses its last page, and the drawer hides or closes at once only
  under it;
- every frame of the transitions (main -> Settings -> Brightness and back, the
  close from a detail page and from the main page): a tap's frames are the page
  before it (the tapped control may show GSP's press shade) until they are the
  page after it; a close's frames never show the detail page again once it has
  gone, never the Home screen at once, and animate to the closed panel.

`--prove-bugs` applies deliberate defects to the GSP frames, the events, the
view records and the trace; each one has to fail. --quick runs a subset (the
fast test ui_gsp_panel_quick). Exit status 77 means skipped: the pinned GSP
tools or the esp-gsp package are not installed.
"""

from __future__ import annotations

import argparse
import copy
import json
import os
import re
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
BASELINE = ROOT / "parity" / "panel_baseline.json"
SCENARIO = "panel_gate"
TOOL = "tools/gsp_panel_gate.py"

GateError = chrome.GateError
State = chrome.State

# mosaico_ui_panel_page_t
(MAIN, CONNECTION, SETTINGS, WIFI, AI, BRIGHTNESS, VOLUME, SLEEP, LANGUAGE, NOTIFICATIONS, RESET,
 APPEARANCE, CLAW) = range(13)
PARENT = {CONNECTION: MAIN, SETTINGS: MAIN, NOTIFICATIONS: MAIN, WIFI: CONNECTION, AI: CONNECTION,
          BRIGHTNESS: SETTINGS, VOLUME: SETTINGS, SLEEP: SETTINGS, LANGUAGE: SETTINGS, RESET: SETTINGS,
          APPEARANCE: SETTINGS, CLAW: CONNECTION}
# Where each page's row is tapped (fragments/panel.json), and Back. The
# Settings list's rows move with its scroll position (SETTINGS_ROW).
ROW = {CONNECTION: (84, 426), SETTINGS: (396, 426), NOTIFICATIONS: (42, 30), WIFI: (240, 145),
       AI: (240, 211), CLAW: (240, 277)}
# App appearance (row 4) moves Haptic feedback and Factory reset down a row;
# where the product owns the mode's style navigation it hides and they move up.
SETTINGS_ROW = {BRIGHTNESS: 0, VOLUME: 1, SLEEP: 2, LANGUAGE: 3, APPEARANCE: 4, RESET: 6}
HAPTIC_ROW = 5
BACK = (42, 80)
# The tap targets whose press shade a transition's frames may show (x0, y0, x1, y1).
SETTINGS_BUTTON = (324, 396, 467, 455)
BACK_BOX = (12, 50, 71, 109)
# The lists: the viewport's top, its height, a row's height, and how far each
# scrolls (seven 66 px rows, five 80 px notifications or eight 66 px styles in
# 336 px).
LIST_TOP, LIST_H, ROW_H = 112, 336, 66
SCROLL_END = {SETTINGS: 126, NOTIFICATIONS: 60, APPEARANCE: 192}
# The auto-sleep slider (fragments/panel.json): its track, and where each of its
# six detents lies on it.
SLEEP_TRACK_X0, SLEEP_TRACK_X1, SLEEP_Y = 48, 432, 299


def sleep_detent_x(option: int) -> int:
    return SLEEP_TRACK_X0 + (SLEEP_TRACK_X1 - SLEEP_TRACK_X0) * option // 5
# The scene's compile-time accent (the `accent` theme's default), which the
# runtime-text value labels and the sliders keep (P14); the runtime's own default
# (MOSAICO_SPEC_COLOR_ACTIVITY_DEMO) truncates to it.
DEFAULT_ACCENT = 0x8CB8FF
NOTES = {
    "short": "已连接到网络",
    "long": "助手 · 已为你设置明天早上七点的闹钟，届时会提醒你起床并播报今天的天气情况。",
    "en": "The assistant could not reach the server, please try again later",
    "timer": "Timer set for 5 min",
    "mixed": "今天北京晴，最高气温 26 度",
}


def settings_row_y(index: int, scroll: int) -> int:
    """The centre of the Settings list's row on screen."""
    return LIST_TOP + ROW_H * index + ROW_H // 2 - scroll


class Script(chrome.Script):
    """Seam calls, GSP-routed taps and strokes, their settling time and captures, and a
    model of what each captured state shows, from which the geometry and the scopes
    follow."""

    def __init__(self):
        super().__init__()
        self.model = {"accent": DEFAULT_ACCENT, "lang": "zh", "page": MAIN, "open": False,
                      "sounds": True, "haptic": True, "brightness": 100, "volume": 45, "sleep": 2,
                      "managed": False, "appearance": True, "styles": 3, "style": 0,
                      "wifi": 0, "ai": 0, "binding": False, "claw": False, "ai_claw": False,
                      "address": False,
                      "notes": [], "reset": "idle",
                      "hint": False, "scroll": {SETTINGS: 0, NOTIFICATIONS: 0, APPEARANCE: 0}}
        # What the surfaces must report, in order (runtime_ui_event()); an arg of
        # None takes any value (a slider reports where GSP put its knob).
        self.events: list[tuple[str, int | None]] = []
        # The transitions whose every frame is checked: kind, frames' name, the state
        # before and after, and the tapped control's box.
        self.transitions: list[dict] = []

    def expect(self, event: str, arg: int | None = 0) -> "Script":
        self.events.append((event, arg))
        return self

    def tap(self, x: int, y: int, *events: tuple[str, int | None]) -> "Script":
        """A tap GSP routes (the GSP side only), and the events it must raise."""
        self.events += list(events)
        self.t += 120
        return self.cmd(f"tap {x} {y}")

    def press(self, x: int, y: int, ms: int, x1: int, y1: int, *events) -> "Script":
        self.events += list(events)
        self.t += ms + 60
        return self.cmd(f"press {x} {y} {ms} {x1} {y1}")

    def drag(self, x0: int, y0: int, x1: int, y1: int, *events) -> "Script":
        """A stroke GSP routes (the GSP side only: six moves 20 ms apart, released 60 ms
        after the last), and the events it must raise."""
        self.events += list(events)
        self.t += 200
        return self.cmd(f"drag {x0} {y0} {x1} {y1}")

    def lang(self, language: str) -> "Script":
        self.model["lang"] = language
        return self.cmd(f"lang {language}")

    def set(self, field: str, value: int) -> "Script":
        self.model[field] = value
        return self.cmd(f"set {field} {int(value)}")

    def note(self, text: str) -> "Script":
        self.model["notes"] = ([text] + self.model["notes"])[:5]
        return self.cmd(f"note {text}")

    def open(self) -> "Script":
        self.model["open"] = True
        return self.cmd("open").expect("PANEL_SETTLED").advance(400)

    def _closed(self) -> None:
        self.model["open"] = False
        self.model["page"] = MAIN
        self.model["scroll"][SETTINGS] = 0

    def close(self) -> "Script":
        self._closed()
        return self.cmd("close")

    def closef(self, name: str, before: str) -> "Script":
        """The runtime's close from wherever the panel is, with every frame (GSP side)."""
        self._closed()
        self.transitions.append({"kind": "close", "name": name, "before": before})
        self.events.append(("PANEL_SETTLED", 0))
        self.t += 300
        return self.cmd(f"closeframes {name} 300").advance(400)

    def scroll(self, end: bool) -> "Script":
        """A stroke up (to the list's end) or down (to its top) the page's list. The
        notifications scroll only when five of them overflow the list; fewer spring back."""
        page = self.model["page"]
        assert page in (SETTINGS, NOTIFICATIONS, APPEARANCE), page
        overflows = (page == SETTINGS or (page == NOTIFICATIONS and len(self.model["notes"]) == 5)
                     or (page == APPEARANCE and self.model["styles"] > 5))
        self.model["scroll"][page] = SCROLL_END[page] if end and overflows else 0
        y0, y1 = (400, 200) if end else (200, 400)
        self.t += 200
        return self.cmd(f"scroll {page} {-1 if end else 0} 240 {y0} 240 {y1}").advance(400)

    def _row(self, page: int) -> tuple[int, int]:
        """Where page's row is tapped; the Settings list first scrolls to where it shows
        whole."""
        if PARENT[page] != SETTINGS:
            return ROW[page]
        index = SETTINGS_ROW[page]
        if page == RESET and not self.model["appearance"]:
            index -= 1
        scroll = self.model["scroll"][SETTINGS]
        top = ROW_H * index - scroll
        if top < 0 or top + ROW_H > LIST_H:
            self.scroll(end=top >= 0)
        return 240, settings_row_y(index, self.model["scroll"][SETTINGS])

    def _enter(self, page: int) -> None:
        self.model["page"] = page
        if page in (NOTIFICATIONS, APPEARANCE):
            self.model["scroll"][page] = 0

    def nav(self, page: int) -> "Script":
        """A row of the page on top routes to page (both sides: GSP taps it)."""
        assert PARENT[page] == self.model["page"], (page, self.model["page"])
        x, y = self._row(page)
        self._enter(page)
        self.events.append(("PANEL_ROUTE", page))
        self.t += 120
        return self.cmd(f"nav {page} {x} {y}").advance(400)

    def navf(self, page: int, name: str, before: str, box: tuple) -> "Script":
        """nav, with every frame from the press on (GSP side)."""
        assert PARENT[page] == self.model["page"], (page, self.model["page"])
        x, y = self._row(page)
        self._enter(page)
        self.events.append(("PANEL_ROUTE", page))
        self.transitions.append({"kind": "tap", "name": name, "before": before, "box": box})
        self.t += 100
        return self.cmd(f"navframes {page} {x} {y} {name} 70").advance(300)

    def back(self) -> "Script":
        parent = PARENT[self.model["page"]]
        self._enter(parent)
        self.events.append(("PANEL_BACK", 0))
        self.t += 120
        return self.cmd(f"back {parent} {BACK[0]} {BACK[1]}").advance(400)

    def backf(self, name: str, before: str) -> "Script":
        parent = PARENT[self.model["page"]]
        self._enter(parent)
        self.events.append(("PANEL_BACK", 0))
        self.transitions.append({"kind": "tap", "name": name, "before": before, "box": BACK_BOX})
        self.t += 100
        return self.cmd(f"backframes {parent} {BACK[0]} {BACK[1]} {name} 70").advance(300)

    def go(self, page: int) -> "Script":
        """To page from wherever the view stands, through its parents."""
        path = [page]
        while path[-1] != MAIN:
            path.append(PARENT[path[-1]])
        while self.model["page"] not in path:
            self.back()
        for step in reversed(path[:path.index(self.model["page"])]):
            self.nav(step)
        return self

    def capture(self, name: str, settle: int) -> "Script":
        """A state; the first after a transition is where the transition ends."""
        super().capture(name, settle)
        if self.transitions and "after" not in self.transitions[-1]:
            self.transitions[-1]["after"] = name
        return self

    def hold(self, holding: bool) -> "Script":
        self.model["reset"] = "held" if holding else "idle"
        return self.cmd(f"hold {int(holding)}")


SETTLE_MS = 60


def build_states(quick: bool) -> Script:
    s = Script()
    s.cmd("refresh").cmd("sound").open()
    for language in ("zh", "en"):
        zh = language == "zh"
        s.lang(language).set("wifi", 2).set("ai", 0).cmd("refresh").advance(20)
        s.go(MAIN).capture(f"{language}_main", SETTLE_MS)
        if zh or not quick:
            s.set("sounds", False).cmd("sound").capture(f"{language}_main_sounds_off", SETTLE_MS)
            s.set("sounds", True).cmd("sound")
        # The connection pages over the Wi-Fi and AI states.
        s.go(CONNECTION).capture(f"{language}_connection", SETTLE_MS)
        if not quick:
            for wifi, ai, binding, name in ((1, 1, False, "connecting"), (0, 0, False, "offline"),
                                            (2, 2, False, "ready")):
                s.set("wifi", wifi).set("ai", ai).set("binding", binding).cmd("refresh")
                s.capture(f"{language}_connection_{name}", SETTLE_MS)
            s.set("wifi", 2).set("ai", 0).set("binding", False).cmd("refresh")
        s.go(WIFI).capture(f"{language}_wifi_online", SETTLE_MS)
        if not quick:
            for wifi, name in ((1, "connecting"), (0, "offline")):
                s.set("wifi", wifi).cmd("refresh").capture(f"{language}_wifi_{name}", SETTLE_MS)
            s.set("wifi", 2).cmd("refresh")
        s.go(AI).capture(f"{language}_ai_unavailable", SETTLE_MS)
        for wifi, ai, binding, name in ((2, 2, False, "ready"), (0, 0, False, "no_wifi"),
                                        (2, 0, True, "binding"), (2, 1, False, "connecting")):
            if quick and name not in ("ready",):
                continue
            s.set("wifi", wifi).set("ai", ai).set("binding", binding).cmd("refresh")
            s.capture(f"{language}_ai_{name}", SETTLE_MS)
        s.set("wifi", 2).set("ai", 0).set("binding", False).cmd("refresh")
        # With the ESP-Claw console the connection page offers the Claw page; with
        # ESP-Claw as the AI provider the AI row and page say so.
        if not quick:
            s.set("claw", True).go(CONNECTION).cmd("refresh")
            s.capture(f"{language}_connection_claw", SETTLE_MS)
            s.set("address", True).go(CLAW).cmd("refresh")
            s.capture(f"{language}_claw_online", SETTLE_MS)
            s.set("wifi", 0).set("address", False).cmd("refresh")
            s.capture(f"{language}_claw_offline", SETTLE_MS)
            s.set("wifi", 2).set("ai_claw", True).go(CONNECTION).cmd("refresh")
            s.capture(f"{language}_connection_claw_ai", SETTLE_MS)
            s.go(AI).capture(f"{language}_ai_claw", SETTLE_MS)
            s.set("claw", False).set("ai_claw", False).cmd("refresh")
        # Settings, its summaries' states, and each page it leads to.
        s.go(SETTINGS).capture(f"{language}_settings", SETTLE_MS)
        if not quick:
            s.set("volume", 0).set("sleep", 0).set("haptic", False).cmd("refresh")
            s.capture(f"{language}_settings_muted_never_off", SETTLE_MS)
            s.set("volume", 45).set("sleep", 4).set("haptic", True).set("brightness", 55).cmd("refresh")
            s.capture(f"{language}_settings_15min", SETTLE_MS)
            s.set("managed", 1).set("style", 2).cmd("refresh")
            s.capture(f"{language}_settings_managed_style", SETTLE_MS)
            s.set("sleep", 2).set("managed", 0).set("style", 0).set("brightness", 100).cmd("refresh")
        s.go(BRIGHTNESS).capture(f"{language}_brightness_100", SETTLE_MS)
        if not quick:
            for value in (10, 55):
                s.set("brightness", value).cmd("refresh").capture(f"{language}_brightness_{value}",
                                                                     SETTLE_MS)
            s.set("brightness", 100).cmd("refresh")
        s.go(VOLUME).capture(f"{language}_volume_45", SETTLE_MS)
        if zh or not quick:
            for value in (0, 100):
                s.set("volume", value).cmd("refresh").capture(f"{language}_volume_{value}", SETTLE_MS)
            s.set("volume", 45).cmd("refresh")
        s.go(SLEEP)
        for option in ((2, 1, 3, 4, 5, 0) if not quick else (2,)):
            name = ("never", "1", "5", "10", "15", "30")[option]
            s.set("sleep", option).cmd("refresh").capture(f"{language}_sleep_{name}", SETTLE_MS)
        if zh or not quick:
            s.set("managed", 1).cmd("refresh").capture(f"{language}_sleep_managed", SETTLE_MS)
            s.set("managed", 0)
        s.set("sleep", 2).cmd("refresh")
        s.go(APPEARANCE).capture(f"{language}_appearance", SETTLE_MS)
        if not quick:
            s.set("style", 1).cmd("refresh").capture(f"{language}_appearance_style_2", SETTLE_MS)
            s.set("style", 0).cmd("refresh")
        s.go(LANGUAGE).capture(f"{language}_language", SETTLE_MS)
        # A stroke up the list scrolls it to its end, where the Factory reset row shows
        # whole (the list scrolls 60 px); its row routes from there.
        s.go(SETTINGS).scroll(end=True).capture(f"{language}_settings_scrolled", SETTLE_MS)
        s.go(RESET).capture(f"{language}_reset", SETTLE_MS)
        if zh or not quick:
            # The hold: raised, the cancel hint, the fill at half the hold (P16).
            s.hold(True).cmd(f"fill 1500").capture(f"{language}_reset_held", 20)
            s.hold(False).capture(f"{language}_reset_released", SETTLE_MS)
        # Back on Settings, the list keeps its position until the panel returns home.
        s.go(SETTINGS)
        if not quick:
            s.capture(f"{language}_settings_scrolled_back", SETTLE_MS)
        s.scroll(end=False)
        s.go(NOTIFICATIONS).capture(f"{language}_notifications_none", SETTLE_MS)
        s.go(MAIN)
    # Notifications (their text is the runtime's, in either language). Fewer than five
    # do not fill the list: a stroke leaves it at its top.
    s.lang("zh").cmd("refresh")
    for key in ("short", "long", "en"):
        s.note(NOTES[key])
    if not quick:
        s.cmd("refresh").go(NOTIFICATIONS).scroll(end=True)
        s.capture("notifications_three_stroked", SETTLE_MS)
        s.go(MAIN)
    if not quick:
        # A product that owns its styles: no App appearance row, and Factory reset a row up.
        s.set("appearance", 0).cmd("refresh").go(SETTINGS)
        s.capture("settings_owned_styles", SETTLE_MS)
        s.go(RESET).capture("reset_owned_styles", SETTLE_MS)
        s.go(SETTINGS).scroll(end=False).go(MAIN)
        s.set("appearance", 1).cmd("refresh")
        # Eight styles overflow the list, which scrolls to the last.
        s.set("styles", 8).set("style", 7)
        for index, name in enumerate(("晨曦", "极光", "Monochrome", "暮色", "Ink", "薄荷", "Amber",
                                      "Deep ocean blue with a long name")):
            s.cmd(f"stylename {index} {name}")
        s.cmd("refresh").go(APPEARANCE).capture("appearance_eight", SETTLE_MS)
        s.scroll(end=True).capture("appearance_eight_scrolled", SETTLE_MS)
        s.go(MAIN)
        s.set("styles", 3).set("style", 0)
        for index, name in enumerate(("经典", "极简", "Night sky")):
            s.cmd(f"stylename {index} {name}")
        s.cmd("refresh")
    for key in ("timer", "mixed"):
        s.note(NOTES[key])
    s.cmd("refresh").go(NOTIFICATIONS).capture("notifications", SETTLE_MS)
    s.scroll(end=True).capture("notifications_scrolled", SETTLE_MS)
    s.go(MAIN)
    if not quick:
        # Shown again, they start at their top.
        s.go(NOTIFICATIONS).capture("notifications_again", SETTLE_MS)
        s.go(MAIN)
        # The accent the model carries: the switch follows it; the runtime-text
        # values and the sliders keep the scene's compile-time accent (P14).
        s.model["accent"] = 0xF39B62
        s.cmd("theme 0xF39B62").cmd("refresh")
        s.go(SETTINGS).capture("accent_settings", SETTLE_MS)
        s.go(BRIGHTNESS).capture("accent_brightness", SETTLE_MS)
        s.model["accent"] = DEFAULT_ACCENT
        s.cmd(f"theme 0x{DEFAULT_ACCENT:06X}").cmd("refresh")
    return s


def control_taps(s: Script, quick: bool) -> None:
    """The controls report through their scene `call`s: each tap raises its event. The
    state's answers are the script's own calls. Then the transitions, every frame."""
    s.go(MAIN)
    s.tap(240, 426, ("SOUND_TOGGLE", 0))
    s.go(SETTINGS)
    # The haptic row, then the switch itself (the row's tap target lies above it),
    # with the list scrolled to where the row shows whole.
    s.scroll(end=True)
    haptic_y = settings_row_y(HAPTIC_ROW, s.model["scroll"][SETTINGS])
    s.tap(150, haptic_y, ("HAPTIC_TOGGLE", 0)).cmd("refresh")
    s.tap(430, haptic_y, ("HAPTIC_TOGGLE", 0)).cmd("refresh")
    # Strokes on a detail page are the page's: across it, the Home page flow under the
    # layer stays on its page; from the top edge, nothing opens (the drawer is closed
    # and hidden). Neither reports anything, and the page stays as it is.
    s.drag(420, 300, 60, 300).advance(400)
    s.drag(240, 5, 240, 400).advance(400)
    s.capture("settings_after_strokes", SETTLE_MS)
    s.scroll(end=False)
    s.go(SLEEP)
    # The slider reports where GSP put its knob; the state applies the option.
    for option in ((5, 0) if not quick else (5,)):
        s.tap(sleep_detent_x(option), SLEEP_Y, ("SLIDER", option))
    s.cmd("refresh")
    s.tap(240, 418, ("SLEEP_NOW", 0))
    s.go(APPEARANCE)
    # A style row reports its index.
    s.tap(240, settings_row_y(1, 0), ("PANEL_STYLE", 1))
    s.go(LANGUAGE)
    s.tap(240, 211, ("PANEL_LANGUAGE", 1)).tap(240, 145, ("PANEL_LANGUAGE", 0))
    s.go(BRIGHTNESS)
    s.tap(240, 299, ("SLIDER", None))
    s.cmd("refresh")
    s.go(WIFI)
    s.tap(240, 418, ("WIFI_SETUP", 0))
    s.go(AI)
    s.set("wifi", 2).set("ai", 2).cmd("refresh")
    s.tap(240, 418, ("AI_CONNECT", 0))
    s.set("wifi", 2).set("ai", 0).cmd("refresh")
    s.go(RESET)
    # A hold released on the button, and one released off it.
    s.press(240, 376, 400, 240, 376, ("RESET_PRESS", 0), ("RESET_HOLDING", 1), ("RESET_RELEASE", 1))
    if not quick:
        s.press(240, 376, 300, 240, 200, ("RESET_PRESS", 0), ("RESET_HOLDING", 1),
                ("RESET_RELEASE", 0))
    # A hold whose finger moves 30 px up the button: past GSP's drag start the press is
    # a stroke, so the hold has left the button although the finger is still over it.
    s.drag(240, 376, 240, 346, ("RESET_PRESS", 0), ("RESET_HOLDING", 1), ("RESET_HOLDING", 0),
           ("RESET_RELEASE", 0)).advance(400)
    s.go(SETTINGS).scroll(end=False).go(MAIN)
    # The transitions, every frame: the main page to Settings, on to a sub-page and back,
    # back to the main page, and the close from a detail page and from the main page.
    s.capture("t_main", SETTLE_MS)
    s.navf(SETTINGS, "t_nav", "t_main", SETTINGS_BUTTON).capture("t_settings", SETTLE_MS)
    if not quick:
        brightness = (12, LIST_TOP, 467, LIST_TOP + ROW_H - 1)
        s.navf(BRIGHTNESS, "t_sub", "t_settings", brightness).capture("t_brightness", SETTLE_MS)
        s.backf("t_sub_back", "t_brightness").capture("t_settings_again", SETTLE_MS)
    s.backf("t_back", "t_settings" if quick else "t_settings_again").capture("t_main_again", SETTLE_MS)
    s.nav(SETTINGS).capture("t_settings_before_close", SETTLE_MS)
    s.closef("t_close", "t_settings_before_close").capture("t_closed", SETTLE_MS)
    s.open().capture("t_main_before_close", SETTLE_MS)
    s.closef("t_close_main", "t_main_before_close").capture("t_closed_main", SETTLE_MS)
    s.open()
    if not quick:
        # The handle's hint runs (an animation: its box is not compared). It comes
        # last, and GSP leaves a stopped hint at rest.
        s.cmd("hint 1").model["hint"] = True
        s.capture("main_hint", 700)
        s.cmd("hint 0").model["hint"] = False
    # The handle closes the drawer (the scene's drawer_close) and reports it.
    s.tap(240, 30, ("PANEL_CLOSE", 0))
    s.close().expect("PANEL_SETTLED").advance(400)
    s.capture("closed", SETTLE_MS)


def check_events(script: Script, gsp_dir: Path) -> list[str]:
    """What the surfaces reported must be exactly what the script's taps, holds and moves
    ask for; a run of the hold's heartbeat counts once."""
    path = gsp_dir / "events.txt"
    seen: list[tuple[str, int]] = []
    if path.exists():
        for line in path.read_text(encoding="utf-8").splitlines():
            _, name, arg = line.split()
            event = (name, int(arg))
            if name == "RESET_HOLDING" and seen and seen[-1] == event:
                continue
            seen.append(event)
    expected = script.events
    if len(seen) != len(expected) or any(e[0] != s[0] or (e[1] is not None and e[1] != s[1])
                                         for e, s in zip(expected, seen)):
        return [f"the panel reported {seen}, the script expects {expected}"]
    return []


# --- what GSP shows: the view, the order of its writes, the transitions' frames -------------

def expected_view(model: dict) -> dict:
    """The drawer, the detail layer, its page layers (bit n-1 for page n) and the Home page
    a state must show."""
    page = model["page"] if model["open"] else MAIN
    if model["open"] and page != MAIN:
        return {"drawer": 0, "open": 0, "detail": 1, "pages": 1 << (page - 1), "home": 0}
    return {"drawer": 1, "open": int(model["open"]), "detail": 0, "pages": 0, "home": 0}


def read_views(gsp_dir: Path) -> dict[str, dict]:
    views = {}
    path = gsp_dir / "view.txt"
    for line in path.read_text(encoding="utf-8").splitlines() if path.exists() else ():
        name, *fields = line.split()
        views[name] = {key: int(value) for key, value in (field.split("=") for field in fields)}
    return views


def check_views(script: Script, gsp_dir: Path) -> list[str]:
    views = read_views(gsp_dir)
    problems = []
    for state in script.states:
        want, got = expected_view(state.model), views.get(state.name)
        if got != want:
            problems.append(f"{state.name}: GSP shows {got}, the state needs {want}")
    return problems


TRACE = re.compile(r"^panel_gate: \d+ (panel view: .*|panel drawer: (open|close) \(animated\)|"
                   r"panel drawer settled (open|closed): NAV_PANEL_RELEASED \d|capture \S+)$")


def read_trace(log: Path) -> list[str]:
    """The view's writes and the drawer's moves, in order, from the GSP side's log."""
    lines = []
    for line in log.read_text(encoding="utf-8", errors="replace").splitlines() if log.exists() else ():
        match = TRACE.match(line)
        if match:
            lines.append(match.group(1))
    return lines


def check_trace(lines: list[str], views: dict[str, dict]) -> list[str]:
    """Replays the view's writes from the closed panel: no prefix may show the Home screen
    or an empty sheet while the panel is open, and at each capture the replay must agree
    with what GSP shows."""
    view = {"drawer": 1, "open": 0, "detail": 0, "pages": set()}
    problems: list[str] = []

    def fail(index: int, what: str) -> None:
        problems.append(f"write {index} ({lines[index]}): {what}")

    for index, line in enumerate(lines):
        if line.startswith("capture "):
            name = line.split()[1]
            got = views.get(name)
            replayed = {"drawer": view["drawer"], "open": view["open"], "detail": view["detail"],
                        "pages": sum(1 << (p - 1) for p in view["pages"])}
            if got is not None and any(got[key] != value for key, value in replayed.items()):
                fail(index, f"the writes leave {replayed}, GSP shows {got}")
            continue
        words = line.split()
        if line.startswith("panel view: page "):
            page, on = int(words[3]), words[4] == "1"
            if not on and view["detail"] and view["pages"] <= {page}:
                fail(index, "the detail layer's last page hides: an empty sheet")
            (view["pages"].add if on else view["pages"].discard)(page)
        elif line.startswith("panel view: detail "):
            on = words[3] == "1"
            if on and not view["pages"]:
                fail(index, "the detail layer shows without a page: an empty sheet")
            if not on and not (view["drawer"] and view["open"]):
                fail(index, "the detail layer hides over no open drawer: the Home screen")
            view["detail"] = int(on)
        elif line == "panel view: drawer 0" or line == "panel view: drawer close":
            if not view["detail"]:
                fail(index, "the drawer hides or closes at once outside the detail layer")
            if line.endswith("0"):
                view["drawer"] = 0
            else:
                view["open"] = 0
        elif line == "panel view: drawer 1":
            view["drawer"] = 1
        elif line == "panel view: drawer open":
            if not view["detail"]:
                fail(index, "the drawer opens at once outside the detail layer")
            view["open"] = 1
        elif line.startswith("panel drawer: "):
            if view["detail"] or not view["drawer"]:
                fail(index, "the drawer moves while it does not hold the page shown")
            view["open"] = int(" open " in f" {line} ")
        elif line.startswith("panel drawer settled "):
            view["open"] = int("settled open" in line)
    return problems


def load_raw(path: Path):
    import numpy as np
    return np.fromfile(path, dtype="<u2").reshape(H, W)


def transition_frames(gsp_dir: Path, name: str) -> list[Path]:
    """A transition's frames in order: the press's, then the rest (each file a frame that
    differs from the one before)."""
    number = re.compile(re.escape(name) + r"_(press_)?(\d{3})\.rgb565$")
    frames = []
    for path in gsp_dir.glob(f"{name}_*.rgb565"):
        match = number.match(path.name)
        if match:
            frames.append((0 if match.group(1) else 1, int(match.group(2)), path))
    return [path for _, _, path in sorted(frames)]


def check_transitions(script: Script, gsp_dir: Path) -> tuple[list[str], dict]:
    """Every frame of each transition, against the states around it."""
    import numpy as np
    problems, counts = [], {}
    for transition in script.transitions:
        name = transition["name"]
        before = load_raw(gsp_dir / f"{transition['before']}.rgb565")
        after = load_raw(gsp_dir / f"{transition['after']}.rgb565")
        frames = [load_raw(path) for path in transition_frames(gsp_dir, name)]
        counts[name] = len(frames)
        if not frames:
            problems.append(f"{name}: no frames")
            continue
        if transition["kind"] == "tap":
            x0, y0, x1, y1 = transition["box"]
            outside = np.ones((H, W), bool)
            outside[y0:y1 + 1, x0:x1 + 1] = False
            arrived = False
            for index, frame in enumerate(frames):
                is_after = bool((frame == after).all())
                is_before = bool((frame[outside] == before[outside]).all())
                if arrived and not is_after:
                    problems.append(f"{name}: frame {index} leaves the page it switched to")
                elif not (is_after or is_before):
                    problems.append(f"{name}: frame {index} is neither {transition['before']} nor "
                                    f"{transition['after']}: an intermediate frame")
                arrived = arrived or is_after
            if not arrived:
                problems.append(f"{name}: never shows {transition['after']}")
        else:
            first = load_raw(gsp_dir / f"{name}_before.rgb565")
            if not (first == before).all():
                problems.append(f"{name}: the frame before the close is not {transition['before']}")
            left = closed_seen = False
            moving = 0
            for index, frame in enumerate(frames):
                is_before = bool((frame == before).all())
                is_closed = bool((frame == after).all())
                if left and is_before:
                    problems.append(f"{name}: frame {index} shows {transition['before']} again")
                if not left and not is_before and is_closed:
                    problems.append(f"{name}: frame {index} shows the closed panel at once")
                if closed_seen and not is_closed:
                    problems.append(f"{name}: frame {index} leaves the closed panel")
                left = left or not is_before
                closed_seen = closed_seen or is_closed
                moving += not is_before and not is_closed
            if not closed_seen:
                problems.append(f"{name}: never reaches {transition['after']}")
            # The capture samples GSP's frames at the pace the host allows (a loaded
            # host sees a few of the close's frames); none means no animation.
            if moving < 1:
                problems.append(f"{name}: {moving} frames between the page and the closed panel; "
                                "the close does not animate")
            counts[name] = moving
    return problems, counts


# --- what never settles ------------------------------------------------------------------

HANDLE = (210, 0, 60, 60)


# --- negative controls ------------------------------------------------------------------

def prove_bugs(script: Script, work: Path, baseline: dict) -> int:
    """Deliberate defects in the GSP frames, the reported events, the view GSP shows, the
    order of the view's writes and a transition's frames, each of which the gate must
    fail."""
    import shutil
    roll, bump, fill = chrome.roll, chrome.bump, chrome.fill

    def replace(state_name):
        return lambda f: f.__setitem__(slice(None), load_raw(work / "gsp" / f"{state_name}.rgb565"))

    frame_bugs = [
        ("quick button label one pixel right", "zh_main", lambda f: roll(f, (60, 410, 150, 440), 1, 0)),
        ("bell icon missing", "en_main", lambda f: fill(f, (25, 13, 58, 46), 0)),
        ("Wi-Fi status label one pixel low", "zh_connection", lambda f: roll(f, (270, 130, 420, 160), 0, 1)),
        ("row separator missing", "en_connection", lambda f: fill(f, (12, 177, 467, 177), 0)),
        ("title one pixel left", "zh_settings", lambda f: roll(f, (78, 60, 401, 100), -1, 0)),
        ("summary +3 green", "zh_settings", lambda f: bump(f, 400, 143, (0, 3, 0))),
        ("the chosen sleep time missing", "zh_sleep_5", lambda f: fill(f, (12, 174, 467, 214), 0)),
        ("the sleep slider's knob one pixel right", "zh_sleep_5",
         lambda f: roll(f, (180, 285, 230, 313), 1, 0)),
        ("the selected style's check mark missing", "zh_appearance",
         lambda f: fill(f, (434, 134, 455, 155), 0)),
        ("language highlight +1 red", "en_language", lambda f: bump(f, 300, 200, (1, 0, 0))),
        ("AI button missing", "zh_ai_ready", lambda f: fill(f, (30, 395, 450, 440), 0)),
        ("reset border ring broken", "zh_reset", lambda f: fill(f, (100, 332, 140, 332), 0)),
        ("switch track pixel +1 red", "zh_settings", lambda f: bump(f, 415, 409, (1, 0, 0))),
        ("notification line one pixel right", "notifications", lambda f: roll(f, (24, 120, 455, 150), 1, 0)),
        ("value pixel changed (baseline)", "zh_brightness_100", lambda f: bump(f, 240, 180, (2, 4, 2))),
        ("the Settings list did not scroll", "zh_settings_scrolled", replace("zh_settings")),
        ("the notifications did not scroll", "notifications_scrolled", replace("notifications")),
        ("the scrolled list one pixel off", "zh_settings_scrolled",
         lambda f: roll(f, (12, 112, 467, 447), 0, 1)),
    ]

    def check(state, directory):
        return "baseline" if judge([state], directory, baseline, None, False)["status"] == "FAIL" else ""
    caught, total = chrome.frame_bugs(script.states, frame_bugs, work, check)

    def other_bug(name, check, by):
        nonlocal caught, total
        total += 1
        ok = bool(check())
        caught += ok
        print(f"{'caught' if ok else 'MISSED'} by {by if ok else 'nothing'}: {name}")

    # The events: a lost route, a wrong page, a heartbeat that never came, a release
    # reported outside the button, a stroke on a detail page that moved Home.
    lines = (work / "gsp" / "events.txt").read_text(encoding="utf-8").splitlines()

    def events_bug(name, mutate):
        directory = work / "bugs" / f"events-{total + 1}"
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "events.txt").write_text("\n".join(mutate(list(lines))) + "\n", encoding="utf-8")
        other_bug(name, lambda: check_events(script, directory), "events")

    def drop_first(kind):
        def mutate(ls):
            index = next(i for i, line in enumerate(ls) if line.split()[1] == kind)
            return ls[:index] + ls[index + 1:]
        return mutate

    def change_first(kind, arg):
        def mutate(ls):
            index = next(i for i, line in enumerate(ls) if line.split()[1] == kind)
            t, name, _ = ls[index].split()
            ls[index] = f"{t} {name} {arg}"
            return ls
        return mutate

    events_bug("a row's route lost", drop_first("PANEL_ROUTE"))
    events_bug("a row routes to the wrong page", change_first("PANEL_ROUTE", 7))
    events_bug("the hold's heartbeat never came", lambda ls: [l for l in ls if "RESET_HOLDING" not in l])
    events_bug("a release on the button reported outside it", change_first("RESET_RELEASE", 0))
    events_bug("the sounds toggle raised twice",
               lambda ls: ls[:1] + [next(l for l in ls if "SOUND_TOGGLE" in l)] + ls[1:])
    events_bug("a hold the stroke left still reported on the button",
               lambda ls: [line.replace("RESET_HOLDING 0", "RESET_HOLDING 1") for line in ls])
    events_bug("a stroke up the Settings list closed the drawer (the old P18)",
               lambda ls: ls + ["0 NAV_PANEL_RELEASED 0"])
    events_bug("a stroke across a detail page switched the Home page",
               lambda ls: ls + ["0 NAV_MODE_COMMITTED -1"])

    # What GSP shows: the drawer left visible or open under a detail page, Home moved.
    views = read_views(work / "gsp")

    def view_bug(name, state_name, field, value):
        if state_name not in views:
            return
        directory = work / "bugs" / f"view-{total + 1}"
        directory.mkdir(parents=True, exist_ok=True)
        mutated = copy.deepcopy(views)
        mutated[state_name][field] = value
        (directory / "view.txt").write_text(
            "".join(f"{key} " + " ".join(f"{k}={v}" for k, v in view.items()) + "\n"
                    for key, view in mutated.items()), encoding="utf-8")
        other_bug(name, lambda: check_views(script, directory), "the view check")

    view_bug("the drawer left visible under a detail page", "zh_settings_scrolled", "drawer", 1)
    view_bug("the drawer left open under a detail page", "zh_settings_scrolled", "open", 1)
    view_bug("the Home page moved under a detail page", "settings_after_strokes", "home", 1)
    view_bug("the detail layer left shown on the closed panel", "t_closed", "detail", 1)

    # The order of the view's writes: the drawer hidden before the detail layer covers
    # it, the detail layer hidden before the drawer shows open under it.
    trace = read_trace(work / "backend.log")

    def trace_bug(name, first, second):
        def check():
            index = next((i for i, line in enumerate(trace) if line == second), None)
            earlier = next((i for i in range(index, -1, -1) if trace[i] == first), None) \
                if index is not None else None
            if earlier is None:
                return []
            mutated = trace[:earlier] + [trace[index]] + trace[earlier:index] + trace[index + 1:]
            return check_trace(mutated, views)
        other_bug(name, check, "the write order")

    trace_bug("main -> detail hides the drawer before the detail layer shows",
              "panel view: detail 1", "panel view: drawer 0")
    trace_bug("detail -> main hides the detail layer before the drawer opens under it",
              "panel view: drawer open", "panel view: detail 0")

    # A transition's frames: the Home screen between the main page and Settings, and
    # the detail page again during the close.
    def frames_bug(name, transition_name, source_state, where):
        transition = next(t for t in script.transitions if t["name"] == transition_name)
        directory = work / "bugs" / f"frames-{total + 1}"
        directory.mkdir(parents=True, exist_ok=True)
        for path in (work / "gsp").glob("*.rgb565"):
            if path.name.startswith(transition_name + "_") or \
                    path.stem in (transition["before"], transition["after"]):
                shutil.copy(path, directory / path.name)
        frames = transition_frames(directory, transition_name)
        target = frames[max(0, len(frames) + where)] if where < 0 else frames[min(where, len(frames) - 1)]
        shutil.copy(work / "gsp" / f"{source_state}.rgb565", target)
        other_bug(name, lambda: check_transitions(
            type("S", (), {"transitions": [transition]})(), directory)[0], "the frame check")

    frames_bug("an intermediate frame shows the Home screen between main and Settings",
               "t_nav", "t_closed", -2)
    frames_bug("the detail page shows again while the panel closes", "t_close",
               "t_settings_before_close", -2)
    print(f"PANEL GATE bugs caught: {caught} of {total}")
    return 0 if caught == total else 1


# --- the GSP-side baseline ------------------------------------------------------------------

def unsettled_boxes(state: State) -> list[tuple]:
    """The boxes that never settle: the handle's hint plays, so where it is at a capture
    follows the moment the simulator's frames met the seam call."""
    if state.model.get("open") and state.model.get("page") == MAIN and state.model.get("hint"):
        x, y, w, h = HANDLE
        return [(x, y, x + w - 1, y + h - 1)]
    return []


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
    verdict = chrome.judge(states, baseline_view(states, gsp_dir), baseline, None, verbose,
                           baseline_path=BASELINE)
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
    parser.add_argument("--prove-bugs", action="store_true",
                        help="apply deliberate defects to the GSP side; pass only if each one fails")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    gsp_baseline.add_reason_argument(parser)
    args = parser.parse_args(argv)
    gsp_baseline.validate_arguments(parser, args)
    if args.write_baseline and (args.quick or args.prove_bugs):
        parser.error("--write-baseline records a full run")
    temporary = None
    work = args.work_dir
    if work is None:
        temporary = tempfile.TemporaryDirectory(prefix="gsp-panel-gate-")
        work = Path(temporary.name)
    work.mkdir(parents=True, exist_ok=True)
    gsp = None
    started = time.monotonic()
    try:
        _, simulator = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, args.jobs)
        if "panel_gate" not in built:
            raise GateError("sim/gsp has no panel gate target; reconfigure it")
        gsp = chrome.GspRun(simulator, built, work, target="panel_gate")
        script = build_states(args.quick)
        control_taps(script, args.quick)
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
        views = read_views(work / "gsp")
        view_problems = check_views(script, work / "gsp")
        trace = read_trace(work / "backend.log")
        trace_problems = check_trace(trace, views)
        frame_problems, frame_counts = check_transitions(script, work / "gsp")
        for kind, problems in (("EVENTS", event_problems), ("VIEW", view_problems),
                               ("WRITE ORDER", trace_problems), ("TRANSITION", frame_problems)):
            for problem in problems:
                print(f"{kind}: {problem}")
        if event_problems or view_problems or trace_problems or frame_problems:
            verdict["status"] = "FAIL"
        else:
            print(f"events: the {len(script.events)} taps, holds and strokes reported what they must")
            print(f"view: {len(script.states)} states show the drawer, the detail layer and Home as "
                  f"they must; {sum(line.startswith('panel view') for line in trace)} view writes in "
                  "an order that never shows the Home screen or an empty sheet")
            print("transitions: every frame is the page before or after the tap, or the close's own "
                  "animation (" + ", ".join(f"{name} {count}" for name, count in frame_counts.items())
                  + " frames)")
        if args.report:
            args.report.write_text(json.dumps({
                "status": verdict["status"], "states": [state.name for state in script.states],
                "baseline_problems": verdict["baseline"],
                "events": {"problems": event_problems, "count": len(script.events)},
                "view": view_problems, "write_order": trace_problems,
                "transitions": {"problems": frame_problems, "frames": frame_counts}}, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"PANEL GATE {verdict['status']}: {verdict['states']} states, "
              f"{verdict['failing']} differ from the baseline, in {time.monotonic() - started:.1f}s")
        return 1 if verdict["status"] == "FAIL" else 0
    except simrun.Skip as exc:
        print(f"gsp_panel_gate: skipped, {exc}", file=sys.stderr)
        return SKIP
    except (GateError, simrun.RunError) as exc:
        print(f"gsp_panel_gate: FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        if gsp:
            gsp.close()
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
