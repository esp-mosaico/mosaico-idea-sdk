#!/usr/bin/env python3
"""Framework C sources for source-contract tests, by component and by name.

A contract test asserts what a function does. Read that function by name with
``definition()`` (or its body with ``body()``), or a component's whole source
set with ``component_text()``, and the assertion stays true when code moves
between the files of a component. Read a fixed file with ``read()`` only when
the file's identity is the point: what it includes, which list names it, which
state a translation unit owns.

    definition("board_network_init", "mosaico_board")
    definition("static bool voice_tts_wire_start(", "mosaico_voice")  # checks the head
    body("mosaico_voice_init", "mosaico_voice")        # between the outer braces
    block_after(text, "if (err != ESP_OK)")             # a block inside a text

Text that belongs to no component (a managed component, the simulator) is read
with ``definition_in(text, symbol)`` / ``body_in(text, symbol)``.

The scanner is lexical, not a C parser: comments, string and character
literals and preprocessor directives are masked before braces are counted,
each branch of a conditional is counted from the depth at its ``#if``, and
every top-level ``{`` is classified by the text in front of it (a function,
a ``struct``/``union``/``enum``, or an initialised variable). A lookup fails
loudly when it finds no definition or more than one.
"""

from __future__ import annotations

from dataclasses import dataclass
import functools
from pathlib import Path
import re
from typing import Iterable, Mapping


ROOT = Path(__file__).resolve().parents[1]
COMPONENTS = ROOT / "components"

# The configuration the reference firmware builds: without these features the
# voice and wake entry points are stubs, not the code a contract describes.
# Pass ``config`` to read another configuration.
DEFAULT_CONFIG: Mapping[str, bool] = {
    "CONFIG_MOSAICO_XIAOZHI_ENABLE": True,
    "CONFIG_MOSAICO_WAKE_WORD_ENABLE": True,
}


class SourceLookupError(AssertionError):
    """A definition is missing or ambiguous; the message says where it looked."""


def read(relative: str) -> str:
    """One file by its path from the repository root (for file-identity checks)."""
    return _read(str(relative))


@functools.lru_cache(maxsize=None)
def _read(relative: str) -> str:
    return (ROOT / relative).read_text(encoding="utf-8")


# ── Component source sets ───────────────────────────────────────────────

_CMAKE_COMMAND = re.compile(r"\b(set|list)\s*\(([^()]*)\)", re.S)


def _cmake_lists(path: Path) -> dict[str, list[str]]:
    """The *_SOURCE_FILES lists a *_sources.cmake file sets or appends to.

    Conditions are ignored: a list holds every file any configuration adds.
    """
    text = re.sub(r"(?m)#.*$", "", path.read_text(encoding="utf-8"))
    lists: dict[str, list[str]] = {}
    for command, arguments in _CMAKE_COMMAND.findall(text):
        words = re.findall(r'"[^"]*"|\S+', arguments)
        if command == "list":
            if len(words) < 2 or words[0] != "APPEND":
                continue
            name, values = words[1], words[2:]
        elif words:
            name, values = words[0], words[1:]
        else:
            continue
        expanded: list[str] = []
        for value in (value.strip('"') for value in values):
            reference = re.fullmatch(r"\$\{(\w+)\}", value)
            if reference:
                expanded.extend(lists.get(reference.group(1), []))
            elif value.endswith(".c"):
                expanded.append(value)
        lists[name] = (lists.get(name, []) if command == "list" else []) + expanded
    return {name: files for name, files in lists.items() if name.endswith("_SOURCE_FILES")}


