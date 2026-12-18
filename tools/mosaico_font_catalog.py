#!/usr/bin/env python3
"""Split a substituted GSP bundle into an app bundle and a font catalog, and check the two.

The conversation font uses an uncompressed 8-bit atlas of about 3.7 MB. It cannot travel
inside the application image, so the label that uses it declares
`"font_link": "external"` and `gspc font-link` moves that pack out of the bundle
into a *catalog*, a GSPB of GFB members keyed by asset id:

    app bundle  -> embedded in the firmware, as every other bundle is;
    catalog     -> written to the `font` partition and opened, at run time,
                   over the flash-mapped bytes with `gsp_font_catalog_create`
                   (borrowed, never copied: components/mosaico_fonts/src/
                   mosaico_gsp_conversation_font.c).

The pinned simulator has no catalog option (it loads one bundle), so the same
two files are put back together with `gspc font-link --materialize`. That
materialized bundle is what the PC backend and the gates run, and this script
proves it carries the same glyph bytes as the catalog the device maps, so a
simulator frame stands for a device frame.

Standard library only: it runs in the ESP-IDF Python at build time.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]
                       / "components" / "mosaico_fonts" / "tools"))

import gspc_format  # noqa: E402


class CatalogError(RuntimeError):
    """A split the build must refuse."""


def _font_link(gspc: Path, bundle: Path, out_dir: Path, *, catalog: str | None = None,
               materialize: Path | None = None) -> Path:
    """Run `gspc font-link` on one bundle; return the bundle it wrote."""
    out_dir.mkdir(parents=True, exist_ok=True)
    command = [str(gspc), "font-link", str(bundle), "--output-dir", str(out_dir)]
    if catalog is not None:
        command += ["--catalog", catalog]
    if materialize is not None:
        command += ["--materialize", str(materialize)]
    result = subprocess.run(command, capture_output=True, text=True, cwd=out_dir.parent)
    if result.returncode:
        raise CatalogError(f"gspc font-link failed ({result.returncode}): "
                           f"{(result.stdout + result.stderr).strip()[-1500:]}")
    written = out_dir / bundle.name
    if not written.is_file():
        raise CatalogError(f"gspc font-link wrote no {written.name} in {out_dir}")
    return written


def packs(data: bytes) -> dict[int, bytes]:
    """Every GFB member of a GSPB, by asset id."""
    return {member.member_id: member.data for member in gspc_format.Gspb.parse(data).font_packs()}


def external_labels(link_record: Path) -> list[str]:
    """The labels the linker gave `font_link: external`: runtime conversation text."""
    record = json.loads(link_record.read_text(encoding="utf-8"))
    return [label.get("name") or f"label {index}"
            for index, label in enumerate(record["labels"])
            if label.get("runtime") and label.get("scope") == "conversation"]


def unsplit(bundle: Path, app: Path, catalog: Path, materialized: Path) -> dict:
    """A bundle without runtime conversation text has nothing to externalise
    (static text carries only its own glyphs): the app bundle and the
    materialized bundle are the bundle itself, and the catalog is empty."""
    for target in (app, materialized):
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(bundle, target)
    catalog.parent.mkdir(parents=True, exist_ok=True)
    catalog.write_bytes(b"")
    size = bundle.stat().st_size
    return {"format": 1, "bundle": bundle.name, "bundleBytes": size, "appBytes": size,
            "catalogBytes": 0, "materializedBytes": size, "external": {},
            "embedded": [f"0x{asset:08x}" for asset in sorted(packs(bundle.read_bytes()))]}


def split(gspc: Path, bundle: Path, app: Path, catalog: Path, materialized: Path,
          work: Path) -> dict:
    """Write the app bundle, the catalog and the materialized bundle; check all three."""
    original = bundle.read_bytes()
    before = packs(original)
    linked_dir, mat_dir = work / "linked", work / "materialized"
    linked = _font_link(gspc, bundle, linked_dir, catalog=catalog.name)
    written_catalog = linked_dir.parent / catalog.name
    if not written_catalog.is_file():
        raise CatalogError(f"gspc font-link wrote no catalog {catalog.name}")
    catalog_packs = packs(written_catalog.read_bytes())
    if not catalog_packs:
        raise CatalogError(
            f"{bundle.name}: the catalog is empty, so nothing was externalised. The label that "
            "uses the conversation font must declare \"font_link\": \"external\"; without it the "
            "3.7 MB pack stays in the application image, which cannot hold it.")
    remaining = packs(linked.read_bytes())
    stayed = sorted(set(catalog_packs) & set(remaining))
    if stayed:
        raise CatalogError("packs are in both the app bundle and the catalog: "
                           + ", ".join(f"0x{asset:08x}" for asset in stayed))
    rebuilt = _font_link(gspc, linked, mat_dir, materialize=written_catalog)
    # The materialized bundle is the device's bundle plus its catalog, so it must
    # carry every member of the bundle we started from, with the same bytes. It is
    # not byte-identical to it: font-link moves the restored member to the front
    # and gives it the catalog's member name, which changes that member's name
    # hash and the bundle's content id. Nothing reads either - the runtime finds a
    # font by its asset id - so the check is on the members themselves. A scene's
    # own members (its GSB, its metadata and, when it has images, its resource
    # bundle) share the scene's id and differ in kind, so a member is its id and
    # its kind.
    after = {(member.member_id, member.kind): member.data
             for member in gspc_format.Gspb.parse(rebuilt.read_bytes()).members}
    started = {(member.member_id, member.kind): member.data
               for member in gspc_format.Gspb.parse(original).members}
    if after != started:
        differing = sorted(set(started) ^ set(after)) or sorted(
            key for key in started if started[key] != after.get(key))
        raise CatalogError(
            f"{bundle.name}: materializing the catalog did not reproduce the bundle's members: "
            + ", ".join(f"0x{asset:08x} (kind 0x{kind:x})" for asset, kind in differing[:8]))
    after_packs = {asset: data for (asset, kind), data in after.items()
                   if kind & 0xFFFF == gspc_format.MEMBER_GFB}
    for asset, data in catalog_packs.items():
        if after_packs.get(asset) != data:
            raise CatalogError(
                f"the catalog's pack 0x{asset:08x} differs from the materialized bundle's: the "
                "device would draw glyphs the simulator never showed")
    for target, source in ((app, linked), (catalog, written_catalog), (materialized, rebuilt)):
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    return {
        "format": 1,
        "bundle": bundle.name,
        "bundleBytes": len(original),
        "appBytes": app.stat().st_size,
        "catalogBytes": catalog.stat().st_size,
        "materializedBytes": materialized.stat().st_size,
        "external": {f"0x{asset:08x}": {
            "bytes": len(data),
            "glyphs": len(gspc_format.Gfb.parse(data).records),
            "sha256": hashlib.sha256(data).hexdigest(),
        } for asset, data in sorted(catalog_packs.items())},
        "embedded": [f"0x{asset:08x}" for asset in sorted(remaining)],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("bundle", type=Path, help="the substituted bundle to split")
    parser.add_argument("--gspc", type=Path, required=True, help="the pinned gspc")
    parser.add_argument("--app", type=Path, required=True,
                        help="write the app bundle (without the external packs) here")
    parser.add_argument("--catalog", type=Path, required=True,
                        help="write the font catalog (the `font` partition's image) here")
    parser.add_argument("--materialized", type=Path, required=True,
                        help="write the bundle the simulator loads here")
    parser.add_argument("--link-record", type=Path, required=True,
                        help="the linker's label record: a bundle without runtime conversation "
                             "text is not split, and its catalog is empty")
    parser.add_argument("--report", type=Path, help="write a JSON report here")
    parser.add_argument("--capacity", type=lambda value: int(value, 0),
                        help="fail when the catalog does not fit this many bytes; the partition "
                             "table reports its sizes in hexadecimal, so 0x... is accepted")
    args = parser.parse_args(argv)
    try:
        with tempfile.TemporaryDirectory(prefix="mosaico-font-catalog-") as directory:
            if external_labels(args.link_record):
                report = split(args.gspc, args.bundle, args.app, args.catalog,
                               args.materialized, Path(directory))
            else:
                report = unsplit(args.bundle, args.app, args.catalog, args.materialized)
        if args.capacity is not None and report["catalogBytes"] > args.capacity:
            raise CatalogError(
                f"the font catalog is {report['catalogBytes']} bytes and the `font` partition "
                f"holds {args.capacity}: it is short by "
                f"{report['catalogBytes'] - args.capacity} bytes. `model` and `font` are "
                "adjacent (partitions.csv, decision O13); a new split needs the owner and a "
                "System Update of the partition table.")
        if args.report:
            args.report.write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8")
        print(f"font catalog: {report['catalogBytes']} bytes, "
              f"{len(report['external'])} external pack(s); app bundle {report['appBytes']} bytes "
              f"(was {report['bundleBytes']})")
        return 0
    except (CatalogError, gspc_format.FormatError) as exc:
        print(f"mosaico_font_catalog: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
