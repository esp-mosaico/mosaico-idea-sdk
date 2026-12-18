#!/usr/bin/env python3
"""Write the GSP device-test scenes: static patterns that make a device frame
comparable with the simulator's frame of the same bundle.

It exercises what the GSP port relies on to render identically on the ESP32-S31
and in the simulator: glyph coverage in several text/background colour pairs
(the S31 SIMD glyph kernel had a device-only colour defect in GSP 1.0), icon
glyphs, translucent fills at several opacities over colour bars (the blend),
large opaque fills (hardware-accelerated paths), and GSP's own rounded shapes,
circles and borders.

conversation.scene.json sets conversation text (decision O13): the conversation
font, whose pack the device maps from the `font` partition's catalog, in six
colour pairs, with Latin, digits, CJK and full-width punctuation and the two
codepoints LVGL draws through its fallback (U+76F9, U+7BDD).

usage: make_scene.py [--check]   (writes or checks tools/gsp_device_test/scene/)
"""
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent / "scene"


def c565(r5, g6, b5):
    """#RRGGBB of an RGB565 level, bit-replicated so gspc keeps it exact (O4)."""
    return "#%02X%02X%02X" % ((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2))


BLACK, WHITE = c565(0, 0, 0), c565(31, 63, 31)
BARS = [c565(31, 0, 0), c565(0, 63, 0), c565(0, 0, 31), WHITE, c565(16, 32, 16), c565(31, 40, 6)]
PAIRS = [  # (text, background)
    (WHITE, BLACK), (BLACK, WHITE), (c565(31, 40, 6), c565(2, 6, 10)),
    (c565(8, 60, 30), c565(6, 12, 6)), (c565(31, 63, 0), c565(24, 4, 4)), (c565(10, 58, 14), c565(12, 4, 20)),
]
ICONS = ["mosaico_icon_wifi_26", "mosaico_icon_bot_26", "mosaico_icon_battery_32", "mosaico_icon_volume_28",
         "mosaico_icon_sun_28", "mosaico_icon_bell_34", "mosaico_icon_settings_34", "mosaico_icon_check_22"]
ICON_COLOURS = [WHITE, c565(31, 40, 6), c565(8, 60, 30), c565(31, 63, 0), c565(20, 44, 31),
                c565(31, 20, 20), BLACK, c565(12, 50, 12)]


def bars():
    objs = [{"type": "rect", "x": i * 80, "y": 0, "w": 80, "h": 120, "bg_color": col} for i, col in enumerate(BARS)]
    for i, (opa, col) in enumerate(zip((51, 102, 153, 204, 240), (BLACK, WHITE, BLACK, WHITE, BLACK))):
        objs.append({"type": "rect", "x": 0, "y": 6 + 24 * i, "w": 480, "h": 16, "bg_color": col, "opacity": opa})
    return {"fragment": "bars", "note": "Colour bars under translucent bands at opacities 51..240: the blend.",
            "objects": objs}


