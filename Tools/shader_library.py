#!/usr/bin/env python3
"""Package one shader's compile outputs into a RojoRHI shader library, for Metal 4, D3D12, Vulkan or Null.

The Metal 4 library (--format metal4, the default) is a text header followed by the raw metallib:

  rojorhi.metal4.shaderlibrary
  abi <N>
  entry <name> <stage> <x> <y> <z>        one line per entry point, in reflection order
  noposition <name>                        one line per vertex entry that returns nothing, in entry order
  colorreads <name> <mask>                 one line per reading fragment entry, in entry order
  metallib <bytes>
  <bytes raw metallib bytes, then end of file>

Entry names and stages come from the Slang reflection of the MSL compile. Threadgroup sizes come from
the SPIR-V module of the same shader, whose `LocalSize` execution mode the compiler has resolved; a
compute entry must agree with the size the reflection reports. The ABI number comes from the shader
ABI module. The MSL of that compile (--msl) gives the Metal draw-identifier fact: a vertex, task or
mesh entry may read the draw identifier when its entry function takes a `[[buffer(3)]]` parameter, the
record `rojoRHI::drawId` reads on Metal. It also gives the Metal `noposition` lines: a vertex entry
is named when its Metal function returns `void`, so it outputs no position (comments, strings and
preprocessor directives do not count). A missing vertex entry fails the build.

The D3D12 library (--format d3d12) has the same header with a seventh field on each entry line, the
byte count of that entry's DXIL, and a closing `dxil` line:

  rojorhi.d3d12.shaderlibrary
  abi <N>
  entry <name> <stage> <x> <y> <z> <bytes>     one line per entry point, in reflection order
  drawid [<name> ...]                          the entries that may read the draw identifier, in entry order
  float16 <name> ...                           only where one does: the entries that need float16, in entry order
  colorreads <name> <mask>                     one line per reading fragment entry, in entry order
  dxil <total>
  <total raw bytes: each entry's DXIL container in entry order, then end of file>

<total> is the sum of the entries' byte counts. Each DXIL container is the signed output of the
compiler (--dxil NAME=PATH, one for each entry): it starts with `DXBC`, its size field at byte 24
equals the file's length and its digest at bytes 4 to 19 is not all zero. Its `PSV0` part gives the
D3D12 draw-identifier fact, the `drawid` line: a vertex, task or mesh entry is named when the part's
resource bindings, which DXC writes after removing dead code, hold a constant buffer at register 1 of
space 0, the record `rojoRHI::drawId` reads on D3D12. For a compute, task or mesh entry, its runtime
info (`PSVRuntimeInfo2` or later, at least 48 bytes) also gives the entry line's threadgroup size,
`NumThreadsX`, `NumThreadsY` and `NumThreadsZ` at offsets 36, 40 and 44 of the info; vertex and
fragment entries stay 0 0 0. Where the `PSV0` part cannot tell the size (no `PSV0` part, a part table
or runtime info that cannot be parsed, an info shorter than 48 bytes, or a zero in the size), the
tool warns, naming the file, the entry and why, and keeps the SPIR-V module's size without failing.

Where an output cannot tell a vertex, task or mesh entry's fact, the entry is taken to read the draw
identifier and the tool warns, naming the file, the entry and why, but does not fail: a shader that
builds at 1.0 builds at 1.1, and naming an entry costs only the saving. That is a DXIL
container whose parts do not follow its offset table back to back to its end, as DXC lays them out, or
without a `PSV0` part, or with one that cannot be parsed or whose runtime info is shorter than
`PSVRuntimeInfo0`; or, for a `.metal4lib`, an MSL without a task or mesh entry's function, or whose
parameter list for a vertex, task or mesh entry does not close (a missing vertex entry fails earlier,
during `noposition` detection).

The Vulkan library (--format vulkan) has the D3D12 header, a `drawid` line and each entry's SPIR-V
module, compiled alone (--spirv-entry NAME=PATH, one for each entry):

  rojorhi.vulkan.shaderlibrary
  abi <N>
  entry <name> <stage> <x> <y> <z> <bytes>     one line per entry point, in reflection order
  drawid [<name> ...]                          the entries that read the draw index, in entry order
  vertexwrites <name> ...                      only where one does: the vertex entries that write, in entry order
  float16 <name> ...                           only where one does: the entries that need float16, in entry order
  waves <name>:<classes> ...                   only where one does: compute entries needing wave classes, in entry order
  colorreads <name> <mask>                     one line per reading fragment entry, in entry order
  spirv <total>
  <total raw bytes: each entry's SPIR-V module in entry order, then end of file>

Each module holds exactly one OpEntryPoint, with its entry's name, its stage's execution model and,
for a sized stage, its size. An entry is on the `drawid` line when its module's static call tree
uses a variable decorated `BuiltIn DrawIndex`: chapter 05's library section. A fragment
or compute entry that uses one fails, since `rojoRHI::drawId` may not be called there. The file's
module (--spirv) gives the entries' sizes, as for Metal 4 and Null (D3D12 reads DXIL's `PSV0`, or
this module when `PSV0` cannot tell it), and may hold no entry the reflection lacks.

A vertex entry is on the `vertexwrites` line when its module's static call tree writes, or performs
an atomic on, memory that outlives the invocation, or uses a storage image in any way. That is
RojoRHI's rule for a device without vertexPipelineStoresAndAtomics, stricter than Vulkan's over
storage images: Vulkan asks for `NonWritable` on the storage variables of a vertex stage instead
(VUID-RuntimeSpirv-NonWritable-06341). A write through a pointer of no known storage class counts as
one. The trace does not see a write that no store, memory copy, atomic or image write makes, as an
extended instruction's pointer result does not. With no vertex entry to name, the line is left out.

--format vulkan-sets writes the same container from the modules of the sets lowering, for a backend built
with the sets binding, under the magic line rojorhi.vulkan.sets.shaderlibrary. Its `vertexwrites` line is
always written, without a name where no vertex entry writes, and that backend requires it. A `pointsize
[<name> ...]` line follows it, always written and required too: the vertex entries that store a point
size, in entry order. No other Vulkan library carries that line.

A vertex entry is on the `pointsize` line when its module's static call tree stores to the BuiltIn
PointSize output, a variable or a struct member so decorated: by a store or a memory copy to it, to an
access chain into it or to a whole struct that holds it. A declaration alone does not count, and a
stored value is not looked at (Slang stores an output struct's unassigned member, undefined). A pointer
to the output that an instruction the trace does not follow takes, as a function argument or an extended
instruction's operand, may or may not be stored through: the entry is then named, with a warning. That
answer lets a valid program run, where leaving the name out would stop it in RojoRHI's check, and a
build error would break a shader that builds today; the validation layer still reports a missing write.

An entry is on the `float16` line of a Vulkan library of either binding, or of a Null library, when its module
declares the Float16 capability, whatever made the compiler declare it. In a D3D12 library it is on the line when
its DXIL container's `SFI0` part, the feature flags DXC writes, has native low precision: a 16-bit float or integer
operation sets the flag. f16tof32 and f32tof16, which declare Float16 in SPIR-V, do not, and neither does
unpackHalf2x16ToFloat, which declares no Float16. Where the part cannot be read, the entry is left off the line and
the tool warns, naming the file, the entry and why, since a wrong name would stop a program that runs. The line is
written after the others and only where it names an entry, so any other library keeps the bytes it had before the
line. No Metal 4 library carries it.

A Vulkan library of either binding fails on an entry whose module declares StorageInputOutput16, as a 16-bit
stage input or output of any type does: it needs a Vulkan feature that no floor enables. The other formats
package such an entry. A build that does not ask for a Vulkan library passes --skip-refused SOURCE to
--format vulkan: where that refusal alone would fail the run, no library is written, a warning names SOURCE and
the run succeeds.

A compute entry is on the `waves` line of a Vulkan library of either binding, or of a Null library, when its module
declares GroupNonUniformBallot (for `ballot`) or GroupNonUniformArithmetic (for `arithmetic`), as `<name>:<classes>`
where `<classes>` is `ballot`, `arithmetic` or `ballot,arithmetic` in that order. Entries with only basic, vote,
shuffle or quad operations, and entries of other stages, are not named. The line is written last, after `float16`,
and only where it names an entry, so any other such library keeps the bytes it had before the line. Neither a D3D12 nor
a Metal 4 library carries it.

A Vulkan library of either binding fails on a compute entry that uses any wave operation, a basic one included, and
whose module is SPIR-V 1.6 or higher: from 1.6 on, Vulkan lets the wave size vary, so the device's wave size limits
would be wrong. The entry uses one where its module declares a capability of WAVE_CAPABILITIES; Slang names
GroupNonUniformBallot, for one, without GroupNonUniform. This refusal is not passed over by --skip-refused. Any other module may
be of any version, and a Null library is not refused.

The Null library (--format null) is text only:

  rojorhi.null.shaderlibrary
  abi <N>
  entry <name> <stage>                         one line per entry point, in reflection order
  entry <name> compute <x> <y> <z>             a compute entry's line, with its threadgroup size
  drawid [<name> ...]                          the entries that read the draw index, in entry order
  vertexwrites <name> ...                      as in the Vulkan library
  pointsize <name> ...                         only where one does: the vertex entries that store a point size
  float16 <name> ...                           as in the Vulkan library
  waves <name>:<classes> ...                   as in the Vulkan library
  colorreads <name> <mask>                     one line per reading fragment entry, in entry order

It has no payload, and no size for a task or mesh entry; the parser of
Source/Backends/Null/NullShaderLibrary.cpp reads it. A compute entry's size comes from the file's
SPIR-V module (--spirv), so it may differ from a `.d3d12lib`'s. Its `drawid` line is the Vulkan
library's, from the same inputs (--spirv and --spirv-entry, checked alike),
since the Null backend compiles no code of its own and SPIR-V compiles on every host.
With the MSL of the reflection's compile (--msl), whose packaging runs on every host, it also warns of
each member of a mesh entry's vertex output that a fragment stage cannot read on Metal 4 under the
pinned Slang (chapter 05 part 3), one warning per member, naming the file, the entry, the
member or semantic and the fix: a member of struct type; any other member with no `[[user(...)]]` and
none of MSL's mesh built-ins, as Slang writes a struct that a fragment entry in the same compile also
takes as its input; and a user semantic that ends in a digit. It does not fail: such a shader builds
at 1.0, and a minor release keeps it building.

Every format accepts the MSL of the reflection's compile (--msl), and a shader with a fragment entry requires
it. For each fragment entry, the tool reads the `[[color(i)]]` inputs from the entry's MSL parameter list (and
from any struct parameter's members, never from the return struct) after removing comments and string literals.
Entries with at least one input get a `colorreads <name> <mask>` line, in entry order, after every other header
line and before the payload line (at the end of a Null library), where `<mask>` is the decimal bitmask of the
indices (1 to 15). An entry that reads none gets no line, so any other library keeps the bytes it had before.
Unlike the draw-identifier fact, a missing fragment function, an unclosed parameter list, a color index that is
not a plain decimal number from 0 to 3, or a parameter struct that is not declared in the MSL fails the build
with a LibraryError naming the entry. For Vulkan and vulkan-sets, every `InputAttachmentIndex` that an entry's
own SPIR-V module decorates must be present in that entry's mask (the mask may hold more), or the build fails
naming the entry and the index.

When packaging a Vulkan library (--format vulkan or --format vulkan-sets) or a Metal 4 library
(--format metal4), the tool also reads each fragment entry's `SV_TARGET` outputs from the Slang
reflection (--reflection) and warns on stderr, one line per mismatched target, without failing or
changing any library's bytes (chapter 05): on Vulkan, each non-dual-source target whose declared
`SV_Target<n>` number differs from its SPIR-V location (the sum of `binding.index` over the leaf and
every enclosing struct); on Metal 4, a plain return value declared above `SV_Target0` whose return
struct in the MSL (--msl) carries `[[color(0)]]` and no `[[color(<n>)]]`. A file whose target numbers
differ by a `ROJORHI_TARGET_*` macro is judged by its Metal source. D3D12 and Null do not warn, and a
reflection whose shape is not as expected, or an MSL entry that is not found, gives no warning and no
failure.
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
VULKAN_SETS_MAGIC_LINE = "rojorhi.vulkan.sets.shaderlibrary"
DXIL_MAGIC = b"DXBC"
DXIL_DIGEST = slice(4, 20)
DXIL_SIZE_FIELD = 24
DXIL_PART_COUNT_FIELD = 28
DXIL_PART_OFFSETS = 32
PSV_PART = b"PSV0"
SFI0_PART = b"SFI0"  # the shader feature flags, a little-endian uint64
SFI0_WAVE_OPS = 0x4000  # D3D_SHADER_REQUIRES_WAVE_OPS
SFI0_NATIVE_LOW_PRECISION = 0x40000
PSV_RUNTIME_INFO_MIN = 24  # PSVRuntimeInfo0: the stage union and the two wave lane counts; later versions append fields
PSV_RUNTIME_INFO_2_MIN = 48  # PSVRuntimeInfo2: appends NumThreadsX, NumThreadsY and NumThreadsZ at offsets 36, 40 and 44
PSV_NUM_THREADS_OFFSET = 36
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
OP_TYPE_IMAGE = 25
OP_TYPE_POINTER = 32
OP_EXT_INST = 12
OP_CONSTANT = 43
OP_CONSTANT_NULL = 46
OP_LOAD = 61
OP_STORE = 62
OP_COPY_MEMORY = 63
OP_COPY_MEMORY_SIZED = 64
OP_ACCESS_CHAIN = 65
OP_IN_BOUNDS_ACCESS_CHAIN = 66
OP_ARRAY_LENGTH = 68
OP_COPY_OBJECT = 83
OP_FUNCTION = 54
OP_FUNCTION_END = 56
OP_FUNCTION_CALL = 57
OP_VARIABLE = 59
OP_IMAGE_TEXEL_POINTER = 60
OP_IMAGE_WRITE = 99
OP_TYPE_UNTYPED_POINTER = 4417
OP_UNTYPED_VARIABLE = 4418
OP_UNTYPED_IMAGE_TEXEL_POINTER = 5126
# A function that holds one of these writes: an image write, and the pointers to a texel, which exist only for atomics.
IMAGE_WRITERS = {OP_IMAGE_TEXEL_POINTER, OP_IMAGE_WRITE, OP_UNTYPED_IMAGE_TEXEL_POINTER}
STORAGE_IMAGE = 2  # OpTypeImage's Sampled operand for a storage image
# The storage classes an invocation keeps to itself: Input, Output, Workgroup, Private and Function. A write through a
# pointer of any other class reaches memory that outlives it.
INVOCATION_CLASSES = {1, 3, 4, 6, 7}
# The operand that is the written pointer, counted from the first word after the opcode: OpStore, OpCopyMemory(Sized),
# OpAtomicStore and OpAtomicFlagClear have no result, and every other atomic, OpAtomicLoad included, has a result type
# and a result ahead of its pointer.
WRITTEN_POINTER = {
    **{opcode: 0 for opcode in (62, 63, 64, 228, 319)},
    **{opcode: 2 for opcode in (227, *range(229, 243), 318, 5614, 5615, 6035)},
}  # fmt: skip
OP_DECORATE = 71
OP_CAPABILITY = 17
CAPABILITY_FLOAT16 = 9
CAPABILITY_GROUP_NON_UNIFORM_ARITHMETIC = 63
CAPABILITY_GROUP_NON_UNIFORM_BALLOT = 64
# Every capability a wave operation declares: GroupNonUniform and, in order, its Vote, Arithmetic, Ballot, Shuffle,
# ShuffleRelative, Clustered and Quad; then SubgroupBallotKHR, SubgroupVoteKHR, QuadControlKHR,
# GroupNonUniformPartitionedEXT and GroupNonUniformRotateKHR.
WAVE_CAPABILITIES = frozenset((*range(61, 69), 4423, 4431, 5087, 5297, 6026))
CAPABILITY_STORAGE_INPUT_OUTPUT_16 = 4436
SPIRV_VERSION_1_6 = 0x00010600
OP_MEMBER_DECORATE = 72
DECORATION_BUILT_IN = 11
DECORATION_BINDING = 33
DECORATION_DESCRIPTOR_SET = 34
DECORATION_INPUT_ATTACHMENT_INDEX = 43
BUILT_IN_DRAW_INDEX = 4426
BUILT_IN_POINT_SIZE = 1
OUTPUT_CLASS = 3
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


# The exit status of a run that only StageIoError failed, by which Tools/package_shaders.py tells it apart.
REFUSED_STATUS = 3


class StageIoError(LibraryError):
    """A Vulkan library refused for a 16-bit stage input or output, the one refusal --skip-refused passes over.
    `refusal` is the message without the file."""

    def __init__(self, refusal: str, source: Path | str | None = None) -> None:
        super().__init__(refusal if source is None else f"{source}: {refusal}")
        self.refusal = refusal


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
    reading = {function for function, used in uses.items() if used & draw}
    return reached(entries, calls, reading)


def reached(entries: list[tuple[int, str]], calls: dict[int, set[int]], marked: set[int]) -> set[str]:
    """The names of the entries whose static call tree holds a function of `marked`."""

    def holds(root: int) -> bool:
        seen, stack = set(), [root]
        while stack:
            current = stack.pop()
            if current in seen or current not in calls:
                continue
            seen.add(current)
            if current in marked:
                return True
            stack.extend(calls[current])
        return False

    return {name for function_id, name in entries if marked and holds(function_id)}


def memory_writers(spirv: bytes) -> set[str]:
    """The entry points whose static call tree writes, or performs an atomic on, memory that outlives the invocation,
    or uses a storage image: RojoRHI's rule for a vertex entry without vertexStageWrites, not Vulkan's."""
    pointers: dict[int, int] = {}  # pointer type: storage class
    images: set[int] = set()  # storage image types
    values: dict[int, int] = {}  # pointer value: storage class
    entries: list[tuple[int, str]] = []
    calls: dict[int, set[int]] = {}
    written: dict[int, set[int]] = {}
    marked: set[int] = set()
    function: int | None = None
    for at, opcode, operands in instructions(read_words(spirv)):
        if opcode == OP_TYPE_POINTER and len(operands) >= 2:
            pointers[operands[0]] = operands[1]
        elif opcode == OP_TYPE_UNTYPED_POINTER and len(operands) >= 2:
            pointers[operands[0]] = operands[1]
        elif opcode == OP_TYPE_IMAGE and len(operands) >= 7:
            if operands[6] == STORAGE_IMAGE:
                images.add(operands[0])
        elif opcode == OP_ENTRY_POINT and len(operands) >= 3:
            entries.append((operands[1], decode_name(operands[2:], at)))
        elif opcode == OP_FUNCTION and len(operands) >= 2:
            function = operands[1]
            calls[function], written[function] = set(), set()
        elif opcode == OP_FUNCTION_END:
            function = None
        elif function is None:
            if opcode in (OP_VARIABLE, OP_UNTYPED_VARIABLE) and len(operands) >= 2 and operands[0] in pointers:
                values[operands[1]] = pointers[operands[0]]
        else:
            # An instruction whose first word is a type has a result of that type; no other ID equals a type's.
            if len(operands) >= 2 and operands[0] in pointers:
                values[operands[1]] = pointers[operands[0]]
            if opcode == OP_FUNCTION_CALL and len(operands) >= 3:
                calls[function].add(operands[2])
            if opcode in IMAGE_WRITERS or (operands and operands[0] in images):
                marked.add(function)
            index = WRITTEN_POINTER.get(opcode)
            if index is not None and index < len(operands):
                written[function].add(operands[index])
    # A block may use a pointer that a later block in the file defines, so the classes are read once all are known.
    # A pointer of no known class is taken to be written.
    marked |= {function for function, targets in written.items()
               if any(values.get(target) not in INVOCATION_CLASSES for target in targets)}  # fmt: skip
    return reached(entries, calls, marked)


def point_size_writers(spirv: bytes) -> tuple[set[str], set[str]]:
    """The entry points whose static call tree stores to the BuiltIn PointSize output, and those, apart from them,
    whose call tree hands a pointer to it to an instruction the trace does not follow. The output is a variable so
    decorated, or a member so decorated of the block that is a variable's whole type: SPIR-V nests no built-in."""
    decorated: set[int] = set()  # variables and decoration groups
    members: set[tuple[int, int]] = set()  # (struct, member)
    pointees: dict[int, int] = {}  # Output pointer type: pointee type
    outputs: dict[int, int] = {}  # Output variable: pointee type
    constants: dict[int, int] = {}
    chains: dict[int, tuple[int, list[int]]] = {}  # pointer value: its base and the indices into it
    entries: list[tuple[int, str]] = []
    calls: dict[int, set[int]] = {}
    stored: dict[int, set[int]] = {}  # function: pointers it stores through
    passed: dict[int, set[int]] = {}  # function: pointers it hands elsewhere
    function: int | None = None
    for at, opcode, operands in instructions(read_words(spirv)):
        if opcode == OP_DECORATE and operands[1:3] == [DECORATION_BUILT_IN, BUILT_IN_POINT_SIZE]:
            decorated.add(operands[0])
        elif opcode == OP_MEMBER_DECORATE and operands[2:4] == [DECORATION_BUILT_IN, BUILT_IN_POINT_SIZE]:
            members.add((operands[0], operands[1]))
        elif opcode == OP_GROUP_DECORATE and operands and operands[0] in decorated:
            decorated.update(operands[1:])
        elif opcode == OP_GROUP_MEMBER_DECORATE and operands and operands[0] in decorated:
            members.update(zip(operands[1::2], operands[2::2]))
        elif opcode == OP_TYPE_POINTER and len(operands) >= 3:
            if operands[1] == OUTPUT_CLASS:
                pointees[operands[0]] = operands[2]
        elif opcode == OP_CONSTANT and len(operands) >= 3:
            constants[operands[1]] = operands[2]
        elif opcode == OP_CONSTANT_NULL and len(operands) >= 2:
            constants[operands[1]] = 0
        elif opcode == OP_ENTRY_POINT and len(operands) >= 3:
            entries.append((operands[1], decode_name(operands[2:], at)))
        elif opcode == OP_FUNCTION and len(operands) >= 2:
            function = operands[1]
            calls[function], stored[function], passed[function] = set(), set(), set()
        elif opcode == OP_FUNCTION_END:
            function = None
        elif function is None:
            if opcode == OP_VARIABLE and len(operands) >= 3 and operands[0] in pointees:
                outputs[operands[1]] = pointees[operands[0]]
        elif opcode in (OP_STORE, OP_COPY_MEMORY, OP_COPY_MEMORY_SIZED) and operands:
            stored[function].add(operands[0])
        elif opcode in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT) and len(operands) >= 3:
            # An OpCopyObject is a chain of no index.
            chains[operands[1]] = (operands[2], operands[3:])
        elif opcode == OP_EXT_INST:
            passed[function].update(operands[4:])
        elif opcode not in (OP_LOAD, OP_ARRAY_LENGTH):
            if opcode == OP_FUNCTION_CALL and len(operands) >= 3:
                calls[function].add(operands[2])
            passed[function].update(pointer_operands(opcode, operands))

    def reaches(pointer: int) -> bool:
        """Whether what `pointer` points at is the point size output, or the block that holds it."""
        indices: list[int] = []
        visited: set[int] = set()
        while pointer in chains:
            if pointer in visited:  # a cycle, which only a malformed module holds, reaches nothing
                return False
            visited.add(pointer)
            pointer, further = chains[pointer]
            indices = further + indices
        if pointer in decorated:
            return True
        block = outputs.get(pointer)
        if not indices:
            return any(struct == block for struct, _ in members)
        return (block, constants.get(indices[0])) in members

    storing = {function for function, targets in stored.items() if any(map(reaches, targets))}
    untraced = {function for function, targets in passed.items() if any(map(reaches, targets))}
    names = reached(entries, calls, storing)
    return names, reached(entries, calls, untraced) - names


