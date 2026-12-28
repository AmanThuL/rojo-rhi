# Valid usage rules: `pipeline`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-pipeline-0001` | When the stage is present, `library` is a live `ShaderLibrary` and `name` is not empty. | [`ShaderEntry`](../spec/06-pipelines.md#shaderentry) |
| `VU-rojo-pipeline-0002` | When the stage is present, `name` names an entry point of `library` whose shader stage is the stage of the descriptor field holding the entry. | [`ShaderEntry`](../spec/06-pipelines.md#shaderentry) |
| `VU-rojo-pipeline-0003` | `blob` is not empty. | [`Device::loadShaderLibrary`](../spec/06-pipelines.md#deviceloadshaderlibrary) |
| `VU-rojo-pipeline-0004` | Retired in 0.1.0: `Device::formatCapabilities(format)` reports `colorAttachment`. `VU-rojo-format-0003` states every format capability once ([formats and limits](../spec/15-formats-and-limits.md)). | [`ColorTarget`](../spec/06-pipelines.md#colortarget) |
| `VU-rojo-pipeline-0005` | Retired in 0.1.0: `blend.enable` is true only when `Device::formatCapabilities(format)` reports `blend`. `VU-rojo-format-0003` states it. | [`ColorTarget`](../spec/06-pipelines.md#colortarget) |
| `VU-rojo-pipeline-0006` | `conservative` is true only when `Capabilities::conservativeRaster` is true; [device](../spec/02-device.md) states the coverage it then guarantees. | [`RasterState`](../spec/06-pipelines.md#rasterstate) |
| `VU-rojo-pipeline-0007` | `depthWrite` is true only when `depthTest` is true. | [`DepthStencilState`](../spec/06-pipelines.md#depthstencilstate) |
| `VU-rojo-pipeline-0008` | Exactly one of `vertex` and `mesh` is present. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0009` | `task` is present only when `mesh` is present. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0010` | `colors` holds at most `Limits::maxColorAttachments` entries. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0011` | `depthFormat` is `Format::Undefined` or a depth or depth-stencil format; `depthStencil.depthTest` requires a depth component and `depthStencil.stencilTest` a stencil component in `depthFormat`. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0012` | Retired in 0.1.0: `FormatCapabilities::sampleCounts` includes `samples` for every color format and for `depthFormat`. `VU-rojo-format-0003` states every format capability once ([formats and limits](../spec/15-formats-and-limits.md)). | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0013` | `compute` is present. | [`ComputePipelineDesc`](../spec/06-pipelines-part2.md#computepipelinedesc) |
| `VU-rojo-pipeline-0014` | Retired in 0.1.0: The bytes passed through `DeviceDesc::pipelineCache` stay valid and unchanged until `createDevice` returns. | [`PipelineCache`](../spec/06-pipelines-part2.md#pipelinecache) |
| `VU-rojo-pipeline-0015` | Recorded inside a render pass. | [`CommandList::setViewport`](../spec/06-pipelines-part2.md#commandlistsetviewport) |
| `VU-rojo-pipeline-0016` | `width` and `height` are greater than zero. | [`CommandList::setViewport`](../spec/06-pipelines-part2.md#commandlistsetviewport) |
| `VU-rojo-pipeline-0017` | `minDepth` and `maxDepth` lie in `[0, 1]`. | [`CommandList::setViewport`](../spec/06-pipelines-part2.md#commandlistsetviewport) |
| `VU-rojo-pipeline-0018` | Recorded inside a render pass. | [`CommandList::setScissor`](../spec/06-pipelines-part2.md#commandlistsetscissor) |
| `VU-rojo-pipeline-0019` | `rect` lies within the render pass's `area`. | [`CommandList::setScissor`](../spec/06-pipelines-part2.md#commandlistsetscissor) |
| `VU-rojo-pipeline-0020` | Recorded inside a render pass. | [`CommandList::setStencilReference`](../spec/06-pipelines-part2.md#commandlistsetstencilreference) |
| `VU-rojo-pipeline-0021` | Recorded inside a render pass. | [`CommandList::setBlendConstants`](../spec/06-pipelines-part2.md#commandlistsetblendconstants) |
| `VU-rojo-pipeline-0022` | Recorded inside a render pass with a graphics pipeline bound that has a vertex stage. | [`CommandList::setPrimitiveTopology`](../spec/06-pipelines-part2.md#commandlistsetprimitivetopology) |
| `VU-rojo-pipeline-0023` | `topology` belongs to the bound pipeline's `PrimitiveClass`. | [`CommandList::setPrimitiveTopology`](../spec/06-pipelines-part2.md#commandlistsetprimitivetopology) |
| `VU-rojo-pipeline-0024` | Recorded inside a render pass. | [`CommandList::setDepthBias`](../spec/06-pipelines-part2.md#commandlistsetdepthbias) |
| `VU-rojo-pipeline-0025` | The bound graphics pipeline was created with `RasterState::depthBias` set. | [`CommandList::setDepthBias`](../spec/06-pipelines-part2.md#commandlistsetdepthbias) |
| `VU-rojo-pipeline-0026` | On a vertex pipeline, `conservative` needs `PrimitiveClass::Triangle`. | [`RasterState`](../spec/06-pipelines.md#rasterstate) |
| `VU-rojo-pipeline-0027` | `mesh` and `task` are present only when `Capabilities::meshTasks` is true. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0028` | `fill` is `FillMode::Wireframe` only if `Capabilities::wireframe` is true. | [`RasterState`](../spec/06-pipelines.md#rasterstate) |
| `VU-rojo-pipeline-0029` | Where `Capabilities::vertexStageWrites` is false, the entry that `vertex` names writes through no `Addr`, performs no `atomicAdd` and uses no `Storage` view. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0030` | The threadgroup of `compute` is at most `Limits::maxGroupSize` on each axis and `Limits::maxThreadsPerGroup` in total ([limits](../spec/15-formats-and-limits-part2.md#limits)), where its library records a size ([shader ABI](../spec/05-shader-abi-part4.md#packaged-shader-libraries)). | [`ComputePipelineDesc`](../spec/06-pipelines-part2.md#computepipelinedesc) |
| `VU-rojo-pipeline-0031` | On Vulkan on the Android floor, where `vertex` is present and `primitive` is `PrimitiveClass::Point`, the entry that `vertex` names writes a point size. | [`PrimitiveClass`](../spec/06-pipelines.md#primitiveclass) |
| `VU-rojo-pipeline-0032` | Where `Capabilities::float16` is false, no entry it names needs [16-bit floats](../spec/05-shader-abi-part5.md#16-bit-floating-point). | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0033` | Where `Capabilities::float16` is false, `compute` does not need [16-bit floats](../spec/05-shader-abi-part5.md#16-bit-floating-point). | [`ComputePipelineDesc`](../spec/06-pipelines-part2.md#computepipelinedesc) |
| `VU-rojo-pipeline-0034` | `compute` needs no class of [wave operation](../spec/05-shader-abi-part5.md#wave-operations) that the device lacks in compute. | [`ComputePipelineDesc`](../spec/06-pipelines-part2.md#computepipelinedesc) |
| `VU-rojo-pipeline-0035` | The entry that `fragment` names reads a color attachment only where `Capabilities::colorAttachmentRead` is true. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0036` | Every color attachment index that the entry `fragment` names reads is below the number of `colors`, and the `format` of that target is of the float class ([formats](../spec/15-formats-and-limits.md#format)). | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
| `VU-rojo-pipeline-0037` | The `writeMask` of every color target that the entry `fragment` names reads is `ColorWriteMask::None`. | [`GraphicsPipelineDesc`](../spec/06-pipelines-part3.md#graphicspipelinedesc) |
