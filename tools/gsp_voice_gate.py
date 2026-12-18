#!/usr/bin/env python3
"""The GSP port's voice gate (M4c): the voice card and the activation page on GSP, held to their pinned frames and answers.

A sibling of tools/gsp_chrome_gate.py and tools/gsp_surface_gate.py: the states
and the pinned frames are this gate's, while the machinery - the GSP run and the
GSP-side baseline - is the chrome gate's.

A script of UI-seam calls (private/mosaico_ui.h, S11 and S12) drives the GSP
implementation: sim/gsp/voice_gate.c (target mosaico_gsp_voice_gate), the GSP
implementation (src/gsp/mosaico_ui_gsp_voice.c) as a backend of the pinned
simulator at 1000 frames per second, on the system scene linked over the
gate's backdrop.

Every settled state's frame must be the one parity/voice_baseline.json pins,
with the bands of running bars cleared (their phase at a capture is not
reproducible; D14). The seam's answers that are not pixels - whether a point
is on the card or on the page's Later button, and whether a reply needs the
reading layout - must match the baseline too. The current app's name is
product text, drawn by its own scene step.

`--prove-bugs` applies deliberate defects to the GSP frames and to the GSP
side's answers; each one has to fail. `--motion DIR` writes the owner's contact
sheets (O9): the bars' pulse and the layout change every 10 ms. `--lines`
prints how GSP breaks each transcript into lines.

--quick runs a subset (the fast test ui_gsp_voice_quick). Exit status 77 means
skipped: the pinned GSP tools or the esp-gsp package are not installed.
"""

from __future__ import annotations

import argparse
import copy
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
BASELINE = ROOT / "parity" / "voice_baseline.json"
SCENARIO = "voice_gate"
TOOL = "tools/gsp_voice_gate.py"

GateError = chrome.GateError
State = chrome.State

# mosaico_ui_voice_label_t and the runtime's statuses (mosaico_rt_voice_status_t).
LABELS = ("connecting", "speak", "tap", "release", "thinking", "replying", "reply",
          "transcribed", "offline", "error")
STATUS = {"connecting": 1, "listening": 2, "processing": 3, "speaking": 4, "ready": 5,
          "offline": 6, "error": 7}

# Transcripts: the corpus's replies (parity/scenarios/voice_*.scn), mixed text,
# English, and the longest the runtime keeps (MOSAICO_RUNTIME_VOICE_DETAIL_CAPACITY,
# 191 bytes) in its worst case for the reading layout: capital Ws, the widest glyph
# per byte.
TEXTS = {
    "zh_short": "助手 · 好的，已为你设置明天早上七点的闹钟。",
    "zh_long": "助手 · 这是一段用于阅读验证的回复。内容超过两行后应当自动展开，手动收起后保持选择，"
               "阅读期间不会因为计时结束而消失。",
    "zh_user": "说话 · 明天早上七点叫我起床",
    "zh_mixed": "助手 · 今天北京晴，最高气温 26 度，最低 15 度。下午有微风，适合出门散步。",
    "en_reply": "XiaoZhi · Sure, I set an alarm for seven tomorrow morning. Sleep well and "
                "have a good day tomorrow!",
    "en_user": "You · wake me up at seven tomorrow",
    "worst": "XiaoZhi · " + "W" * 181,
}
CONTEXT = "时钟"


