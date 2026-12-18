#!/usr/bin/env python3
"""The GSP port's chrome gate (M4c): the seam's small chrome surfaces on GSP, held to their pinned frames.

A script of UI-seam calls (private/mosaico_ui.h) drives the GSP implementation
of the toast, the wake-guard pill, the position dots, the home bar, the
brightness and volume HUD and the screen-off overlay: sim/gsp/chrome_gate.c,
the GSP implementation (src/gsp/mosaico_ui_gsp_chrome.c) as a backend of the
pinned simulator at 1000 frames per second, on the system scene linked over the
gate's backdrop (sim/gsp/gate_backdrop.json).

Every settled state's frame must be the one parity/chrome_baseline.json pins,
by its SHA-256; the pinned simulator reproduces them byte for byte. These are
native GSP regression references for the current scene.

A deliberate change of the scene, of src/gsp/ or of the pinned GSP tools
therefore ends with reviewing the frames (`--sheets DIR` writes every state
whose frame changed) and writing the baseline again (`--write-baseline`, a
full run).

`--prove-bugs` applies deliberate defects to the GSP frames; each must fail.
`--motion DIR` writes the owner's contact sheets (O9): every surface's show
and hide every 10 ms; there is no pass or fail for them.

--quick runs a subset (the fast test ui_gsp_chrome_quick). Exit status 77
means skipped: the pinned GSP tools or the esp-gsp package are not installed.
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import gsp_sim_run as simrun  # noqa: E402
import gsp_baseline  # noqa: E402

SKIP = simrun.SKIP
W = H = 480
BASELINE = ROOT / "parity" / "chrome_baseline.json"
SCENARIO = "chrome_gate"
DOT_COUNT = 6


class GateError(RuntimeError):
    pass


# --- the states -------------------------------------------------------------------------------

@dataclass
class State:
    name: str
    t_ms: int
    model: dict


class Script:
    """Seam calls, their settling time and captures, and a model of what each captured
    state shows, from which the geometry and the scopes follow."""

    def __init__(self):
        self.lines: list[str] = []
        self.states: list[State] = []
        self.t = 0
        self.toasts: list[str] = []
        self.model = {"toast": None, "accent": 0xF39B62, "lang": "zh", "pill": None,
                      "dots": None, "bar": None, "hud": None, "off": False}

    def cmd(self, line: str) -> "Script":
        self.lines.append(line)
        return self

    def advance(self, ms: int) -> "Script":
        self.lines.append(f"advance {ms}")
        self.t += ms
        return self

    def capture(self, name: str, settle: int) -> "Script":
        self.advance(settle)
        self.lines.append(f"capture {name}")
        self.states.append(State(name, self.t, copy.deepcopy(self.model)))
        return self

    def theme(self, accent: int) -> "Script":
        self.model["accent"] = accent
        return self.cmd(f"theme 0x{accent:06X}")

    def lang(self, language: str) -> "Script":
        self.model["lang"] = language
        if self.model["pill"]:
            self.model["pill"] = language   # the shown pill is relabelled
        return self.cmd(f"lang {language}")

    def toast_show(self, text: str) -> "Script":
        self.toasts.append(text)
        self.model["toast"] = {"index": len(self.toasts) - 1, "accent": self.model["accent"]}
        return self.cmd(f"toast_show {text}")

    def toast_hide(self) -> "Script":
        self.model["toast"] = None
        return self.cmd("toast_hide")

    def pill(self, show: bool) -> "Script":
        if show:
            self.model["pill"] = self.model["lang"]
            return self.cmd("pill_show")
        self.model["pill"] = None
        return self.cmd("pill_hide")

    def dots(self, mode: int | None, count: int = 0) -> "Script":
        self.model["dots"] = None if mode is None else {"mode": mode, "count": count,
                                                        "accent": self.model["accent"]}
        return self.cmd("dots_hide" if mode is None else f"dots_show {mode} {count}")

    def bar(self, line: str, pose: dict | None) -> "Script":
        self.model["bar"] = pose
        return self.cmd(line)

    def hud(self, kind: str | None, value: int = 0) -> "Script":
        if kind is None:
            self.model["hud"] = None
            return self.cmd("hud_hide")
        self.model["hud"] = {"kind": kind, "value": value, "lang": self.model["lang"]}
        return self.cmd(f"hud_show {kind} {value}").cmd(f"hud_follow {value * 100}")

    def off(self, on: bool) -> "Script":
        self.model["off"] = on
        return self.cmd(f"off {int(on)}")


# Box widths 176, 220, 373 (the text runs over the padding) and 56; 156, 135 (odd),
# 246 and 373 (the text runs out of the box).
TOASTS = {
    "zh": ["已连接到网络", "已同步时间 09:41", "语音助手已就绪，请说出你的问题", "好"],
    "en": ["Connected", "Try again", "Timer set for 5 min",
           "The assistant could not reach the server, please try again later"],
}
HUD_VALUES = (0, 1, 50, 99, 100)


def build_states(quick: bool) -> Script:
    s = Script()
    s.theme(0xF39B62).lang("zh").capture("base", 20)
    # Toasts: several strings in each language, a theme change, hidden.
    for language in ("zh", "en"):
        s.lang(language)
        # Quick keeps the third Chinese toast (--prove-bugs --quick bumps its fill).
        shown = TOASTS[language][:3 if language == "zh" else 2] if quick else TOASTS[language]
        for index, text in enumerate(shown):
            s.toast_show(text).capture(f"toast_{language}_{index + 1}", 250)
    if not quick:
        s.theme(0xBDA3F2).capture("toast_theme", 20).theme(0xF39B62)
    s.toast_hide().capture("toast_hidden", 20)
    # The wake-guard pill in both languages, a language switch while shown, hidden.
    s.lang("zh").pill(True).capture("pill_zh", 250)
    s.lang("en").capture("pill_en_relabelled", 20)
    s.pill(False).capture("pill_hidden", 250)
    s.pill(True).capture("pill_en", 250).pill(False).advance(250)
    # Dots: every count with every selection; a re-grab during the fade-out; hidden.
    for count in ((1, 3, 6) if quick else range(1, DOT_COUNT + 1)):
        for mode in (range(count) if not quick else sorted({0, count - 1})):
            s.dots(mode, count).capture(f"dots_{count}_{mode}", 150)
        s.dots(None).advance(300)
    s.dots(0, 3).advance(150).dots(None).advance(100).dots(1, 3).capture("dots_regrab", 150)
    s.dots(None).capture("dots_hidden", 300)
    # The home bar: shown, lifted (idle and armed), dragged, released, hidden.
    s.bar("homebar_show", {"dx": 0, "up": 0, "opa": 108}).capture("homebar_shown", 20)
    s.bar("advance 0", {"dx": 0, "up": 30, "opa": 180}).capture("homebar_lifted", 20)
    s.bar("advance 0", {"dx": 0, "up": 60, "opa": 255}).capture("homebar_lifted_armed", 20)
    if not quick:
        s.bar("advance 0", {"dx": 120, "up": 0, "opa": 204}).capture("homebar_dragged", 20)
        s.bar("advance 0", {"dx": 0, "up": 0, "opa": 108}).capture("homebar_released", 200)
    s.bar("homebar_hide", None).capture("homebar_hidden", 300)
    # The HUD: brightness and volume at 0, 1, 50, 99 and 100 in both languages.
    for language in ("zh", "en"):
        s.lang(language)
        # Quick: brightness 0 and 100 in Chinese, volume 1 and 99 in English.
        for kind in ("bri", "vol") if not quick else (("bri",) if language == "zh" else ("vol",)):
            values = HUD_VALUES if not quick else ((1, 99) if kind == "vol" else (0, 100))
            for value in values:
                s.hud(kind, value).capture(f"hud_{kind}_{value}_{language}", 150)
            s.hud(None).advance(250)
    s.hud("vol", 50).advance(150).hud(None).advance(60).hud("vol", 60).capture("hud_regrab", 150)
    s.hud(None).capture("hud_hidden", 250)
    # The screen-off overlay.
    s.off(True).capture("off_on", 250).off(False).capture("off_off", 250)
    return s


# --- running the GSP side ----------------------------------------------------------------------

class GspRun:
    """The pinned simulator (API channel on a Unix socket, the backend on a free loopback
    port) and the chrome gate backend; stops what it started."""

    def __init__(self, simulator: Path, built: dict, work: Path, target: str = "chrome_gate"):
        self.simulator, self.built, self.target = simulator, built, target
        self.work = Path(tempfile.mkdtemp(prefix="cg", dir=os.environ.get("TMPDIR", "/tmp")))
        self.logs = work

    def run(self, lines: list[str], out: Path) -> None:
        out.mkdir(parents=True, exist_ok=True)
        script = self.work / "script.txt"
        script.write_text("\n".join(lines) + "\n", encoding="utf-8")
        ready = self.work / "ready.json"
        ready.unlink(missing_ok=True)
        sim = backend = None
        try:
            sim = simrun.start([str(self.simulator), "--bundle", self.built[self.target + "_bundle"],
                                "--headless", "--frames", "0", "--fps", "1000", "--fail-on-error",
                                "--api-listen", "unix://api.sock",
                                "--backend-listen", f"tcp://127.0.0.1:{simrun.free_port()}",
                                "--ready-file", str(ready)],
                               self.logs / "simulator.log", cwd=self.work, stdin=subprocess.DEVNULL,
                               stdout=subprocess.DEVNULL)
            deadline = time.monotonic() + simrun.STARTUP_TIMEOUT
            while True:
                try:
                    info = json.loads(ready.read_text(encoding="utf-8"))
                    if info.get("pid") == sim.pid and (self.work / "api.sock").exists():
                        break
                except (OSError, ValueError):
                    pass
                if sim.poll() is not None or time.monotonic() > deadline:
                    raise GateError("the simulator did not start: "
                                    + (self.logs / "simulator.log").read_text(errors="replace")[-800:])
                time.sleep(0.05)
            backend = simrun.start([self.built[self.target], "--endpoint", info["backend"], "--api",
                                    "api.sock", str(script), str(out.resolve())],
                                   self.logs / "backend.log", cwd=self.work, stdout=subprocess.DEVNULL)
            try:
                code = backend.wait(timeout=900)
            except subprocess.TimeoutExpired:
                raise GateError("the GSP side did not finish") from None
            if code:
                raise GateError("the GSP side failed:\n"
                                + (self.logs / "backend.log").read_text(errors="replace")[-2000:])
            errors = [line for line in (self.logs / "backend.log").read_text(errors="replace").splitlines()
                      if "mosaico_ui_gsp:" in line]
            if errors:
                raise GateError("the GSP chrome reported failed writes:\n" + "\n".join(errors[:10]))
        finally:
            simrun.stop(backend)
            simrun.stop(sim)

    def close(self) -> None:
        for name in ("script.txt", "ready.json", "api.sock"):
            (self.work / name).unlink(missing_ok=True)
        try:
            self.work.rmdir()
        except OSError:
            pass



# --- the pinned frames ------------------------------------------------------------------------------

def decode_image(data: bytes):
    import numpy as np
    if len(data) != W * H * 2:
        raise ValueError(f"frame has {len(data)} bytes, expected {W * H * 2}")
    return np.frombuffer(data, dtype="<u2").reshape(H, W)


def to_rgb(image):
    import numpy as np
    v = image.astype(np.int32)
    r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
    return np.stack(((r * 255 + 15) // 31, (g * 255 + 31) // 63,
                     (b * 255 + 15) // 31), axis=-1).astype(np.uint8)


def load_frame(directory: Path, name: str):
    return decode_image((directory / f"{name}.rgb565").read_bytes())


def frame_digest(path: Path) -> str:
    """The SHA-256 of a raw RGB565 frame, as the baseline pins it."""
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_baseline(states: list[State], gsp_dir: Path, path: Path = BASELINE,
                   tool: str = "tools/gsp_chrome_gate.py", digest=None, extra: dict | None = None,
                   note: str | None = None, *, reason: str) -> None:
    """Pin every state's frame (and, for a gate that has them, its other answers)."""
    source = gsp_baseline.provenance(ROOT, reason)
    note = note or (f"GSP regression frames from {tool} --write-baseline (full run): "
                    "SHA-256 of each state's 480x480 raw RGB565 frame. "
                    + gsp_baseline.SOURCE)
    digest = digest or (lambda state: frame_digest(gsp_dir / f"{state.name}.rgb565"))
    frames = {state.name: digest(state) for state in states}
    lines = ["{", ' "format": 1,', f' "note": {json.dumps(note)},', f' "provenance": {json.dumps(source)},', f' "states": {len(frames)},',
             ' "frames": {']
    items = list(frames.items())
    lines += [f'  {json.dumps(name)}: {json.dumps(value)}' + ("," if index < len(items) - 1 else "")
              for index, (name, value) in enumerate(items)]
    lines += [" }" + ("," if extra else "")]
    for index, (key, values) in enumerate((extra or {}).items()):
        # One entry per line.
        lines += [f' {json.dumps(key)}: [']
        lines += [f'  {json.dumps(value, ensure_ascii=False)}' + ("," if k < len(values) - 1 else "")
                  for k, value in enumerate(values)]
        lines += [" ]" + ("," if index < len(extra) - 1 else "")]
    lines += ["}"]
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def check_baseline(states: list[State], gsp_dir: Path, baseline: dict, digest=None) -> list[str]:
    """States whose GSP frame is not the one the baseline pins."""
    digest = digest or (lambda state: frame_digest(gsp_dir / f"{state.name}.rgb565"))
    frames = baseline.get("frames", {})
    problems = []
    for state in states:
        recorded, found = frames.get(state.name), digest(state)
        if recorded is None:
            problems.append(f"{state.name}: not in the baseline")
        elif recorded != found:
            problems.append(f"{state.name}: the GSP frame is {found[:12]}, the baseline pins "
                            f"{recorded[:12]}")
    return problems


