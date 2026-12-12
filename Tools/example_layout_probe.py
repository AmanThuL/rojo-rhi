#!/usr/bin/env python3
"""Generate the layout probe of an example from its own Slang sources.

Every `rojoRHI::root<T>()` call names a root type T. A root is flat (scalars, vectors and Addr only), so its
struct text is self-contained and is copied verbatim into a probe shader that declares one `gRoot_<T>`
StructuredBuffer per root, ready for Tools/shader_layout.py.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path


COMMENTS = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
ROOT_CALL = re.compile(r"\brojoRHI\s*(?:::|\.)\s*root\s*<\s*([^<>]*?)\s*>")
ANY_ROOT = re.compile(r"\broot\s*<")
IDENTIFIER = re.compile(r"[A-Za-z_]\w*")
MEMBER = re.compile(r"^([A-Za-z_][\w:]*)\s+([A-Za-z_]\w*)\s*;$")
SCALAR_OR_VECTOR = re.compile(
    r"^(?:u?int|float|half|double|bool|u?int(?:8|16|32|64)_t|float(?:16|32|64)_t)(?:[1-4](?:x[1-4])?)?$"
)
ADDR = "rojoRHI::Addr"

PROBE_ENTRY = """[shader("compute")]
[numthreads(1, 1, 1)]
void probeMain()
{
}
"""


class ProbeError(Exception):
    """A root that cannot be copied into a probe."""


class Definition:
    def __init__(self, path: Path, first_line: int, text: str, blanked: str) -> None:
        self.path = path
        self.first_line = first_line
        self.text = text
        self.blanked = blanked


def blank_comments(text: str) -> str:
    """Replace both comment forms with spaces, keeping every newline and offset."""
    return COMMENTS.sub(lambda match: re.sub(r"[^\n]", " ", match.group()), text)


def line_of(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def normalize(text: str) -> str:
    return " ".join(text.split())


def find_roots(sources: dict[Path, str]) -> set[str]:
    roots: set[str] = set()
    for path, text in sources.items():
        blanked = blank_comments(text)
        accepted = set()
        for match in ROOT_CALL.finditer(blanked):
            name = match.group(1)
            if not IDENTIFIER.fullmatch(name):
                raise ProbeError(f"{path}:{line_of(blanked, match.start())}: root type {name} must be an unqualified "
                                 "name defined in the example's shaders")
            roots.add(name)
            accepted.add(match.start() + blanked[match.start() : match.end()].index("root"))
        for match in ANY_ROOT.finditer(blanked):
            if match.start() not in accepted:
                raise ProbeError(f"{path}:{line_of(blanked, match.start())}: write the call as rojoRHI::root<T>() "
                                 "so the layout check can find it")
    return roots


def find_definitions(name: str, sources: dict[Path, str]) -> list[Definition]:
    pattern = re.compile(r"^[ \t]*struct\s+" + re.escape(name) + r"\s*\{([^{}]*)\}\s*;", re.M)
    found = []
    for path, text in sources.items():
        blanked = blank_comments(text)
        for match in pattern.finditer(blanked):
            start = match.start() + len(match.group()) - len(match.group().lstrip(" \t"))
            found.append(Definition(path, line_of(blanked, start), text[start : match.end()], blanked[start : match.end()]))
    return found


def check_members(name: str, definition: Definition) -> None:
    body = definition.blanked[definition.blanked.index("{") + 1 : definition.blanked.rindex("}")]
    line_number = definition.first_line + definition.blanked[: definition.blanked.index("{")].count("\n")
    for statement in body.split(";"):
        leading = statement[: len(statement) - len(statement.lstrip())]
        line_number += leading.count("\n")
        text = statement.strip()
        if text:
            match = MEMBER.match(text + ";")
            if not match:
                raise ProbeError(f"{definition.path}:{line_number}: root {name} has a member that is not `<type> <name>;`: {text}")
            type_, member = match.groups()
            if type_ != ADDR and not SCALAR_OR_VECTOR.match(type_):
                raise ProbeError(
                    f"{definition.path}:{line_number}: root {name} member {member} has type {type_}, "
                    "which is not a scalar, vector or Addr: a nested struct breaks the flat root rules"
                )
        line_number += text.count("\n") + statement[len(leading) + len(text):].count("\n")


def pick_definition(name: str, sources: dict[Path, str]) -> Definition:
    found = find_definitions(name, sources)
    if not found:
        raise ProbeError(f"root {name} is read through rojoRHI::root<{name}>() but no given file defines struct {name}")
    first = found[0]
    for other in found[1:]:
        if normalize(other.blanked) != normalize(first.blanked):
            raise ProbeError(
                f"root {name} is defined differently in {first.path}:{first.first_line} and {other.path}:{other.first_line}"
            )
    check_members(name, first)
    return first


def generate(sources: dict[Path, str]) -> str:
    roots = sorted(find_roots(sources))
    definitions = [pick_definition(name, sources) for name in roots]
    files = ", ".join(str(path) for path in sources)
    lines = [f"// Generated by Tools/example_layout_probe.py from {files}; do not edit.", "", "import RojoRHI;", ""]
    for definition in definitions:
        lines += [definition.text.rstrip(), ""]
    lines += [f"StructuredBuffer<{name}> gRoot_{name};" for name in roots]
    if roots:
        lines.append("")
    lines.append(PROBE_ENTRY.rstrip("\n"))
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("inputs", nargs="+", type=Path, help="the example's .slang files")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args(argv)
    try:
        sources = {path: path.read_text(encoding="utf-8") for path in args.inputs}
        text = generate(sources)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        if not args.out.exists() or args.out.read_text(encoding="utf-8") != text:
            args.out.write_text(text, encoding="utf-8")
    except (ProbeError, OSError, UnicodeDecodeError) as error:
        print(f"example layout probe failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