@functools.lru_cache(maxsize=None)
def _component_files(component: str) -> tuple[str, ...]:
    root = COMPONENTS / component
    if not root.is_dir():
        raise SourceLookupError(f"no component {component!r} under {COMPONENTS}")
    lists_path = next(iter(sorted(root.glob("*_sources.cmake"))), None)
    if lists_path is not None:
        sources = [f for files in _cmake_lists(lists_path).values() for f in files]
    else:
        # Without a source list, src/**/*.c is the component.
        sources = [str(p.relative_to(root)) for p in sorted((root / "src").rglob("*.c"))]
    sources = list(dict.fromkeys(sources))
    if not sources:
        raise SourceLookupError(f"{component}: no sources")
    # Public and private headers belong to the component; a header next to
    # the sources (src/gsp/) to the directory compiling it.
    source_dirs = {str(Path(s).parent) for s in sources}
    headers = [
        str(header.relative_to(root)) for header in sorted(root.rglob("*.h"))
        if header.relative_to(root).parts[0] in ("include", "private")
        or str(header.relative_to(root).parent) in source_dirs
    ]
    return tuple(f"components/{component}/{path}" for path in (*sources, *headers))


def component_sources(component: str) -> dict[str, str]:
    """Path (from the repository root) -> text of a component's sources and headers.

    Every file any of the component's source lists names; sources come before
    headers.
    """
    return {path: _read(path) for path in _component_files(component)}


def component_text(component: str) -> str:
    """A component's sources and headers joined (see component_sources)."""
    return "\n".join(component_sources(component).values())


# ── Lexical scan ────────────────────────────────────────────────────────

_NON_CODE = re.compile(
    r"//[^\n]*"
    r"|/\*.*?\*/"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r"|^[ \t]*\#(?:\\\n|/\*.*?\*/|[^\n])*",
    re.S | re.M,
)
_IDENT = r"[A-Za-z_]\w*"
_CONDITIONAL = re.compile(r"\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b")


@dataclass(frozen=True)
class Definition:
    name: str
    kind: str  # "function", "aggregate", "variable" or "macro"
    path: str
    line: int
    start: int
    end: int
    brace: int  # offset of the opening '{', -1 without one
    conditions: tuple[tuple[str, int], ...]  # (#if line, branch index), outermost first
    text: str

    def where(self) -> str:
        guards = "".join(f" [{c}{' #else' * (b > 0)}]" for c, b in self.conditions)
        return f"{self.path}:{self.line}{guards}"


def _mask(text: str) -> tuple[str, list[tuple[int, int, str]]]:
    """Blank comments, literals and directives, keeping offsets and newlines."""
    out, directives, last = [], [], 0
    for match in _NON_CODE.finditer(text):
        chunk = match.group(0)
        out += [text[last : match.start()], re.sub(r"[^\n]", " ", chunk)]
        if chunk.lstrip().startswith("#"):
            directives.append((match.start(), match.end(), chunk))
        last = match.end()
    out.append(text[last:])
    return "".join(out), directives


def _directive_line(chunk: str) -> str:
    return " ".join(re.sub(r"\\\n|/\*.*?\*/|//.*", " ", chunk, flags=re.S).split())


def _matching_open(masked: str, close: int) -> int:
    depth = 0
    for index in range(close, -1, -1):
        depth += (masked[index] == ")") - (masked[index] == "(")
        if depth == 0:
            return index
    return -1


def _classify(masked_head: str) -> tuple[str, list[str]] | None:
    """Kind and names of the top-level item whose head precedes a '{' or ';'."""
    head = masked_head.strip()
    if not head:
        return None
    if re.fullmatch(r"extern\s*", head):  # extern "C" {, with the string masked
        return ("transparent", [])
    depth = 0
    for index, char in enumerate(head):
        depth += (char == "(") - (char == ")")
        if char == "=" and depth == 0:
            before = re.sub(r"(\[[^\]]*\]\s*)+$", "", head[:index].rstrip())
            name = re.search(rf"({_IDENT})\s*$", before)
            return ("variable", [name.group(1)] if name else [])
    aggregate = re.search(rf"\b(struct|union|enum)(?:\s+({_IDENT}))?\s*$", head)
    if aggregate:
        return ("aggregate", [aggregate.group(2)] if aggregate.group(2) else [])
    while head.endswith(")"):
        opening = _matching_open(head, len(head) - 1)
        name = re.search(rf"({_IDENT})\s*$", head[:opening]) if opening > 0 else None
        if name is None:
            return None
        if name.group(1) == "__attribute__":
            head = head[: name.start()].rstrip()
            continue
        if not head[: name.start()].strip():
            # A macro that defines a function (ESP_SYSTEM_INIT_FN(name, ...))
            # names it by its first argument.
            argument = re.match(rf"\s*({_IDENT})", head[opening + 1 :])
            return ("function", [argument.group(1)] if argument else [])
        return ("function", [name.group(1)])
    return None