class Script(chrome.Script):
    """Seam calls, their settling time and captures, and a model of what each
    captured state shows, from which the geometry and the scopes follow."""

    def __init__(self):
        super().__init__()
        self.model = {"accent": 0xF39B62, "lang": "zh", "card": False, "page": False,
                      "focused": False, "label": None, "bars": None, "processing": False,
                      "detail": None, "assistant": False, "code": None, "auto": False}

    def lang(self, language: str) -> "Script":
        self.model["lang"] = language
        return self.cmd(f"lang {language}")

    def detail(self, key: str | None) -> "Script":
        self.model["detail"] = key
        return self.cmd("detail_none" if key is None else f"detail {TEXTS[key]}")

    def present(self, status: str, label: str, bars: bool, animate: bool, focused: bool,
                assistant: bool = False, dirty: bool = True) -> "Script":
        m = self.model
        processing = status == "processing"
        if m.get("status") != status:
            m["focused"] = focused
            m["processing"] = processing
        m["status"] = status
        m["label"] = label
        m["bars"] = {"running": bars and animate} if bars else None
        if m["detail"] is not None:
            m["assistant"] = assistant
        return self.cmd(f"present {STATUS[status]} {LABELS.index(label)} {int(bars)} {int(animate)} "
                        f"{int(processing)} {int(focused)} {int(assistant)} {int(dirty)}")

    def card(self, show: bool) -> "Script":
        self.model["card"] = show
        return self.cmd(f"card {int(show)}")

    def layout(self, focused: bool) -> "Script":
        self.model["focused"] = focused
        return self.cmd(f"layout {int(focused)}")

    def auto_expand(self) -> "Script":
        self.model["auto"] = True
        return self.cmd("auto_expand")

    def hide(self) -> "Script":
        self.model.update(card=False, detail=None, bars={"running": False}, auto=False)
        return self.cmd("hide")

    def activation(self, code: str | None, dirty: bool = True) -> "Script":
        self.model.update(card=False, page=True, code=code, bars={"running": False})
        self.model["detail"] = None
        return self.cmd(f"activation {code or '-'} {int(dirty)}")

    def page(self, show: bool) -> "Script":
        self.model["page"] = show
        return self.cmd(f"activation_page {int(show)}")


SETTLE_MS = 50
# The pulse runs 450 ms each way; its settled captures come after whole periods
# on the LVGL side, but the two animations follow different curves (D4, D14).
PULSE_MS = 900


def build_states(quick: bool) -> Script:
    s = Script()
    s.theme(0xF39B62).lang("zh").cmd(f"context {CONTEXT}")
    s.capture("base", SETTLE_MS)
    for language in ("zh", "en"):
        s.lang(language)
        zh = language == "zh"
        # Still bars first, in the first language only: LVGL's bars keep the
        # height their paused pulse had, and only never-started bars stand at
        # full height.
        s.detail(None).present("connecting", "speak", zh, False, False).card(True)
        s.capture(f"{language}_bars_still" if zh else "en_speak_still_row", SETTLE_MS)
        if zh and not quick:
            s.present("processing", "thinking", True, False, False)
            s.capture(f"{language}_bars_still_thinking", SETTLE_MS)
            s.present("listening", "speak", True, False, True)
            s.capture(f"{language}_bars_still_expanded", SETTLE_MS)
            s.layout(False)
        # Every status line, collapsed, without a transcript; the running ones
        # with their bars.
        for label, status, bars, animate in (
                ("connecting", "connecting", False, False), ("speak", "listening", True, True),
                ("tap", "listening", True, True), ("release", "listening", True, True),
                ("thinking", "processing", True, True), ("replying", "speaking", True, True),
                ("reply", "ready", False, False), ("transcribed", "ready", False, False),
                ("offline", "offline", False, False), ("error", "error", False, False)):
            if quick and label not in ("connecting", "speak", "reply", "error"):
                continue
            s.present(status, label, bars, animate, False)
            s.capture(f"{language}_{label}", SETTLE_MS)
        # The expanded row: the English states that do not fit it show shorter copy.
        for label, status in (("connecting", "connecting"), ("speak", "listening"),
                              ("tap", "listening"), ("reply", "ready")):
            if quick and label not in ("speak",):
                continue
            s.present(status, label, False, False, True)
            s.capture(f"{language}_{label}_row_expanded", SETTLE_MS)
        s.layout(False)
        # Transcripts: the user's words while thinking, a reply collapsed and in
        # the reading layout, and the worst case for the reading layout.
        user = "zh_user" if zh else "en_user"
        reply = "zh_short" if zh else "en_reply"
        s.detail(user).present("processing", "thinking", True, True, False, assistant=False)
        s.capture(f"{language}_user_thinking", SETTLE_MS)
        s.detail(reply).present("ready", "reply", False, False, False, assistant=True)
        s.capture(f"{language}_reply_collapsed", SETTLE_MS)
        s.layout(True).capture(f"{language}_reply_expanded", SETTLE_MS)
        s.layout(False)
        if zh:
            s.detail("zh_long").present("speaking", "replying", True, True, True, assistant=True)
            s.capture("zh_long_expanded", SETTLE_MS)
            s.layout(False).capture("zh_long_collapsed", SETTLE_MS)
            if not quick:
                s.detail("zh_mixed").present("ready", "reply", False, False, True, assistant=True)
                s.capture("zh_mixed_expanded", SETTLE_MS)
                s.capture("zh_mixed_scroll_top", SETTLE_MS)
                s.layout(False)
            # The runtime's own decision: each side answers whether the short
            # reply needs the reading layout (P12).
            s.detail("zh_short").present("error", "reply", False, False, False, assistant=True)
            s.auto_expand().capture("zh_short_as_runtime", SETTLE_MS)
            s.model["auto"] = False
            s.layout(False)
        elif not quick:
            s.detail("worst").present("ready", "reply", False, False, True, assistant=True)
            s.layout(True).capture("en_worst_expanded", SETTLE_MS)
            s.layout(False)
        # Error and offline keep the reply they show.
        s.detail(reply).present("error", "error", False, False, False, assistant=True)
        s.capture(f"{language}_error_reply", SETTLE_MS)
        s.detail(None).present("connecting", "connecting", False, False, False)
        # The card hides with its transcript.
        s.hide().capture(f"{language}_hidden", SETTLE_MS)
        s.layout(False)
    # The activation page: a code in both languages, the placeholder, a theme
    # change, and a code arriving while the page shows.
    s.lang("zh").activation("839471").capture("activation_zh", SETTLE_MS)
    s.lang("en").activation("839471", dirty=False).capture("activation_en", SETTLE_MS)
    if not quick:
        s.activation(None).capture("activation_placeholder", SETTLE_MS)
        s.activation("150628").capture("activation_code_update", SETTLE_MS)
        s.theme(0xBDA3F2).capture("activation_theme", SETTLE_MS).theme(0xF39B62)
    s.page(False).capture("activation_hidden", SETTLE_MS)
    return s


