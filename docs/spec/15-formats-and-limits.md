# 15. Formats and limits

**Status**: Accepted
**API version**: 1.6.0

This chapter defines the texture formats the interface names. The numeric limits every other chapter
checks against are in [part 2](15-formats-and-limits-part2.md), and what a device guarantees and
reports for each format is in [part 3](15-formats-and-limits-part3.md). Notation, cost classes and
valid-usage identifiers follow [conventions](00-conventions.md). Values marked *unverified* come
from vendor documentation or research notes and have not been measured on hardware; a backend
reports what its device actually supports, and the reference value changes only through a new API
version.

## Formats

### `Format`

```cpp
enum class Format : uint32_t {
    Undefined,        // no format
    BGRA8Unorm,       // 8-bit normalized BGRA color
    RGBA8Unorm,       // 8-bit normalized RGBA color
    RGBA8Unorm_sRGB,  // 8-bit RGBA color, sRGB transfer
    RGBA16Float,      // half-precision RGBA, the scene-linear color format
    RG16Float,        // half-precision two-channel data
    R8Unorm,          // 8-bit normalized single channel
    BC1Unorm,         // BC1 block-compressed linear color
    BC1Unorm_sRGB,    // BC1 block-compressed color, sRGB transfer
    D32Float,         // 32-bit floating-point depth
    R16Float,         // half-precision single channel
    R32Float,         // full-precision single channel
    D32FloatS8,       // 32-bit floating-point depth with 8-bit stencil
    RGB10A2Unorm,     // 10-bit normalized RGB with 2-bit alpha, the HDR10 presentation format
    R8Uint,           // 8-bit unsigned integer, single channel; since 1.1.0, as are the seven below
    R16Uint,          // 16-bit unsigned integer, single channel
    R32Uint,          // 32-bit unsigned integer, single channel
    RG16Uint,         // 16-bit unsigned integer, two channels
    RG32Uint,         // 32-bit unsigned integer, two channels
    RGBA8Uint,        // 8-bit unsigned integer RGBA
    RGBA16Uint,       // 16-bit unsigned integer RGBA
    RGBA32Uint,       // 32-bit unsigned integer RGBA
    RG8Unorm,         // 8-bit normalized, two channels; since 1.2.0, as are the eight below
    R16Unorm,         // 16-bit normalized single channel
    RG16Unorm,        // 16-bit normalized, two channels
    RGBA16Unorm,      // 16-bit normalized RGBA
    RG32Float,        // full-precision float, two channels
    RGBA32Float,      // full-precision float RGBA
    RG11B10Float,     // packed unsigned float RGB, 11, 11 and 10 bits; no alpha
    RGB9E5Float,      // packed unsigned float RGB, 9-bit mantissas with a shared exponent; no alpha
    D16Unorm,         // 16-bit normalized depth
    BC3Unorm,         // BC3 block-compressed color; since 1.2.0, as are the seven below
    BC3Unorm_sRGB,    // BC3 block-compressed color, sRGB transfer
    BC4Unorm,         // BC4 block-compressed single channel
    BC5Unorm,         // BC5 block-compressed two channels
    BC6HUfloat,       // BC6H block-compressed HDR color, unsigned
    BC6HFloat,        // BC6H block-compressed HDR color, signed
    BC7Unorm,         // BC7 block-compressed color
    BC7Unorm_sRGB,    // BC7 block-compressed color, sRGB transfer
    ASTC4x4Unorm,     // ASTC 4x4 LDR color; since 1.5.1, as are the thirteen below
    ASTC4x4Unorm_sRGB,// ASTC 4x4 LDR color, sRGB transfer
    ASTC5x5Unorm,     // ASTC 5x5 LDR color
    ASTC5x5Unorm_sRGB,// ASTC 5x5 LDR color, sRGB transfer
    ASTC6x6Unorm,     // ASTC 6x6 LDR color
    ASTC6x6Unorm_sRGB,// ASTC 6x6 LDR color, sRGB transfer
    ASTC8x8Unorm,     // ASTC 8x8 LDR color
    ASTC8x8Unorm_sRGB,// ASTC 8x8 LDR color, sRGB transfer
    ETC2RGB8Unorm,    // ETC2 RGB8 color
    ETC2RGB8Unorm_sRGB,// ETC2 RGB8 color, sRGB transfer
    ETC2RGBA8Unorm,   // ETC2 RGB8 color with 8-bit EAC alpha
    ETC2RGBA8Unorm_sRGB,// ETC2 RGB8 color with 8-bit EAC alpha, sRGB transfer
    EACR11Unorm,      // EAC 11-bit unsigned single channel
    EACRG11Unorm,     // EAC 11-bit unsigned two channels
};
```

