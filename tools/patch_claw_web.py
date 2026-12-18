#!/usr/bin/env python3
"""Patch the upstream ESP-Claw single-file WebUI for the Mosaico portal.

Use the gzip built from the pinned, patched SolidJS sources. Inject the
paired transport before the application starts. IDF uses the checked-in
result without a Node.js build dependency.
"""
from __future__ import annotations
import argparse
import gzip
from pathlib import Path

BOOTSTRAP_PATH = Path(__file__).resolve().parents[1] / 'components/esp_claw_runtime/web/mosaico.js'

def patch(source: Path, output: Path) -> None:
    with gzip.open(source, 'rt', encoding='utf-8') as stream:
        html = stream.read()
    marker = '</head>'
    if 'mosaico-provider' not in html or 'mosaico.claw.pairing-token' in html:
        raise SystemExit('expected a fresh build of the Mosaico channel UI')
    if marker not in html:
        raise SystemExit(f'no {marker} marker in {source}')
    html = html.replace(marker, '<script>' + BOOTSTRAP_PATH.read_text() + '</script>\n' + marker, 1)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open('wb') as raw:
        stream = gzip.GzipFile(fileobj=raw, mode='wb', compresslevel=9, mtime=0)
        stream.write(html.encode('utf-8'))
        stream.close()

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    patch(args.source, args.output)
