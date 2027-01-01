# 04. Textures and heaps

**Status**: Accepted
**API version**: 1.6.0

This chapter specifies textures, texture views and the global view heap. Samplers, caller-owned
index ranges and their release continue in [part 2](04-textures-and-heaps-part2.md); texture views
and transient attachments continue in [part 3](04-textures-and-heaps-part3.md). Placement is
defined in [memory and buffers, part 2](03-memory-and-buffers-part2.md), residency in
[memory and buffers](03-memory-and-buffers.md), extents in [fundamentals](01-fundamentals.md),
formats in [formats and limits](15-formats-and-limits.md), size limits in
[formats and limits, part 2](15-formats-and-limits-part2.md), barriers and layouts in
[synchronization](09-synchronization.md). Creation functions are free-threaded.

A texture is used directly as an attachment, as a copy endpoint and in barriers. A shader reaches
it only through a view index: views and samplers are 32-bit indices into two global heaps, stored
as `uint32` fields in roots and other shader data and fetched through the
[shader ABI](05-shader-abi.md). Heap sizes are reported by
[`Device::capabilities`](02-device.md#devicecapabilities); the D3D12 floor gives one million
resource descriptors and 2,048 samplers. A texture created without initial data starts in
`Layout::Undefined`; one created with initial data starts in `Layout::ShaderRead`, which the
graphics and compute queues both accept
([cross-queue handoff](09-synchronization-part2.md#cross-queue-handoff)). A Copy list finds a
texture created without initial data, neither placed, `Sparse` nor `Transient`, in
`Layout::General` at its first use or barrier there, when no use or barrier on any queue reached it
first ([`Layout`](09-synchronization.md#layout)).

On Metal 4 a view index reads a CPU-written table of 8-byte `MTL::ResourceID`s that the backend
binds at a reserved argument-table slot. A
prototype measured it against the contiguous
`base + i` resource IDs of a `MTL::TextureViewPool`, which is faster on the GPU but rests on
undocumented ID arithmetic, and the documented table was kept.

### `TextureType`
```cpp
enum class TextureType : uint8_t {
    Tex1D, Tex1DArray, Tex2D, Tex2DArray, Tex3D, Cube, CubeArray,
};
```
For `Cube` and `CubeArray`, array layers count faces, six per cube, in the order +X, -X, +Y, -Y,
+Z, -Z. Multisampling is a property of `TextureDesc::samples`, not a separate type.
#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Type | `MTL::TextureType1D`, `MTL::TextureType1DArray`, `MTL::TextureType2D`, `MTL::TextureType2DArray`, `MTL::TextureType2DMultisample`, `MTL::TextureType2DMultisampleArray`, `MTL::TextureType3D`, `MTL::TextureTypeCube`, `MTL::TextureTypeCubeArray`; array length counts cubes; a 1D type has one mip | `D3D12_RESOURCE_DIMENSION_TEXTURE1D`, `TEXTURE2D`, `TEXTURE3D`; a cube is a 2D array of 6n layers | `VK_IMAGE_TYPE_1D`, `2D`, `3D`; cubes with `VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT` |
| Cost | native | native | native |

### `TextureUsage`
```cpp
enum class TextureUsage : uint32_t {
    None         = 0,
    Sampled      = 1u << 0,   // read through a sampled view
    Storage      = 1u << 1,   // read or written through a storage view
    RenderTarget = 1u << 2,   // color attachment
    DepthStencil = 1u << 3,   // depth-stencil attachment
    Sparse       = 1u << 4,   // reserved: no backing memory until tiles are mapped
    AttachmentRead = 1u << 5, // a fragment reads it as a color attachment of its pass; since 1.4.3
    Transient      = 1u << 6, // lives only inside render passes; since 1.4.4
};
constexpr TextureUsage operator|(TextureUsage, TextureUsage) noexcept;
constexpr TextureUsage operator&(TextureUsage, TextureUsage) noexcept;
```
Every texture but a `Transient` one is a copy source and destination without a flag. Tiles of a
`Sparse` texture are mapped through [sparse resources](13-sparse.md).
Sparse support is reported by [`Device::capabilities`](02-device.md#devicecapabilities): on Metal 4
it is `MTL::Device::supportsPlacementSparse()`, whose devices and systems [sparse
resources](13-sparse.md) names.

A fragment may read a texture with `AttachmentRead`, at its own pixel, while the texture is a color
attachment of the open pass
([command recording](07-command-recording-part4.md#reading-a-color-attachment-in-its-pass)). On
Vulkan's desktop floor the backend writes one descriptor for each view such a texture can attach,
one a mip and layer, when the texture is created, and frees them when it retires. They come from a
range of 4,096 slots of the resource heap that is the feature's own, outside `Limits::maxViews`,
and no `Limits` field reports it: `Device::createTexture` returns `ErrorCategory::OutOfMemory` when
the range cannot hold a texture's descriptors. Metal 4 and Vulkan on the Android floor write
nothing at creation.

`Transient`, since 1.4.4, marks an attachment whose contents exist only inside a render pass;
[`transient textures`](04-textures-and-heaps-part3.md#transient-textures) states its lifetime,
reuse, backend behaviour, memory accounting, warnings and heap-aliasing advice.
#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Flags | `MTL::TextureUsageShaderRead`, `MTL::TextureUsageShaderWrite`, `MTL::TextureUsageRenderTarget`; none for `AttachmentRead`; none for `Transient` (`MTL::StorageModeMemoryless`) | `D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS`, `ALLOW_RENDER_TARGET`, `ALLOW_DEPTH_STENCIL`; `DENY_SHADER_RESOURCE` for a depth texture without `Sampled`; `AttachmentRead` is unavailable; none for `Transient` | `VK_IMAGE_USAGE_SAMPLED_BIT`, `STORAGE_BIT`, `COLOR_ATTACHMENT_BIT`, `DEPTH_STENCIL_ATTACHMENT_BIT`, `INPUT_ATTACHMENT_BIT` for `AttachmentRead`, `TRANSIENT_ATTACHMENT_BIT` for `Transient` (with no `TRANSFER_SRC_BIT`, `TRANSFER_DST_BIT`, `SAMPLED_BIT` or `STORAGE_BIT`); otherwise always `TRANSFER_SRC_BIT` and `TRANSFER_DST_BIT` |
| Cost | native | native | native |

### `TextureDesc`
```cpp
struct TextureDesc {
    TextureType type = TextureType::Tex2D;   // Tex1D, Tex2D, Tex3D, Cube, and array forms
    Format format = Format::Undefined;
    Extent3D extent;                         // texels of mip 0
    uint32_t mips = 1, layers = 1, samples = 1;
    TextureUsage usage = TextureUsage::None; // one or more TextureUsage bits
    std::string_view label;                  // empty: a rojorhi.-prefixed default
};
```
`Format` is defined in [formats and limits](15-formats-and-limits.md#format) and `Extent3D` in
[fundamentals](01-fundamentals.md#extent3d). `layers` counts array layers; for cube types it counts
faces. With `Transient`, `VU-rojo-texture-0009` and `0046` allow `AttachmentRead` only with
`RenderTarget`, `VU-rojo-texture-0047` keeps it behind `Capabilities::colorAttachmentRead`, and
`VU-rojo-texture-0007` and `0010` accept any supported sample count and attachment format.
#### Valid usage
- `VU-rojo-texture-0001` `format` is not `Format::Undefined`.
- `VU-rojo-texture-0002` Every extent component is at least 1 and at most the dimension limit for
  `type` in [limits](15-formats-and-limits-part2.md#limits).
- `VU-rojo-texture-0003` `extent.height` is 1 for `Tex1D` and `Tex1DArray`, and `extent.depth` is 1
  for every type except `Tex3D`.
- `VU-rojo-texture-0004` `extent.width` equals `extent.height` for `Cube` and `CubeArray`.
- `VU-rojo-texture-0005` `layers` is 1 for `Tex1D`, `Tex2D` and `Tex3D`, 6 for `Cube`, a positive
  multiple of 6 for `CubeArray`, and at least 1 for the other array types.
- `VU-rojo-texture-0006` `mips` is at least 1 and at most
  floor(log2(max(width, height, depth))) + 1.
- `VU-rojo-texture-0042` `mips` is 1 for `Tex1D` and `Tex1DArray`, because Metal has no mipmapped
  one-dimensional textures.
- `VU-rojo-texture-0007` `samples` is 1, 2, 4 or 8 and is supported for `format`.
- `VU-rojo-texture-0008` When `samples` is greater than 1, `type` is `Tex2D` or `Tex2DArray`, `mips`
  is 1, and `usage` contains neither `Storage` nor `Sparse`.
- `VU-rojo-texture-0009` `usage` is not `None` and does not contain both `RenderTarget` and
  `DepthStencil`.
- `VU-rojo-texture-0010` Each usage bit is supported for `format`: `DepthStencil` only for a
  depth or stencil format, `RenderTarget` only where the format capabilities report
  `colorAttachment`, and `Storage` only where they report `storageRead` or `storageWrite`.
- `VU-rojo-texture-0011` `type` is not `Tex3D` when `usage` contains `DepthStencil`.
- `VU-rojo-texture-0012` `usage` contains `Sparse` only when `Device::capabilities` reports sparse
  resources.
- `VU-rojo-texture-0039` `layers` is at most `Limits::maxTextureLayers`; for cube types each face
  counts as a layer.
- `VU-rojo-texture-0046` `usage` contains `AttachmentRead` only together with `RenderTarget`.
- `VU-rojo-texture-0047` `usage` contains `AttachmentRead` only where
  `Capabilities::colorAttachmentRead` is true.
- `VU-rojo-texture-0048` When `usage` contains `Transient`, it contains `RenderTarget` or
  `DepthStencil` and contains no other usage bit except `AttachmentRead`.
- `VU-rojo-texture-0049` When `usage` contains `Transient`, `type` is `TextureType::Tex2D` and
  `mips` is 1.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Descriptor | `MTL::TextureDescriptor` with `MTL::StorageModePrivate`, or `MTL::StorageModeMemoryless` for `Transient` | `D3D12_RESOURCE_DESC1` | `VkImageCreateInfo` with `VK_IMAGE_TILING_OPTIMAL`; for `Transient`, no `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and no format list |
| Cost | native | native | native |

### `TextureData`
```cpp
struct TextureData {
    std::span<const std::byte> bytes;   // empty: the subresource stays undefined
    uint64_t bytesPerRow = 0;           // distance between rows of texels or compressed blocks
    uint64_t bytesPerImage = 0;         // distance between depth slices of a Tex3D mip; else 0
};
```
One `TextureData` describes one subresource of the initial contents. Rows of a block-compressed
format are rows of blocks, counted with rounding up. The caller states the strides because only the
caller knows whether its rows are padded. The stride rules apply when `bytes` is not empty. The
size `bytes` must hold is `bytesPerImage * (depth - 1)` for a `Tex3D` mip (none otherwise), plus
`bytesPerRow * (rows - 1)`, plus one packed row, where `depth` and `rows` are those of the
subresource's mip; the last row is not padded to the stride. In a `Tex3D` mip, a
`bytesPerRow * rows` product that overflows 64 bits violates `VU-rojo-texture-0014`; any other
overflow in the implied size violates `VU-rojo-texture-0015`.
#### Valid usage
- `VU-rojo-texture-0013` `bytesPerRow` is at least the packed row size of the subresource and a
  multiple of the format's texel or block size.
- `VU-rojo-texture-0014` For a `Tex3D` mip, `bytesPerImage` is at least `bytesPerRow` times the
  rows of one slice; otherwise `bytesPerImage` is 0.
- `VU-rojo-texture-0015` A non-empty `bytes` holds at least the bytes the strides imply for the
  whole subresource.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Strides | `sourceBytesPerRow` and `sourceBytesPerImage` arguments of the staged `MTL4::ComputeCommandEncoder::copyFromBuffer` | `D3D12_SUBRESOURCE_FOOTPRINT::RowPitch`; staging repacks rows to `D3D12_TEXTURE_DATA_PITCH_ALIGNMENT` | staging repacks rows and images tightly; `VkDeviceMemoryImageCopyKHR::addressRowLength` and `addressImageHeight` are 0 (on the Android floor `VkBufferImageCopy2::bufferRowLength` and `bufferImageHeight`) |
| Cost | native | cheap: rows are repacked to a 256-byte pitch | cheap: rows are repacked tightly |

### `SubresourceRange`
```cpp
inline constexpr uint32_t kAllMips = ~0u;
inline constexpr uint32_t kAllLayers = ~0u;
struct SubresourceRange {
    uint32_t baseMip = 0, mipCount = kAllMips;        // kAllMips: through the last mip
    uint32_t baseLayer = 0, layerCount = kAllLayers;  // kAllLayers: through the last layer
};
```
Names the mips and array layers a view or a [texture barrier](09-synchronization.md) covers. The
default covers the whole texture; layers of cube types are faces.
#### Valid usage
- `VU-rojo-texture-0016` `mipCount` and `layerCount` are not 0.
- `VU-rojo-texture-0017` `baseMip` plus `mipCount`, unless `kAllMips`, is at most the texture's
  `mips`; `baseLayer` plus `layerCount`, unless `kAllLayers`, is at most its `layers`.
- `VU-rojo-texture-0041` `baseMip` is less than the texture's `mips`, and `baseLayer` is less than
  its `layers`.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Range | `NS::Range` levels and slices of a texture view; ignored by barriers | view mip and array fields, `D3D12_BARRIER_SUBRESOURCE_RANGE` | `VkImageSubresourceRange` |
| Cost | native | native | native |

### `Device::createTexture`
```cpp
Result<Texture> Device::createTexture(const TextureDesc& desc,
                                      std::span<const TextureData> initial = {},
                                      Placement placement = {}) noexcept;
```
Creates a texture, labels it and adds it to the residency set. A non-null `placement.heap` creates
it inside that heap (see [`Placement`](03-memory-and-buffers-part2.md#placement)). `initial` holds
one entry per subresource, ordered by layer and then by mip within a layer (index
`mip + layer * mips`). Without initial data the texture starts in `Layout::Undefined`, and a Copy
list finds it in `Layout::General` at its first use or barrier when no use or barrier on any queue
reached it first, unless it is placed, `Sparse` or `Transient`. With initial data the backend
stages and copies it and transitions the texture; the copy completes and is visible before any work
submitted after the call returns, and the texture starts in `Layout::ShaderRead`. For a `Transient`
texture, initial data is barred by `VU-rojo-texture-0020` (no `Sampled`), `placementRequirements`
by `VU-rojo-heap-0007` and heap placement by `VU-rojo-heap-0008`. Out of memory, an unsupported
format and a native refusal are error results.

Metal 4 refuses some textures with `ErrorCategory::Unsupported`. Since 1.6.0 it refuses
`RenderTarget` usage in `Tex1D` and `Tex1DArray`, because Metal has no render pass attachment of a
1D type (observed on one Apple M4 Pro through Metal's validation layer; other Apple GPUs and iOS are
*unverified*). It also refuses depth formats in `Tex1D`, `Tex1DArray` and `Tex3D`, and some
[block-compressed formats](15-formats-and-limits-part3.md#block-compressed-formats) in those types.
D3D12 and Vulkan render to a `Tex1D` and to a layer of a `Tex1DArray` (observed with `RGBA8Unorm` on
one NVIDIA GeForce RTX 3080 Ti, driver 621.14; other vendors, Linux and Android are *unverified*).
#### Valid usage
- `VU-rojo-texture-0018` `initial` is empty or has exactly `desc.mips * desc.layers` entries.
- `VU-rojo-texture-0019` `initial` is empty when `desc.usage` contains `Sparse`.
- `VU-rojo-texture-0020` `initial` is empty unless `desc.usage` contains `Sampled`.
- `VU-rojo-texture-0021` `initial` is empty when `desc.samples` is greater than 1.
- `VU-rojo-texture-0040` `initial` is empty when `desc.format` is `Format::D32FloatS8`, which has
  no packed texel size.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Allocation | `MTL::Device::newTexture(descriptor)` (with `MTL::StorageModeMemoryless` for `Transient`); placed: `MTL::Heap::newTexture(descriptor, offset)` | `ID3D12Device10::CreateCommittedResource3` (for `Transient` too) with `D3D12_BARRIER_LAYOUT_COMMON`, the one layout a copy queue accesses, or `D3D12_BARRIER_LAYOUT_COPY_DEST` when `initial` is not empty; placed: `CreatePlacedResource2`; sparse: `CreateReservedResource2` | `vkCreateImage` with `VK_IMAGE_LAYOUT_UNDEFINED`, `vkAllocateMemory`, `vkBindImageMemory`; a texture without initial data that is neither placed, sparse nor `Transient` is then moved from `VK_IMAGE_LAYOUT_UNDEFINED` to `VK_IMAGE_LAYOUT_GENERAL` by a staged barrier, the layout a Copy list finds it in. On both floors, a `Transient` texture sets `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT`, sets no transfer usages and no `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, skips that transition, and tries a dedicated unmapped `vkAllocateMemory` of an eligible lazily allocated type (preferring `VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT \| VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`, then `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`, excluding protected and AMD debug types), falling back to ordinary `Memory::Gpu` storage (block suballocation or dedicated allocation) when no eligible type is accepted or lazy allocation fails with `OutOfMemory`; the lazily allocated path has run on no device (*unverified*) |
| Initial data | staged `MTL4::ComputeCommandEncoder::copyFromBuffer` into the texture; no layout | created in `D3D12_BARRIER_LAYOUT_COPY_DEST`; `GetCopyableFootprints`, staged `CopyTextureRegion`, then a texture barrier from `D3D12_BARRIER_LAYOUT_COPY_DEST` to the generic `D3D12_BARRIER_LAYOUT_SHADER_RESOURCE`, which direct and compute queues both accept | a staged barrier from `VK_IMAGE_LAYOUT_UNDEFINED` to `VK_IMAGE_LAYOUT_GENERAL`, then staged `vkCmdCopyMemoryToImageKHR` (`vkCmdCopyBufferToImage2` on the Android floor); the image stays in `GENERAL`, the layout of `Layout::ShaderRead`; depth data as [`copyBufferToTexture`](07-command-recording-part3.md#commandlistcopybuffertotexture) has it |
| Cost | native | native | native |
