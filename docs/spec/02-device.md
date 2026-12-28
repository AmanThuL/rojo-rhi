# 02. Device

**Status**: Accepted
**API version**: 1.5.0

The `Device` owns every resource, queue and frame slot RojoRHI creates. This chapter specifies its
creation and teardown, the capabilities it reports, the frame calls that pace the CPU against the
GPU, and deferred destruction; `Device::beginFrame`, `Device::endFrame` and `Device::destroy` are
in [part 2](02-device-part2.md).
Queues and fences are specified in [queues and frames](10-queues-and-frames.md), counters, scope
timings and captures in [diagnostics](14-diagnostics.md), and format support and limits in [formats
and limits](15-formats-and-limits.md) and its [part 2](15-formats-and-limits-part2.md).

## Frames and deferred work

A device keeps `DeviceDesc::framesInFlight` frame slots. Each slot owns the command allocators of
the command lists acquired during its frame, a frame arena for `CommandList::uploadFrameData`, and
the list of objects destroyed while it was open. `Device::beginFrame` waits until the slot last used
`framesInFlight` frames earlier has retired, then recycles all three; `Device::endFrame` signals the
slot's internal fence on the graphics queue. Within the frame loop the only implicit waits are frame
pacing in `Device::beginFrame` and `Swapchain::acquire`, which may block until a swapchain image, a
drawable on Metal 4, is free ([presentation](11-presentation.md)). Both concern only the graphics
queue: work on compute and copy queues is ordered by caller fences. Outside the frame loop, teardown
(`destroyDevice`) and presentation setup (`Device::createSwapchain`, `Swapchain::resize`, see
[presentation](11-presentation.md)) may also wait. The frame pacing model as a whole is described in
[queues and frames](10-queues-and-frames.md).

## Entries

### `DeviceDesc`
```cpp
struct DeviceDesc {
    bool validation = false;                    // run the validation tracker
    bool enableCapture = false;                 // prepare programmatic GPU capture before creation
    bool scopeTimings = false;                  // write GPU timestamps at scope boundaries
    uint32_t framesInFlight = 3;                // frame slots: 2 or 3
    std::span<const std::byte> pipelineCache;   // blob from Device::pipelineCacheData; empty for none
    std::string_view label;                     // "rojorhi.device.unnamed" when empty
    bool debugMarkers = false;                  // debug groups and labels for scopes, passes and upscales
    bool pipelineCacheData = true;              // record pipelines for Device::pipelineCacheData; since 1.1.0
    std::string_view applicationId;             // GUID naming the application to vendor SDKs; since 1.1.0
};
```
- `validation` runs the validation tracker for the device's lifetime: every observable access and
  every barrier, cross-queue handoff and lifetime are checked, at a tracking cost, and a violated
  tracker-checked rule is reported and terminates the process. The tracker is compiled only into
  non-Release (Debug) builds, where it is selected per device at run time; a Release build contains
  no tracker, and `createDevice` with `validation` set returns `ErrorCategory::Unsupported` there.
  Timed measurements run with it off. The tracker's behaviour is specified in
  [diagnostics](14-diagnostics.md).
- `enableCapture` prepares the process for `Device::beginCapture` ([diagnostics](14-diagnostics-part2.md))
  where the native capture tool must be loaded before the device exists. Without it, a capture
  request on such a backend fails as specified there.
- `scopeTimings` makes the device write GPU timestamps at the boundaries of every scope, render pass
  and upscale, read through `Device::scopeTimings` ([diagnostics](14-diagnostics.md)). Without it
  scopes, passes and upscales write no timestamp, the device makes no timestamp storage and reads
  none at the frame wait, and `Device::scopeTimings` is empty. A device whose
  `Capabilities::scopeTimings` is `false` is created all the same and behaves as without it.
