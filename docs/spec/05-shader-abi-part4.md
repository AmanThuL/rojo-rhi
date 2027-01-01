# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.6.0
**Entries**: none

This part defines the shader libraries the xmake shader rule packages, its per-file floating-point
policy and the bindings of Vulkan on the Android floor;
[part 1](05-shader-abi.md#shader-build-abi-version-and-slang-upgrades) describes the rule, parts
[2](05-shader-abi-part2.md) and [3](05-shader-abi-part3.md) define the module's functions, and
[part 6](05-shader-abi-part6.md) defines Vulkan's bindings for a color attachment read and the
Metal 4 `noposition` line. It adds no entry to the interface.

## Packaged shader libraries

On Metal the rule packages each metallib into a RojoRHI shader library, `<name>.metal4lib`. Its
text header, one LF-ended line each, holds the magic `rojorhi.metal4.shaderlibrary`,
`abi <N>` with the value of `ROJORHI_SHADER_ABI_VERSION`, one `entry <name> <stage> <x> <y> <z>`
line per entry point, optional `noposition` and `colorreads` lines, and `metallib <bytes>`; exactly
that many metallib bytes follow, to the end of the file. The threadgroup size is the entry's
`[numthreads]` as the compiler resolved it (`0 0 0` for vertex and fragment); the rule carries it
because no size reaches a metallib. An entry point named `main` fails the build, because MSL renames
it. On a macOS host with the Metal toolchain the metallib targets OS 26.0: iOS or the iOS simulator
for an iOS build, macOS otherwise, compiled with that target's SDK and minimum-version flag,
whatever macOS version builds it; an iOS library is *unverified*: built, never run on a device.
`Device::loadShaderLibrary` (see [pipelines](06-pipelines.md)) checks the stamp.

The metallib is compiled from the file's `<name>.metal`. In a file of several entries the pinned
Slang, 2026.14.1, declares `threads_per_simdgroup`, and likewise `thread_index_in_simdgroup`, on
the first entry that reads it alone, so a later entry reads a lane count or index that nothing set.
Where an entry other than a vertex entry, compiled alone, declares one that it lacks in the whole
file, `<name>.metal` holds instead every entry compiled alone, each in a namespace of its own; the
reflection stays the whole file's. Metal gives a vertex stage neither value, and in such a file a
vertex entry reads 0.

A reader takes the header lines up to the `metallib` line and never reads the payload as text. It
checks in order: the magic, else `ErrorCategory::DriverFailure` (a bare metallib, which starts with
`MTLB`, lands here); `abi <number>`, else `DriverFailure`; the ABI value, where another value is
`ErrorCategory::ShaderAbiMismatch`, before any entry line; then the rest, where a malformed line is
`DriverFailure` naming the line, and so is a header with no entry line or no `metallib` line.
Malformed means an entry line without exactly six fields; a stage word outside `vertex fragment
task mesh compute`; a name that is not `[A-Za-z_][A-Za-z0-9_]*` or repeats; a number that is not
canonical unsigned decimal; a size of 0 for compute, task or mesh, or nonzero for vertex or
fragment; a byte count other than the bytes that remain (the payload has no trailing newline).

On D3D12 the rule writes `<name>.d3d12lib` in the same form: the magic
`rojorhi.d3d12.shaderlibrary`, a seventh field on each entry line holding that entry's DXIL byte
count, and `dxil <total>` in place of the `metallib` line, then each entry's signed DXIL container
in entry order. The threadgroup size is the one in the entry's own DXIL (the container's `PSV0`
part), because a shader may declare other `[numthreads]` under `ROJORHI_TARGET_HLSL`. Where the DXIL
does not tell it, the writer warns and takes the size of the entry's SPIR-V. A reader also checks
that the counts sum to `<total>`, that exactly `<total>` bytes remain and that each entry's slice
starts with `DXBC`; the writer refuses an unsigned container.

