#!/usr/bin/env python3
"""Give every entry of a Metal shader file its own lane count and lane index, in place.

In a file of several entries, the pinned Slang (2026.14.1) declares `[[threads_per_simdgroup]]`, and likewise
`[[thread_index_in_simdgroup]]`, on the first entry that reads it alone. Every later entry that reads it, of any
stage, reads a field of its KernelContext that nothing set. Compiled alone, with `-entry`, each entry is right.

This tool takes the MSL and the reflection that slangc wrote for a whole file, and the compile command that wrote
them without its `-o` and `-reflection-json`. It does nothing unless the file has several entries, its MSL names
a lane input, and some entry that is not a vertex entry, compiled alone, declares a lane input that it lacks in the
whole file. Then it replaces the MSL by every entry compiled alone, in the reflection's order, each in a namespace
of its own: the helpers and the KernelContext of two entries share names and not layouts. The entry function is
declared in the namespace as `rojorhiEntry_<entry>`, with `host_name` giving the library the name `<entry>`, so its signature
sees the types of its unit and nothing it declares hides a name of `metal`. Metal takes a function constant's index
once in a file, and Slang names a constant by what else its unit holds, so a later unit that declares an index again
names the first unit's constant in place of its own. The `#line` numbers stay as they are.

Metal gives a vertex function neither input and refuses to compile one that declares it. A joined vertex entry reads
0 in their place, where the whole file left them unset, so a file that built before still builds.

A unit that does not have the one shape this joins, or an entry whose signature it cannot find, fails the build.

Verified on the pinned Slang 2026.14.1 only. A Slang pin bump must re-prove it, and can drop this tool once a
whole file declares each entry's lane inputs.

Usage: metal_wave_entries.py <file.metal> <file.metal.json> -- <slangc> <argument>...
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from collections.abc import Callable, Sequence
from pathlib import Path
from typing import NamedTuple

LANE_INPUTS = ("[[threads_per_simdgroup]]", "[[thread_index_in_simdgroup]]")
# The MSL attribute of each stage the reflection names.
STAGE_ATTRIBUTES = {
    "compute": "kernel",
    "vertex": "vertex",
    "fragment": "fragment",
    "amplification": "object",
    "mesh": "mesh",
}
USING = "using namespace metal;"
USING_LINE = re.compile(r"(?m)^" + re.escape(USING) + r"(?=\r?$)")
STAGE_ATTRIBUTE = re.compile(r"\[\[\s*(?:" + "|".join(STAGE_ATTRIBUTES.values()) + r")\s*(?=[\],])")
# A specialization constant of the source, at program scope. Group 1 is its type, group 2 its name, group 3 its index.
FUNCTION_CONSTANT = re.compile(r"(?m)^constant ([^;=\n]*?) (\w+) \[\[function_constant\((\d+)\)\]\];(?=\r?$)")
ANY_FUNCTION_CONSTANT = re.compile(r"\[\[\s*function_constant\b")
# A parameter list on one line, its parentheses balanced two deep, as `[[buffer(0)]]` and `int(8)` nest.
PARAMETERS = r"\((?:[^()\r\n]|\((?:[^()\r\n]|\([^()\r\n]*\))*\))*\)"
VERTEX_LANE_INPUT = re.compile(r"uint (\w+) \[\[(?:threads_per_simdgroup|thread_index_in_simdgroup)\]\]")
# What cannot stand inside the namespace a unit is put in.
GLOBAL_ONLY = re.compile(r"(?m)^[ \t]*(#[ \t]*include|namespace)\b")


class WaveEntriesError(Exception):
    """A file whose MSL this cannot join."""


class Entry(NamedTuple):
    name: str
    stage: str


def signature(text: str, entry: Entry, label: str) -> re.Match[str]:
    """The one definition of `entry`: its stage attribute, any further attributes, return type, name, parameters.

    Group 1 ends at the stage attribute's name, group 2 is the function's name and group 3 the parameter list, with
    its parentheses. A list that spans lines, or that no body follows, is not found.
    """
    attribute = STAGE_ATTRIBUTES.get(entry.stage)
    if attribute is None:
        raise WaveEntriesError(f"{label}: entry '{entry.name}' has the unknown stage '{entry.stage}'")
    pattern = (
        r"(?m)^(\[\[" + attribute + r")\]\](?:\s*\[\[\w+(?:\([^()\n]*\))?\]\])*\s+"
        r"[^(;{}\n]*?\b(" + re.escape(entry.name) + r")(" + PARAMETERS + r")(?=\s*\{)"
    )
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise WaveEntriesError(
            f"{label}: expected one `[[{attribute}]]` function named '{entry.name}' with its parameters on one line "
            f"before its body, found {len(matches)}"
        )
    return matches[0]


def lane_inputs(text: str, entry: Entry, label: str) -> set[str]:
    parameters = signature(text, entry, label).group(3)
    return {name for name in LANE_INPUTS if name in parameters}


def without_lane_inputs(unit: str, entry: Entry, label: str) -> str:
    """A vertex entry's MSL with each lane input it declares turned from a parameter into a local that is 0."""
    found = signature(unit, entry, label)
    declared = found.group(3)
    if not any(name in declared for name in LANE_INPUTS):
        return unit
    names: list[str] = []
    kept: list[str] = []
    for part in declared[1:-1].split(", "):
        local = VERTEX_LANE_INPUT.fullmatch(part)
        if local:
            names.append(local.group(1))
        else:
            kept.append(part)
    parameters = ", ".join(kept)
    if any(name in parameters for name in LANE_INPUTS):
        raise WaveEntriesError(f"{label}: the lane inputs of vertex entry '{entry.name}' have an unexpected form")
    zeros = "".join(f" uint {name} = 0U;" for name in names)
    body = unit.index("{", found.end(3)) + 1
    return f"{unit[: found.start(3)]}({parameters}){unit[found.end(3) : body]}{zeros}{unit[body:]}"


