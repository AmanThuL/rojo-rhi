# 02. Device (part 2)

**Status**: Accepted
**API version**: 1.6.0

This part specifies `Capabilities`, `Backend`, the frame calls and deferred destruction; the
device's creation and teardown, `Device::capabilities` and the frame model are in
[part 1](02-device.md). Notation and cost classes follow [conventions](00-conventions.md).

## Entries

### `Capabilities`
```cpp
struct Capabilities {
    std::string_view adapterName;                // the GPU's name as the native API reports it
    std::string_view floorName;                  // the floor met, e.g. "Apple9" or "FL 12_2, SM 6.8"
    uint32_t maxViews = 0;                       // shader-visible texture views a shader can index
    uint32_t maxSamplers = 0;                    // shader-visible samplers a shader can index
    bool uploadInDeviceMemory = false;           // Memory::Upload is device-local and CPU-writable
    bool placementSparse = false;                // BufferUsage::Sparse and TextureUsage::Sparse work
    bool meshTasks = false;                      // mesh pipelines and CommandList::drawMeshTasks work
    bool meshTasksIndirect = false;              // CommandList::drawMeshTasksIndirect works
    bool wireframe = false;                      // FillMode::Wireframe works
    bool vertexStageWrites = false;              // a vertex entry may write memory and Storage views
    bool indirectDrawCount = false;              // an indirect draw may take a GPU draw count
    bool float16 = false;                        // an entry may compute in half; since 1.4.1
    bool waveOps = false;                        // a compute entry may use wave ops; since 1.4.2
    bool conservativeRaster = false;             // RasterState conservative rasterization works
    bool scopeTimings = false;                   // the device can time scopes
    bool capture = false;                        // Device::beginCapture can start a capture
    Format sdrSwapchainFormat = Format::BGRA8Unorm;  // the format for ColorSpace::SRGB; since 1.4.0
    bool colorAttachmentRead = false;            // a fragment reads its pass's color; since 1.4.3
    std::span<const UpscalerSupport> upscalers;  // each creatable kind and its input scale range
    Limits limits;                               // numeric limits; see formats and limits
    Backend backend = Backend::Null;             // this build's backend, see part 2; since 1.4.2
    std::string_view backendName;                // the backend's name, for people; since 1.4.2
    bool memorylessAttachments = false;          // asks for memory the device may leave unbacked; since 1.4.4
    bool linearSrgbResolve = false;              // an sRGB resolve averages linear values; since 1.6.0
};
```
A device's capabilities are fixed for its lifetime. The device owns every string and span, valid
until `destroyDevice`. Each `bool` gates the entries it names, and using a gated feature where it is
`false` is a valid-usage violation of the owning chapter; the rule of `waveOps` judges each class
alone. `uploadInDeviceMemory`, `scopeTimings`, `capture`, `memorylessAttachments` and
`linearSrgbResolve` are informational: they gate nothing.

- `adapterName` and `floorName` are for logs and bug reports; a caller branches on typed fields.
  `floorName` names Metal 4's GPU family, and D3D12's feature level and highest shader model.
- `maxViews` and `maxSamplers` bound the [view and sampler heaps](04-textures-and-heaps.md).
- `uploadInDeviceMemory` reports whether `Memory::Upload` ([memory](03-memory-and-buffers.md))
  is GPU-local memory the CPU writes directly. It is always true on unified memory; where it is
  false, `Upload` is system memory the GPU reads across the bus.
- `placementSparse` reports whether reserved resources can be created and their tiles mapped
  ([sparse resources](13-sparse.md)); tile shapes come from `Device::tileShape`.
