# 15. Formats and limits, part 3

**Status**: Accepted
**API version**: 1.4.0

This part defines what a device guarantees and reports for each format; the formats themselves are
in [part 1](15-formats-and-limits.md) and the numeric limits in
[part 2](15-formats-and-limits-part2.md). Notation, cost classes and valid-usage identifiers follow
[conventions](00-conventions.md). Values marked *unverified* come from vendor documentation or
research notes and have not been measured on hardware; a backend reports what its device actually
supports, and the reference value changes only through a new API version.

## Format capabilities

### Guaranteed capabilities

Every device that meets a desktop hardware floor supports at least the
following; anything outside it is reported by `Device::formatCapabilities`. Vulkan on Android
guarantees [less](#guaranteed-capabilities-on-android). The table is read from
the Apple7 pixel-format capability tables and the D3D12 required format support at feature level
12_2 (the hardware floor). Every row is checked on Metal 4
hardware by `Tests/Conformance/FormatConformanceTests.cpp`, which exercises each capability a device
reports for each format; on D3D12 it runs on WARP
and on an RTX 3080 Ti. A "no" is unsupported on
every backend in this version; "reported" varies by device.

| `Format` | Sampled | Linear filter | Storage read | Storage write | Color attachment and blend | Depth attachment |
|---|---|---|---|---|---|---|
| `BGRA8Unorm` | yes | yes | reported | reported | yes | no |
| `RGBA8Unorm` | yes | yes | yes | yes | yes | no |
| `RGBA8Unorm_sRGB` | yes | yes | no | no | yes | no |
| `RGBA16Float` | yes | yes | yes | yes | yes | no |
| `RG16Float` | yes | yes | reported | yes | yes | no |
| `R8Unorm` | yes | yes | yes | yes | yes | no |
| `BC1Unorm`, `BC1Unorm_sRGB` | yes | yes | no | no | no | no |
| `D32Float` | yes | reported | no | no | no | yes |
| `R16Float` | yes | yes | yes | yes | yes | no |
| `R32Float` | yes | reported | yes | yes | reported | no |
| `D32FloatS8` | yes, depth aspect | reported | no | no | no | yes |
| `RGB10A2Unorm` | yes | yes | reported | reported | yes | no |
| `R8Uint`, `R16Uint`, `R32Uint` | yes | no | yes | yes | yes, never blended | no |
| `RG16Uint`, `RG32Uint` | yes | no | reported | yes | yes, never blended | no |
| `RGBA8Uint`, `RGBA16Uint`, `RGBA32Uint` | yes | no | yes | yes | yes, never blended | no |
| `RG8Unorm`, `R16Unorm`, `RG16Unorm`, `RGBA16Unorm` | yes | yes | reported | yes | yes | no |
| `RG32Float` | yes | reported | reported | yes | yes | no |
| `RGBA32Float` | yes | reported | yes | yes | yes | no |
| `RG11B10Float` | yes | yes | reported | yes | yes | no |
| `RGB9E5Float` | yes | yes | no | reported | reported | no |
| `D16Unorm` | yes | yes | no | no | no | yes |
| `BC3Unorm`, `BC3Unorm_sRGB`, `BC4Unorm`, `BC5Unorm`, `BC7Unorm`, `BC7Unorm_sRGB` | yes | yes | no | no | no | no |
| `BC6HUfloat`, `BC6HFloat` | yes | yes | no | no | no | no |

Linear filtering of `R32Float` on Metal 4 follows `supports32BitFloatFiltering`, and filtering of
depth formats follows the device family (*unverified*). The storage reads of `RGBA8Unorm`,
`RGBA16Float`, `R16Float` and `R8Unorm` are "yes" because the floor requires D3D12's
`TypedUAVLoadAdditionalFormats` capability, which loads that set together, and Metal 4 read-write
texture tier 2; `createDevice` ([device](02-device.md)) checks both. Without them only `R32Float`
loads would be unconditional. `RG16Float` and `RGB10A2Unorm` are outside both sets and are queried
on their own, so their storage reads are reported. Storage writes of `RG16Float` are guaranteed
while its reads are reported; a format that reports `storageWrite` without `storageRead` is written
through the write-only accessors (`rojoRHI::wTexture*`, [shader ABI](05-shader-abi-part2.md)).
Metal 4 reports exactly that for `BGRA8Unorm`, `RGB10A2Unorm` and `RG16Float`. On Vulkan
`R16Float`, `RG16Float` and `R8Unorm` storage needs `shaderStorageImageExtendedFormats`.
The unsigned-integer rows are read from the same two tables: Apple's Metal Feature Set Tables of 23
October 2026 give every one of the eight formats Write and Color, and none of Filter, Blend and
Resolve, in the Apple7 column and every later one, and note that any kernel can read a texture of
any pixel format; Microsoft's format support for Direct3D feature level 12.1 hardware requires
shader load, render target and typed UAV store for each and disallows sampling, blending and
multisample resolve. Their storage reads are "yes" for the six formats in both the set
`TypedUAVLoadAdditionalFormats` loads and Metal's read-write texture tiers (`R32Uint` in tier 1,
the other five in tier 2), and "reported" for `RG16Uint` and `RG32Uint`, which D3D12 queries one
by one and Metal's tiers leave out. These rows are checked on hardware by
`Tests/Conformance/FormatConformanceTests.cpp` when a backend first reports the formats. On Vulkan
`R8Uint`, `R16Uint` and `RG16Uint` storage needs `shaderStorageImageExtendedFormats`.
The normalized, float and depth rows of 1.2.0 come from those tables too (Apple's pages 11 to 15).
`RG32Float` and `RGBA32Float` filter where `R32Float` does. Of their storage reads only
`RGBA32Float`'s is "yes", being in both sets; D3D12 queries the others one by one and Metal's tiers
leave them out.
`RGB9E5Float` is written and rendered to on Metal 4. On D3D12 a driver reports its render target
and its typed unordered access together or not at all, so both cells are "reported"; the NVIDIA
GeForce RTX 3080 Ti on driver 621.14 reports neither.
`D16Unorm` filters on both, unlike `D32Float`: Apple's table gives `Depth16Unorm` Filter in every
column, and D3D12 samples it through an `R16_UNORM` view. Vulkan
1.4.368 requires less: no image feature but storage of its three 16-bit normalized formats, no color
attachment of `B10G11R11_UFLOAT_PACK32`, no blending of the two 32-bit float formats and no linear
filter of a depth format, so the desktop Vulkan floor is what guarantees those cells there.
The BC3 to BC7 rows are BC1's row: Apple's table gives the BC formats Filter and nothing to write
or render to, Microsoft's requires sampling them at any filter and disallows a render target and an
unordered-access view, and Vulkan's `textureCompressionBC` covers all of them with BC1.
Multisampling, resolve and sparse residency are reported per device and are not part of the floor.
Linear filtering of an sRGB format decodes each texel to linear before it filters, and the result is
within one 8-bit step, 1/255, of the exact linear mean: filtering units decode at a limited
precision, and an RTX 3080 Ti returns its means on a grid of 1/512.

### Guaranteed capabilities on Android

On Android a cell is guaranteed only where Vulkan 1.3 requires it. Two depth formats are the
design's own exceptions, since Vulkan requires neither by name: device creation refuses a device
without `D32Float` as a depth attachment, or without `D32FloatS8` as a depth attachment whose depth
aspect can be sampled. A row of the table above that is not listed here holds cell for cell.

| `Format` | Guaranteed on Android | "yes" above, reported on Android |
|---|---|---|
| `BC1Unorm`, `BC1Unorm_sRGB`, `BC3Unorm`, `BC3Unorm_sRGB`, `BC4Unorm`, `BC5Unorm`, `BC6HUfloat`, `BC6HFloat`, `BC7Unorm`, `BC7Unorm_sRGB` | nothing | sampled, linear filter |
| `R16Unorm`, `RG16Unorm`, `RGBA16Unorm` | nothing | sampled, linear filter, storage write, color attachment and blend |
| `RG32Float` | sampled, storage write, color attachment | blend |
| `RGBA32Float` | sampled, storage read and write, color attachment | blend |
| `RG11B10Float` | sampled, linear filter, storage write | color attachment and blend |
| `D16Unorm` | sampled, depth attachment | linear filter |

### `FormatCapabilities`

```cpp
struct FormatCapabilities {
    bool sampled = false;          // readable through a Sampled view
    bool filterLinear = false;     // linear minification and magnification filtering
    bool storageRead = false;      // readable through a Storage view
    bool storageWrite = false;     // writable through a Storage view
    bool colorAttachment = false;  // usable as a ColorAttachment texture
    bool blend = false;            // blendable as a color attachment
    bool depthAttachment = false;  // usable as a DepthAttachment texture
    bool resolve = false;          // usable as a ColorAttachment resolve target
    bool sparse = false;           // creatable with TextureUsage::Sparse
    uint32_t sampleCounts = 1;     // bit i set: 1 << i samples supported; bit 0 always set
};
```

`FormatCapabilities` states what one device supports for one format. A member is `true` only when
every operation it names is supported for every texture type the device can create in that
format. `sampleCounts` lists supported sample counts for attachments; a count missing from it is
invalid in `TextureDesc::samples` for that format. Every value is at least the guaranteed
capability in the table above, or on Android what
[its section](#guaranteed-capabilities-on-android) keeps of it. Capabilities are fixed for the
lifetime of the device.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Source | Apple7+ feature set tables keyed by `supportsFamily`, refined by `supports32BitFloatFiltering` and `supportsTextureSampleCount`; `supportsBCTextureCompression` is part of the floor `createDevice` checks | `D3D12_FEATURE_FORMAT_SUPPORT` (`Support1`, `Support2`) | `VkFormatProperties3` optimal tiling features |
| Sample counts | `supportsTextureSampleCount` per count | `D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS` per count | `vkGetPhysicalDeviceImageFormatProperties2` |
| Sparse | `supportsPlacementSparse` and a nonzero `sparseTileSize` of the 2D type at `MTL::SparsePageSize64` | `D3D12_FORMAT_SUPPORT2_TILED`; a format with a stencil plane is never sparse: its stencil plane is a separate set of subresources that a `TileMapping` cannot name | `vkGetPhysicalDeviceSparseImageFormatProperties2` |
| Cost | cheap: backend-owned table, no per-format native query | native | native |

### `Device::formatCapabilities`

```cpp
FormatCapabilities Device::formatCapabilities(Format format) const noexcept;
```

Returns the capabilities of `format` on this device. The backend computes every format's
capabilities once at device creation, so the call is a table lookup that takes no lock and may be
made from any thread; [fundamentals](01-fundamentals.md) owns the threading contract. Whole-device
facts, such as upload-heap availability and upscalers, belong to `Capabilities` in
[device](02-device.md).

#### Valid usage
- `VU-rojo-format-0005` `format` is not `Format::Undefined`.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| At device creation | evaluate the family table for every format | `CheckFeatureSupport` for every format | `vkGetPhysicalDeviceFormatProperties2` for every format |
| Per call | array lookup | array lookup | array lookup |
| Cost | cheap: lookup in a backend-built table | native | native |
