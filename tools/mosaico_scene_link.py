#!/usr/bin/env python3
"""Link the framework's GSP scene fragments into the one scene gspc compiles.

GSP shows one scene at a time, and its paint order is the order of the scene's
flat object array (docs/GSP-UI-ARCHITECTURE.md). The system UI is
therefore authored as fragments (components/mosaico_core/ui/) that this tool
merges, in the order the scene file declares, into a single scene JSON.

A scene file holds the screen (`screen`, `w`, `h`, `screen_bg`, `swipe`), its
colour `themes` (the runtime colours C sets) and `fragments`, the fragment
paths relative to it in paint order. A fragment
holds `fragment` (its id), optionally `note`, and `objects`. While linking,
the tool

- merges the objects in the declared order; a parent is named (`parent_name`),
  never an array index, because indices change when fragments are merged;
- refuses a name used twice, two names that give the same generated C macro
  (GSP upper-cases them) or the same component key (FNV-1a-32 of the name),
  and a bind declared by two fragments;
- resolves font references: a text label names a font of the glyph store
  (components/mosaico_fonts, `"font": "mosaico_body_24"`) and gets its proxy
  font (components/mosaico_fonts/gsp/) and pixel size; an icon label names an
  icon (`"icon": "mosaico_icon_wifi_26"`) and gets the icon font, its
  codepoint and the image's box (the placement rule in FONT-SOURCE.md). The
  proxies are hash-checked against their manifests and copied next to the
  linked scene, which names them by relative path so that the compiled bundle
  does not depend on where the checkout or the build directory lives;
- places text labels by the store's metrics: the box is the font's line
  height tall (GSP centres a line vertically in its box), and `"w": "content"`
  is the text's width, the kerned advance sum. A runtime
  conversation paragraph (`"lines": N`, N >= 2, left-aligned) is the one
  exception: GSP wraps it itself, in a box N line heights tall that clips
  what does not fit (the voice card's transcript, docs/GSP-UI-ARCHITECTURE.md);
- copies the images objects name (`"image"`, relative to the fragment) next
  to the linked scene (`images/`), so the bundle does not depend on where the
  checkout lives;
- refuses colours that are not exact RGB565, authored as bit-replicated
  `#RRGGBB` (decision O4), and a colour that names (`{"theme": name}`) a theme
  the scene does not declare as a colour;
- refuses static text with a codepoint the font lacks, a line break (one label
  per line) or a glyph pair whose overlapping edges can differ from the parity
  reference by more than the parity rule's 2 levels; and runtime text (a label
  with a text bind) whose characters could form a kerned pair (runtime text is not
  kerned, decision O2) or such an overlap-banned pair
  (`gsp_fonts.py kerned-pairs` and `overlap-pairs`).

An image object names its placeholder file relative to its fragment
(`"image": "../images/boot_qr_placeholder.png"`); the tool copies it next to
the linked scene (`images/`), so the bundle does not depend on where the
checkout lives either. A runtime image (a `resource` bind) still needs one:
gspc sizes the object from it.

It writes the linked scene, the proxies it uses (`fonts/` next to it), a
`<scene>.link.json` record of every label as the store's metrics place it (absolute box,
font, colour or the theme's default colour, text, and whether it starts hidden,
in a closed drawer or on a page not shown first;
the simulator gate computes its expected frame from it) and optionally a
depfile for the build. `--underlay` links a fragment below the scene's own (a
gate's backdrop), `--fragment` one above them. Standard library only: it runs in the
ESP-IDF Python at build time (cmake/mosaico_gsp_bundle.cmake).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FONT_TOOLS = ROOT / "components" / "mosaico_fonts" / "tools"
sys.path.insert(0, str(FONT_TOOLS))

import icon_font  # noqa: E402
import gsp_fonts  # noqa: E402

SCENE_KEYS = {"note", "screen", "w", "h", "screen_bg", "swipe", "themes", "fragments",
              "input_policy"}
FRAGMENT_KEYS = {"fragment", "note", "objects"}
FONTS_DIR = "fonts"
IMAGES_DIR = "images"
# A conversation label's `font_charset`: every drawable codepoint of its font.
FULL_CHARSET = "*"
FNV_OFFSET, FNV_PRIME = 0x811C9DC5, 0x01000193
HEX_COLOUR = re.compile(r"#([0-9A-Fa-f]{2})([0-9A-Fa-f]{2})([0-9A-Fa-f]{2})")


class LinkError(ValueError):
    """A fragment or scene the linker refuses."""


def fnv1a32(name: str) -> int:
    """GSP's component key of an object name (gsp_component.h)."""
    value = FNV_OFFSET
    for byte in name.encode("utf-8"):
        value = ((value ^ byte) * FNV_PRIME) & 0xFFFFFFFF
    return value


def macro_name(name: str) -> str:
    """The C identifier gspc derives from an object name (GSP_<SCENE>_OBJ_KEY_<NAME>)."""
    return re.sub(r"[^A-Za-z0-9]+", "_", name).strip("_").upper()


def rgb565(value: object, where: str) -> int:
    """The RGB565 value of a bit-replicated `#RRGGBB` colour; anything else is refused (O4)."""
    match = HEX_COLOUR.fullmatch(value) if isinstance(value, str) else None
    if match is None:
        raise LinkError(f"{where}: colour {value!r} is not #RRGGBB; author exact RGB565 colours "
                        "as bit-replicated hex (decision O4), opacity through `opacity`")
    r, g, b = (int(part, 16) for part in match.groups())
    r5, g6, b5 = r >> 3, g >> 2, b >> 3
    exact = ((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2))
    if exact != (r, g, b):
        raise LinkError(f"{where}: colour {value} is not an exact RGB565 value; the nearest "
                        f"bit-replicated colour is #{exact[0]:02X}{exact[1]:02X}{exact[2]:02X} "
                        "(decision O4)")
    return (r5 << 11) | (g6 << 5) | b5


def is_colour_key(key: str) -> bool:
    if key == "dynamic_color":   # a template member's per-instance colour slot flag
        return False
    return key in ("screen_bg", "color", "colour") or key.endswith(("_color", "_colour"))


def check_colours(value: object, where: str, themes: dict | None = None) -> None:
    """Every colour anywhere in `value`: colour-named keys and colour theme defaults.
    With `themes`, a colour may name one of them (`{"theme": name}`)."""
    if isinstance(value, dict):
        for key, item in value.items():
            if is_colour_key(key) and isinstance(item, dict) and themes is not None:
                theme_colour(item, themes, f"{where}.{key}")
            elif is_colour_key(key) and not isinstance(item, (dict, list)):
                rgb565(item, f"{where}.{key}")
            elif key == "default" and value.get("type") == "color":
                rgb565(item, f"{where}.default")
            else:
                check_colours(item, f"{where}.{key}", themes)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            check_colours(item, f"{where}[{index}]", themes)


