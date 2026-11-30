#!/usr/bin/env python3
"""Package one shader's compile outputs into a RojoRHI shader library, for Metal 4, D3D12, Vulkan or Null.

The Metal 4 library (--format metal4, the default) is a text header followed by the raw metallib:

  rojorhi.metal4.shaderlibrary
  abi <N>
  entry <name> <stage> <x> <y> <z>        one line per entry point, in reflection order
  metallib <bytes>
  <bytes raw metallib bytes, then end of file>

Entry names and stages come from the Slang reflection of the MSL compile. Threadgroup sizes come from
the SPIR-V module of the same shader, whose `LocalSize` execution mode the compiler has resolved; a
compute entry must agree with the size the reflection reports. The ABI number comes from the shader
ABI module. The MSL of that compile (--msl) gives the Metal draw-identifier fact: a vertex, task or
mesh entry may read the draw identifier when its entry function takes a `[[buffer(3)]]` parameter, the
record `rojoRHI::drawId` reads on Metal.

The D3D12 library (--format d3d12) has the same header with a seventh field on each entry line, the
byte count of that entry's DXIL, and a closing `dxil` line:

  rojorhi.d3d12.shaderlibrary
  abi <N>
  entry <name> <stage> <x> <y> <z> <bytes>     one line per entry point, in reflection order
  drawid [<name> ...]                          the entries that may read the draw identifier, in entry order
  dxil <total>
  <total raw bytes: each entry's DXIL container in entry order, then end of file>

<total> is the sum of the entries' byte counts. Each DXIL container is the signed output of the
compiler (--dxil NAME=PATH, one for each entry): it starts with `DXBC`, its size field at byte 24
equals the file's length and its digest at bytes 4 to 19 is not all zero. Its `PSV0` part gives the
D3D12 draw-identifier fact, the `drawid` line: a vertex, task or mesh entry is named when the part's
resource bindings, which DXC writes after removing dead code, hold a constant buffer at register 1 of
space 0, the record `rojoRHI::drawId` reads on D3D12.

Where an output cannot tell a vertex, task or mesh entry's fact, the entry is taken to read the draw
identifier and the tool warns, naming the file, the entry and why, but does not fail: a shader that
builds at 1.0 builds at 1.1 (ADR 0045), and naming an entry costs only the saving. That is a DXIL
container whose parts do not follow its offset table back to back to its end, as DXC lays them out, or
without a `PSV0` part, or with one that cannot be parsed or whose runtime info is shorter than
`PSVRuntimeInfo0`; or an MSL without that entry's function, or whose parameter list does not close.

The Vulkan library (--format vulkan) has the D3D12 header, a `drawid` line and each entry's SPIR-V
module, compiled alone (--spirv-entry NAME=PATH, one for each entry):

  rojorhi.vulkan.shaderlibrary
  abi <N>
  entry <name> <stage> <x> <y> <z> <bytes>     one line per entry point, in reflection order
  drawid [<name> ...]                          the entries that read the draw index, in entry order
  spirv <total>
  <total raw bytes: each entry's SPIR-V module in entry order, then end of file>

Each module holds exactly one OpEntryPoint, with its entry's name, its stage's execution model and,
for a sized stage, its size. An entry is on the `drawid` line when its module's static call tree
uses a variable decorated `BuiltIn DrawIndex`: chapter 05's library section and ADR 0051. A fragment
or compute entry that uses one fails, since `rojoRHI::drawId` may not be called there. The file's
module (--spirv) gives the entries' sizes, as for the other libraries, and may hold no entry the
reflection lacks.

The Null library (--format null) is text only:

  rojorhi.null.shaderlibrary
  abi <N>
  entry <name> <stage>                         one line per entry point, in reflection order
  drawid [<name> ...]                          the entries that read the draw index, in entry order

It has no sizes and no payload; the parser of Backends/Null/Source/NullShaderLibrary.cpp reads it. Its
`drawid` line is the Vulkan library's, from the same inputs (--spirv and --spirv-entry, checked alike),
since the Null backend compiles no code of its own and SPIR-V compiles on every host.
With the MSL of the reflection's compile (--msl), whose packaging runs on every host, it also warns of
each member of a mesh entry's vertex output that a fragment stage cannot read on Metal 4 under the
pinned Slang (chapter 05 part 3, ADR 0052), one warning per member, naming the file, the entry, the
member or semantic and the fix: a member of struct type; any other member with no `[[user(...)]]` and
none of MSL's mesh built-ins, as Slang writes a struct that a fragment entry in the same compile also
takes as its input; and a user semantic that ends in a digit. It does not fail: such a shader builds
at 1.0, and a minor release keeps it building (ADR 0045).
"""

from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
import tempfile
from pathlib import Path
from typing import NamedTuple


