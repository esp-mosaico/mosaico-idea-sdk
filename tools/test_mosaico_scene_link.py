#!/usr/bin/env python3
"""Tests of tools/mosaico_scene_link.py, the GSP scene linker, and of the
committed system scene (components/mosaico_core/ui). No GSP tool is needed."""

from __future__ import annotations

import json
import sys
import tempfile
import struct
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import mosaico_scene_link as link  # noqa: E402
import mosaico_scene_product_api as product_api  # noqa: E402
from mosaico_scene_link import LinkError  # noqa: E402

gsp_fonts = link.gsp_fonts
icon_font = link.icon_font
SYSTEM_SCENE = ROOT / "components" / "mosaico_core" / "ui" / "system.scene.json"


def text_label(**fields) -> dict:
    label = {"type": "label", "x": 10, "y": 20, "w": "content", "font": "mosaico_body_24",
             "fg_color": "#FFFFFF", "text": "Mosaico"}
    label.update(fields)
    return label


class SceneFiles:
    """A scene and its fragments in a temporary directory."""

    def __init__(self, fragments: list[list[dict]], **scene):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        names = []
        for index, objects in enumerate(fragments):
            name = f"f{index}.json"
            (self.root / name).write_text(json.dumps({"fragment": f"f{index}", "objects": objects}),
                                          encoding="utf-8")
            names.append(name)
        content = {"screen": "test", "w": 480, "h": 480, "screen_bg": "#000000", "fragments": names}
        content.update(scene)
        self.scene = self.root / "scene.json"
        self.scene.write_text(json.dumps(content), encoding="utf-8")

    def __enter__(self) -> "SceneFiles":
        return self

    def __exit__(self, *exc) -> None:
        self.directory.cleanup()


