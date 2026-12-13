#!/usr/bin/env python3
"""Restore `const` on the four reserved read-only buffers of the MSL that slangc writes, in place.

The module declares gRootBytes, gViewIds, gSamplerIds and gDrawRecordBytes as ByteAddressBuffer, which cannot be
written. The pinned Slang lowers a ByteAddressBuffer to `uint32_t device* <name>_<n>` without `const`, as an
entry-point parameter at `[[buffer(N)]]` and as a field of its KernelContext struct. The Metal compiler judges
the parameter type, not the writes, so every non-void vertex function then warns "writable resources in
non-void vertex function" (MSL specification 5.11). No shader writes these four buffers, so this tool rewrites
`uint32_t device* <name>_` to `uint32_t const device* <name>_`; bindings, layouts and the shader ABI are unchanged.

Verified on the pinned Slang 2026.14.1 only. A Slang pin bump must re-prove it: rebuild every shader and check
that the Metal compiles print no such warning.

The module owns every binding and a consumer declares none, so after the rewrite this tool fails, naming the file
and line, when an entry-point parameter at `[[buffer(N)]]` is still a writable `device` pointer or reference, or
when a reserved name appears at `[[buffer(N)]]` in any other form. That can only be a fifth reserved buffer, a
lowering that changed with a Slang bump, or a consumer binding. A file with no `[[buffer(` parameter passes, and
a file already rewritten passes unchanged.

Usage: metal_readonly_buffers.py <file.metal>
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

RESERVED = ("gRootBytes", "gViewIds", "gSamplerIds", "gDrawRecordBytes")
_NAMES = "|".join(RESERVED)

WRITABLE = re.compile(r"\buint32_t device\* (" + _NAMES + r")_")
RESERVED_NAME = re.compile(r"\b(?:" + _NAMES + r")_\d+\b")
READ_ONLY_FORM = re.compile(r"\s*uint32_t const device\* (?:" + _NAMES + r")_\d+\s*")
BUFFER_ATTRIBUTE = re.compile(r"\[\[\s*buffer\s*\(")
DEVICE = re.compile(r"\bdevice\b")
CONST_DEVICE = re.compile(r"\bconst\s+device\b|\bdevice\s+const\b|\bconstant\b")


class ReadOnlyBuffersError(Exception):
    """An entry-point buffer parameter the build did not expect."""


def parameter_before(text: str, end: int) -> tuple[int, str]:
    """The start offset and text of the parameter whose attribute begins at `end`: back to the previous `,` or `(`."""
    start = max(text.rfind(",", 0, end), text.rfind("(", 0, end)) + 1
    return start, text[start:end]


def check(text: str, label: str) -> None:
    """Raise unless every `[[buffer(N)]]` parameter of `text` is read-only or a reserved buffer in its one form."""
    for match in BUFFER_ATTRIBUTE.finditer(text):
        start, parameter = parameter_before(text, match.start())
        line = text.count("\n", 0, start + len(parameter) - len(parameter.lstrip())) + 1
        shown = " ".join(parameter.split())
        if RESERVED_NAME.search(parameter):
            if not READ_ONLY_FORM.fullmatch(parameter):
                raise ReadOnlyBuffersError(
                    f"{label}:{line}: reserved buffer in an unexpected form, `{shown}`; expected "
                    "`uint32_t const device* <name>_<n>`")
        elif DEVICE.search(parameter) and not CONST_DEVICE.search(parameter):
            raise ReadOnlyBuffersError(
                f"{label}:{line}: writable buffer parameter `{shown}` is not one of the four reserved buffers; "
                "the module owns every binding, so this is a fifth reserved buffer, a lowering that changed "
                "with a Slang bump, or a consumer binding")


def rewrite(text: str) -> str:
    return WRITABLE.sub(lambda match: f"uint32_t const device* {match.group(1)}_", text)


def process(path: Path) -> bool:
    """Rewrite `path` in place and return whether it changed; raise ReadOnlyBuffersError on an unexpected parameter."""
    # UTF-8 with newline translation off, on every host: the file keeps every byte but the four qualifiers.
    with path.open(encoding="utf-8", newline="") as source:
        original = source.read()
    rewritten = rewrite(original)
    check(rewritten, str(path))
    if rewritten != original:
        with path.open("w", encoding="utf-8", newline="") as target:
            target.write(rewritten)
    return rewritten != original


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("file", type=Path, help="the .metal file slangc wrote")
    args = parser.parse_args(argv)
    try:
        process(args.file)
    except (OSError, UnicodeDecodeError, ReadOnlyBuffersError) as error:
        print(f"metal_readonly_buffers: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