MAGIC_LINE = "rojorhi.metal4.shaderlibrary"
METALLIB_MAGIC = b"MTLB"
D3D12_MAGIC_LINE = "rojorhi.d3d12.shaderlibrary"
NULL_MAGIC_LINE = "rojorhi.null.shaderlibrary"
VULKAN_MAGIC_LINE = "rojorhi.vulkan.shaderlibrary"
DXIL_MAGIC = b"DXBC"
DXIL_DIGEST = slice(4, 20)
DXIL_SIZE_FIELD = 24
DXIL_PART_COUNT_FIELD = 28
DXIL_PART_OFFSETS = 32
PSV_PART = b"PSV0"
PSV_RUNTIME_INFO_MIN = 24  # PSVRuntimeInfo0: the stage union and the two wave lane counts; later versions append fields
PSV_BIND_INFO_MIN = 16  # PSVResourceBindInfo0: type, space, lower bound, upper bound; later versions append fields
PSV_RESOURCE_CBV = 2  # PSVResourceType::CBV
DRAW_RECORD_SPACE = 0  # gDrawRecord, the cbuffer at b1 (Shaders/RojoRHI/RojoRHI.slang)
DRAW_RECORD_REGISTER = 1
MSL_DRAW_RECORD = re.compile(r"\[\[\s*buffer\s*\(\s*3\s*\)\s*\]\]")  # gDrawRecordBytes, the record's Metal binding
MSL_STAGE_ATTRIBUTE = {"vertex": "vertex", "task": "object", "mesh": "mesh"}
NAME_PATTERN = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
ABI_PATTERN = re.compile(r"\bpublic\s+static\s+const\s+uint\s+ROJORHI_SHADER_ABI_VERSION\s*=\s*([0-9]+)\s*;")
COMMENT_PATTERN = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)

SPIRV_MAGIC = 0x07230203
SPIRV_HEADER_WORDS = 5
OP_ENTRY_POINT = 15
OP_EXECUTION_MODE = 16
OP_FUNCTION = 54
OP_FUNCTION_END = 56
OP_FUNCTION_CALL = 57
OP_DECORATE = 71
OP_MEMBER_DECORATE = 72
DECORATION_BUILT_IN = 11
BUILT_IN_DRAW_INDEX = 4426
MODE_LOCAL_SIZE = 17
MODE_LOCAL_SIZE_ID = 38

STAGE_OF_REFLECTION = {
    "vertex": "vertex",
    "fragment": "fragment",
    "compute": "compute",
    "mesh": "mesh",
    "amplification": "task",
}
MODEL_OF_STAGE = {"vertex": 0, "fragment": 4, "compute": 5, "task": 5364, "mesh": 5365}
SIZED_STAGES = {"compute", "task", "mesh"}
DRAW_STAGES = {"vertex", "task", "mesh"}


class LibraryError(Exception):
    """An input that cannot be packaged into a shader library."""


class Reflected(NamedTuple):
    name: str
    stage: str
    thread_group_size: tuple[int, int, int] | None


class Entry(NamedTuple):
    name: str
    stage: str
    size: tuple[int, int, int]


def abi_version(module_text: str) -> int:
    matches = ABI_PATTERN.findall(COMMENT_PATTERN.sub("", module_text))
    if not matches:
        raise LibraryError("no 'public static const uint ROJORHI_SHADER_ABI_VERSION = <N>;' declaration")
    if len(matches) > 1:
        raise LibraryError("more than one ROJORHI_SHADER_ABI_VERSION declaration")
    version = int(matches[0])
    if version < 1:
        raise LibraryError("ROJORHI_SHADER_ABI_VERSION must be at least 1")
    return version


def reflected_entries(reflection: dict) -> list[Reflected]:
    if not isinstance(reflection, dict):
        raise LibraryError("the reflection is not a JSON object")
    items = reflection.get("entryPoints", [])
    if not isinstance(items, list):
        raise LibraryError("'entryPoints' is not a list")
    entries: list[Reflected] = []
    seen: set[str] = set()
    for item in items:
        if not isinstance(item, dict):
            raise LibraryError("an entry of 'entryPoints' is not an object")
        name = item.get("name", "")
        if not isinstance(name, str) or not NAME_PATTERN.fullmatch(name):
            raise LibraryError(f"entry name '{name}' is not [A-Za-z_][A-Za-z0-9_]*")
        if name in seen:
            raise LibraryError(f"entry '{name}' is repeated in the reflection")
        seen.add(name)
        reflected_stage = item.get("stage")
        stage = STAGE_OF_REFLECTION.get(reflected_stage) if isinstance(reflected_stage, str) else None
        if stage is None:
            raise LibraryError(f"entry '{name}' has unsupported stage '{item.get('stage')}'")
        size = item.get("threadGroupSize")
        if size is not None and not (
            isinstance(size, list) and len(size) == 3 and all(type(v) is int for v in size)
        ):
            raise LibraryError(f"entry '{name}' threadGroupSize is not a list of three integers")
        entries.append(Reflected(name, stage, tuple(size) if size is not None else None))
    if not entries:
        raise LibraryError("the reflection has no entry points")
    return entries


def read_words(spirv: bytes) -> list[int]:
    if len(spirv) % 4 != 0 or len(spirv) < SPIRV_HEADER_WORDS * 4:
        raise LibraryError(
            "SPIR-V module is truncated: not a whole number of words or shorter than its header"
        )
    words = list(struct.unpack(f"<{len(spirv) // 4}I", spirv))
    if words[0] != SPIRV_MAGIC:
        raise LibraryError(f"SPIR-V magic is 0x{words[0]:08x}, expected 0x{SPIRV_MAGIC:08x}")
    return words


def decode_name(words: list[int], at: int) -> str:
    data = struct.pack(f"<{len(words)}I", *words)
    end = data.find(b"\0")
    if end < 0:
        raise LibraryError(f"SPIR-V OpEntryPoint at word {at} has an unterminated name")
    try:
        return data[:end].decode("utf-8")
    except UnicodeDecodeError as error:
        raise LibraryError(f"SPIR-V OpEntryPoint at word {at} has a name that is not UTF-8") from error


