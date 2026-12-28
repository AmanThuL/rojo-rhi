# Using RojoRHI on tile-based GPUs

How to use RojoRHI as it exists today on a tile-based GPU, such as a mobile GPU running Vulkan on
Android. Android is not a supported platform.

## Why a tile-based GPU differs

A tile-based GPU splits the render area into small tiles and shades each tile in fast on-chip
memory. Arm, Imagination and Samsung, and the Khronos samples, say that loading an attachment at
pass start or storing it at pass end costs off-chip bandwidth and power, and advise keeping
attachment data on chip, in as few passes as possible. That is their guidance, not a result
measured on RojoRHI.

## Few passes, no splitting

On Vulkan, each `CommandList::beginRenderPass` and `endRenderPass` pair maps to one native pass
(`vkCmdBeginRendering` and `vkCmdEndRendering`), with no split and no inserted clear. In 1.4.4,
Metal 4 splits a pass when an indirect draw with a GPU count or `maxCount > 1` is recorded after
the render encoder has opened (leading ones hoist ahead of it), ending the encoder with a store
(and an extra resolve on resolving attachments) and resuming with `Load`. Keep draws sharing
attachments in one pass, and set `RenderPassDesc::area` to the region drawn; Vulkan passes it as
`renderArea`, while Metal 4 and D3D12 carry no render area.

## Load and store actions

`ColorAttachment` and `DepthAttachment` default `load` and `store` to `LoadOp::Load` and
`StoreOp::Store`; `DepthAttachment::stencilLoad` and `stencilStore` already default to `DontCare`.
Set `load` to `Clear` or `DontCare` when prior contents are unused, and `store` to `DontCare` when
nothing reads them later; on `Format::D32FloatS8`, keep `stencilLoad` and `stencilStore` at
`DontCare` (or `Clear` for load) unless stencil must be preserved. A `DontCare` store leaves
contents undefined afterwards, and a resolve still runs.

## Resolving in the pass

Resolve a multisampled color attachment inside the pass through `ColorAttachment::resolve`, a
single-sample `RenderTarget` texture of the same format and mip extent, with `StoreOp::DontCare` on
the source. Check `Device::formatCapabilities` for `resolve` and `sampleCounts`. The resolve target
must be in `Layout::ColorAttachment` and must not carry `TextureUsage::Transient`.

## Reading a color attachment in the pass