def write_sheets(states: list[State], gsp_dir: Path, sheets: Path) -> None:
    """Each state's GSP frame as a PNG, for review."""
    from PIL import Image
    sheets.mkdir(parents=True, exist_ok=True)
    for state in states:
        Image.fromarray(to_rgb(load_frame(gsp_dir, state.name))).save(sheets / f"{state.name}.png")


def judge(states: list[State], gsp_dir: Path, baseline: dict, sheets: Path | None, verbose: bool,
          digest=None, baseline_path: Path = BASELINE) -> dict:
    """Every state's GSP frame against the one the baseline pins."""
    problems = check_baseline(states, gsp_dir, baseline, digest)
    changed = [state for state in states if any(p.startswith(f"{state.name}:") for p in problems)]
    if sheets is not None and changed:
        write_sheets(changed, gsp_dir, sheets)
    if verbose:
        for problem in problems:
            print(f"BASELINE: {problem}")
        if problems:
            print("BASELINE: GSP's own output changed. Review the frames (--sheets DIR); if the change "
                  "is a deliberate one of the scene, of src/gsp/ or of the pinned GSP tools, write the "
                  f"baseline again with --write-baseline ({baseline_path.relative_to(ROOT)}).")
    return {"status": "FAIL" if problems else "PASS", "states": len(states), "baseline": problems,
            "failing": len(changed)}