def spirv_entries(spirv: bytes) -> dict[str, tuple[int, tuple[int, int, int] | None]]:
    words = read_words(spirv)
    models: dict[str, int] = {}
    ids: dict[int, str] = {}
    sizes: dict[int, tuple[int, int, int]] = {}
    for at, opcode, operands in instructions(words):
        if opcode == OP_ENTRY_POINT and len(operands) >= 3:
            name = decode_name(operands[2:], at)
            if name in models:
                raise LibraryError(f"SPIR-V module has more than one OpEntryPoint named '{name}'")
            models[name] = operands[0]
            ids[operands[1]] = name
        elif opcode == OP_EXECUTION_MODE and len(operands) >= 2:
            if operands[1] == MODE_LOCAL_SIZE_ID:
                raise LibraryError(
                    "a specialization-constant threadgroup size cannot be packaged (LocalSizeId)"
                )
            if operands[1] == MODE_LOCAL_SIZE and len(operands) >= 5:
                sizes[operands[0]] = (operands[2], operands[3], operands[4])
    by_name = {name: sizes.get(function) for function, name in ids.items()}
    return {name: (model, by_name.get(name)) for name, model in models.items()}


def instructions(words: list[int]):
    """Yield (offset, opcode, operands) for each instruction after the header."""
    at = SPIRV_HEADER_WORDS
    while at < len(words):
        count, opcode = words[at] >> 16, words[at] & 0xFFFF
        if count == 0:
            raise LibraryError(f"SPIR-V instruction at word {at} has a zero word count")
        if at + count > len(words):
            raise LibraryError(
                f"SPIR-V instruction at word {at} is truncated: {count} words, {len(words) - at} left"
            )
        yield at, opcode, words[at + 1 : at + count]
        at += count


# The operand positions, counted from the first word after the opcode, that may hold a pointer, by opcode: a
# variable is a pointer, so an instruction can use it only there, and a literal operand that happens to equal its
# ID (an OpSwitch case, an OpCompositeExtract index) is no use. OpFunctionCall (its arguments) and OpPhi (every
# other operand from the third) are handled apart.
POINTER_OPERANDS = {
    61: (2,),  # OpLoad
    62: (0,),  # OpStore
    63: (0, 1),  # OpCopyMemory
    64: (0, 1),  # OpCopyMemorySized
    65: (2,), 66: (2,), 67: (2,), 70: (2,),  # OpAccessChain, OpInBoundsAccessChain, OpPtrAccessChain, ...InBounds
    68: (2,),  # OpArrayLength
    69: (2,),  # OpGenericPtrMemSemantics
    83: (2,),  # OpCopyObject
    117: (2,),  # OpConvertPtrToU
    124: (2,),  # OpBitcast
    169: (3, 4),  # OpSelect
    401: (2, 3), 402: (2, 3), 403: (2, 3),  # OpPtrEqual, OpPtrNotEqual, OpPtrDiff
    227: (2,), 228: (0,), 229: (2,), 230: (2,), 231: (2,),  # OpAtomicLoad, Store, Exchange, CompareExchange(Weak)
    **{opcode: (2,) for opcode in range(232, 243)},  # OpAtomicIIncrement to OpAtomicXor
    4419: (3,), 4420: (3,), 4423: (3,), 4424: (3,),  # OpUntyped(InBounds)(Ptr)AccessChainKHR
}  # fmt: skip
OP_PHI = 245
OP_DECORATION_GROUP = 73
OP_GROUP_DECORATE = 74
OP_GROUP_MEMBER_DECORATE = 75


def pointer_operands(opcode: int, operands: list[int]) -> list[int]:
    if opcode == OP_FUNCTION_CALL:
        return operands[3:]
    if opcode == OP_PHI:
        return operands[2::2]
    return [operands[index] for index in POINTER_OPERANDS.get(opcode, ()) if index < len(operands)]


def draw_index_readers(spirv: bytes) -> set[str]:
    """The entry points whose static call tree uses a variable decorated BuiltIn DrawIndex."""
    words = read_words(spirv)
    draw: set[int] = set()
    groups: set[int] = set()
    entries: list[tuple[int, str]] = []
    calls: dict[int, set[int]] = {}
    uses: dict[int, set[int]] = {}
    function: int | None = None
    member = (
        "SPIR-V decorates a struct member BuiltIn DrawIndex at word {}: Vulkan reads DrawIndex only through a "
        "scalar 32-bit integer Input variable (VUID-DrawIndex-DrawIndex-04209)"
    )
    for at, opcode, operands in instructions(words):
        if opcode == OP_DECORATE and operands[1:3] == [DECORATION_BUILT_IN, BUILT_IN_DRAW_INDEX]:
            draw.add(operands[0])
        elif opcode == OP_MEMBER_DECORATE and operands[2:4] == [DECORATION_BUILT_IN, BUILT_IN_DRAW_INDEX]:
            raise LibraryError(member.format(at))
        elif opcode == OP_GROUP_DECORATE and operands and operands[0] in draw:
            groups.add(operands[0])
            draw.update(operands[1:])
        elif opcode == OP_GROUP_MEMBER_DECORATE and operands and operands[0] in draw:
            raise LibraryError(member.format(at))
        elif opcode == OP_ENTRY_POINT and len(operands) >= 3:
            entries.append((operands[1], decode_name(operands[2:], at)))
        elif opcode == OP_FUNCTION and len(operands) >= 2:
            function = operands[1]
            calls[function], uses[function] = set(), set()
        elif opcode == OP_FUNCTION_END:
            function = None
        elif function is not None:
            if opcode == OP_FUNCTION_CALL and len(operands) >= 3:
                calls[function].add(operands[2])
            uses[function].update(pointer_operands(opcode, operands))
    draw -= groups

    def reads(root: int) -> bool:
        seen, stack = set(), [root]
        while stack:
            current = stack.pop()
            if current in seen or current not in uses:
                continue
            seen.add(current)
            if uses[current] & draw:
                return True
            stack.extend(calls[current])
        return False

    return {name for function_id, name in entries if draw and reads(function_id)}


