# 07. Command recording: render passes

**Status**: Accepted
**API version**: 1.5.2

This part of the command-recording chapter ([command recording](07-command-recording.md)) defines
`CommandList::clearTexture`, the calls that begin and end a render pass and, since 1.4.3, a
fragment's read of a color attachment in the pass that writes it, with the barrier that orders the
read. The attachments and `RenderPassDesc` are in [part 1](07-command-recording.md#colorattachment),
and draws in [part 2](07-command-recording-part2.md).

### `CommandList::clearTexture`

```cpp
void CommandList::clearTexture(Texture texture, const SubresourceRange& range,
                               const ClearValue& value) noexcept;
```

Clears every subresource in `range` ([textures and heaps](04-textures-and-heaps.md)) outside a
render pass; inside one, clearing is a load operation (`LoadOp::Clear`). Like a copy, a clear is a
copy-stage write; its subresources are in `Layout::CopyDst`, and the backend performs whatever
native transitions its clear needs and returns them to `CopyDst`. A texture in `General` is moved to
`CopyDst` by a barrier first. On a `Compute` list, `VU-rojo-cmd-0061` already bars a `Transient`
texture because it has no `Storage` usage; `VU-rojo-cmd-0095` bars it on every list.

#### Valid usage

- `VU-rojo-cmd-0060` Recorded outside a render pass on a `Graphics` or `Compute` list.
- `VU-rojo-cmd-0061` `texture` was created with `RenderTarget`, `DepthStencil` or `Storage` usage;
  on a `Compute` list, with `Storage` and neither of the others.
- `VU-rojo-cmd-0062` Retired in 0.1.0: `range` lies within `texture`, and its subresources are in
  `Layout::CopyDst` or `Layout::General`. The range is `VU-rojo-texture-0016`, `0017` and `0041`
  ([textures and heaps](04-textures-and-heaps.md)); the layouts are `VU-rojo-cmd-0070`.
- `VU-rojo-cmd-0070` Retired in 0.1.0: The subresources of `range` are in `Layout::CopyDst` or
  `Layout::General`. `VU-rojo-cmd-0072` narrows it to `Layout::CopyDst`.
- `VU-rojo-cmd-0072` The subresources of `range` are in `Layout::CopyDst`. Checked by the
  validation tracker.
- `VU-rojo-cmd-0073` When `texture` has neither `RenderTarget` nor `DepthStencil` usage, the mips
  of `range`, added to those such clears recorded earlier in the frame on any list, are at most
  `Limits::maxStorageClearsPerFrame` ([limits](15-formats-and-limits-part2.md#limits)).
- `VU-rojo-cmd-0095` `texture` was not created with `TextureUsage::Transient`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | layouts ignored; per mip and layer, and per depth plane of each mip of a 3D texture, a render encoder from `MTL4::CommandBuffer::renderCommandEncoder` with `MTL::LoadActionClear` and `MTL::StoreActionStore`, or for `Storage`-only textures one dispatch of the backend's clear kernel per mip | one barrier from `COPY_DEST` into `RENDER_TARGET`, `DEPTH_STENCIL_WRITE` or `UNORDERED_ACCESS` over the range, `ClearRenderTargetView` or `ClearDepthStencilView` per mip and layer (per depth slice of a 3D texture) or `ClearUnorderedAccessViewFloat` per mip through a transient view (`ClearUnorderedAccessViewUint` for an unsigned-integer format), one barrier back | `vkCmdClearColorImage` or `vkCmdClearDepthStencilImage` in `GENERAL` |
| Cost | costly: one render encoder per mip and layer, per depth plane for a 3D texture, closing the compute encoder; or one dispatch per mip on the compute encoder | costly: two hidden transitions per call and two transient descriptors per mip of a Storage texture, within `Limits::maxStorageClearsPerFrame` | native |

### `CommandList::beginRenderPass`

```cpp
void CommandList::beginRenderPass(const RenderPassDesc& desc) noexcept;
```

Begins a render pass. It performs the load operations and no layout transition. The pass forms its
own scope labeled `desc.label`, marked and timed as `CommandList::beginScope` states. Dynamic state
starts as listed in [dynamic state](06-pipelines-part2.md), and no pipeline is bound. On Metal 4 it
closes the lazily opened compute encoder and opens no encoder: the render encoder opens at the
pass's first draw that is not a counted draw, at a marked scope boundary in the pass, or at
`endRenderPass` ([GPU-driven](08-gpu-driven.md) gives counted draws). An attachment with
`ColorAttachment::readInPass` stays in `Layout::AttachmentRead` through the pass
([below](#reading-a-color-attachment-in-its-pass)).

#### Valid usage

- `VU-rojo-cmd-0016` Recorded on a `Graphics` command list with no render pass open.
- `VU-rojo-cmd-0017` Retired in 0.1.0: Until `endRenderPass`, the list records no barrier, dispatch,
  copy, fill or clear. Each of those commands states it: `VU-rojo-sync-0019`, `VU-rojo-cmd-0029`,
  `VU-rojo-indirect-0018`, `VU-rojo-cmd-0042`, `0046`, `0049`, `0052`, `0056` and `0060`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::CommandBuffer::pushDebugGroup` for the pass's scope with `debugMarkers`, whose timestamp pair its single render encoder writes with `scopeTimings` ([diagnostics](14-diagnostics.md)): the begin timestamp first on that render encoder, after the compute encoder of any leading counted draws' kernels ahead of it; `MTL4::CommandBuffer::renderCommandEncoder` deferred to the pass's first draw that is not a counted draw, marked scope boundary inside it, or `endRenderPass`, with the caller's load and store actions (resolves included) set in the pass descriptor; the pass has one render encoder, resolves each resolving attachment once and does not split | `BeginEvent` with `debugMarkers`, and `EndQuery` with `scopeTimings`, for the pass's scope; one `Barrier` moving each resolve target to `LAYOUT_RESOLVE_DEST`; `BeginRenderPass` (`ID3D12GraphicsCommandList4`) with `ALLOW_UAV_WRITES`, since any stage may store through an address; `OMSetStencilRef(0)` and `OMSetBlendFactor` of zeros where the list holds another or an unknown value, sent with the pass's first draw whose pipeline reads the value | `vkCmdBeginRendering`; a `readInPass` attachment's info names `VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ`. With such an attachment the pass also pushes up to four heap indices, one for each, after the 20 bytes of push data; on the Android floor it instead takes one descriptor set from the list's own pool and writes those attachments' views into it (`vkAllocateDescriptorSets`, `vkUpdateDescriptorSets`), after `vkCreateDescriptorPool` at the list's first such pass and whenever its pool is full; the list resets its pools when it is reused, and takes no lock for them |
| Cost | native | cheap: the scope, the resolve barrier and the starting values the list does not hold | native: a pass with a `readInPass` attachment pushes four more words. Under the Android floor's binding such a pass is cheap: one descriptor set allocated and up to four descriptors written, and a descriptor pool created while recording at a list's first such pass and when its pool is full; every other pass is as before. The cost is not measured, and on Android nothing has run |

### `CommandList::endRenderPass`

```cpp
void CommandList::endRenderPass() noexcept;
```

Ends the open render pass: performs store operations and resolves, closes the pass's scope and
unbinds the pipeline. The next compute or copy command opens a new Metal 4 compute encoder.

#### Valid usage

- `VU-rojo-cmd-0018` A render pass is open on this list.
- `VU-rojo-cmd-0019` Every scope begun inside the render pass has ended.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::CommandBuffer::renderCommandEncoder` first when nothing opened it, which then writes both timestamps with `scopeTimings`, or flushes any queued later counted draws first ([GPU-driven](08-gpu-driven.md)); `MTL4::RenderCommandEncoder::writeTimestamp` for the pass's end timestamp with `scopeTimings`; `MTL4::CommandBuffer::popDebugGroup` with `debugMarkers`; the encoder stays open, running no further command, and `endEncoding` follows at the next encoder, scope boundary or `end`, which may carry a barrier the list still owes on it ([synchronization](09-synchronization-part2.md#commandlistbarrier)) | `EndRenderPass`; one `Barrier` moving each resolve target back to `LAYOUT_RENDER_TARGET`; `EndQuery` with `scopeTimings`, and `EndEvent` with `debugMarkers`, for the pass's scope | `vkCmdEndRendering` |
| Cost | native | cheap: the scope's end and the resolve barrier | native |

## Reading a color attachment in its pass

Since 1.4.3 a fragment can read, at its own pixel, what earlier draws of the open render pass wrote
to a color attachment of that pass, where
[`Capabilities::colorAttachmentRead`](02-device-part2.md#capabilities) is true. A renderer uses it
to keep on a tile-based GPU, in one pass, what would otherwise be a pass that writes a target, a
pass that samples it and a pass that goes on writing it. Four things state a read:

- **The texture** has `TextureUsage::AttachmentRead` beside `RenderTarget`
  ([textures](04-textures-and-heaps.md#textureusage)), and a barrier before the pass moves the
  subresource to [`Layout::AttachmentRead`](09-synchronization.md#layout).
- **The pass** sets [`ColorAttachment::readInPass`](07-command-recording.md#colorattachment) on it.
- **The shader** calls
  [`rojoRHI::readColorAttachment`](05-shader-abi-part5.md#rojorhireadcolorattachment) in its
  fragment entry, and its pipeline writes no channel of the target it reads
  ([pipelines](06-pipelines-part3.md#graphicspipelinedesc)).
- **The order** is stated by `CommandList::colorReadBarrier`, below.

The read is of color attachment `i` of the pass, for `i` below 4, with no remapping; an attachment
at index 4 or above cannot be read. It is single-sampled, in a float-class format
([formats](15-formats-and-limits.md#format)), and returns a `float4`. Depth and stencil are not read
this way, nor is a swapchain image, whose usage is `TextureUsage::RenderTarget` alone, without
`AttachmentRead`. A draw does not read an attachment it writes: Metal would order that by
rasterization, and on Vulkan overlapping primitives would race. A pixel that `LoadOp::DontCare` left
unwritten reads as an undefined value. On Metal 4 the read needs no stored contents: an attachment
with `StoreOp::DontCare` is read within its pass, including a memoryless attachment (Metal 4
requests `MTL::StorageModeMemoryless` for `TextureUsage::Transient`; iOS is *unverified*).

Where the bit is false, as on D3D12, a renderer splits the pass: the reading draws go into a pass
of their own that samples the color texture through a `Sampled` view in `Layout::ShaderRead`, and a
third pass takes the later draws. That is valid on every backend.

**What is verified.** Through RojoRHI, the `[colorread]` conformance cases and the `[vulkan]`,
`[conformance]` and `[contract]` suites pass on Vulkan (NVIDIA GeForce RTX 3080 Ti, driver 621.14,
Debug with the validation layer, with the desktop bindings and with the Android floor's), and the
`[colorread]` conformance cases pass on Metal 4 (Apple M4 Pro, Debug, under the debug layer).
Earlier native programs also ran: on Vulkan, comparing one pass with split passes bit for bit on
the same GPU and driver under validation layer 1.4.363 with synchronization validation (on the
desktop binding, the Android binding, and that binding used as Vulkan 1.3 with
`VK_KHR_dynamic_rendering_local_read`); on Metal, matching 13 cases, each run once, on an Apple M4
Pro under macOS 27.3.1 with the debug layer. Everything else is *unverified*: D3D12 (where the
bit is false), Release builds and Vulkan synchronization validation for this feature through
RojoRHI, another GPU or driver, a tile-based Vulkan GPU, and Android, where no device has run it
and neither emulator offers local read.

### `CommandList::colorReadBarrier`

```cpp
void CommandList::colorReadBarrier() noexcept;   // since 1.4.3
```

Orders the open pass's color attachment writes against its fragments' reads of those attachments,
in both directions: every color write of the pass recorded before it, the load or clear included,
comes before every fragment read recorded after it, and every fragment read recorded before it
comes before every color write recorded after it. It takes no argument, covers every `readInPass`
attachment of the pass and moves no layout. `CommandList::barrier` cannot serve, because it stays
outside a pass (`VU-rojo-sync-0019`).

A draw can write color attachment `i` when its pipeline's `ColorTarget::writeMask` for target `i`
is not `None`, whatever its fragments do. A draw reads attachment `i` when its pipeline's library
records the read for its fragment entry
([shader ABI](05-shader-abi-part4.md#packaged-shader-libraries)). The entry is required between a
draw that can write an attachment and a later draw that reads it, between a draw that reads one and
a later draw that can write it, and before the pass's first reading draw, whose read follows the
load or clear. The rules hold for every draw, direct, indexed, mesh and indirect.

Only the validation tracker checks the three, on every backend. On Metal 4 a pass without the
entry still draws the right pixels, because Metal orders fragments at a pixel in draw order, so no
other check tells a program that it is wrong for Vulkan. On Vulkan's desktop floor a pass with no
entry between a write and a later read drew wrong pixels while the validation layer reported
nothing (RTX 3080 Ti, driver 621.14, layer 1.4.363, native code); under the Android floor's binding
the layer reported it. For a read before a later write, and for a first read of what the load or
clear wrote, that GPU drew the right pixels without the entry, which shows nothing for another
GPU: both rules stand, since a later release may drop a rule and never add one.

#### Valid usage

- `VU-rojo-cmd-0083` Recorded inside a render pass.
- `VU-rojo-cmd-0084` The open pass has a color attachment with `readInPass`.
- `VU-rojo-cmd-0085` A draw whose fragment entry reads color attachment `i` follows a
  `colorReadBarrier` that follows every earlier draw of the pass that can write attachment `i`.
  Checked by the validation tracker.
- `VU-rojo-cmd-0086` A draw that can write color attachment `i` follows a `colorReadBarrier` that
  follows every earlier draw of the pass whose fragment entry reads attachment `i`. Checked by the
  validation tracker.
- `VU-rojo-cmd-0087` A draw whose fragment entry reads a color attachment follows a
  `colorReadBarrier` recorded in the same pass. Checked by the validation tracker.
- `VU-rojo-cmd-0088` Every color attachment that the fragment entry of a draw's pipeline reads is
  an attachment of the open pass with `readInPass`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | none: "you can encode a draw command that depends on the results of a previous draw command's fragment stage because fragment shaders can only access data at their specific pixel location", and Metal has no barrier inside a pass that waits for the fragment stage on a tile-based GPU ([Apple, synchronizing stages within a pass](https://developer.apple.com/documentation/metal/synchronizing-stages-within-a-pass), as read on 2026-11-17) | none: a render target is in a write state, which D3D12 lets no read state join, so the bit is false and no pass has a `readInPass` attachment | one `vkCmdPipelineBarrier2` with one global memory barrier, whose source and whose destination each name `VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT` with `VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT` and `VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT` with `VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT`, with `VK_DEPENDENCY_BY_REGION_BIT` |
| Cost | native: records nothing | impossible | native |
