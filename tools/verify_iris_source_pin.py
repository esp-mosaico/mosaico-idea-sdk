#!/usr/bin/env python3
"""Keep the app's ESP-Iris dependency, utils gitlink and wire protocol aligned."""

from __future__ import annotations

import re
import argparse
import configparser
import json
from pathlib import Path
import subprocess
from urllib.parse import urlsplit


from mosaico_utils_paths import ESP_IRIS_COMPONENT_REL, UTILS_REL


ROOT = Path(__file__).resolve().parents[1]
UTILS = UTILS_REL.as_posix()


def repository_identity(value: str) -> str:
    """Compare hosted Git repositories across HTTPS and SSH transports."""
    value = value.strip()
    if "://" not in value:
        match = re.fullmatch(r"(?:[^/@:]+@)?([A-Za-z0-9.-]+):(.+)", value)
        if match is None:
            raise ValueError("repository requires an HTTPS or SSH URL")
        value = f"ssh://{match.group(1)}/{match.group(2)}"
    parsed = urlsplit(value)
    if (parsed.scheme not in ("https", "ssh") or not parsed.hostname or
            parsed.password is not None or parsed.query or parsed.fragment or
            (parsed.scheme == "https" and parsed.username is not None)):
        raise ValueError("repository requires an unambiguous HTTPS or SSH URL")
    path = parsed.path.strip("/")
    if path.endswith(".git"):
        path = path[:-4]
    if len(path.split("/")) < 2 or any(part in ("", ".", "..") for part in path.split("/")):
        raise ValueError("repository requires an owner and repository path")
    host = parsed.hostname.lower()
    port = parsed.port
    if port is not None and port != {"https": 443, "ssh": 22}[parsed.scheme]:
        host += f":{port}"
    return f"{host}/{path}"


def utils_repository(root: Path) -> str:
    config = configparser.ConfigParser(interpolation=None)
    config.read_string((root / ".gitmodules").read_text())
    entries = [section for section in config.sections()
               if section.startswith('submodule "') and config.get(section, "path", fallback="").strip() == UTILS]
    if len(entries) != 1:
        raise ValueError(".gitmodules requires one utils repository")
    return repository_identity(config.get(entries[0], "url"))


def mapping_block(text: str, name: str, indent: int) -> str:
    match = re.search(rf"(?m)^{' ' * indent}{re.escape(name)}:\s*$", text)
    if match is None:
        raise ValueError(f"missing mapping {name}")
    rest = text[match.end():]
    end = re.search(rf"(?m)^\S|^ {{{0},{indent}}}\S", rest)
    return rest[:end.start()] if end else rest


def version_of_iris(text: str) -> str:
    block = mapping_block(text, "esp_iris", 2)
    versions = re.findall(r"(?m)^    version: [\"']?([0-9a-f]{40})[\"']?\s*$", block)
    if len(versions) != 1:
        raise ValueError("ESP-Iris requires one exact 40-character commit")
    return versions[0]


def scalar(block: str, name: str, indent: int) -> str:
    values = re.findall(rf"(?m)^{' ' * indent}{re.escape(name)}: (.+?)\s*$", block)
    if len(values) != 1:
        raise ValueError(f"missing/ambiguous {name}")
    return values[0].strip("\"'")


def protocol_version(text: str) -> int:
    text = re.sub(r"//[^\n]*|/\*.*?\*/", " ", text, flags=re.S)
    found = re.findall(r"(?m)^\s*#\s*define\s+ESP_IRIS_PROTOCOL_VERSION\s+(\d+)U?\s*$", text)
    if len(found) != 1:
        raise ValueError("missing/ambiguous ESP_IRIS_PROTOCOL_VERSION")
    return int(found[0])