- `debugMarkers` makes the device emit a debug marker for every scope, render pass and upscale: a
  debug group, or event, named by its label, and on Metal 4 the label of each encoder it encloses.
  `enableCapture` implies it. Without either, the device emits no marker; scopes still nest, are
  checked and, with `scopeTimings`, are timed and reported with their labels.
- `framesInFlight` is the number of frame slots, which bounds how many frames the CPU records ahead
  of the GPU. Three, the default, keeps the GPU fed when CPU frame times vary; two lowers latency.
- `pipelineCache` is a blob the caller saved from `Device::pipelineCacheData` on an earlier device
  ([pipelines](06-pipelines.md)) and passes back so pipeline creation can hit instead of compile.
  It is read during `createDevice`. A blob from another driver, device or RojoRHI version is
  ignored, not an error.
- `pipelineCacheData`, since 1.1.0 and set by default, makes the device record its pipelines for
  [`Device::pipelineCacheData`](06-pipelines-part2.md#devicepipelinecachedata), which defines it.
- `label` names the device in captures and messages.
- `applicationId`, since 1.1.0 and empty by default, names the application to the vendor SDKs an
  upscaler calls, as a GUID in either case. Empty, the device names RojoRHI instead, which every
  application that leaves it empty shares; [upscaling](12-upscaling-part2.md#deviceapplicationid-and-vendor-sdks)
  states what each SDK does with it.

#### Valid usage
- `VU-rojo-device-0001` `framesInFlight` is 2 or 3.
- `VU-rojo-device-0011` `applicationId` is empty, or 36 characters: hexadecimal digits in groups
  of 8, 4, 4, 4 and 12, joined by hyphens.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `validation` | backend-neutral tracker; independent of `MTL_DEBUG_LAYER` | backend-neutral tracker; independent of `ID3D12Debug::EnableDebugLayer` | backend-neutral tracker; independent of the validation layers |
| `enableCapture` | implies `debugMarkers`; capture availability is fixed at launch by `MTL_CAPTURE_ENABLED` and read through `MTL::CaptureManager::supportsDestination` | `LoadLibraryExW` of the newest `%ProgramFiles%\Microsoft PIX\<version>\WinPixGpuCapturer.dll` (the search `PIXLoadLatestWinPixGpuCapturerLibrary` makes) before the device factory; a machine without PIX creates the device and `Device::beginCapture` returns `Unsupported` | RenderDoc in-application API loaded before `vkCreateInstance` (reserved) |
| `scopeTimings` | the frame slots' `MTL4::CounterHeap`s, the timestamp writes and their resolve at the frame wait; without it none of them | each list's timestamp query heaps and readback buffers, the queries and their resolve at `end`; without it none of them | `VK_QUERY_TYPE_TIMESTAMP` query pools, the queries and their read at the frame wait |
| `debugMarkers` | `MTL4::CommandBuffer::pushDebugGroup` and `popDebugGroup`, or the render encoder's, for each scope, pass and upscale, and `setLabel` on each encoder a list opens; without it none of them | `BeginEvent` and `EndEvent` for each scope, pass and upscale; without it none | `vkCmdBeginDebugUtilsLabelEXT` and `vkCmdEndDebugUtilsLabelEXT` for each scope, pass and upscale, where the instance offers `VK_EXT_debug_utils`; where it does not, none, and creation still succeeds; without it none |
| `pipelineCache` | a RojoRHI header around a Metal 4 archive: `MTL::Device::newArchive` from an `NS::URL`, asked for each pipeline through `MTL4::Archive`, and given to the compiler through `MTL4::CompilerTaskOptions::setLookupArchives`; saved with `MTL4::PipelineDataSetSerializer::serializeAsArchiveAndFlushToURL`. Both are URL-based, so each archive of a caller blob takes a temporary file, kept while the device lives | a RojoRHI header around an `ID3D12PipelineLibrary1`: `ID3D12Device1::CreatePipelineLibrary` on a copy of the library bytes, kept while the device lives | `VkPipelineCacheCreateInfo::pInitialData`, or `VK_KHR_pipeline_binary` data |
| `pipelineCacheData` | the `MTL4::PipelineDataSetSerializer` (`CaptureBinaries`) set on the descriptor of the compiler that creates the consumer's pipelines; without it that compiler has no serializer. Metal is observed to keep a pipeline compiled with the serializer out of its shader cache, so a recording device first creates each pipeline that `pipelineCache` does not serve on a compiler without one ([`createPipeline`](06-pipelines-part2.md#devicecreatepipeline)), and Metal's shader cache serves a later start. Each call of `Device::pipelineCacheData` on a recording device is observed to leave a `gpuarchiver` directory of about 0.5 to 0.6 MB in the user's cache directory, which Metal removes neither when the compiler is released nor when the process exits (Apple M4 Pro, macOS 27.3.1, and the size on an M3 Max, macOS 27.3; Apple documents none of this). A program that never saves the data sets the field to `false`, and each pipeline is then taken from the `pipelineCache` archive that serves it, or created once | `ID3D12PipelineLibrary1::StorePipeline` for each pipeline a creation compiles; without it none is stored, and a library made from `pipelineCache` still serves `LoadPipeline` | set, every creation passes the device's `VkPipelineCache`, which keeps what it compiles; cleared with a `pipelineCache` blob, a creation passes that cache with `VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT` (on the Android floor `VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT`) and, on `VK_PIPELINE_COMPILE_REQUIRED`, creates again with no cache, so a pipeline RojoRHI compiles is never written to it, at the cost of one refused call. A driver may still serve the first call from a shader cache of its own and insert the pipeline into the device's cache, which then grows, and a later creation of that pipeline is a hit (NVIDIA's driver 621.14 does, from its disk cache); cleared with no blob, the device has no cache. A device has no cache either when `vkCreatePipelineCache` fails or, with the field cleared, when the blob is unusable, and it then compiles every pipeline. `VK_KHR_pipeline_binary` is reserved |
| `applicationId` | unused: MetalFX takes no application identity | the NGX project identifier, `InProjectId` of `NVSDK_NGX_D3D12_Init_with_ProjectID` with `NVSDK_NGX_ENGINE_TYPE_CUSTOM`, RojoRHI's own GUID when empty; FSR and XeSS take none | unverified: `InProjectId` of `NVSDK_NGX_VULKAN_Init_with_ProjectID` |
| Cost | costly: tracking when `validation` is set; native otherwise, `scopeTimings` adding its writes and resolves and `debugMarkers` its markers | costly: same | costly: same |

### `createDevice`
```cpp
Result<Device> createDevice(const DeviceDesc& desc = {}) noexcept;
```
Opens the system's GPU, checks the hardware floor, and creates the queues, the device-wide
residency or descriptor state, the frame slots and the message routing. It returns
`ErrorCategory::Unsupported` when `DeviceDesc::validation` is set in a Release build, which
contains no validation tracker, or when the floor is not met, its message naming the first miss:

- Metal 4: macOS 26 or later and a GPU of the Apple7 family (M1) or newer, with read-write texture
  tier 2, BC texture compression, and at least the floor of each limit the device reports
  ([formats and limits, part 2](15-formats-and-limits-part2.md#limits)).
- D3D12: Windows 11, Agility SDK 1.619 or later, feature level 12_2, Shader Model 6.6 with resource
  binding tier 3, `TypedUAVLoadAdditionalFormats`, enhanced barriers, and
  `DynamicDepthBiasSupported` for dynamic depth bias ([pipelines](06-pipelines-part2.md)). NVIDIA's
  driver reports and honours the last (RTX 3080 Ti, driver 621.14); other vendors are unverified.

A device is not tied to a thread. Free-threaded; several devices may coexist.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Open | `MTL::CreateSystemDefaultDevice` | `ID3D12SDKConfiguration1::CreateDeviceFactory` with the SDK beside the executable, `IDXGIFactory6::EnumAdapterByGpuPreference` (or `EnumWarpAdapter` on a WARP build), `ID3D12DeviceFactory::CreateDevice` at `D3D_FEATURE_LEVEL_12_2` | `vkCreateInstance`, `vkEnumeratePhysicalDevices`, `vkCreateDevice` |
| Floor check | `MTL::Device::supportsFamily` with `MTL::GPUFamilyMetal4` and `MTL::GPUFamilyApple7`; `MTL::Device::readWriteTextureSupport` at `MTL::ReadWriteTextureTier2`; `MTL::Device::maxArgumentBufferSamplerCount` at least 996, `MTL::Device::maxBufferLength` at least 2^32 (a `maxAddrOffset` of 2^32 − 1, above the floor's 2^29 − 1), `MTL::Device::maxThreadsPerThreadgroup` at least 1,024 x 1,024 x 64 and `MTL::Device::maxThreadgroupMemoryLength` at least 32,768, the floors of [formats and limits, part 2](15-formats-and-limits-part2.md#limits); `MTL::Device::supportsBCTextureCompression`, which the BC1 rows of [formats and limits](15-formats-and-limits.md) need | `ID3D12Device::CheckFeatureSupport` for `D3D12_FEATURE_SHADER_MODEL`, `D3D12_FEATURE_D3D12_OPTIONS` (binding tier, `TypedUAVLoadAdditionalFormats`, `ResourceHeapTier` 2, which `HeapDesc`'s `ALLOW_ALL_BUFFERS_AND_TEXTURES` needs (part 2 of memory and buffers), not a new floor); a view heap of at least 1,000,000 descriptors, resource binding tier 3's, which leaves a `maxViews` of at least 996,926 after the reserved leading slots (2 + `framesInFlight` × 1,024), so a device whose `D3D12_FEATURE_D3D12_OPTIONS19` maximum is smaller is refused, and one without `OPTIONS19` is tried at that size (verified on WARP only), `D3D12_FEATURE_D3D12_OPTIONS12` (`EnhancedBarriersSupported`) and `D3D12_FEATURE_D3D12_OPTIONS16` (`DynamicDepthBiasSupported`) | Desktop floor: `VkPhysicalDeviceProperties::apiVersion` at Vulkan 1.4; `vkEnumerateDeviceExtensionProperties` for `VK_EXT_descriptor_heap`, `VK_KHR_shader_untyped_pointers`, `VK_KHR_device_address_commands`, `VK_EXT_mesh_shader` and calibrated timestamps (`VK_KHR_calibrated_timestamps`, or `VK_EXT_calibrated_timestamps` on a device without it), which are enabled, and `VK_KHR_acceleration_structure` and `VK_KHR_ray_query`, which are checked and not enabled; `vkGetPhysicalDeviceFeatures2` for `descriptorHeap`, `shaderUntypedPointers`, `deviceAddressCommands`, `meshShader`, `taskShader` and `bufferDeviceAddress`, `accelerationStructure` and `rayQuery` (not enabled), and the features the Vulkan cells of this reference rely on, all enabled: `multiDrawIndirect`, `drawIndirectFirstInstance`, `fullDrawIndexUint32`, `samplerAnisotropy`, `textureCompressionBC`, `shaderStorageImageExtendedFormats`, `shaderStorageImageReadWithoutFormat`, `shaderStorageImageWriteWithoutFormat`, `imageCubeArray`, `independentBlend`, `fragmentStoresAndAtomics`, `vertexPipelineStoresAndAtomics`, `shaderInt64`, `shaderInt16`, `depthClamp`, `depthBiasClamp`, `fillModeNonSolid`, `shaderImageGatherExtended`, `shaderDrawParameters`, `storageBuffer16BitAccess`, `drawIndirectCount`, `timelineSemaphore`, `scalarBlockLayout`, `vulkanMemoryModel`, `vulkanMemoryModelDeviceScope`, `shaderInt8`, `storageBuffer8BitAccess`, `hostQueryReset`, `shaderSampledImageArrayNonUniformIndexing`, `runtimeDescriptorArray`, `separateDepthStencilLayouts`, `uniformBufferStandardLayout`, `subgroupBroadcastDynamicId`, `dynamicRendering`, `synchronization2`, `maintenance4`, `shaderDemoteToHelperInvocation`, `subgroupSizeControl`, `computeFullSubgroups`, `pipelineCreationCacheControl`, `maintenance5`, `maintenance6` and `indexTypeUint8`; `shaderFloat16`, `unifiedImageLayouts`, with `VK_KHR_unified_image_layouts`, `VK_EXT_memory_budget` and `VK_EXT_depth_range_unrestricted` are enabled where present and never required; `vkGetPhysicalDeviceProperties2` for the limits behind every floor of [formats and limits, part 2](15-formats-and-limits-part2.md#limits), each as its row maps it, `minUniformBufferOffsetAlignment` at most 256, `maxSamplerLodBias` at least 15 and `maxDrawIndirectCount` at `UINT32_MAX`, so every GPU count is valid (`VUID-VkDrawIndirectCount2InfoKHR-countAddressRange-13116`); `vkGetPhysicalDeviceFormatProperties2` with `VkFormatProperties3`, optimal tiling, for every "yes" cell of the guaranteed table of [formats and limits, part 3](15-formats-and-limits-part3.md), a storage cell counting only with `STORAGE_READ_WITHOUT_FORMAT` or `STORAGE_WRITE_WITHOUT_FORMAT`; and a queue family with graphics and compute. Of the physical devices that meet it, the first discrete GPU in the loader's order is opened, else the first of any type. Android floor: Vulkan 1.3 and no device extension (calibrated timestamps, `VK_KHR_unified_image_layouts`, `VK_EXT_memory_budget` and `VK_EXT_depth_range_unrestricted` are enabled where present); the features `bufferDeviceAddress`, `fullDrawIndexUint32`, `drawIndirectFirstInstance`, `samplerAnisotropy`, `shaderStorageImageExtendedFormats`, `shaderStorageImageReadWithoutFormat`, `shaderStorageImageWriteWithoutFormat`, `imageCubeArray`, `independentBlend`, `fragmentStoresAndAtomics`, `shaderInt64`, `shaderInt16`, `depthClamp`, `depthBiasClamp`, `shaderImageGatherExtended`, `shaderSampledImageArrayDynamicIndexing`, `shaderStorageImageArrayDynamicIndexing`, `shaderDrawParameters`, `storageBuffer16BitAccess`, `timelineSemaphore`, `scalarBlockLayout`, `vulkanMemoryModel`, `vulkanMemoryModelDeviceScope`, `shaderInt8`, `storageBuffer8BitAccess`, `hostQueryReset`, `shaderSampledImageArrayNonUniformIndexing`, `shaderStorageImageArrayNonUniformIndexing`, `runtimeDescriptorArray`, `descriptorBindingSampledImageUpdateAfterBind`, `descriptorBindingStorageImageUpdateAfterBind`, `descriptorBindingUpdateUnusedWhilePending`, `descriptorBindingPartiallyBound`, `separateDepthStencilLayouts`, `uniformBufferStandardLayout`, `subgroupBroadcastDynamicId`, `dynamicRendering`, `synchronization2`, `maintenance4`, `shaderDemoteToHelperInvocation`, `subgroupSizeControl`, `computeFullSubgroups` and `pipelineCreationCacheControl`; none of the heap, untyped-pointer, address-command, mesh, ray-query or Vulkan 1.4 features; `multiDrawIndirect`, `textureCompressionBC`, `vertexPipelineStoresAndAtomics`, `fillModeNonSolid`, `drawIndirectCount`, `shaderFloat16` and `unifiedImageLayouts` enabled where present; [Android's limits](15-formats-and-limits-part2.md#the-android-floor), with `minUniformBufferOffsetAlignment` at most 256 and `maxBufferSize` and `maxMemoryAllocationSize` at least 2^29; [Android's format cells](15-formats-and-limits-part3.md#guaranteed-capabilities-on-android); and a queue family with graphics and compute |
| Device state | `MTL::Device::newMTL4CommandQueue`, `MTL::Device::newResidencySet` added with `MTL4::CommandQueue::addResidencySet` | `ID3D12Device::CreateCommandQueue`, one shader-visible `ID3D12DescriptorHeap` per heap type, one global `ID3D12RootSignature` | `vkGetDeviceQueue`, `vkCreateCommandPool`, resource and sampler descriptor heaps; on the Android floor, in place of the heaps, set 0 with its layout, pool and pipeline layout, plus set 1's layout and a second pipeline layout where `Capabilities::colorAttachmentRead` is true |
| Cost | native | native | native |

### `destroyDevice`
```cpp
void destroyDevice(Device device) noexcept;
```
Waits for all work submitted on the device's queues to complete, releases every object the device
still owns, and invalidates every handle and object handle it produced. With
`DeviceDesc::validation` set, each object still live is reported as a `Warning` message naming its
label. It is teardown, never part of a frame, and one of the waits outside the frame loop. Thread
class exclusive ([fundamentals](01-fundamentals.md)): a call on the device or any object it
produced that overlaps `destroyDevice` is undefined behaviour, which no tier detects.

#### Valid usage
- `VU-rojo-device-0002` No frame is open.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Teardown | `MTL::SharedEvent::waitUntilSignaledValue` per queue, then `release` | `ID3D12Fence::SetEventOnCompletion` per queue, then `Release` | `vkDeviceWaitIdle`, `vkDestroyDevice` |
| Cost | native | native | native |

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
};
```
A device's capabilities are fixed for its lifetime. The device owns every string and span, valid
until `destroyDevice`. Each `bool` gates the entries it names, and using a gated feature where it is
`false` is a valid-usage violation of the owning chapter; the rule of `waveOps` judges each class
alone. `uploadInDeviceMemory`, `scopeTimings`, `capture` and `memorylessAttachments` are
informational: they gate nothing.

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
  not count) and `false` on Metal 4, D3D12 and Null in 1.4.4. It does not promise zero backing
  memory: a driver may still allocate backing memory when it needs to. A renderer that aliases
  attachments in a heap uses more memory with `Transient` where this bit is `false`, because a
  `Transient` texture cannot be placed (`VU-rojo-heap-0008`); read it first and keep the heap there.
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
| `placementSparse` | `MTL::Device::supportsPlacementSparse` | `D3D12_FEATURE_D3D12_OPTIONS::TiledResourcesTier`: tier 2 or higher; 3D textures at tier 3 | `VkPhysicalDeviceFeatures::sparseBinding` and the sparse residency features |
| `meshTasks` | always true: Apple7 has mesh shading | always true: feature level 12_2 has mesh shaders | `VkPhysicalDeviceMeshShaderFeaturesEXT::meshShader` and `taskShader`; always false on the Android floor |
| `meshTasksIndirect` | `MTL::Device::supportsFamily` with `MTL::GPUFamilyApple9`, the family the feature tables list for indirect mesh draws (*unverified*) | always true at the floor: `ExecuteIndirect` with `D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH` | as `meshTasks` |
| `wireframe` | always true: `MTL::TriangleFillModeLines` | always true: `D3D12_FILL_MODE_WIREFRAME` | `VkPhysicalDeviceFeatures::fillModeNonSolid` |
| `vertexStageWrites` | always true: every GPU of the floor writes from a vertex function | always true: feature level 12_2 has UAVs in every stage | `VkPhysicalDeviceFeatures::vertexPipelineStoresAndAtomics` |
| `indirectDrawCount` | always true: a backend kernel reads the count | always true: `ExecuteIndirect` takes a count buffer | `VkPhysicalDeviceVulkan12Features::drawIndirectCount` with a `VkPhysicalDeviceLimits::maxDrawIndirectCount` of `UINT32_MAX` |
| `float16` | always true: `half` is native | `D3D12_FEATURE_D3D12_OPTIONS4::Native16BitShaderOpsSupported`, which governs native 16-bit floats and integers alike | `VkPhysicalDeviceVulkan12Features::shaderFloat16` |
| `waveOps` | always true | always true: feature level 12_2 requires `WaveOps` | `VkPhysicalDeviceVulkan11Properties`: `subgroupSupportedStages` with compute, and `subgroupSupportedOperations` with basic, ballot and arithmetic |
| `conservativeRaster` | always false: Metal 4 has no conservative rasterization | `D3D12_FEATURE_D3D12_OPTIONS::ConservativeRasterizationTier` of tier 1 or higher: tier 1 overestimates by up to half a pixel, tiers 2 and 3 by up to 1/256; tier 3 on an RTX 3080 Ti on driver 621.14 | `VK_EXT_conservative_rasterization` with `VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT` |
| `scopeTimings` | always true: timestamp counter heaps | always true: the direct and compute queues write timestamps; a copy queue may not | the graphics queue family's `timestampValidBits` and `timestampPeriod` above 0, `hostQueryReset`, and `VK_KHR_calibrated_timestamps` or `VK_EXT_calibrated_timestamps` |
| `capture` | `MTL::CaptureManager::supportsDestination` with `MTL::CaptureDestinationGPUTraceDocument` | `DeviceDesc::enableCapture` and the PIX GPU capturer loaded | reserved: RenderDoc's in-application API loaded |
| `sdrSwapchainFormat` | `BGRA8Unorm` | `BGRA8Unorm` | `BGRA8Unorm` on Windows; `RGBA8Unorm` on Android |
| `colorAttachmentRead` | always true, with no query: the Metal feature set tables list programmable blending from Apple2, below the floor's Apple7 (verified by the `[colorread]` conformance cases on Apple M4 Pro) | always false: a render target is in a write state, which D3D12 lets no read state join (*unverified*: not run on D3D12) | `VkPhysicalDeviceVulkan14Features::dynamicRenderingLocalRead`, core in Vulkan 1.4, or `VK_KHR_dynamic_rendering_local_read` on a Vulkan 1.3 device of the Android floor, and room for the feature above the floor's view count ([limits](15-formats-and-limits-part2.md#limits)); false otherwise (verified in Debug with validation layer, with the desktop bindings and with the Android floor's, on NVIDIA GeForce RTX 3080 Ti, driver 621.14; Android and other GPUs *unverified*) |
| `memorylessAttachments` | always false in 1.4.4: allocates ordinary `Memory::Gpu` storage (`MTL::StorageModePrivate`) | always false in 1.4.4: allocates ordinary `Memory::Gpu` storage | true where `vkGetPhysicalDeviceMemoryProperties` reports a memory type with `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` and no excluded property (`PROTECTED_BIT`, `DEVICE_COHERENT_BIT_AMD` or `DEVICE_UNCACHED_BIT_AMD`), false otherwise; the lazily allocated path has run on no device (*unverified*) |
| `upscalers` | `MTLFX::TemporalScalerDescriptor::supportsMetal4FX`; the range from `supportedInputContentMinScale` and `supportedInputContentMaxScale` | FSR when the FidelityFX runtime it loads is present beside the executable, with FidelityFX's documented range (unverified); DLSS and XeSS when built in and their runtime accepts the adapter | as D3D12: FSR, DLSS and XeSS have Vulkan variants |
| Cost | native: queried once at creation | native: queried once at creation | native: queried once at creation |

### `Device::capabilities`
```cpp
const Capabilities& Device::capabilities() const noexcept;
```
Returns the device's capabilities, valid until `destroyDevice`. Free-threaded and lock-free.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | none: cached at creation | none: cached at creation | none: cached at creation |
| Cost | native | native | native |
