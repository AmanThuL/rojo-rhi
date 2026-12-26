# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.4.1

This part defines what a shader may do with the 16-bit floating-point type `half`, and the
`RojoRHI.slang` function that changes an unsigned 32-bit word of a buffer atomically through an
`Addr`. The model, the layout rules and the root block are in
[part 1](05-shader-abi.md), and the `Addr` accessors in [part 2](05-shader-abi-part2.md). Every
function lives in namespace `rojoRHI`. Each entry states its requirements as normative prose,
because no tier can diagnose a shader's use of them.

## 16-bit floating point

Since 1.4.1 a shader may compute in Slang's `half` and its vectors and matrices, on a device whose
[`Capabilities::float16`](02-device.md#capabilities) is true. A pipeline with an entry that does is
otherwise a valid-usage violation ([graphics](06-pipelines.md#graphicspipelinedesc),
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
Wave operations on 16-bit types are not covered by this reference: the shader build does not refuse
them, and on Vulkan they need a feature that the backend does not enable.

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

## Atomics

`atomicAdd` came with API version 1.0 and is the only atomic operation of this version. The
reference published with 1.1.0 also described six more, a minimum, a maximum, a bitwise and, a
bitwise or, an exchange and a weak compare-and-exchange, as since 1.1.0. No release has had them:
the module never defined them, and this version's reference no longer describes them.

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
| Lowering | `atomic_fetch_add_explicit` through `atomic_uint device*`, `memory_order_relaxed` | `RWByteAddressBuffer` from `ResourceDescriptorHeap[NonUniformResourceIndex(index + 1)]`, then `InterlockedAdd` at the byte offset, returning the original uint | `OpAtomicIAdd` through a `PhysicalStorageBuffer` uint pointer, Device scope and relaxed memory semantics; compile-checked oracle |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |
