---
name: rojorhi-gpu-driven-draw
description: Use when writing a GPU-driven culling pass and counted indirect draw in RojoRHI.
metadata:
  version: "1.3.2"
---

# Write a GPU-Driven Indirect Draw

## When to use

Use this skill when writing a compute culling pass that emits `DrawIndexedIndirectArgs` records and
a draw count on the GPU, followed by `CommandList::drawIndexedIndirect` with `rojoRHI::drawId`,
modelled on `Examples/04_GpuDrivenCulling/main.cpp` and
`Examples/04_GpuDrivenCulling/GpuDrivenCulling.slang`. Shaders reach buffers by `Addr` in a root
block (`CommandList::pushRoot`) and textures by heap index (`docs/spec/05-shader-abi.md` and
`03_BindlessTextures` in `Examples/README.md`).

## Steps

1. Define matching C++ and Slang structs for instances, vertices, `CullRoot`, and `DrawRoot`,
   matching layout byte for byte. A root block is flat: in Slang, declare a matrix in a root as
   four `float4` rows (`viewProj0` to `viewProj3`), never as a nested struct; the C++ root may hold
   one `alignas(16)` `Mat4` in the same place. Store buffer addresses as `Addr` (`rojoRHI::Addr` in
   Slang) and any texture heap indices per `docs/spec/05-shader-abi.md`. In Slang, mirror
   `rojoRHI::DrawIndexedIndirectArgs` with a leading `drawId`:

```slang
// Matches rojoRHI::DrawIndexedIndirectArgs; the leading drawId is what rojoRHI::drawId returns.
struct DrawIndexedIndirectArgs
{
    uint drawId;
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int baseVertex;
    uint firstInstance;
};
```

2. Create buffers and pipelines. Create `indices` with `BufferUsage::Index`, and create `records`
   (`kInstanceCount * sizeof(DrawIndexedIndirectArgs)`) and `count` (`sizeof(uint32_t)`) with
   `BufferUsage::ShaderWrite | BufferUsage::IndirectArgs`. Create compute (`ComputePipelineDesc`)
   and graphics (`GraphicsPipelineDesc` with `ColorTarget`, `depthStencil`, `depthFormat`)
   pipelines.
3. Write the Slang culling shader starting with `import RojoRHI;`. Read `CullRoot` with
   `rojoRHI::root<CullRoot>()`, return at once from a thread beyond the instance count (a dispatch
   rounds up to whole groups), load each instance with `rojoRHI::load<Instance>`, test frustum
   planes, reserve a slot with `rojoRHI::atomicAdd`, and store the record:

```slang
    CullRoot root = rojoRHI::root<CullRoot>();
    if (thread.x >= root.instanceCount)
    {
        return;
    }
    // ... load the instance, test the planes, return if it is outside ...

    DrawIndexedIndirectArgs record;
    record.drawId = thread.x;
    record.indexCount = root.indexCount;
    record.instanceCount = 1;
    record.firstIndex = 0;
    record.baseVertex = 0;
    record.firstInstance = 0;

    // The old count is a slot no other thread takes; the order of the records is unspecified.
    uint slot = rojoRHI::atomicAdd(root.count, 0, 1);
    rojoRHI::store<DrawIndexedIndirectArgs>(root.records, slot, record);
```

4. Write the vertex shader taking `rojoRHI::VertexIds ids`. Read `DrawRoot` via
   `rojoRHI::root<DrawRoot>()`, fetch the surviving instance via `rojoRHI::drawId(ids)`, and pull
   vertices via `rojoRHI::vertexIndex(ids)`.
5. Acquire a `CommandList` on `QueueType::Graphics` after `device.beginFrame()` and
   `swapchain.acquire()` (if `image == Texture{}`, call `device.endFrame()` and skip the frame).
   Emit a `GlobalBarrier` (`Stage::IndirectArgs` to `Stage::Copy | Stage::ComputeShader`) for
   cross-frame reuse, zero `count` with `list.fillBuffer(count, 0, sizeof(uint32_t), 0)`, and
   barrier `count` from `Stage::Copy` / `Access::CopyWrite` to `Stage::ComputeShader` /
   `Access::ShaderRead | Access::ShaderWrite`.
6. Bind `cull` with `list.setPipeline`, push `CullRoot` via `list.pushRoot` with
   `device.address(...)` for `instances`, `records`, and `count`, and declare with
   `list.declareAccess` what the shader writes through those addresses: `records` at
   `Stage::ComputeShader` with `Access::ShaderWrite`, and `count` with `Access::ShaderRead` and
   `Access::ShaderWrite` together, the access its barrier in step 5 names. Then call
   `list.dispatch((instanceCount + 63) / 64, 1, 1)`. Wrap in `list.beginScope` / `list.endScope`
   when `.scopeTimings = true` is set in `createDevice`, and read `device.scopeTimings()` after
   `device.beginFrame()`.