class LinkerRuleTests(unittest.TestCase):
    catalog = link.FontCatalog()  # fonts are read once for every test

    def link(self, fragments: list[list[dict]], catalog: link.FontCatalog | None = None,
             **scene) -> link.Linked:
        with SceneFiles(fragments, **scene) as files:
            return link.link(files.scene, catalog=catalog or self.catalog)

    def refuses(self, fragments: list[list[dict]], message: str,
                catalog: link.FontCatalog | None = None, **scene) -> None:
        with self.assertRaises(LinkError) as caught:
            self.link(fragments, catalog, **scene)
        self.assertIn(message, str(caught.exception))

    def test_component_keys_are_gsp_fnv1a(self) -> None:
        # Keys gspc 0.5.0 generated for these names (GSP_OBJ_KEY_*).
        self.assertEqual(link.fnv1a32("icon"), 0xE64015F0)
        self.assertEqual(link.fnv1a32("wordmark"), 0xF02F1918)
        self.assertEqual(link.fnv1a32("pa"), 0x504E588A)

    def test_colours_must_be_exact_rgb565(self) -> None:
        self.assertEqual(link.rgb565("#FFFFFF", "c"), 0xFFFF)
        self.assertEqual(link.rgb565("#000000", "c"), 0)
        self.assertEqual(link.rgb565("#F7BE8C", "c"), (30 << 11) | (47 << 5) | 17)
        for bad, hint in (("#F80000", "#FF0000"), ("#101820", "#101821")):
            with self.assertRaises(LinkError) as caught:
                link.rgb565(bad, "c")
            self.assertIn(hint, str(caught.exception))
        for bad in ("#FFF", "white", "#FFFFFFFF", 0xFFFF, None):
            with self.assertRaises(LinkError):
                link.rgb565(bad, "c")
        link.check_colours({"bg_color": "#FFFFFF", "themes": {"t": {"type": "color", "default": "#000000"}},
                            "text": "#123456"}, "o")
        for bad in ({"border_color": "#F80000"}, {"items": [{"fg_color": "#010101"}]},
                    {"themes": {"t": {"type": "color", "default": "#F80000"}}}, {"screen_bg": "#F8F8F8"}):
            with self.assertRaises(LinkError):
                link.check_colours(bad, "o")
        self.refuses([[text_label(fg_color="#F80000")]], "not an exact RGB565 value")
        self.refuses([[text_label()]], "not an exact RGB565 value", screen_bg="#101820")
        self.refuses([[{"type": "rect", "x": 0, "y": 0, "w": 4, "h": 4, "bg_color": "#F80000"}]],
                     "bg_color")

    def test_themes_name_runtime_colours(self) -> None:
        themes = {"accent": {"type": "color", "default": "#8CBAFF", "dynamic": True}}
        linked = self.link([[text_label(name="t", fg_color={"theme": "accent"}),
                             {"type": "rect", "x": 0, "y": 0, "w": 4, "h": 4, "bg_color": {"theme": "accent"},
                              "border_color": {"theme": "accent"}, "border_width": 1}]], themes=themes)
        label = linked.labels[0]
        self.assertEqual((label.fg, label.theme), (link.rgb565("#8CBAFF", "c"), "accent"))
        self.assertEqual(linked.scene["themes"], themes)
        self.assertEqual(linked.scene["objects"][0]["fg_color"], {"theme": "accent"})
        self.refuses([[text_label(fg_color={"theme": "other"})]], "does not name a colour theme",
                     themes=themes)
        self.refuses([[{"type": "rect", "x": 0, "y": 0, "w": 4, "h": 4, "bg_color": {"theme": "accent"}}]],
                     "declared: none")
        self.refuses([[text_label()]], "not an exact RGB565 value",
                     themes={"accent": {"type": "color", "default": "#8CB8FF", "dynamic": True}})
        self.refuses([[text_label()]], "lower-case identifier", themes={"Accent": {"type": "color",
                                                                                  "default": "#FFFFFF"}})
        self.refuses([[text_label()]], "states its default", themes={"accent": {"type": "color"}})

    def test_labels_record_whether_they_start_hidden(self) -> None:
        linked = self.link([[{"type": "container", "name": "box", "x": 5, "y": 6, "w": 100, "h": 40,
                              "hidden": True, "bind": "box_visible", "bind_target": "visible"},
                             text_label(name="inner", parent_name="box", x=1, y=2),
                             text_label(name="own", hidden=True), text_label(name="shown", text="S")]])
        self.assertEqual([(label.name, label.hidden, label.x, label.y) for label in linked.labels],
                         [("inner", True, 6, 8), ("own", True, 10, 20), ("shown", False, 10, 20)])

    def test_underlays_link_below_the_scene(self) -> None:
        with SceneFiles([[text_label(name="own")]]) as files:
            underlay = files.root / "under.json"
            underlay.write_text(json.dumps({"fragment": "under", "objects": [
                {"type": "rect", "name": "bar", "x": 0, "y": 0, "w": 60, "h": 60, "bg_color": "#FF0000"}]}),
                encoding="utf-8")
            linked = link.link(files.scene, catalog=self.catalog, underlays=[underlay])
            self.assertEqual([obj["name"] for obj in linked.scene["objects"]], ["bar", "own"])
            with mock.patch("sys.stdout"):
                self.assertEqual(link.main([str(files.scene), "--underlay", str(underlay), "-o",
                                            str(files.root / "out" / "test.json")]), 0)
            scene = json.loads((files.root / "out" / "test.json").read_text(encoding="utf-8"))
            self.assertEqual(scene["objects"][0]["name"], "bar")

    def test_fragments_merge_in_the_declared_order(self) -> None:
        first = [text_label(name="a", text="A"), {"type": "rect", "name": "r", "x": 0, "y": 0,
                                                  "w": 4, "h": 4, "bg_color": "#FFFFFF"}]
        second = [text_label(name="b", text="B")]
        linked = self.link([first, second])
        self.assertEqual([obj.get("name") for obj in linked.scene["objects"]], ["a", "r", "b"])
        self.assertEqual([label.fragment for label in linked.labels], ["f0", "f1"])
        self.assertNotIn("fragments", linked.scene)
        self.assertEqual(linked.scene["screen"], "test")
        linked = self.link([second, first])
        self.assertEqual([obj.get("name") for obj in linked.scene["objects"]], ["b", "a", "r"])

    def test_names_binds_and_parents_are_checked_across_fragments(self) -> None:
        self.refuses([[text_label(name="a")], [text_label(name="a")]], "collides")
        self.refuses([[text_label(name="a-b")], [text_label(name="a_b")]], "C macro")
        with mock.patch.object(link, "fnv1a32", lambda name: 7):
            self.refuses([[text_label(name="a")], [text_label(name="b")]], "component key")
        runtime = {"bind": "t", "text": "", "w": 60, "font_charset": "0123456789"}
        self.refuses([[text_label(name="x", **runtime)], [text_label(name="y", **runtime)]],
                     "bind 't' is also declared by f0.json")
        self.link([[text_label(name="x", **runtime), text_label(name="y", **runtime)]])
        self.refuses([[text_label(parent=0)]], "name the parent")
        self.refuses([[text_label(parent_name="nowhere")]], "is not in the scene")
        container = {"type": "container", "name": "box", "x": 100, "y": {"default": 50, "min": 0,
                                                                         "max": 480}, "w": 200, "h": 100}
        linked = self.link([[container], [text_label(name="inner", parent_name="box", x=5, y=6)]])
        inner = linked.labels[0]
        self.assertEqual((inner.x, inner.y), (105, 56))
        self.assertEqual(linked.scene["objects"][1]["x"], 5)  # the scene keeps parent-relative x

    def test_scene_and_fragment_shapes(self) -> None:
        self.refuses([[text_label()]], "unsupported scene keys", font="x.ttf")
        self.refuses([[]], "non-empty list")
        with SceneFiles([[text_label()]]) as files:
            (files.root / "f0.json").write_text(json.dumps({"fragment": "f0", "objects": [text_label()],
                                                            "styles": {}}), encoding="utf-8")
            with self.assertRaises(LinkError) as caught:
                link.link(files.scene, catalog=self.catalog)
            self.assertIn("unsupported fragment keys", str(caught.exception))
            data = json.loads(files.scene.read_text())
            data["fragments"] = ["f0.json", "./f0.json"]
            files.scene.write_text(json.dumps(data))
            with self.assertRaises(LinkError) as caught:
                link.link(files.scene, catalog=self.catalog)
            self.assertIn("listed twice", str(caught.exception))

    def test_text_labels_get_their_proxy_and_box(self) -> None:
        linked = self.link([[text_label(name="a", text="ESP-Mosaico")]])
        obj, label = linked.scene["objects"][0], linked.labels[0]
        font = gsp_fonts.GlyphFont.from_file(ROOT / "components/mosaico_fonts/glyphs/mosaico_body_24.mgf")
        self.assertEqual(obj["font"], "fonts/mosaico_body_24.ttf")
        self.assertEqual((obj["font_size"], obj["h"]), (24, font.line_height))
        pen = sum(font.glyph_dsc(ord(a), ord(b) if b else 0).adv
                  for a, b in zip("ESP-Mosaico", "SP-Mosaico" + "\0"))
        self.assertEqual(obj["w"], pen)
        self.assertEqual((label.w, label.h, label.fg, label.runtime), (pen, 28, 0xFFFF, False))
        self.assertEqual(set(linked.fonts), {"mosaico_body_24.ttf"})
        self.link([[text_label(w=200, h=28, font_size=24)]])
        self.refuses([[text_label(font="fonts/mosaico_body_24.ttf")]], "must name a store font")
        self.refuses([[text_label(font="mosaico_nope_12")]], "has no GSP proxy")
        self.refuses([[text_label(font_size=20)]], "only valid at its own size")
        self.refuses([[text_label(h=40)]], "line height")
        self.refuses([[text_label(w=0)]], "positive width")
        self.refuses([[{k: v for k, v in text_label().items() if k != "fg_color"}]], "fg_color")
        self.refuses([[text_label(text="two\nlines")]], "one label per line")
        self.refuses([[text_label(text="\N{SNOWMAN}")]], "lacks U+2603")
        self.refuses([[text_label(text="ptxt")]], "holds tx")  # overlap-banned in body_24
        self.refuses([[text_label(font_charset_file="chars.txt")]], "font_charset_file")

    def test_runtime_text_refuses_kerned_and_overlap_banned_pairs(self) -> None:
        digits = text_label(name="clock", bind="clock", text="", w=100, font_charset="0123456789:%")
        linked = self.link([[digits]])
        self.assertTrue(linked.labels[0].runtime)
        self.refuses([[text_label(name="t", bind="t", text="", w=100, font_charset="AV")]],
                     "kerned pairs (VA)")
        self.refuses([[text_label(name="t", bind="t", text="Mo", w=100, font_charset="-P")]],
                     "P-")
        self.refuses([[text_label(name="t", bind="t", text="", w=100, font_charset="\N{SNOWMAN}")]],
                     "not in mosaico_body_24")
        self.refuses([[text_label(name="t", bind="t", text="", font_charset="0")]], "no content width")
        # "tx" is kerned and overlap-banned in body_24; without its kerning the
        # overlap check alone must still refuse it.
        catalog = link.FontCatalog()
        body = catalog.text("mosaico_body_24", "test").font
        self.assertTrue(catalog.banned_pairs("mosaico_body_24", body))
        with mock.patch.object(gsp_fonts, "kerned_glyph_pairs", lambda font: {}):
            self.refuses([[text_label(name="t", bind="t", text="", w=100, font_charset="tx")]],
                         "beyond the parity rule", catalog)
        # A colour bind keeps the text static: kerned static text is fine.
        self.link([[text_label(name="c", bind="c", bind_target="color", text="AV")]])

    def test_conversation_paragraphs_are_wrapped_by_gsp(self) -> None:
        def paragraph(**fields) -> dict:
            label = text_label(name="p", bind="p", text="", w=424, font="mosaico_conversation_24",
                               text_scope="conversation", font_charset="*", lines=3)
            label.update(fields)
            return label
        linked = self.link([[paragraph()]])
        obj, label = linked.scene["objects"][0], linked.labels[0]
        self.assertEqual((obj["h"], obj["overflow"], obj["font_link"], label.h, label.lines),
                         (90, "clip", "external", 90, 3))
        self.assertNotIn("lines", obj)
        self.assertEqual(label.record()["lines"], 3)
        self.link([[paragraph(h=90)]])
        self.refuses([[paragraph(h=30)]], "3-line paragraph: 90 px")
        self.refuses([[paragraph(lines=1)]], "`lines`")
        self.refuses([[paragraph(text_align="center")]], "`lines`")
        self.refuses([[paragraph(overflow="ellipsis")]], "`lines`")
        # UI text and static text stay one line per label.
        self.refuses([[text_label(name="t", bind="t", text="", w=100, font_charset="0", lines=2)]],
                     "`lines`")
        self.refuses([[text_label(text="Mosaico", lines=2)]], "`lines`")
        # Static conversation text reads the same catalog pack as the runtime text.
        static = self.link([[text_label(font="mosaico_conversation_24", text_scope="conversation",
                                        text="稍后绑定")]])
        self.assertEqual(static.scene["objects"][0]["font_link"], "external")

    def test_images_are_copied_next_to_the_scene(self) -> None:
        with SceneFiles([[{"type": "image", "x": 0, "y": 0, "w": 2, "h": 2, "image": "a.png"}]]) as files:
            (files.root / "a.png").write_bytes(b"png")
            linked = link.link(files.scene, catalog=self.catalog)
            self.assertEqual(linked.scene["objects"][0]["image"], "images/a.png")
            self.assertEqual(linked.images, {"a.png": (files.root / "a.png").resolve()})
            self.assertIn((files.root / "a.png").resolve(), linked.dependencies)
            out = files.root / "out" / "scene.json"
            link.write(linked, out)
            self.assertEqual((out.parent / "images" / "a.png").read_bytes(), b"png")
        self.refuses([[{"type": "image", "x": 0, "y": 0, "w": 2, "h": 2, "image": "missing.png"}]],
                     "no image missing.png")
        self.refuses([[{"type": "image", "x": 0, "y": 0, "w": 2, "h": 2, "image": "/abs.png"}]],
                     "relative to the fragment")

    def test_icon_labels_follow_the_placement_rule(self) -> None:
        icons, _ = icon_font.load_committed()
        linked = self.link([[{"type": "label", "name": "i", "x": 7, "y": 9, "icon": "mosaico_icon_bot_28",
                              "fg_color": "#FFFFFF"}]])
        obj, label = linked.scene["objects"][0], linked.labels[0]
        mask = icons.mask("mosaico_icon_bot_28")
        self.assertEqual((obj["w"], obj["h"], obj["text_align"], obj["font_size"]),
                         (mask.width, mask.height, "left", icons.font.size_px))
        self.assertEqual(obj["text"], icons.text("mosaico_icon_bot_28"))
        self.assertEqual(obj["font"], "fonts/mosaico_icons.ttf")
        self.assertNotIn("icon", obj)
        self.assertEqual((label.kind, label.icon, label.x, label.y), ("icon", "mosaico_icon_bot_28", 7, 9))
        runtime = self.link([[{"type": "label", "name": "i", "bind": "i", "icon": "mosaico_icon_wifi_26",
                               "fg_color": "#FFFFFF"}]])
        self.assertEqual(runtime.scene["objects"][0]["font_charset"], icons.text("mosaico_icon_wifi_26"))
        self.refuses([[{"type": "label", "icon": "mosaico_icon_nope", "fg_color": "#FFFFFF"}]], "no icon")
        self.refuses([[{"type": "label", "icon": "mosaico_icon_wifi_26", "w": 30, "fg_color": "#FFFFFF"}]],
                     "gets `w` from its icon")
        self.refuses([[{"type": "label", "icon": "mosaico_icon_wifi_26", "text_align": "center",
                        "fg_color": "#FFFFFF"}]], "left-aligned")


