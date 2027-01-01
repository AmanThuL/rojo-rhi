# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.6.0

This part defines the sampler fetch, the vertex-stage input struct and the built-ins that give
the draw's vertex, instance and draw identifiers one definition on every target. The model, the
layout rules and the root block are in [part 1](05-shader-abi.md); the `Addr` accessors, texture
fetches and divergence markers are in [part 2](05-shader-abi-part2.md). Every function lives in
namespace `rojoRHI`. Each entry states its requirements as normative prose, because no tier can
diagnose a shader's use of them (see [part 1](05-shader-abi.md#model)).

The D3D12 lowerings below are verified on WARP and
on one GPU: the draw, indirect, mesh and graphics
ABI conformance cases ran them on both.

## Samplers

### `rojoRHI::sampler`

```slang
SamplerState           sampler(uint index);             // `index` is a SamplerIndex
SamplerComparisonState comparisonSampler(uint index);
```

Returns the sampler stored in slot `index` of the global sampler heap: `sampler` for filtering
samplers and `comparisonSampler` for samplers with a comparison function, used by depth
comparisons such as `SampleCmp`.

Requirements: `index` is a slot filled by `Device::createSampler` or `Device::writeSampler` that is
not destroyed or released before the access executes; the sampler in the slot has a comparison
function exactly when it is read through `comparisonSampler`, which is used only for depth
comparisons; and `index` is dynamically uniform across the wave or marked with
`rojoRHI::nonUniform`.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | sampler ID read from the ID table at `buffer(2)`, as for textures | `SamplerDescriptorHeap[index]` | the sampler heap, indexed at the sampler descriptor's stride; on the Android floor, the descriptor set's sampler array |
| Cost | cheap: one extra 8-byte load, measured under 0.4% against a `constexpr` sampler in a fetch-only kernel | native | native |

## Built-ins