# The probes: a point on each edge of the floating capsule and reading card,
# plus the activation page's Later button, and just outside them.
PROBES = [(20, 312), (459, 447), (19, 360), (460, 360), (240, 311), (240, 63), (240, 64),
          (240, 448), (12, 388), (467, 447), (240, 387), (240, 448), (11, 420), (468, 420)]


def probe_lines(s: Script) -> None:
    """Both layouts' hit tests, and each side's answer on every transcript."""
    for focused in (False, True):
        # LVGL places the card at its next refresh; the runtime asks later.
        s.layout(focused).advance(20)
        for x, y in PROBES:
            s.cmd(f"probe {x} {y}")
    s.layout(False)
    for key in TEXTS:
        s.detail(key).cmd("overflows")


# --- geometry ----------------------------------------------------------------------

CONTEXT_BOX = (24, 94, 455, 151)         # the app's name (product text)
TRANSCRIPT = {False: (36, 370, 355, 429), True: (36, 132, 443, 371)}
CODE_BOX = (195, 332, 454, 372)          # the binding code's label
CODE_CARD = (24, 324, 432, 56)
BAR_BOX = {  # (x0, step, top, height) by (focused, processing), absolute
    (False, False): (334, 9, 332, 20), (False, True): (334, 9, 339, 6),
    (True, False): (334, 9, 86, 20), (True, True): (334, 9, 93, 6),
}
CARD = {False: (20, 312, 459, 447), True: (20, 64, 459, 439)}


# --- the seam's other answers ---------------------------------------------------------

def check_answers(pinned: list[dict], gsp: list[dict]) -> tuple[list[str], dict]:
    """The GSP side's hit probes and overflow answers must be the pinned ones."""
    problems = []
    if len(pinned) != len(gsp):
        problems.append(f"GSP answered {len(gsp)} times, the baseline pins {len(pinned)}")
    for index, (want, got) in enumerate(zip(pinned, gsp)):
        if want != got:
            problems.append(f"answer {index}: GSP {got}, the baseline pins {want}")
    stats = {"probes": sum("probe" in m for m in gsp), "overflows": sum("overflows" in m for m in gsp)}
    return problems, stats


