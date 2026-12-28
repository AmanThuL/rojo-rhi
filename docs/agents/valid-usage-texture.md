# Valid usage rules: `texture`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-texture-0001` | `format` is not `Format::Undefined`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0002` | Every extent component is at least 1 and at most the dimension limit for `type` in [limits](../spec/15-formats-and-limits-part2.md#limits). | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0003` | `extent.height` is 1 for `Tex1D` and `Tex1DArray`, and `extent.depth` is 1 for every type except `Tex3D`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0004` | `extent.width` equals `extent.height` for `Cube` and `CubeArray`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0005` | `layers` is 1 for `Tex1D`, `Tex2D` and `Tex3D`, 6 for `Cube`, a positive multiple of 6 for `CubeArray`, and at least 1 for the other array types. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0006` | `mips` is at least 1 and at most floor(log2(max(width, height, depth))) + 1. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0007` | `samples` is 1, 2, 4 or 8 and is supported for `format`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0008` | When `samples` is greater than 1, `type` is `Tex2D` or `Tex2DArray`, `mips` is 1, and `usage` contains neither `Storage` nor `Sparse`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0009` | `usage` is not `None` and does not contain both `RenderTarget` and `DepthStencil`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0010` | Each usage bit is supported for `format`: `DepthStencil` only for a depth or stencil format, `RenderTarget` only where the format capabilities report `colorAttachment`, and `Storage` only where they report `storageRead` or `storageWrite`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0011` | `type` is not `Tex3D` when `usage` contains `DepthStencil`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0012` | `usage` contains `Sparse` only when `Device::capabilities` reports sparse resources. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0013` | `bytesPerRow` is at least the packed row size of the subresource and a multiple of the format's texel or block size. | [`TextureData`](../spec/04-textures-and-heaps.md#texturedata) |
| `VU-rojo-texture-0014` | For a `Tex3D` mip, `bytesPerImage` is at least `bytesPerRow` times the rows of one slice; otherwise `bytesPerImage` is 0. | [`TextureData`](../spec/04-textures-and-heaps.md#texturedata) |
| `VU-rojo-texture-0015` | A non-empty `bytes` holds at least the bytes the strides imply for the whole subresource. | [`TextureData`](../spec/04-textures-and-heaps.md#texturedata) |
| `VU-rojo-texture-0016` | `mipCount` and `layerCount` are not 0. | [`SubresourceRange`](../spec/04-textures-and-heaps.md#subresourcerange) |
| `VU-rojo-texture-0017` | `baseMip` plus `mipCount`, unless `kAllMips`, is at most the texture's `mips`; `baseLayer` plus `layerCount`, unless `kAllLayers`, is at most its `layers`. | [`SubresourceRange`](../spec/04-textures-and-heaps.md#subresourcerange) |
| `VU-rojo-texture-0018` | `initial` is empty or has exactly `desc.mips * desc.layers` entries. | [`Device::createTexture`](../spec/04-textures-and-heaps.md#devicecreatetexture) |
| `VU-rojo-texture-0019` | `initial` is empty when `desc.usage` contains `Sparse`. | [`Device::createTexture`](../spec/04-textures-and-heaps.md#devicecreatetexture) |
| `VU-rojo-texture-0020` | `initial` is empty unless `desc.usage` contains `Sampled`. | [`Device::createTexture`](../spec/04-textures-and-heaps.md#devicecreatetexture) |
| `VU-rojo-texture-0021` | `initial` is empty when `desc.samples` is greater than 1. | [`Device::createTexture`](../spec/04-textures-and-heaps.md#devicecreatetexture) |
| `VU-rojo-texture-0022` | `usage` is exactly `Sampled` or exactly `Storage`, and the texture was created with that usage. | [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) |
| `VU-rojo-texture-0023` | `type` is compatible with the texture's type: a `Tex1D` or `Tex1DArray` view of a `Tex1D` or `Tex1DArray` texture; a `Tex2D` or `Tex2DArray` view of a `Tex2D`, `Tex2DArray`, `Cube` or `CubeArray` texture; a `Cube` view of a `Cube` or `CubeArray` texture; a `CubeArray` view of a `CubeArray` texture; a `Tex3D` view of a `Tex3D` texture. | [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) |
| `VU-rojo-texture-0024` | A `Tex1D`, `Tex2D` or `Tex3D` view covers one layer, a `Cube` view six faces, and a `CubeArray` view a multiple of six faces. | [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) |
| `VU-rojo-texture-0025` | `format` is `Undefined`, the texture's format, or that format's sRGB or linear counterpart. | [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) |
| `VU-rojo-texture-0026` | A `Storage` view covers exactly one mip, and its texture has `samples` 1. | [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) |
| `VU-rojo-texture-0027` | `aspect` is `Color` for a color format. For a depth format, `aspect` is `Depth`, or, with the texture's format `D32FloatS8` only, `Stencil`; `format` is then `Undefined` or the texture's own format, and a `Stencil` view is `Sampled`. | [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) |
| `VU-rojo-texture-0028` | `texture` is destroyed only after every slot holding a view of it has been destroyed, released or rewritten. | [`Device::createView`](../spec/04-textures-and-heaps-part3.md#devicecreateview) |
| `VU-rojo-texture-0029` | `maxAnisotropy` is between 1 and 16 inclusive. | [`SamplerDesc`](../spec/04-textures-and-heaps-part2.md#samplerdesc) |
| `VU-rojo-texture-0030` | When `maxAnisotropy` is greater than 1, `filter` and `mipFilter` are `Linear`. | [`SamplerDesc`](../spec/04-textures-and-heaps-part2.md#samplerdesc) |
| `VU-rojo-texture-0031` | An `IndexRange` passed to RojoRHI is a value returned by `Device::reserveViews` or `Device::reserveSamplers`, unmodified, that has not been released. | [`IndexRange`](../spec/04-textures-and-heaps-part2.md#indexrange) |
| `VU-rojo-texture-0032` | `count` is greater than zero. | [`Device::reserveViews`](../spec/04-textures-and-heaps-part2.md#devicereserveviews) |
| `VU-rojo-texture-0033` | `range.kind` is `Views` and `index` is less than `range.count`. | [`Device::writeView`](../spec/04-textures-and-heaps-part2.md#devicewriteview) |
| `VU-rojo-texture-0034` | `desc` satisfies the [`TextureViewDesc`](../spec/04-textures-and-heaps-part3.md#textureviewdesc) rules for `texture`, and `texture` outlives the slot as [`Device::createView`](../spec/04-textures-and-heaps-part3.md#devicecreateview) requires. | [`Device::writeView`](../spec/04-textures-and-heaps-part2.md#devicewriteview) |
| `VU-rojo-texture-0035` | `count` is greater than zero. | [`Device::reserveSamplers`](../spec/04-textures-and-heaps-part2.md#devicereservesamplers) |
| `VU-rojo-texture-0036` | `range.kind` is `Samplers` and `index` is less than `range.count`. | [`Device::writeSampler`](../spec/04-textures-and-heaps-part2.md#devicewritesampler) |
| `VU-rojo-texture-0037` | `desc` satisfies the [`SamplerDesc`](../spec/04-textures-and-heaps-part2.md#samplerdesc) rules. | [`Device::writeSampler`](../spec/04-textures-and-heaps-part2.md#devicewritesampler) |
| `VU-rojo-texture-0038` | `range` satisfies the [`IndexRange`](../spec/04-textures-and-heaps-part2.md#indexrange) rules; in particular it has not already been released. | [`Device::release`](../spec/04-textures-and-heaps-part2.md#devicerelease) |
| `VU-rojo-texture-0039` | `layers` is at most `Limits::maxTextureLayers`; for cube types each face counts as a layer. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0040` | `initial` is empty when `desc.format` is `Format::D32FloatS8`, which has no packed texel size. | [`Device::createTexture`](../spec/04-textures-and-heaps.md#devicecreatetexture) |
| `VU-rojo-texture-0041` | `baseMip` is less than the texture's `mips`, and `baseLayer` is less than its `layers`. | [`SubresourceRange`](../spec/04-textures-and-heaps.md#subresourcerange) |
| `VU-rojo-texture-0042` | `mips` is 1 for `Tex1D` and `Tex1DArray`, because Metal has no mipmapped one-dimensional textures. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0043` | When `maxAnisotropy` is greater than 1, `magFilter` is empty or `Linear`. | [`SamplerDesc`](../spec/04-textures-and-heaps-part2.md#samplerdesc) |
| `VU-rojo-texture-0044` | `minLod` is at least 0 and at most `maxLod`. | [`SamplerDesc`](../spec/04-textures-and-heaps-part2.md#samplerdesc) |
| `VU-rojo-texture-0045` | Retired in 1.2.0: `lodBias` lies in `[-15, 15]`. | [`SamplerDesc`](../spec/04-textures-and-heaps-part2.md#samplerdesc) |
| `VU-rojo-texture-0046` | `usage` contains `AttachmentRead` only together with `RenderTarget`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0047` | `usage` contains `AttachmentRead` only where `Capabilities::colorAttachmentRead` is true. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0048` | When `usage` contains `Transient`, it contains `RenderTarget` or `DepthStencil` and contains no other usage bit except `AttachmentRead`. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
| `VU-rojo-texture-0049` | When `usage` contains `Transient`, `type` is `TextureType::Tex2D` and `mips` is 1. | [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc) |
