# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.1.0
**Entries**: none

This part defines the shader libraries the xmake shader rule packages and its per-file
floating-point policy; [part 1](05-shader-abi.md#shader-build-abi-version-and-slang-upgrades)
describes the rule, and parts [2](05-shader-abi-part2.md) and [3](05-shader-abi-part3.md) define the
module's functions. It adds no entry to the interface.

## Packaged shader libraries

On Metal the rule packages each metallib into a RojoRHI shader library, `<name>.metal4lib`. Its
text header, one LF-ended line each, holds the magic `rojorhi.metal4.shaderlibrary`,
`abi <N>` with the value of `ROJORHI_SHADER_ABI_VERSION`, one `entry <name> <stage> <x> <y> <z>`
line per entry point and `metallib <bytes>`; exactly that many metallib bytes follow, to the end of
the file. The threadgroup size is the entry's `[numthreads]` as the compiler resolved it (`0 0 0`
for vertex and fragment); the rule carries it because no size reaches a metallib. An entry point
named `main` fails the build, because MSL renames it. The metallib targets macOS 26 (ADR 0010).
`Device::loadShaderLibrary` (see [pipelines](06-pipelines.md)) checks the stamp.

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
in entry order. A reader also checks that the counts sum to `<total>`, that exactly `<total>` bytes
remain and that each entry's slice starts with `DXBC`; the writer refuses an unsigned container.

For Vulkan the rule writes `<name>.vklib` in the D3D12 form: the magic
`rojorhi.vulkan.shaderlibrary`, a seventh field on each entry line holding that entry's SPIR-V byte
count, and `spirv <total>` in place of the `dxil` line, then each entry's SPIR-V module in entry
order. The rule compiles each entry alone, as it does for DXIL: in a module of several entries the
pinned Slang, 2026.14.1, copies the draw index, a stage input the ABI module declares, into a
variable that only the first entry reading it fills, so a later entry that reads it reads an
undefined value. A reader also checks that the counts sum to `<total>` and that exactly `<total>`
bytes remain, that each count is a multiple of four, that each entry's slice starts with the bytes
`03 02 23 07`, SPIR-V's magic number in little-endian order, and that the slice holds one
`OpEntryPoint`, with the entry line's name and its stage word's execution model (`Vertex`,
`Fragment`, `TaskEXT`, `MeshEXT`, `GLCompute`), else `DriverFailure` naming the line: Vulkan leaves
a pipeline that names any other entry undefined (VUID-VkPipelineShaderStageCreateInfo-pName-00707,
Vulkan 1.4.368;
ADR 0052).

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
the line changes no ABI version (ADR 0045). A
`.vklib` without the line is malformed: none predates 1.1, and that reading would refuse every
pipeline with a task stage on Vulkan. Malformed are a `drawid` line with no `entry` line before it,
a second `drawid` line, an `entry` line after it, and a name on it that repeats, is no entry of the
library or is a fragment or compute entry. The line changes nothing a shader reads. It is how the
Vulkan backend finds the mesh entry that
ADR 0051 has it refuse, and a
backend may leave out per-draw work that only the identifier needs for a pipeline none of whose
stages reads it. D3D12 leaves out none: its `b1` root constant is a slot of the root signature, and
D3D12 requires every slot to be set before a draw, whether or not a shader reads it.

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
and version, the `-I` directories in order and the flags. A missing or different record removes
every output of the file, which are rebuilt and the record rewritten once all succeed; until then
the record starts `pending`, which matches no policy, so a changed policy, or a build that failed
partway, never leaves outputs of two policies. The record also lists the outputs of the file, each
before it is compiled, so the next build of the target removes those of an entry or entry file that
no longer exists and that no current file writes. It leaves a file of that name that is newer than
the record, since only another producer can have written one. Each compiler writes beside the
outputs, in `.partial/`, and its output replaces the old one only when the compile succeeds. Two
entry files that would write one output name, as `Foo.slang` with an entry `bar` beside
`Foo.bar.slang` would for DXIL, fail the build before any compile.

The `[precision]` conformance case runs `AbiPrecise` on `(1 + 2^-23) * (1 - 2^-23) - 1`, which is 0
when the product is rounded and -2^-46 when it is fused, and passes on Metal 4. D3D12 builds the
precise DXIL, which WARP 1.0.13 runs exactly and WARP 1.0.21, the pinned software adapter, runs
fused (evidence). On WARP the case therefore
accepts either result and skips on the fused one; the exact result waits for a hardware adapter
(the hardware run).