def declared_capabilities(spirv: bytes) -> set[int]:
    return {operands[0] for _, opcode, operands in instructions(read_words(spirv))
            if opcode == OP_CAPABILITY and operands}  # fmt: skip


def spirv_float16_entries(entries: list[Entry], modules: dict[str, bytes]) -> list[str]:
    """The `float16` line's names from SPIR-V, in entry order: each entry whose module, compiled alone and already
    checked by spirv_draw_readers, declares Float16."""
    return [e.name for e in entries if CAPABILITY_FLOAT16 in declared_capabilities(modules[e.name])]


def spirv_wave_entries(entries: list[Entry], modules: dict[str, bytes]) -> list[str]:
    """The `waves` line's `name:classes` items from SPIR-V, in entry order: each compute entry whose module, compiled
    alone and already checked by spirv_draw_readers, declares GroupNonUniformBallot or GroupNonUniformArithmetic."""
    items: list[str] = []
    for entry in entries:
        if entry.stage != "compute":
            continue
        capabilities = declared_capabilities(modules[entry.name])
        classes: list[str] = []
        if CAPABILITY_GROUP_NON_UNIFORM_BALLOT in capabilities:
            classes.append("ballot")
        if CAPABILITY_GROUP_NON_UNIFORM_ARITHMETIC in capabilities:
            classes.append("arithmetic")
        if classes:
            items.append(f"{entry.name}:{','.join(classes)}")
    return items


