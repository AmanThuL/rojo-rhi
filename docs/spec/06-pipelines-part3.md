# 06. Pipelines: the graphics pipeline

**Status**: Accepted
**API version**: 1.5.2

This part of the pipelines chapter ([pipelines](06-pipelines.md)) defines the descriptor of a
graphics pipeline. The state types it holds are in part 1, and `Device::createPipeline`, which
takes it, in [part 2](06-pipelines-part2.md#devicecreatepipeline). Notation and cost classes follow
[conventions](00-conventions.md).

### `GraphicsPipelineDesc`

```cpp
struct GraphicsPipelineDesc {
    ShaderEntry vertex;                       // or task and mesh entries
    ShaderEntry task, mesh;
    ShaderEntry fragment;                     // absent for depth-only pipelines
    PrimitiveClass primitive = PrimitiveClass::Triangle;   // exact topology is dynamic
    RasterState raster;
    DepthStencilState depthStencil;
    std::span<const ColorTarget> colors;
    Format depthFormat = Format::Undefined;   // Undefined: no depth attachment
    uint32_t samples = 1;                     // of every attachment
    std::string_view label;
};
```

Describes a vertex pipeline (`vertex`, optional `fragment`) or a mesh pipeline (optional `task`,
`mesh`, optional `fragment`). Spans and strings are copied by `createPipeline`. Every color format
and `depthFormat` report `samples` among their sample counts, and `depthFormat` reports
`depthAttachment`, as `VU-rojo-format-0003` requires. A vertex entry that only reads a texture reads
it through a `Sampled` view, since `VU-rojo-pipeline-0029` forbids more than Vulkan does.

Since 1.4.3 a fragment entry may read color attachments of its pass through
[`rojoRHI::readColorAttachment`](05-shader-abi-part5.md#rojorhireadcolorattachment). The descriptor
states nothing for it: the entry's library records which indices the entry reads
([packaged libraries](05-shader-abi-part4.md#packaged-shader-libraries)), and `createPipeline`
judges the three rules below from that record. A draw does not read a target it writes, so the
pipeline writes no channel of a target it reads; another pipeline of the same pass writes it.
`Format::RGB9E5Float` cannot be read, since `VU-rojo-format-0006` gives its target a write mask.

#### Valid usage
- `VU-rojo-pipeline-0008` Exactly one of `vertex` and `mesh` is present.
- `VU-rojo-pipeline-0009` `task` is present only when `mesh` is present.
- `VU-rojo-pipeline-0027` `mesh` and `task` are present only when `Capabilities::meshTasks` is true.
- `VU-rojo-pipeline-0029` Where `Capabilities::vertexStageWrites` is false, the entry that `vertex`
  names writes through no `Addr`, performs no `atomicAdd` and uses no `Storage` view.
- `VU-rojo-pipeline-0032` Where `Capabilities::float16` is false, no entry it names needs
  [16-bit floats](05-shader-abi-part5.md#16-bit-floating-point).
- `VU-rojo-pipeline-0010` `colors` holds at most `Limits::maxColorAttachments` entries.
- `VU-rojo-pipeline-0011` `depthFormat` is `Format::Undefined` or a depth or depth-stencil format;
  `depthStencil.depthTest` requires a depth component and `depthStencil.stencilTest` a stencil
  component in `depthFormat`.
- `VU-rojo-pipeline-0035` The entry that `fragment` names reads a color attachment only where
  `Capabilities::colorAttachmentRead` is true.
- `VU-rojo-pipeline-0036` Every color attachment index that the entry `fragment` names reads is
  below the number of `colors`, and the `format` of that target is of the float class
  ([formats](15-formats-and-limits.md#format)).
- `VU-rojo-pipeline-0037` The `writeMask` of every color target that the entry `fragment` names
  reads is `ColorWriteMask::None`.
- `VU-rojo-pipeline-0012` Retired in 0.1.0: `FormatCapabilities::sampleCounts` includes `samples`
  for every color format and for `depthFormat`. `VU-rojo-format-0003` states every format
  capability once ([formats and limits](15-formats-and-limits.md)).

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderPipelineDescriptor` or `MTL4::MeshRenderPipelineDescriptor`, rasterization disabled for a vertex pipeline without a fragment entry when a `noposition` line of its library names its vertex entry, and for a mesh pipeline when there is neither a fragment entry nor a depth format; a mesh pipeline with color targets and a depth format and no fragment entry returns `ErrorCategory::DriverFailure` | pipeline state stream: the global root signature, VS and an empty input layout or AS and MS, PS when a fragment entry is present, blend, sample mask, `RASTERIZER2`, `DEPTH_STENCIL2`, topology type (the class's for a vertex pipeline; for a mesh pipeline the output topology its mesh entry declares, none when it declares none), RTV and DSV formats, sample description, flags | `VkGraphicsPipelineCreateInfo` with `VkPipelineRenderingCreateInfo`, no vertex input, descriptor-heap flag (on the Android floor the set's pipeline layout instead) |
| Fragment read of a color attachment | each index read is a `[[color(i)]]` input of the fragment function, and the pipeline's color attachment `i` has `MTL::ColorWriteMaskNone` (verified on Apple M4 Pro) | unavailable: the bit is false. An entry that calls the function compiles, and its read returns zero in a pipeline no valid program creates (*unverified*: not run on D3D12) | on the desktop floor one descriptor mapping for each index read, `VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT` over `VK_SPIRV_RESOURCE_TYPE_ALL_EXT` with its own push offset, and still no pipeline layout; on the Android floor the device's second pipeline layout, which adds set 1 to set 0 and the push constant range. No remapping is declared, so input attachment index `i` is color attachment `i` (verified in Debug with validation layer, with the desktop bindings and with the Android floor's, on NVIDIA GeForce RTX 3080 Ti, driver 621.14; Android and other GPUs *unverified*) |
| Cost | native | native | native |