`Format` names the storage layout and transfer function of a texture, a texture view, an attachment
or a pipeline target. The set holds `D32FloatS8` so that the stencil state and operations of the
interface have a format to act on, and `RGB10A2Unorm` so that the `HDR10` color space of
[presentation](11-presentation.md) has a format. API version 1.1.0 appends the eight
unsigned-integer formats, and API version 1.2.0 the nine normalized, float and depth formats and
the eight block-compressed formats of BC3 to BC7, in that order: the formats that
interface coverage adds. The reference published with 1.1.0
dated all twenty-five to 1.1.0, and that release had only the first eight. API version 1.5.1
appends the fourteen ASTC, ETC2 and EAC formats. New formats are appended in later API versions;
existing enumerator values never change.

| `Format` | Texel or block | Family | `MTL::PixelFormat` | `DXGI_FORMAT` | `VkFormat` |
|---|---|---|---|---|---|
| `Undefined` | none | none | `Invalid` | `UNKNOWN` | `VK_FORMAT_UNDEFINED` |
| `BGRA8Unorm` | 4 B | own | `BGRA8Unorm` | `B8G8R8A8_UNORM` | `VK_FORMAT_B8G8R8A8_UNORM` |
| `RGBA8Unorm` | 4 B | RGBA8 | `RGBA8Unorm` | `R8G8B8A8_UNORM` | `VK_FORMAT_R8G8B8A8_UNORM` |
| `RGBA8Unorm_sRGB` | 4 B | RGBA8 | `RGBA8Unorm_sRGB` | `R8G8B8A8_UNORM_SRGB` | `VK_FORMAT_R8G8B8A8_SRGB` |
| `RGBA16Float` | 8 B | own | `RGBA16Float` | `R16G16B16A16_FLOAT` | `VK_FORMAT_R16G16B16A16_SFLOAT` |
| `RG16Float` | 4 B | own | `RG16Float` | `R16G16_FLOAT` | `VK_FORMAT_R16G16_SFLOAT` |
| `R8Unorm` | 1 B | own | `R8Unorm` | `R8_UNORM` | `VK_FORMAT_R8_UNORM` |
| `BC1Unorm` | 8 B per 4x4 block | BC1 | `BC1_RGBA` | `BC1_UNORM` | `VK_FORMAT_BC1_RGBA_UNORM_BLOCK` |
| `BC1Unorm_sRGB` | 8 B per 4x4 block | BC1 | `BC1_RGBA_sRGB` | `BC1_UNORM_SRGB` | `VK_FORMAT_BC1_RGBA_SRGB_BLOCK` |
| `D32Float` | 4 B | own | `Depth32Float` | `D32_FLOAT` | `VK_FORMAT_D32_SFLOAT` |
| `R16Float` | 2 B | own | `R16Float` | `R16_FLOAT` | `VK_FORMAT_R16_SFLOAT` |
| `R32Float` | 4 B | own | `R32Float` | `R32_FLOAT` | `VK_FORMAT_R32_SFLOAT` |
| `D32FloatS8` | 8 B on D3D12; implementation-defined on Metal 4 and Vulkan | own | `Depth32Float_Stencil8` | `D32_FLOAT_S8X24_UINT` | `VK_FORMAT_D32_SFLOAT_S8_UINT` |
| `RGB10A2Unorm` | 4 B | own | `RGB10A2Unorm` | `R10G10B10A2_UNORM` | `VK_FORMAT_A2B10G10R10_UNORM_PACK32` |
| `R8Uint` | 1 B | own | `R8Uint` | `R8_UINT` | `VK_FORMAT_R8_UINT` |
| `R16Uint` | 2 B | own | `R16Uint` | `R16_UINT` | `VK_FORMAT_R16_UINT` |
| `R32Uint` | 4 B | own | `R32Uint` | `R32_UINT` | `VK_FORMAT_R32_UINT` |
| `RG16Uint` | 4 B | own | `RG16Uint` | `R16G16_UINT` | `VK_FORMAT_R16G16_UINT` |
| `RG32Uint` | 8 B | own | `RG32Uint` | `R32G32_UINT` | `VK_FORMAT_R32G32_UINT` |
| `RGBA8Uint` | 4 B | own | `RGBA8Uint` | `R8G8B8A8_UINT` | `VK_FORMAT_R8G8B8A8_UINT` |
| `RGBA16Uint` | 8 B | own | `RGBA16Uint` | `R16G16B16A16_UINT` | `VK_FORMAT_R16G16B16A16_UINT` |
| `RGBA32Uint` | 16 B | own | `RGBA32Uint` | `R32G32B32A32_UINT` | `VK_FORMAT_R32G32B32A32_UINT` |
| `RG8Unorm` | 2 B | own | `RG8Unorm` | `R8G8_UNORM` | `VK_FORMAT_R8G8_UNORM` |
| `R16Unorm` | 2 B | own | `R16Unorm` | `R16_UNORM` | `VK_FORMAT_R16_UNORM` |
| `RG16Unorm` | 4 B | own | `RG16Unorm` | `R16G16_UNORM` | `VK_FORMAT_R16G16_UNORM` |
| `RGBA16Unorm` | 8 B | own | `RGBA16Unorm` | `R16G16B16A16_UNORM` | `VK_FORMAT_R16G16B16A16_UNORM` |
| `RG32Float` | 8 B | own | `RG32Float` | `R32G32_FLOAT` | `VK_FORMAT_R32G32_SFLOAT` |
| `RGBA32Float` | 16 B | own | `RGBA32Float` | `R32G32B32A32_FLOAT` | `VK_FORMAT_R32G32B32A32_SFLOAT` |
| `RG11B10Float` | 4 B | own | `RG11B10Float` | `R11G11B10_FLOAT` | `VK_FORMAT_B10G11R11_UFLOAT_PACK32` |
| `RGB9E5Float` | 4 B | own | `RGB9E5Float` | `R9G9B9E5_SHAREDEXP` | `VK_FORMAT_E5B9G9R9_UFLOAT_PACK32` |
| `D16Unorm` | 2 B | own | `Depth16Unorm` | `D16_UNORM` | `VK_FORMAT_D16_UNORM` |
| `BC3Unorm` | 16 B per 4x4 block | BC3 | `BC3_RGBA` | `BC3_UNORM` | `VK_FORMAT_BC3_UNORM_BLOCK` |
| `BC3Unorm_sRGB` | 16 B per 4x4 block | BC3 | `BC3_RGBA_sRGB` | `BC3_UNORM_SRGB` | `VK_FORMAT_BC3_SRGB_BLOCK` |
| `BC4Unorm` | 8 B per 4x4 block | own | `BC4_RUnorm` | `BC4_UNORM` | `VK_FORMAT_BC4_UNORM_BLOCK` |
| `BC5Unorm` | 16 B per 4x4 block | own | `BC5_RGUnorm` | `BC5_UNORM` | `VK_FORMAT_BC5_UNORM_BLOCK` |
| `BC6HUfloat` | 16 B per 4x4 block | own | `BC6H_RGBUfloat` | `BC6H_UF16` | `VK_FORMAT_BC6H_UFLOAT_BLOCK` |
| `BC6HFloat` | 16 B per 4x4 block | own | `BC6H_RGBFloat` | `BC6H_SF16` | `VK_FORMAT_BC6H_SFLOAT_BLOCK` |
| `BC7Unorm` | 16 B per 4x4 block | BC7 | `BC7_RGBAUnorm` | `BC7_UNORM` | `VK_FORMAT_BC7_UNORM_BLOCK` |
| `BC7Unorm_sRGB` | 16 B per 4x4 block | BC7 | `BC7_RGBAUnorm_sRGB` | `BC7_UNORM_SRGB` | `VK_FORMAT_BC7_SRGB_BLOCK` |
| `ASTC4x4Unorm` | 16 B per 4x4 block | ASTC4x4 | `ASTC_4x4_LDR` | none | `VK_FORMAT_ASTC_4x4_UNORM_BLOCK` |
| `ASTC4x4Unorm_sRGB` | 16 B per 4x4 block | ASTC4x4 | `ASTC_4x4_sRGB` | none | `VK_FORMAT_ASTC_4x4_SRGB_BLOCK` |
| `ASTC5x5Unorm` | 16 B per 5x5 block | ASTC5x5 | `ASTC_5x5_LDR` | none | `VK_FORMAT_ASTC_5x5_UNORM_BLOCK` |
| `ASTC5x5Unorm_sRGB` | 16 B per 5x5 block | ASTC5x5 | `ASTC_5x5_sRGB` | none | `VK_FORMAT_ASTC_5x5_SRGB_BLOCK` |
| `ASTC6x6Unorm` | 16 B per 6x6 block | ASTC6x6 | `ASTC_6x6_LDR` | none | `VK_FORMAT_ASTC_6x6_UNORM_BLOCK` |
| `ASTC6x6Unorm_sRGB` | 16 B per 6x6 block | ASTC6x6 | `ASTC_6x6_sRGB` | none | `VK_FORMAT_ASTC_6x6_SRGB_BLOCK` |
| `ASTC8x8Unorm` | 16 B per 8x8 block | ASTC8x8 | `ASTC_8x8_LDR` | none | `VK_FORMAT_ASTC_8x8_UNORM_BLOCK` |
| `ASTC8x8Unorm_sRGB` | 16 B per 8x8 block | ASTC8x8 | `ASTC_8x8_sRGB` | none | `VK_FORMAT_ASTC_8x8_SRGB_BLOCK` |
| `ETC2RGB8Unorm` | 8 B per 4x4 block | ETC2RGB8 | `ETC2_RGB8` | none | `VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK` |
| `ETC2RGB8Unorm_sRGB` | 8 B per 4x4 block | ETC2RGB8 | `ETC2_RGB8_sRGB` | none | `VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK` |
| `ETC2RGBA8Unorm` | 16 B per 4x4 block | ETC2RGBA8 | `EAC_RGBA8` | none | `VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK` |
| `ETC2RGBA8Unorm_sRGB` | 16 B per 4x4 block | ETC2RGBA8 | `EAC_RGBA8_sRGB` | none | `VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK` |
| `EACR11Unorm` | 8 B per 4x4 block | own | `EAC_R11Unorm` | none | `VK_FORMAT_EAC_R11_UNORM_BLOCK` |
| `EACRG11Unorm` | 16 B per 4x4 block | own | `EAC_RG11Unorm` | none | `VK_FORMAT_EAC_R11G11_UNORM_BLOCK` |