def _scan_text(text: str, path: str) -> tuple[Definition, ...]:
    masked, directives = _mask(text)
    directive_at = {start: chunk for start, _end, chunk in directives}

    found: list[Definition] = []
    conditions: list[tuple[str, int]] = []
    branch_depths: list[list[int | None]] = []  # [depth at #if, depth after 1st branch]
    item_start = depth = transparent = 0
    open_item: tuple | None = None
    pending: tuple | None = None

    def add(name: str, kind: str, start: int, end: int, brace: int, guards: tuple) -> None:
        found.append(Definition(name, kind, path, text.count("\n", 0, start) + 1,
                                start, end, brace, guards, text[start:end]))

    for index, char in enumerate(masked):
        if index in directive_at:
            chunk = directive_at[index]
            macro = re.match(rf"[ \t]*#\s*define\s+({_IDENT})", chunk)
            if macro:
                add(macro.group(1), "macro", index + chunk.index("#"),
                    index + len(chunk.rstrip()), -1, tuple(conditions))
            line = _directive_line(chunk)
            keyword = _CONDITIONAL.match(line)
            keyword = keyword.group(1) if keyword else None
            # Only one branch is compiled and each may open a brace of its
            # own, so every branch starts from the depth at its #if and the
            # first branch's depth continues after #endif.
            if keyword in ("if", "ifdef", "ifndef"):
                conditions.append((line, 0))
                branch_depths.append([depth, None])
            elif conditions and keyword in ("elif", "else"):
                conditions[-1] = (line if keyword == "elif" else conditions[-1][0],
                                  conditions[-1][1] + 1)
                if branch_depths[-1][1] is None:
                    branch_depths[-1][1] = depth
                depth = branch_depths[-1][0]
            elif conditions and keyword == "endif":
                conditions.pop()
                _at_if, after_first = branch_depths.pop()
                if after_first is not None:
                    depth = after_first
            continue
        if char == "{":
            if depth == 0:
                head = masked[item_start:index]
                kind = _classify(head)
                if kind and kind[0] == "transparent":
                    transparent += 1
                    item_start = index + 1
                    continue
                start = item_start + len(head) - len(head.lstrip())
                open_item = (*(kind or ("other", [])), start, index, tuple(conditions))
            depth += 1
        elif char == "}":
            if depth == 0:
                if not transparent:
                    raise SourceLookupError(f"{path}: unbalanced '}}' at offset {index}")
                transparent -= 1
                item_start = index + 1
                continue
            depth -= 1
            if depth == 0 and open_item is not None:
                kind, names, start, brace, guards = open_item
                open_item = None
                if kind == "function":
                    for name in names:
                        add(name, kind, start, index + 1, brace, guards)
                    item_start = index + 1
                else:
                    pending = (kind, names, start, brace, index + 1, guards)
        elif char == ";" and depth == 0:
            if pending is not None:
                kind, names, start, brace, close, guards = pending
                if kind == "aggregate":
                    # "typedef struct {...} name_t;" names the type and
                    # "static struct {...} s_state;" a variable of it.
                    trailer = [word for word in re.findall(_IDENT, masked[close:index])
                               if not word.startswith("__")]
                    typedef = re.match(r"\s*typedef\b", masked[start:close])
                    names = [*names, *(trailer[-1:] if typedef else trailer[:1])]
                for name in names:
                    add(name, kind, start, index + 1, brace, guards)
                pending = None
            else:
                head = masked[item_start:index]
                kind = _classify(head)
                if kind and kind[0] == "variable" and kind[1]:
                    start = item_start + len(head) - len(head.lstrip())
                    add(kind[1][0], "variable", start, index + 1, -1, tuple(conditions))
            item_start = index + 1
    if depth != 0:
        raise SourceLookupError(f"{path}: {depth} unclosed '{{' at end of file")
    return tuple(found)