# --- line breaks --------------------------------------------------------------------

def gsp_lines(image, box: tuple, pitch: int = 30) -> list[tuple[int, int, int]]:
    """GSP's lines in a transcript box: per 30 px band with ink, its first and last inked
    column (the band's start relative to the box)."""
    import numpy as np
    x0, y0, x1, y1 = box
    region = image[y0:y1 + 1, x0:x1 + 1]
    ink = region != 0
    lines = []
    for top in range(0, region.shape[0], pitch):
        band = ink[top:top + pitch]
        if band.any():
            cols = np.nonzero(band.any(axis=0))[0]
            lines.append((top, int(cols.min()), int(cols.max())))
    return lines



def report_lines(states, gsp_dir: Path) -> None:
    print("lines drawn per state (band top, first and last inked column in the box):")
    for state in states:
        m = state.model
        if not (m["card"] and m["detail"] is not None):
            continue
        box = TRANSCRIPT[m["focused"]]
        gsp_box = (box[0], box[1], 447, box[1] + (240 if m["focused"] else 60) - 1)
        print(f"  {state.name}: {gsp_lines(chrome.load_frame(gsp_dir, state.name), gsp_box)}")


# --- the GSP-side baseline -------------------------------------------------------------

def running_regions(state: State) -> list[tuple]:
    """The bands where bars run: GSP starts a playback at the frame its command arrives on,
    which the backend channel does not tie to the API channel's frame count, so their phase
    at a capture is not reproducible (D14)."""
    m = state.model
    if not (m["card"] and m["bars"] is not None and m["bars"]["running"]):
        return []
    x0, step, top, height = BAR_BOX[(m["focused"], m["processing"])]
    return [(x0 + step * i - 1, top - 1, x0 + step * i + 5, top + height) for i in range(5)]


def frame_digest(state: State, gsp_dir: Path) -> str:
    """The SHA-256 of a state's raw GSP frame, with the running bars' bands cleared."""
    import hashlib
    import numpy as np
    frame = np.fromfile(gsp_dir / f"{state.name}.rgb565", dtype="<u2").reshape(H, W).copy()
    for x0, y0, x1, y1 in running_regions(state):
        frame[max(y0, 0):y1 + 1, max(x0, 0):x1 + 1] = 0
    return hashlib.sha256(frame.astype("<u2").tobytes()).hexdigest()


def write_baseline(states: list[State], gsp_dir: Path, answers: list[dict], *, reason: str) -> None:
    note = (f"GSP regression frames and probe answers from {TOOL} --write-baseline "
            "(full run): SHA-256 of each state's 480x480 raw RGB565 frame with the "
            "running bars' bands cleared because their capture phase varies (D14). "
            + gsp_baseline.SOURCE)
    chrome.write_baseline(states, gsp_dir, BASELINE, TOOL, lambda state: frame_digest(state, gsp_dir),
                          {"answers": answers}, note, reason=reason)


def judge(states, gsp_dir: Path, baseline: dict, sheets, verbose) -> dict:
    return chrome.judge(states, gsp_dir, baseline, sheets, verbose,
                        lambda state: frame_digest(state, gsp_dir), BASELINE)


# --- negative controls ------------------------------------------------------------------