def spirv_uses_wave_ops(spirv: bytes) -> bool:
    """Whether a SPIR-V module declares any wave capability (GroupNonUniform* and the wave extensions)."""
    return bool(WAVE_CAPABILITIES & declared_capabilities(spirv))


def refuse_wave_spirv_1_6(entries: list[Entry], modules: dict[str, bytes]) -> None:
    """A Vulkan library fails on a compute entry that uses a wave operation in SPIR-V 1.6 or higher: from 1.6 on, Vulkan
    lets the wave size vary, so Limits::minWaveSize and Limits::maxWaveSize would be wrong."""
    for entry in entries:
        version = read_words(modules[entry.name])[1]
        if entry.stage != "compute" or version < SPIRV_VERSION_1_6:
            continue
        if spirv_uses_wave_ops(modules[entry.name]):
            major, minor = (version >> 16) & 0xFF, (version >> 8) & 0xFF
            raise LibraryError(
                f"compute entry '{entry.name}' uses wave operations in SPIR-V {major}.{minor}: from SPIR-V 1.6 on, "
                "Vulkan lets the wave size vary, so Limits::minWaveSize and Limits::maxWaveSize would be wrong"
            )


def refuse_16_bit_stage_io(entries: list[Entry], modules: dict[str, bytes]) -> None:
    """A Vulkan library fails on an entry with a 16-bit stage input or output, whose feature no floor enables."""
    for entry in entries:
        if CAPABILITY_STORAGE_INPUT_OUTPUT_16 in declared_capabilities(modules[entry.name]):
            raise StageIoError(
                f"{entry.stage} entry '{entry.name}' declares StorageInputOutput16: a 16-bit stage input or output, a "
                "half or a 16-bit integer, needs a Vulkan feature that no floor enables (pass a float or a uint)"
            )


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