@functools.lru_cache(maxsize=None)
def _scan(path: str) -> tuple[Definition, ...]:
    return _scan_text(_read(path), path)


@functools.lru_cache(maxsize=None)
def _by_name(path: str) -> dict[str, tuple[Definition, ...]]:
    index: dict[str, list[Definition]] = {}
    for found in _scan(path):
        index.setdefault(found.name, []).append(found)
    return {name: tuple(found) for name, found in index.items()}


# ── Lookups ─────────────────────────────────────────────────────────────

def _excluded(found: Definition, config: Mapping[str, bool]) -> bool:
    """True when ``config`` decides one of the definition's conditions is false.

    Only a bare "#if NAME", "#if !NAME", "#if defined(NAME)", "#ifdef NAME" or
    "#ifndef NAME" is decided; any other condition keeps both branches.
    """
    for condition, branch in found.conditions:
        match = re.fullmatch(
            r"#\s*(if|ifdef|ifndef)\s+(!?)\s*(?:defined\s*\(\s*(\w+)\s*\)|(\w+))",
            condition,
        )
        if not match or branch > 1:
            continue
        name = match.group(3) or match.group(4)
        if name not in config:
            continue
        taken = bool(config[name]) != (match.group(1) == "ifndef" or bool(match.group(2)))
        if taken != (branch == 0):
            return True
    return False


def _normal(text: str) -> str:
    return " ".join(re.sub(r"\s*([(),*])\s*", r"\1", text).split())


def _symbol(symbol: str) -> tuple[str, str | None]:
    """The name a symbol or signature prefix refers to, and the prefix if any."""
    name = symbol.strip()
    if re.fullmatch(_IDENT, name):
        return name, None
    plain = re.sub(r"__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)", " ", name)
    call = re.search(rf"({_IDENT})\s*\(", plain)
    words = re.findall(_IDENT, plain[: call.end()] if call else plain)
    if not words:
        raise ValueError(f"not a symbol or a signature prefix: {symbol!r}")
    return (call.group(1) if call else words[-1]), name


def _signature_matches(found: Definition, name: str, signature: str) -> bool:
    """The prefix appears in the definition's head from a word start.

    It may leave out leading qualifiers ("void foo(" matches "static void
    foo(int a)"), as a search of the source for it would, but must not start
    after the name.
    """
    text, prefix = _normal(found.text), _normal(signature)
    position = text.find(prefix)
    head = re.search(rf"\b{re.escape(name)}\b", text)
    return (position == 0 or (position > 0 and text[position - 1] == " ")) and \
        head is not None and position <= head.start()


def _choose(candidates: Iterable[Definition], symbol: str, where: str,
            config: Mapping[str, bool] | None) -> Definition:
    name, signature = _symbol(symbol)
    config = DEFAULT_CONFIG if config is None else config
    matching = [d for d in candidates if d.name == name and not _excluded(d, config)]
    # A private namespace alias changes the emitted linker name, while the
    # source definition deliberately keeps its short owner-local spelling.
    # Prefer that function body to a pure identifier-to-identifier alias.
    if any(d.kind == "function" for d in matching):
        matching = [d for d in matching if not (d.kind == "macro" and
            re.fullmatch(rf"#\s*define\s+{re.escape(name)}\s+{_IDENT}\s*", d.text))]
    # One file named by several source lists is one definition, not two.
    matching = list({(d.path, d.start): d for d in matching}.values())
    if not matching:
        raise SourceLookupError(f"no definition of {name!r} in {where}")
    if len(matching) > 1:
        raise SourceLookupError(
            f"{len(matching)} definitions of {name!r} in {where}: "
            + "; ".join(d.where() for d in matching)
            + " -- pass file= or config= to choose one")
    found = matching[0]
    if signature is not None and not _signature_matches(found, name, signature):
        raise SourceLookupError(
            f"{found.where()}: {name!r} does not match {signature!r}: {found.text[:120]!r}")
    return found