def load_baseline(path: Path) -> dict:
    if not path.exists():
        raise GateError(f"{path.relative_to(ROOT)} is missing; run --write-baseline")
    return json.loads(path.read_text(encoding="utf-8"))


# --- negative controls ------------------------------------------------------------------------------

def roll(image, box, dx, dy):
    import numpy as np
    x0, y0, x1, y1 = box
    region = image[y0:y1 + 1, x0:x1 + 1].copy()
    image[y0:y1 + 1, x0:x1 + 1] = np.roll(np.roll(region, dx, axis=1), dy, axis=0)


def bump(image, x, y, levels):
    r, g, b = int(image[y, x]) >> 11, (int(image[y, x]) >> 5) & 63, int(image[y, x]) & 31
    image[y, x] = (min(r + levels[0], 31) << 11) | (min(g + levels[1], 63) << 5) | min(b + levels[2], 31)


def fill(image, box, value):
    x0, y0, x1, y1 = box
    image[y0:y1 + 1, x0:x1 + 1] = value


def restore(image, reference, box):
    x0, y0, x1, y1 = box
    image[y0:y1 + 1, x0:x1 + 1] = reference[y0:y1 + 1, x0:x1 + 1]


def frame_bugs(states: list[State], bugs: list, work: Path, check) -> tuple[int, int]:
    """Apply each (name, state, mutation) to a copy of the state's GSP frame; `check(state,
    directory)` must fail it. Bugs on states the run does not have are skipped."""
    import shutil
    import numpy as np
    caught = total = 0
    by_name = {state.name: state for state in states}
    for name, state_name, mutate in bugs:
        state = by_name.get(state_name)
        if state is None:
            continue
        total += 1
        directory = work / "bugs" / f"{state_name}-{total}"
        if directory.exists():
            shutil.rmtree(directory)
        directory.mkdir(parents=True)
        frame = np.fromfile(work / "gsp" / f"{state_name}.rgb565", dtype="<u2").reshape(H, W).copy()
        mutate(frame)
        frame.astype("<u2").tofile(directory / f"{state_name}.rgb565")
        failed = check(state, directory)
        caught += bool(failed)
        print(f"{'caught' if failed else 'MISSED'}: {name} ({state_name}{': ' + failed if failed else ''})")
    return caught, total