def share_function_constants(unit: str, scope: str, constants: dict[str, tuple[str, str, str]], label: str) -> str:
    """`unit` without its declarations of the function constants whose index an earlier unit declared, each use of
    one naming that unit's constant instead. Every line stays where it was.

    `constants` maps an index to the type, name and namespace that declared it, and gains those `unit` declares first.
    """
    if len(FUNCTION_CONSTANT.findall(unit)) != len(ANY_FUNCTION_CONSTANT.findall(unit)):
        raise WaveEntriesError(f"{label}: a function constant is declared in an unexpected form")
    renames: dict[str, str] = {}

    def share(found: re.Match[str]) -> str:
        kind, name, index = found.groups()
        first_kind, first_name, first_scope = constants.setdefault(index, (kind, name, scope))
        if kind != first_kind:
            raise WaveEntriesError(f"{label}: function constant {index} is both '{first_kind}' and '{kind}'")
        if first_scope == scope:
            return found.group(0)
        renames[name] = f"::{first_scope}::{first_name}"
        return ""

    unit = FUNCTION_CONSTANT.sub(share, unit)
    if not renames:
        return unit
    # All in one pass: a unit may give two constants the names the earlier unit gave them the other way round.
    return re.sub(rf"\b(?:{'|'.join(renames)})\b", lambda found: renames[found.group(0)], unit)


