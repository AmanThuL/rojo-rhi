# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.5.1

This part defines what a shader may do with the 16-bit floating-point type `half`, the wave
operations a compute entry may use, the `RojoRHI.slang` function that changes an unsigned 32-bit
word of a buffer atomically through an `Addr`, 32-bit integer atomics on group-shared memory, and
the function that reads a color attachment of the open render pass. The model, the layout rules and
the root block are in [part 1](05-shader-abi.md), and the `Addr` accessors in [part
2](05-shader-abi-part2.md). `atomicAdd` and `readColorAttachment` live in namespace `rojoRHI`; the
wave operations are the shading language's own and are written without one, and the group-shared
atomics are Slang's own `Atomic<T>` methods. Each entry states its requirements as normative prose,
because no tier can diagnose a shader's use of them.

## 16-bit floating point

Since 1.4.1 a shader may compute in Slang's `half` and its vectors and matrices, on a device whose
[`Capabilities::float16`](02-device-part2.md#capabilities) is true. A pipeline with an entry that
does is otherwise a valid-usage violation ([graphics](06-pipelines-part3.md#graphicspipelinedesc),
[compute](06-pipelines-part2.md#computepipelinedesc)). A program that also runs without the bit
compiles its shaders a second time with `float` in place of `half`, by a macro of its own.

**`half` is an IEEE 754 binary16 float on every backend, 2 bytes wherever it is stored.** A result
that depends on how an operation rounds is not portable. Where it may stand:

| Place | `half` |
|---|---|
| locals, parameters, return values | yes |
| group-shared memory | yes; each counts 2 bytes against `Limits::maxGroupSharedMemory` |
| what a shader loads or stores through an `Addr` | yes, in natural layout; the byte address stays a multiple of 4, so a lone `half` at an odd index is not addressable, and a `half2` or a struct of two is |
| the root block | no: its members are [32-bit](05-shader-abi.md#layout-rules) |
| stage inputs and outputs | not portable: a Vulkan library fails to build |

A 16-bit stage input or output, a `half` or a 16-bit integer, needs a Vulkan feature that no floor
enables. So the packaging of a `.vklib` of either floor fails where an entry's SPIR-V module
declares `StorageInputOutput16`, and names the entry. No other library is refused: with another
backend configured, the xmake build leaves the Vulkan library out with a warning and builds the
others. Pass a `float` or a `uint`.

`packHalf2x16` and `unpackHalf2x16ToFloat` convert between two `float` values and one `uint`, and
need no bit. `f32tof16` and `f16tof32` need it on Vulkan, where the module they compile to declares
the `Float16` capability, and not on D3D12, so a portable program takes the first two.

**On D3D12 a 16-bit integer needs `Capabilities::float16` too, despite the bit's name,** where a
shader loads or stores it, holds it in group-shared memory, passes it between stages, gives it to a
wave operation, or computes and stores it at 16 bits: one device feature governs native 16-bit floats
and integers alike. On Metal 4 and Vulkan, 16-bit integers in memory and in arithmetic need no bit.
DXC may widen 16-bit arithmetic between 32-bit loads and stores, which then needs nothing, and a
program does not rely on that. No D3D12 device without the feature has been seen, so the refusal of a
pipeline there is *unverified*; the rule is tested on the Null backend with the bit forced off.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Arithmetic | `half` | `half` with DXC's native 16-bit types, which need `Native16BitShaderOpsSupported` | `OpTypeFloat 16` under the `Float16` capability, with the `shaderFloat16` feature |
| Load and store | `device` pointer (*unverified*) | raw buffer access of 16-bit elements | `PhysicalStorageBuffer` pointer, with the `storageBuffer16BitAccess` feature both floors require |

## Wave operations

Since 1.4.2 a compute entry may use seven of the shading language's wave operations. `T` is a 32-bit
integer or float, or a vector of them:

| Operation | Class | Takes | Returns |
|---|---|---|---|
| `WaveGetLaneCount` | basic | nothing | `uint` |
| `WaveGetLaneIndex` | basic | nothing | `uint` |
| `WaveIsFirstLane` | basic | nothing | `bool` |
| `WaveReadLaneFirst` | ballot | `T` | `T` |
| `WaveActiveCountBits` | ballot | `bool` | `uint` |
| `WaveActiveSum` | arithmetic | `T` | `T` |
| `WavePrefixSum` | arithmetic | `T` | `T` |

The three basic operations need no capability bit.
[`Capabilities::waveOps`](02-device-part2.md#capabilities) is true where the device has both other
classes, and a program uses their operations only there. The rule is narrower: a pipeline breaks
`VU-rojo-pipeline-0034` ([compute](06-pipelines-part2.md#computepipelinedesc)) only where its entry
needs a class that the device lacks, so a device with one class takes an entry that needs that one,
which no field reports. `WavePrefixCountBits` is not one of the seven; the portable form is
`WavePrefixSum` of a `uint` that is 1 or 0.

At a point that every thread of the group reaches by the same path (the entry's start, or a later
statement outside every branch and loop with no early return before it), every thread of a wave that
the dispatch runs takes part in the operation, and two operations at such points see the same
threads. A group barrier does not change this. Participation is not promised inside a branch or loop
that only some threads take, or after one in which threads returned early. A program that needs an
operation there keeps the whole group on one path and passes the condition to the operation as a
value.

No backend promises a relation between a thread's index and its wave or lane. No backend promises
that a wave is full: it may hold fewer threads than its size. D3D12 does not promise one wave size
for a whole dispatch. A float sum's rounding depends on the order, which is not promised.

On Vulkan, [`Limits::minWaveSize` and `maxWaveSize`](15-formats-and-limits-part2.md#limits) bound a
wave only in a library that the shader rule of this version packaged, because that rule refuses a
compute entry that uses a wave operation at SPIR-V 1.6 or higher. An older library with wave
operations is loaded unchecked there: rebuild it.

On D3D12 the shader rule compiles a compute entry that uses a wave operation with DXC's optimizer
off. With it on, DXC (v1.9.2607 and v1.9.2609) copies an operation that stands between two branches
on one value into both arms of the first, where each arm's threads take part alone. The driver still
optimizes the entry; the cost is not measured. A library that an earlier rule built is loaded
unchecked there too: rebuild it.

A required wave size, full waves on request, quad and shuffle operations, stages other than compute,
16-bit types (which on Vulkan need a feature the backend does not enable) and any other wave
operation are not part of this version. The shader build refuses them only in a compute entry at
SPIR-V 1.6 or higher, as it refuses the seven.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Participation | by inference; the specification does not state it | by inference; the specification does not state it | stated, by uniform control flow over the workgroup |

## Atomics

`atomicAdd` came with API version 1.0 and is still the only atomic operation on device memory
(through an `Addr`). The reference published with 1.1.0 also described six more, a minimum, a
maximum, a bitwise and, a bitwise or, an exchange and a weak compare-and-exchange, as since 1.1.0.
No release has had them: the module never defined them, and this version's reference no longer
describes them.

An atomic operation on a texture is not part of this version either. The shading language's own
interlocked functions can compile when given an element of an `rwTexture*` form, and what they do
is outside this reference: where the SPIR-V lowering compiles one, it yields a module that SPIR-V
validation rejects, because the module's writable textures carry no format, and no backend is
tested with one. Count through an `Addr` with `atomicAdd`.

A 64-bit atomic maximum is not part of this version. It would be a capability bit:
Metal has it only on some Apple silicon GPUs
and only as a function that returns nothing, and D3D12 only behind a device option for resources
reached through the descriptor heap. A bit is admitted when a consumer needs it, and none does yet.

### `rojoRHI::atomicAdd`

```slang
uint atomicAdd(Addr base, uint index, uint value);
```

Atomically adds `value` to the unsigned 32-bit word at byte address `base + index * 4` and returns
its original value. Addition wraps modulo 2^32. Concurrent atomic additions to the same word form
indivisible read-modify-write operations; each returns the word immediately before its own addition.

Memory semantics are relaxed: this provides atomicity only at that location, with no implicit fence,
ordering or publication of other locations, or synchronization between workgroups. The caller retains
barriers from initialization to the atomic dispatch and from that dispatch to a read, copy or later
dispatch (see [synchronization](09-synchronization.md)). Declare the atomic target at its shader stage
with `Access::ShaderWrite`, which includes atomics; no additional `ShaderRead` access is required.

Requirements: `base` is not the null address and names a buffer created with
`BufferUsage::ShaderWrite` that is alive when the operation executes; the four target bytes lie
inside that buffer; their byte address is a multiple of 4; and `base` is dynamically uniform across
the wave or passed directly through `rojoRHI::nonUniform`. Ordinary reads or writes to the word do
not race with atomic additions.

The helper adds no binding and changes neither the `Addr` encoding nor any existing built-in's
bytes or value, so it does not bump `ROJORHI_SHADER_ABI_VERSION`.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_fetch_add_explicit` through `atomic_uint device*`, `memory_order_relaxed`. The cast from a plain `device` pointer to `atomic_uint device*` is observed to work and is not documented by Apple | `RWByteAddressBuffer` from `ResourceDescriptorHeap[NonUniformResourceIndex(index + 1)]`, then `InterlockedAdd` at the byte offset, returning the original uint | `OpAtomicIAdd` through a `PhysicalStorageBuffer` uint pointer, Device scope and relaxed memory semantics; compile-checked oracle |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |

### Group-shared atomics

Since 1.4.2, 32-bit integer atomics on group-shared memory work on every backend and floor, for
`Atomic<uint>` and `Atomic<int>` declared `groupshared`, both scalars and array elements. The
seven read-modify-write operations `add`, `or`, `and`, `xor`, `min`, `max` and `exchange` are
individually atomic under concurrent access within a threadgroup.

Concurrent read-modify-write operations on one word form a single total order. Each returns the
word immediately before its own modification, including when `min` or `max` leaves the word
unchanged. `add` wraps modulo 2^32 in two's-complement arithmetic; `min` and `max` compare signed
for `int` and unsigned for `uint`.

`load` and `store` are covered only for non-racing accesses in synchronized phases (for example,
single-writer initialization or post-barrier readback), not for concurrent reads or writes racing
with another access to the same word. On D3D12, Slang lowers them to ordinary reads and writes.

Initialize every word before use, and synchronize with `GroupMemoryBarrierWithGroupSync` before
conflicting accesses or before reusing the memory for another phase.

Memory semantics are relaxed with no implicit fence: the read-modify-write operations provide
atomicity only at their target word and neither order nor publish accesses to any other location.
Publishing writes to other group-shared locations, or making ordinary group-shared writes visible to
other threads in the group, requires `GroupMemoryBarrierWithGroupSync`.

`compareExchange` is not covered: on Metal 4 the pinned Slang lowers it to Metal's weak exchange
and drops whether it stored, so a caller cannot tell a failed exchange from a successful one. It
compiles, and nothing is refused. For a claim, use `exchange` or `add` and test the value returned.

`Atomic<uint>` and `Atomic<int>` are the only spelling this reference names. `InterlockedAdd` and
its kin on a plain `groupshared` variable are not covered: they compile, and nothing refuses them.
64-bit atomics and `Atomic<T>` struct members are not covered.

No binding is added, and `ROJORHI_SHADER_ABI_VERSION` does not move.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `threadgroup` `atomic<uint>` and `atomic<int>` with the `atomic_*_explicit` functions, `memory_order_relaxed` | `groupshared` `uint` and `int` with the `Interlocked*` functions, and plain reads and writes for `load` and `store` | `OpAtomic*` on a `Workgroup` pointer, Device scope and relaxed semantics; no feature beyond the floors' own is needed (VUID-StandaloneSpirv-None-04686, Vulkan 1.4.368) |
| Cost | native | native | native |

## Color attachment reads

### The `colorreads` line

Since 1.4.3 a library of every kind, a `.metal4lib` included, carries one `colorreads <name> <mask>`
line for each fragment entry that reads a color attachment of its pass
([`rojoRHI::readColorAttachment`](#rojorhireadcolorattachment)), after every
other header line and before its payload line, at the end of a `.nulllib`. Bit `i` of `<mask>` is
set when the entry reads attachment `i`, so the mask is a canonical decimal number from 1 to 15, and
an entry without a line reads none. The rule reads the mask from the Metal Shading Language that
the compiler writes for the entry on every host: bit `i` is set where the fragment function takes
a `[[color(i)]]` input. So one entry has one mask in every container, and a call counts as a read
whether or not its result is used: Metal 4 needs the attachment for such a call, and the SPIR-V
form drops it, so on Vulkan the mask may name an attachment that the module does not read. Whether
a call that can never run counts is the compiler's to say, and the line records its answer. A
`.d3d12lib` carries the line too, though the compiled stub keeps no trace of the read, so that a
pipeline from such an entry breaks `VU-rojo-pipeline-0035` there. The line is how
`createPipeline` and the checks of a draw learn what a fragment entry reads
([pipelines](06-pipelines-part3.md#graphicspipelinedesc),
[render passes](07-command-recording-part4.md#commandlistcolorreadbarrier)), on Metal 4 too, where
a missing `colorReadBarrier` still draws the right pixels. Malformed, and
`ErrorCategory::DriverFailure` naming the line, are a `colorreads` line whose name repeats, is no
entry of the library or is not a fragment entry, a mask outside 1 to 15, and a header line other
than `colorreads` or the payload line after it. The line came with ABI value 4, so a reader of an
earlier release never meets it: that reader refuses the library first, with `ShaderAbiMismatch`.

### `rojoRHI::readColorAttachment`

```slang
// Index: a compile-time constant below 4; fragment stage only; since 1.4.3
float4 readColorAttachment<let Index : uint>();
```

Returns what color attachment `Index` of the open render pass holds at the fragment's own pixel:
what the pass's load or clear and its earlier draws wrote there, in the order
[`CommandList::colorReadBarrier`](07-command-recording-part4.md#commandlistcolorreadbarrier)
states. `Index` is the attachment's index in `RenderPassDesc::colors`, with no remapping, and the
module refuses an index of 4 or above at compile time. The function takes no coordinate, because a
fragment reads no pixel but its own. A shader calls it as `rojoRHI::readColorAttachment<0>()`.

The value is converted as a sampled read of the format converts it: the color channels of an sRGB
format are linear, and a channel the format lacks reads as 0 for green and blue and as 1 for alpha.
A shader may rely on this, and a conformance case checks it for every format a pass may read. It
passes on Metal 4 (Apple M4 Pro) and on Vulkan (NVIDIA GeForce RTX 3080 Ti, driver 621.14, under the
validation layer, with the desktop bindings and with the Android floor's); no other GPU and no phone
has run it. The Metal Shading Language Specification does not state the value of a missing channel,
so on Metal 4 the rule rests on that run.

Requirements: the calling entry is a fragment entry, and a call from another stage is undefined
(Slang refuses it for vertex and compute entries on Metal and SPIR-V; *unverified* on HLSL, where
the stub does not refuse by itself). The pass, the pipeline and the texture
meet the rules of
[render passes](07-command-recording-part4.md#reading-a-color-attachment-in-its-pass), which the
Debug tier checks from the library's `colorreads` line
([part 4](05-shader-abi-part4.md#packaged-shader-libraries)): the attachment has `readInPass` and a
float-class format, and the entry's pipeline writes no channel of it, so a draw never reads an
attachment it writes. A pixel that `LoadOp::DontCare` left unwritten, and that no draw has written
since, reads as an undefined value.

The function is inlined into the fragment entry. The module marks it `[ForceInline]`, and a
consumer's own helper that calls it carries `[ForceInline]` too: on Metal the read is an input of
the fragment function, and Slang refuses a helper that is not inlined when it writes MSL while
taking it for SPIR-V, so only the MSL half of a build reports it. Under HLSL the
function is a stub that returns zero. It is not a compile error there, because the shader rule
emits HLSL for every entry file on every host, so an error would break the build of every file
that calls the function, on every host. D3D12 reports `Capabilities::colorAttachmentRead` false,
so no valid program creates a pipeline from such an entry there
([`VU-rojo-pipeline-0035`](06-pipelines-part3.md#graphicspipelinedesc)).

The function adds bindings on Vulkan, which moved `ROJORHI_SHADER_ABI_VERSION` to 4
([part 1](05-shader-abi.md#rojorhi_shader_abi_version)).

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | a `[[color(Index)]]` input of the fragment function, "the input value read from a color attachment" (Metal Shading Language Specification, 5.2.3.4); the entry need not declare an output for that attachment | a stub that returns zero; the read is unavailable | `OpImageRead` of the module's `SubpassInput<float4>` for that index, an input attachment at set 1, binding `Index`, with input attachment index `Index` ([part 6](05-shader-abi-part6.md#color-attachment-reads-on-vulkan)); a module holds only the indices its entry reads |
| Cost | native | impossible | native |