def library_entries(
    reflected: list[Reflected], spirv: dict[str, tuple[int, tuple[int, int, int] | None]]
) -> list[Entry]:
    entries: list[Entry] = []
    for item in reflected:
        if item.name not in spirv:
            raise LibraryError(f"entry '{item.name}' is not an OpEntryPoint of the SPIR-V module")
        model, size = spirv[item.name]
        if model != MODEL_OF_STAGE[item.stage]:
            raise LibraryError(
                f"entry '{item.name}' is {item.stage} in the reflection "
                f"but has SPIR-V execution model {model}"
            )
        if item.stage not in SIZED_STAGES:
            entries.append(Entry(item.name, item.stage, (0, 0, 0)))
            continue
        if size is None:
            raise LibraryError(f"{item.stage} entry '{item.name}' has no LocalSize execution mode")
        if min(size) < 1:
            raise LibraryError(
                f"entry '{item.name}' LocalSize {' '.join(map(str, size))} must be at least 1 each"
            )
        if item.stage == "compute" and item.thread_group_size != size:
            reflected_size = " ".join(map(str, item.thread_group_size or ()))
            raise LibraryError(
                f"compute entry '{item.name}' has LocalSize {' '.join(map(str, size))} "
                f"but the reflection says threadGroupSize {reflected_size}"
            )
        entries.append(Entry(item.name, item.stage, size))
    return entries


def package(abi: int, entries: list[Entry], metallib: bytes) -> bytes:
    if not metallib.startswith(METALLIB_MAGIC):
        raise LibraryError("the metallib payload is not a metallib: it does not start with MTLB")
    lines = [MAGIC_LINE, f"abi {abi}"]
    lines += [f"entry {e.name} {e.stage} {e.size[0]} {e.size[1]} {e.size[2]}" for e in entries]
    lines.append(f"metallib {len(metallib)}")
    return ("\n".join(lines) + "\n").encode("ascii") + metallib


def package_null(abi: int, entries: list[Reflected] | list[Entry], readers: list[str]) -> bytes:
    lines = [NULL_MAGIC_LINE, f"abi {abi}"]
    lines += [f"entry {e.name} {e.stage}" for e in entries]
    lines.append(" ".join(["drawid"] + readers))
    return ("\n".join(lines) + "\n").encode("ascii")


def check_entry_module(entry: Entry, spirv: bytes) -> None:
    """The module compiled alone for `entry` holds that one entry, as the header line describes it."""
    found = spirv_entries(spirv)
    if list(found) != [entry.name]:
        names = ", ".join(f"'{name}'" for name in found) or "none"
        raise LibraryError(f"the module of entry '{entry.name}' must hold that one OpEntryPoint, not {names}")
    model, size = found[entry.name]
    if model != MODEL_OF_STAGE[entry.stage]:
        raise LibraryError(f"the module of {entry.stage} entry '{entry.name}' has SPIR-V execution model {model}")
    if entry.stage in SIZED_STAGES and size != entry.size:
        shown = " ".join(map(str, size or ()))
        raise LibraryError(
            f"the module of entry '{entry.name}' has LocalSize {shown or 'none'}, "
            f"not the file's {' '.join(map(str, entry.size))}"
        )


def package_vulkan(
    abi: int,
    entries: list[Entry],
    spirv: bytes,
    modules: dict[str, bytes],
    traced: dict[str, set[str]] | None = None,
) -> bytes:
    """The Vulkan library; `traced` is spirv_draw_readers'."""
    readers = spirv_draw_readers(entries, spirv, modules, traced)
    lines = [VULKAN_MAGIC_LINE, f"abi {abi}"]
    lines += [
        f"entry {e.name} {e.stage} {e.size[0]} {e.size[1]} {e.size[2]} {len(modules[e.name])}" for e in entries
    ]
    lines.append(" ".join(["drawid"] + readers))
    lines.append(f"spirv {sum(len(modules[e.name]) for e in entries)}")
    return ("\n".join(lines) + "\n").encode("ascii") + b"".join(modules[e.name] for e in entries)


def spirv_draw_readers(
    entries: list[Entry],
    spirv: bytes,
    modules: dict[str, bytes],
    traced: dict[str, set[str]] | None = None,
) -> list[str]:
    """The `drawid` line's names, in entry order, from each entry's module compiled alone: an entry is named when its
    module's static call tree uses DrawIndex, and a fragment or compute entry that does fails. The file's module may
    hold no entry the reflection lacks, and each entry has exactly one module, which holds that entry alone.
    `traced` holds, by entry name, the readers of each module its caller has already checked and traced, so that no
    module is walked twice. It is only read: an entry it leaves out is checked and traced here, every time."""
    traced = traced or {}
    listed = {e.name for e in entries}
    unlisted = sorted(name for name in spirv_entries(spirv) if name not in listed)
    if unlisted:
        raise LibraryError(f"SPIR-V entry '{unlisted[0]}' is not an entry of the reflection, so no header line names it")
    missing = [e.name for e in entries if e.name not in modules]
    if missing:
        raise LibraryError(f"no SPIR-V module for entry '{missing[0]}'")
    extra = sorted(name for name in modules if name not in listed)
    if extra:
        raise LibraryError(f"a SPIR-V module given for '{extra[0]}', which is not an entry of the shader")
    readers: list[str] = []
    for entry in entries:
        readers_of_module = traced.get(entry.name)
        if readers_of_module is None:
            check_entry_module(entry, modules[entry.name])
            readers_of_module = draw_index_readers(modules[entry.name])
        if entry.name in readers_of_module:
            if entry.stage not in DRAW_STAGES:
                raise LibraryError(
                    f"{entry.stage} entry '{entry.name}' reads DrawIndex: "
                    f"rojoRHI::drawId may not be called in a {entry.stage} stage"
                )
            readers.append(entry.name)
    return readers