def prove_bugs(script: Script, work: Path, baseline: dict) -> int:
    """Deliberate defects in the GSP frames, each of which the gate must fail: a surface one
    pixel off, one solid pixel three levels off, a translucent fill three levels off, a
    missing surface, a label one pixel off and a fill line one pixel off."""
    import numpy as np
    base = np.fromfile(work / "gsp" / "base.rgb565", dtype="<u2").reshape(H, W)
    bugs = [
        ("toast box one pixel right", "toast_zh_1", lambda f: roll(f, (150, 77, 330, 130), 1, 0)),
        ("HUD track pixel +3 green", "hud_vol_1_en", lambda f: bump(f, 414, 250, (0, 3, 0))),
        ("toast fill +3 green", "toast_zh_3", lambda f: bump(f, 240, 122, (0, 3, 0))),
        ("selected dot's fill +3 green", "dots_3_0", lambda f: bump(f, 220, 442, (0, 3, 0))),
        ("pill label one pixel right", "pill_zh", lambda f: roll(f, (124, 88, 357, 115), 1, 0)),
        ("home bar missing", "homebar_shown", lambda f: restore(f, base, (200, 460, 280, 470))),
        ("off overlay pixel +1 red", "off_on", lambda f: bump(f, 240, 240, (1, 0, 0))),
        ("HUD fill one pixel low", "hud_vol_99_en", lambda f: roll(f, (404, 176, 427, 364), 0, 1)),
    ]

    def check(state, directory):
        verdict = judge([state], directory, baseline, None, verbose=False)
        return "baseline" if verdict["status"] == "FAIL" else ""
    caught, total = frame_bugs(script.states, bugs, work, check)
    print(f"CHROME GATE bugs caught: {caught} of {total}")
    return 0 if caught == total else 1