- `meshTasks` gates mesh and task entries ([pipelines](06-pipelines.md)) and
  [`CommandList::drawMeshTasks`](07-command-recording-part2.md#commandlistdrawmeshtasks). If it is
  `false`, so is `meshTasksIndirect`; both mesh task limits are 0. Only Vulkan on Android's floor
  may lack it.
- `meshTasksIndirect` reports whether `CommandList::drawMeshTasksIndirect`
  ([GPU-driven rendering](08-gpu-driven.md)) is available.
- `wireframe` reports whether a pipeline may set `FillMode::Wireframe`
  ([pipelines](06-pipelines.md#rasterstate)). Only Vulkan on the Android floor may lack it.
- `vertexStageWrites` and `indirectDrawCount` report whether a vertex entry may write memory
  ([pipelines](06-pipelines-part3.md#graphicspipelinedesc)) and an indirect draw may take a GPU
  draw count ([GPU-driven](08-gpu-driven.md)). Only Vulkan on the Android floor may lack either.
- `float16` reports whether a shader may compute in
  [`half`](05-shader-abi-part5.md#16-bit-floating-point). Vulkan and D3D12 may lack it.
- `waveOps`, since 1.4.2, reports whether a compute entry may use every
  [wave operation](05-shader-abi-part5.md#wave-operations) of this reference. Only Vulkan may lack
  it; there a program keeps to the three basic ones, which need no bit.
- `conservativeRaster` reports whether a pipeline may enable conservative rasterization
  ([pipelines](06-pipelines.md)). With it, a triangle covers every pixel any part of which it
  touches, and may also cover one up to half a pixel outside it; a device may overestimate less.
- `scopeTimings` reports whether the device can time scopes. `DeviceDesc::scopeTimings` asks for
  timings before this can be read, so it gates no entry: a device that reports `false` is created,
  writes no timestamp, and `Device::scopeTimings` ([diagnostics](14-diagnostics.md#devicescopetimings))
  returns nothing. Only Vulkan on the Android floor may lack it.
- `capture` reports whether `Device::beginCapture` ([diagnostics](14-diagnostics-part2.md)) can start a
  capture in this process; the call may still return an error, and on a device that reports
  `false` it returns `Unsupported`.
- `sdrSwapchainFormat`, since 1.4.0, is the format to state for `ColorSpace::SRGB`
  ([presentation](11-presentation.md#swapchaindesc)) on this device's platform: `RGBA8Unorm` on
  Vulkan on Android and `BGRA8Unorm` on every other backend and platform, Null on Android included.
  It is informational and gates nothing: whether a surface takes a format is
  `Device::createSwapchain`'s answer. A portable program states it and never branches on the
  platform.
- `colorAttachmentRead`, since 1.4.3, reports whether a fragment may read a color attachment of
  the pass that writes it
  ([command recording](07-command-recording-part4.md#reading-a-color-attachment-in-its-pass)). It
  gates `TextureUsage::AttachmentRead` and, through it, `Layout::AttachmentRead`,
  `ColorAttachment::readInPass` and `CommandList::colorReadBarrier`, and it gates a pipeline whose
  fragment entry calls `rojoRHI::readColorAttachment`. It is part of no floor. Metal 4 reports it
  on every device, D3D12 on none and the test-only Null backend always. Vulkan reports it where
  the device has local read and its views have room for the feature above the floor's count,
  996,926 on a desktop and 65,536 on Android; on such a device `Limits::maxViews` may be lower
  than a release before 1.4.3 reported there, and is never below the floor.
- `memorylessAttachments`, since 1.4.4, reports whether the backend asks for memory that the device
  may leave unbacked for `TextureUsage::Transient` ([textures and
  heaps](04-textures-and-heaps-part3.md#transient-textures)). It is informational, defaults to
  `false` and gates nothing. It is `true` on Vulkan where the device has a lazily allocated memory
  type the backend may choose (a type with excluded properties, protected or AMD debug flags, does
  not count), `true` on Metal 4 from 1.5.2 (`MTL::StorageModeMemoryless`; iOS is *unverified*), and
  `false` on D3D12 and Null. It does not promise zero backing memory: a driver may still allocate
  backing memory when it needs to. A renderer that aliases attachments in a heap uses more memory
  with `Transient` where this bit is `false`, because a `Transient` texture cannot be placed
  (`VU-rojo-heap-0008`); read it first and keep the heap there.
- `linearSrgbResolve`, since 1.6.0, reports whether a multisample resolve of an sRGB format averages
  linear values ([command recording](07-command-recording.md#colorattachment)). It is
  informational, defaults to `false` and gates nothing; `false` promises no space, and such a device
  may average the stored codes. D3D12 and Metal 4 report it. Vulkan reports it where
  `VK_KHR_maintenance10`, optional, shows that the device applies the conversion or lets a pass ask
  for it. Null reports `false`, since it resolves nothing. The linear mean has been read on an NVIDIA
  GeForce RTX 3080 Ti on driver 621.14, through D3D12 and Vulkan, and on an Apple M4 Pro under
  macOS 27.3.1, through Metal 4 at 2 and 4 samples; other vendors on D3D12 and Vulkan, other Apple
  GPUs, iOS and every Android device are *unverified*. The Android emulator follows its host GPU.
- `upscalers` lists one `UpscalerSupport` ([upscaling](12-upscaling.md#upscalersupport)) per kind
  other than `Auto` that creation would accept, in the order `Auto` prefers; it may be empty.
- `limits` holds the [`Limits`](15-formats-and-limits-part2.md#limits). Per-format support is
  queried through `Device::formatCapabilities` ([formats](15-formats-and-limits.md)).

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `adapterName` | `MTL::Device::name` | `IDXGIAdapter1::GetDesc1` | `VkPhysicalDeviceProperties::deviceName` |
| `maxViews`, `maxSamplers` | views from the Metal feature set tables by GPU family; samplers from `MTL::Device::maxArgumentBufferSamplerCount`. Research figures of 1,000,000 textures and 996 (Apple7, Apple8) or 500,000 (Apple9 and later) samplers are unverified | resource binding tier 3: 1,000,000 views and 2,048 samplers; `D3D12_FEATURE_D3D12_OPTIONS19` where reported (an RTX 3080 Ti on driver 621.14 reports 1,000,000 views and 4,080 samplers; other shipping values unverified) | `VkPhysicalDeviceDescriptorHeapPropertiesEXT`: each heap's size, itself at most `maxBufferSize`, less its reserved range at its aligned offset, over its descriptor's size rounded up to its alignment, at most 1,048,576 views and 4,096 samplers; on the Android floor, the set's array lengths: what the [update-after-bind limits](15-formats-and-limits-part2.md#the-android-floor) allow, at most 1,048,576 views and 4,096 samplers |
| `uploadInDeviceMemory` | always true: unified memory | `D3D12_FEATURE_D3D12_OPTIONS16::GPUUploadHeapSupported` | a `DEVICE_LOCAL \| HOST_VISIBLE \| HOST_COHERENT` type on the largest device-local heap, from `vkGetPhysicalDeviceMemoryProperties`; an `Upload` buffer that needs new memory while that heap is over its budget is in system memory |
| `placementSparse` | `MTL::Device::supportsPlacementSparse`; its systems: [sparse](13-sparse.md) | `D3D12_FEATURE_D3D12_OPTIONS::TiledResourcesTier`: tier 2 or higher; 3D textures at tier 3 | `VkPhysicalDeviceFeatures::sparseBinding` and the sparse residency features |
| `meshTasks` | always true: Apple7 has mesh shading | always true: feature level 12_2 has mesh shaders | `VkPhysicalDeviceMeshShaderFeaturesEXT::meshShader` and `taskShader`; always false on the Android floor |
| `meshTasksIndirect` | `MTL::Device::supportsFamily` with `MTL::GPUFamilyApple9`, the family the feature tables list for indirect mesh draws (*unverified*) | always true at the floor: `ExecuteIndirect` with `D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH` | as `meshTasks` |
| `wireframe` | always true: `MTL::TriangleFillModeLines` | always true: `D3D12_FILL_MODE_WIREFRAME` | `VkPhysicalDeviceFeatures::fillModeNonSolid` |
| `vertexStageWrites` | always true: every GPU of the floor writes from a vertex function | always true: feature level 12_2 has UAVs in every stage | `VkPhysicalDeviceFeatures::vertexPipelineStoresAndAtomics` |
| `indirectDrawCount` | always true: the backend reads the count ahead of or inside the pass | always true: `ExecuteIndirect` takes a count buffer | `VkPhysicalDeviceVulkan12Features::drawIndirectCount` with a `VkPhysicalDeviceLimits::maxDrawIndirectCount` of `UINT32_MAX` |
| `float16` | always true: `half` is native | `D3D12_FEATURE_D3D12_OPTIONS4::Native16BitShaderOpsSupported`, which governs native 16-bit floats and integers alike | `VkPhysicalDeviceVulkan12Features::shaderFloat16` |
| `waveOps` | always true | always true: feature level 12_2 requires `WaveOps` | `VkPhysicalDeviceVulkan11Properties`: `subgroupSupportedStages` with compute, and `subgroupSupportedOperations` with basic, ballot and arithmetic |
| `conservativeRaster` | always false: Metal 4 has no conservative rasterization | `D3D12_FEATURE_D3D12_OPTIONS::ConservativeRasterizationTier` of tier 1 or higher: tier 1 overestimates by up to half a pixel, tiers 2 and 3 by up to 1/256; tier 3 on an RTX 3080 Ti on driver 621.14 | `VK_EXT_conservative_rasterization` with `VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT` |
| `scopeTimings` | always true: timestamp counter heaps | always true: the direct and compute queues write timestamps; a copy queue may not | the graphics queue family's `timestampValidBits` and `timestampPeriod` above 0, `hostQueryReset`, and `VK_KHR_calibrated_timestamps` or `VK_EXT_calibrated_timestamps` |
| `capture` | `MTL::CaptureManager::supportsDestination` with `MTL::CaptureDestinationGPUTraceDocument` | `DeviceDesc::enableCapture` and the PIX GPU capturer loaded | reserved: RenderDoc's in-application API loaded |
| `sdrSwapchainFormat` | `BGRA8Unorm` | `BGRA8Unorm` | `BGRA8Unorm` on Windows; `RGBA8Unorm` on Android |
| `colorAttachmentRead` | always true, with no query: the Metal feature set tables list programmable blending from Apple2, below the floor's Apple7 (verified by the `[colorread]` conformance cases on Apple M4 Pro) | always false: a render target is in a write state, which D3D12 lets no read state join (*unverified*: not run on D3D12) | `VkPhysicalDeviceVulkan14Features::dynamicRenderingLocalRead`, core in Vulkan 1.4, or `VK_KHR_dynamic_rendering_local_read` on a Vulkan 1.3 device of the Android floor, and room for the feature above the floor's view count ([limits](15-formats-and-limits-part2.md#limits)); false otherwise (verified in Debug with validation layer, with the desktop bindings and with the Android floor's, on NVIDIA GeForce RTX 3080 Ti, driver 621.14; Android and other GPUs *unverified*) |
| `memorylessAttachments` | always true (`MTL::StorageModeMemoryless`); iOS is *unverified* | always false: the backend allocates ordinary `Memory::Gpu` storage | true where `vkGetPhysicalDeviceMemoryProperties` reports a memory type with `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` and no excluded property (`PROTECTED_BIT`, `DEVICE_COHERENT_BIT_AMD` or `DEVICE_UNCACHED_BIT_AMD`), false otherwise; the lazily allocated path has run on no device (*unverified*) |
| `linearSrgbResolve` | always true: Metal documents no rule; the linear mean was read on an Apple M4 Pro, macOS 27.3.1, at 2 and 4 samples (it has no 8-sample support for these formats); other Apple GPUs and iOS are *unverified* | always true: the [Direct3D 11.3 Functional Specification](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm), section 5.6.6, says a multisample resolve is performed in linear space, and D3D12's own pages do not repeat the rule; the linear mean was read on an RTX 3080 Ti, driver 621.14 | `VK_KHR_maintenance10` with its feature, and `VkPhysicalDeviceMaintenance10PropertiesKHR::resolveSrgbFormatAppliesTransferFunction`, or else `resolveSrgbFormatSupportsTransferFunctionControl`, with which each sRGB resolve asks for the conversion (`VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR`) |
| `upscalers` | `MTLFX::TemporalScalerDescriptor::supportsMetal4FX`; the range from `supportedInputContentMinScale` and `supportedInputContentMaxScale`; an iOS simulator build lists none and refuses `createUpscaler` ([12](12-upscaling.md)) | FSR when the FidelityFX runtime it loads is present beside the executable, with FidelityFX's documented range (unverified); DLSS and XeSS when built in and their runtime accepts the adapter | as D3D12: FSR, DLSS and XeSS have Vulkan variants |
| Cost | native: queried once at creation | native: queried once at creation | native: queried once at creation |

### `Backend`
```cpp
enum class Backend : uint8_t { Null, Metal4, D3D12, Vulkan };  // since 1.4.2
```
The backends a build can be configured with: `Null`, the test-only backend, `Metal4`, `D3D12` and
`Vulkan`. A build holds exactly one. [`Capabilities`](#capabilities) reports it as
`backend`, and its name as `backendName`: exactly `"Null"`, `"Metal 4"`, `"D3D12"` or `"Vulkan"`,
the same on every platform. Vulkan is one backend whatever floor the device met; `floorName`
carries its Vulkan version.

Both fields are for display, logs and bug reports and are not a feature test: a caller branches on
the capability bits and limits. A later backend appends an enumerator, so a `switch` over a
`Backend` carries a `default`.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Value | `Backend::Metal4` | `Backend::D3D12` | `Backend::Vulkan` |
| Name | `"Metal 4"` | `"D3D12"` | `"Vulkan"` |
| Cost | native | native | native |

### `Device::beginFrame`
```cpp
void Device::beginFrame() noexcept;
```
Opens the next frame. The call waits until the frame slot last opened `framesInFlight` frames
earlier has retired on the graphics queue, then recycles that slot: its command allocators are
reset and its command lists return to the pool, its frame arena is rewound, and its deferred
destructions are released. What the retired frame publishes for measurement, through
`Device::counters` and `Device::scopeTimings`, is specified in [diagnostics](14-diagnostics.md).
The first `framesInFlight` calls do not wait. Thread class frame: a call that uses the open frame
racing `beginFrame` is undefined behaviour, which no tier detects.

#### Valid usage
- `VU-rojo-device-0003` No frame is open: every earlier `beginFrame` has been matched by an
  `endFrame`.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Wait | `MTL::SharedEvent::waitUntilSignaledValue` on the frame event | `ID3D12Fence::GetCompletedValue`, else `ID3D12Fence::SetEventOnCompletion` and `WaitForSingleObject` | `vkWaitSemaphores` on a timeline semaphore |
| Recycle | `MTL4::CommandAllocator::reset` | `ID3D12CommandAllocator::Reset` | `vkResetCommandPool` |
| Cost | native: one event wait and one allocator reset per slot | native: same | native: same |

### `Device::endFrame`
```cpp
void Device::endFrame() noexcept;
```
Closes the open frame by signalling the slot's internal fence on the graphics queue after every
submission made to that queue during the frame. When the fence completes, every graphics-queue
command list of the frame has finished and the slot may be recycled. Presentation is separate:
see `Queue::present` in [presentation](11-presentation.md). Thread class: frame.

#### Valid usage
- `VU-rojo-device-0004` A frame is open.
- `VU-rojo-device-0005` Every command list acquired during the open frame has been submitted.
- `VU-rojo-device-0006` Every submission of the open frame to a compute or copy queue is ordered
  before the frame's graphics-queue signal by a caller fence: the graphics-queue submissions of the
  same frame, together, wait, directly or through other fences, on fence values signalled by or
  after each of them. Checked by the validation tracker. *Fix:* Before `endFrame`, make the frame's
  graphics-queue submissions wait on a fence that this compute or copy submission signals.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::CommandQueue::signalEvent` with the frame event | `ID3D12CommandQueue::Signal` | `vkQueueSubmit2` with a `VkSemaphoreSubmitInfo` signal on a timeline semaphore |
| Cost | native: one queue signal | native: one queue signal | native: one queue signal |

### `Device::destroy`
```cpp
void Device::destroy(Buffer) noexcept;
void Device::destroy(Texture) noexcept;
void Device::destroy(Pipeline) noexcept;
void Device::destroy(ShaderLibrary) noexcept;
void Device::destroy(Heap) noexcept;
void Device::destroy(Fence) noexcept;
void Device::destroy(Upscaler) noexcept;
void Device::destroy(ViewIndex) noexcept;
void Device::destroy(SamplerIndex) noexcept;
void Device::destroy(Swapchain) noexcept;
```
Destroys an object or releases a heap slot, deferred. What becomes invalid at once depends on the
kind: a resource handle's slot generation advances, so any later use of the handle is a detectable
misuse; a `ViewIndex` or `SamplerIndex` is released into the deferred path and is not handed out
again until that path completes, so no unretired work can read a reused slot; a `Swapchain` is a
pointer wrapper, and using it after the call is undefined behaviour; an image it holds acquired is
released with it. The native object or descriptor slot is released when the frame slot that was open
at the call, or the next one opened if none is, retires; the caller never waits and never tracks GPU
progress for destruction. Destroying a `Buffer` invalidates every `Addr` derived from it
([memory](03-memory-and-buffers.md)). Destroying a sparse `Texture` or `Buffer` unmaps all its tiles
at the call ([sparse resources](13-sparse.md)). Caller-reserved index ranges are released through
`Device::release` instead ([textures and heaps](04-textures-and-heaps.md)). Free-threaded.

#### Valid usage
- `VU-rojo-device-0007` The object is not referenced by a command list that has been recorded but
  not yet submitted. Checked by the validation tracker. *Fix:* Submit the command list that
  references the object before destroying it.
- `VU-rojo-device-0008` A `Heap` is destroyed only after every resource placed in it has been
  destroyed.
- `VU-rojo-device-0009` A `Heap` is destroyed only while no tile mapped from it remains mapped.
- `VU-rojo-device-0010` A `ViewIndex` or `SamplerIndex` passed to `destroy` was returned by
  `Device::createView` or `Device::createSampler`, not written into a range from
  `Device::reserveViews` or `Device::reserveSamplers`.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Release | `MTL::ResidencySet::removeAllocation`, then `release` on the object; the set is committed later, at the next submission or staged upload | `Release` on the `ID3D12Resource`, `ID3D12PipelineState`, `ID3D12Heap`, `ID3D12Fence` or `IDXGISwapChain3`; slot returned to the descriptor-heap free list | `vkDestroyBuffer`, `vkDestroyImage`, `vkDestroyPipeline`, `vkFreeMemory`, `vkDestroySemaphore`, `vkDestroySwapchainKHR`; a view's or a sampler's slot returns to its heap's free list, and neither has a native object. On the Android floor each has one, destroyed at that retirement (`vkDestroyImageView`, `vkDestroySampler`), and a buffer returns its range to its memory block, whose one `VkBuffer` is destroyed with the block |
| Cost | cheap: one deferred-release queue entry, released at slot retirement | cheap: same | cheap: same |