def prove_bugs(script: Script, work: Path, baseline: dict, gsp_measures: list[dict]) -> int:
    """Deliberate defects in the GSP frames and answers, each of which the gate must fail."""
    roll, bump, fill = chrome.roll, chrome.bump, chrome.fill
    frame_bugs = [
        ("status label one pixel right", "zh_reply", lambda f: roll(f, (70, 324, 320, 358), 1, 0)),
        ("bot icon missing", "en_error", lambda f: fill(f, (36, 328, 63, 355), 0)),
        ("expand icon +3 green", "zh_connecting", lambda f: bump(f, 418, 340, (0, 3, 0))),
        ("End label one pixel low", "zh_reply_collapsed", lambda f: roll(f, (376, 388, 436, 424), 0, 1)),
        ("still bar one pixel taller", "zh_bars_still", lambda f: roll(f, (334, 330, 338, 354), 0, -1)),
        ("capsule backdrop +1 red", "en_offline", lambda f: bump(f, 240, 340, (1, 0, 0))),
        ("QR module flipped", "activation_zh", lambda f: fill(f, (60, 170, 62, 172), 0xFFFF)),
        ("activation title one pixel left", "activation_en", lambda f: roll(f, (130, 64, 350, 104), -1, 0)),
        ("transcript pixel changed", "zh_reply_expanded", lambda f: bump(f, 100, 150, (2, 4, 2))),
        ("the page's hint line missing", "activation_en", lambda f: fill(f, (208, 162, 455, 191), 0)),
    ]

    def check(state, directory):
        return "baseline" if judge([state], directory, baseline, None, False)["status"] == "FAIL" else ""
    caught, total = chrome.frame_bugs(script.states, frame_bugs, work, check)
    # The seam's answers: a card edge one pixel off, a Later hit lost, a reply kept
    # collapsed.
    answer_bugs = []
    probes = [i for i, m in enumerate(gsp_measures) if "probe" in m]
    overs = [i for i, m in enumerate(gsp_measures) if "overflows" in m]

    def flip(index, key):
        def mutate(ms):
            ms[index][key] = (not ms[index][key]) if isinstance(ms[index][key], bool) else 0
        return mutate
    if probes:
        answer_bugs.append(("card edge one pixel off", flip(probes[0], "card")))
        later = next((i for i in probes if gsp_measures[i]["activation"] == 1), None)
        if later is not None:
            answer_bugs.append(("Later hit lost", flip(later, "activation")))
    if overs:
        answer_bugs.append(("a long reply kept collapsed", flip(overs[1], "overflows")))
    for name, mutate in answer_bugs:
        total += 1
        measures = copy.deepcopy(gsp_measures)
        mutate(measures)
        problems, _ = check_answers(baseline.get("answers", []), measures)
        caught += bool(problems)
        print(f"{'caught' if problems else 'MISSED'}: {name}{' (answers)' if problems else ''}")
    print(f"VOICE GATE bugs caught: {caught} of {total}")
    return 0 if caught == total else 1


# --- motion evidence ------------------------------------------------------------------

LISTEN = ["lang zh", "detail_none", f"context {CONTEXT}", "present 2 1 1 1 0 0 0 0", "card 1"]
TRANSITIONS = {
    # name: (setup lines, trigger lines, duration ms, crop (x0, y0, x1, y1))
    "bars_listening": (["lang zh", "detail_none", f"context {CONTEXT}", "present 1 0 0 0 0 0 0 0",
                        "card 1", "advance 50"], ["present 2 1 1 1 0 0 0 0"], 1500,
                       (320, 318, 390, 366)),
    "bars_thinking": (["lang zh", "detail_none", f"context {CONTEXT}", "present 1 0 0 0 0 0 0 0",
                       "card 1", "advance 50"], ["present 3 4 1 1 1 0 0 0"], 1000,
                      (320, 318, 390, 366)),
    "bars_expanded": (["lang zh", "detail_none", f"context {CONTEXT}", "present 1 0 0 0 0 0 0 0",
                       "card 1", "advance 50"], ["present 4 5 1 1 0 1 0 0"], 1000,
                      (320, 72, 390, 120)),
    "layout_expand": ([*LISTEN, "advance 50"], ["layout 1"], 60, (0, 48, 480, 456)),
}
MAPPING = {
    "bars_listening": "LVGL scales each bar's height (72..256/256 around its middle, 450 ms ease-in-out, "
                      "playback, infinite, 140 ms apart, repainted at most every 50 ms); GSP plays each "
                      "bar's height and y itself (450 ms, alternate, repeating, EASE_IN_OUT, 140 ms "
                      "apart) at every frame (D4, D14)",
    "bars_thinking": "the thinking bars, 6 px: the same pulse on a short bar",
    "bars_expanded": "the bars in the expanded status row, 20 px",
    "layout_expand": "both switch layouts at once, with no motion",
}
RESET = ["hide", "layout 0", "advance 300"]