# --- motion evidence ------------------------------------------------------------------------------

TRANSITIONS = {
    # name: (setup lines, trigger lines, duration ms, crop (x0, y0, x1, y1))
    "toast_show": (["lang zh"], ["toast_show 已连接到网络"], 180, (100, 50, 380, 160)),
    "toast_hide": (["lang zh", "toast_show 已连接到网络", "advance 250"], ["toast_hide"], 30, (100, 50, 380, 160)),
    "pill_show": (["lang zh"], ["pill_show"], 150, (90, 50, 390, 160)),
    "pill_hide": (["lang zh", "pill_show", "advance 250"], ["pill_hide"], 200, (90, 50, 390, 160)),
    "dots_show": ([], ["dots_show 1 3"], 120, (160, 400, 320, 480)),
    "dots_hide": (["dots_show 1 3", "advance 150"], ["dots_hide"], 250, (160, 400, 320, 480)),
    "homebar_show": ([], ["homebar_show"], 30, (160, 400, 320, 480)),
    "homebar_hide": (["homebar_show", "advance 20"], ["homebar_hide"], 250, (160, 400, 320, 480)),
    "homebar_release": (["homebar_show", "advance 20"], ["advance 0"], 120,
                        (160, 400, 320, 480)),
    "hud_show": (["lang en"], ["hud_show vol 50", "hud_follow 5000"], 100, (0, 0, 480, 480)),
    "hud_hide": (["lang en", "hud_show vol 50", "hud_follow 5000", "advance 150"], ["hud_hide"], 160,
                 (0, 0, 480, 480)),
    "hud_follow": (["lang en", "hud_show vol 20", "hud_follow 2000", "advance 150"],
                   ["hud_show vol 80", "hud_follow 8000"], 60, (380, 150, 460, 380)),
    "off_on": ([], ["off 1"], 150, (0, 0, 480, 480)),
    "off_off": (["off 1", "advance 250"], ["off 0"], 120, (0, 0, 480, 480)),
}
RESET = ["toast_hide", "pill_hide", "dots_hide", "homebar_hide", "hud_hide", "off 0", "advance 300"]
MAPPING = {
    "toast_show": "LVGL fades the toast in as a group (180 ms ease-out) as it rises 90 -> 79; GSP tweens the "
                  "fixed-width box's fill opacity (180 ms EASE_OUT) and the rise (EASE_OUT), the border "
                  "switches on (the text is not drawn yet)",
    "toast_hide": "both hide at once",
    "pill_show": "LVGL: group fade in, 150 ms ease-out; GSP: box fill 150 ms EASE_OUT, text and border "
                 "switch on",
    "pill_hide": "LVGL: group fade out, 200 ms ease-out; GSP: box fill 200 ms EASE_OUT, text and border "
                 "switch off",
    "dots_show": "fills: LVGL 120 ms ease-out, GSP 120 ms EASE_OUT",
    "dots_hide": "fills: LVGL 250 ms ease-out, GSP 250 ms EASE_OUT",
    "homebar_show": "both at once",
    "homebar_hide": "fill: LVGL 250 ms ease-out, GSP 250 ms EASE_OUT",
    "homebar_release": "LVGL's stretched bar springs back over 120 ms (linear); GSP's plain pill never "
                       "moved (P2)",
    "hud_show": "LVGL: group fade in, 100 ms ease-out; GSP: the ground fades in 100 ms EASE_OUT, the native "
                "progress, text and icons switch on",
    "hud_hide": "LVGL: group fade out, 160 ms ease-out; GSP: the ground fades out 160 ms EASE_OUT, the "
                "progress, text and icons switch off",
    "hud_follow": "fill line: LVGL 60 ms linear, GSP the native progress's value tween, 60 ms LINEAR",
    "off_on": "black fill: LVGL 150 ms ease-out, GSP 150 ms EASE_OUT",
    "off_off": "black fill: LVGL 120 ms ease-out, GSP 120 ms EASE_OUT",
}



