#!/usr/bin/env python3
"""Exercise ABI-v3 product composition, native callbacks and overlay ownership."""
from __future__ import annotations

import argparse
import json
import shutil
import sys
from pathlib import Path

import gsp_runtime_run as runtime
import gsp_sim_run as simrun

ROOT = Path(__file__).resolve().parents[1]


def prepare_fixture(destination: Path) -> Path:
    """Derive a two-page product from the shipping scaffold, with real providers."""
    shutil.copytree(ROOT / "examples/product_template", destination, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("build*", "managed_components", "__pycache__"))
    manifest = json.loads((destination / "product.json").read_text())
    manifest["modes"].append({"id": "second", "label": {"zh": "页面 2", "en": "Second"},
                              "styles": [{"id": "default", "label": {"zh": "默认", "en": "Default"}}]})
    manifest["adapter"]["capabilities"].append("scene")
    manifest["build"]["common_sources"].append("main/fixture_common.c")
    manifest["build"]["simulator_sources"].append("main/fixture_provider.c")
    manifest["ui"]["gsp"]["fragments"].append("ui/second.json")
    (destination / "product.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    scene = json.loads((destination / "ui/home.json").read_text())
    scene["objects"][-2]["events"] = [{"event": "click", "action": "call", "callback": "run_action"}]
    (destination / "ui/home.json").write_text(json.dumps(scene, indent=2) + "\n")
    second = {"fragment": "second", "objects": [{"type": "label", "name": "second_title", "x": 40,
              "y": 220, "w": 400, "font": "mosaico_body_24", "fg_color": "#FFFFFF",
              "text_align": "center", "text": "Second product page"}]}
    (destination / "ui/second.json").write_text(json.dumps(second, indent=2) + "\n")
    (destination / "main/fixture_common.c").write_text("int fixture_common_value(void) { return 41; }\n")
    (destination / "main/fixture_provider.c").write_text(
        "int fixture_common_value(void);\nint fixture_provider_value(void) { return fixture_common_value() + 1; }\n")
    adapter = destination / "main/product_content_adapter.c"
    source = adapter.read_text().replace("#include <string.h>", "#include <string.h>\n#include <stdio.h>")
    start = source.index("    product_context_t *product =", source.index("static bool product_tap"))
    end = source.index("\n}\n", start)
    source = source[:start] + "    (void)context; (void)ctx; (void)x; (void)y;\n    return true;" + source[end:]
    callback = '''int fixture_provider_value(void);
static bool fixture_scene_event(void *context, const mosaico_ctx_t *ctx,
                                const struct esp_gsp_event *event)
{
    (void)context;
    if (!mosaico_product_template_event_is_run_action(event)) return false;
    static unsigned count;
    fprintf(stderr, "ABI3 fixture action %u mode %u provider %d\\n",
            ++count, (unsigned)ctx->mode, fixture_provider_value());
    product_scene_update(true);
    return true;
}

'''
    source = source.replace("static const mosaico_product_ops_t PRODUCT_OPS = {", callback + "static const mosaico_product_ops_t PRODUCT_OPS = {\n    .on_scene_event = fixture_scene_event,")
    adapter.write_text(source)
    script = destination / "runtime.script"
    script.write_text("""home
wait 400
capture home
# A native GSP callback updates the bound label through the product helper.
down 240 310
wait 70
up 240 310
wait 400
capture action
swipe 400 240 80 240 12 16
wait 700
capture second
home
# The same coordinates must not deliver a product action under system UI.
swipe 240 4 240 350 12 16
wait 700
capture panel
down 240 310
wait 70
up 240 310
wait 300
# System Settings and its row beneath the product button retain ownership.
down 396 426
wait 70
up 396 426
wait 350
capture settings
down 240 290
wait 70
up 240 290
wait 350
capture system_child
down 42 80
wait 70
up 42 80
wait 300
down 42 80
wait 70
up 42 80
wait 300
home
pairing 123456 10000
wait 300
capture pairing
down 240 310
wait 70
up 240 310
wait 300
pairing_hide
guide
wait 300
capture guide
down 240 310
wait 70
up 240 310
wait 300
# The guide's own Skip control must remain responsive.
down 120 430
wait 70
up 120 430
wait 500
capture guide_dismissed
home
wait 700
down 240 310
wait 70
up 240 310
wait 300
capture resumed
# Keep a fixed guide pose as a pixel reference before any native List exists.
home
wait 700
capture before_network
guide
wait 300
down 240 240
# The first sample establishes the stroke; its next sample enters practice,
# stops the native idle tween and sets the same input-driven pose each time.
wait 16
down 240 240
wait 90
capture guide_without_network
up 240 240
home
# A real scan binds native recycled List rows. Flick them before leaving so
# both retained rows and a pending coast must retire with the boot surface.
boot 0
wait 4500
capture network_scan
# Stable GSP component key for boot_pick_list, checked through the native API.
expect_visible f15e92a8 1
swipe 240 350 240 110 8 12
down 416 38
wait 70
up 416 38
wait 600
expect_visible f15e92a8 0
# Let the intentional network-skip toast finish before comparing guide pixels.
wait 1400
guide
wait 300
down 240 240
wait 16
down 240 240
wait 90
capture guide_after_network
expect_visible f15e92a8 0
up 240 240
# The guide's Skip must also remain usable after the native network List.
down 120 430
wait 70
up 120 430
wait 600
home
wait 2000
capture home_after_network
expect_visible f15e92a8 0
# Onboard Wi-Fi only after the joined network is saved. The scan remains
# usable on an unsaved join, so retry without restarting the boot flow.
boot 0
wait 4500
wifi_save_fail 1
down 180 300
wait 80
up 180 300
wait 1950
capture network_unsaved
expect_visible 5a91e6d0 1
wait 650
expect_visible f15e92a8 1
wifi_save_fail 0
down 180 300
wait 80
up 180 300
wait 1950
expect_visible f15e92a8 0
""")
    return script


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    acceptance = out / "product-acceptance.json"
    acceptance.unlink(missing_ok=True)
    fixture = out / "product"
    script = prepare_fixture(fixture)
    if args.prepare_only:
        print(fixture)
        return 0
    code = runtime.main(["--product", str(fixture), "--script", str(script),
                         "--out", str(out), "--build-dir", str(args.build_dir.resolve())])
    if code:
        acceptance.write_text(json.dumps({"format": 1, "ok": False, "exit_code": code,
                                          "errors": ["product runtime execution failed"]}, indent=2) + "\n")
        return code
    from PIL import Image, ImageChops
    events = (out / "events.log").read_text()
    driver = (out / "driver.log").read_text()
    errors = []
    if "state: mode 1 style 0" not in events:
        errors.append("the native page swipe did not commit the second product mode")
    import re
    for description, expression in (
        ("the system Settings entry", r"panel call \d+ arg 2"),
        ("the system row overlapping the product button", r"panel call \d+ arg 7"),
        ("the child system page", r"panel view: page 7 1"),
    ):
        if re.search(expression, events) is None:
            errors.append(description + " did not receive native input")
    if events.count("panel view: drawer open") < 1:
        errors.append("native Back did not return from the system detail layer")
    expected = ["ABI3 fixture action 1 mode 0 provider 42", "ABI3 fixture action 2 mode 0 provider 42"]
    actions = [line for line in driver.splitlines() if line.startswith("ABI3 fixture action")]
    if actions != expected:
        errors.append(f"expected exactly one native action before overlays and one after: {actions!r}")
    before, after = (Image.open(out / f"{name}.png").convert("RGB").crop((40, 280, 440, 355))
                     for name in ("home", "action"))
    if ImageChops.difference(before, after).getbbox() is None:
        errors.append("the native callback did not change its bound label pixels")
    for earlier, later, region, description in (
        ("guide_without_network", "guide_after_network", (0, 80, 480, 420),
         "the network List leaked into the guide"),
        ("before_network", "home_after_network", (0, 150, 480, 440),
         "the network List leaked into resumed product content"),
    ):
        expected_image, observed_image = (
            Image.open(out / f"{name}.png").convert("RGB").crop(region)
            for name in (earlier, later))
        if ImageChops.difference(expected_image, observed_image).getbbox() is not None:
            errors.append(description)
    if "boot stage 2" not in events or "hw provisioning stop" not in events:
        errors.append("the network scan and native Skip path did not run")
    wifi_results = [line.split("hw wifi change ", 1)[1] for line in events.splitlines()
                    if "hw wifi change joined" in line]
    if wifi_results != ["joined, unsaved", "joined"]:
        errors.append(f"expected an unsaved join followed by a saved retry: {wifi_results!r}")
    report = {"format": 1, "ok": not errors, "product": str(fixture), "native_actions": actions,
              "captures": [p.name for p in out.glob("*.png")], "errors": errors}
    acceptance.write_text(json.dumps(report, indent=2) + "\n")
    for error in errors:
        print("ABI3 PRODUCT FAIL: " + error, file=sys.stderr)
    print("ABI3 PRODUCT " + ("FAIL" if errors else "PASS"))
    return bool(errors)


if __name__ == "__main__":
    raise SystemExit(main())