def check_themes(themes: object, where: str) -> dict:
    """The scene's themes: name -> {type, default, dynamic}; colour defaults exact (O4)."""
    if not isinstance(themes, dict):
        raise LinkError(f"{where}: `themes` maps names to theme tokens")
    for name, token in themes.items():
        if not re.fullmatch(r"[a-z][a-z0-9_]*", name) or not isinstance(token, dict):
            raise LinkError(f"{where}.{name}: a theme is a lower-case identifier with a token object")
        if token.get("type") == "color" and "default" not in token:
            raise LinkError(f"{where}.{name}: a colour theme states its default")
    check_colours(themes, where)
    return themes


def theme_colour(reference: dict, themes: dict, where: str) -> int:
    """The default RGB565 colour of a `{"theme": name}` reference to a colour theme."""
    name = reference.get("theme")
    token = themes.get(name) if isinstance(name, str) else None
    if set(reference) != {"theme"} or token is None or token.get("type") != "color":
        raise LinkError(f"{where}: {reference!r} does not name a colour theme of the scene "
                        f"(declared: {', '.join(sorted(themes)) or 'none'})")
    return rgb565(token["default"], f"themes.{name}.default")


# --- fonts -----------------------------------------------------------------------

@dataclass
class TextFont:
    font: gsp_fonts.GlyphFont
    proxy: Path


class FontCatalog:
    """The store fonts behind the proxies, checked against their manifests on first use."""

    def __init__(self, proxy_manifest: Path = gsp_fonts.PROXY_MANIFEST,
                 icon_dir: Path = icon_font.OUT_DIR):
        self.proxy_manifest = Path(proxy_manifest)
        self.icon_dir = Path(icon_dir)
        self._entries = None
        self._fonts: dict[str, TextFont] = {}
        self._icons: tuple[icon_font.IconSet, Path] | None = None
        self._banned: dict[str, dict[tuple[int, int], tuple[int, int, int]]] = {}
        self.dependencies: set[Path] = set()

    def add_product_fonts(self, manifest: Path, root: Path, namespace: str) -> None:
        """Extend the store with product-owned, hash-checked fonts only."""
        if self._entries is None:
            self._entries = {entry.name: entry for entry in gsp_fonts.read_manifest(self.proxy_manifest).values()}
            self.dependencies.add(self.proxy_manifest)
        for entry in gsp_fonts.read_manifest(manifest).values():
            if not re.fullmatch(r"[A-Za-z0-9_]+", entry.name) or not entry.name.startswith(namespace + "_"):
                raise LinkError(f"{manifest}: product fonts must use the {namespace}_ namespace")
            if entry.name in self._entries or any(entry.proxy.name == old.proxy.name for old in self._entries.values()):
                raise LinkError(f"{manifest}: product font collides with a shared font: {entry.name}")
            for resource in (entry.source, entry.proxy, entry.fallback):
                if resource is not None and (not resource.is_relative_to(root) or not resource.is_file()):
                    raise LinkError(f"{manifest}: font resources must stay inside the product directory")
            self._entries[entry.name] = entry
        self.dependencies.add(manifest)

    def manifest_record(self) -> dict:
        fonts = {}
        for name, entry in (self._entries or {}).items():
            record = {"source": str(entry.source), "sourceSha256": entry.source_sha256,
                      "proxy": str(entry.proxy), "proxySha256": entry.proxy_sha256}
            if entry.fallback is not None:
                record["fallback"] = {"source": str(entry.fallback), "sourceSha256": entry.fallback_sha256}
            fonts[name] = record
        return {"format": 1, "fonts": fonts}

    def text(self, name: str, where: str) -> TextFont:
        if name in self._fonts:
            return self._fonts[name]
        if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_]+", name):
            raise LinkError(f"{where}: font {name!r} must name a store font, e.g. mosaico_body_24; "
                            "fragments never name font files")
        if self._entries is None:
            self._entries = {entry.name: entry for entry in gsp_fonts.read_manifest(self.proxy_manifest).values()}
            self.dependencies.add(self.proxy_manifest)
        entry = self._entries.get(name)
        if entry is None:
            raise LinkError(f"{where}: font {name} has no GSP proxy in {self.proxy_manifest.name}; "
                            f"known: {', '.join(sorted(self._entries))}")
        data = entry.proxy.read_bytes()
        try:
            font = gsp_fonts.load_source(entry)
        except gsp_fonts.FontError as exc:
            raise LinkError(f"{where}: {exc}") from None
        if hashlib.sha256(data).hexdigest() != entry.proxy_sha256:
            raise LinkError(f"{where}: the proxy of {name} is stale; run gsp_fonts.py proxies")
        problems = gsp_fonts.check_proxy(font, data)
        if problems:
            raise LinkError(f"{where}: {entry.proxy.name}: {problems[0]}")
        self.dependencies.update((entry.source, entry.proxy))
        if entry.fallback is not None:
            self.dependencies.add(entry.fallback)
        self._fonts[name] = TextFont(font, entry.proxy)
        return self._fonts[name]

    def icons(self) -> tuple[icon_font.IconSet, Path]:
        if self._icons is None:
            try:
                self._icons = icon_font.load_committed(self.icon_dir)
            except (icon_font.IconError, gsp_fonts.FontError) as exc:
                raise LinkError(f"icon font: {exc}") from None
            self.dependencies.update((self.icon_dir / icon_font.MANIFEST_NAME, self._icons[1],
                                      icon_font.ICON_MANIFEST,
                                      *(mask.source for mask in self._icons[0].masks)))
        return self._icons

    def banned_pairs(self, name: str, font: gsp_fonts.GlyphFont) -> dict[tuple[int, int], tuple[int, int, int]]:
        """Glyph pairs whose overlapping edges can differ from the parity reference beyond
        the parity rule."""
        if name not in self._banned:
            self._banned[name] = {pair: worst for pair, worst in gsp_fonts.overlap_pairs(font).items()
                                  if max(worst) > gsp_fonts.OVERLAP_LIMIT}
        return self._banned[name]


def charset_pairs(font: gsp_fonts.GlyphFont, charset: str,
                  pairs: dict[tuple[int, int], object]) -> list[str]:
    """Every ordered character pair of `charset` whose glyph pair is in `pairs`."""
    by_glyph: dict[int, list[str]] = {}
    for char in sorted(set(charset)):
        glyph = 0 if gsp_fonts.is_marker(ord(char)) else font.glyph_id(ord(char))
        if glyph:
            by_glyph.setdefault(glyph, []).append(char)
    return [a + b for (left, right) in pairs if left in by_glyph and right in by_glyph
            for a in by_glyph[left] for b in by_glyph[right]]