def motion_sheet(name: str, duration: int, frames: int, crop: tuple, directory: Path, out: Path,
                 columns: int = 1) -> None:
    """The GSP frames m_000.. of one transition, every 10 ms, in `columns` columns."""
    from PIL import Image, ImageDraw
    x0, y0, x1, y1 = crop
    scale = 1 if (x1 - x0) <= 300 else 0.5
    cw, ch = int((x1 - x0) * scale), int((y1 - y0) * scale)
    rows = (frames + columns - 1) // columns
    sheet = Image.new("RGB", (columns * (cw + 60) + 10, rows * (ch + 4) + 40), (24, 24, 24))
    draw = ImageDraw.Draw(sheet)
    draw.text((4, 2), f"{name} ({duration} ms), GSP", fill=(230, 230, 230))
    for k in range(frames):
        cx, cy = (k % columns) * (cw + 60) + 50, 40 + (k // columns) * (ch + 4)
        tile = Image.fromarray(to_rgb(load_frame(directory, f"m_{k:03d}"))[y0:y1, x0:x1])
        if scale != 1:
            tile = tile.resize((cw, ch), Image.NEAREST)
        sheet.paste(tile, (cx, cy))
        draw.text((cx - 46, cy), f"{10 * k} ms", fill=(230, 230, 230))
    sheet.save(out / f"{name}.png")
    print(f"motion {name}: {frames} frames -> {out / (name + '.png')}")


def motion(gsp: GspRun, work: Path, out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    (out / "index.txt").write_text(
        "Chrome show/hide contact sheets (tools/gsp_chrome_gate.py --motion): GSP every 10 ms "
        "from the seam call, for review (O9); no pass or fail. GSP replays the transition once "
        "per frame at 1000 fps. What each transition does (and did in the LVGL UI):\n\n"
        + "".join(f"{name}.png: {text}\n" for name, text in MAPPING.items()), encoding="utf-8")
    for name, (setup, trigger, duration, crop) in TRANSITIONS.items():
        frames = duration // 10 + 4
        # One replay per frame, the transition from its settled start each time.
        lines = ["theme 0xF39B62"]
        for k in range(frames):
            lines += setup + trigger + [f"advance {10 * k}", f"capture m_{k:03d}"] + RESET
        gsp.run(lines, work / "motion" / name / "gsp")
        motion_sheet(name, duration, frames, crop, work / "motion" / name / "gsp", out)


# --- command line ---------------------------------------------------------------------------------------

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
    parser.add_argument("--motion", type=Path, help="write the show/hide contact sheets here (no gate)")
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
        temporary = tempfile.TemporaryDirectory(prefix="gsp-chrome-gate-")
        work = Path(temporary.name)
    work.mkdir(parents=True, exist_ok=True)
    gsp = None
    started = time.monotonic()
    try:
        _, simulator = simrun.pinned_tools()
        component = simrun.package_dir()
        built = simrun.build(args.build_dir, component, args.jobs)
        if "chrome_gate" not in built:
            raise GateError("sim/gsp has no chrome gate target; reconfigure it")
        record = json.loads(Path(built["chrome_gate_link_record"]).read_text(encoding="utf-8"))
        scene = json.loads(Path(built["chrome_gate_link_record"]).with_name(
            record["scene"] + ".json").read_text(encoding="utf-8"))
        dots = [obj for obj in scene["objects"] if re.fullmatch(r"dot\d_on", obj.get("name", ""))]
        core = ROOT / "components" / "mosaico_core"
        max_modes = int(re.search(r"#define MOSAICO_SPEC_MAX_MODES (\d+)", (
            core / "include" / "mosaico_content_adapter.h").read_text(encoding="utf-8")).group(1))
        gsp_dots = int(re.search(r"#define MOSAICO_UI_GSP_DOT_COUNT (\d+)u", (
            core / "src" / "gsp" / "mosaico_ui_gsp.h").read_text(encoding="utf-8")).group(1))
        if not len(dots) == gsp_dots == DOT_COUNT == max_modes:
            raise GateError(f"the scene has {len(dots)} dots, MOSAICO_UI_GSP_DOT_COUNT is {gsp_dots}; "
                            f"MOSAICO_SPEC_MAX_MODES is {max_modes}")
        gsp = GspRun(simulator, built, work)
        if args.motion:
            motion(gsp, work, args.motion)
            return 0
        script = build_states(args.quick)
        gsp.run(script.lines, work / "gsp")
        if args.write_baseline:
            write_baseline(script.states, work / "gsp", reason=args.reason)
            print(f"baseline written: {BASELINE.relative_to(ROOT)} ({len(script.states)} frames)")
        baseline = load_baseline(BASELINE)
        if args.prove_bugs:
            return prove_bugs(script, work, baseline)
        verdict = judge(script.states, work / "gsp", baseline, args.sheets, verbose=True)
        if args.report:
            args.report.write_text(json.dumps({
                "status": verdict["status"], "states": [state.name for state in script.states],
                "baseline_problems": verdict["baseline"]}, indent=1,
                ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"CHROME GATE {verdict['status']}: {verdict['states']} states, "
              f"{verdict['failing']} differ from the baseline, in {time.monotonic() - started:.1f}s")
        return 1 if verdict["status"] == "FAIL" else 0
    except simrun.Skip as exc:
        print(f"gsp_chrome_gate: skipped, {exc}", file=sys.stderr)
        return SKIP
    except (GateError, simrun.RunError) as exc:
        print(f"gsp_chrome_gate: FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        if gsp:
            gsp.close()
        if temporary:
            temporary.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
