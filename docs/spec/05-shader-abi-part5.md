# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.1.0

This part defines the `RojoRHI.slang` functions that change an unsigned 32-bit word of a buffer
atomically through an `Addr`. The model, the layout rules and the root block are in
[part 1](05-shader-abi.md), and the `Addr` accessors in [part 2](05-shader-abi-part2.md). Every
function lives in namespace `rojoRHI`. Each entry states its requirements as normative prose,
because no tier can diagnose a shader's use of them.

## Atomics

`atomicAdd` came with API version 1.0; the six functions after it are since 1.1.0. Each of the six
acts on the word at byte address `base + index * 4`, as `atomicAdd` does, and takes `atomicAdd`'s
requirements, its relaxed memory semantics and its access declaration without change: the word is
4-byte aligned inside a live `BufferUsage::ShaderWrite` buffer, `base` is dynamically uniform or
passed through `rojoRHI::nonUniform`, the target is declared `Access::ShaderWrite` at its stage,
and no ordinary read or write of the word races with an atomic one. Atomic operations of any of the
seven kinds on one word are indivisible with respect to each other. None adds a binding or changes
the `Addr` encoding or an existing built-in, so `ROJORHI_SHADER_ABI_VERSION` stays at 3. The pinned
Slang, 2026.14.1, compiles the six to the MSL, SPIR-V and HLSL their mapping rows name; their DXIL
and their behaviour on a GPU are *unverified* until the ABI cases and the `[conformance][atomic]`
cases run.

A 64-bit atomic maximum is not part of this version. It would be a capability bit
(ADR 0033): Metal has it only on some Apple silicon GPUs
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

### `rojoRHI::atomicMin`

```slang
uint atomicMin(Addr base, uint index, uint value);
```

Atomically replaces the word with the smaller of the word and `value`, compared as unsigned
integers, and returns the word's original value.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_fetch_min_explicit` through `atomic_uint device*`, `memory_order_relaxed` | `InterlockedMin` on the `RWByteAddressBuffer` at the byte offset, returning the original uint | `OpAtomicUMin` through a `PhysicalStorageBuffer` uint pointer |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |

### `rojoRHI::atomicMax`

```slang
uint atomicMax(Addr base, uint index, uint value);
```

Atomically replaces the word with the larger of the word and `value`, compared as unsigned
integers, and returns the word's original value.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_fetch_max_explicit`, as `atomicMin` | `InterlockedMax`, as `atomicMin` | `OpAtomicUMax` |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |

### `rojoRHI::atomicAnd`

```slang
uint atomicAnd(Addr base, uint index, uint value);
```

Atomically replaces the word with its bitwise AND with `value` and returns the word's original
value.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_fetch_and_explicit`, as `atomicMin` | `InterlockedAnd`, as `atomicMin` | `OpAtomicAnd` |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |

### `rojoRHI::atomicOr`

```slang
uint atomicOr(Addr base, uint index, uint value);
```

Atomically replaces the word with its bitwise OR with `value` and returns the word's original value.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_fetch_or_explicit`, as `atomicMin` | `InterlockedOr`, as `atomicMin` | `OpAtomicOr` |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |

### `rojoRHI::atomicExchange`

```slang
uint atomicExchange(Addr base, uint index, uint value);
```

Atomically replaces the word with `value` and returns the word's original value.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_exchange_explicit`, as `atomicMin` | `InterlockedExchange`, as `atomicMin` | `OpAtomicExchange` |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |

### `rojoRHI::atomicCompareExchangeWeak`

```slang
bool atomicCompareExchangeWeak(Addr base, uint index, uint compare, uint value,
                               out uint original);
```

Atomically compares the word with `compare` and, where they are equal, may replace it with
`value`. It returns true when it stored `value`, and `original` receives the word as the operation
read it. This is the weak form: it may return false and store nothing although the word equals
`compare`, in which case `original` equals `compare`. Metal has no other form, and D3D12 and Vulkan
never fail that way. A caller that must store calls it in a loop until it returns true or
`original` differs from `compare`.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `atomic_compare_exchange_weak_explicit` through `atomic_uint device*`, `memory_order_relaxed` for success and failure, its expected value `original`, called from the module's own `__intrinsic_asm` helper: Slang's `InterlockedCompareExchange` discards the call's result on Metal and would report a store after a spurious failure | `InterlockedCompareExchange` on the `RWByteAddressBuffer`; true when the original uint equals `compare` | `OpAtomicCompareExchange`, relaxed for equal and unequal; true when the result equals `compare` |
| Cost | native | costly: one raw-UAV descriptor fetch per base, as for store | native |