def check_dxil(name: str, data: bytes) -> None:
    if not data.startswith(DXIL_MAGIC):
        raise LibraryError(f"the DXIL of entry '{name}' is not a DXIL container: it does not start with DXBC")
    if len(data) < DXIL_SIZE_FIELD + 4:
        raise LibraryError(f"the DXIL of entry '{name}' is truncated: {len(data)} bytes")
    declared = struct.unpack_from("<I", data, DXIL_SIZE_FIELD)[0]
    if declared != len(data):
        raise LibraryError(
            f"the DXIL of entry '{name}' declares {declared} bytes in its container but the file has {len(data)}"
        )
    if not any(data[DXIL_DIGEST]):
        raise LibraryError(f"the DXIL of entry '{name}' is unsigned: its container digest is all zero")


class UnknownFact(LibraryError):
    """An output that cannot tell whether an entry reads the draw identifier."""

    def __init__(self, entry: str, reason: str) -> None:
        super().__init__(reason)
        self.entry = entry


def taken_to_read(source: Path | str, unknown: UnknownFact) -> bool:
    """Warns that `unknown.entry` is taken to read the draw identifier, and says it does."""
    print(f"shader_library: warning: {source}: {unknown}, so whether entry '{unknown.entry}' reads the draw "
          "identifier cannot be told and it is taken to read it", file=sys.stderr)  # fmt: skip
    return True


def dxil_parts(name: str, data: bytes) -> dict[bytes, bytes]:
    """The parts of a DXIL container that check_dxil accepted, by four-character code. As DXC's own container
    check requires, the first part starts right after the offset table, each next one where the last ended, and the
    last ends at the end of the container."""
    unreadable = f"the DXIL of entry '{name}' has a part table that cannot be parsed"
    if len(data) < DXIL_PART_OFFSETS:
        raise UnknownFact(name, f"{unreadable}: it is {len(data)} bytes")
    count = struct.unpack_from("<I", data, DXIL_PART_COUNT_FIELD)[0]
    if DXIL_PART_OFFSETS + 4 * count > len(data):
        raise UnknownFact(name, f"{unreadable}: the offsets of its {count} parts run past the end")
    parts: dict[bytes, bytes] = {}
    expected = DXIL_PART_OFFSETS + 4 * count
    for index in range(count):
        offset = struct.unpack_from("<I", data, DXIL_PART_OFFSETS + 4 * index)[0]
        if offset != expected:
            raise UnknownFact(name, f"{unreadable}: part {index} starts at byte {offset}, not {expected}")
        if offset + 8 > len(data):
            raise UnknownFact(name, f"{unreadable}: part {index} starts past the end")
        code, size = data[offset : offset + 4], struct.unpack_from("<I", data, offset + 4)[0]
        if offset + 8 + size > len(data):
            raise UnknownFact(name, f"{unreadable}: part {index} runs past the end")
        if code in parts:
            raise UnknownFact(name, f"{unreadable}: it holds two {code.decode('ascii', 'replace')} parts")
        parts[code] = data[offset + 8 : offset + 8 + size]
        expected = offset + 8 + size
    if expected != len(data):
        raise UnknownFact(name, f"{unreadable}: its parts end at byte {expected}, not at the end, {len(data)}")
    return parts


def dxil_reads_draw_record(name: str, data: bytes) -> bool:
    """Whether the entry's PSV0 resource bindings hold a constant buffer at register 1 of space 0, the draw record."""
    psv = dxil_parts(name, data).get(PSV_PART)
    if psv is None:
        raise UnknownFact(name, f"the DXIL of entry '{name}' has no PSV0 part")
    unreadable = f"the PSV0 part of entry '{name}' cannot be parsed"
    if len(psv) < 4:
        raise UnknownFact(name, f"{unreadable}: it is {len(psv)} bytes")
    info = struct.unpack_from("<I", psv, 0)[0]
    if info < PSV_RUNTIME_INFO_MIN:
        raise UnknownFact(
            name, f"{unreadable}: its runtime info of {info} bytes is shorter than {PSV_RUNTIME_INFO_MIN}"
        )
    at = 4 + info
    if at + 4 > len(psv):
        raise UnknownFact(name, f"{unreadable}: its runtime info runs past the part")
    count = struct.unpack_from("<I", psv, at)[0]
    if count == 0:
        return False
    if at + 8 > len(psv):
        raise UnknownFact(name, f"{unreadable}: its {count} resource bindings have no size")
    stride = struct.unpack_from("<I", psv, at + 4)[0]
    at += 8
    if stride < PSV_BIND_INFO_MIN:
        raise UnknownFact(
            name, f"{unreadable}: a resource binding of {stride} bytes is shorter than {PSV_BIND_INFO_MIN}"
        )
    if at + count * stride > len(psv):
        raise UnknownFact(name, f"{unreadable}: its {count} resource bindings of {stride} bytes run past the part")
    for index in range(count):
        kind, space, lower, upper = struct.unpack_from("<4I", psv, at + index * stride)
        if kind == PSV_RESOURCE_CBV and space == DRAW_RECORD_SPACE and lower <= DRAW_RECORD_REGISTER <= upper:
            return True
    return False


def msl_parameters(msl: str, entry: Entry | Reflected) -> tuple[int, int]:
    """Where the parameter list of a vertex, task or mesh entry's MSL entry function starts and ends in `msl`, which
    has had its comments removed."""
    attribute = MSL_STAGE_ATTRIBUTE[entry.stage]
    found = re.search(rf"\[\[\s*{attribute}\s*\]\][^;{{}}]*?\b{re.escape(entry.name)}\s*\(", msl)
    if found is None:
        raise UnknownFact(entry.name, f"the MSL has no [[{attribute}]] function '{entry.name}'")
    depth, at = 1, found.end()
    while depth and at < len(msl):
        depth += {"(": 1, ")": -1}.get(msl[at], 0)
        at += 1
    if depth:
        raise UnknownFact(entry.name, f"the MSL function '{entry.name}' has an unclosed parameter list")
    return found.end(), at - 1


def msl_reads_draw_record(msl: str, entry: Entry) -> bool:
    """Whether a vertex, task or mesh entry's MSL entry function takes the draw record's [[buffer(3)]] parameter; `msl`
    has had its comments removed."""
    start, end = msl_parameters(msl, entry)
    return MSL_DRAW_RECORD.search(msl, start, end) is not None


def msl_struct_members(msl: str, name: str) -> list[str] | None:
    """The member declarations of struct `name` in `msl`, without their semicolons; None when it declares none."""
    found = re.search(rf"\bstruct\s+{re.escape(name)}\s*\{{(.*?)\}}\s*;", msl, re.S)
    if found is None:
        return None
    return [member.strip() for member in found.group(1).split(";") if member.strip()]


MSL_MESH_BUILT_INS = {"position", "point_size", "clip_distance"}  # MSL Table 2.11, mesh vertex attributes
# A comment or a string literal, which the mesh output check reads as neither: a literal may hold `/*` or a struct.
MSL_COMMENT_OR_STRING = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\\n])*\"", re.S)
# An MSL identifier: Slang keeps a non-ASCII letter of a source name, so the class is Unicode's.
MSL_IDENTIFIER = r"[^\W\d]\w*"
MSL_ATTRIBUTE = re.compile(rf"\[\[\s*({MSL_IDENTIFIER})\s*(?:\(\s*({MSL_IDENTIFIER})?\s*\))?\s*\]\]")


def mesh_output_warnings(msl: str, entries: list[Reflected]) -> list[str]:
    """What each mesh entry's vertex output in `msl` declares that a fragment stage cannot match on Metal 4 under the
    pinned Slang (ADR 0052, chapter 05 part 3), one warning per member, the most specific first:
    - a member whose type is or holds a struct, an array of one included, whose fields Slang writes with no user
      semantic, and which MSL's mesh vertex type does not take, since its other fields are scalars or vectors;
    - any other member that is no built-in of MSL Table 2.11 and carries no [[user(...)]], as Slang writes a struct a
      fragment entry also takes as its input whatever the spelling, and a field declared with no semantic;
    - a user semantic that ends in a digit, which Slang writes as written on the mesh side and otherwise on the
      fragment side (`TEXCOORD0` as `TEXCOORD`, `TEXCOORD1` as `TEXCOORD_1`).
    Each is a warning, never an error, since such a shader compiles (ADR 0045)."""
    msl = MSL_COMMENT_OR_STRING.sub(" ", msl)
    structs = set(re.findall(rf"\bstruct\s+({MSL_IDENTIFIER})\s*\{{", msl))
    warnings: list[str] = []
    for entry in entries:
        if entry.stage != "mesh":
            continue
        try:
            start, end = msl_parameters(msl, entry)
        except UnknownFact as unknown:
            warnings.append(f"{unknown}, so the outputs of mesh entry '{entry.name}' are not checked")
            continue
        output = re.search(rf"\bmetal::mesh\s*<\s*({MSL_IDENTIFIER})", msl[start:end])
        members = msl_struct_members(msl, output.group(1)) if output else None
        if members is None:
            warnings.append(f"the MSL declares no vertex output struct for mesh entry '{entry.name}', so its outputs "
                            "are not checked")  # fmt: skip
            continue
        for member in members:
            attributes = MSL_ATTRIBUTE.findall(member)
            declaration = MSL_ATTRIBUTE.sub(" ", member)
            declaration = re.sub(r"\[\s*\d*\s*\]", " ", declaration).split()
            field = re.sub(r"_\d+$", "", declaration[-1]) if declaration else member
            kind = re.findall(MSL_IDENTIFIER, " ".join(declaration[:-1]))
            users = [argument for name, argument in attributes if name == "user" and argument]
            if structs.intersection(kind):
                warnings.append(
                    f"mesh entry '{entry.name}' writes the vertex output member '{field}' of struct type, whose fields "
                    "lose their semantics on Metal 4, so a fragment stage cannot read them; declare its fields on the "
                    "output struct itself"
                )
            elif any(name in MSL_MESH_BUILT_INS for name, _ in attributes):
                continue
            elif not users:
                warnings.append(
                    f"mesh entry '{entry.name}' writes the vertex output member '{field}' with no user semantic, so a "
                    "fragment stage cannot read it on Metal 4; give it a semantic that ends in no digit, on a struct of "
                    "the mesh output's own with the fields declared on it, apart from the fragment's input, since "
                    "Slang writes a struct that a fragment entry also takes as its input with none"
                )
            elif users[0][-1].isdigit():
                warnings.append(
                    f"mesh entry '{entry.name}' writes a vertex output under the semantic '{users[0]}', which ends in a "
                    "digit, so Metal 4 refuses its pipeline with a fragment stage that reads it; give it a semantic "
                    "that ends in no digit"
                )
    return warnings