# --- linking -----------------------------------------------------------------------

@dataclass
class LinkedLabel:
    """A label as the store's metrics place it, for the gates (absolute box)."""
    name: str | None
    fragment: str
    kind: str          # "text" or "icon"
    font: str          # the store font's name, or the icon font's
    x: int
    y: int
    w: int
    h: int
    fg: int            # RGB565
    text: str
    runtime: bool
    icon: str | None = None
    theme: str | None = None   # the colour theme fg comes from (its default)
    hidden: bool = False       # hidden at start, itself or through an ancestor
    scope: str = "ui"          # "ui" (O2) or "conversation" (O14/D17)
    charset: str = ""          # a runtime label's declared charset
    lines: int = 1             # a runtime conversation paragraph's box, in lines

    def record(self) -> dict:
        record = {"name": self.name, "fragment": self.fragment, "kind": self.kind, "font": self.font,
                  "x": self.x, "y": self.y, "w": self.w, "h": self.h, "fg": f"0x{self.fg:04X}",
                  "text": self.text, "runtime": self.runtime, "hidden": self.hidden}
        if self.icon:
            record["icon"] = self.icon
        if self.theme:
            record["theme"] = self.theme
        if self.scope != "ui":
            record["scope"] = self.scope
        if self.charset:
            record["charsetCodepoints"] = len(set(self.charset))
        if self.lines != 1:
            record["lines"] = self.lines
        return record


@dataclass
class Linked:
    scene: dict
    labels: list[LinkedLabel]
    fonts: dict[str, Path]              # proxy file name -> committed proxy
    dependencies: list[Path] = field(default_factory=list)
    images: dict[str, Path] = field(default_factory=dict)   # file name -> committed image
    product: dict = field(default_factory=dict)
    font_manifest: dict = field(default_factory=dict)