class SystemSceneTests(unittest.TestCase):
    def test_the_committed_system_scene_links(self) -> None:
        linked = link.link(SYSTEM_SCENE)
        self.assertEqual((linked.scene["screen"], linked.scene["w"], linked.scene["h"]), ("system", 480, 480))
        self.assertEqual(linked.scene["screen_bg"], "#000000")
        names = [obj.get("name") for obj in linked.scene["objects"]]
        # The Home page flow first, with its placeholder pages; page 0 holds the M4a
        # wordmark and icon.
        self.assertEqual(names[:3], ["home", "home_page0", "home_page1"])
        by_name = {obj["name"]: obj for obj in linked.scene["objects"] if "name" in obj}
        self.assertEqual(by_name["home"]["pages"], ["home_page0", "home_page1", "home_page2"])
        self.assertEqual(by_name["system_wordmark"]["parent_name"], "home_page0")
        # The chrome in LVGL's paint order once its runtime raises are folded into
        # one static order: dots, the control centre, HUD, toast, pill, home bar,
        # off overlay on top.
        # The boot overlay and the guide above it sit between the HUD and the
        # activation page, which LVGL raises above every overlay.
        roots = ["home", "dots", "panel", "panel_detail", "status", "voice", "hud", "boot", "guide",
                 "activation", "toast", "pill_zh", "pill_en", "homebar", "off"]
        self.assertEqual([names.index(root) for root in roots], sorted(names.index(root) for root in roots))
        self.assertEqual(names[-1], "off")
        # The control centre: the top drawer holds the main page; the detail layer above
        # it holds every other page, one opaque layer each, all hidden at start-up. No
        # stack view: C switches the pages, which the PC bridge can do too.
        panel, detail = by_name["panel"], by_name["panel_detail"]
        self.assertEqual((panel["type"], panel["edge"], panel["hidden"]), ("drawer", "top", False))
        self.assertEqual((detail["type"], detail.get("parent_name"), detail["hidden"]),
                         ("layer", None, True))
        pages = [obj for obj in linked.scene["objects"] if obj.get("parent_name") == "panel_detail"]
        self.assertEqual([page["name"] for page in pages],
                         [f"panel_page_{name}" for name in ("connection", "settings", "wifi", "ai",
                                                            "brightness", "volume", "sleep", "language",
                                                            "notes", "reset", "appearance", "claw")])
        for page in pages:
            self.assertEqual((page["type"], page["hidden"], page["bg_color"], page["w"], page["h"]),
                             ("layer", True, "#000000", 480, 480))
        self.assertFalse([obj for obj in linked.scene["objects"] if obj["type"] == "stackview"])
        labels = {label.name: label for label in linked.labels if label.name}
        wordmark, icon = labels["system_wordmark"], labels["system_icon"]
        # Centred as LVGL centres a size-content label (LV_ALIGN_CENTER: half the
        # parent minus half the object, each truncated) and a 26 px image.
        self.assertEqual((wordmark.x, wordmark.y, wordmark.w, wordmark.h), (171, 226, 139, 28))
        self.assertEqual(wordmark.x, 480 // 2 - wordmark.w // 2)
        self.assertEqual(wordmark.y, 480 // 2 - wordmark.h // 2)
        self.assertEqual((icon.x, icon.y, icon.w, icon.h, icon.icon),
                         (227, 188, 26, 26, "mosaico_icon_wifi_26"))
        self.assertEqual(icon.x, 480 // 2 - icon.w // 2)
        self.assertEqual(set(linked.fonts), {"mosaico_body_24.ttf", "mosaico_icons.ttf",
                                             "mosaico_emphasis_20.ttf", "mosaico_hudValue_104.ttf",
                                             "mosaico_unitNumber_24.ttf",
                                             "mosaico_conversation_24.ttf", "mosaico_title_36.ttf",
                                             "mosaico_dataValue_64.ttf"})
        # The boot overlay's images travel with the scene: the QR code's
        # placeholder and the check mark; the guide's arrows and the tiny
        # authored coverage masks used by status and opaque progress marks.
        coverage = {"status_dash.svg", "guide_dot.svg"} | {
            f"battery_level_{width:02}.svg" for width in range(1, 17)}
        self.assertEqual(set(linked.images), coverage | {"activation_qr.png", "boot_qr_placeholder.png", "boot_check.svg",
                                              "guide_arrow_right.svg", "guide_arrow_down.svg",
                                              "guide_arrow_up.svg", "wifi_back.png", "wifi_close.png",
                                              "wifi_refresh.png", "wifi_signal.png", "wifi_eye.png",
                                              "wifi_eye_off.png", "key_shift.png", "key_shift_on.png",
                                              "key_delete.png", "key_go.png"})
        qr = next(obj for obj in linked.scene["objects"] if obj.get("name") == "boot_qr")
        self.assertEqual((qr["image"], qr["bind_target"], qr["fit"], qr["w"], qr["h"]),
                         ("images/boot_qr_placeholder.png", "resource", "stretch", 155, 155))
        # The toast's message: conversation text (O14), every drawable codepoint
        # of the conversation font, and the pack goes to the `font` partition's
        # catalog rather than into the application image (O13). The source
        # manifest also carries two zero-width marker codepoints used by the
        # glyph store; the linker deliberately excludes those from runtime
        # charsets.
        toast = next(label for label in linked.labels if label.name == "toast_text")
        self.assertEqual((toast.font, toast.runtime, toast.scope), 
                         ("mosaico_conversation_24", True, "conversation"))
        conversation = gsp_fonts.conversation_font()
        drawable = {cp for cp in conversation.codepoints()
                    if not gsp_fonts.is_marker(cp)}
        self.assertEqual(len(set(toast.charset)), len(drawable))
        toast_object = next(obj for obj in linked.scene["objects"]
                            if obj.get("name") == "toast_text")
        self.assertEqual(toast_object["font_link"], "external")
        for label in (wordmark, icon):
            self.assertEqual((label.fg, label.runtime, label.hidden), (0xFFFF, False, False))
        # Every other label starts hidden, in the closed control centre or on a page
        # shown later; the start-up frame is Home page 0's.
        self.assertEqual([label.name for label in linked.labels if not label.hidden],
                         ["system_wordmark", "system_icon"])
        runtime = [label for label in linked.labels if label.runtime]
        self.assertEqual([(label.name, label.font) for label in runtime],
                         [("panel_set_brightness", "mosaico_emphasis_20"),
                          ("panel_set_volume", "mosaico_emphasis_20"),
                          ("panel_set_sleep_zh", "mosaico_emphasis_20"),
                          ("panel_set_sleep_en", "mosaico_emphasis_20"),
                          ("panel_set_style", "mosaico_conversation_24"),
                          ("panel_wifi_address", "mosaico_conversation_24"),
                          ("panel_brightness_value", "mosaico_dataValue_64"),
                          ("panel_volume_value", "mosaico_dataValue_64")]
                         + [(f"panel_note_{i}", "mosaico_conversation_24") for i in range(5)]
                         + [(f"panel_style_{i}", "mosaico_conversation_24") for i in range(8)]
                         + [("panel_claw_address", "mosaico_conversation_24"),
                          ("status_time", "mosaico_emphasis_20"),
                          ("status_name", "mosaico_emphasis_20"),
                          ("voice_text_short_user", "mosaico_conversation_24"),
                          ("voice_text_short_assistant", "mosaico_conversation_24"),
                          ("voice_text_long_user", "mosaico_conversation_24"),
                          ("voice_text_long_assistant", "mosaico_conversation_24"),
                          ("hud_number", "mosaico_hudValue_104"),
                          ("boot_ssid", "mosaico_conversation_24")]
                         + [(f"boot_{name}", "mosaico_conversation_24")
                            for name in ("type_ssid", "type_mask", "link_ssid")]
                         + [("activation_code", "mosaico_title_36"),
                          ("toast_text", "mosaico_conversation_24"),
                          ("pairing_code_head", "mosaico_dataValue_64"),
                          ("pairing_code_tail", "mosaico_dataValue_64"),
                          ("charging_percent", "mosaico_dataValue_64")])
        # The transcript: paragraphs GSP wraps itself, two lines collapsed and
        # eight in the reading layout, and the notifications, two lines each;
        # every conversation label reads the catalog.
        paragraphs = {label.name: label for label in runtime if label.lines > 1}
        self.assertEqual({name: (label.h, label.lines) for name, label in paragraphs.items()},
                         {"voice_text_short_user": (60, 2), "voice_text_short_assistant": (60, 2),
                          "voice_text_long_user": (240, 8), "voice_text_long_assistant": (240, 8),
                          **{f"panel_note_{i}": (60, 2) for i in range(5)}})
        for obj in linked.scene["objects"]:
            if obj.get("font") == "fonts/mosaico_conversation_24.ttf":
                self.assertEqual(obj["font_link"], "external", obj.get("name"))
        # The activation page's QR code is a precompiled image next to the scene.
        activation_qr = next(obj for obj in linked.scene["objects"]
                             if obj["type"] == "image" and obj.get("parent_name", "").startswith("activation"))
        self.assertEqual(activation_qr["image"], "images/activation_qr.png")
        # The hotspot's name is conversation text too: an SSID holds any character.
        self.assertEqual(next(label.scope for label in runtime if label.name == "boot_ssid"),
                         "conversation")
        pill = {label.name: label for label in linked.labels if label.name and label.name.startswith("pill")}
        # The pill's label at (16, 9) in a box 32 px wider than its text, centred.
        for language, x in (("zh", 109), ("en", 128)):
            label = pill[f"pill_{language}_text"]
            self.assertEqual((label.x, label.y, label.theme), (x + 16, 79 + 9, "accent"))
            self.assertEqual(x, 480 // 2 - (label.w + 32) // 2)
        self.assertEqual(sorted(linked.scene["themes"]),
                         ["accent", "battery", "bot_tint", "guide_key_fill", "hud_accent",
                          "wifi_tint"])

    def test_write_keeps_fonts_next_to_the_scene_and_records_labels(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "scene" / "system.json"
            (out.parent / "fonts").mkdir(parents=True)
            (out.parent / "fonts" / "stale.ttf").write_bytes(b"old")
            depfile = Path(directory) / "link.d"
            with mock.patch("sys.stdout"):
                self.assertEqual(link.main([str(SYSTEM_SCENE), "-o", str(out), "--depfile",
                                            str(depfile)]), 0)
            fonts = sorted(path.name for path in (out.parent / "fonts").iterdir())
            self.assertEqual(fonts, ["mosaico_body_24.ttf", "mosaico_conversation_24.ttf",
                                     "mosaico_dataValue_64.ttf",
                                     "mosaico_emphasis_20.ttf", "mosaico_hudValue_104.ttf",
                                     "mosaico_icons.ttf", "mosaico_title_36.ttf",
                                     "mosaico_unitNumber_24.ttf"])
            self.assertEqual((out.parent / "images" / "activation_qr.png").read_bytes(),
                             (ROOT / "components/mosaico_core/ui/assets/activation_qr.png").read_bytes())
            # Images are copied next to the scene too and named relatively.
            self.assertEqual((out.parent / "images" / "boot_check.svg").read_bytes(),
                             (ROOT / "components/mosaico_core/ui/images/boot_check.svg").read_bytes())
            self.assertTrue(all(obj["image"].startswith("images/")
                                for obj in json.loads(out.read_text(encoding="utf-8"))["objects"]
                                if "image" in obj))
            self.assertEqual((out.parent / "fonts" / "mosaico_body_24.ttf").read_bytes(),
                             (ROOT / "components/mosaico_fonts/gsp/mosaico_body_24.ttf").read_bytes())
            scene = json.loads(out.read_text(encoding="utf-8"))
            self.assertTrue(all(not Path(obj["font"]).is_absolute() for obj in scene["objects"] if "font" in obj))
            record = json.loads(link.link_record(out).read_text(encoding="utf-8"))
            self.assertEqual(record["screen_bg"], "0x0000")
            self.assertEqual([label["name"] for label in record["labels"] if not label["hidden"]],
                             ["system_wordmark", "system_icon"])
            deps = depfile.read_text(encoding="utf-8")
            self.assertTrue(deps.startswith(f"{out}: "))
            for needed in ("fragments/wordmark.json", "fragments/icon.json", "glyphs/mosaico_body_24.mgf",
                           "proxy_manifest.json", "icon_manifest.json", "masks/mosaico_icon_wifi_26.pgm",
                           "mosaico_scene_link.py"):
                self.assertIn(needed, deps)

    def test_main_reports_refusals(self) -> None:
        with SceneFiles([[text_label(fg_color="#F80000")]]) as files:
            with mock.patch("sys.stderr"):
                self.assertEqual(link.main([str(files.scene), "-o", str(files.root / "out.json")]), 1)
            self.assertFalse((files.root / "out.json").exists())


class ProductSceneTests(unittest.TestCase):
    catalog = link.FontCatalog()

    def product(self, root: Path, count: int = 2, objects: list[dict] | None = None) -> Path:
        fragments = []
        for page in range(count):
            path = root / f"product{page}.json"
            items = objects if page == 0 and objects is not None else [
                text_label(name=f"caption{page}", x=80, y=150, text="Mosaico")]
            path.write_text(json.dumps({"fragment": f"page{page}", "objects": items}), encoding="utf-8")
            fragments.append(path.name)
        manifest = root / "product.json"
        manifest.write_text(json.dumps({"modes": [{"id": f"mode{i}"} for i in range(count)],
            "ui": {"gsp": {"namespace": "demo", "fragments": fragments,
                "budgets": {"font_bytes": 1_000_000, "tile_bytes": 65536}}}}), encoding="utf-8")
        return manifest

    def test_bounded_navigation_is_product_opt_in(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self.product(Path(directory))
            for bounded in (False, True):
                data = json.loads(manifest.read_text())
                data['adapter'] = {'capabilities': ['bounded_navigation'] if bounded else []}
                manifest.write_text(json.dumps(data))
                linked = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
                flow = next(o for o in linked.scene['objects'] if o.get('name') == 'home')
                self.assertEqual(flow['cyclic'], not bounded)

    def test_large_footer_is_product_opt_in(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self.product(Path(directory))
            for profile, top, height in [('standard', 396, 60), ('large', 384, 80)]:
                data = json.loads(manifest.read_text())
                data['ui']['gsp']['touch_target_profile'] = profile
                manifest.write_text(json.dumps(data))
                linked = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
                button = next(o for o in linked.scene['objects']
                              if o.get('name') == 'panel_footer_settings_button')
                self.assertEqual((button['y'], button['h']), (top, height))

    def test_product_status_name_uses_the_runtime_filter_font(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self.product(Path(directory))
            linked = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
            label = next(label for label in linked.labels if label.name == "status_name")
            self.assertEqual(label.font, gsp_fonts.CONVERSATION_PROXY_NAME)
            self.assertEqual(label.scope, "conversation")
            self.assertIn("焰", label.charset)
            self.assertIn("篝", label.charset)
            self.assertEqual((label.y, label.h), (9, 30))
        # The non-product placeholder keeps its original 20 px status name.
        placeholder = link.link(SYSTEM_SCENE, catalog=self.catalog)
        label = next(label for label in placeholder.labels if label.name == "status_name")
        self.assertEqual(label.font, "mosaico_emphasis_20")

    def test_composes_one_two_and_six_modes_below_chrome(self) -> None:
        for count in (1, 2, 6):
            with self.subTest(count=count), tempfile.TemporaryDirectory() as directory:
                manifest = self.product(Path(directory), count)
                linked = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
                objects = linked.scene["objects"]
                names = [obj.get("name") for obj in objects]
                home = next(obj for obj in objects if obj.get("name") == "home")
                self.assertEqual(home["page_count"], count)
                self.assertEqual(home["pages"], [f"home_page{i}" for i in range(count)])
                self.assertNotIn("system_wordmark", names)
                self.assertNotIn("system_icon", names)
                self.assertNotIn("input_policy", linked.scene)
                self.assertLess(names.index(f"product_demo_caption{count - 1}"), names.index("dots"))
                for page in range(count):
                    caption = next(obj for obj in objects if obj.get("name") == f"product_demo_caption{page}")
                    self.assertEqual(caption["parent_name"], f"home_page{page}")
                self.assertEqual(linked.product["home_pages"], count)
                self.assertIn(manifest.resolve(), linked.dependencies)
                self.assertEqual({label.name for label in linked.labels if not label.hidden
                                  and label.fragment.startswith("product_")}, {"product_demo_caption0"})

    def test_product_namespace_rewrites_binds_parents_and_callbacks(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self.product(Path(directory), 1, [
                {"type": "container", "name": "body", "x": 80, "y": 150, "w": 320, "h": 150},
                text_label(parent_name="body", x=0, y=0, w=200, text="0", bind="counter",
                           font_charset="0123456789"),
                {"type": "rect", "name": "increment", "parent_name": "body", "x": 0, "y": 60,
                 "w": 160, "h": 60, "bg_color": "#FFFFFF",
                 "events": [{"event": "click", "action": "call", "callback": "advance"}]}])
            linked = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
            counter = next(obj for obj in linked.scene["objects"] if obj.get("bind") == "product_demo_counter")
            self.assertEqual(counter["name"], "product_demo_counter")
            self.assertEqual(counter["parent_name"], "product_demo_body")
            self.assertEqual(linked.product["callbacks"], ["product_demo_advance"])
            self.assertEqual(linked.product["input"]["product_targets"][0]["box"], (80, 210, 240, 270))
            self.assertEqual(linked.product["input"]["product_targets"][0]["visual_parent"],
                             "product_demo_increment")
            self.assertTrue({"boot", "guide"} <= {region["name"]
                for region in linked.product["input"]["modal_blockers"]})
            empty = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest,
                              empty_product=True)
            self.assertEqual(empty.product["home_pages"], 1)
            self.assertEqual(empty.product["objects"], [])

    def test_input_reservations_include_hidden_back_and_dynamic_transforms(self) -> None:
        targets = [(12, 60, "system_back"), (80, 20, "status"), (80, 450, "home_strip"),
                   ({"default": 100, "min": 40, "max": 100}, 70, "system_back")]
        for x, y, region in targets:
            with self.subTest(region=region, x=x), tempfile.TemporaryDirectory() as directory:
                manifest = self.product(Path(directory), 1, [
                    {"type": "container", "name": "moving", "x": x, "y": y, "w": 100, "h": 60},
                    {"type": "rect", "parent_name": "moving", "x": 0, "y": 0, "w": 80, "h": 40,
                     "events": [{"event": "click", "action": "call", "callback": "advance"}]}])
                with self.assertRaisesRegex(LinkError, f"system-reserved {region}"):
                    link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)

    def test_namespace_escape_native_mutation_and_fragment_escape_are_rejected(self) -> None:
        for fields, message in (({"parent_name": "status"}, "same fragment"),
                                ({"type": "toggle"}, "native input widget"),
                                ({"events": [{"event": "click", "action": "set", "target_name": "status"}]},
                                 "call callback")):
            with self.subTest(fields=fields), tempfile.TemporaryDirectory() as directory:
                obj = {"type": "rect", "name": "action", "x": 100, "y": 200, "w": 100, "h": 60}
                obj.update(fields)
                manifest = self.product(Path(directory), 1, [obj])
                with self.assertRaisesRegex(LinkError, message):
                    link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
        with tempfile.TemporaryDirectory() as directory, tempfile.TemporaryDirectory() as outside:
            root = Path(directory)
            manifest = self.product(root, 1)
            foreign = Path(outside) / "foreign.json"
            foreign.write_text((root / "product0.json").read_text(), encoding="utf-8")
            (root / "product0.json").unlink()
            (root / "product0.json").symlink_to(foreign)
            with self.assertRaisesRegex(LinkError, "inside the product directory"):
                link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)

    def test_native_calls_use_separate_transparent_hits_for_overlay_ownership(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            visual = {"type": "rect", "name": "action", "x": 100, "y": 200,
                      "w": 100, "h": 60, "enabled": False, "bg_color": "#FFFFFF",
                      "events": [{"event": "click", "action": "call", "callback": "advance"}]}
            manifest = self.product(Path(directory), 1, [visual])
            result = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
            objects = {obj.get("name"): obj for obj in result.scene["objects"]}
            face, hit = objects["product_demo_action"], objects["product_demo_action_input"]
            self.assertNotIn("events", face)
            self.assertEqual(face["bg_color"], "#FFFFFF")
            self.assertNotIn("bg_color", hit)
            self.assertEqual(hit["parent_name"], "product_demo_action")
            self.assertEqual(hit["bind_target"], "visible")
            self.assertFalse(hit["enabled"])
            self.assertEqual(hit["events"][0]["callback"], "product_demo_advance")
            self.assertEqual(result.product["input"]["product_targets"][0]["name"],
                             "product_demo_action_input")

    def test_overlapping_native_hits_keep_the_visual_overlay_on_top(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            def target(name, x, y, w, h):
                return {"type": "rect", "name": name, "x": x, "y": y, "w": w, "h": h,
                        "events": [{"event": "click", "action": "call", "callback": "advance"}]}
            manifest = self.product(Path(directory), 1, [
                target("backdrop", 80, 112, 360, 280), target("overlay", 100, 200, 100, 60)])
            result = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
            names = [obj.get("name") for obj in result.scene["objects"]]
            self.assertLess(names.index("product_demo_backdrop"), names.index("product_demo_overlay"))
            hits = [obj["name"] for obj in result.product["input"]["product_targets"]]
            self.assertEqual(hits, ["product_demo_overlay_input", "product_demo_backdrop_input"])

    def test_generated_header_exposes_only_product_callbacks_and_typed_binds(self) -> None:
        record = {"home_pages": 2, "namespace": "demo", "objects": [
            {"name": "product_demo_label", "key": 123}], "binds": [
                {"name": "product_demo_counter", "object": "product_demo_label", "target": "text"}],
            "callbacks": ["product_demo_advance"]}
        api = {"scenes": [{"scene_id": 0, "binds": [{"name": "product_demo_counter", "bind_id": 15}],
            "callbacks": [{"name": "panel_back", "action_id": 2},
                          {"name": "product_demo_advance", "action_id": 40}]}]}
        header = product_api.product_header(record, api)
        self.assertIn("MOSAICO_GSP_COMPILED_HOME_PAGES 2u", header)
        self.assertIn("mosaico_product_demo_set_counter", header)
        self.assertIn("const char *value", header)
        self.assertIn("case 40u:", header)
        self.assertNotIn("case 2u:", header)
        self.assertNotIn("panel_back", header)
        self.assertNotIn("system_binds.h", header)
        with self.assertRaisesRegex(ValueError, "no generated action"):
            product_api.product_header(record, {"scenes": [{"scene_id": 0,
                "binds": api["scenes"][0]["binds"], "callbacks": []}]})

    def test_generated_input_follows_effective_ancestor_visibility(self) -> None:
        record = {"home_pages": 1, "namespace": "demo", "objects": [],
                  "binds": [], "callbacks": [], "input": {"product_targets": [
                      {"key": 123, "visual_parent": "product_demo_modal"}]}}
        header = product_api.product_header(record, {"scenes": [
            {"scene_id": 0, "stem": "system", "binds": [], "callbacks": []}]})
        framework_only = header.split("#ifdef MOSAICO_GSP_FRAMEWORK_INPUT", 1)[1]
        self.assertIn("gsp_system_product_demo_modal_get_effective_visible", framework_only)
        self.assertIn("enabled && visible", framework_only)
        self.assertIn("reset || last != (int8_t)live", framework_only)
        self.assertIn("if (err != ESP_GSP_OK) return err;", framework_only)

    def test_panel_extension_keeps_all_descendants_after_the_drawer(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self.product(Path(directory), 1, [
                {"type": "container", "name": "quick", "parent_name": "panel",
                 "x": 12, "y": 64, "w": 456, "h": 320},
                {"type": "rect", "name": "open", "parent_name": "quick",
                 "x": 12, "y": 100, "w": 210, "h": 72,
                 "events": [{"event": "click", "action": "call", "callback": "quick_action"}]}])
            result = link.link(SYSTEM_SCENE, catalog=self.catalog, product_manifest=manifest)
            names = [obj.get("name") for obj in result.scene["objects"]]
            self.assertLess(names.index("panel"), names.index("product_demo_quick"))
            self.assertLess(names.index("product_demo_quick"), names.index("product_demo_open_input"))
            target = result.product["input"]["product_targets"][0]
            self.assertEqual(target["scope"], "panel")
            self.assertEqual(target["box"], (24, 164, 234, 236))
            header = product_api.product_header(result.product, {"scenes": [
                {"scene_id": 0, "stem": "system", "binds": [
                    {"name": bind["name"], "bind_id": index}
                    for index, bind in enumerate(result.product["binds"])],
                 "callbacks": [{"name": "product_demo_quick_action", "action_id": 40}]}]})
            self.assertIn("panel_enabled && visible", header)
            self.assertIn("mosaico_gsp_product_panel_event", header)


class CompiledProductBudgetTests(unittest.TestCase):
    @staticmethod
    def gsb(path: Path, counts: list[int]) -> None:
        commands = 600
        meta = bytearray(32)
        struct.pack_into("<HH", meta, 2, len(counts) * 64, 64)
        struct.pack_into("<I", meta, 12, commands)
        struct.pack_into("<HHHH", meta, 20, 64, 64, len(counts), 1)
        sections = [(1, bytes(meta), 0), (2, bytes(commands * 32), commands),
                    (5, bytes(sum(counts) * 2), 0)]
        index = bytearray(8)
        start = 0
        for count in counts:
            index += struct.pack("<II", start, count)
            start += count * 2
        sections.append((8, bytes(index), len(counts)))
        data = bytearray(32 + 16 * len(sections))
        for i, (kind, payload, count) in enumerate(sections):
            struct.pack_into("<HHIII", data, 32 + i * 16, kind, 0, len(data), len(payload), count)
            data += payload
        struct.pack_into("<4sHHIIIIII", data, 0, b"GSB1", 2, 8, len(data), 0, len(sections), 0, 0, 0)
        path.write_bytes(product_api.gspc_format._with_crc(data))

    def test_native_spans_are_distinct_from_streamed_command_references(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.gsb(root / "composed.gsb", [300, 450])
            self.gsb(root / "blank.gsb", [280, 440])
            self.assertEqual(product_api.tile_counts(root / "composed.gsb"), ([300, 450], 1524))
            fmt = product_api.gspc_format
            bundle = fmt.Gspb((1, 0), 0, 0, 0, [fmt.GspbMember(3, 12, 0, 0, bytes(120))])
            (root / "bundle.gspb").write_bytes(bundle.to_bytes())
            (root / "execution.json").write_text(json.dumps({"fonts": [
                {"source": "mosaico_body_24.ttf", "asset_id": "0x0000000c"}]}), encoding="utf-8")
            record = {"namespace": "demo", "fonts": ["mosaico_body_24.ttf"],
                      "budgets": {"font_bytes": 100, "tile_bytes": 50}}
            report = product_api.budget_report(record, root / "bundle.gspb", root / "composed.gsb",
                                              root / "execution.json", root / "blank.gsb")
            self.assertEqual(report["shared_command_refs_peak"], 450)
            self.assertEqual(report["product_added_command_refs_peak"], 20)
            self.assertEqual(report["shared_tile_span_peak"], 2)
            self.assertTrue(report["shared_tile_span_capacity_pass"])
            self.assertFalse(report["product_budget_pass"])
            self.assertEqual(len(report["product_budget_errors"]), 2)

    def test_native_span_capacity_is_a_hard_cli_gate(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fmt = product_api.gspc_format
            (root / "bundle.gspb").write_bytes(fmt.Gspb((1, 0), 0, 0, 0, []).to_bytes())
            (root / "record.json").write_text(json.dumps({"fonts": []}))
            (root / "execution.json").write_text(json.dumps({"fonts": []}))
            args = ["--record", str(root / "record.json"), "--bundle", str(root / "bundle.gspb"),
                    "--gsb", str(root / "scene.gsb"), "--execution-json", str(root / "execution.json"),
                    "--report", str(root / "report.json")]
            for spans, refs, expected in ((64, 447, 0), (256, 1, 0), (257, 1, 1)):
                self.gsb(root / "scene.gsb", [refs] * spans)
                with mock.patch("sys.stderr"):
                    self.assertEqual(product_api.main(args), expected)
                report = json.loads((root / "report.json").read_text())
                self.assertEqual(report["shared_tile_span_peak"], spans)
                self.assertEqual(report["shared_command_refs_peak"], refs)
                self.assertEqual(report["shared_tile_span_capacity_pass"], expected == 0)

    def test_tile_geometry_and_command_metadata_are_validated(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for relative, fmt, value, message in ((20, "H", 0, "tile geometry"),
                                                   (24, "H", 7, "tile geometry"),
                                                   (12, "I", 599, "command count")):
                path = root / "scene.gsb"
                self.gsb(path, [1, 2])
                data = bytearray(path.read_bytes())
                meta = struct.unpack_from("<I", data, 36)[0]
                struct.pack_into("<" + fmt, data, meta + relative, value)
                path.write_bytes(product_api.gspc_format._with_crc(data))
                with self.assertRaisesRegex(ValueError, message):
                    product_api.tile_index(path)

    def test_duplicate_header_and_overlapping_sections_are_refused(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "scene.gsb"
            for field, value, message in ((48, 1, "duplicate GSB section"),
                                           (36, 32, "out of bounds"),
                                           (52, 96, "overlapping GSB sections")):
                self.gsb(path, [1, 2])
                data = bytearray(path.read_bytes())
                # Section 1 starts at byte 96 (four table entries). Section 2
                # must neither repeat its kind nor alias its payload/header.
                struct.pack_into("<H" if field == 48 else "<I", data, field, value)
                path.write_bytes(product_api.gspc_format._with_crc(data))
                with self.assertRaisesRegex(ValueError, message):
                    product_api.tile_index(path)

    def test_selected_sdk_contract_cannot_raise_or_mismatch_span_capacity(self) -> None:
        installed = ROOT / "managed_components/espressif__esp-gsp"
        if (installed / "include/gsp/gsp_build_caps.h").is_file():
            self.assertEqual(product_api.verify_native_span_capacity(installed), 256)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "include/gsp").mkdir(parents=True)
            (root / "cmake").mkdir()
            for c_value, cmake_value, valid in ((256, 256, True), (257, 257, False),
                                               (256, 128, False), (128, 256, False)):
                (root / "include/gsp/gsp_build_caps.h").write_text(
                    f"#define ESP_GSP_BUILD_CAP_RENDER_TILE_SPAN_CAPACITY {c_value}U\n")
                (root / "cmake/gsp_build_caps.cmake").write_text(
                    f"set(ESP_GSP_BUILD_CAP_RENDER_TILE_SPAN_CAPACITY {cmake_value})\n")
                if valid:
                    self.assertEqual(product_api.verify_native_span_capacity(root), 256)
                else:
                    with self.assertRaisesRegex(ValueError, "audited 256 contract"):
                        product_api.verify_native_span_capacity(root)

    def test_font_pack_limit_and_corrupt_tile_data_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fmt = product_api.gspc_format
            (root / "bundle.gspb").write_bytes(fmt.Gspb((1, 0), 0, 0, 0, [
                fmt.GspbMember((index << 16) | 3, index, 0, 0, b"pack")
                for index in range(33)]).to_bytes())
            with self.assertRaisesRegex(ValueError, "shared font pack budget exceeded"):
                product_api.budget_report({}, root / "bundle.gspb", root / "absent.gsb",
                                          root / "absent.json", None)
            self.gsb(root / "corrupt.gsb", [2])
            data = bytearray((root / "corrupt.gsb").read_bytes())
            struct.pack_into("<I", data, len(data) - 4, 10000)
            (root / "corrupt.gsb").write_bytes(fmt._with_crc(data))
            with self.assertRaisesRegex(ValueError, "out-of-bounds command"):
                product_api.tile_counts(root / "corrupt.gsb")



class ProductFontRegistryTests(unittest.TestCase):
    def test_product_font_roundtrip_keeps_hashes_and_shared_fonts(self):
        import shutil
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            original = next(entry for entry in gsp_fonts.read_manifest().values()
                            if entry.name == "mosaico_emphasis_20")
            source, proxy = root / "caption.mgf", root / "demo_caption_20.ttf"
            shutil.copyfile(original.source, source)
            shutil.copyfile(original.proxy, proxy)
            manifest = root / "fonts.json"
            manifest.write_text(json.dumps({"format": 1, "fonts": {"demo_caption_20": {
                "source": source.name, "sourceSha256": original.source_sha256,
                "proxy": proxy.name, "proxySha256": original.proxy_sha256}}}))
            catalog = link.FontCatalog()
            catalog.add_product_fonts(manifest, root, "demo")
            self.assertEqual(catalog.text("demo_caption_20", "test").font.size_px, 20)
            generated = root / "compiled-fonts.json"
            generated.write_text(json.dumps(catalog.manifest_record()))
            entries = gsp_fonts.read_manifest(generated)
            self.assertIn("mosaico_body_24.ttf", entries)
            self.assertEqual(entries[proxy.name].source_sha256, original.source_sha256)
            self.assertEqual(entries[proxy.name].source, source)

    def test_product_font_rejects_shared_override_and_external_source(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            original = next(entry for entry in gsp_fonts.read_manifest().values()
                            if entry.name == "mosaico_emphasis_20")
            for name, namespace, reason in ((original.name, "mosaico", "collides"),
                                            ("demo_caption_20", "demo", "inside the product")):
                with self.subTest(reason=reason):
                    manifest = root / "fonts.json"
                    local_proxy = root / (name + ".ttf")
                    local_proxy.write_bytes(original.proxy.read_bytes())
                    manifest.write_text(json.dumps({"format": 1, "fonts": {name: {
                        "source": str(original.source), "sourceSha256": original.source_sha256,
                        "proxy": local_proxy.name, "proxySha256": original.proxy_sha256}}}))
                    with self.assertRaisesRegex(LinkError, reason):
                        link.FontCatalog().add_product_fonts(manifest, root, namespace)


if __name__ == "__main__":
    unittest.main()
