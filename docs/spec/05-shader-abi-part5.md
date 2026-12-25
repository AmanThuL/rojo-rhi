# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.4.0

This part defines the `RojoRHI.slang` function that changes an unsigned 32-bit word of a buffer
atomically through an `Addr`. The model, the layout rules and the root block are in
[part 1](05-shader-abi.md), and the `Addr` accessors in [part 2](05-shader-abi-part2.md). Every
function lives in namespace `rojoRHI`. Each entry states its requirements as normative prose,
because no tier can diagnose a shader's use of them.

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