def msl_draw_readers(msl: str, entries: list[Entry], source: Path | str) -> list[str]:
    """The vertex, task and mesh entries the MSL names as reading the draw identifier; one whose function the MSL in
    `source` cannot tell about is named, with a warning."""
    msl = MSL_COMMENT_OR_STRING.sub(" ", msl)
    readers: list[str] = []
    for entry in entries:
        if entry.stage not in MSL_STAGE_ATTRIBUTE:
            continue
        try:
            reads = msl_reads_draw_record(msl, entry)
        except UnknownFact as unknown:
            reads = taken_to_read(source, unknown)
        if reads:
            readers.append(entry.name)
    return readers


def package_d3d12(abi: int, entries: list[Entry], dxil: dict[str, bytes], readers: list[str]) -> bytes:
    names = [e.name for e in entries]
    missing = [n for n in names if n not in dxil]
    if missing:
        raise LibraryError(f"no DXIL for entry '{missing[0]}'")
    extra = sorted(n for n in dxil if n not in names)
    if extra:
        raise LibraryError(f"DXIL given for '{extra[0]}', which is not an entry of the shader")
    for name in names:
        check_dxil(name, dxil[name])
    lines = [D3D12_MAGIC_LINE, f"abi {abi}"]
    lines += [
        f"entry {e.name} {e.stage} {e.size[0]} {e.size[1]} {e.size[2]} {len(dxil[e.name])}" for e in entries
    ]
    lines.append(" ".join(["drawid"] + readers))
    lines.append(f"dxil {sum(len(dxil[n]) for n in names)}")
    return ("\n".join(lines) + "\n").encode("ascii") + b"".join(dxil[n] for n in names)


def read_input(path: Path, binary: bool) -> bytes | str:
    try:
        return path.read_bytes() if binary else path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise LibraryError(f"cannot read: {error}") from error


def build(module: Path, reflection: Path, spirv: Path, msl: Path, metallib: Path) -> bytes:
    try:
        abi = abi_version(read_input(module, False))
    except LibraryError as error:
        raise LibraryError(f"{module}: {error}") from error
    try:
        reflected = reflected_entries(json.loads(read_input(reflection, False)))
    except ValueError as error:
        raise LibraryError(f"{reflection}: {error}") from error
    except LibraryError as error:
        raise LibraryError(f"{reflection}: {error}") from error
    try:
        found = spirv_entries(read_input(spirv, True))
        entries = library_entries(reflected, found)
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error
    try:
        msl_text = read_input(msl, False)
    except LibraryError as error:
        raise LibraryError(f"{msl}: {error}") from error
    msl_draw_readers(msl_text, entries, msl)
    try:
        return package(abi, entries, read_input(metallib, True))
    except LibraryError as error:
        raise LibraryError(f"{metallib}: {error}") from error


def build_d3d12(module: Path, reflection: Path, spirv: Path, dxil: dict[str, Path]) -> bytes:
    try:
        abi = abi_version(read_input(module, False))
    except LibraryError as error:
        raise LibraryError(f"{module}: {error}") from error
    try:
        reflected = reflected_entries(json.loads(read_input(reflection, False)))
    except (ValueError, LibraryError) as error:
        raise LibraryError(f"{reflection}: {error}") from error
    try:
        entries = library_entries(reflected, spirv_entries(read_input(spirv, True)))
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error
    stages = {e.name: e.stage for e in entries}
    contents: dict[str, bytes] = {}
    reading: set[str] = set()
    for name, path in dxil.items():
        try:
            contents[name] = read_input(path, True)
            check_dxil(name, contents[name])
        except LibraryError as error:
            raise LibraryError(f"{path}: {error}") from error
        if stages.get(name) in DRAW_STAGES:
            try:
                reads = dxil_reads_draw_record(name, contents[name])
            except UnknownFact as unknown:
                reads = taken_to_read(path, unknown)
            if reads:
                reading.add(name)
    try:
        return package_d3d12(abi, entries, contents, [e.name for e in entries if e.name in reading])
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error


def build_vulkan(module: Path, reflection: Path, spirv: Path, modules: dict[str, Path]) -> bytes:
    try:
        abi = abi_version(read_input(module, False))
    except LibraryError as error:
        raise LibraryError(f"{module}: {error}") from error
    try:
        reflected = reflected_entries(json.loads(read_input(reflection, False)))
    except (ValueError, LibraryError) as error:
        raise LibraryError(f"{reflection}: {error}") from error
    entries, data, contents, traced = spirv_inputs(reflected, spirv, modules)
    try:
        return package_vulkan(abi, entries, data, contents, traced)
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error


def spirv_inputs(
    reflected: list[Reflected], spirv: Path, modules: dict[str, Path]
) -> tuple[list[Entry], bytes, dict[str, bytes], dict[str, set[str]]]:
    """The entries the file's module sizes, its bytes, each entry's module and the readers of each one traced. Each
    module is checked and traced here, where an error can name its file, and only once."""
    try:
        data = read_input(spirv, True)
        entries = library_entries(reflected, spirv_entries(data))
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error
    contents: dict[str, bytes] = {}
    traced: dict[str, set[str]] = {}
    by_name = {e.name: e for e in entries}
    for name, path in modules.items():
        try:
            contents[name] = read_input(path, True)
            if name in by_name:
                check_entry_module(by_name[name], contents[name])
                traced[name] = draw_index_readers(contents[name])
        except LibraryError as error:
            raise LibraryError(f"{path}: {error}") from error
    return entries, data, contents, traced


