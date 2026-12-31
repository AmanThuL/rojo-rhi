# 12. Upscaling

**Status**: Accepted
**API version**: 1.5.2

An upscaler reconstructs a high-resolution image from a jittered low-resolution frame, its depth,
its motion and the upscaler's private history. The interface fronts several vendor implementations
behind one descriptor. Vendor SDKs and their licensing
are backend business: public headers name no vendor type, and an implementation either is compiled
into the backend or is not. `Device::capabilities().upscalers` ([device](02-device.md)) lists the
kinds the device can create, each with the input scale range it reconstructs within.

On Metal 4 the implementation is MetalFX, recorded between encoders. An iOS simulator build has no
MetalFX: it reports no upscaler and `createUpscaler` refuses with `Unsupported`. MetalFX on an iOS
device is *unverified*. The D3D12 backend compiles FSR in always, loading the FidelityFX runtime
beside the executable at device creation, and lists it when that runtime is present; DLSS and XeSS
are compiled in only when the build opts into them (`--rojorhi_dlss=y`, `--rojorhi_xess=y`, both off
by default), and each is then listed when its runtime beside the executable takes the device.
`Upscaler` is a resource handle ([fundamentals](01-fundamentals.md)) released with
`Device::destroy`, deferred like any resource. Inputs and outputs are ordered by ordinary barriers
([synchronization](09-synchronization.md)); the implementation's own resources are synchronized by
the backend. The vendor SDKs' threading rules and the application identity they take are in [part
2](12-upscaling-part2.md).

**Unverified identifiers.** The identifiers of the Vulkan column (FidelityFX, NGX and XeSS) and the
FidelityFX SDK's Vulkan support are unverified against the SDK headers; cells that name them say
so. The D3D12 column is checked against the headers of FidelityFX SDK v2.3.0, DLSS SDK v310.9.16
and XeSS SDK v3.0.2, and its DLSS and XeSS cells ran on an NVIDIA GeForce RTX 3080 Ti on driver
621.14, XeSS through its cross-vendor path; other vendors are unverified.

### `UpscalerKind`
```cpp
enum class UpscalerKind : uint8_t { Auto, MetalFX, DLSS, FSR, XeSS };
```

| Enumerator | Meaning |
|---|---|
| `Auto` | The backend's preferred available kind, never XeSS: MetalFX on Metal 4; on D3D12 DLSS on NVIDIA when compiled in and supported, otherwise FSR |
| `MetalFX` | Apple MetalFX temporal scaler |
| `DLSS` | NVIDIA DLSS super resolution |
| `FSR` | AMD FidelityFX Super Resolution, temporal |
| `XeSS` | Intel XeSS super resolution |

