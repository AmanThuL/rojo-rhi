# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.6.0

This part defines the `RojoRHI.slang` functions that dereference `Addr`, fetch textures by index
and mark divergent indices. The model, the layout rules and the root block are in
[part 1](05-shader-abi.md); samplers and the built-ins are in [part 3](05-shader-abi-part3.md),
16-bit floating point and the atomic functions in [part 5](05-shader-abi-part5.md). Every function
lives in namespace `rojoRHI`. As [part 1](05-shader-abi.md#model) explains, each entry states its
requirements as normative prose, because no tier can diagnose a shader's use of them.

Where a cell does not say `unverified`, the D3D12 lowerings below are verified
on WARP and
on one GPU: the ABI conformance cases ran them on
both, and the project's Windows build checks the DXIL of each existing heap fetch and of the raw
accesses.

## Divergence

An index or `Addr` base that may differ between the threads of a wave is marked by the caller with
`rojoRHI::nonUniform`. An unmarked index or base is dynamically uniform, so uniform fetches keep
their native cost on every backend.

### `rojoRHI::nonUniform`

```slang
uint nonUniform(uint index);   // a ViewIndex or SamplerIndex
Addr nonUniform(Addr base);
```

Returns its argument unchanged, marked as possibly different between the threads of a wave, for
passing to `rojoRHI::load`, `rojoRHI::store`, `rojoRHI::atomicAdd`, `rojoRHI::texture`,
`rojoRHI::wTexture` and `rojoRHI::sampler`.

Requirements: the result is passed directly to a `rojoRHI` fetch or dereference, not stored in
memory or a shader output first.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | none: returns the argument | `NonUniformResourceIndex` on the heap index; DXC carries it into the `load`, texture and sampler fetches and drops it through `+ 1`, so `rojoRHI::store` and `rojoRHI::atomicAdd` mark their own final indices; each thread of a wave reaches its own descriptor on NVIDIA (an RTX 3080 Ti on driver 621.14), other vendors unverified | none: an `Addr` is a pointer, and under the descriptor heap an index needs no `NonUniform` decoration (VUID-RuntimeSpirv-None-10148, Vulkan 1.4.368). On the Android floor the module marks every index into the descriptor set's arrays itself, except the `view` of `texture2DMS` and `texture2DMSArray`, which is dynamically uniform there and may not be marked: `nonUniform(uint)` is inlined there, so the build refuses a mark that reaches either directly, through a local variable or through an inlined helper; one that goes through arithmetic, a branch or a helper that is not inlined is not seen |
| Cost | native | native: divergent fetches may serialize in hardware, as in native code | native |

## Addresses

`Addr` dereference is native on Metal 4 and Vulkan and costly on D3D12, where HLSL and DXIL have no
pointers: an `Addr` there carries a raw shader-resource heap index and a byte offset, and each
distinct base costs a descriptor fetch. A `ShaderWrite` buffer's raw unordered-access descriptor
sits in the heap slot immediately after its raw shader-resource descriptor, so `rojoRHI::store` and
`rojoRHI::atomicAdd` use the index plus one. A buffer created without `ShaderWrite` has no raw UAV,
so that slot holds another descriptor or none, and a store or atomic add into such a buffer is
undefined behaviour no layer reports ([`Addr`](03-memory-and-buffers.md#addr)). The D3D12 `Addr` is
the heap index in `lo` and the 32-bit byte offset in `hi`
([memory and buffers](03-memory-and-buffers.md)). The emitted HLSL has `NonUniformResourceIndex` in
two places: the return of the helper behind `nonUniform`, and around every store's or atomic add's
`index + 1`. DXC keeps the qualifier through that function return and the `uint2` pack and unpack,
so `load`, texture and sampler fetches carry it from the helper, and drops it through the addition,
so the store or atomic add marks its own index, which is correct for a uniform index too. The
project's Windows build checks the DXIL handle flag of each fetch kind. On an RTX 3080 Ti the fetch
measured as costly: a uniform
base is 19% over a root SRV, a wave-uniform one 1.6% and a divergent one 4.8 times, so per-draw hot
data belongs in root fields and heap indices, and an `Addr` hop is for bulk and cold data.

In SPIR-V for the descriptor heap no fetch needs the `NonUniform` decoration, which the pinned
Slang drops in a helper that is not inlined; the conformance shaders mark those `[ForceInline]`.

### `rojoRHI::load`

```slang
T load<T>(Addr base, uint index);
```

Returns the `T` at byte address `base + index * sizeof(T)`, where `sizeof(T)` and every member
offset follow natural layout, equal to the C++ `sizeof` and `offsetof` of the shared struct.
Writes by earlier GPU work are visible only when ordered by a barrier (see
[synchronization](09-synchronization.md)).

Requirements: `base` is not the null address and names a buffer that is alive when the read
executes, or frame data produced in the frame that executes it; the `sizeof(T)` bytes read lie
inside that buffer; the byte address read is a multiple of 4 and of the natural alignment of `T`;
`T` contains no texture, sampler or handle type and no pointer, buffer memory being named by `Addr`
members; and `base` is dynamically uniform across the wave or marked with `rojoRHI::nonUniform`.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `device T*` load | `ByteAddressBuffer` from `ResourceDescriptorHeap[index]`, then `LoadAligned<T>` at offset: one raw access for a 2- or 4-component vector `T`, or a struct member at a multiple of its size, 4-byte accesses otherwise | `PhysicalStorageBuffer` load |
| Cost | native | costly: one descriptor fetch per base; measured on an RTX 3080 Ti at +19% over a root SRV for a uniform base, +1.6% for a wave-uniform one and 4.8 times for a divergent one | native |

### `rojoRHI::store`

```slang
void store<T>(Addr base, uint index, T value);
```

Writes `value` to byte address `base + index * sizeof(T)` under the same natural layout as
`rojoRHI::load`. The write is visible to later GPU work only when ordered by a barrier (see
[synchronization](09-synchronization.md)).

Requirements: `base` is not the null address and names a buffer created with
`BufferUsage::ShaderWrite` that is alive when the write executes; the `sizeof(T)` bytes written lie
inside that buffer; the byte address written is a multiple of 4 and of the natural alignment of
`T`; `T` contains no texture, sampler or handle type and no pointer; and `base` is dynamically
uniform across the wave or marked with `rojoRHI::nonUniform`.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `device T*` store | `RWByteAddressBuffer` from `ResourceDescriptorHeap[NonUniformResourceIndex(index + 1)]`, then `StoreAligned<T>` at offset: one raw access for a 2- or 4-component vector `T`, or a struct member at a multiple of its size, 4-byte accesses otherwise | `PhysicalStorageBuffer` store |
| Cost | native | costly: one descriptor fetch per base; measured on an RTX 3080 Ti at +19% over a root SRV for a uniform base, +1.6% for a wave-uniform one and 4.8 times for a divergent one | native |

## Heap indices

On Metal 4 a heap index reads an 8-byte resource ID from a hidden table the backend binds at a
reserved slot: one extra load. A prototype
compared this documented table with the consecutive `base + i` IDs of a texture view pool, which
skip the load but rest on undocumented ID arithmetic and a handle pun MSL does not define, and the
table was kept. The interface would be the same either way.

### `rojoRHI::texture`

```slang
// T : ITexelElement, defaulting to float4; `view` is a ViewIndex.
Texture1D<T>          texture1D<T = float4>(uint view);
Texture1DArray<T>     texture1DArray<T = float4>(uint view);
Texture2D<T>          texture2D<T = float4>(uint view);
Texture2DArray<T>     texture2DArray<T = float4>(uint view);
Texture2DMS<T>        texture2DMS<T = float4>(uint view);
Texture2DMSArray<T>   texture2DMSArray<T = float4>(uint view);
Texture3D<T>          texture3D<T = float4>(uint view);
TextureCube<T>        textureCube<T = float4>(uint view);
TextureCubeArray<T>   textureCubeArray<T = float4>(uint view);
RWTexture1D<T>        rwTexture1D<T = float4>(uint view);
RWTexture1DArray<T>   rwTexture1DArray<T = float4>(uint view);
RWTexture2D<T>        rwTexture2D<T = float4>(uint view);
RWTexture2DArray<T>   rwTexture2DArray<T = float4>(uint view);
RWTexture3D<T>        rwTexture3D<T = float4>(uint view);
```

Returns the texture view stored in slot `view` of the global view heap, typed by the function. The
`texture*` forms read sampled views and the `rwTexture*` forms read storage views; a cube is
written through a two-dimensional array storage view. Textures and samplers are always separate
objects: combined texture-sampler types are not part of the ABI.

Requirements: `view` is a slot filled by `Device::createView` or `Device::writeView` that is not
destroyed or released before the access executes; the view in the slot is a sampled view for a
`texture*` form and a storage view for an `rwTexture*` form, whose format reports both
`storageRead` and `storageWrite`; the view's texture type, array form and sample count match the
function; `T` matches the numeric class of the view's format (see
[formats and limits](15-formats-and-limits.md)); and `view` is dynamically uniform across the wave
or marked with `rojoRHI::nonUniform`. In a `sets` build
([part 4](05-shader-abi-part4.md#vulkan-on-the-android-floor)) the `view` of `texture2DMS` and
`texture2DMSArray` is dynamically uniform and may not be marked: a divergent index there is
undefined, and no layer reports it.

**Missing components** (since 1.6.0): a read of a color format that returns more components than
the format has gives 0 for a missing red, green or blue and 1 for a missing alpha, in the read's
numeric class (`1.0` for float-class formats, `1` for unsigned-integer formats), across sampled,
storage and multisample reads, block-compressed formats included. A depth format gives its depth in
the first component; its other components are undefined, because Metal leaves them so. The native
APIs give these values and the module adds nothing. Evidence by backend:

- Metal 4: Metal Shading Language Specification (2026-06-04), section 6.13, page 240
  (<https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf#page=240>),
  defines 0 for missing non-alpha color components and 1 for alpha (integral `0x1` for integer
  components), and leaves unspecified components of depth or stencil formats undefined.
- D3D12: HLSL, "Texture Object", "Default Values for Missing Components in a Texture"
  (<https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-to-type>),
  defines 0 for non-alpha components and 1 for alpha (`1.0f` for UNORM or FLOAT, `0x1` for SINT or
  UINT).
- Vulkan: Vulkan 1.4.368, chapter "Images", "Component Substitution", substitutes `(0, 0, 0, 1)`
  for missing `(R, G, B, A)` components; the chapter "Sampling" refers to it.

Read on an RTX 3080 Ti, driver 621.14, through D3D12 and Vulkan, and on an Apple M4 Pro under macOS
27.3.1 through Metal 4. The block-compressed formats with a missing component were BC4, BC5 and BC6H
on both, and ETC2 RGB8, EAC R11 and EAC RG11 on the M4 Pro. The M4 Pro's storage reads cover
one-channel formats only, without `R16Unorm`: it reports no other with a missing component. Other
vendors, other Apple GPUs and iOS are *unverified*.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | 8-byte resource ID read from the ID table at `buffer(1)`, through a Slang `__intrinsic_asm` over an argument-buffer table; `texture2DMS` and `texture2DMSArray` compile, but under the pinned Slang, 2026.14.1, `Load`, the `sample` subscript and `GetDimensions` on them lower to MSL the Metal compiler rejects, which is a build error and never a wrong read; [`rojoRHI::readSample`](#rojorhireadsample) and [`rojoRHI::multisampleSize`](#rojorhimultisamplesize) are the portable forms | `ResourceDescriptorHeap[view]`; a `Tex1D` or `Tex2D` view of a layer other than 0, and a `Cube` view of a cube other than the first, is a native array view there, read only through the array function ([`TextureViewDesc`](04-textures-and-heaps-part3.md#textureviewdesc)) | the resource heap, indexed by the view index at the image descriptor's stride; on the Android floor, the descriptor set's sampled-image array (storage-image array for `rwTexture*`), indexed by the view index |
| Cost | cheap: one extra 8-byte load, measured at about 3% for `read` and 7.5% for `sample` in a fetch-only kernel | native | native |

### `rojoRHI::readSample`

```slang
// T : ITexelElement; since 1.1.0
T readSample<T>(Texture2DMS<T> texture, uint2 coord, uint sample);
T readSample<T>(Texture2DMSArray<T> texture, uint2 coord, uint layer, uint sample);
```

Reads sample `sample` of the texel at `coord` of a multisampled texture, in layer `layer` for the
array form. It is the portable read of one sample: under the pinned Slang, `Load` and the `sample`
subscript on these types do not build for Metal, as [`rojoRHI::texture`](#rojorhitexture)'s mapping
says. Neither it nor `multisampleSize` adds a binding or changes a built-in, so
neither moved `ROJORHI_SHADER_ABI_VERSION`.

Requirements: `texture` was returned by `rojoRHI::texture2DMS` or `rojoRHI::texture2DMSArray` and
meets that function's requirements; `coord` is inside the view's extent, `layer` is below its layer
count and `sample` is below its sample count. A read outside them is undefined on every backend.
For missing components of a read, see [`rojoRHI::texture`](#rojorhitexture).

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `texture2d_ms<T>::read(uint2, uint)` and `texture2d_ms_array<T>::read(uint2, uint, uint)`, from the module's own `__intrinsic_asm`, because Slang passes `Load`'s signed coordinate to a `read` that takes an unsigned one | `Texture2DMS<T>::Load(int2, int)` and `Texture2DMSArray<T>::Load(int3, int)` | `OpImageFetch` with the `Sample` image operand |
| Cost | native | native | native |

### `rojoRHI::multisampleSize`

```slang
// T : ITexelElement; since 1.1.0
uint3 multisampleSize<T>(Texture2DMS<T> texture);        // width, height, sample count
uint4 multisampleSize<T>(Texture2DMSArray<T> texture);   // width, height, layer count, sample count
```

Returns the size of a multisampled view: its width and height in texels, its layer count for the
array form, and its sample count, in the order of HLSL's `GetDimensions`. A multisampled texture has
one mip level, so the function takes none. It is the portable size query, because `GetDimensions` on
these types does not build for Metal under the pinned Slang. `texture` meets `readSample`'s
requirement.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | `get_width()`, `get_height()`, `get_num_samples()` and, for the array, `get_array_size()`, from the module's own `__intrinsic_asm`, because Slang passes a level argument that the multisample getters do not take | `GetDimensions` with its sample-count output | `OpImageQuerySize` and `OpImageQuerySamples` |
| Cost | native | native | native |

Both entries are verified on Metal 4 and on D3D12's one GPU: the ABI cases compile them for every
target, and `[conformance]` cases read each multisampled format sample by sample at every reported
count, one layer of a `float4` array, and both sizes. The per-sample case needs a sample each side
of a texel's vertical centre line, which D3D12's quality 0, the vendor's pattern, does not promise.

### `rojoRHI::wTexture`

```slang
// T : ITexelElement, defaulting to float4; `view` is a ViewIndex.
WTexture1D<T>         wTexture1D<T = float4>(uint view);
WTexture1DArray<T>    wTexture1DArray<T = float4>(uint view);
WTexture2D<T>         wTexture2D<T = float4>(uint view);
WTexture2DArray<T>    wTexture2DArray<T = float4>(uint view);
WTexture3D<T>         wTexture3D<T = float4>(uint view);
```

Returns the storage view stored in slot `view` of the global view heap as a write-only texture,
one form beside each `rwTexture*` form. A write-only texture is written with `Store(coord, value)`
and cannot be read: a subscript, `Load` or any other read of it is a compile error. Use it for a
format whose `FormatCapabilities` report `storageWrite` without `storageRead`, such as `RG16Float`
on the hardware floor (see [formats and limits](15-formats-and-limits.md)); a format with both may
use either form.

Requirements: as for `rojoRHI::texture`, with the view in the slot a storage view whose texture
type and array form match the function, and whose format reports `storageWrite`.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Lowering | an `access::write` texture of the matching shape, read from the ID table at `buffer(1)` as for `rojoRHI::texture`; `Store` is `write` | `RWTexture*` of the matching shape from `ResourceDescriptorHeap[view]`, written by subscript and never read | storage image of `Unknown` format from the resource heap (the storage-image array of the descriptor set on the Android floor), written with `OpImageWrite`; it needs `StorageImageWriteWithoutFormat` alone, and Slang emits no `NonReadable` decoration |
| Cost | cheap: one extra 8-byte load, as for `rojoRHI::texture` | native | native |