def color_read_lines(entries: list[Entry], color_reads: dict[str, int]) -> list[str]:
    """One `colorreads <name> <mask>` line per fragment entry reading a color attachment, in entry order."""
    lines: list[str] = []
    for entry in entries:
        if entry.stage != "fragment":
            continue
        mask = color_reads.get(entry.name, 0)
        if mask:
            if type(mask) is not int or mask < 0 or mask > 15:
                raise LibraryError(f"fragment entry '{entry.name}' has colorreads mask {mask}, outside 1 to 15")
            lines.append(f"colorreads {entry.name} {mask}")
    return lines


def no_position_lines(entries: list[Entry], no_position: set[str] | list[str]) -> list[str]:
    """One `noposition <name>` line per vertex entry that returns nothing, in entry order."""
    named = set(no_position)
    return [f"noposition {entry.name}" for entry in entries if entry.stage == "vertex" and entry.name in named]


def package(
    abi: int,
    entries: list[Entry],
    metallib: bytes,
    color_reads: dict[str, int] | None = None,
    no_position: set[str] | list[str] | None = None,
) -> bytes:
    if not metallib.startswith(METALLIB_MAGIC):
        raise LibraryError("the metallib payload is not a metallib: it does not start with MTLB")
    lines = [MAGIC_LINE, f"abi {abi}"]
    lines += [f"entry {e.name} {e.stage} {e.size[0]} {e.size[1]} {e.size[2]}" for e in entries]
    lines += no_position_lines(entries, no_position or ())
    lines += color_read_lines(entries, color_reads or {})
    lines.append(f"metallib {len(metallib)}")
    return ("\n".join(lines) + "\n").encode("ascii") + metallib


def vertex_writes_lines(writers: list[str]) -> list[str]:
    """The `vertexwrites` line, or none where no vertex entry writes, so such a library's bytes are those it had
    before the line."""
    return [" ".join(["vertexwrites", *writers])] if writers else []


def point_size_lines(sizers: list[str]) -> list[str]:
    """The Null library's `pointsize` line, or none where no vertex entry stores a point size."""
    return [" ".join(["pointsize", *sizers])] if sizers else []


def float16_lines(floats: list[str]) -> list[str]:
    """The `float16` line, or none where no entry needs float16, as for `vertexwrites`."""
    return [" ".join(["float16", *floats])] if floats else []


def wave_lines(waves: list[str]) -> list[str]:
    """The `waves` line, or none where no compute entry needs a wave class, as for `float16`."""
    return [" ".join(["waves", *waves])] if waves else []


def package_null(
    abi: int,
    entries: list[Entry],
    readers: list[str],
    writers: list[str] | None = None,
    sizers: list[str] | None = None,
    floats: list[str] | None = None,
    waves: list[str] | None = None,
    color_reads: dict[str, int] | None = None,
) -> bytes:
    lines = [NULL_MAGIC_LINE, f"abi {abi}"]
    # A compute entry's line alone states its size, which the check of the device's limits reads.
    lines += [
        f"entry {e.name} {e.stage}" + (f" {e.size[0]} {e.size[1]} {e.size[2]}" if e.stage == "compute" else "")
        for e in entries
    ]
    lines.append(" ".join(["drawid"] + readers))
    lines += vertex_writes_lines(writers or [])
    lines += point_size_lines(sizers or [])
    lines += float16_lines(floats or [])
    lines += wave_lines(waves or [])
    lines += color_read_lines(entries, color_reads or {})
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
    magic: str = VULKAN_MAGIC_LINE,
    source: Path | str = "SPIR-V",
    color_reads: dict[str, int] | None = None,
) -> bytes:
    """The Vulkan library under `magic`; `traced` is spirv_draw_readers', and a warning names `source`."""
    readers = spirv_draw_readers(entries, spirv, modules, traced)
    lines = [magic, f"abi {abi}"]
    lines += [
        f"entry {e.name} {e.stage} {e.size[0]} {e.size[1]} {e.size[2]} {len(modules[e.name])}" for e in entries
    ]
    lines.append(" ".join(["drawid"] + readers))
    writers = spirv_vertex_writers(entries, modules)
    # A sets library always carries both lines, which its reader requires.
    if magic == VULKAN_SETS_MAGIC_LINE:
        lines.append(" ".join(["vertexwrites", *writers]))
        lines.append(" ".join(["pointsize", *spirv_point_size_writers(entries, modules, source)]))
    else:
        lines += vertex_writes_lines(writers)
    lines += float16_lines(spirv_float16_entries(entries, modules))
    refuse_wave_spirv_1_6(entries, modules)
    lines += wave_lines(spirv_wave_entries(entries, modules))
    reads = color_reads or {}
    check_spirv_color_reads(entries, modules, reads)
    lines += color_read_lines(entries, reads)
    lines.append(f"spirv {sum(len(modules[e.name]) for e in entries)}")
    # Last, so that a caller who passes this refusal over passes over nothing else.
    refuse_16_bit_stage_io(entries, modules)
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


def spirv_vertex_writers(entries: list[Entry], modules: dict[str, bytes]) -> list[str]:
    """The `vertexwrites` line's names, in entry order: each vertex entry whose module, compiled alone and already
    checked by spirv_draw_readers, writes memory or uses a storage image."""
    return [e.name for e in entries if e.stage == "vertex" and e.name in memory_writers(modules[e.name])]


def spirv_point_size_writers(entries: list[Entry], modules: dict[str, bytes], source: Path | str) -> list[str]:
    """The `pointsize` line's names, in entry order: each vertex entry whose module, compiled alone and already
    checked by spirv_draw_readers, stores a point size, or may through a pointer the trace does not follow, which it
    warns of, naming `source`."""
    names: list[str] = []
    for entry in entries:
        if entry.stage != "vertex":
            continue
        storing, untraced = point_size_writers(modules[entry.name])
        if entry.name in untraced:
            print(f"shader_library: warning: {source}: the module of entry '{entry.name}' hands a pointer to its point "
                  "size to an instruction the trace does not follow, so whether it stores one cannot be told and it is "
                  "taken to", file=sys.stderr)  # fmt: skip
        if entry.name in storing | untraced:
            names.append(entry.name)
    return names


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
    """An output that cannot tell a fact about an entry."""

    def __init__(self, entry: str, reason: str) -> None:
        super().__init__(reason)
        self.entry = entry


def taken_to_read(source: Path | str, unknown: UnknownFact) -> bool:
    """Warns that `unknown.entry` is taken to read the draw identifier, and says it does."""
    print(f"shader_library: warning: {source}: {unknown}, so whether entry '{unknown.entry}' reads the draw "
          "identifier cannot be told and it is taken to read it", file=sys.stderr)  # fmt: skip
    return True


def left_unnamed(source: Path | str, unknown: UnknownFact) -> bool:
    """Warns that `unknown.entry` is left off the `float16` line, and says it is not named."""
    print(f"shader_library: warning: {source}: {unknown}, so whether entry '{unknown.entry}' needs float16 cannot "
          "be told and it is left off the `float16` line", file=sys.stderr)  # fmt: skip
    return False


def kept_spirv_size(source: Path | str, unknown: UnknownFact, fallback: tuple[int, int, int]) -> tuple[int, int, int]:
    """Warns that `unknown.entry` keeps its SPIR-V threadgroup size, and returns `fallback`."""
    shown = " ".join(map(str, fallback))
    print(f"shader_library: warning: {source}: {unknown}, so the threadgroup size of entry '{unknown.entry}' cannot "
          f"be told and the SPIR-V module's {shown} is kept", file=sys.stderr)  # fmt: skip
    return fallback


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


def dxil_psv_info(name: str, data: bytes) -> tuple[bytes, int]:
    """The PSV0 part of `data` and the byte size of its runtime info, which starts at byte 4 of the part."""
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
    if 4 + info > len(psv):
        raise UnknownFact(name, f"{unreadable}: its runtime info runs past the part")
    return psv, info


def dxil_group_size(name: str, data: bytes) -> tuple[int, int, int]:
    """The entry's threadgroup size from its PSV0 runtime info (PSVRuntimeInfo2 or later)."""
    psv, info = dxil_psv_info(name, data)
    unreadable = f"the PSV0 part of entry '{name}' cannot be parsed"
    if info < PSV_RUNTIME_INFO_2_MIN:
        raise UnknownFact(
            name, f"{unreadable}: its runtime info of {info} bytes is shorter than {PSV_RUNTIME_INFO_2_MIN}"
        )
    size = struct.unpack_from("<3I", psv, 4 + PSV_NUM_THREADS_OFFSET)
    if min(size) < 1:
        shown = " ".join(map(str, size))
        raise UnknownFact(name, f"{unreadable}: its threadgroup size {shown} has a zero")
    return size


def dxil_reads_draw_record(name: str, data: bytes) -> bool:
    """Whether the entry's PSV0 resource bindings hold a constant buffer at register 1 of space 0, the draw record."""
    psv, info = dxil_psv_info(name, data)
    unreadable = f"the PSV0 part of entry '{name}' cannot be parsed"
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


def dxil_sfi0_flags(name: str, data: bytes) -> int:
    """The 64-bit little-endian shader feature flags from the DXIL container's SFI0 part."""
    flags = dxil_parts(name, data).get(SFI0_PART)
    if flags is None:
        raise UnknownFact(name, f"the DXIL of entry '{name}' has no SFI0 part")
    if len(flags) != 8:
        raise UnknownFact(name, f"the SFI0 part of entry '{name}' is {len(flags)} bytes, not 8")
    return struct.unpack("<Q", flags)[0]


def dxil_uses_low_precision(name: str, data: bytes) -> bool:
    """Whether the entry's SFI0 feature flags have native low precision, which its 16-bit operations set."""
    return bool(dxil_sfi0_flags(name, data) & SFI0_NATIVE_LOW_PRECISION)


def dxil_uses_wave_ops(name: str, data: bytes) -> bool:
    """Strictly check a signed DXIL container and report whether SFI0 sets D3D_SHADER_REQUIRES_WAVE_OPS."""
    check_dxil(name, data)
    return bool(dxil_sfi0_flags(name, data) & SFI0_WAVE_OPS)


def dxil_file_uses_wave_ops(name: str, path: Path) -> bool:
    """Read a DXIL file strictly and report whether its SFI0 sets D3D_SHADER_REQUIRES_WAVE_OPS."""
    try:
        return dxil_uses_wave_ops(name, read_input(path, True))
    except LibraryError as error:
        raise LibraryError(f"{path}: {error}") from error


# What Tools/metal_wave_entries.py opens before each entry of a file it joins. The entry's function there is named
# `rojorhiEntry_<entry>`, and its stage attribute holds `host_name("<entry>")`.
MSL_JOINED_SCOPE = re.compile(r"\bnamespace\s+rojorhiEntry_(\w+)\s*\{")


def msl_scope(msl: str, name: str) -> tuple[int, int, str]:
    """Where the MSL of entry `name` starts and ends in `msl`, and its function's name there: its own namespace in a
    joined file, and all of `msl` otherwise."""
    scopes = list(MSL_JOINED_SCOPE.finditer(msl))
    for index, scope in enumerate(scopes):
        if scope.group(1) == name:
            end = scopes[index + 1].start() if index + 1 < len(scopes) else len(msl)
            return scope.end(), end, f"rojorhiEntry_{name}"
    return 0, len(msl), name


def msl_parameters(msl: str, entry: Entry | Reflected) -> tuple[int, int]:
    """Where the parameter list of a vertex, task or mesh entry's MSL entry function starts and ends in `msl`, which
    has had its comments removed."""
    attribute = MSL_STAGE_ATTRIBUTE[entry.stage]
    first, last, function = msl_scope(msl, entry.name)
    pattern = re.compile(
        rf"\[\[\s*{attribute}\s*(?:,\s*host_name\s*\([^()]*\)\s*)?\]\][^;{{}}]*?\b{re.escape(function)}\s*\("
    )
    found = pattern.search(msl, first, last)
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
    pinned Slang (chapter 05 part 3), one warning per member, the most specific first:
    - a member whose type is or holds a struct, an array of one included, whose fields Slang writes with no user
      semantic, and which MSL's mesh vertex type does not take, since its other fields are scalars or vectors;
    - any other member that is no built-in of MSL Table 2.11 and carries no [[user(...)]], as Slang writes a struct a
      fragment entry also takes as its input whatever the spelling, and a field declared with no semantic;
    - a user semantic that ends in a digit, which Slang writes as written on the mesh side and otherwise on the
      fragment side (`TEXCOORD0` as `TEXCOORD`, `TEXCOORD1` as `TEXCOORD_1`).
    Each is a warning, never an error, since such a shader compiles."""
    msl = MSL_COMMENT_OR_STRING.sub(" ", msl)
    warnings: list[str] = []
    for entry in entries:
        if entry.stage != "mesh":
            continue
        # A joined file declares a struct of one name in several namespaces, so an entry reads its own.
        first, last, _ = msl_scope(msl, entry.name)
        unit = msl[first:last]
        structs = set(re.findall(rf"\bstruct\s+({MSL_IDENTIFIER})\s*\{{", unit))
        try:
            start, end = msl_parameters(msl, entry)
        except UnknownFact as unknown:
            warnings.append(f"{unknown}, so the outputs of mesh entry '{entry.name}' are not checked")
            continue
        output = re.search(rf"\bmetal::mesh\s*<\s*({MSL_IDENTIFIER})", msl[start:end])
        members = msl_struct_members(unit, output.group(1)) if output else None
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


def package_d3d12(
    abi: int,
    entries: list[Entry],
    dxil: dict[str, bytes],
    readers: list[str],
    floats: list[str] | None = None,
    color_reads: dict[str, int] | None = None,
) -> bytes:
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
    lines += float16_lines(floats or [])
    lines += color_read_lines(entries, color_reads or {})
    lines.append(f"dxil {sum(len(dxil[n]) for n in names)}")
    return ("\n".join(lines) + "\n").encode("ascii") + b"".join(dxil[n] for n in names)


def read_input(path: Path, binary: bool) -> bytes | str:
    try:
        return path.read_bytes() if binary else path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise LibraryError(f"cannot read: {error}") from error


# Each target, because Slang refuses a struct where only some carry a location.
TARGET_FIX = ("return the targets as direct members of one struct, in order from SV_Target0 with none skipped, or "
              "each with [[vk::location(n)]] beside its SV_Target<n>")  # fmt: skip
MSL_COLOR = re.compile(r"\[\[\s*color\s*\(\s*(\d+)\s*\)\s*\]\]")
MSL_COLOR_ATTR = re.compile(r"\[\[\s*color\b(?:\s*\(([^)]*)\))?\s*([^\]]*)\]\]")
MSL_COLOR_INDEX = re.compile(r"0|[1-9][0-9]*")
MSL_LINE_DIRECTIVE = re.compile(r"(?m)^[ \t]*#(?:\\\r?\n|[^\r\n])*")
MSL_PARAM_QUALIFIERS = frozenset({"const", "volatile", "struct", "thread", "device", "constant", "threadgroup"})
MSL_BUILTIN_TYPE = re.compile(
    r"^(?:metal::)?(?:"
    r"void|bool|sampler"
    r"|(?:packed_)?(?:bool|char|uchar|short|ushort|int|uint|long|ulong|half|float|bfloat)(?:[234](?:x[234])?)?"
    r"|(?:u?int(?:8|16|32|64)|size|ptrdiff)_t"
    r")$"
)


def msl_fragment_parameters(msl: str, name: str) -> tuple[int, int]:
    """Where fragment entry `name`'s parameter list starts and ends in comment-stripped `msl`."""
    first, last, function = msl_scope(msl, name)
    pattern = re.compile(
        rf"\[\[\s*fragment\s*(?:,\s*host_name\s*\([^()]*\)\s*)?\]\]"
        rf"(?:[^;{{}}()\[]|\[\[[^\]]*\]\])*?\b{re.escape(function)}\s*\("
    )
    found = pattern.search(msl, first, last)
    if found is None:
        raise LibraryError(f"the MSL has no [[fragment]] function '{name}'")
    depth, at = 1, found.end()
    while depth and at < last:
        depth += {"(": 1, ")": -1}.get(msl[at], 0)
        at += 1
    if depth:
        raise LibraryError(f"the MSL function '{name}' has an unclosed parameter list")
    return found.end(), at - 1


