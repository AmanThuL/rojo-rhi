# 04. Textures and heaps: views and transient textures

**Status**: Accepted
**API version**: 1.6.0

This part of the textures-and-heaps chapter ([textures and heaps](04-textures-and-heaps.md))
specifies texture views, `Device::createView`, `ViewIndex` and transient attachments. Samplers and
caller-owned index ranges are in [part 2](04-textures-and-heaps-part2.md). Creation functions are
free-threaded.

### `TextureViewDesc`
```cpp
enum class TextureAspect : uint8_t { Color, Depth, Stencil };
struct TextureViewDesc {
    TextureType type = TextureType::Tex2D;         // dimensionality the shader fetches
    Format format = Format::Undefined;             // Undefined: the texture's own format
    SubresourceRange range;                        // mips and layers exposed
    TextureUsage usage = TextureUsage::Sampled;    // exactly Sampled or Storage
    TextureAspect aspect = TextureAspect::Color;   // plane of a depth-stencil format
};
```
Describes how a shader sees a texture through a view index. `aspect` selects the depth or the
stencil plane of a depth-stencil format, so the stencil of `D32FloatS8` can be sampled. `format`
may reinterpret only between the sRGB and linear members of one format family; the backend sets the
castable or mutable-format flags at creation whenever a native API needs them for a texture's
format family, so `TextureDesc` carries no view-format list.