def verify(root: Path = ROOT, build_dir: Path | None = None) -> list[str]:
    problems = []
    repository = None
    try:
        repository = utils_repository(root)
    except (OSError, ValueError, configparser.Error) as error:
        problems.append(f".gitmodules: {error}")
    index = subprocess.check_output(["git", "-C", str(root), "ls-files", "--stage", "--", UTILS], text=True)
    match = re.fullmatch(r"160000 ([0-9a-f]{40}) 0\t" + re.escape(UTILS) + r"\n?", index)
    if match is None:
        return ["utils must be an exact initialized Git submodule"]
    pin = match.group(1)
    actual = subprocess.check_output(["git", "-C", str(root / UTILS), "rev-parse", "HEAD"], text=True).strip()
    if actual != pin:
        problems.append(f"utils checkout {actual} differs from gitlink {pin}")
    if subprocess.check_output(["git", "-C", str(root / UTILS), "status", "--porcelain=v1",
                                "--untracked-files=normal"], text=True).strip():
        problems.append("utils checkout has uncommitted source changes")
    component = (root / ESP_IRIS_COMPONENT_REL).resolve()
    try:
        fallback = "components/mosaico_iris/idf_component.yml"
        text = (root / fallback).read_text()
        if version_of_iris(text) != pin:
            problems.append(f"{fallback}: standalone git fallback differs from utils gitlink {pin}")
        entry = mapping_block(text, "esp_iris", 2)
        if repository_identity(scalar(entry, "git", 4)) != repository:
            problems.append(f"{fallback}: standalone git repository differs from utils .gitmodules")
    except (OSError, ValueError) as error:
        problems.append(f"{fallback}: {error}")
    headers = [component / "include/esp_iris_protocol.h"]
    for name, project in (("dependencies.lock", root),
                          ("examples/product_template/dependencies.lock", root / "examples/product_template")):
        try:
            text = (root / name).read_text()
            entry = mapping_block(text, "esp_iris", 2)
            source = mapping_block(entry, "source", 4)
            kind = scalar(source, "type", 6)
            if kind == "local":
                path = (project / scalar(source, "path", 6)).resolve()
                if path != component:
                    problems.append(f"{name}: local ESP-Iris source {path} differs from utils {component}")
                version = scalar((component / "idf_component.yml").read_text(), "version", 0)
                if scalar(entry, "version", 4) != version:
                    problems.append(f"{name}: local ESP-Iris version differs from its pinned manifest")
            elif kind == "git":
                found = version_of_iris(text)
                if found != pin:
                    problems.append(f"{name}: esp_iris {found} differs from utils gitlink {pin}")
                if repository_identity(scalar(source, "git", 6)) != repository:
                    problems.append(f"{name}: git repository differs from utils .gitmodules")
                headers += list((project / "managed_components").glob("*esp_iris/include/esp_iris_protocol.h"))
            else:
                problems.append(f"{name}: unexpected ESP-Iris source type {kind}")
        except (OSError, ValueError) as error:
            problems.append(f"{name}: {error}")
    if build_dir is not None:
        try:
            metadata = json.loads((build_dir / "project_description.json").read_text())
            selected = Path(metadata["build_component_info"]["esp_iris"]["dir"]).resolve()
            if selected != component:
                problems.append(f"{build_dir}: configured ESP-Iris {selected} differs from utils {component}")
            headers.append(selected / "include/esp_iris_protocol.h")
        except (OSError, ValueError, KeyError) as error:
            problems.append(f"{build_dir}: cannot verify configured ESP-Iris source: {error}")
    for path in headers:
        label = str(path.relative_to(root)) if path.is_relative_to(root) else str(path)
        try:
            found = protocol_version(path.read_text())
            if found != 2:
                problems.append(f"{label}: wire protocol {found}; application requires 2")
        except (OSError, ValueError) as error:
            problems.append(f"{label}: {error}")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="also verify IDF's configured component path")
    args = parser.parse_args(argv)
    problems = verify(build_dir=args.build_dir)
    for problem in problems:
        print(f"IRIS PIN: {problem}")
    print("IRIS PIN " + ("FAIL" if problems else "OK"))
    return int(bool(problems))


if __name__ == "__main__":
    raise SystemExit(main())