def product_spec(path: Path) -> dict:
    """Read the independently validated ABI-v3 composition contract defensively.

    The linker is also a standalone tool, so it must not trust a CMake validator
    having run first. Every fragment stays inside the product, including symlinks.
    """
    path = Path(path).resolve()
    manifest = read_json(path, "product manifest")
    ui = manifest.get("ui")
    spec = ui.get("gsp") if isinstance(ui, dict) else None
    if not isinstance(spec, dict):
        raise LinkError(f"{path}: ui.gsp is required for product scene composition")
    namespace = spec.get("namespace")
    if not isinstance(namespace, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", namespace):
        raise LinkError(f"{path}: ui.gsp.namespace is a lower-case C identifier")
    modes, fragments, budgets = manifest.get("modes"), spec.get("fragments"), spec.get("budgets")
    if not isinstance(modes, list) or not 1 <= len(modes) <= 6:
        raise LinkError(f"{path}: product modes must contain 1..6 entries")
    if not isinstance(fragments, list) or len(fragments) != len(modes):
        raise LinkError(f"{path}: ui.gsp.fragments must contain one fragment per mode")
    if not isinstance(budgets, dict) or any(not isinstance(budgets.get(key), int)
            or isinstance(budgets[key], bool) or budgets[key] <= 0
            for key in ("font_bytes", "tile_bytes")):
        raise LinkError(f"{path}: ui.gsp.budgets requires positive font_bytes and tile_bytes")
    paths = []
    for item in fragments:
        if not isinstance(item, str) or not item or Path(item).is_absolute():
            raise LinkError(f"{path}: a product fragment is a relative file path")
        fragment = (path.parent / item).resolve()
        if not fragment.is_relative_to(path.parent) or not fragment.is_file():
            raise LinkError(f"{path}: product fragment {item!r} must stay inside the product directory")
        paths.append(fragment)
    if len(set(paths)) != len(paths):
        raise LinkError(f"{path}: a product fragment is listed twice")
    profile = spec.get("touch_target_profile", "standard")
    if profile not in ("standard", "large"):
        raise LinkError(f"{path}: touch_target_profile must be standard or large")
    font_manifest = None
    if "font_proxy_manifest" in spec:
        resource = spec["font_proxy_manifest"]
        if not isinstance(resource, str) or not resource or Path(resource).is_absolute():
            raise LinkError(f"{path}: font_proxy_manifest must be a relative JSON path")
        font_manifest = (path.parent / resource).resolve()
        if not font_manifest.is_relative_to(path.parent) or not font_manifest.is_file():
            raise LinkError(f"{path}: font_proxy_manifest must stay inside the product directory")
    return {"manifest": path, "namespace": namespace, "paths": paths, "budgets": budgets,
            "font_manifest": font_manifest,
            "large_controls": profile == "large",
            "mode_count": len(modes), "bounded_navigation":
            "bounded_navigation" in manifest.get("adapter", {}).get("capabilities", [])}


def namespace_product(fragment: dict, spec: dict, page: int, path: Path) -> dict:
    """Isolate product object/bind/callback names and attach roots to their Home page.

    Product events only report calls. Native navigation/toggle actions can mutate
    content before the runtime rejects a callback under a system overlay.
    """
    prefix = f"product_{spec['namespace']}_"
    fragment = json.loads(json.dumps(fragment))
    items = fragment.get("objects")
    if not isinstance(items, list) or not items:
        raise LinkError(f"{path}: product fragment objects must be a non-empty list")
    own_names = {item["name"] for item in items if isinstance(item, dict)
                 and isinstance(item.get("name"), str)}
    native_hits = []
    for index, obj in enumerate(items):
        if not isinstance(obj, dict):
            raise LinkError(f"{path}:objects[{index}]: an object must be a JSON object")
        for field in ("name", "bind"):
            if field in obj and (not isinstance(obj[field], str)
                                or not re.fullmatch(r"[a-z][a-z0-9_]*", obj[field])):
                raise LinkError(f"{path}: product {field} must be a lower-case C identifier")
        # Give an otherwise anonymous bound object a stable component key. The
        # generated product header uses keys and exposes no system raw bind IDs.
        if "bind" in obj and "name" not in obj:
            obj["name"] = obj["bind"]
        if obj.get("events"):
            if "name" not in obj:
                obj["name"] = f"input_{page}_{index}"
        parent = obj.get("parent_name")
        if parent is not None and parent not in own_names and parent != "panel":
            raise LinkError(f"{path}: product parent {parent!r} must belong to the same fragment")
        if "parent" in obj and obj["parent"] != -1:
            raise LinkError(f"{path}: product fragments name their parents")
        obj.pop("parent", None)
        obj["parent_name"] = "panel" if parent == "panel" else (prefix + parent if parent else f"home_page{page}")
        if "name" in obj:
            obj["name"] = prefix + obj["name"]
        if "bind" in obj:
            obj["bind"] = prefix + obj["bind"]
        if obj.get("type") in ("drawer", "page_flow", "stackview", "keyboard", "toggle", "slider",
                                "arc_slider", "list", "grid"):
            raise LinkError(f"{path}: product native input widget {obj['type']!r} is not supported; "
                            "use call events so system overlays can suppress input")
        events = obj.get("events", [])
        if not isinstance(events, list):
            raise LinkError(f"{path}: product events must be a list of call callbacks")
        for event in events:
            callback = event.get("callback") if isinstance(event, dict) else None
            if (not isinstance(event, dict) or event.get("action") != "call"
                    or not isinstance(callback, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", callback)):
                raise LinkError(f"{path}: product events must use a namespaced call callback")
            event["callback"] = prefix + callback
        if events:
            # GSP disabled controls still absorb hits. Isolate events on a
            # transparent child that the runtime can hide without changing a
            # product pixel or any product-owned visibility/enabled policy.
            native_hits.append({"type": "container", "name": obj["name"] + "_input",
                                "parent_name": obj["name"], "x": 0, "y": 0,
                                "w": obj.get("w", 0), "h": obj.get("h", 0),
                                "enabled": obj.get("enabled", True), "disabled_opacity": 0,
                                "hidden": False, "bind": obj["name"] + "_input_visible",
                                "bind_target": "visible", "events": obj.pop("events")})
    # Native hit candidates are visited first-match-first. Match the authored
    # painter order so later overlays win over an earlier full-page backdrop.
    items.extend(reversed(native_hits))
    fragment["fragment"] = prefix + str(fragment.get("fragment", page))
    return fragment


def geometry_bounds(obj: dict, by_name: dict[str, dict], page_relative: bool = False,
                    seen: tuple[str, ...] = ()) -> tuple[int, int, int, int]:
    """A conservative box including all authored runtime x/y/w/h bounds.

    A product page's horizontal placement is navigation, not its screen-space
    coordinates when active. Ignore that one transform while checking hit areas.
    """
    def extent(value: object, where: str) -> tuple[int, int]:
        default = static_number(value, where)
        return ((static_number(value.get("min", default), where),
                 static_number(value.get("max", default), where))
                if isinstance(value, dict) else (default, default))
    x0, x1 = extent(obj.get("x", 0), "input.x")
    y0, y1 = extent(obj.get("y", 0), "input.y")
    _, w = extent(obj.get("w", 0), "input.w")
    _, h = extent(obj.get("h", 0), "input.h")
    parent = obj.get("parent_name")
    if parent is not None:
        if parent in seen:
            raise LinkError(f"parent cycle through {parent!r}")
        container = by_name[parent]
        if not (page_relative and container.get("parent_name") == "home"):
            px0, py0, px1, py1 = geometry_bounds(container, by_name, page_relative, seen + (parent,))
            cw = static_number(container.get("w", 0), "input.parent.w")
            ch = static_number(container.get("h", 0), "input.parent.h")
            # The parent's right/bottom carries its dynamic origin range.
            x0, x1 = x0 + px0, x1 + px1 - cw
            y0, y1 = y0 + py0, y1 + py1 - ch
    return x0, y0, x1 + w, y1 + h


def product_input_record(root: dict, objects: list[dict], spec: dict) -> dict:
    """Generate system-reserved rectangles and conditional modal blockers.

    Regions come from the system scene, including hidden controls and bounded
    transforms. Hidden-at-start is never treated as permission for an overlap.
    """
    by_name = {obj["name"]: obj for obj in objects if "name" in obj}
    policy = root.get("input_policy", {})
    prefix = f"product_{spec['namespace']}_"
    reserved = []
    status = by_name.get("status")
    if status:
        reserved.append({"name": "status", "box": geometry_bounds(status, by_name)})
    home_y = policy.get("home_origin_y", root["h"])
    reserved.append({"name": "home_strip", "box": (0, home_y, root["w"], root["h"])})
    callbacks = policy.get("reserved_callbacks", ["panel_back"])
    modal = []
    system_targets = []
    for obj in objects:
        if obj.get("name", "").startswith(prefix):
            continue
        if any(event.get("callback") in callbacks for event in obj.get("events", [])):
            reserved.append({"name": obj.get("name", "system_back"),
                             "box": geometry_bounds(obj, by_name)})
        if obj.get("block_scene_swipe") and obj.get("name"):
            modal.append({"name": obj["name"], "box": geometry_bounds(obj, by_name)})
        if obj.get("events") or obj.get("type") in ("keyboard", "slider"):
            system_targets.append({"name": obj.get("name"), "box": geometry_bounds(obj, by_name),
                                   "callbacks": sorted({event["callback"]
                                       for event in obj.get("events", []) if "callback" in event}),
                                   "hidden_at_start": starts_hidden(obj, by_name)})
        if obj.get("type") == "drawer" and obj.get("name"):
            modal.append({"name": obj["name"], "box": geometry_bounds(obj, by_name)})
    targets = []
    def in_panel(obj: dict) -> bool:
        parent = obj.get("parent_name")
        seen = set()
        while parent in by_name and parent not in seen:
            if parent == "panel":
                return True
            seen.add(parent)
            parent = by_name[parent].get("parent_name")
        return False
    for obj in objects:
        if not obj.get("parent_name", "").startswith((prefix, "home_page")):
            continue
        if not obj.get("events"):
            continue
        box = geometry_bounds(obj, by_name, page_relative=True)
        panel = in_panel(obj)
        if panel and not (12 <= box[0] < box[2] <= 468 and 64 <= box[1] < box[3] <= 384):
            raise LinkError(f"{obj.get('name')}: product panel input must stay inside (12, 64, 468, 384)")
        if box[2] <= box[0] or box[3] <= box[1]:
            raise LinkError(f"{obj.get('name', 'product input')}: product input needs a positive hit box")
        for region in reserved:
            other = region["box"]
            if box[0] < other[2] and box[2] > other[0] and box[1] < other[3] and box[3] > other[1]:
                raise LinkError(f"{obj.get('name', 'product input')}: input box {box} overlaps "
                                f"system-reserved {region['name']} {tuple(other)}")
        targets.append({"name": obj.get("name"), "box": box,
                        "key": fnv1a32(obj["name"]), "enabled": obj.get("enabled", True),
                        "visual_parent": obj.get("parent_name"),
                        "scope": "panel" if panel else "content",
                        "callbacks": [event["callback"] for event in obj.get("events", [])]})
    # Deduplicate repeated Back controls from the system's language/page states.
    unique = {(r["name"], tuple(r["box"])): r for r in reserved}
    return {"reserved": list(unique.values()), "modal_blockers": modal,
            "system_targets": system_targets, "product_targets": targets}


def starts_hidden(obj: dict | None, by_name: dict[str, dict]) -> bool:
    """Whether an object is not drawn at start-up: it or an ancestor starts hidden, sits in
    a closed drawer (its content is off screen until the drawer opens), on a page of a
    page flow or stack view other than the one shown first (pages lie beside it, off
    screen), or in a row template (drawn only in its list's rows)."""
    while obj is not None:
        if obj.get("hidden") is True or "template" in obj:
            return True
        parent = by_name.get(obj.get("parent_name"))
        if parent is not None and parent.get("type") == "drawer" and not parent.get("open", False):
            return True
        if parent is not None and parent.get("type") == "page_flow":
            pages = parent.get("pages") or []
            selected = parent.get("selected", 0)
            if obj.get("name") in pages and pages.index(obj["name"]) != selected:
                return True
        if parent is not None and parent.get("type") == "stackview":
            prefix = f"{parent.get('name')}_page"
            name = obj.get("name", "")
            if name.startswith(prefix) and name[len(prefix):] != str(parent.get("initial_page", 0)):
                return True
        obj = parent
    return False


def read_json(path: Path, what: str) -> dict:
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise LinkError(f"{path}: cannot read the {what}: {exc}") from None
    if not isinstance(data, dict):
        raise LinkError(f"{path}: a {what} is a JSON object")
    return data


def static_number(value: object, where: str) -> int:
    """A geometry value: an integer, or a bounded runtime property's default."""
    if isinstance(value, dict):
        value = value.get("default")
    if not isinstance(value, int) or isinstance(value, bool):
        raise LinkError(f"{where}: expected an integer (or a runtime property with a default)")
    return value


def text_width(font: gsp_fonts.GlyphFont, text: str) -> int:
    """The width of a one-line, size-content label: the kerned advance sum."""
    pen = 0
    for index, char in enumerate(text):
        if gsp_fonts.is_marker(ord(char)):
            continue
        following = ord(text[index + 1]) if index + 1 < len(text) else 0
        pen += font.glyph_dsc(ord(char), following).adv
    return pen


def link_label(obj: dict, where: str, fragment: str, catalog: FontCatalog,
               fonts: dict[str, Path], themes: dict | None = None) -> LinkedLabel:
    """Resolve a label's font in place; return it as placed (box relative to its parent)."""
    if "fg_color" not in obj:
        raise LinkError(f"{where}: a label states its colour (`fg_color`)")
    theme = None
    if isinstance(obj["fg_color"], dict):
        fg = theme_colour(obj["fg_color"], themes or {}, f"{where}.fg_color")
        theme = obj["fg_color"]["theme"]
    else:
        fg = rgb565(obj["fg_color"], f"{where}.fg_color")
    bind_target = obj.get("bind_target", "text") if "bind" in obj else None
    runtime = bind_target == "text"
    if "icon" in obj:
        for key in ("font", "font_size", "text", "w", "h", "font_charset", "font_charset_file"):
            if key in obj:
                raise LinkError(f"{where}: an icon label gets `{key}` from its icon; remove it")
        if obj.get("text_align", "left") != "left":
            raise LinkError(f"{where}: an icon label is left-aligned (FONT-SOURCE.md placement rule)")
        icons, proxy = catalog.icons()
        name = obj.pop("icon")
        try:
            mask = icons.mask(name)
        except KeyError:
            raise LinkError(f"{where}: no icon {name!r} in the icon font") from None
        text = icons.text(name)
        obj.update(font=f"{FONTS_DIR}/{proxy.name}", font_size=icons.font.size_px, text=text,
                   text_align="left", w=mask.width, h=mask.height)
        if runtime:
            obj["font_charset"] = text
        fonts[proxy.name] = proxy
        return LinkedLabel(obj.get("name"), fragment, "icon", icon_font.FONT_NAME,
                           static_number(obj.get("x", 0), f"{where}.x"),
                           static_number(obj.get("y", 0), f"{where}.y"),
                           mask.width, mask.height, fg, text, runtime, name, theme)

    if "font" not in obj:
        raise LinkError(f"{where}: a label names its store font (`font`) or an `icon`")
    if "font_charset_file" in obj:
        raise LinkError(f"{where}: `font_charset_file` is not supported; list runtime characters "
                        "in `font_charset`")
    # Conversation text (the toast, later the reply surfaces) is what a person or
    # the assistant says: any codepoint of the conversation font, held to decision
    # O14's 2/3/2 where glyph edges overlap instead of O2's ban (register entry
    # D17, proven over the whole font by tools/gsp_conversation_font.py). Its pack
    # is 3.7 MB, so it leaves the application image for the `font` partition's
    # catalog (decision O13): `font_link: external`, tools/mosaico_font_catalog.py.
    scope = obj.pop("text_scope", "ui")
    if scope not in ("ui", "conversation"):
        raise LinkError(f"{where}: `text_scope` is \"ui\" or \"conversation\"")
    if scope == "conversation" and obj.get("font") != gsp_fonts.CONVERSATION_PROXY_NAME:
        raise LinkError(f"{where}: conversation text is set in "
                        f"{gsp_fonts.CONVERSATION_PROXY_NAME}")
    if obj.get("font") == gsp_fonts.CONVERSATION_PROXY_NAME and scope != "conversation":
        raise LinkError(f"{where}: {gsp_fonts.CONVERSATION_PROXY_NAME} is conversation text; "
                        "declare `\"text_scope\": \"conversation\"`")
    font_name = obj["font"]
    resolved = catalog.text(font_name, where)
    font = resolved.font
    if obj.get("font_size", font.size_px) != font.size_px:
        raise LinkError(f"{where}: {font_name} is a {font.size_px} px font; a proxy is only valid at "
                        "its own size")
    text = obj.get("text", "")
    if not isinstance(text, str):
        raise LinkError(f"{where}: `text` is a string")
    if "\n" in text or "\r" in text:
        raise LinkError(f"{where}: one label per line; static text is broken into lines "
                        "by mosaico_text_layout, never by GSP")
    missing = font.missing_codepoints(text)
    if missing:
        raise LinkError(f"{where}: {font_name} lacks {gsp_fonts._cps(missing)}; it would draw "
                        "placeholder boxes")
    banned = gsp_fonts.overlaps_beyond(font, text)
    if banned:
        raise LinkError(f"{where}: {text!r} holds {', '.join(pair for pair, _ in banned)}, whose "
                        f"overlapping edges can differ from the parity reference by more than "
                        f"{gsp_fonts.OVERLAP_LIMIT} levels; these pairs are banned from UI text")
    charset = ""
    if runtime:
        declared = obj.get("font_charset", "")
        if declared == FULL_CHARSET:
            if scope != "conversation":
                raise LinkError(f"{where}: `\"font_charset\": \"{FULL_CHARSET}\"` (every glyph of "
                                "the font) is for conversation text; UI text lists its characters")
            declared = "".join(chr(cp) for cp in sorted(font.codepoints())
                               if not gsp_fonts.is_marker(cp))
        charset = declared + text
        missing = font.missing_codepoints(charset)
        if missing:
            raise LinkError(f"{where}: runtime characters {gsp_fonts._cps(missing)} are not in {font_name}")
        kerned = charset_pairs(font, charset, gsp_fonts.kerned_glyph_pairs(font))
        if kerned:
            raise LinkError(f"{where}: runtime text could hold kerned pairs "
                            f"({', '.join(kerned[:8])}{', ...' if len(kerned) > 8 else ''}); GSP does "
                            "not kern runtime text (decision O2): use static labels or kerning-free "
                            "characters")
        if scope == "ui":
            banned_pairs = charset_pairs(font, charset, catalog.banned_pairs(font_name, font))
            if banned_pairs:
                raise LinkError(f"{where}: runtime text could hold {', '.join(banned_pairs[:8])}, "
                                "whose overlapping edges can differ from the parity reference "
                                "beyond the parity rule")
        obj["font_charset"] = declared
        obj["font_link"] = "external" if scope == "conversation" else "embedded"
    elif scope == "conversation":
        # Static text in the conversation font (the activation page's copy) draws
        # from the same pack as the runtime conversation text: gspc keeps one
        # pack per font and size and refuses two storage policies for it, so
        # every conversation label names the catalog (O13).
        obj["font_link"] = "external"
    # A runtime conversation paragraph: GSP breaks it into lines itself, in a
    # box `lines` line heights tall that clips the rest (GSP 1.4.0's label
    # wraps runtime text given a left-aligned, clipped box at least two lines
    # tall; components/label.md). Static text and UI text stay one line per
    # label.
    lines = obj.pop("lines", None)
    if lines is not None:
        if (not isinstance(lines, int) or isinstance(lines, bool) or lines < 2 or not runtime
                or scope != "conversation" or obj.get("text_align", "left") != "left"
                or obj.get("overflow", "clip") != "clip"):
            raise LinkError(f"{where}: `lines` (at least 2) is for a left-aligned, clipped runtime "
                            "conversation paragraph that GSP wraps itself")
        obj["overflow"] = "clip"
    box = font.line_height * (lines or 1)
    height = obj.get("h", "line")
    if height not in ("line", box):
        raise LinkError(f"{where}: a {font_name} label box is its line height, {font.line_height} px, "
                        "tall (GSP centres the line in its box); clip other heights with a container"
                        + (f" (a {lines}-line paragraph: {box} px)" if lines else ""))
    width = obj.get("w")
    if width == "content":
        if runtime:
            raise LinkError(f"{where}: runtime text has no content width; give `w` in pixels")
        width = text_width(font, text)
    if not isinstance(width, int) or isinstance(width, bool) or width <= 0:
        raise LinkError(f"{where}: `w` is a positive width in pixels or \"content\"")
    proxy_name = resolved.proxy.name
    # gspc requires the key even when a runtime label starts empty.
    obj.update(font=f"{FONTS_DIR}/{proxy_name}", font_size=font.size_px, w=width,
               h=box, text=text)
    fonts[proxy_name] = resolved.proxy
    return LinkedLabel(obj.get("name"), fragment, "text", font_name,
                       static_number(obj.get("x", 0), f"{where}.x"),
                       static_number(obj.get("y", 0), f"{where}.y"),
                       width, box, fg, text, runtime, theme=theme,
                       scope=scope, charset=charset, lines=lines or 1)


IMAGE_KEYS = ("image", "shift_icon", "delete_icon", "ok_icon")


def link_image(obj: dict, where: str, fragment_path: Path, images: dict[str, Path],
               key: str = "image") -> None:
    """Point an object's `image` (or a keyboard icon), relative to its fragment, at its
    copy in images/."""
    source = obj.get(key)
    if not isinstance(source, str) or not source or Path(source).is_absolute():
        raise LinkError(f"{where}: `{key}` names a file relative to the fragment")
    path = (fragment_path.parent / source).resolve()
    if not path.is_file():
        raise LinkError(f"{where}: no image {source} next to {fragment_path.name}")
    if path.name in images and images[path.name] != path:
        raise LinkError(f"{where}: two images are named {path.name}")
    images[path.name] = path
    obj[key] = f"{IMAGES_DIR}/{path.name}"


def link(scene_path: Path, extra_fragments: list[Path] | None = None,
         catalog: FontCatalog | None = None, underlays: list[Path] | None = None,
         product_manifest: Path | None = None, empty_product: bool = False,
         omit_setup: tuple[str, ...] = ()) -> Linked:
    """Merge a scene file's fragments (after `underlays`, then `extra_fragments`) into one
    scene."""
    catalog = catalog or FontCatalog()
    scene_path = Path(scene_path)
    root = read_json(scene_path, "scene")
    unknown = set(root) - SCENE_KEYS
    if unknown:
        raise LinkError(f"{scene_path.name}: unsupported scene keys {sorted(unknown)}; a scene holds "
                        f"{sorted(SCENE_KEYS)}")
    for key in ("screen", "w", "h", "fragments"):
        if key not in root:
            raise LinkError(f"{scene_path.name}: missing `{key}`")
    if not isinstance(root["fragments"], list) or not root["fragments"]:
        raise LinkError(f"{scene_path.name}: `fragments` lists the fragment files in paint order")
    themes = check_themes(root.get("themes", {}), f"{scene_path.name}.themes")
    check_colours({key: value for key, value in root.items() if key not in ("fragments", "themes")},
                  scene_path.name)
    paths = (list(underlays or []) + [scene_path.parent / str(item) for item in root["fragments"]
              if str(item) not in {f"fragments/{name}.json" for name in omit_setup}]
             + list(extra_fragments or []))
    spec = product_spec(product_manifest) if product_manifest else None
    if spec and spec["font_manifest"] is not None:
        catalog.add_product_fonts(spec["font_manifest"], spec["manifest"].parent, spec["namespace"])
    fragments = {path: read_json(path, "fragment") for path in paths}
    if "guide" in omit_setup:
        for fragment in fragments.values():
            if fragment.get("fragment") == "panel":
                fragment["objects"] = [o for o in fragment["objects"]
                                       if not o.get("name", "").startswith("panel_help")]
    # Style metadata must not export unused runtime property bindings.
    for fragment in fragments.values():
        for obj in fragment.get("objects", []):
            footer = obj.pop("_system_footer", False)
            if footer and spec and spec["large_controls"]:
                if obj.get("type") in ("rect", "container"):
                    obj.update(y=384, h=80)
                elif obj.get("icon"):
                    obj["y"] = 406
                else:
                    obj.update(font="mosaico_body_24", y=410, w=92)
    if spec:
        # Product mode names are dynamic UTF-8, filtered against the conversation
        # face at runtime. The placeholder's kern-free 20 px subset cannot carry
        # arbitrary product names. Use the matching catalog and full charset.
        for fragment in fragments.values():
            for obj in fragment.get("objects", []):
                if obj.get("name") == "status_name":
                    obj.update(font=gsp_fonts.CONVERSATION_PROXY_NAME,
                               text_scope="conversation", font_charset=FULL_CHARSET,
                               h="line", y=9)
        home_paths = [path for path in paths if fragments[path].get("fragment") == "home"]
        if len(home_paths) != 1:
            raise LinkError("product composition requires exactly one system Home fragment")
        home_path = home_paths[0]
        flow = next((obj for obj in fragments[home_path].get("objects", [])
                     if obj.get("type") == "page_flow" and obj.get("name") == "home"), None)
        if flow is None:
            raise LinkError("product composition requires the system Home page flow")
        flow = json.loads(json.dumps(flow))
        count = spec["mode_count"]
        flow.update(page_count=count, pages=[f"home_page{i}" for i in range(count)])
        if spec["bounded_navigation"]:
            flow["cyclic"] = False
        fragments[home_path] = {"fragment": "home", "objects": [flow] + [
            {"type": "layer", "name": f"home_page{i}", "parent_name": "home",
             "x": root["w"] * i, "y": -static_number(flow.get("y", 0), "home.y"),
             "w": root["w"], "h": root["h"]} for i in range(count)]}
        paths = [path for path in paths if fragments[path].get("fragment") not in ("wordmark", "icon")]
        insertion = paths.index(home_path) + 1
        product_paths = [] if empty_product else spec["paths"]
        paths[insertion:insertion] = product_paths
        for page, path in enumerate(product_paths):
            if path in fragments:
                raise LinkError(f"{path}: product fragment is already a system fragment")
            fragments[path] = namespace_product(read_json(path, "fragment"), spec, page, path)
    if len({path.resolve() for path in paths}) != len(paths):
        raise LinkError(f"{scene_path.name}: a fragment is listed twice")

    objects: list[dict] = []
    labels: list[tuple[LinkedLabel, dict]] = []
    fonts: dict[str, Path] = {}
    images: dict[str, Path] = {}
    names: dict[str, str] = {}
    macros: dict[str, str] = {}
    keys: dict[int, str] = {}
    binds: dict[str, str] = {}
    fragment_ids: dict[str, Path] = {}
    for path in paths:
        fragment = fragments[path]
        unknown = set(fragment) - FRAGMENT_KEYS
        if unknown:
            raise LinkError(f"{path.name}: unsupported fragment keys {sorted(unknown)}; a fragment "
                            f"holds {sorted(FRAGMENT_KEYS)}")
        fragment_id = fragment.get("fragment")
        if not isinstance(fragment_id, str) or not fragment_id:
            raise LinkError(f"{path.name}: `fragment` names the fragment")
        if fragment_id in fragment_ids:
            raise LinkError(f"{path.name}: fragment {fragment_id!r} is also {fragment_ids[fragment_id].name}")
        fragment_ids[fragment_id] = path
        items = fragment.get("objects")
        if not isinstance(items, list) or not items:
            raise LinkError(f"{path.name}: `objects` is a non-empty list")
        own_binds: set[str] = set()
        for index, item in enumerate(items):
            where = f"{path.name}:objects[{index}]"
            if not isinstance(item, dict) or not isinstance(item.get("type"), str):
                raise LinkError(f"{where}: an object is a JSON object with a `type`")
            obj = json.loads(json.dumps(item))
            if "parent" in obj and obj["parent"] != -1:
                raise LinkError(f"{where}: name the parent (`parent_name`); array indices change when "
                                "fragments are merged")
            name = obj.get("name")
            if name is not None:
                if not isinstance(name, str) or not name:
                    raise LinkError(f"{where}: `name` is a non-empty string")
                for table, key, what in ((names, name, "name"), (macros, macro_name(name), "C macro"),
                                         (keys, fnv1a32(name), "component key")):
                    if key in table:
                        raise LinkError(f"{where}: {name!r} collides with {table[key]} ({what} "
                                        f"{key if what != 'component key' else f'0x{key:08X}'})")
                    table[key] = f"{name!r} in {path.name}"
            bind = obj.get("bind")
            if bind is not None:
                if bind in binds and bind not in own_binds:
                    raise LinkError(f"{where}: bind {bind!r} is also declared by {binds[bind]}")
                binds.setdefault(bind, path.name)
                own_binds.add(bind)
            check_colours({key: value for key, value in obj.items() if key != "text"}, where, themes)
            if obj["type"] == "label":
                labels.append((link_label(obj, where, fragment_id, catalog, fonts, themes), obj))
            for key in IMAGE_KEYS:
                if key in obj:
                    link_image(obj, where, path, images, key)
            objects.append(obj)

    panel_idx = next((i for i, o in enumerate(objects) if o.get("name") == "panel"), None)
    if panel_idx is not None:
        all_named = {o["name"]: o for o in objects if "name" in o}
        def panel_descendant(obj: dict) -> bool:
            parent, seen = obj.get("parent_name"), set()
            while parent in all_named and parent not in seen:
                if parent == "panel":
                    return True
                seen.add(parent)
                parent = all_named[parent].get("parent_name")
            return False
        early_panel_children = [o for o in objects[:panel_idx] if panel_descendant(o)]
        if early_panel_children:
            objects = ([o for o in objects[:panel_idx] if not panel_descendant(o)]
                       + [objects[panel_idx]] + early_panel_children + objects[panel_idx + 1:])

    by_name = {obj["name"]: obj for obj in objects if "name" in obj}
    for obj in objects:
        parent = obj.get("parent_name")
        if parent is not None and parent not in by_name:
            raise LinkError(f"{obj.get('name', obj['type'])}: parent {parent!r} is not in the scene")

    def origin(obj: dict, seen: tuple = ()) -> tuple[int, int]:
        parent = obj.get("parent_name")
        if parent is None:
            return 0, 0
        if parent in seen:
            raise LinkError(f"parent cycle through {parent!r}")
        container = by_name[parent]
        x, y = origin(container, seen + (parent,))
        return (x + static_number(container.get("x", 0), f"{parent}.x"),
                y + static_number(container.get("y", 0), f"{parent}.y"))

    placed = []
    for label, obj in labels:
        dx, dy = origin(obj)
        label.x += dx
        label.y += dy
        label.hidden = starts_hidden(obj, by_name)
        placed.append(label)
    scene = {key: value for key, value in root.items() if key not in ("fragments", "note", "input_policy")}
    scene["objects"] = objects
    home = by_name.get("home", {})
    product = {"format": 1, "home_pages": home.get("page_count", 0), "namespace": None,
               "objects": [], "binds": [], "callbacks": [], "fonts": [], "budgets": {}}
    if len({(obj.get("font"), obj.get("font_size")) for obj in objects if "font" in obj}) > 32:
        raise LinkError("the composed scene exceeds the shared 32 (font, size) pack budget")
    if spec:
        prefix = f"product_{spec['namespace']}_"
        owned = [obj for obj in objects if obj.get("name", "").startswith(prefix)
                 or obj.get("parent_name", "").startswith(prefix)
                 or obj.get("parent_name", "").startswith("home_page")]
        product.update(namespace=spec["namespace"], budgets=spec["budgets"],
                       objects=[{"name": obj["name"], "key": fnv1a32(obj["name"])}
                                for obj in owned if obj.get("name", "").startswith(prefix)],
                       binds=[{"name": obj["bind"], "object": obj["name"],
                               "target": obj.get("bind_target", "text")}
                              for obj in owned if "bind" in obj],
                       callbacks=sorted({event["callback"] for obj in owned
                                         for event in obj.get("events", [])}),
                       fonts=sorted({obj["font"].split("/")[-1] for obj in owned if "font" in obj}),
                       input=product_input_record(root, objects, spec),
                       source_objects=len(owned),
                       source_fragment_counts={fragment_id: len(fragments[path]["objects"])
                                               for fragment_id, path in fragment_ids.items()})
    dependencies = sorted({scene_path, *paths, *catalog.dependencies, *images.values(),
                           Path(__file__), FONT_TOOLS / "gsp_fonts.py",
                           FONT_TOOLS / "icon_font.py"})
    if spec:
        dependencies.append(spec["manifest"])
    return Linked(scene, placed, fonts, [Path(path).resolve() for path in dependencies], images, product, catalog.manifest_record())


def write(linked: Linked, output: Path, depfile: Path | None = None) -> None:
    """The linked scene, its proxies in fonts/, the label record and the depfile."""
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    (output.parent / "text_fonts.json").write_text(json.dumps(linked.font_manifest, indent=2) + "\n", encoding="utf-8")
    fonts_dir = output.parent / FONTS_DIR
    fonts_dir.mkdir(exist_ok=True)
    for stale in fonts_dir.glob("*.ttf"):
        if stale.name not in linked.fonts:
            stale.unlink()
    for name, source in sorted(linked.fonts.items()):
        target = fonts_dir / name
        if not target.is_file() or target.read_bytes() != source.read_bytes():
            shutil.copyfile(source, target)
    images_dir = output.parent / IMAGES_DIR
    if linked.images or images_dir.is_dir():
        images_dir.mkdir(exist_ok=True)
        for stale in images_dir.iterdir():
            if stale.name not in linked.images:
                stale.unlink()
    for name, source in sorted(linked.images.items()):
        target = images_dir / name
        if not target.is_file() or target.read_bytes() != source.read_bytes():
            shutil.copyfile(source, target)
    output.write_text(json.dumps(linked.scene, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    record = {"format": 1, "scene": linked.scene["screen"], "w": linked.scene["w"], "h": linked.scene["h"],
              "screen_bg": f"0x{rgb565(linked.scene.get('screen_bg', '#000000'), 'screen_bg'):04X}",
              "labels": [label.record() for label in linked.labels]}
    link_record(output).write_text(json.dumps(record, ensure_ascii=False, indent=1) + "\n",
                                   encoding="utf-8")
    product_record(output).write_text(json.dumps(linked.product, ensure_ascii=False, indent=1) + "\n",
                                     encoding="utf-8")
    if depfile:
        def escape(path: Path) -> str:
            return str(path).replace("\\", "/").replace(" ", "\\ ")
        Path(depfile).write_text(f"{escape(output)}: " + " \\\n  ".join(
            escape(path) for path in linked.dependencies) + "\n", encoding="utf-8")


def link_record(output: Path) -> Path:
    """Where `write` puts the label record of a linked scene."""
    output = Path(output)
    return output.with_name(output.stem + ".link.json")


def product_record(output: Path) -> Path:
    """The isolated product API's input, consumed after gspc assigns callback IDs."""
    output = Path(output)
    return output.with_name(output.stem + ".product.json")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("scene", type=Path, help="the scene file (e.g. components/mosaico_core/ui/system.scene.json)")
    parser.add_argument("--fragment", type=Path, action="append", default=[],
                        help="another fragment, linked after the scene's own (repeatable)")
    parser.add_argument("--underlay", type=Path, action="append", default=[],
                        help="a fragment linked before the scene's own, below them (repeatable)")
    parser.add_argument("--product-manifest", type=Path,
                        help="compose ui.gsp fragments into Home before the system layers")
    parser.add_argument("--omit-setup", action="append", default=[],
                        choices=("boot", "guide", "activation", "pairing"))
    parser.add_argument("--empty-product", action="store_true",
                        help="compile the same Home without product content for incremental budgets")
    parser.add_argument("-o", "--output", type=Path, required=True, help="the linked scene JSON")
    parser.add_argument("--depfile", type=Path, help="write a Make-style depfile for the build")
    args = parser.parse_args(argv)
    try:
        linked = link(args.scene, args.fragment, underlays=args.underlay,
                      product_manifest=args.product_manifest, empty_product=args.empty_product,
                      omit_setup=tuple(args.omit_setup))
        write(linked, args.output, args.depfile)
    except (LinkError, gsp_fonts.FontError, OSError) as exc:
        print(f"mosaico_scene_link: {exc}", file=sys.stderr)
        return 1
    print(f"linked {len(linked.scene['objects'])} objects ({len(linked.labels)} labels, "
          f"{len(linked.fonts)} fonts) into {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