D3D12 has no non-array view of a layer other than 0, so the D3D12 backend writes a `Tex1D` or
`Tex2D` view of a later layer, and a `Cube` view of a cube other than the first, in the array form
with one layer or one cube (see Mapping).
[`rojoRHI::texture`](05-shader-abi-part2.md#rojorhitexture) requires the fetch function to match
the view's array form, and the native view there is an array view, so on D3D12 a shader reads such
a view only through the array function; reading it through the non-array one is undefined there.
Metal 4 and Vulkan view any layer in the non-array form. A portable caller views a layer other than
0 through a one-layer `Tex1DArray` or `Tex2DArray` view, or a one-cube `CubeArray` view, and reads
it through the array function. No tier diagnoses the mismatch: the core sees the view but not the
function a shader fetches it with.
#### Valid usage
- `VU-rojo-texture-0022` `usage` is exactly `Sampled` or exactly `Storage`, and the texture was
  created with that usage.
- `VU-rojo-texture-0023` `type` is compatible with the texture's type: a `Tex1D` or `Tex1DArray`
  view of a `Tex1D` or `Tex1DArray` texture; a `Tex2D` or `Tex2DArray` view of a `Tex2D`,
  `Tex2DArray`, `Cube` or `CubeArray` texture; a `Cube` view of a `Cube` or `CubeArray` texture; a
  `CubeArray` view of a `CubeArray` texture; a `Tex3D` view of a `Tex3D` texture.
- `VU-rojo-texture-0024` A `Tex1D`, `Tex2D` or `Tex3D` view covers one layer, a `Cube` view six
  faces, and a `CubeArray` view a multiple of six faces.
- `VU-rojo-texture-0025` `format` is `Undefined`, the texture's format, or that format's sRGB or
  linear counterpart.
- `VU-rojo-texture-0026` A `Storage` view covers exactly one mip, and its texture has `samples` 1.
- `VU-rojo-texture-0027` `aspect` is `Color` for a color format. For a depth format, `aspect` is
  `Depth`, or, with the texture's format `D32FloatS8` only, `Stencil`; `format` is then
  `Undefined` or the texture's own format, and a `Stencil` view is `Sampled`.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Descriptor | `MTL::TextureViewDescriptor`; an sRGB or linear partner view needs no flag, and the stencil plane of a `Sampled` `D32FloatS8` texture needs `MTL::TextureUsagePixelFormatView` at creation | `D3D12_SHADER_RESOURCE_VIEW_DESC` or `D3D12_UNORDERED_ACCESS_VIEW_DESC`; reinterpretation through castable formats at creation | `VkImageViewCreateInfo`; reinterpretation through `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and a format list |
| Layers | `levels` and `slices` of the view, in any view type | layer 0 of a `Tex1D` or `Tex2D` view, multisample or not, and faces 0 to 5 of a `Cube` view take the non-array dimension (`TEXTURE1D`, `TEXTURE2D`, `TEXTURE2DMS`, `TEXTURECUBE`), which names no layer and views slice 0; a later layer of a texture with more layers takes the array dimension with `ArraySize` 1, and a later cube `TEXTURECUBEARRAY` with `First2DArrayFace` at it and `NumCubes` 1; the layer-0 form reads through the non-array function with no dimension-mismatch message under GPU-based validation on an RTX 3080 Ti | `baseArrayLayer` of `VkImageSubresourceRange`, in any view type |
| Aspect | stencil through an `MTL::PixelFormatX32_Stencil8` view | `DXGI_FORMAT_X32_TYPELESS_G8X24_UINT`, with plane slice 1 for a `TEXTURE2D` or `TEXTURE2DARRAY` view; a `TEXTURECUBE`, `TEXTURECUBEARRAY`, `TEXTURE2DMS` or `TEXTURE2DMSARRAY` view has no plane slice, and the format alone selects the stencil plane, which the debug layer accepts on WARP; a shader read through such a view is unverified | `VK_IMAGE_ASPECT_DEPTH_BIT` or `VK_IMAGE_ASPECT_STENCIL_BIT` |
| Cost | native | native | native |

### `Device::createView`
```cpp
Result<ViewIndex> Device::createView(Texture texture, const TextureViewDesc& desc) noexcept;
```
Allocates an RHI-assigned slot in the view heap and writes a view of `texture` into it. The view
takes effect for work submitted after the call. [`Device::destroy`](02-device-part2.md#devicedestroy)
releases the slot through the deferred path, so a slot is never reused while unretired work may
read it. A full view heap is an error result.
#### Valid usage
- `VU-rojo-texture-0028` `texture` is destroyed only after every slot holding a view of it has been
  destroyed, released or rewritten.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::Texture::newTextureView(format, type, levels, slices)` or the texture itself, its `MTL::Texture::gpuResourceID()` written into the ID table | `ID3D12Device::CreateShaderResourceView` or `CreateUnorderedAccessView` at the slot's handle in the shader-visible `CBV_SRV_UAV` heap | `vkWriteResourceDescriptorsEXT` into the resource heap, from a `VkImageViewCreateInfo` as `VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE` or `VK_DESCRIPTOR_TYPE_STORAGE_IMAGE`, with the layout `VK_IMAGE_LAYOUT_GENERAL`; no `VkImageView` is created. Android floor: `vkCreateImageView`, then `vkUpdateDescriptorSets` of the slot in the array of the view's usage |
| Cost | cheap: one view object and one 8-byte table write | native | native on the desktop floor; cheap on the Android floor: the slot lock, one device mutex, a native create and a set update |

### `ViewIndex`
```cpp
enum class ViewIndex : uint32_t {};
```
A 32-bit index into the global view heap, stored in shader data with `std::to_underlying`. An
index taken from an [`IndexRange`](04-textures-and-heaps-part2.md#indexrange) is its `base` plus
an offset below its `count`. A shader fetches a view index only as the type and access of the view
in its slot, and never fetches an empty or released slot; these shader-side requirements are stated
with [`rojoRHI::texture`](05-shader-abi-part2.md#rojorhitexture), and no tier diagnoses them.
#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Fetch | 8-byte `MTL::ResourceID` loaded from the hidden ID table | `ResourceDescriptorHeap[index]` | resource descriptor heap index; on the Android floor, an element of the set's sampled or storage image array |
| Cost | cheap: one extra 8-byte load, measured at about 3% for `read` and 7.5% for `sample` in a fetch-only kernel | native | native |

## Transient textures

`TextureUsage::Transient`, since 1.4.4, marks an attachment that has contents only inside a render
pass. Every backend accepts it and enforces the same rules. A valid program is valid on every
backend, except that combining `Transient` with `AttachmentRead` stays behind
`Capabilities::colorAttachmentRead` (`VU-rojo-texture-0047`).

**Creation.** Allowed usages are `RenderTarget` (optionally with `AttachmentRead`) or
`DepthStencil` (`VU-rojo-texture-0048`, `0009`, `0046`), at any supported sample count and
attachment format (`VU-rojo-texture-0007`, `0010`). It is a single-mip `Tex2D`
(`VU-rojo-texture-0049`), with one layer by `VU-rojo-texture-0005`. It is dedicated only:
`Device::placementRequirements` (`VU-rojo-heap-0007`) and heap placement (`VU-rojo-heap-0008`)
forbid it, and initial data is barred without `Sampled` (`VU-rojo-texture-0020`). A swapchain
image carries `RenderTarget` alone, so it is never `Transient`.

**In a pass.** On [`ColorAttachment`](07-command-recording.md#colorattachment) and
[`DepthAttachment`](07-command-recording.md#depthattachment), load actions are `Clear` or
`DontCare` and store actions are `DontCare`, including stencil on `Format::D32FloatS8`
(`VU-rojo-cmd-0089`, `0091`); on `D32Float` and `D16Unorm`, `stencilLoad` and `stencilStore` are
ignored. It may be a resolve source (the resolve still runs) or a 1.4.3
`ColorAttachment::readInPass` target, never a resolve destination (`VU-rojo-cmd-0090`).

**Contents and reuse.** It starts in `Layout::Undefined` with undefined contents, which remain
undefined before a pass that does not clear it, after a pass ends, and between passes. Passes
perform no transition, so a subresource stays in its attachment layout (`ColorAttachment`,
`DepthStencilWrite`, or `AttachmentRead` with that usage). Reuse in a later pass needs a barrier
(`VU-rojo-sync-0021`, `0024`) on a `Graphics` list (`VU-rojo-sync-0029`) unless a fence orders the
passes (changing the layout still needs a texture barrier): a texture barrier from that attachment
layout or from `Layout::Undefined`, or a global barrier when the layout stays the same. `Undefined`
as `oldLayout` discards the contents, names `Access::None` (`VU-rojo-sync-0016`), and still orders
the earlier pass through `srcStage` (`VU-rojo-sync-0024`).

**Outside a pass.** Copies (`copyBufferToTexture`, `copyTextureToBuffer`, `copyTexture`) and
`clearTexture` forbid `Transient` (`VU-rojo-cmd-0092` to `0095`). Without `Sampled`, `Storage` or
`Sparse`, views and sampling (`VU-rojo-texture-0022`, `0034`), sparse operations
(`VU-rojo-sparse-0001`, `0003`), upscaler inputs and outputs (`VU-rojo-upscale-0013`, `0014`) and
declared shader accesses (`VU-rojo-diag-0005`) are already barred. Barriers stay explicit on
`Graphics` lists and keep to those attachment layouts, plus `Undefined` as `oldLayout`, never
`General`, `CopySrc` or `CopyDst` (`VU-rojo-sync-0029`).

**Backends and memory accounting.** On Vulkan (both floors), a `Transient` texture sets
`VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT`, no transfer usages and no
`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, skips the first transition to `GENERAL`, and tries a
dedicated unmapped lazily allocated allocation where an eligible type is accepted (preferring
device-local lazily allocated, then lazily allocated; types with excluded properties, protected
or AMD debug flags, do not count), falling back on absence or `OutOfMemory` to the ordinary
`Memory::Gpu` allocator (block suballocation, or a dedicated allocation when required,
preferred, or over half a block). From 1.5.2, Metal 4 requests `MTL::StorageModeMemoryless` for a
`Transient` texture, which saves the memory where the device leaves it unbacked (before 1.5.2 it
allocated ordinary `Memory::Gpu` storage and reported `Capabilities::memorylessAttachments`
`false`; iOS is *unverified*). D3D12 allocates ordinary
`Memory::Gpu` storage; Null keeps only the texture record, with no backing storage.
[`Counters::gpuAllocations`](14-diagnostics.md#counters) counts a `Transient` texture even where
it has no memory, like any other texture; `Counters` reports no texture byte count. On Vulkan,
budget-headroom steering
checks `VkMemoryRequirements::size` for a dedicated lazy or dedicated fallback allocation, skips
the query when reusing an existing block, and checks the new block's size when opening one.

**Warnings.** A `Transient` texture **may** take no memory; the interface never promises that it
does. On Vulkan, a driver may back lazily allocated memory whenever it needs to; the lazily
allocated path has run on no device (*unverified*), and whether a phone leaves it unbacked or when
it backs it is *unverified*. A pass with very much geometry may run slower or be lost (measured with
tiny discarded triangles on an Apple M4 Pro; the error Metal reported there was a timeout, the cause
is not shown, and how much geometry a slower device takes is *unverified*; nothing of the kind is
measured on Vulkan). As measured through RojoRHI there, a lost pass produces none of its output,
stored targets and buffers written in the pass included; its fence is signalled as usual, and later
submissions work. Release builds report nothing; in a Debug build, a device created with
`DeviceDesc::validation` reports a failed commit's `MTL4::CommitFeedback` error through the message
callback at `Error` severity, perhaps after the fence is signalled.

**What ran where.** The rules have a death test each, on Null and on Metal 4. In 1.4.4, the
conformance cases ran on ordinary `Memory::Gpu` storage on Metal 4 (Apple M4 Pro), on D3D12 and on
Vulkan with both descriptor bindings (NVIDIA GeForce RTX 3080 Ti), and on the Android x86_64
emulator; the case that reads the attachment in its pass skips on D3D12 and on the emulator, where
`Capabilities::colorAttachmentRead` is `false`. Neither the RTX 3080 Ti nor the emulator has a
lazily allocated memory type. On the RTX 3080 Ti a test treats an ordinary type as one and passes,
with the fallback when that type is out of memory. No phone, no iOS device, and no other Apple GPU
has run any of it. For 1.5.2 the conformance cases pass on Metal 4 with memoryless storage (Apple
M4 Pro), also with counted draws after a direct draw in the pass and with scopes inside it, which
write no timestamp on Metal 4 (Apple's header says a precise timestamp may split an encoder, which
in the middle of a pass could lose attachments that have no memory); the pass's own timestamps on
other Apple GPUs and iOS are *unverified*. The heavy-geometry result on Apple
M4 Pro is from RojoRHI as well as the native Metal 4 program.

**Heap aliasing advice.** Where
[`Capabilities::memorylessAttachments`](02-device-part2.md#capabilities) is `false`, a renderer that
places attachments in a heap uses more memory with `Transient`, which cannot be placed
(`VU-rojo-heap-0008`). Read the capability first and keep the heap there.