def text():
    objs = []
    for i, (fg, bg) in enumerate(PAIRS):
        x, y = (i % 3) * 160, 124 + (i // 3) * 80
        objs.append({"type": "rect", "x": x, "y": y, "w": 160, "h": 80, "bg_color": bg})
        objs.append({"type": "label", "x": x + 8, "y": y + 8, "w": "content", "font": "mosaico_body_24",
                     "fg_color": fg, "text_align": "left", "text": "Mosaico 12:30"})
        objs.append({"type": "label", "x": x + 8, "y": y + 44, "w": "content", "font": "mosaico_emphasis_20",
                     "fg_color": fg, "text_align": "left", "text": "设置 网络 连接"})
    return {"fragment": "text", "note": "Static text in six colour pairs: glyph coverage and the glyph kernel.",
            "objects": objs}


def icons():
    objs = [{"type": "rect", "x": 0, "y": 288, "w": 480, "h": 60, "bg_color": c565(10, 20, 10)}]
    for i, (name, col) in enumerate(zip(ICONS, ICON_COLOURS)):
        objs.append({"type": "label", "x": 12 + 58 * i, "y": 297, "icon": name, "fg_color": col})
    return {"fragment": "icons", "note": "Icon-font glyphs in several colours over a flat band.", "objects": objs}


def shapes():
    objs = [{"type": "rect", "x": 0, "y": 352, "w": 240, "h": 128, "bg_color": c565(6, 12, 20)}]
    x = 8
    for r in (2, 9, 12, 16, 20):
        objs.append({"type": "rect", "x": x, "y": 360, "w": 40, "h": 40, "radius": r, "bg_color": c565(31, 40, 6)})
        objs.append({"type": "rect", "x": x, "y": 410, "w": 40, "h": 40, "radius": r, "bg_color": BLACK,
                     "border_color": WHITE, "border_width": 2})
        x += 46
    for i, (d, col) in enumerate(((9, WHITE), (22, c565(8, 60, 30)), (28, c565(31, 63, 0)), (40, c565(20, 44, 31)))):
        objs.append({"type": "rect", "x": 250 + 56 * i, "y": 370, "w": d, "h": d, "radius": d // 2, "bg_color": col})
    for i, opa in enumerate((64, 128, 190)):
        objs.append({"type": "rect", "x": 250 + 76 * i, "y": 420, "w": 70, "h": 50, "radius": 12,
                     "bg_color": WHITE, "opacity": opa})
    return {"fragment": "shapes", "note": "GSP's own rounded rects, borders, circles and translucent pills.",
            "objects": objs}


CONVERSATION = [
    "你好，我是 Mosaico。", "打个盹，篝火边聊天。", "温度 23.5°C，湿度 61%",
    "“好的！”——《说明书》", "Hello, world? 0123456789", "语音助手正在聆听……",
]


def conversation():
    objs = []
    for i, ((fg, bg), line) in enumerate(zip(PAIRS, CONVERSATION)):
        y = i * 80
        objs.append({"type": "rect", "x": 0, "y": y, "w": 480, "h": 80, "bg_color": bg})
        for j, text in enumerate((line, CONVERSATION[(i + 3) % len(CONVERSATION)])):
            name = f"conv_{i}_{j}"
            objs.append({"type": "label", "name": name, "x": 12, "y": y + 8 + 34 * j, "w": 456,
                         "font": "mosaico_conversation_24", "text_scope": "conversation",
                         "font_charset": "*", "fg_color": fg, "text_align": "left", "text": text,
                         "bind": name, "bind_target": "text"})
    return {"fragment": "conversation",
            "note": "Conversation text in six colour pairs. Runtime labels, as the toast's is, so "
                    "their glyphs come from the catalog the device maps from `font` (static text "
                    "would carry its own glyphs in the bundle).",
            "objects": objs}


def conversation_scene():
    return {
        "note": "GSP device-test scene for conversation text (tools/gsp_device_test/make_scene.py). "
                "Built only with -D MOSAICO_GSP_DEVICE_TEST_SCENE=<this file>; the device maps the "
                "system scene's catalog, and its frame must equal the simulator's.",
        "screen": "devtest", "w": 480, "h": 480, "screen_bg": BLACK, "swipe": False,
        "fragments": ["fragments/conversation.json"],
    }


def scene():
    return {
        "note": "GSP device-test scene (tools/gsp_device_test/make_scene.py). Built only with "
                "-D MOSAICO_GSP_DEVICE_TEST_SCENE=<this file>; the device frame must equal the simulator's.",
        "screen": "devtest", "w": 480, "h": 480, "screen_bg": BLACK, "swipe": False,
        "fragments": ["fragments/bars.json", "fragments/text.json", "fragments/icons.json", "fragments/shapes.json"],
    }


def files():
    out = {"devtest.scene.json": scene(), "conversation.scene.json": conversation_scene()}
    for frag in (bars(), text(), icons(), shapes(), conversation()):
        out[f"fragments/{frag['fragment']}.json"] = frag
    return {k: json.dumps(v, ensure_ascii=False, indent=1) + "\n" for k, v in out.items()}


def main():
    check = "--check" in sys.argv[1:]
    stale = []
    for rel, content in files().items():
        path = ROOT / rel
        if check:
            if not path.is_file() or path.read_text(encoding="utf-8") != content:
                stale.append(rel)
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    if stale:
        print("stale: " + ", ".join(stale) + " (run tools/gsp_device_test/make_scene.py)")
        return 1
    print("GSP device-test scenes " + ("up to date" if check else f"written to {ROOT}"))
    return 0


sys.exit(main())
