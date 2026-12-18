#!/usr/bin/env python3
"""Compare the board's frame of a static GSP bundle with the simulator's frame.

usage: compare_device_frame.py BUNDLE DEVICE.png [DIFF.png]

BUNDLE is the device-test build's materialized bundle,
<build>/esp-idf/mosaico_core/gsp_devtest/mosaico_devtest.materialized.gspb: the
bundle the firmware embeds with the conversation font's catalog put back in
(tools/mosaico_font_catalog.py proves the glyph bytes are the catalog's).
DEVICE.png is an ESP-Iris screenshot (`esp_iris.py ctl screenshot`), which
expands RGB565 to 8 bits by bit replication, so the RGB565 value is exact.
The pinned simulator renders the bundle headless with no backend (the scene is
static) and the frame counts as settled once two captures agree. DIFF.png shows
device | simulator | differing pixels in magenta.

Exit status: 0 equal, 1 different, 77 the pinned simulator is not installed.
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import gsp_sim_run as run  # noqa: E402

W = H = run.WIDTH


def simulator_frame(bundle: Path):
    _, binary = run.pinned_tools()
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        sim = run.Simulator(binary, bundle, work)
        try:
            sim.backend_endpoint()
            sim.call("wait", {"frames": 5})
            first = sim.screenshot(work / "a.rgb565")
            sim.call("wait", {"frames": 5})
            second = sim.screenshot(work / "b.rgb565")
        finally:
            sim.close()
    if not (first == second).all():
        raise run.RunError("two captures of the static scene differ")
    return first


def device_frame(path: Path):
    import numpy as np
    from PIL import Image

    rgb = np.asarray(Image.open(path).convert("RGB"), np.uint16)
    if rgb.shape != (H, W, 3):
        raise run.RunError(f"{path} is {rgb.shape[1]}x{rgb.shape[0]}, not {W}x{H}")
    return ((rgb[..., 0] >> 3) << 11) | ((rgb[..., 1] >> 2) << 5) | (rgb[..., 2] >> 3)


def expand(frame):
    import numpy as np

    r, g, b = (frame >> 11) & 31, (frame >> 5) & 63, frame & 31
    return np.dstack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)]).astype(np.uint8)


def main() -> int:
    if len(sys.argv) not in (3, 4):
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    import numpy as np
    from PIL import Image

    try:
        sim = simulator_frame(Path(sys.argv[1]))
    except run.Skip as exc:
        print(f"skipped: {exc}")
        return run.SKIP
    dev = device_frame(Path(sys.argv[2]))
    differ = dev != sim
    worst = [int(np.abs(((dev >> s) & m).astype(int) - ((sim >> s) & m).astype(int)).max())
             for s, m in ((11, 31), (5, 63), (0, 31))]
    print(f"pixels differing: {int(differ.sum())} of {W * H} "
          f"({int((sim != 0).sum())} non-black in the simulator frame); "
          f"largest difference R/G/B = {worst[0]}/{worst[1]}/{worst[2]}")
    for y, x in list(zip(*np.nonzero(differ)))[:12]:
        print(f"  ({x},{y}) device {int(dev[y, x]):#06x} simulator {int(sim[y, x]):#06x}")
    if len(sys.argv) == 4:
        mask = np.zeros((H, W, 3), np.uint8)
        mask[differ] = (255, 0, 255)
        Image.fromarray(np.hstack([expand(dev), expand(sim), mask])).save(sys.argv[3])
    return 1 if differ.any() else 0


if __name__ == "__main__":
    sys.exit(main())