Metal names omit the `MTL::PixelFormat` prefix and DXGI names the `DXGI_FORMAT_` prefix. Every
format through `BC7Unorm_sRGB` has a native equivalent on all three APIs; ASTC, ETC2 and EAC have
no D3D12 equivalent (`DXGI_FORMAT_UNKNOWN`). No format is emulated.

**Families.** Two formats share a family when they hold the same bits and differ only in the
transfer function applied on access. A view may reinterpret a texture only within its family; the
rule and its identifier belong to `TextureViewDesc` in
[textures and heaps](04-textures-and-heaps-part3.md#textureviewdesc). Metal 4 views an sRGB texture
as its linear partner and the reverse without a creation flag, which saved 36 microseconds of one
composed frame (median of eight paired processes, M3 Max); the backend sets
`MTL::TextureUsagePixelFormatView` only for the stencil plane view of a `Sampled` `D32FloatS8`
texture, the one reinterpretation Metal's validation layer rejects without it. Vulkan needs
`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, and the D3D12 backend creates the resource with a
castable-format list or the family's typeless format (`R8G8B8A8_TYPELESS`, `BC1_TYPELESS`,
`BC3_TYPELESS`, `BC7_TYPELESS`). The backend chooses this at creation; the caller states nothing
extra.

**sRGB formats.** A format named `_sRGB` decodes to linear values when sampled; `RGBA8Unorm_sRGB`,
the one that is an attachment, encodes on attachment writes. Shader storage access to an sRGB
format is not part of the floor ([part 3](15-formats-and-limits-part3.md#guaranteed-capabilities)).
Two formats that differ only in sRGB transfer are copy-compatible: a copy between them
([command recording](07-command-recording-part3.md#commandlistcopytexture)) moves the stored bits
unchanged and neither encodes nor decodes. `BGRA8Unorm` has no sRGB partner in this version;
presentation formats and their color spaces belong to [presentation](11-presentation.md). A D3D12
flip-model swap chain cannot hold an `_SRGB` format, so sRGB presentation on the D3D12 backend
would render through an sRGB view of a linear buffer.

A blend into `RGBA8Unorm_sRGB` decodes the destination to linear, blends linear values and encodes
the result. This is required by the [Direct3D 11.3 functional
specification](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm)
1.17 (sections 5.6.6 and 17.4) and Vulkan 1.4.368 (framebuffer chapter); Apple's `MTLPixelFormat`
documentation names the conversion on reading and writing and not the blend, so on Metal 4 the
conformance case carries the promise, observed on one Apple M4 Pro (other Apple GPUs and iOS
*unverified*). No native API fixes the rounding, so one blend may store different codes on different
GPUs. This is measured and not promised: across
two sweeps over destination codes on an RTX 3080 Ti,
driver 621.14 (98,432 blends per backend on D3D12 and Vulkan), and an Apple M4 Pro (49,280 on Metal
4), every blend stored a code within one of the nearest to the exact result; other GPUs are
*unverified*. As advice drawn from that measurement, not as a bound: because one code is the
measured distance from the nearest code to the exact result, allow at least two codes in an sRGB
target blended into on the GPUs measured; unmeasured inputs or GPUs may differ by more.

**Depth formats.** `D32Float` and `D16Unorm` hold depth only, as a 32-bit float and as a 16-bit
normalized value; `D32FloatS8` adds an 8-bit stencil, which the stencil state in
[pipelines](06-pipelines.md) and the stencil load and store operations in
[command recording](07-command-recording.md) act on. All three are depth attachments and, sampled,
read their depth in the first component through
[`rojoRHI::texture`](05-shader-abi-part2.md#rojorhitexture), whose other components are undefined.
Every rule that names a depth format holds for `D16Unorm` as it does for `D32Float`. The memory size
of `D32FloatS8` is 8 bytes per
texel on D3D12 and implementation-defined on Metal 4 and Vulkan, which may store the two aspects
separately; no copy layout may assume a packed size for it. The D3D12 backend creates
a sampled depth texture typeless and views it per aspect:

| `Format` | D3D12 resource | Depth-stencil view | Depth shader view | Stencil shader view |
|---|---|---|---|---|
| `D32Float` | `R32_TYPELESS` | `D32_FLOAT` | `R32_FLOAT` | none |
| `D16Unorm` | `R16_TYPELESS` | `D16_UNORM` | `R16_UNORM` | none |
| `D32FloatS8` | `R32G8X24_TYPELESS` | `D32_FLOAT_S8X24_UINT` | `R32_FLOAT_X8X24_TYPELESS` | `X32_TYPELESS_G8X24_UINT` |

Stencil values are sampled through a stencil-aspect view: `X32_Stencil8` on Metal 4, a view with
`VK_IMAGE_ASPECT_STENCIL_BIT` on Vulkan and the stencil shader view above on D3D12; the view
itself belongs to [textures and heaps](04-textures-and-heaps-part3.md#textureviewdesc). The caller
sees one format.

**Numeric classes and unsigned-integer formats.** Every format has a numeric class, which is the
class of the value a shader reads from it or writes to it. The `Uint` formats are the unsigned
class: each channel holds an unsigned integer of its width, read and written without normalization.
Every other format is the float class, the depth aspect of a depth format included. The element type
`T` of `rojoRHI::texture`, `rojoRHI::wTexture` ([shader ABI](05-shader-abi-part2.md)) and of a
fragment output matches the class of the format it meets: `uint`, `uint2` or `uint4` for an
unsigned-integer format, a float type for the rest. A shader's reads and writes are invisible to the
CPU, so a mismatch is undefined and no check exists for it. The module gains no accessor for these
formats, since its accessors already take the element type; the hosted ABI cases compile an unsigned
accessor of each texture shape to every target, and these formats did not move
`ROJORHI_SHADER_ABI_VERSION`. Signed-integer and signed-normalized formats are not part of this
version.

An unsigned-integer format differs from a float-class format in five ways:

- **It is read by `Load` or a subscript, never through a sampler.** D3D12 samples an integer
  format only under Shader Model 6.7's advanced texture operations, above the floor, so sampling
  one is undefined on every backend; `sampled` names the view. `filterLinear` is false for it.
- **It is never blended and never resolved.** `blend` and `resolve` are false on every device, so
  `VU-rojo-format-0003` forbids `BlendState::enable` on such a target
  ([pipelines](06-pipelines.md#colortarget)) and a resolve attachment of such a format
  ([command recording](07-command-recording.md#colorattachment)). A multisampled unsigned-integer
  texture, where a device reports the sample count, is read per sample, through
  [`rojoRHI::readSample`](05-shader-abi-part2.md#rojorhireadsample).
- **It is cleared through the unsigned members.** `ColorAttachment::clearUint` and
  `ClearValue::colorUint` ([command recording](07-command-recording-part3.md#clearvalue)) carry
  its clear, exactly. Each component is at most the channel's largest value (`VU-rojo-cmd-0074`)
  and, where the texture has `RenderTarget` usage, at most 16,777,216, because D3D12 takes that
  clear as floats (`VU-rojo-cmd-0075`). A storage-only texture is cleared to any value.
- **A value a shader writes that the channel cannot hold is undefined.** A write to `R8Uint` stays
  within 255 and one to `R16Uint` within 65,535.
- **Its storage reads follow the storage-read sets of part 3.** `RG16Uint` and `RG32Uint` are
  outside them, as `RG16Float` is.

**Packed float formats.** `RG11B10Float` holds three unsigned floats in 32 bits, with 11 bits for
red, 11 for green and 10 for blue, and `RGB9E5Float` holds three 9-bit mantissas that share one
5-bit exponent. Neither has a sign bit or an alpha channel, so neither holds a negative value.
`RG11B10Float` is a color attachment and blends on every device of a desktop floor, and on Android
where a device reports it. `RGB9E5Float` is a color attachment and a storage write only where a
device reports it. Metal 4 does. On D3D12 the support
is optional and a driver reports all of it or none, so a renderer that must run on every device
treats it as a sampled format, filled by upload or copy. Its three mantissas share the exponent,
so a color target of it writes `R`, `G` and `B` together (`VU-rojo-format-0006`): D3D12 accepts no
other mask of it, an empty one included. `A` names no channel of it and changes nothing.

**Formats read in their pass.** Since 1.4.3 a fragment may read a color attachment of its own pass
([render passes](07-command-recording-part4.md#reading-a-color-attachment-in-its-pass)) in a
float-class format the device reports as `colorAttachment`: the normalized and the float formats,
which `rojoRHI::readColorAttachment` returns as `float4`, linear for an sRGB format and with the
channels a format lacks as [its entry](05-shader-abi-part5.md#rojorhireadcolorattachment) states. An
unsigned-integer format is not read (`VU-rojo-cmd-0080`, `VU-rojo-pipeline-0036`), nor is a depth
format, which is no color attachment, nor `RGB9E5Float`, whose target must write
(`VU-rojo-format-0006`) where a read target must not (`VU-rojo-pipeline-0037`). `FormatCapabilities`
has no field for the read: `Capabilities::colorAttachmentRead` answers for every such format at
once. A conformance case reads every such format the device reports, 16 on each, on Metal 4 (Apple
M4 Pro) and on Vulkan (NVIDIA GeForce RTX 3080 Ti, with both bindings); no other GPU and no phone
has run it.

**Block-compressed formats.** See [part 3](15-formats-and-limits-part3.md#block-compressed-formats)
for the BC, ASTC, ETC2 and EAC formats, their block sizes, row pitches and copy alignment rules.

**Guaranteed capabilities.** What every device at the hardware floor supports for each format is
the table of [part 3](15-formats-and-limits-part3.md#guaranteed-capabilities), which also defines
`FormatCapabilities` and `Device::formatCapabilities`.

#### Valid usage
- `VU-rojo-format-0001` Every `Format` value passed to RojoRHI is one of the enumerators above.
- `VU-rojo-format-0002` `Format::Undefined` appears only in a field whose entry defines it as
  "no format" or "the texture's own format".
- `VU-rojo-format-0003` A format is used for a capability (sampling, linear filtering, storage
  read or write, color attachment, blending, depth attachment, resolve, a sample count, sparse
  residency) only when `Device::formatCapabilities` reports that capability for it.
- `VU-rojo-format-0004` Retired in 1.5.1: A texture with a block-compressed format has a level-0
  width and height that are multiples of 4.
- `VU-rojo-format-0006` A `ColorTarget` whose `format` is `Format::RGB9E5Float` has a `writeMask`
  that includes all of `R`, `G` and `B`.
- `VU-rojo-format-0007` A texture with a BC format has a level-0 width and height that are
  multiples of 4.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Type | `MTL::PixelFormat` | `DXGI_FORMAT` | `VkFormat` |
| Family reinterpretation | none for the sRGB and linear partners; `MTL::TextureUsagePixelFormatView` for the stencil plane view | castable-format list or typeless resource format | `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` |
| Sampled depth | depth texture read directly; `X32_Stencil8` view for stencil | typeless resource with per-aspect views | depth image read directly; aspect view for stencil |
| Block-size rule | not required by Metal | required for BC level 0 | not required by Vulkan |
| Unsigned-integer read | `read` of a texture of an unsigned element type | `Load`; `Sample` only with Shader Model 6.7's advanced texture operations, which the floor lacks, and Slang 2026.14.1 rejects it for HLSL where it compiles it for Metal and SPIR-V | `texelFetch` of an unsigned image |
| Unsigned-integer clear | `MTL::ClearColor`, whose components are doubles; their conversion to an integer format is *unverified* until the conformance case runs | the clear color of a render target as floats, exact to 16,777,216; `ClearUnorderedAccessViewUint`, which copies the bits, for a storage clear | `VkClearColorValue::uint32` |
| Cost | native | native: typeless resources chosen at creation | native |

VU-rojo-format-0007 is the D3D12 rule for BC resources; Metal 4 and Vulkan accept any extent, and
the rule binds every backend. ASTC, ETC2 and EAC have no level-0 multiple requirement.