Where `Capabilities::colorAttachmentRead` is true, a fragment may read color attachments 0 to 3 at
its own pixel instead of splitting the pass. Mark a single-sample float-class texture (not
`Format::RGB9E5Float`, whose target must write RGB, nor a swapchain image)
`RenderTarget | AttachmentRead` (no `resolve`), transition it to `Layout::AttachmentRead`, set
`ColorAttachment::readInPass = true`, and set `ColorTarget::writeMask = ColorWriteMask::None` on
targets read via `rojoRHI::readColorAttachment<Index>()`. Call `CommandList::colorReadBarrier()`
before the first reading draw, between a writing draw and a later reading draw, and between a
reading draw and a later writing draw. Where the bit is false (as on D3D12), split into write,
sample (`Layout::ShaderRead`) and write passes on an ordinary `RenderTarget | Sampled` texture
with `StoreOp::Store` before sampling (`AttachmentRead` and `Transient` cannot serve it). See
[chapter 07, part 4](../spec/07-command-recording-part4.md#reading-a-color-attachment-in-its-pass).

## Transient attachments

`TextureUsage::Transient` marks a single-mip `Tex2D` attachment whose contents exist only inside
passes ([chapter 04, part 3](../spec/04-textures-and-heaps-part3.md#transient-textures)). Combine
it with `RenderTarget` (plus optional `AttachmentRead`, behind `colorAttachmentRead`) or
`DepthStencil` only. Load is `Clear` or `DontCare`, store is `DontCare` (including stencil on
`D32FloatS8`), and it may be a resolve source or `readInPass` target, never a resolve target.
Copies, `clearTexture`, `Sampled`, `Storage`, `Sparse`, initial data and swapchain images are
forbidden; reuse across passes needs a barrier on a `Graphics` list from its attachment layout or
`Layout::Undefined` (or a global barrier when the layout holds), unless a fence orders the passes
and the layout holds (changing the layout always needs a texture barrier).

Every backend enforces these rules. On Vulkan (both floors), `Transient` sets
`VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT`, sets no transfer usages and no
`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, skips the initial transition to `GENERAL`, and tries a
dedicated unmapped lazily allocated allocation where an eligible type is accepted (device-local
preferred, excluding protected and AMD debug types), falling back on absence or `OutOfMemory` to
`Memory::Gpu` (block or dedicated). In 1.4.4, Metal 4 and D3D12 allocate ordinary `Memory::Gpu`
storage; Null keeps only the texture record. `Capabilities::memorylessAttachments` is `true` on
Vulkan where an eligible lazily allocated type exists and `false` on Metal 4, D3D12 and Null in
1.4.4.

Do not use `Transient` when:
- **Heap aliasing lacks memoryless support.** It is dedicated only: `placementRequirements` and heap
  placement forbid it. Where `memorylessAttachments` is `false`, aliasing renderers use more memory
  with `Transient`, so check that bit first and keep the heap.
- **A pass has very much geometry.** It *may* take no backing memory, never promises it, and heavy
  passes ran slower or failed in a native Metal 4 test of memoryless attachments (below; unmeasured
  on Vulkan).

## Narrow barriers

Name only the `Stage` and `Access` bits each use performs; avoid `Stage::All` and
`Stage::AllGraphics` when narrower stages fit. A fragment or color-attachment dependency to
`Stage::VertexShader` stalls vertex work of a later pass behind fragment work of an earlier one.
Arm's *Arm GPU Best Practices Developer Guide* (Document ID `101897_0400_11_en`, Issue 11),
sections 2.6 ("GPU workload pipelining") and 2.7 ("Pipeline synchronization"), warns against broad
stage masks (`ALL_GRAPHICS`, `ALL_COMMANDS`) and false dependencies between stages.

## Example

```cpp
// Assumes: Graphics `list` in an open frame, non-zero `extent`, `pipeline` for 4-sample
// RGBA16Float + D32Float, and formatCapabilities checked for RGBA16Float resolve and
// sampleCounts & (1u << 2) on both RGBA16Float and D32Float.
const Extent3D size{ extent.width, extent.height, 1 };
const Result<Texture> msaa = device.createTexture({ .format = Format::RGBA16Float, .extent = size,
    .samples = 4, .usage = TextureUsage::RenderTarget | TextureUsage::Transient, .label = "msaa" });
const Result<Texture> depth = device.createTexture({ .format = Format::D32Float, .extent = size,
    .samples = 4, .usage = TextureUsage::DepthStencil | TextureUsage::Transient, .label = "depth" });
const Result<Texture> resolved = device.createTexture({ .format = Format::RGBA16Float, .extent = size,
    .usage = TextureUsage::RenderTarget | TextureUsage::Sampled, .label = "resolved" });
if (!msaa || !depth || !resolved) { // Caller still ends/submits `list` and closes the frame.
    if (msaa) { device.destroy(*msaa); } if (depth) { device.destroy(*depth); }
    if (resolved) { device.destroy(*resolved); } return;
}
// On reuse without a fence (oldLayout Undefined, srcAccess None): srcStage is ColorAttachment for
// msaa, DepthStencil for depth, FragmentShader + other consumer stages for resolved after toSample.
// Keeping a prior layout instead adds ColorAttachmentWrite for msaa and DepthStencilWrite for
// depth; resolved from Layout::ShaderRead keeps srcAccess None (ShaderRead permits no write).
const std::array toPass{
    TextureBarrier{ .texture = *msaa, .dstStage = Stage::ColorAttachment, .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
        .oldLayout = Layout::Undefined, .newLayout = Layout::ColorAttachment },
    TextureBarrier{ .texture = *depth, .dstStage = Stage::DepthStencil, .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
        .oldLayout = Layout::Undefined, .newLayout = Layout::DepthStencilWrite },
    TextureBarrier{ .texture = *resolved, .dstStage = Stage::Resolve, .dstAccess = Access::Resolve,
        .oldLayout = Layout::Undefined, .newLayout = Layout::ColorAttachment },
};
list.barrier({}, {}, toPass);
const std::array colors{ ColorAttachment{ .texture = *msaa, .load = LoadOp::Clear, .store = StoreOp::DontCare,
    .clear = { 0.0f, 0.0f, 0.0f, 1.0f }, .resolve = *resolved } };
list.beginRenderPass({ .colors = colors,
    .depth = { .texture = *depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.0f },
    .area = { 0, 0, extent.width, extent.height }, .label = "scene" });
list.setViewport({ .width = static_cast<float>(extent.width), .height = static_cast<float>(extent.height) });
list.setScissor({ 0, 0, extent.width, extent.height });
list.setPipeline(pipeline); list.draw(3); list.endRenderPass();
// Only resolved transitions out; msaa and depth stay in their attachment layouts.
// Destroy msaa, depth and resolved only after submitting `list` (and any later list using them).
const std::array toSample{ TextureBarrier{ .texture = *resolved, .srcStage = Stage::Resolve, .srcAccess = Access::Resolve,
    .dstStage = Stage::FragmentShader, .dstAccess = Access::ShaderRead,
    .oldLayout = Layout::ColorAttachment, .newLayout = Layout::ShaderRead } };
list.barrier({}, {}, toSample);
```

## What is measured and what is unverified

Outside RojoRHI, a native Metal 4 program on an Apple M4 Pro (macOS 27.3.1) measured one memoryless
4096 x 4096 `RGBA16Float` target at 0 allocated bytes against 134.7 MB private; it ran slower from
a few million triangles (51.9 ms against 32.9 ms at 16 million) and failed at 256 million (tiny
discarded triangles; cause not shown). Nothing like this is measured on Vulkan. No phone has run
1.4.4: `Capabilities::memorylessAttachments` is `false` on every device the project has run (Apple
M4 Pro on Metal 4, NVIDIA GeForce RTX 3080 Ti on D3D12 and Vulkan, the Android emulators), and the
recorded profile of a Samsung Exynos 2400e has no lazily allocated type; the Vulkan lazily
allocated path has run on no device, and savings are *unverified*.