def build_null(
    module: Path, reflection: Path, spirv: Path, modules: dict[str, Path], msl: Path | None = None
) -> bytes:
    """The Null library, whose `drawid` line is the Vulkan library's from the same `spirv` and `modules`. With `msl`,
    the MSL of the reflection's compile, it also warns of each mesh output that no fragment stage can read on Metal 4:
    the check runs here because this library is packaged on every host."""
    try:
        abi = abi_version(read_input(module, False))
    except LibraryError as error:
        raise LibraryError(f"{module}: {error}") from error
    try:
        reflected = reflected_entries(json.loads(read_input(reflection, False)))
    except (ValueError, LibraryError) as error:
        raise LibraryError(f"{reflection}: {error}") from error
    if msl is not None:
        # The check only warns, so an MSL it cannot read is a warning too: Slang copies a source's #line bytes into
        # the MSL as they are, and they need not be UTF-8.
        try:
            text = msl.read_bytes().decode("utf-8", errors="replace")
            warnings = mesh_output_warnings(text, reflected)
        except OSError as error:
            warnings = [f"cannot read the MSL ({error}), so no mesh output is checked"]
        for warning in warnings:
            print(f"shader_library: warning: {msl}: {warning}", file=sys.stderr)
    entries, data, contents, traced = spirv_inputs(reflected, spirv, modules)
    try:
        return package_null(abi, entries, spirv_draw_readers(entries, data, contents, traced))
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error


def entry_file_argument(text: str) -> tuple[str, Path]:
    name, separator, path = text.partition("=")
    if not separator or not NAME_PATTERN.fullmatch(name) or not path:
        raise argparse.ArgumentTypeError(f"'{text}' is not NAME=PATH")
    return name, Path(path)


def write_atomically(path: Path, data: bytes) -> None:
    descriptor, temporary = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
        os.replace(temporary, path)
    except BaseException:
        Path(temporary).unlink(missing_ok=True)
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--module", required=True, type=Path, help="Slang module holding the ABI version")
    parser.add_argument("--reflection", required=True, type=Path, help="-reflection-json of the MSL compile")
    parser.add_argument("--spirv", type=Path, help="SPIR-V compile of the same shader")
    parser.add_argument("--format", choices=("metal4", "d3d12", "vulkan", "null"), default="metal4", help="library to write")
    parser.add_argument("--msl", type=Path, help="MSL of the reflection's compile (metal4; null, for its mesh outputs)")
    parser.add_argument("--metallib", type=Path, help="metallib of the same shader (metal4)")
    parser.add_argument(
        "--dxil", action="append", default=[], type=entry_file_argument, metavar="NAME=PATH",
        help="signed DXIL of the entry NAME, once for each entry (d3d12)",
    )  # fmt: skip
    parser.add_argument(
        "--spirv-entry", action="append", default=[], type=entry_file_argument, metavar="NAME=PATH",
        help="SPIR-V module of the entry NAME compiled alone, once for each entry (vulkan, null)",
    )  # fmt: skip
    parser.add_argument("--out", required=True, type=Path, help="library to write")
    args = parser.parse_args(argv)
    if args.format not in ("vulkan", "null") and args.spirv_entry:
        parser.error(f"--format {args.format} takes no --spirv-entry")
    if args.spirv is None:
        parser.error(f"--format {args.format} takes --spirv")
    if args.format == "null" and (args.metallib is not None or args.dxil or not args.spirv_entry):
        parser.error("--format null takes --spirv-entry NAME=PATH and no --metallib or --dxil")
    if args.format == "metal4" and (args.metallib is None or args.msl is None or args.dxil):
        parser.error("--format metal4 takes --msl and --metallib and no --dxil")
    if args.format not in ("metal4", "null") and args.msl is not None:
        parser.error(f"--format {args.format} takes no --msl")
    if args.format == "d3d12" and (args.metallib is not None or not args.dxil):
        parser.error("--format d3d12 takes --dxil NAME=PATH and no --metallib")
    if args.format == "vulkan" and (args.metallib is not None or args.dxil or not args.spirv_entry):
        parser.error("--format vulkan takes --spirv-entry NAME=PATH and no --metallib or --dxil")
    try:
        modules = dict(args.spirv_entry)
        if len(modules) != len(args.spirv_entry):
            raise LibraryError("--spirv-entry names an entry twice")
        if args.format == "null":
            data = build_null(args.module, args.reflection, args.spirv, modules, args.msl)
        elif args.format == "vulkan":
            data = build_vulkan(args.module, args.reflection, args.spirv, modules)
        elif args.format == "d3d12":
            dxil = dict(args.dxil)
            if len(dxil) != len(args.dxil):
                raise LibraryError("--dxil names an entry twice")
            data = build_d3d12(args.module, args.reflection, args.spirv, dxil)
        else:
            data = build(args.module, args.reflection, args.spirv, args.msl, args.metallib)
        write_atomically(args.out, data)
    except (LibraryError, OSError) as error:
        print(f"shader_library: {error}", file=sys.stderr)
        try:
            args.out.unlink(missing_ok=True)
        except OSError as unlink_error:
            print(f"shader_library: cannot remove {args.out}: {unlink_error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