For Vulkan the rule writes `<name>.vklib` in the D3D12 form (the
[Android floor](#vulkan-on-the-android-floor) takes `<name>.sets.vklib`): the magic
`rojorhi.vulkan.shaderlibrary`, a seventh field on each entry line holding that entry's SPIR-V byte
count, and `spirv <total>` in place of the `dxil` line, then each entry's SPIR-V module in entry
order. The rule compiles each entry alone, as it does for DXIL: in a module of several entries the
pinned Slang, 2026.14.1, copies the draw index, a stage input the ABI module declares, into a
variable that only the first entry reading it fills, so a later entry that reads it reads an
undefined value. A reader also checks that the counts sum to `<total>` and that exactly `<total>`
bytes remain, that each count is a multiple of four, that each entry's slice starts with the bytes
`03 02 23 07`, SPIR-V's magic number in little-endian order, that the slice holds one
`OpEntryPoint`, with the entry line's name and its stage word's execution model (`Vertex`,
`Fragment`, `TaskEXT`, `MeshEXT`, `GLCompute`), and that for a compute, task or mesh entry it
holds a `LocalSize` execution mode for that entry point matching the entry line's size
(`LocalSizeId` counts as absent), else `DriverFailure` naming the line: Vulkan leaves a pipeline
that names any other entry undefined (VUID-VkPipelineShaderStageCreateInfo-pName-00707, Vulkan
1.4.368).

On every host the rule writes `<name>.nulllib`, the Null backend's library, text alone: the magic
`rojorhi.null.shaderlibrary`, `abi <N>` and one `entry <name> <stage>` line per entry point. A
compute entry's line also states its threadgroup size, `entry <name> compute <x> <y> <z>`, read
from the file's SPIR-V module, so it may differ from a `.d3d12lib`'s; a task or mesh entry's states
none. No stage is a number, so a line's last word says whether it states a size, whatever its name
holds: `entry a compute 1 2 3` is the compute entry `a` with that size. A reader takes
`entry <name> compute` without a size, the form before 1.4.0, and does not judge that entry under
[`VU-rojo-pipeline-0030`](06-pipelines-part2.md#computepipelinedesc) until the library is rebuilt;
from ABI value 4, which 1.4.3 brings, that form is malformed. A size that is not three canonical
numbers of at least 1 is `DriverFailure` naming the line. An earlier RojoRHI refuses a line with a
size. The line changes no ABI version.

A `.d3d12lib` or a `.nulllib` may carry, and a `.vklib` carries, one more header line, `drawid
<name> ...`, after its last entry line and before its payload line. It names the entries whose
compiled code may read the draw's identifier
([`rojoRHI::drawId`](05-shader-abi-part3.md#rojorhidrawid)); `drawid` alone says that none does. The
rule writes it from the compiled output of each vertex, task and mesh entry, never from the source:
an entry is named when its compiled code refers to the binding the identifier is read through. A
binding the compiler kept without a read names its entry on D3D12, which costs only the saving. A
`.vklib`'s line is decided by static use of `DrawIndex` in the entry's call tree, so it names no
mesh entry that does not read it, and a `.nulllib`'s line is the `.vklib`'s, as the Null backend
compiles no code. A `.metal4lib` carries no `drawid` line. Metal 4 takes the fact when it loads the
library, from the compiled library's reflection of each vertex, task and mesh entry: whether the
function uses the buffer binding at index 3. Where the library has no reflection, the entry is taken
to read the identifier. That is the code that runs: a module may take another path on one target, so
an entry's MSL can read the identifier where its SPIR-V does not. A fragment or compute entry that
reads the identifier fails the build, since `rojoRHI::drawId` may not be called there. That is
judged by static use of `DrawIndex` in the entry's SPIR-V module alone, which every host compiles,
so a library builds or fails alike on every host. A `.d3d12lib` or `.nulllib` without the line was
packaged before 1.1, and every vertex, task and mesh entry of it is taken to read the identifier, so
the line changes no ABI version. A
`.vklib` without the line is malformed: none predates 1.1, and that reading would refuse every
pipeline with a task stage on Vulkan. Malformed are a `drawid` line with no `entry` line before it,
a second `drawid` line, an `entry` line after it, and a name on it that repeats, is no entry of the
library or is a fragment or compute entry. The line changes nothing a shader reads. It is how the
Vulkan backend finds the mesh entry it refuses, and a
backend may leave out per-draw work that only the identifier needs for a pipeline none of whose
stages reads it. D3D12 leaves out none: its `b1` root constant is a slot of the root signature, and
D3D12 requires every slot to be set before a draw, whether or not a shader reads it.

A `.vklib` or a `.nulllib` may carry one further line, `vertexwrites <name> ...`: in a `.vklib`
between its `drawid` line and its `spirv` line, in a `.nulllib` after its `drawid` line. It names
the vertex entries that write, the ones a pipeline may not use where
[`Capabilities::vertexStageWrites`](02-device-part2.md#capabilities) is false
([pipelines](06-pipelines-part3.md#graphicspipelinedesc)). The rule reads the fact from the SPIR-V
module of each vertex entry, by static use in the entry's call tree: the entry is named when its
code stores, copies memory or performs an atomic through a pointer that is not to the invocation's
own storage (`Function`, `Private`, `Input`, `Output` or `Workgroup`), when it writes an image, and
when it uses a storage image in any way, a read or a size query included. A pointer whose storage
class cannot be told counts as written. A write that none of those instructions makes, as through
the pointer result of an extended instruction, is not seen. A reader takes the line without a name,
which names no entry; the rule writes none in that case, so such a library holds the bytes it held
before the line existed, and the line changes no ABI version. A library for Vulkan on the Android
floor is the exception: it always carries the line, without a name where no vertex entry is named,
and one without it is `ErrorCategory::DriverFailure`. Any other library without the line names no
entry: one packaged before the line passes the check, and on a device without vertex-stage writes an
entry of it that writes is undefined behaviour, which no tier detects. Malformed are a
`vertexwrites` line before the `drawid` line, a second one, an `entry` line after it, and a name on
it that repeats, is no entry of the library or is not a vertex entry. A `.d3d12lib` and a
`.metal4lib` carry no such line, since every D3D12 and Metal 4 device has vertex-stage writes.

A `.nulllib` may carry, and a library for Vulkan on the Android floor carries, a
`pointsize <name> ...` line too, after the `drawid` line, on either side of the `vertexwrites` line.
It names the vertex entries that store a point size, as a pipeline of `PrimitiveClass::Point` needs
on that floor ([pipelines](06-pipelines.md#primitiveclass)). The rule reads the fact from the SPIR-V
module of each vertex entry, by static use in the entry's call tree: the entry is named when its
code stores or copies memory to the `PointSize` built-in output, through its variable, through an
access chain into it or through the whole block that holds it. A declared output that nothing stores
to does not count. A store counts whatever its value: the pinned Slang stores every member of an
output struct, one the source never assigns included, so such an entry is named. Where a pointer to
the output goes to an instruction the rule does not follow, as a function argument or an extended
instruction's operand, the entry is named, with a warning. A reader takes the line without a name,
which names no entry. The rule writes none into a `.nulllib` in that case; a library for Vulkan on
the Android floor always carries the line, and one without it is `ErrorCategory::DriverFailure`. A
`.nulllib` without the line names no entry. Malformed are a `pointsize` line before the `drawid`
line, a second one, an `entry` line after it, and a name on it that repeats, is no entry of the
library or is not a vertex entry. A `.vklib` for the desktop floor carries no such line, and is
malformed with one; a `.d3d12lib` and a `.metal4lib` carry none. The line changes no ABI version.

A `.vklib` of either floor, a `.d3d12lib` or a `.nulllib` may carry a `float16 <name> ...` line,
since 1.4.1: after the `drawid` line, before or after either line above, and before the payload line
where there is one. It names, in entry order, the entries of any stage that a pipeline may not use
where [`Capabilities::float16`](02-device-part2.md#capabilities) is false: those whose compiled code
needs the device feature behind the bit
([16-bit floats](05-shader-abi-part5.md#16-bit-floating-point)). In a `.vklib` that is an entry
whose SPIR-V module declares the `Float16` capability, and a `.nulllib`'s line is the `.vklib`'s.
In a `.d3d12lib` it is an entry whose DXIL carries the native low precision flag, which an entry
that keeps 16-bit integer operations carries too. So one entry may be named in one library and not
in the other. The rule writes the line only where it names an entry, so any other library holds the
bytes it held before the line existed, and the line changes no ABI version. An earlier RojoRHI
refuses a library that has it. A reader takes the line without a name. A library without the line
names no entry, on the Android floor too, so an entry of it that needs the
feature passes the check. On a device without the feature such an entry is undefined behaviour on
Vulkan, which no tier detects; on D3D12 the pipeline's creation is expected to fail natively and
return an error (*unverified*: no such device has been seen). Malformed are a `float16` line before
the `drawid` line, a second one, an `entry` line after it, and a name on it that repeats or is no
entry of the library. A `.metal4lib` carries no such line, since every Metal 4 device computes in
`half`.

A `.vklib` of either floor or a `.nulllib` may carry a `waves <name>:<classes> ...` line, since
1.4.2: after the `drawid` line, before or after the `vertexwrites`, `pointsize` and `float16` lines,
and before the payload line where there is one. Each item names a compute entry, in entry order,
with one space between items, and `<classes>` is `ballot`, `arithmetic` or `ballot,arithmetic`, in
that order. An entry is named when its SPIR-V module, compiled alone, declares
`GroupNonUniformBallot` (64) for `ballot` or `GroupNonUniformArithmetic` (63) for `arithmetic`, the
classes a pipeline may not use where the device lacks them in compute ([wave
operations](05-shader-abi-part5.md#wave-operations)). An entry with only basic, vote, shuffle or
quad operations, and an entry of another stage, is not named. The rule writes the line only where it
names an entry, last of these lines after `float16`, so any other such library holds the bytes it
held before the line existed, and the line changes no ABI version. An earlier RojoRHI refuses a
library that has it. Packaging a `.vklib` fails on a compute entry that uses any wave operation, a
basic one included, in SPIR-V 1.6 or higher, because from 1.6 on Vulkan lets the wave size vary. The
Vulkan reader refuses a library whose `waves` line names an entry with such a module. A reader takes
the line with no item, and items in any order. A library without the line names no entry, on the
Android floor too, so an entry of it that needs a class passes the check; on a Vulkan device without
that class such an entry is undefined behaviour, which no tier detects. Malformed are a `waves` line
before the `drawid` line, a second one, an `entry` line after it, an empty item, an item without a
colon or with other classes, and a name that repeats, is no entry of the library or is not a compute
entry. A `.d3d12lib` and a `.metal4lib` carry no such line, and their readers refuse it.

Since 1.4.3 a `.metal4lib` carries a `noposition <name>` line for each vertex entry that returns
nothing, so it outputs no position, after the `entry` lines and before every `colorreads` line
([the line](05-shader-abi-part6.md#the-noposition-line)). A library of every kind also carries a
`colorreads` line for each fragment entry that reads a color attachment of its pass, after every
other header line ([the line](05-shader-abi-part5.md#the-colorreads-line)).

## Precise floating point

A target of the shader rule may name entry files in `slang.precise_files`, each as `add_files`
names it without `.slang`; the default is none. A name that is not an entry file of the target
fails the build before any compile. Every entry of a named file compiles with the flags below, and
every other file with the compilers' defaults, which may contract a multiply and an add into one
fused operation.

| Output | Flags | Effect |
|---|---|---|
| SPIR-V | Slang `-fp-mode precise` | arithmetic decorated `NoContraction` |
| MSL, HLSL | Slang `-fp-mode precise` | none in the text; the metallib and DXIL compiles decide |
| metallib | `-fno-fast-math -ffp-contract=off` | no fast-math optimization and no contraction |
| DXIL | Slang `-fp-mode precise`, DXC `-Gis` | strict IEEE: arithmetic without fast-math flags |

The flags keep a multiply followed by an add as two rounded operations; they do not make results
identical across targets. No output's time says which flags built it, so the rule records each
file's policy beside its outputs in `<name>.precision`: the target's full name, the compiler's path
and version, the `-I` directories in order, the Metal compiler's version with the target SDK's and
the minimum OS of the target where the Metal toolchain exists, whether DXIL is built, the SHA-256 of
any DXC found with Slang and of `Tools/shader_library.py`, `Tools/metal_readonly_buffers.py` and
`Tools/metal_wave_entries.py`, which shape a library's bytes, and the flags. A missing or different
policy removes every output of the file, which are rebuilt and the record rewritten once all
succeed; until then the record starts `pending`, which matches no policy, so a changed policy, or a
build that failed partway, never leaves outputs of two policies. Where DXIL is built, the record
also holds, for each entry, how its DXIL was compiled and that DXIL's SHA-256; an entry that no
longer matches its line has its DXIL and the `.d3d12lib` rebuilt, and no other output of the file.
The record also lists the outputs of the file, each before it is compiled, so the next build of the
target removes those of an entry or entry file that no longer exists and that no current file
writes. It leaves a file of that name that is newer than the record, since the record cannot tell
who wrote it: another producer, or a build interrupted between publishing an output and renewing the
record. Each compiler writes beside the outputs, in `.partial/`, and its output replaces the old one
only when the compile succeeds. Two entry files that would write one output name, as `Foo.slang`
with an entry `bar` beside `Foo.bar.slang` would for DXIL, fail the build before any compile.

The `[precision]` conformance case runs `AbiPrecise` on `(1 + 2^-23) * (1 - 2^-23) - 1`, which is 0
when the product is rounded and -2^-46 when it is fused, and passes on Metal 4. D3D12 builds the
precise DXIL, which WARP 1.0.13 runs exactly and WARP 1.0.21, the pinned software adapter,
runs fused. On WARP the case therefore accepts
either result and skips on the fused one; on any other adapter it requires the exact result, which
one GPU returned.

## Vulkan on the Android floor

Vulkan on the Android floor has no descriptor heap. The backend binds ordinary resources through set
0 and push constants, adding set 1 for a pipeline whose fragment entry reads a color attachment
([part 6](05-shader-abi-part6.md#color-attachment-reads-on-vulkan)). A shader declares none. The
module declares those bindings itself, in its `ROJORHI_TARGET_SPIRV_SETS` lowering, compiled without
`-capability spvDescriptorHeapEXT`. A Vulkan build takes these bindings with the build option
`rojorhi_vulkan_binding` set to `sets`; on a system other than Android such a build is a test
configuration that behaves as the Android floor does.

The set is set 0, made at device creation. Each binding is a runtime array in a shader, and its
array in the set has this length:

| Binding | Descriptor type | Length | Indexed by |
|---|---|---|---|
| 0 | `VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE` | `Limits::maxViews` | the `ViewIndex` of a `Sampled` view |
| 1 | `VK_DESCRIPTOR_TYPE_STORAGE_IMAGE` | `Limits::maxViews` | the `ViewIndex` of a `Storage` view |
| 2 | `VK_DESCRIPTOR_TYPE_SAMPLER` | `Limits::maxSamplers` | `SamplerIndex` |

A `ViewIndex` is the same element of both image arrays, and a view is written only into the array
its usage names. Each binding is update-after-bind, partially bound and update-unused-while-pending,
and visible to the vertex, fragment and compute stages. No buffer has a descriptor.

The root and the draw record are one push constant range of 20 bytes at offset 0, visible to the
same stages and set with `vkCmdPushConstants`:

| Offset | Bytes | Member |
|---|---|---|
| 0 | 8 | the root `Addr` |
| 8 | 8 | the draw record's `Addr` |
| 16 | 4 | the record stride, a `uint` |

Every non-reading pipeline uses one pipeline layout, of set 0 and this range. Where
`Capabilities::colorAttachmentRead` is true, the device has a second layout adding set 1 for
reading pipelines ([part 6](05-shader-abi-part6.md#color-attachment-reads-on-vulkan)). There is no
mesh or task stage (`Capabilities::meshTasks` is false).

The module marks every index into the three arrays `NonUniformResourceIndex`, whether or not the
shader calls [`rojoRHI::nonUniform`](05-shader-abi-part2.md#rojorhinonuniform), except the `view` of
`texture2DMS` and `texture2DMSArray`. That index is dynamically uniform under this lowering, and
`nonUniform` may not mark it: a divergent index there is undefined, and no layer reports it. Metal 4,
D3D12 and the descriptor heap are unchanged. A shader may test `ROJORHI_TARGET_SPIRV_SETS` to choose
its code for this lowering.

The shader rule checks each compiled module and fails the build where an access chain into one of the
arrays, or a value taken from it on the way to an image instruction, lacks the `NonUniform`
decoration, except into a multisample image, where the chain, such a value or the index fails when it
has it; where an image instruction takes a value the check cannot trace to such a chain; where a
resource has another set or binding, except an input attachment in set 1 as
[part 6](05-shader-abi-part6.md#color-attachment-reads-on-vulkan) permits; and where the module
declares the descriptor heap or the untyped pointer capability. The check sees a caller's mark on a
multisample index only where Slang
carries it into the module: passed directly, through a plain local or through an inlined helper, but
not through arithmetic, a branch or a helper that is not inlined.

The library kind is `<name>.sets.vklib`, in the `.vklib`'s form with the magic
`rojorhi.vulkan.sets.shaderlibrary` as its first line, and it always carries the `vertexwrites` and
`pointsize` lines ([packaged shader libraries](#packaged-shader-libraries)).
`Device::loadShaderLibrary` refuses each kind where the other binding is built, with
`ErrorCategory::DriverFailure`: a `.vklib` on the Android floor, and a `.sets.vklib` on the desktop
floor. Both kinds carry the one `ROJORHI_SHADER_ABI_VERSION`.