Built-ins are wrapped because their meaning differs: D3D12's `SV_InstanceID` excludes the base
instance, and the Metal lowering of the instance index changed meaning across Slang releases. Each
wrapper has one definition on every target: `rojoRHI::vertexIndex` excludes the first vertex and
base vertex, and `rojoRHI::instanceIndex` is zero-based. No base value travels through a root
constant, which `ExecuteIndirect` could not supply per draw; a shader that needs a base adds it
from its root or its record.
Per-draw data in an indirect draw comes through `rojoRHI::drawId`.
The point size a vertex entry point writes is not wrapped; [pipelines](06-pipelines.md#primitiveclass)
says what a point's size is with the write and without it.

### `rojoRHI::VertexIds`

```slang
struct VertexIds;   // fields internal to RojoRHI.slang
```

The vertex-stage system values the vertex built-ins read. A vertex entry point takes it as a
parameter and passes it to `rojoRHI::vertexIndex`, `rojoRHI::instanceIndex` and
`rojoRHI::drawId`; its fields are not part of the interface. It is a struct rather than module
globals because on Metal `[[base_instance]]` is reachable only as an entry-point parameter: a
global system-value input lands in `[[stage_in]]` when the vertex shader has varyings, and the
Metal compiler rejects that (Slang `v2026.14.1`). It carries the vertex ID, the instance ID and,
except on D3D12, the base vertex and base instance; `SV_StartVertexLocation` and
`SV_StartInstanceLocation` need Shader Model 6.8, above the 6.6 hardware floor.

Requirements: the vertex entry point takes exactly one `VertexIds` parameter, unmodified.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `[[vertex_id]]`, `[[base_vertex]]`, `[[instance_id]]` and `[[base_instance]]` entry parameters | `SV_VertexID` and `SV_InstanceID`; no base instance or base vertex | `SV_VulkanVertexID`, `SV_VulkanInstanceID`, `SV_StartVertexLocation` and `SV_StartInstanceLocation`, the raw `VertexIndex`, `InstanceIndex`, `BaseVertex` and `BaseInstance`, because Slang's plain `SV_VertexID` and `SV_InstanceID` already subtract the bases there |
| Cost | native | native: unverified | native |

### `rojoRHI::vertexIndex`

```slang
uint vertexIndex(VertexIds ids);
```

Returns the zero-based index of the current vertex: `i` for a non-indexed draw and the
index-buffer value alone for an indexed one, direct or indirect. `firstVertex` and `baseVertex` are
not included. A shader that needs the base adds `firstVertex` or `baseVertex` from its root block in
a direct draw, or from the per-draw record it finds through `rojoRHI::drawId` in an indirect one.
D3D12's `SV_VertexID` excludes both and its start-vertex system value needs Shader Model 6.8.

Requirements: `ids` is the unmodified `VertexIds` parameter of a vertex entry point.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `[[vertex_id]]` minus `[[base_vertex]]` | `SV_VertexID`, which excludes the base vertex; verified on WARP and on one GPU | the raw `VertexIndex` minus `BaseVertex`, subtracted once |
| Cost | cheap: one subtract | native: verified on WARP and on one GPU | cheap: one subtract |

### `rojoRHI::instanceIndex`

```slang
uint instanceIndex(VertexIds ids);
```

Returns the zero-based index of the current instance within its draw, excluding `firstInstance`,
for every draw, direct or indirect. A shader that needs the absolute instance adds a value it
carries in its own data.

Requirements: `ids` is the unmodified `VertexIds` parameter of a vertex entry point.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `[[instance_id]]` minus `[[base_instance]]` | `SV_InstanceID`, which excludes the base instance | the raw `InstanceIndex` minus `BaseInstance`, subtracted once |
| Cost | cheap: one subtract | native | cheap: one subtract |

### `rojoRHI::drawId`

```slang
uint drawId(VertexIds ids);   // vertex stage
uint drawId();                // task and mesh stages
```

Returns the draw identifier: the leading `uint32` of the current record of an indirect draw (see
[GPU-driven rendering](08-gpu-driven.md)), and 0 for a direct draw. One root serves a whole
indirect batch, so a shader uses the identifier to find its own per-draw data. A fragment shader
that needs it receives it as a flat interpolant from the stage before.

Requirements: the call is made from a vertex, task or mesh entry point, and a vertex entry point
passes its unmodified `VertexIds` parameter.

**Deprecated: the call in a mesh stage of a pipeline that has a task stage.** Vulkan forbids such a
mesh entry to read the draw index (VUID-VkGraphicsPipelineCreateInfo-pStages-09631, Vulkan 1.4.368).
The call keeps its meaning there on Metal 4 and D3D12 through 1.x; on Vulkan
`Device::createPipeline` returns `ErrorCategory::Unsupported` for the pipeline, naming the portable
form: the task entry calls `drawId()` and passes the value in its payload. A mesh stage with no task
stage is unaffected.

A mesh stage passes user data to a fragment stage per vertex: in scalar or vector members, declared
on a struct that no fragment entry of the same file takes as its input, each under a user semantic
that ends in no digit. `USERID` is portable where `TEXCOORD0` is not. In MSL, Slang writes no user
semantic on the mesh side for a member of struct type, nor for any member of a struct that a
fragment entry compiled with the mesh entry also takes, and the pinned Slang, 2026.14.1, writes a
semantic that ends in a digit differently on the two sides. Metal 4 refuses the pipeline in each
case. The shader rule warns of each on every host, naming the entry, the member and the fix, and
does not fail the build: a minor release keeps a shader compiling.
A per-primitive output is not part of
the ABI, since Vulkan needs a decoration on the fragment input, and no spelling tried makes that
Slang emit it.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | every stage: the backend binds the record's address at `buffer(3)` for the draw, inside the indirect command buffer for a counted batch, and the shader loads offset 0; a direct draw binds the device's zero record, four zero bytes a list's argument table holds from its creation, only when the table holds another record, which an indirect draw of this or an earlier recording of the list leaves there | root constant read from record offset 0 by the `ExecuteIndirect` command signature, or written as 0 by a direct draw when the list does not hold 0 there, which it does not after acquisition or a graphics root-signature set; after an indirect draw it holds 0, which the runtime leaves there after `ExecuteIndirect` whatever the count | the backend sets the records' base address and stride as push data (push constants on the Android floor), and the shader loads offset 0 of record `DrawIndex`; a direct draw sets a zero record, and `DrawIndex` is 0; a mesh entry under a task stage may not read `DrawIndex` |
| Cost | cheap: one load | native: unverified | cheap: one load |