def split_msl_parameters(params: str) -> list[str]:
    """Split an MSL parameter list on top-level commas, respecting (), <> and []."""
    parts: list[str] = []
    start = 0
    parens = angles = brackets = 0
    for index, char in enumerate(params):
        if char == "(":
            parens += 1
        elif char == ")":
            parens -= 1
        elif char == "<":
            angles += 1
        elif char == ">":
            if angles:
                angles -= 1
        elif char == "[":
            brackets += 1
        elif char == "]":
            brackets -= 1
        elif char == "," and parens == 0 and angles == 0 and brackets == 0:
            parts.append(params[start:index])
            start = index + 1
    parts.append(params[start:])
    return [part.strip() for part in parts if part.strip()]


def msl_color_attr_mask(text: str, entry_name: str) -> int:
    """Bitmask of valid [[color(i)]] (0 to 3) attributes in `text`; fails on any invalid index."""
    mask = 0
    for match in MSL_COLOR_ATTR.finditer(text):
        raw, trailing = match.group(1), match.group(2)
        if trailing.strip() or raw is None:
            raise LibraryError(f"fragment entry '{entry_name}' has an invalid color attribute '{match.group(0)}'")
        index_text = raw.strip()
        if not MSL_COLOR_INDEX.fullmatch(index_text):
            raise LibraryError(
                f"fragment entry '{entry_name}' has color attribute index '{index_text}', which is not a plain "
                "number from 0 to 3"
            )
        index = int(index_text)
        if index > 3:
            raise LibraryError(f"fragment entry '{entry_name}' has color attribute index {index}, which is above 3")
        mask |= 1 << index
    return mask


def msl_parameter_struct_type(param: str, entry_name: str) -> str | None:
    """Struct type name of an MSL value parameter, or None for pointers, references, templates and built-ins."""
    cleaned = re.sub(r"\[\[[^\]]*\]\]", " ", param.split("=", 1)[0])
    if "*" in cleaned or "&" in cleaned or "<" in cleaned:
        return None
    tokens = [token for token in cleaned.split() if token not in MSL_PARAM_QUALIFIERS]
    if not tokens:
        raise LibraryError(f"fragment entry '{entry_name}' has an unrecognized value parameter '{param}'")
    if len(tokens) == 1 and tokens[0] == "void":
        return None
    type_name = tokens[0]
    if len(tokens) > 2 or (len(tokens) == 2 and not re.fullmatch(MSL_IDENTIFIER, tokens[1])):
        raise LibraryError(f"fragment entry '{entry_name}' has an unrecognized value parameter '{param}'")
    if MSL_BUILTIN_TYPE.fullmatch(type_name):
        return None
    if not re.fullmatch(MSL_IDENTIFIER, type_name):
        raise LibraryError(f"fragment entry '{entry_name}' has an unrecognized value parameter '{param}'")
    return type_name


def strip_msl(msl: str) -> str:
    """Remove comments, string literals and preprocessor directives, keeping line boundaries."""
    stripped = MSL_COMMENT_OR_STRING.sub(" ", msl)
    return MSL_LINE_DIRECTIVE.sub(lambda match: "\n" * match.group(0).count("\n"), stripped)


def msl_vertex_no_position(msl: str, entries: list[Entry]) -> set[str]:
    """Vertex entries whose Metal function in `msl` returns `void`, so it outputs no position."""
    stripped = strip_msl(msl)
    joined = {scope.group(1) for scope in MSL_JOINED_SCOPE.finditer(stripped)}
    no_position: set[str] = set()
    for entry in entries:
        if entry.stage != "vertex":
            continue
        if joined and entry.name not in joined:
            raise LibraryError(f"the MSL has no namespace for vertex entry '{entry.name}'")
        first, last, function = msl_scope(stripped, entry.name)
        pattern = re.compile(
            rf"\[\[\s*vertex\s*(?:,\s*host_name\s*\([^()]*\)\s*)?\]\]"
            rf"((?:[^;{{}}()\[]|\[\[[^\]]*\]\])*?)\b{re.escape(function)}\s*\("
        )
        found = pattern.search(stripped, first, last)
        if found is None:
            raise LibraryError(f"the MSL has no [[vertex]] function '{entry.name}'")
        if re.sub(r"\[\[[^\]]*\]\]", " ", found.group(1)).strip() == "void":
            no_position.add(entry.name)
    return no_position


def msl_color_reads(msl: str, entries: list[Entry]) -> dict[str, int]:
    """Map each fragment entry reading at least one [[color(i)]] input in `msl` to its bitmask (1 to 15)."""
    stripped = strip_msl(msl)
    reads: dict[str, int] = {}
    for entry in entries:
        if entry.stage != "fragment":
            continue
        first, last, _ = msl_scope(stripped, entry.name)
        unit = stripped[first:last]
        start, end = msl_fragment_parameters(stripped, entry.name)
        mask = 0
        for param in split_msl_parameters(stripped[start:end]):
            mask |= msl_color_attr_mask(param, entry.name)
            struct_name = msl_parameter_struct_type(param, entry.name)
            if struct_name is None:
                continue
            members = msl_struct_members(unit, struct_name)
            if members is None:
                raise LibraryError(
                    f"fragment entry '{entry.name}' takes parameter struct '{struct_name}', which is not declared "
                    "in the MSL"
                )
            for member in members:
                mask |= msl_color_attr_mask(member, entry.name)
        if mask:
            reads[entry.name] = mask
    return reads


def read_msl_text(path: Path) -> str:
    """Read an MSL file, replacing non-UTF-8 bytes that Slang may copy into #line directives."""
    try:
        return path.read_bytes().decode("utf-8", errors="replace")
    except OSError as error:
        raise LibraryError(f"{path}: cannot read: {error}") from error


def fragment_color_reads(entries: list[Entry], msl: Path | None, msl_text: str | None = None) -> dict[str, int]:
    """Read `colorreads` masks for fragment entries from `msl_text` or `msl`; fail if fragment entries lack --msl."""
    first_fragment = next((entry.name for entry in entries if entry.stage == "fragment"), None)
    if first_fragment is None:
        return {}
    if msl_text is None:
        if msl is None:
            raise LibraryError(f"fragment entry '{first_fragment}' requires --msl to determine its colorreads lines")
        msl_text = read_msl_text(msl)
    try:
        return msl_color_reads(msl_text, entries)
    except LibraryError as error:
        raise LibraryError(f"{msl}: {error}" if msl is not None else str(error)) from error