def motion(gsp, work: Path, out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    (out / "index.txt").write_text(
        "Voice card motion contact sheets (tools/gsp_voice_gate.py --motion): GSP every 10 ms "
        "from the seam call, for review (O9); no pass or fail. GSP replays the transition once "
        "per frame at 1000 fps. What each transition does (and did in the LVGL UI):\n\n"
        + "".join(f"{name}.png: {text}\n" for name, text in MAPPING.items()), encoding="utf-8")
    for name, (setup, trigger, duration, crop) in TRANSITIONS.items():
        frames = duration // 10 + 4
        lines = ["theme 0xF39B62"]
        for k in range(frames):
            lines += setup + trigger + [f"advance {10 * k}", f"capture m_{k:03d}"] + RESET
        gsp.run(lines, work / "motion" / name / "gsp")
        chrome.motion_sheet(name, duration, frames, crop, work / "motion" / name / "gsp", out, columns=4)


# --- running ------------------------------------------------------------------------

def read_measures(directory: Path) -> list[dict]:
    path = directory / "measures.json"
    return json.loads(path.read_text(encoding="utf-8")) if path.exists() else []


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--quick", action="store_true", help="a subset (the fast test)")
    parser.add_argument("--build-dir", type=Path, default=simrun.DEFAULT_BUILD_DIR,
                        help="CMake build directory of sim/gsp")
    parser.add_argument("--work-dir", type=Path, help="keep the frames and logs here")
    parser.add_argument("--sheets", type=Path, help="write the frames of states that changed here")
    parser.add_argument("--report", type=Path, help="write the JSON report here")
    parser.add_argument("--write-baseline", action="store_true",
                        help=f"pin this full run's GSP frames and answers in {BASELINE.relative_to(ROOT)}")
    parser.add_argument("--motion", type=Path, help="write the contact sheets here (no gate)")
    parser.add_argument("--lines", action="store_true", help="print GSP's line breaks")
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
        temporary = tempfile.TemporaryDirectory(prefix="gsp-voice-gate-")
        work = Path(temporary.name)
    work.mkdir(parents=True, exist_ok=True)
    gsp = None
    started = time.monotonic()
    try:
        _, simulator = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, args.jobs)
        if "voice_gate" not in built:
            raise GateError("sim/gsp has no voice gate target; reconfigure it")
        gsp = chrome.GspRun(simulator, built, work, target="voice_gate")
        if args.motion:
            motion(gsp, work, args.motion)
            return 0
        script = build_states(args.quick)
        probe_lines(script)
        gsp.run(script.lines, work / "gsp")
        gsp_measures = read_measures(work / "gsp")
        if args.write_baseline:
            write_baseline(script.states, work / "gsp", gsp_measures, reason=args.reason)
            print(f"baseline written: {BASELINE.relative_to(ROOT)} ({len(script.states)} frames)")
        baseline = chrome.load_baseline(BASELINE)
        if args.prove_bugs:
            return prove_bugs(script, work, baseline, gsp_measures)
        verdict = judge(script.states, work / "gsp", baseline, args.sheets, verbose=True)
        answers, stats = check_answers(baseline.get("answers", []), gsp_measures)
        for problem in answers:
            print(f"ANSWERS: {problem}")
        print(f"answers: {stats['probes']} hit probes and {stats['overflows']} overflow answers"
              + (" differ from the baseline" if answers else " are the pinned ones"))
        if answers:
            verdict["status"] = "FAIL"
        if args.lines:
            report_lines(script.states, work / "gsp")
        if args.report:
            args.report.write_text(json.dumps({
                "status": verdict["status"], "states": [state.name for state in script.states],
                "baseline_problems": verdict["baseline"], "answers": {"problems": answers, **stats}}, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"VOICE GATE {verdict['status']}: {verdict['states']} states, "
              f"{verdict['failing']} differ from the baseline, in {time.monotonic() - started:.1f}s")
        return 1 if verdict["status"] == "FAIL" else 0
    except simrun.Skip as exc:
        print(f"gsp_voice_gate: skipped, {exc}", file=sys.stderr)
        return SKIP
    except (GateError, simrun.RunError) as exc:
        print(f"gsp_voice_gate: FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        if gsp:
            gsp.close()
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