def _find(symbol: str, component: str, file: str | None = None,
          config: Mapping[str, bool] | None = None) -> Definition:
    paths = _component_files(component)
    if file is not None:
        paths = tuple(p for p in paths if p == file or p.endswith("/" + file.lstrip("/")))
        if not paths:
            raise SourceLookupError(f"{component}: no file {file!r}")
    where = f"{component} (file={file!r})"
    name = _symbol(symbol)[0]
    return _choose((d for path in paths for d in _by_name(path).get(name, ())),
                   symbol, where, config)


def definition(symbol: str, component: str, *,
               file: str | None = None, config: Mapping[str, bool] | None = None) -> str:
    """The full text of the one definition named ``symbol`` in ``component``.

    ``symbol`` names a function, macro, struct/union/enum/typedef or
    initialised variable, or is a function's signature prefix ("static bool
    foo(") that the definition's head must contain. SourceLookupError when
    there is none or more than one: choose with ``file`` (a path suffix, for
    same-named static functions) or ``config`` (CONFIG_* truth values
    replacing DEFAULT_CONFIG).
    """
    return _find(symbol, component, file, config).text


def definitions(symbols: Iterable[str], component: str, **options) -> str:
    """Several definitions joined, for a contract that spans a group of functions."""
    return "\n\n".join(definition(symbol, component, **options) for symbol in symbols)


def _body(found: Definition) -> str:
    if found.brace < 0:
        raise SourceLookupError(f"{found.where()}: {found.name!r} has no body")
    return found.text[found.brace - found.start + 1 : -1]


def body(symbol: str, component: str, *,
         file: str | None = None, config: Mapping[str, bool] | None = None) -> str:
    """A function definition's body, between its outer braces (see definition())."""
    return _body(_find(symbol, component, file, config))


def definition_in(text: str, symbol: str, *, config: Mapping[str, bool] | None = None) -> str:
    """definition() for a text outside the components (managed code, the simulator)."""
    return _choose(_scan_text(text, "<text>"), symbol, "the given text", config).text


def body_in(text: str, symbol: str, *, config: Mapping[str, bool] | None = None) -> str:
    """body() for a text outside the components."""
    return _body(_choose(_scan_text(text, "<text>"), symbol, "the given text", config))


def block_after(text: str, marker: str) -> str:
    """The body of the first balanced ``{...}`` after ``marker`` in ``text``.

    Braces inside comments and literals do not count.
    """
    masked = _mask(text)[0]
    opening = masked.find("{", text.index(marker))
    if opening < 0:
        raise SourceLookupError(f"no block after {marker!r}")
    depth = 0
    for index in range(opening, len(masked)):
        depth += (masked[index] == "{") - (masked[index] == "}")
        if depth == 0:
            return text[opening + 1 : index]
    raise SourceLookupError(f"unterminated block after {marker!r}")


def conditional_block(opening: str, component: str) -> str:
    """The one preprocessor conditional that opens with ``opening``, to its #endif.

    ``opening`` is the directive's start ("#ifdef CONFIG_X"), found in
    whichever file of the component holds it.
    """
    wanted = " ".join(opening.split())
    found: list[tuple[str, int, int]] = []
    for path in _component_files(component):
        directives = _mask(_read(path))[1]
        for index, (start, _end, chunk) in enumerate(directives):
            keyword = _CONDITIONAL.match(chunk)
            if not (keyword and keyword.group(1) in ("if", "ifdef", "ifndef")
                    and _directive_line(chunk).startswith(wanted)):
                continue
            depth = 0
            for _later_start, later_end, later in directives[index:]:
                nested = _CONDITIONAL.match(later)
                if nested and nested.group(1) in ("if", "ifdef", "ifndef"):
                    depth += 1
                elif nested and nested.group(1) == "endif":
                    depth -= 1
                    if depth == 0:
                        found.append((path, start, later_end))
                        break
    if len(found) != 1:
        places = ", ".join(f"{path}:{_read(path).count(chr(10), 0, start) + 1}"
                           for path, start, _end in found)
        raise SourceLookupError(f"{len(found)} conditionals opening with {opening!r} "
                                f"in {component}" + (f": {places}" if places else ""))
    path, start, end = found[0]
    return _read(path)[start:end]