def spirv_input_attachments(
    spirv: bytes, entry_name: str
) -> tuple[list[tuple[int | None, int]], dict[int, set[int]], dict[int, set[int]]]:
    """Every InputAttachmentIndex decoration in `spirv` with each variable's DescriptorSet and Binding values."""
    attachments: list[tuple[int | None, int]] = []
    sets: dict[int, set[int]] = {}
    bindings: dict[int, set[int]] = {}
    for at, opcode, operands in instructions(read_words(spirv)):
        if opcode == OP_DECORATE and len(operands) >= 2:
            decoration = operands[1]
            if decoration == DECORATION_INPUT_ATTACHMENT_INDEX:
                if len(operands) < 3:
                    raise LibraryError(
                        f"entry '{entry_name}' has an InputAttachmentIndex decoration at word {at} without an index"
                    )
                attachments.append((operands[0], operands[2]))
            elif decoration == DECORATION_DESCRIPTOR_SET and len(operands) >= 3:
                sets.setdefault(operands[0], set()).add(operands[2])
            elif decoration == DECORATION_BINDING and len(operands) >= 3:
                bindings.setdefault(operands[0], set()).add(operands[2])
        elif opcode == OP_MEMBER_DECORATE and len(operands) >= 3 and operands[2] == DECORATION_INPUT_ATTACHMENT_INDEX:
            if len(operands) < 4:
                raise LibraryError(
                    f"entry '{entry_name}' has a member InputAttachmentIndex decoration at word {at} without an index"
                )
            attachments.append((None, operands[3]))
    return attachments, sets, bindings


def format_decoration(values: set[int]) -> str:
    return ", ".join(str(value) for value in sorted(values)) if values else "none"


def check_spirv_color_reads(entries: list[Entry], modules: dict[str, bytes], color_reads: dict[str, int]) -> None:
    """Fail if any entry's SPIR-V module decorates an InputAttachmentIndex absent from its colorreads mask or not at
    DescriptorSet 1 with Binding equal to the index."""
    for entry in entries:
        mask = color_reads.get(entry.name, 0) if entry.stage == "fragment" else 0
        attachments, sets, bindings = spirv_input_attachments(modules[entry.name], entry.name)
        for variable, index in sorted(attachments, key=lambda item: (item[1], -1 if item[0] is None else item[0])):
            if index >= 4 or not (mask & (1 << index)):
                raise LibraryError(
                    f"{entry.stage} entry '{entry.name}' declares SPIR-V InputAttachmentIndex {index}, which is not "
                    f"in its colorreads mask {mask}"
                )
            variable_sets = sets.get(variable, set()) if variable is not None else set()
            variable_bindings = bindings.get(variable, set()) if variable is not None else set()
            if variable_sets != {1} or variable_bindings != {index}:
                raise LibraryError(
                    f"{entry.stage} entry '{entry.name}' declares SPIR-V InputAttachmentIndex {index} at "
                    f"DescriptorSet {format_decoration(variable_sets)} and Binding "
                    f"{format_decoration(variable_bindings)}; expected DescriptorSet 1 and Binding {index}"
                )


class FragmentTarget(NamedTuple):
    entry: str
    origin: str  # "plain", "member" or "out"
    path: str
    declared: int
    location: int


def varying_output_binding(node: object) -> dict | None:
    """The `varyingOutput` binding dict of `node`, from `binding` or `bindings`, or None."""
    if not isinstance(node, dict):
        return None
    binding = node.get("binding")
    items = [binding] if isinstance(binding, dict) else node.get("bindings")
    if not isinstance(items, list):
        return None
    return next((item for item in items if isinstance(item, dict) and item.get("kind") == "varyingOutput"), None)


def varying_output_index(node: object) -> int | None:
    """The `binding.index` of a non-dual-source `varyingOutput` node, or None when it is not one or has another shape."""
    binding = varying_output_binding(node)
    if binding is None:
        return None
    space = binding.get("space", 0)
    if type(space) is not int or space != 0:
        return None
    index = binding.get("index")
    return index if type(index) is int and index >= 0 else None


def msl_fragment_colors(msl: str, name: str) -> set[int] | None:
    """The `[[color(n)]]` numbers on the return struct of fragment entry `name` in comment-stripped `msl`, or None
    when the function or its return struct is not found."""
    first, last, function = msl_scope(msl, name)
    unit = msl[first:last]
    found = re.search(
        rf"\[\[\s*fragment\s*(?:,\s*host_name\s*\([^()]*\)\s*)?\]\]"
        rf"(?:[^;{{}}()\[]|\[\[[^\]]*\]\])*?\b({MSL_IDENTIFIER})\s+{re.escape(function)}\s*\(",
        unit,
    )
    members = msl_struct_members(unit, found.group(1)) if found else None
    if members is None:
        return None
    return {int(color) for member in members for color in MSL_COLOR.findall(member)}


def collect_fragment_targets(entry: str, node: object, origin: str, path: str, offset: int,
                             out: list[FragmentTarget]) -> None:  # fmt: skip
    """Walks one fragment result or parameter tree, collecting each `SV_TARGET` leaf with its cumulative location."""
    index = varying_output_index(node)
    if index is None or not isinstance(node, dict):
        return
    location = offset + index
    node_type = node.get("type")
    if not isinstance(node_type, dict):
        return
    if node_type.get("kind") == "struct":
        fields = node_type.get("fields")
        if not isinstance(fields, list):
            return
        child_origin = "member" if origin == "plain" else origin
        for field in fields:
            if not isinstance(field, dict):
                continue
            name = field.get("name")
            if not isinstance(name, str) or not name:
                continue
            child_path = f"{path}.{name}" if path else name
            collect_fragment_targets(entry, field, child_origin, child_path, location, out)
        return
    semantic = node.get("semanticName")
    if not isinstance(semantic, str) or semantic.upper() != "SV_TARGET":
        return
    raw = node.get("semanticIndex", 0)
    if type(raw) is not int or raw < 0:
        return
    out.append(FragmentTarget(entry, origin, path, raw, location))


def fragment_targets(reflection: object) -> list[FragmentTarget]:
    """Every `SV_TARGET` output of every fragment entry in `reflection`, skipping any unexpected shape."""
    if not isinstance(reflection, dict):
        return []
    items = reflection.get("entryPoints")
    if not isinstance(items, list):
        return []
    targets: list[FragmentTarget] = []
    for item in items:
        if not isinstance(item, dict) or item.get("stage") != "fragment":
            continue
        name = item.get("name")
        if not isinstance(name, str) or not name:
            continue
        if "result" in item:
            collect_fragment_targets(name, item["result"], "plain", "", 0, targets)
        parameters = item.get("parameters")
        if isinstance(parameters, list):
            for param in parameters:
                if not isinstance(param, dict):
                    continue
                param_name = param.get("name")
                if not isinstance(param_name, str) or not param_name:
                    continue
                collect_fragment_targets(name, param, "out", param_name, 0, targets)
    return targets


def fragment_target_warnings(reflection: object, backend: str, msl: str | None = None) -> list[str]:
    """What each fragment entry's `SV_Target<n>` outputs in `reflection` write to another attachment on `backend`
    under the pinned Slang (chapter 05), one warning per target:
    - on `vulkan`: any non-dual-source target whose declared number differs from its SPIR-V location (the sum of
      `binding.index` over the leaf and every enclosing struct);
    - on `metal4`: a plain return value declared above 0 whose return struct in `msl` carries `[[color(0)]]` and no
      `[[color(<n>)]]`.
    Other backends, missing MSL entries and unexpected reflection shapes give no warning and no failure."""
    if backend not in ("vulkan", "metal4"):
        return []
    stripped_msl = MSL_COMMENT_OR_STRING.sub(" ", msl) if backend == "metal4" and msl is not None else None
    label = "Vulkan" if backend == "vulkan" else "Metal 4"
    warnings: list[str] = []
    for target in fragment_targets(reflection):
        if backend == "vulkan":
            if target.declared == target.location:
                continue
            written = target.location
        else:
            if target.origin != "plain" or target.declared == 0 or stripped_msl is None:
                continue
            colors = msl_fragment_colors(stripped_msl, target.entry)
            if colors is None or 0 not in colors or target.declared in colors:
                continue
            written = 0
        if target.origin == "plain":
            subject = "the return value"
        else:
            subject = f"{'target' if target.origin == 'member' else 'out parameter'} '{target.path}'"
        warnings.append(
            f"fragment entry '{target.entry}' declares {subject} as SV_Target{target.declared}, which writes "
            f"attachment {written} on {label}; {TARGET_FIX}"
        )
    return warnings


def warn_fragment_targets(reflection: object, source: Path | str, backend: str, msl: str | None = None) -> None:
    for warning in fragment_target_warnings(reflection, backend, msl):
        print(f"shader_library: warning: {source}: {warning}", file=sys.stderr)


