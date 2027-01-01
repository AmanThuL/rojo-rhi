# 04. Textures and heaps (part 2)

**Status**: Accepted
**API version**: 1.6.0

This part specifies samplers and caller-owned index ranges; textures are in
[part 1](04-textures-and-heaps.md), and views, the view heap and transient textures are in
[part 3](04-textures-and-heaps-part3.md). On Metal 4 a slot is an entry of the backend's ID table,
as stated there. Every `Device` function here is free-threaded and may lock internally. Writes to
distinct slots, of one range or of different ranges, may run concurrently; two writes to the same
slot, or a write racing the release of its range, may not.

## Heap index management

The default is RHI-assigned slots:
[`Device::createView`](04-textures-and-heaps-part3.md#devicecreateview)
and [`Device::createSampler`](#devicecreatesampler) allocate a slot, and
[`Device::destroy`](02-device-part2.md#devicedestroy) releases it through the same deferred path as any
resource, so a slot is never reused while unretired work may read it.

Callers that need layout control reserve caller-owned contiguous ranges. Ranges let a material
store one base index and an offset, let an offline tool bake indices into asset data, and let
streaming replace the texture behind a stable index. A write takes effect for work submitted after
it. Replacing a slot that unretired work may still read is a data race the validation tracker
cannot see, because a bindless shader's reads are invisible to the CPU. The safe recipe is: write
into a fresh slot, publish its index, then release the old slot. The Debug tier rejects a write into
a range RojoRHI does not currently hold as reserved (`VU-rojo-texture-0031`); a released value that
equals a later identical reservation cannot be told apart, so reusing a released `IndexRange` stays
undefined behaviour beyond that.

RHI-assigned slots are simple, safe by construction and hide backend differences such as D3D12's
separate read and write descriptors and Metal's ID tables, but give no layout control, no
deterministic indices and no in-place replacement. Caller-owned ranges match D3D12 Shader Model 6.6
heaps and `VK_EXT_descriptor_heap` exactly, and on the Android floor the arrays of Vulkan's one
descriptor set, but move allocation and safe reuse onto the caller. The hybrid costs nothing when
ranges are unused.

### `SamplerDesc`
```cpp
enum class SamplerFilter : uint8_t { Nearest, Linear };
enum class SamplerAddress : uint8_t { Repeat, MirrorRepeat, ClampToEdge, ClampToBorder };
enum class SamplerBorder : uint8_t { TransparentBlack, OpaqueBlack, OpaqueWhite };  // since 1.2.0
struct SamplerDesc {
    SamplerFilter filter = SamplerFilter::Linear;      // minification; magnification: see magFilter
    SamplerFilter mipFilter = SamplerFilter::Linear;   // between mip levels
    SamplerAddress address = SamplerAddress::Repeat;   // the first axis; the others: see addressV
    uint32_t maxAnisotropy = 1;                        // 1 disables anisotropic filtering
    bool compareEnable = false;                        // true: a comparison sampler
    CompareOp compare = CompareOp::LessOrEqual;        // used only when compareEnable
    std::string_view label;                            // empty: a rojorhi.-prefixed default
    std::optional<SamplerFilter> magFilter;            // magnification; empty: filter
    std::optional<SamplerAddress> addressV, addressW;  // second and third axes; empty: address
    float minLod = 0.0f, maxLod = 1000.0f;             // level clamp; 1,000 or more: no upper clamp
    SamplerBorder border = SamplerBorder::TransparentBlack;  // read by ClampToBorder axes
};
```
`CompareOp` is the one comparison enum of the interface, defined in
[pipelines](06-pipelines.md#compareop); `compare` applies only when `compareEnable` is true.
`LessOrEqual` is the shadow comparison for a conventional depth buffer and `GreaterOrEqual` its
reversed-depth counterpart. A comparison sampler is fetched only for depth comparisons.

`ClampToBorder`, `SamplerBorder` and the six members after `label` are since 1.2.0; the reference
published with 1.1.0 dated them to 1.1.0, and that release did not have them. Each defaults to the
sampler 1.0 created: a `SamplerDesc` written against 1.0 creates the same sampler.
An empty `magFilter` takes `filter`, and an empty `addressV` or `addressW` takes `address`; the
members are optional and not defaulted, so that setting `filter` or `address` alone still sets
every filter or every axis. The level of detail a fetch computes is clamped to
`[minLod, maxLod]`; level 0 is the largest mip. That mip is the view's first, not the
texture's: Vulkan defines it so, D3D12 passes the conformance case that samples a view that starts
at mip 1, and Metal 4 does so on an Apple9 GPU. A `maxLod` of 1,000 or more is no upper clamp, each
API's own spelling of it. On a `ClampToBorder` axis, `border` stands for every texel a fetch
addresses outside the texture: all zeros, opaque black or opaque white, Metal's whole set and so the
interface's. It replaces each such texel before filtering, so a linear fetch within half a texel of
an edge, on either side, blends `border` with the edge texel. Vulkan 1.4.368 defines it so, Metal 4
does so on an Apple9 GPU, and D3D12 passes the conformance case that samples across an edge.
`border` is ignored when no axis is `ClampToBorder`. A border has no custom color in this version.
It gives the components the view's format has, and a missing component follows
[`rojoRHI::texture`](05-shader-abi-part2.md#rojorhitexture): for a color format, `OpaqueWhite`
through an `R8Unorm` view is (1, 0, 0, 1), and `TransparentBlack` is (0, 0, 0, 1); for a depth
format, the other components are undefined. Vulkan 1.4.368 defines the color replacement in its
border replacement table, D3D12 passes the conformance case that samples `R8Unorm`, and Metal 4 does
on an Apple9 GPU.
A sampler with a `ClampToBorder` axis is for views of normalized, float and depth formats. Through
a view of an integer format the value it returns is undefined: its border is a float color, which
Vulkan makes poison against an integer view (1.4.368, texel input validation), and a sampler does
not know the views it will meet.

#### Valid usage
- `VU-rojo-texture-0029` `maxAnisotropy` is between 1 and 16 inclusive.
- `VU-rojo-texture-0030` When `maxAnisotropy` is greater than 1, `filter` and `mipFilter` are
  `Linear`.
- `VU-rojo-texture-0043` When `maxAnisotropy` is greater than 1, `magFilter` is empty or `Linear`.
- `VU-rojo-texture-0044` `minLod` is at least 0 and at most `maxLod`.
- `VU-rojo-texture-0045` Retired in 1.2.0: `lodBias` lies in `[-15, 15]`.

A NaN in `minLod` or `maxLod` does not satisfy `VU-rojo-texture-0044`.

The reference published with 1.1.0 also described a `lodBias` member, added to the level of detail
before the clamp, with `VU-rojo-texture-0045`. No release has had either, and this version does not:
Metal lists a sampler's level-of-detail bias for the Apple10 family and newer (its feature set
tables of 2026-11-13), and the Metal 4 floor is Apple7. The rule is retired, as a published
identifier is ([conventions](00-conventions.md)), though no release checked it.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Descriptor | `MTL::SamplerDescriptor` with `setMinFilter`, `setMagFilter`, `setMipFilter`, `setSAddressMode`, `setTAddressMode`, `setRAddressMode`, `setMaxAnisotropy`, `setCompareFunction` and `setSupportArgumentBuffers(true)` | `D3D12_SAMPLER_DESC` with a `D3D12_FILTER`, including comparison and anisotropic variants, `D3D12_TEXTURE_ADDRESS_MODE` and `ComparisonFunc` | `VkSamplerCreateInfo` with `compareEnable` and `compareOp` |
| Magnification and axes | `setMagFilter`; `setTAddressMode`, `setRAddressMode` | the `MIN_*_MAG_*_MIP_*` member of `D3D12_FILTER`; `AddressV`, `AddressW` | `magFilter`; `addressModeV`, `addressModeW` |
| Level of detail | `setLodMinClamp`, `setLodMaxClamp` | `MinLOD`, `MaxLOD`, with `D3D12_FLOAT32_MAX` for no upper clamp | `minLod`, `maxLod`, with `VK_LOD_CLAMP_NONE` |
| Border | `MTL::SamplerAddressModeClampToBorderColor` with `setBorderColor`, at GPU family Apple7 | `D3D12_TEXTURE_ADDRESS_MODE_BORDER` with `BorderColor` 0, 0, 0, 0; 0, 0, 0, 1; or 1, 1, 1, 1 | `VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER` with the three `VK_BORDER_COLOR_FLOAT_*` colors |
| Cost | native | native | native |

### `SamplerIndex`
```cpp
enum class SamplerIndex : uint32_t {};
```
A 32-bit index into the global sampler heap, stored in shader data with `std::to_underlying`. A
shader fetches a sampler index only as a sampler of the kind in its slot, and never fetches an empty
or released slot; these shader-side requirements are stated with
[`rojoRHI::sampler`](05-shader-abi-part3.md#rojorhisampler), and no tier diagnoses them.
#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Fetch | sampler `MTL::ResourceID` loaded from the hidden sampler ID table | `SamplerDescriptorHeap[index]` | sampler descriptor heap index; on the Android floor, an element of the set's sampler array |
| Limit | 996 samplers reachable per stage on Apple7 and Apple8, 500,000 on Apple9 and later | 2,048 in the shader-visible sampler heap | the sampler heap's size less its reserved range, over the sampler descriptor's aligned size, at most 4,096: 4,080 on the one GPU measured; on the Android floor, the set's array length, at most 4,096 |
| Cost | cheap: one extra 8-byte load | native | native |

### `Device::createSampler`
```cpp
Result<SamplerIndex> Device::createSampler(const SamplerDesc& desc) noexcept;
```
Allocates an RHI-assigned slot in the sampler heap and writes the sampler into it. The sampler
takes effect for work submitted after the call; [`Device::destroy`](02-device-part2.md#devicedestroy)
releases the slot through the deferred path. A full sampler heap is an error result.
#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::Device::newSamplerState(descriptor)`, its `MTL::SamplerState::gpuResourceID()` written into the sampler ID table | `ID3D12Device::CreateSampler` at the slot's handle in the shader-visible sampler heap | `vkWriteSamplerDescriptorsEXT` into the sampler heap, from a `VkSamplerCreateInfo`; no `VkSampler` is created. Android floor: `vkCreateSampler`, one for each slot, then `vkUpdateDescriptorSets` |
| Cost | cheap: one sampler object and one 8-byte table write | native | native on the desktop floor; cheap on the Android floor: the slot lock, one device mutex, a native create and a set update |

### `IndexRange`
```cpp
struct IndexRange {
    enum class Kind : uint8_t { Views, Samplers };
    uint32_t base = 0;          // first slot of the range
    uint32_t count = 0;         // slots in the range
    Kind kind = Kind::Views;    // heap the range lives in, set by the reserving call
};
```
A caller-owned contiguous range of heap slots. Slot `base + i` for `i` below `count` is the view
index or sampler index a shader fetches, so a range is indexable by offset in shader code.
#### Valid usage
- `VU-rojo-texture-0031` An `IndexRange` passed to RojoRHI is a value returned by
  `Device::reserveViews` or `Device::reserveSamplers`, unmodified, that has not been released.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Storage | contiguous entries of the hidden ID table | contiguous descriptors of the shader-visible heap | contiguous slots of the resource or sampler heap; on the Android floor, contiguous elements of the set's arrays |
| Cost | cheap: backend-maintained ID table | native | native |

### `Device::reserveViews`
```cpp
Result<IndexRange> Device::reserveViews(uint32_t count) noexcept;
```
Reserves `count` contiguous slots in the view heap, returned with `Kind::Views`. The slots hold no
view until [`Device::writeView`](#devicewriteview) writes one. No contiguous run of `count` free
slots is an error result. The call is free-threaded.
#### Valid usage
- `VU-rojo-texture-0032` `count` is greater than zero.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | contiguous ID-table entries, no native call | contiguous run of the shader-visible `CBV_SRV_UAV` heap, no native call | contiguous run of the resource heap (of the set's image arrays on the Android floor), no native call |
| Cost | cheap: backend-maintained ID table | native | native |

### `Device::writeView`
```cpp
void Device::writeView(IndexRange range, uint32_t index, Texture texture,
                       const TextureViewDesc& desc) noexcept;
```
Writes a view of `texture` into slot `range.base + index`, replacing any view there. The write
takes effect for work submitted after the call. A native refusal to create the view is fatal. The
call is free-threaded; writes to distinct slots may run concurrently. A format the device does not
support for `desc.usage` is reported as `VU-rojo-texture-0034` here, where `Device::createView`
reports it as `VU-rojo-format-0003`.

No submitted, unretired work reads the slot being written, and no other `Device::writeView` call
writes the same slot concurrently. Both are data races no tier diagnoses: bindless reads are
invisible to the CPU, and RojoRHI takes no per-slot lock.
#### Valid usage
- `VU-rojo-texture-0033` `range.kind` is `Views` and `index` is less than `range.count`.
- `VU-rojo-texture-0034` `desc` satisfies the
  [`TextureViewDesc`](04-textures-and-heaps-part3.md#textureviewdesc) rules for `texture`, and
  `texture` outlives the slot as
  [`Device::createView`](04-textures-and-heaps-part3.md#devicecreateview) requires.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::Texture::newTextureView` or the texture itself, `MTL::Texture::gpuResourceID()` written into the ID table | `CreateShaderResourceView` or `CreateUnorderedAccessView` at the slot's handle | `vkWriteResourceDescriptorsEXT` into the resource heap, from a `VkImageViewCreateInfo` as `VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE` or `VK_DESCRIPTOR_TYPE_STORAGE_IMAGE`, with the layout `VK_IMAGE_LAYOUT_GENERAL`; no `VkImageView` is created. Android floor: `vkCreateImageView`, then `vkUpdateDescriptorSets`; the replaced view is destroyed once its frame retires |
| Cost | cheap: one view object and one 8-byte table write | native | native on the desktop floor; cheap on the Android floor: the slot lock, one device mutex, a native create and a set update |

### `Device::reserveSamplers`
```cpp
Result<IndexRange> Device::reserveSamplers(uint32_t count) noexcept;
```
Reserves `count` contiguous slots in the sampler heap, returned with `Kind::Samplers`. The slots
hold no sampler until [`Device::writeSampler`](#devicewritesampler) writes one. No contiguous run
of `count` free slots is an error result. The call is free-threaded.
#### Valid usage
- `VU-rojo-texture-0035` `count` is greater than zero.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | contiguous sampler ID-table entries, no native call | contiguous run of the shader-visible sampler heap, no native call | contiguous run of the sampler heap (of the set's sampler array on the Android floor), no native call |
| Cost | cheap: backend-maintained ID table | native | native |

### `Device::writeSampler`
```cpp
void Device::writeSampler(IndexRange range, uint32_t index, const SamplerDesc& desc) noexcept;
```
Writes a sampler into slot `range.base + index`, replacing any sampler there. The write takes
effect for work submitted after the call. A native refusal to create the sampler is fatal. The
call is free-threaded; writes to distinct slots may run concurrently.

No submitted, unretired work reads the slot being written, and no other `Device::writeSampler` call
writes the same slot concurrently. As for `Device::writeView`, both are data races no tier
diagnoses.
#### Valid usage
- `VU-rojo-texture-0036` `range.kind` is `Samplers` and `index` is less than `range.count`.
- `VU-rojo-texture-0037` `desc` satisfies the [`SamplerDesc`](#samplerdesc) rules.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::Device::newSamplerState`, `MTL::SamplerState::gpuResourceID()` written into the sampler ID table | `ID3D12Device::CreateSampler` at the slot's handle | `vkWriteSamplerDescriptorsEXT` into the sampler heap, from a `VkSamplerCreateInfo`; no `VkSampler` is created. Android floor: `vkCreateSampler`, `vkUpdateDescriptorSets`, then `vkDestroySampler` of the replaced sampler, at the call |
| Cost | cheap: one sampler object and one 8-byte table write | native | native on the desktop floor; cheap on the Android floor: the slot lock, one device mutex, a native create and a set update |

### `Device::release`
```cpp
void Device::release(IndexRange range) noexcept;
```
Releases a caller-owned range, deferred like `Device::destroy`: its slots and the views or
samplers in them return to the heap once the last frame that could have read them has retired.
The call is free-threaded.

No work submitted after the call fetches a slot of `range`, and no `Device::writeView` or
`Device::writeSampler` call into `range` runs concurrently with the release. No tier diagnoses
either: the fetch is a bindless shader read, and the concurrent write is a data race. A write into
`range` after the release violates the [`IndexRange`](#indexrange) rule.
#### Valid usage
- `VU-rojo-texture-0038` `range` satisfies the [`IndexRange`](#indexrange) rules; in particular it
  has not already been released.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | entries return to the ID-table allocator after retirement; view and sampler objects released | descriptors return to the heap allocator after retirement, no native call | slots return to the heap allocator after retirement, no native call; on the Android floor, that retirement also calls `vkDestroyImageView` and `vkDestroySampler` |
| Cost | cheap: backend-maintained ID table | native | native |