7. Batch `BufferBarrier` entries for `records` and `count` (`Stage::ComputeShader` /
   `Access::ShaderWrite` to `Stage::IndirectArgs` / `Access::IndirectArgs`) with the attachments'
   `TextureBarrier` entries in one `list.barrier` call before `list.beginRenderPass`. Give each
   attachment barrier its scopes; a source stage left at `None` orders no earlier use:

```cpp
const std::array toRender{ TextureBarrier{ .texture = image,
                                           .dstStage = Stage::ColorAttachment,
                                           .dstAccess = Access::ColorAttachmentWrite,
                                           .oldLayout = Layout::Undefined,
                                           .newLayout = Layout::ColorAttachment },
                           // The depth texture is reused every frame: the source stage orders this
                           // frame after the last one's depth use, with no source access on a discard.
                           TextureBarrier{ .texture = depth,
                                           .srcStage = Stage::DepthStencil,
                                           .dstStage = Stage::DepthStencil,
                                           .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                           .oldLayout = Layout::Undefined,
                                           .newLayout = Layout::DepthStencilWrite } };
list.barrier({}, toDraw, toRender);
```

8. Record the render pass (`list.beginRenderPass` / `list.endRenderPass`): call
   `list.setPipeline(scene)`, `list.setViewport`, `list.setScissor`, `list.pushRoot(DrawRoot{ ...
   })`, and `list.drawIndexedIndirect` with `indices`, `IndexType::UInt16`,
   `device.address(records)`, `kInstanceCount`, and `device.address(count)`. The fourth argument is
   the most records the draw may consume, and it must not exceed `Limits::maxDrawIndirectCount`
   whatever the GPU's count turns out to be (`VU-rojo-indirect-0009`): keep the instance count
   within the portable floor of 65,535, as `Examples/Common/Scene/Scene.h` asserts, or split the
   records into several draws. If the vertex shader reads, through an address, a buffer the cull
   pass wrote this frame, declare that read at `Stage::VertexShader` before the draw, as
   `09_GpuDrivenScene` does. Transition the swapchain image to `Layout::Present` (source
   `Stage::ColorAttachment`, `Access::ColorAttachmentWrite`), call `list.end()`, `graphics.submit`,
   `graphics.present(swapchain)`, and `device.endFrame()`.

## Rules that are easy to break

- Both `records` and `count` need `BufferUsage::ShaderWrite | BufferUsage::IndirectArgs`, and
  `indices` needs `BufferUsage::Index`.
- Never put a barrier inside a render pass; emit `ComputeShader` to `IndirectArgs` barriers before
  `list.beginRenderPass`.
- A shader's access through an `Addr` is invisible to the validation tracker until
  `CommandList::declareAccess` states it. Declare each buffer a shader writes, and each read of a
  buffer written earlier in the frame, with the stage and access its barriers name.
- A cull thread beyond `instanceCount` must return before its first load: the dispatch rounds up
  to whole groups of 64.
- A Slang root has no nested struct; `Tools/shader_layout.py` refuses one in the build.
- Keep the frame-reuse `GlobalBarrier` (`Stage::IndirectArgs` to
  `Stage::Copy | Stage::ComputeShader`) with no access flags when frames share `records` and
  `count`.
- `rojoRHI::atomicAdd` assigns slots in unspecified order; index per-instance data with
  `rojoRHI::drawId(ids)` in the vertex shader.
- `kInstanceCount` is only an upper bound, and itself bounded by `Limits::maxDrawIndirectCount`;
  zero `count` each frame with `list.fillBuffer` and a
  `Copy` to `ComputeShader` barrier.
- A root pushed with `list.pushRoot` is frame data: its address is valid within the frame being
  recorded, and the root binding persists across render passes.

## Where to read

- `Examples/04_GpuDrivenCulling/main.cpp`, `Examples/04_GpuDrivenCulling/GpuDrivenCulling.slang`,
  `Examples/09_GpuDrivenScene/main.cpp` for the same draw at 65,025 objects, and
  `Examples/README.md`
- `docs/spec/05-shader-abi.md`, `docs/spec/10-queues-and-frames.md`,
  `docs/spec/14-diagnostics.md`, `docs/spec/01-fundamentals.md`, and `llms.txt`