def build(module: Path, reflection: Path, spirv: Path, msl: Path, metallib: Path) -> bytes:
    try:
        abi = abi_version(read_input(module, False))
    except LibraryError as error:
        raise LibraryError(f"{module}: {error}") from error
    try:
        reflection_data = json.loads(read_input(reflection, False))
        reflected = reflected_entries(reflection_data)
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
    try:
        no_position = msl_vertex_no_position(msl_text, entries)
    except LibraryError as error:
        raise LibraryError(f"{msl}: {error}") from error
    msl_draw_readers(msl_text, entries, msl)
    color_reads = fragment_color_reads(entries, msl, msl_text)
    try:
        packaged = package(abi, entries, read_input(metallib, True), color_reads, no_position)
    except LibraryError as error:
        raise LibraryError(f"{metallib}: {error}") from error
    warn_fragment_targets(reflection_data, reflection, "metal4", msl_text)
    return packaged


def build_d3d12(module: Path, reflection: Path, spirv: Path, dxil: dict[str, Path], msl: Path | None = None) -> bytes:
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
    color_reads = fragment_color_reads(entries, msl)
    by_name = {e.name: e for e in entries}
    contents: dict[str, bytes] = {}
    sizes: dict[str, tuple[int, int, int]] = {}
    reading: set[str] = set()
    halved: set[str] = set()
    for name, path in dxil.items():
        try:
            contents[name] = read_input(path, True)
            check_dxil(name, contents[name])
        except LibraryError as error:
            raise LibraryError(f"{path}: {error}") from error
        entry = by_name.get(name)
        if entry is None:
            continue
        if entry.stage in SIZED_STAGES:
            try:
                sizes[name] = dxil_group_size(name, contents[name])
            except UnknownFact as unknown:
                sizes[name] = kept_spirv_size(path, unknown, entry.size)
        if entry.stage in DRAW_STAGES:
            try:
                reads = dxil_reads_draw_record(name, contents[name])
            except UnknownFact as unknown:
                reads = taken_to_read(path, unknown)
            if reads:
                reading.add(name)
        try:
            low = dxil_uses_low_precision(name, contents[name])
        except UnknownFact as unknown:
            low = left_unnamed(path, unknown)
        if low:
            halved.add(name)
    entries = [e._replace(size=sizes[e.name]) if e.name in sizes else e for e in entries]
    readers = [e.name for e in entries if e.name in reading]
    try:
        return package_d3d12(abi, entries, contents, readers, [e.name for e in entries if e.name in halved], color_reads)
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error


def build_vulkan(
    module: Path,
    reflection: Path,
    spirv: Path,
    modules: dict[str, Path],
    magic: str = VULKAN_MAGIC_LINE,
    msl: Path | None = None,
) -> bytes:
    try:
        abi = abi_version(read_input(module, False))
    except LibraryError as error:
        raise LibraryError(f"{module}: {error}") from error
    try:
        reflection_data = json.loads(read_input(reflection, False))
        reflected = reflected_entries(reflection_data)
    except (ValueError, LibraryError) as error:
        raise LibraryError(f"{reflection}: {error}") from error
    entries, data, contents, traced = spirv_inputs(reflected, spirv, modules)
    color_reads = fragment_color_reads(entries, msl)
    try:
        packaged = package_vulkan(abi, entries, data, contents, traced, magic, spirv, color_reads)
    except StageIoError as error:
        raise StageIoError(error.refusal, spirv) from error
    except LibraryError as error:
        raise LibraryError(f"{spirv}: {error}") from error
    warn_fragment_targets(reflection_data, reflection, "vulkan")
    return packaged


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
    msl_text: str | None = None
    has_fragments = any(entry.stage == "fragment" for entry in reflected)
    if msl is not None:
        # The check only warns, so an MSL it cannot read is a warning too unless a fragment entry needs it for
        # colorreads: Slang copies a source's #line bytes into the MSL as they are, and they need not be UTF-8.
        try:
            msl_text = msl.read_bytes().decode("utf-8", errors="replace")
            warnings = mesh_output_warnings(msl_text, reflected)
        except OSError as error:
            if has_fragments:
                raise LibraryError(f"{msl}: cannot read: {error}") from error
            warnings = [f"cannot read the MSL ({error}), so no mesh output is checked"]
        for warning in warnings:
            print(f"shader_library: warning: {msl}: {warning}", file=sys.stderr)
    entries, data, contents, traced = spirv_inputs(reflected, spirv, modules)
    color_reads = fragment_color_reads(entries, msl, msl_text)
    try:
        readers = spirv_draw_readers(entries, data, contents, traced)
        writers = spirv_vertex_writers(entries, contents)
        sizers = spirv_point_size_writers(entries, contents, spirv)
        floats = spirv_float16_entries(entries, contents)
        waves = spirv_wave_entries(entries, contents)
        return package_null(abi, entries, readers, writers, sizers, floats, waves, color_reads)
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
    parser.add_argument("--format", choices=("metal4", "d3d12", "vulkan", "vulkan-sets", "null"), default="metal4", help="library to write")
    parser.add_argument(
        "--msl", type=Path, help="MSL of the reflection's compile (required for metal4 and shaders with fragment entries)"
    )
    parser.add_argument("--metallib", type=Path, help="metallib of the same shader (metal4)")
    parser.add_argument(
        "--dxil", action="append", default=[], type=entry_file_argument, metavar="NAME=PATH",
        help="signed DXIL of the entry NAME, once for each entry (d3d12)",
    )  # fmt: skip
    parser.add_argument(
        "--spirv-entry", action="append", default=[], type=entry_file_argument, metavar="NAME=PATH",
        help="SPIR-V module of the entry NAME compiled alone, once for each entry (vulkan, vulkan-sets, null)",
    )  # fmt: skip
    parser.add_argument(
        "--skip-refused", type=Path, metavar="SOURCE",
        help="where an entry's 16-bit stage input or output refuses the library, write none, warn naming the shader "
        "source SOURCE and succeed (vulkan)",
    )  # fmt: skip
    parser.add_argument("--out", required=True, type=Path, help="library to write")
    args = parser.parse_args(argv)
    if args.format != "vulkan" and args.skip_refused is not None:
        parser.error(f"--format {args.format} takes no --skip-refused")
    if args.format not in ("vulkan", "vulkan-sets", "null") and args.spirv_entry:
        parser.error(f"--format {args.format} takes no --spirv-entry")
    if args.spirv is None:
        parser.error(f"--format {args.format} takes --spirv")
    if args.format == "null" and (args.metallib is not None or args.dxil or not args.spirv_entry):
        parser.error("--format null takes --spirv-entry NAME=PATH and no --metallib or --dxil")
    if args.format == "metal4" and (args.metallib is None or args.msl is None or args.dxil):
        parser.error("--format metal4 takes --msl and --metallib and no --dxil")
    if args.format == "d3d12" and (args.metallib is not None or not args.dxil):
        parser.error("--format d3d12 takes --dxil NAME=PATH and no --metallib")
    if args.format in ("vulkan", "vulkan-sets") and (args.metallib is not None or args.dxil or not args.spirv_entry):
        parser.error(f"--format {args.format} takes --spirv-entry NAME=PATH and no --metallib or --dxil")
    try:
        modules = dict(args.spirv_entry)
        if len(modules) != len(args.spirv_entry):
            raise LibraryError("--spirv-entry names an entry twice")
        if args.format == "null":
            data = build_null(args.module, args.reflection, args.spirv, modules, args.msl)
        elif args.format == "vulkan":
            data = build_vulkan(args.module, args.reflection, args.spirv, modules, msl=args.msl)
        elif args.format == "vulkan-sets":
            data = build_vulkan(args.module, args.reflection, args.spirv, modules, VULKAN_SETS_MAGIC_LINE, args.msl)
        elif args.format == "d3d12":
            dxil = dict(args.dxil)
            if len(dxil) != len(args.dxil):
                raise LibraryError("--dxil names an entry twice")
            data = build_d3d12(args.module, args.reflection, args.spirv, dxil, args.msl)
        else:
            data = build(args.module, args.reflection, args.spirv, args.msl, args.metallib)
        write_atomically(args.out, data)
    except (LibraryError, OSError) as error:
        status = REFUSED_STATUS if isinstance(error, StageIoError) else 1
        if isinstance(error, StageIoError) and args.skip_refused is not None:
            status = 0
            print(
                f"shader_library: warning: {args.skip_refused}: {error.refusal}; no Vulkan library is written",
                file=sys.stderr,
            )
        else:
            print(f"shader_library: {error}", file=sys.stderr)
        try:
            args.out.unlink(missing_ok=True)
        except OSError as unlink_error:
            print(f"shader_library: cannot remove {args.out}: {unlink_error}", file=sys.stderr)
            return 1
        return status
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