Requesting a kind that is not compiled in, or that the device or driver refuses, makes
`Device::createUpscaler` return an error; it is never a silent substitution.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `MetalFX` | `MTL4FX::TemporalScaler` | impossible | impossible |
| `DLSS` | impossible | NGX DLSS super-resolution feature (`NVSDK_NGX_Feature_SuperSampling`), when compiled in, on an NVIDIA adapter whose NGX reports `SuperSampling.Available` with no driver update needed and with `nvngx_dlss.dll` beside the executable, on the one device of the process that holds NGX ([part 2](12-upscaling-part2.md#vendor-threading-rules)) | NGX DLSS feature through its Vulkan entry points (unverified) |
| `FSR` | impossible: the FidelityFX SDK has no Metal backend | FidelityFX upscale context, always compiled in; listed only when the loaded runtime offers an upscaler provider for the device | FidelityFX upscale context through a Vulkan backend (unverified: Vulkan support of the current FidelityFX SDK) |
| `XeSS` | impossible | XeSS super-resolution context, when compiled in, with `libxess.dll` beside the executable and an `xessD3D12CreateContext` on the device that succeeds | XeSS context through its Vulkan entry points (unverified) |
| Cost | native: MetalFX only; every other kind fails creation | native: FSR always; DLSS and XeSS when compiled in and their runtimes take the device | native: FSR, DLSS and XeSS through their Vulkan SDKs |

### `UpscalerSupport`
```cpp
struct UpscalerSupport {
    UpscalerKind kind = UpscalerKind::MetalFX;
    float minInputScale = 1.0f;  // smallest input extent over output extent, per axis, in (0, 1]
    float maxInputScale = 1.0f;  // largest, at least minInputScale and at most 1
};
```
One entry of `Capabilities::upscalers`: a kind the device creates and the input scales it takes. A
scale is an input extent over the output extent, per axis. The range covers every mode the kind
has, so it bounds what a descriptor asks for, not what one upscaler reconstructs: a caller that
sizes `UpscalerDesc::input` from `output` keeps the ratio within `[minInputScale, maxInputScale]`,
and one that varies `UpscaleParams::inputContent` keeps each axis from that upscaler's
`Device::minInputContent` up to its `input`. Outside the range, Metal 4's creation returns
`Unsupported` for a descriptor whose `input` over `output` is below `minInputScale` and raises a
smaller per-frame content to the smallest it takes; FSR takes any content. DLSS and XeSS are
created for the quality mode whose input range holds `input` over `output`, creation returns
`Unsupported` when none does, and they take no content below that mode's (`VU-rojo-upscale-0018`). XeSS
wants a per-frame content's aspect ratio close to the output's, a note and not a rule.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `minInputScale`, `maxInputScale` | `1 / MTLFX::TemporalScalerDescriptor::supportedInputContentMaxScale` and `min(1, 1 / supportedInputContentMinScale)` | FSR: 1/3 and 1, FidelityFX's quality modes from native AA to ultra performance, the ratios an FSR context reports for them. DLSS: 0.5 and 1, the part of its quality modes' render ranges that reaches 1 without a gap, per axis the more cautious bound, as `NGX_DLSS_GET_OPTIMAL_SETTINGS` reports them for a 3840x2160 output (ultra performance takes exactly 1/3, and no mode the scales between); fixed rather than read at creation, because reading it initializes NGX, which takes seconds. XeSS: the same of `xessGetOptimalInputResolution` over its quality settings, 1/3 to 1 | as D3D12 (unverified) |
| Cost | native: queried once at creation | native: queried once at creation | native: queried once at creation |

### `UpscalerFlags`
```cpp
enum class UpscalerFlags : uint32_t {
    None = 0, HDR = 1u << 0, ReversedDepth = 1u << 1, AutoExposure = 1u << 2,
};
constexpr UpscalerFlags operator|(UpscalerFlags, UpscalerFlags) noexcept;
constexpr UpscalerFlags operator&(UpscalerFlags, UpscalerFlags) noexcept;
```
A bit set fixed at creation.

| Flag | Meaning |
|---|---|
| `HDR` | Color input is high dynamic range scene-linear, not display-referred |
| `ReversedDepth` | Larger depth values are nearer the camera |
| `AutoExposure` | The implementation computes exposure itself; `UpscaleParams::exposure` is ignored |

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `HDR` | no descriptor flag: MetalFX takes the scene-linear input as given | FSR `FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE`; DLSS `NVSDK_NGX_DLSS_Feature_Flags_IsHDR`; XeSS without `XESS_INIT_FLAG_LDR_INPUT_COLOR`, which it sets otherwise | unverified: the same SDK flags |
| `ReversedDepth` | `depthReversed` | FSR `FFX_UPSCALE_ENABLE_DEPTH_INVERTED`; DLSS `NVSDK_NGX_DLSS_Feature_Flags_DepthInverted`; XeSS `XESS_INIT_FLAG_INVERTED_DEPTH` | unverified: the same SDK flags |
| `AutoExposure` | `autoExposureEnabled` | FSR `FFX_UPSCALE_ENABLE_AUTO_EXPOSURE`; DLSS `NVSDK_NGX_DLSS_Feature_Flags_AutoExposure`; XeSS `XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE`, and `XESS_INIT_FLAG_EXPOSURE_SCALE_TEXTURE` without it | unverified: the same SDK flags |
| Cost | native | native | native |

### `UpscalerDesc`
```cpp
struct UpscalerDesc {
    UpscalerKind kind = UpscalerKind::Auto;
    Extent2D input, output;
    Format color = Format::RGBA16Float, depth = Format::D32Float, motion = Format::RG16Float;
    Format outputFormat = Format::RGBA16Float;
    UpscalerFlags flags = UpscalerFlags::None;
    std::string_view label;
};
```
`Extent2D` is defined in [fundamentals](01-fundamentals.md#extent2d).

| Field | Meaning |
|---|---|
| `kind` | Implementation to create |
| `input` | Allocated extent of the color, depth, motion and reactive inputs, in texels |
| `output` | Extent of the reconstructed output, in texels |
| `color` | Format of the color input |
| `depth` | Format of the depth input |
| `motion` | Format of the two-channel motion input |
| `outputFormat` | Format of the reconstructed output |
| `flags` | Creation-time behaviour |
| `label` | Diagnostic label, copied at creation; defaults to `rojorhi.upscaler.unnamed` |

The active content inside `input` may shrink per frame through `UpscaleParams::inputContent`, so
one upscaler serves dynamic resolution without re-creation.

The formats added in API version 1.1.0 are not upscaler formats yet. MetalFX documents no list of
the formats it takes, and none of them has been run through an upscaler on either backend;
`VU-rojo-upscale-0003` admits one when a conformance case has run it.

#### Valid usage
- `VU-rojo-upscale-0001` `input.width` and `input.height` are greater than zero.
- `VU-rojo-upscale-0002` `output.width` is at least `input.width`, and `output.height` is at least
  `input.height`.
- `VU-rojo-upscale-0003` `color` and `outputFormat` are color formats, `depth` is a depth format,
  and `motion` is a two-channel floating-point format; each is a format of API version 1.0, a
  `Format` enumerator up to `RGB10A2Unorm`.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Descriptor | `MTLFX::TemporalScalerDescriptor` | FSR `ffxCreateContextDescUpscale`, `maxRenderSize` the input and `maxUpscaleSize` the output, chained to `ffxCreateContextDescUpscaleVersion` and `ffxCreateBackendDX12Desc`; DLSS `NVSDK_NGX_DLSS_Create_Params`, `InWidth` and `InHeight` the input, `InTargetWidth` and `InTargetHeight` the output, `InPerfQualityValue` the mode whose dynamic render range holds the input and whose optimal extent is nearest it, and `NVSDK_NGX_DLSS_Feature_Flags_MVLowRes` always set (motion is at the input extent, without jitter); XeSS `xess_d3d12_init_params_t`, `outputResolution` the output and `qualitySetting` chosen as DLSS's mode is, with `XESS_INIT_FLAG_RESPONSIVE_PIXEL_MASK` always set and the responsive clamp `xessSetMaxResponsiveMaskValue` 1; an sRGB output is refused with `Unsupported` for both, which write through an unordered-access view of the resource's format, and so is an XeSS output whose format is not the color format, which the XeSS guide requires | unverified: FSR `ffxCreateContextDescUpscale`; DLSS `NVSDK_NGX_DLSS_Create_Params`; XeSS `xess_vk_init_params_t` |
| Dynamic content | `inputContentPropertiesEnabled`, with the scale range derived from `input`, `output` and device support; a content extent whose scale passes `supportedInputContentMaxScale` is raised to the smallest the range takes | FSR `FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION`, always set; DLSS takes the content as `InRenderSubrectDimensions` and XeSS as `inputWidth` and `inputHeight` of each frame | the same as D3D12 |
| Cost | native | native | native |

### `Device::createUpscaler`
```cpp
Result<Upscaler> Device::createUpscaler(const UpscalerDesc& desc) noexcept;
```
Creates the implementation `desc.kind` selects, with its private history; `Auto` selects the kind of
the first entry `Capabilities::upscalers` lists other than XeSS, which is created only by name, and
refuses with `ErrorCategory::Unsupported` on a device that lists no other. Creation returns an
error when the kind is unavailable on this device, when the implementation rejects the extent ratio
or a format, or when the platform refuses the object. Creation is free-threaded and synchronous,
except as `VU-rojo-upscale-0017` holds XeSS to one thread.

#### Valid usage
- `VU-rojo-upscale-0017` While an XeSS upscaler exists in the process, every call that reaches
  XeSS runs on the thread that created the first of the live XeSS upscalers: `createDevice`,
  `Device::createUpscaler` of an XeSS upscaler, `CommandList::upscale` of one, and the
  `Device::beginFrame` or `destroyDevice` that releases one. The thread is free again once the last
  is released; `Device::destroy` of the upscaler is free-threaded.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTLFX::TemporalScalerDescriptor::newTemporalScaler(device, compiler)`, one at a time in the process under a backend mutex, because MetalFX creation fills a table of Metal's without a lock; an extent ratio above `supportedInputContentMaxScale` or an output under 4 texels in an axis is refused first. A scaler is created once on a recording device too, unlike a pipeline: Metal was observed to serve later starts either way (Apple M4 Pro, macOS 27.3.1) | FSR `ffxCreateContext`, one at a time in the process under a backend mutex, because the FidelityFX loader is one per process and documents no thread safety; a device that does not list FSR refuses it with `Unsupported` first, and so does an input under 2 texels in an axis, because FidelityFX makes surfaces at half the input extent (a 1x1 input made a zero-sized resource on WARP); DLSS `NGX_D3D12_CREATE_DLSS_EXT` (`NVSDK_NGX_D3D12_CreateFeature` of `NVSDK_NGX_Feature_SuperSampling`) with a parameter map of its own from `NVSDK_NGX_D3D12_GetCapabilityParameters` and `FreeMemOnReleaseFeature` set, under a backend mutex, since NGX documents no thread safety; NGX refuses an axis under 32 texels with `NVSDK_NGX_Result_FAIL_InvalidParameter`, which is `Unsupported`; XeSS `xessD3D12CreateContext`, `xessSetMaxResponsiveMaskValue` and `xessD3D12Init`, under a backend mutex for the same reason; both are refused with `Unsupported` first when no quality mode's input range holds the extent; XeSS also refuses with `Unsupported` an input whose aspect ratio is not the output's, an input height more than one texel off `input.width × output.height / output.width`, rounded | unverified: FSR `ffxCreateContext`; DLSS `NVSDK_NGX_VULKAN_CreateFeature`; XeSS `xessVKCreateContext` and `xessVKInit` |
| Cost | native | cheap: DLSS feature creation records into a backend-owned command list, executed on a backend-owned queue and waited for; DLSS and XeSS create a 1x1 exposure of 1.0, and XeSS a cleared mask at the input extent, filled by the stager | cheap: DLSS feature creation records into a backend-owned command buffer |

### `Device::minInputContent`
```cpp
Extent2D Device::minInputContent(Upscaler upscaler) const noexcept;
```
Returns the smallest `UpscaleParams::inputContent`, per axis, that this upscaler reconstructs. The
value is fixed at creation, at least 1 by 1 and at most the descriptor's `input` in each axis; the
largest content is always the descriptor's `input` (`VU-rojo-upscale-0015`). The call records no
GPU work and is free-threaded. Since 1.1.0.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Value | the smallest content whose scale to the output stays within `MTLFX::TemporalScalerDescriptor::supportedInputContentMaxScale`, computed at creation; `CommandList::upscale` raises a smaller non-zero content to it | FSR: 1 by 1, since FSR takes any content; DLSS and XeSS, when compiled in: the smallest render extent of the mode chosen at creation, as `NGX_DLSS_GET_OPTIMAL_SETTINGS` or `xessGetOptimalInputResolution` reported it for the output, stored with no further SDK call; `CommandList::upscale` passes a content unchanged | the values of the D3D12 column, through each SDK's Vulkan entry points (unverified) |
| Cost | native: stored at creation | native: stored at creation | native: stored at creation |

### `UpscaleParams`
```cpp
struct UpscaleParams {
    Texture color, depth, motion, output;
    Texture exposure = {}, reactive = {};
    Extent2D inputContent = {};
    float jitterX = 0.0f, jitterY = 0.0f;
    float motionScaleX = 1.0f, motionScaleY = 1.0f;
    float preExposure = 1.0f;
    float sharpness = 0.0f;
    bool reset = false;
    std::string_view label;
};
```

| Field | Meaning |
|---|---|
| `color` | Jittered color input; scene-linear and pre-exposed by `preExposure` with `UpscalerFlags::HDR` |
| `depth` | This frame's depth |
| `motion` | Per-pixel motion; scaled by `motionScaleX` and `motionScaleY`, it points from the current position to the previous one, in input pixels |
| `output` | Reconstructed result at the descriptor's `output` extent |
| `exposure` | Optional 1x1 exposure multiplier for the color input; null means 1.0; ignored with `UpscalerFlags::AutoExposure` |
| `reactive` | Optional per-pixel weight; 1.0 asks for no history accumulation; null means none |
| `inputContent` | Active origin-anchored rectangle of the inputs; zero in both axes means the whole `input` extent |
| `jitterX`, `jitterY` | Sub-pixel raster jitter of this frame, in input texels, positive down |
| `motionScaleX`, `motionScaleY` | Converts stored motion to input pixels |
| `preExposure` | Positive multiplier already applied to the color input |
| `sharpness` | Sharpening strength from 0 to 1; implementations without a sharpening pass ignore it |
| `reset` | Discards the history before this frame, as after a camera cut |
| `label` | Debug-group label of the operation in captures and scope timings, copied while recording |

#### Valid usage
- `VU-rojo-upscale-0004` `preExposure` is greater than zero.
- `VU-rojo-upscale-0005` `sharpness` is at least 0 and at most 1.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Inputs | `colorTexture`, `depthTexture`, `motionTexture`, `exposureTexture`, `reactiveMaskTexture`, `outputTexture` | FSR `ffxDispatchDescUpscale` `color`, `depth`, `motionVectors`, `exposure`, `reactive` and `output`, each an `FfxApiResource` of mip 0 of layer 0 with the format its view reads (the output's sRGB format as its linear counterpart); a `D32Float` depth is `R32_FLOAT` with `FFX_API_RESOURCE_USAGE_DEPTHTARGET`, and a `D32FloatS8` depth is read through `R32_FLOAT_X8X24_TYPELESS` as `R32_FLOAT` with `DEPTHTARGET` and `STENCILTARGET`, which FSR reads as it reads the `D32Float` depth (the reference has no 24-bit depth format); the inputs in `FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ`, the legacy `NON_PIXEL_SHADER_RESOURCE \| PIXEL_SHADER_RESOURCE` that `LAYOUT_SHADER_RESOURCE` maps to, and the output in `FFX_API_RESOURCE_STATE_UNORDERED_ACCESS`, which `LAYOUT_UNORDERED_ACCESS` maps to; a null `exposure` or `reactive` is an empty `FfxApiResource`. DLSS `NVSDK_NGX_D3D12_DLSS_Eval_Params` and XeSS `xess_d3d12_execute_params_t` take each texture's `ID3D12Resource` in the same states, `pInColor`, `pInDepth`, `pInMotionVectors`, `pInExposureTexture` and `pInOutput`, and `pColorTexture`, `pDepthTexture`, `pVelocityTexture`, `pExposureScaleTexture`, `pResponsivePixelMaskTexture` and `pOutputTexture`; the SDKs read a typeless depth resource as its depth plane, so `D32Float` and `D32FloatS8` pass as created; a null `exposure` binds a backend-owned 1x1 `R16_FLOAT` of 1.0 unless `AutoExposure` is set | unverified: the Vulkan counterparts of the same SDK structures |
| Frame values | `inputContentWidth` and `inputContentHeight`, `jitterOffsetX` and `jitterOffsetY`, `motionVectorScaleX` and `motionVectorScaleY`, `preExposure`, `reset` | FSR `renderSize` (`inputContent`, or the input extent when it is zero), `upscaleSize` (the output extent), `jitterOffset`, `motionVectorScale`, `preExposure` and `reset`; `jitterOffset` takes `jitterX` and `jitterY` unchanged, in input texels with y down, the offset by which the projection moved the scene, so a positive value moves the reconstructed content left or up; `frameTimeDelta` is 1000/60 ms and the camera is fixed (`cameraNear` 0.1, `cameraFar` 100, `cameraFovAngleVertical` 1 radian, `viewSpaceToMetersFactor` 1), since `UpscaleParams` carries neither; DLSS `InRenderSubrectDimensions`, `InJitterOffsetX` and `InJitterOffsetY`, `InMVScaleX` and `InMVScaleY`, `InPreExposure`, `InReset` and `InFrameTimeDeltaInMsec` 1000/60; XeSS `inputWidth` and `inputHeight`, `jitterOffsetX` and `jitterOffsetY`, `resetHistory`, and the context's `xessSetVelocityScale` and `xessSetExposureMultiplier` (the inverse of `preExposure`), set before the execution when they changed; both take the jitter unchanged, as FSR does, and raise a content below the chosen mode's smallest render extent to it | render size, jitter offset, motion vector scale, pre-exposure, reset and sharpness fields of the same structures |
| Sharpness | ignored: the temporal scaler has no sharpening pass | honoured by FSR: `sharpness`, with `enableSharpening` set when it is above zero; ignored by DLSS, which removed its sharpening pass (`InSharpness` 0), and by XeSS, which has none | honoured by FSR; ignored by DLSS and XeSS |
| Reactive mask | enabled at creation; a null `reactive` binds a backend-owned cleared mask | FSR `reactive`, empty when `reactive` is null; ignored by DLSS, whose guide (310.9.16, section 3.15) says the latest models do not use the bias-current-color mask and it should not be used; XeSS `pResponsivePixelMaskTexture`, enabled at creation with its clamp at 1, a null `reactive` binding a backend-owned cleared mask | unverified: FSR reactive mask; DLSS bias-current-color mask; XeSS responsive pixel mask |
| Cost | native | native | native |

### `CommandList::upscale`
```cpp
void CommandList::upscale(Upscaler upscaler, const UpscaleParams& params) noexcept;
```
Records one reconstruction. The implementation reads the inputs and its history and writes
`output`, as compute work; it reads and writes mip level 0 of array layer 0 of each texture.
Before the call, the caller's barriers make the inputs readable in `Layout::ShaderRead` and the
output writable in `Layout::ShaderWrite`; after it, a barrier from shader write orders later uses
of the output. The output needs `TextureUsage::RenderTarget` as
well as `TextureUsage::Storage` because MetalFX can require render-target usage of its output. The
operation forms its own scope named `params.label`, defaulted to `rojorhi.upscale.unnamed`, a debug
group on a device with debug markers.

#### Valid usage
- `VU-rojo-upscale-0006` The command list was acquired for `QueueType::Graphics`.
- `VU-rojo-upscale-0007` No render pass is open on the command list.
- `VU-rojo-upscale-0008` The upscaler is used by at most one `CommandList::upscale` per frame.
- `VU-rojo-upscale-0009` `color`, `depth`, `motion` and `output` are not null.
- `VU-rojo-upscale-0010` `color`, `depth` and `motion` have the formats of the upscaler's
  descriptor and an extent of exactly its `input`.
- `VU-rojo-upscale-0011` `output` has the descriptor's `outputFormat` and an extent of exactly
  its `output`, and is none of the input textures.
- `VU-rojo-upscale-0012` A non-null `exposure` is a 1x1 `Format::R16Float` texture; a non-null
  `reactive` is a `Format::R8Unorm` texture with an extent of exactly the descriptor's `input`.
- `VU-rojo-upscale-0013` Every input was created with `TextureUsage::Sampled`.
- `VU-rojo-upscale-0014` `output` was created with `TextureUsage::Storage` and
  `TextureUsage::RenderTarget`.
- `VU-rojo-upscale-0015` `inputContent` is zero in both axes, or its width and height are each at
  least one texel and at most the descriptor's `input` in that axis.
- `VU-rojo-upscale-0018` On a DLSS or XeSS upscaler, a non-zero `inputContent` is at least the
  upscaler's `Device::minInputContent` in each axis.
- `VU-rojo-upscale-0016` At execution every input is in `Layout::ShaderRead` and `output` is in
  `Layout::ShaderWrite`. Checked by the validation tracker.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | set the scaler's inputs, then `MTL4FX::TemporalScaler::encodeToCommandBuffer` between encoders | FSR `ffxDispatch` with `ffxDispatchDescUpscale` on the Graphics list, inside the upscale's PIX event with `debugMarkers` and, when timed, its timestamp pair; FidelityFX records its own legacy barriers from the states the inputs name and back. Then `SetDescriptorHeaps` sets the backend's heaps again, and the global root signature of each side, the root block, `b1`, the pipeline and the topology are left for the next dispatch, draw or `setPipeline` to set again; no lock. DLSS `NGX_D3D12_EVALUATE_DLSS_EXT` (`NVSDK_NGX_D3D12_EvaluateFeature`), under NGX's lock of the process, and XeSS `xessD3D12Execute`, with no lock, take the same place and the same restore; neither records a barrier on the caller's resources | unverified: FSR `ffxDispatch`; DLSS `NGX_VULKAN_EVALUATE_DLSS_EXT`; XeSS `xessVKExecute` |
| Cost | cheap: ends the open compute encoder; a carrier encoder waits at queue level for every earlier stage and an `MTL::Fence` carries that into MetalFX's own encoders, and the list's end waits on the fence and holds back every later stage | cheap: one `SetDescriptorHeaps` after the vendor call, before an XeSS execution one call per context value that changed, and for DLSS one uncontended lock acquire; the next dispatch or graphics `setPipeline` sets its side's global root signature, the next dispatch or draw the root block when one is set and the next direct draw `b1` again, and the pipeline and topology are set again | cheap: the backend rebinds its descriptor heap and push data (on the Android floor the set and push constants) after the vendor call |
