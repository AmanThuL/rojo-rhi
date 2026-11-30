#!/usr/bin/env python3
"""Check that a CMake build directory compiles RojoRHI's own sources with link-time optimization, or without it.

The build directory is a configured RojoRHI build of one configuration. A Ninja or Makefile build is read from its
compile_commands.json (configure with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON): every compile command of the RojoRHI target,
and of RojoRHIMetalCpp on a metal4 build, must hold the compiler's link-time optimization flag, -flto in any form or
MSVC's /GL. A Visual Studio build is read
from RojoRHI.vcxproj: the named configuration's settings must enable whole-program optimization. CMake's own
link-time optimization probe, which compiles in a directory of its own, is never read.

    python3 check_lto.py BUILD_DIR [--config Release] [--expect on|off]
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

TARGET_OBJECT = re.compile(r"RojoRHI(?:MetalCpp)?\.dir[\\/]")
LTO_FLAG = re.compile(r"(?:^|\s)\"?(?:-flto(?:=[^\s\"]*)?|[-/]GL)\"?(?=\s|$)")
VCXPROJ_GROUP = re.compile(
    r"<(PropertyGroup|ItemDefinitionGroup)\b[^>]*Condition=\"[^\"]*'(?P<config>[^'|]+)\|[^\"]*\"[^>]*>(?P<body>.*?)</\1>",
    re.DOTALL)
WHOLE_PROGRAM = re.compile(r"<WholeProgramOptimization>\s*true\s*</WholeProgramOptimization>", re.IGNORECASE)


def command(entry: dict) -> str:
    """Return an entry's command line, from `command` or by joining `arguments`."""
    return entry.get("command") or " ".join(entry.get("arguments", []))


def from_database(database: Path) -> list[bool]:
    """Return, for each compile command of RojoRHI's targets, whether it holds a link-time optimization flag."""
    entries = [entry for entry in json.loads(database.read_text())
               if TARGET_OBJECT.search(entry.get("output") or command(entry))]
    return [bool(LTO_FLAG.search(command(entry))) for entry in entries]


def from_project(project: Path, config: str) -> list[bool]:
    """Return, for the configuration's settings groups of RojoRHI.vcxproj, whether whole-program optimization is on."""
    groups = [match.group("body") for match in VCXPROJ_GROUP.finditer(project.read_text(errors="replace"))
              if match.group("config") == config]
    return [any(WHOLE_PROGRAM.search(body) for body in groups)] if groups else []


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build", type=Path, help="a configured RojoRHI build directory")
    parser.add_argument("--config", default="Release", help="the configuration a Visual Studio project is read for")
    parser.add_argument("--expect", choices=("on", "off"), default="on", help="whether link-time optimization is expected")
    args = parser.parse_args()
    database = args.build / "compile_commands.json"
    projects = sorted(path for path in args.build.rglob("RojoRHI.vcxproj") if "_CMakeLTOTest" not in str(path))
    if database.is_file():
        results, source = from_database(database), str(database)
    elif projects:
        results, source = from_project(projects[0], args.config), str(projects[0])
    else:
        print(f"error: {args.build} holds neither compile_commands.json nor RojoRHI.vcxproj", file=sys.stderr)
        return 1
    if not results:
        print(f"error: {source} holds no compile of RojoRHI's sources", file=sys.stderr)
        return 1
    expected = args.expect == "on"
    wrong = sum(1 for result in results if result != expected)
    if wrong:
        state = "without" if expected else "with"
        print(f"error: {wrong} of {len(results)} RojoRHI compiles in {source} are {state} link-time optimization",
              file=sys.stderr)
        return 1
    print(f"link-time optimization {args.expect} in all {len(results)} RojoRHI compiles of {source}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