def namespaced(unit: str, entry: Entry, constants: dict[str, tuple[str, str, str]], label: str) -> str:
    """One entry's MSL, compiled alone, put in the namespace `rojorhiEntry_<entry>`."""
    label = f"{label}: entry '{entry.name}' alone"
    usings = list(USING_LINE.finditer(unit))
    if len(usings) != 1:
        raise WaveEntriesError(f"{label}: expected one `{USING}` line, found {len(usings)}")
    using = usings[0]
    if any(line.strip() and not line.startswith("#") for line in unit[: using.start()].splitlines()):
        raise WaveEntriesError(f"{label}: a declaration comes before `{USING}`")
    if GLOBAL_ONLY.search(unit, using.end()):
        raise WaveEntriesError(f"{label}: an `#include` or a namespace comes after `{USING}`")
    functions = len(STAGE_ATTRIBUTE.findall(unit))
    if functions != 1:
        raise WaveEntriesError(f"{label}: expected one entry function, found {functions}")
    scope = f"rojorhiEntry_{entry.name}"
    unit = share_function_constants(unit, scope, constants, label)
    found = signature(unit, entry, label)
    newline = "\r\n" if "\r\n" in unit else "\n"
    return "".join(
        (
            unit[: using.end()],
            f" namespace {scope} {{",
            unit[using.end() : found.end(1)],
            f', host_name("{entry.name}")',
            unit[found.end(1) : found.start(2)],
            scope,
            unit[found.end(2) :],
            "" if unit.endswith("\n") else newline,
            "}",
            newline,
        )
    )


def joined(whole: str, entries: Sequence[Entry], alone: Callable[[Entry], str], label: str) -> str | None:
    """The MSL that replaces `whole`, or None where `whole` is right as it is. `alone` compiles one entry."""
    if len(entries) < 2 or not any(name in whole for name in LANE_INPUTS):
        return None
    units = [(entry, alone(entry)) for entry in entries]
    units = [
        (entry, without_lane_inputs(unit, entry, label) if entry.stage == "vertex" else unit) for entry, unit in units
    ]
    if all(lane_inputs(unit, entry, label) <= lane_inputs(whole, entry, label) for entry, unit in units):
        return None
    constants: dict[str, tuple[str, str, str]] = {}
    return "".join(namespaced(unit, entry, constants, label) for entry, unit in units)


def read(path: Path) -> str:
    # UTF-8 with newline translation off, on every host, so no byte of the MSL changes on the way through.
    with path.open(encoding="utf-8", newline="") as source:
        return source.read()


def reflected_entries(reflection: Path) -> list[Entry]:
    try:
        return [Entry(entry["name"], entry["stage"]) for entry in json.loads(read(reflection))["entryPoints"]]
    except (ValueError, KeyError, TypeError) as error:
        raise WaveEntriesError(f"{reflection}: not a slangc reflection: {error!r}") from error


def process(msl: Path, reflection: Path, command: Sequence[str]) -> bool:
    """Rewrite `msl` in place where an entry lacks a lane input, and return whether it did."""
    with tempfile.TemporaryDirectory(prefix="rojorhi-waves-") as scratch:

        def alone(entry: Entry) -> str:
            output = Path(scratch) / f"{entry.name}.metal"
            argv = [*command, "-entry", entry.name, "-stage", entry.stage, "-o", str(output)]
            # The compile of the whole file has printed the file's warnings, so only a failure is shown.
            completed = subprocess.run(argv, capture_output=True, encoding="utf-8", errors="replace")
            if completed.returncode != 0:
                raise WaveEntriesError(f"{msl}: {' '.join(argv)} failed\n{completed.stderr}")
            return read(output)

        text = joined(read(msl), reflected_entries(reflection), alone, str(msl))
    if text is None:
        return False
    with msl.open("w", encoding="utf-8", newline="") as target:
        target.write(text)
    return True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("msl", type=Path, help="the .metal file slangc wrote for the whole file")
    parser.add_argument("reflection", type=Path, help="the reflection of the same compile")
    parser.add_argument("command", nargs="+", help="after `--`, that compile without -o and -reflection-json")
    args = parser.parse_args(argv)
    try:
        process(args.msl, args.reflection, args.command)
    except (OSError, UnicodeDecodeError, WaveEntriesError) as error:
        print(f"metal_wave_entries: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
