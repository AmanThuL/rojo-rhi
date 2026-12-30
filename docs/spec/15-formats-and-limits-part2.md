# 15. Formats and limits, part 2

**Status**: Accepted
**API version**: 1.5.1

This part defines the numeric limits every other chapter checks against; formats are in
[part 1](15-formats-and-limits.md) and format capabilities in
[part 3](15-formats-and-limits-part3.md). Notation, cost classes and valid-usage
identifiers follow [conventions](00-conventions.md). Values marked *unverified* come from vendor
documentation or research notes and have not been measured on hardware.

## Limits

### `Limits`

```cpp
struct Limits {
    uint32_t maxViews;                     // ViewIndex slots in the resource heap
    uint32_t maxSamplers;                  // SamplerIndex slots in the sampler heap
    uint32_t maxRootBlockSize;             // bytes of one root block
    uint32_t rootAlignment;                // byte alignment of a root block address
    uint32_t frameDataAlignment;           // default uploadFrameData alignment
    uint64_t maxBufferSize;                // bytes of one buffer
    uint64_t maxAddrOffset;                // bytes an Addr reaches from its buffer's start
    uint32_t maxTextureDimension1D;        // texels
    uint32_t maxTextureDimension2D;        // texels, width and height
    uint32_t maxTextureDimension3D;        // texels, each axis
    uint32_t maxTextureDimensionCube;      // texels, face width and height
    uint32_t maxTextureLayers;             // array layers, six per cube
    uint32_t maxColorAttachments;          // ColorAttachment entries in one render pass
    uint32_t maxColorBytesPerSample;       // summed attachment storage per sample
    uint32_t maxSamplerAnisotropy;         // SamplerDesc anisotropy
    uint32_t maxDrawIndirectCount;         // maxCount of one indirect draw call
    uint32_t maxStorageClearsPerFrame;     // clearTexture mips of textures with no attachment usage, per frame
    uint32_t maxDispatchGroups;            // threadgroups per dispatch dimension
    uint32_t maxThreadsPerGroup;           // threads in one compute threadgroup
    uint32_t maxGroupSize[3];              // threads per threadgroup axis, x, y, z
    uint32_t maxGroupSharedMemory;         // bytes of threadgroup (groupshared) memory
    uint32_t maxMeshTaskGroups;            // mesh task groups per dimension
    uint32_t maxMeshTaskGroupsTotal;       // product of the three mesh task dimensions
    uint32_t minWaveSize;                  // smallest wave of a compute pipeline, in lanes; since 1.4.2
    uint32_t maxWaveSize;                  // largest wave of a compute pipeline, in lanes; since 1.4.2
};
```

`Limits` is reported as `Capabilities::limits` by `Device::capabilities` in
[device](02-device.md) and is fixed for the lifetime of the device. Every value is at least the
floor below, except that both mesh task limits are 0 where `Capabilities::meshTasks` is false, and
that on Vulkan on the Android floor `maxDrawIndirectCount` has a floor of 1. Each chapter that bounds
an argument by a limit states the rule with its own identifier; this entry only defines the values.

| Field | Floor | Metal 4 (Apple7+) | D3D12 (FL 12_2) | Vulkan |
|---|---|---|---|---|
| `maxViews` | 996,926 | 1,000,000 textures reachable per stage through argument buffers | the view heap less the reserved slots: at least 1,000,000 descriptors at resource binding tier 3, so at least 996,926; `OPTIONS19` may report more (an RTX 3080 Ti on driver 621.14 reports exactly 1,000,000; other shipping values *unverified*) | the resource heap's size less its reserved range, over the image descriptor's aligned size, at most 1,048,576: 1,045,552 on the one GPU measured without local read, and 1,041,456 with it; where `Capabilities::colorAttachmentRead` is true the heap also holds that feature's 4,096 slots, which come out of this count where the heap's size bounds it |
| `maxSamplers` | 996 | 996 on Apple7 and Apple8, 500,000 on Apple9+, from `maxArgumentBufferSamplerCount` (*unverified*) | 2,048 shader-visible samplers; `OPTIONS19` may report more | the sampler heap's size less its reserved range, over the sampler descriptor's aligned size, at most 4,096: 4,080 on the one GPU measured |
| `maxRootBlockSize` | 65,536 | bounded by `maxBufferLength` | 65,536, the constant buffer limit kept as the portable cap | bounded by the buffer, read through a device address |
| `rootAlignment` | 256 | 4, raised to 256 | 256, `D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT` | 256; the floor checks that `minUniformBufferOffsetAlignment` is at most 256 |
| `frameDataAlignment` | 256 | 256 | 256 | 256 |
| `maxBufferSize` | device | `maxBufferLength` | adapter memory; an `Addr` reaches only `maxAddrOffset` bytes of it | `maxBufferSize` (Vulkan 1.3) |
| `maxAddrOffset` | 536,870,911 (2^29 − 1) | `maxBufferLength` − 1, per device: an `Addr` is a GPU virtual address and reaches every byte of the largest buffer, and `createDevice` refuses a `maxBufferLength` below 2^32 | 2^29 − 1: an `Addr` is a raw-buffer heap index and a byte offset into that buffer's raw view, and a raw view holds at most 2^27 four-byte elements (`D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP`), 512 MiB | per device, up to 2^64 − 1: a buffer device address |
| `maxTextureDimension1D` | 16,384 | 16,384 | 16,384 | the lesser of `maxImageDimension1D` and `maxFramebufferWidth`, since a 1D texture can be a render target |
| `maxTextureDimension2D` | 16,384 | 16,384 | 16,384 | the least of `maxImageDimension2D`, `maxFramebufferWidth` and `maxFramebufferHeight`, since a 2D texture can be a render target |
| `maxTextureDimension3D` | 2,048 | 2,048 | 2,048 | the least of `maxImageDimension3D`, `maxFramebufferWidth` and `maxFramebufferHeight`, since a 3D texture can be created with `RenderTarget` usage |
| `maxTextureDimensionCube` | 16,384 | 16,384 | 16,384 | the least of `maxImageDimensionCube`, `maxFramebufferWidth` and `maxFramebufferHeight`, since a cube face can be a render target |
| `maxTextureLayers` | 2,048 | 2,048 | 2,048 | `maxImageArrayLayers` |
| `maxColorAttachments` | 8 | 8 | 8 | 8; the floor checks that `maxColorAttachments` is at least 8 |
| `maxColorBytesPerSample` | 64 | 64, counted with Metal's per-format render-target sizes (*unverified*) | none below 8 targets of 16 bytes | none |
| `maxSamplerAnisotropy` | 16 | 16 | 16 | `maxSamplerAnisotropy` |
| `maxStorageClearsPerFrame` | 1,024 | `UINT32_MAX`: a storage clear is a dispatch of the backend's clear kernel and takes no descriptor | 1,024, one frame slot's block of the transient descriptor ring, which only storage clears use | none: `vkCmdClearColorImage` takes no descriptor |
| `maxDrawIndirectCount` | 65,535; 1 on Vulkan on the Android floor | 65,536, the largest count verified for the kernel-encoded indirect command buffer | 16,777,216, the largest count verified on hardware; its records take at most 384 MiB, within `maxBufferSize` on devices that allow it (`ExecuteIndirect`'s `MaxCommandCount` is a `UINT`) | 16,777,216, D3D12's verified count (unverified on Vulkan). The floor requires the native `maxDrawIndirectCount` to be `UINT32_MAX`. |
| `maxDispatchGroups` | 65,535 | bounded by 32-bit grid counts (*unverified*) | 65,535, `D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION` | `maxComputeWorkGroupCount` |
| `maxThreadsPerGroup` | 1,024 | `maxThreadsPerThreadgroup`, 1,024 | 1,024 | `maxComputeWorkGroupInvocations` |
| `maxGroupSize` | 1,024 x 1,024 x 64 | 1,024 per axis from `maxThreadsPerThreadgroup` | 1,024 x 1,024 x 64 | `maxComputeWorkGroupSize` |
| `maxGroupSharedMemory` | 32,768 | 32,768, `maxThreadgroupMemoryLength` | 32,768 | `maxComputeSharedMemorySize`; the floor requires at least 32,768 |
| `maxMeshTaskGroups` | 65,535 | *unverified* | 65,535 per dimension of `DispatchMesh` | `maxMeshWorkGroupCount` or `maxTaskWorkGroupCount` |
| `maxMeshTaskGroupsTotal` | 4,194,304 | *unverified* | 2^22 total groups of `DispatchMesh` | the smaller of `maxMeshWorkGroupTotalCount` and `maxTaskWorkGroupTotalCount`, each at least 2^22 |
| `minWaveSize` | device | 4, inferred from Apple's text, not stated by it | `WaveLaneCountMin` of `D3D12_FEATURE_DATA_D3D12_OPTIONS1` | `subgroupSize` of `VkPhysicalDeviceVulkan11Properties`: the backend neither allows a varying size nor requires one, and the shader rule refuses a wave operation in SPIR-V 1.6 or higher |
| `maxWaveSize` | device | 64, inferred from Apple's text, not stated by it | `WaveLaneCountMax` of `D3D12_FEATURE_DATA_D3D12_OPTIONS1` | `subgroupSize` of `VkPhysicalDeviceVulkan11Properties` |

Notes on the floor:

- `maxViews` counts slots a caller can hold. On D3D12 every buffer also takes one raw
  shader-resource slot, and one unordered-access slot for `ShaderWrite`, in the same heap (see
  [memory and buffers](03-memory-and-buffers.md)), so many small buffers reduce the views
  available; few large buffers with suballocation avoid that. On D3D12 the held slots 0 and 1 and
  the transient ring (`framesInFlight` × 1,024 slots) sit outside `maxViews`, which is the view
  heap size minus them. The desktop floor is tier 3's heap of 1,000,000 less the largest
  reservation, 2 + 3 × 1,024.
- On Vulkan, `maxViews` and `Capabilities::colorAttachmentRead` are decided together. A device
  with local read reports the bit only where the room the feature takes, 4,096 heap slots on a
  desktop and 4 of a stage's resources on Android, leaves at least the floor's views; otherwise it
  reports the bit false and the count of a release before 1.4.3. No device an earlier release
  opened is refused, and one that reports the bit may report fewer views than it did.
- `maxSamplers` is the Metal 4 value on Apple7 and Apple8, below D3D12's 2,048; inline samplers in
  Metal shaders count toward it. A device reports its own, larger value where it has one.
- `rootAlignment` and `frameDataAlignment` are 256 everywhere because a D3D12 root constant
  buffer view requires it; Metal 4 needs only 4 bytes and Vulkan at most 256. See
  [shader ABI](05-shader-abi.md) and `CommandList::uploadFrameData`.
- `maxAddrOffset` bounds `Addr` arithmetic and dereference (`VU-rojo-buffer-0011` in
  [memory and buffers](03-memory-and-buffers.md#addr)). On the D3D12 backend an `Addr` is a
  raw-buffer heap index and a byte offset into that buffer's raw view, and a raw view holds at most
  2^27 four-byte elements, so one `Addr` base reaches 512 MiB and the portable value is 2^29 − 1
  even where `maxBufferSize` is larger. Shader arithmetic stays inside one view, so no encoding of a
  heap index and an offset reaches further. A larger buffer is valid: portable shader code reaches
  only its first 2^29 − 1 bytes through one `Addr`, and copies reach all of it. Metal 4 reports its
  own, larger value.
- `maxTextureLayers` counts cube faces: a cube array holds at most `maxTextureLayers / 6` cubes.
- `maxColorBytesPerSample` is a Metal tile-memory budget with no D3D12 counterpart; a render pass
  over it cannot run on Metal 4, so the floor binds every backend (`VU-rojo-cmd-0015` in
  [`RenderPassDesc`](07-command-recording.md#renderpassdesc)). The count is the sum of each color
  attachment format's bytes per texel, which is *unverified* against Metal's per-format
  render-target size table.
- `maxGroupSize` takes its z floor of 64 from D3D12; Metal 4 allows 1,024 on every axis. A
  compute entry's threadgroup also stays within `maxThreadsPerGroup` in total
  (`VU-rojo-pipeline-0030` in [pipelines](06-pipelines-part2.md#computepipelinedesc)).
- `maxGroupSharedMemory` is the program's to keep and is not checked, because no library format
  records an entry's shared bytes.
- `maxStorageClearsPerFrame` counts the mips that `CommandList::clearTexture` clears on textures
  with neither `RenderTarget` nor `DepthStencil` usage, over every list of one frame
  ([command recording](07-command-recording-part4.md#commandlistcleartexture)). D3D12 clears them
  through `ClearUnorderedAccessViewFloat`, which needs a shader-visible descriptor and its CPU twin
  per mip, from a ring of 1,024 per frame slot that the device reserves beside the views; the
  contract case "clearTexture accepts maxStorageClearsPerFrame storage mips in each of two frames"
  verifies it. `UINT32_MAX` means no bound: the backend clears without a descriptor, as Metal 4
  does.
- The portable `maxDrawIndirectCount` floor of 65,535 is the minimum Vulkan guarantees with
  `multiDrawIndirect`. Metal 4 reports the 65,536 records
  a prototype verified for its kernel-encoded
  indirect command buffer. D3D12 reports 2^24, which a counted draw at that
  `maxCount` verifies on an RTX 3080 Ti on driver 621.14; its 24-byte indexed records take at most
  384 MiB, within `maxBufferSize` on devices that allow it. Vulkan reports the same count, and its
  floor requires the native `maxDrawIndirectCount` at `UINT32_MAX`, since Vulkan bounds a stored GPU
  count by that limit and chapter 08 lets a count exceed `maxCount`; every report on gpuinfo.org
  that carries the floor's extensions has it (queried 2026-12-02). Vulkan on the Android floor does
  not require that value: a device there without `multiDrawIndirect` reports 1, and one below
  `UINT32_MAX` reports `Capabilities::indirectDrawCount` as `false`.
- `minWaveSize` and `maxWaveSize` (since 1.4.2) bound the size of a wave of a compute pipeline, in
  lanes, not how many threads the last wave of a group holds. A program sizes its work by the
  smallest and assumes no size inside the range. On Metal 4 a compute pipeline whose
  `threadExecutionWidth` is outside the range is created, with one warning.

#### The iOS floor

Metal 4 on iOS has a provisional floor (*unverified*: no device has run it). It is the desktop floor
above except that BC is reported per device, not required. Four checks are not guaranteed for
iPhones and may fail there: `maxBufferLength` of at least 2^32, `maxArgumentBufferSamplerCount` of
at least 996, `readWriteTextureSupport` tier 2 and a threadgroup size of at least 1,024 x 1,024 x
64.

#### The Android floor

The `Floor` column above binds Metal 4, D3D12 and Vulkan on a desktop. Vulkan has a second floor,
on Android ([device](02-device.md#createdevice)), where a limit's floor is the desktop floor's or,
where that is lower, what Vulkan 1.3 requires of every implementation. Two floors are the design's
own: a device that leaves fewer than 65,536 view slots is refused, and `maxSamplers` keeps 996.
`maxRootBlockSize`, `rootAlignment`, `frameDataAlignment`, `maxColorBytesPerSample`,
`maxSamplerAnisotropy`, `maxStorageClearsPerFrame` and `maxDispatchGroups` are as above. Every
other field is here:

| Field | Floor on Android | Reported on Android |
|---|---|---|
| `maxViews` | 65,536 | the least of 1,048,576, the per-stage and per-set update-after-bind limits of sampled and of storage images, half of what `maxPerStageUpdateAfterBindResources` leaves after 8 color attachments (after 12 resources, the 4 input attachments of a color read included, where `Capabilities::colorAttachmentRead` is true), and half of what `maxUpdateAfterBindDescriptorsInAllPools` leaves after the sampler slots |
| `maxSamplers` | 996 | the least of 4,096, `maxSamplerAllocationCount` less 16, and the per-stage and per-set update-after-bind sampler limits |
| `maxBufferSize` | device | the smaller of the driver's `maxBufferSize` and `maxMemoryAllocationSize`, rounded down to the alignment the driver gives a buffer's memory |
| `maxAddrOffset` | 536,870,911 | `maxBufferSize` − 1 |
| `maxTextureDimension1D`, `maxTextureDimension2D`, `maxTextureDimensionCube` | 4,096 | from the device limits of the `Vulkan` column above |
| `maxTextureDimension3D` | 256 | from the device limits of the `Vulkan` column above |
| `maxTextureLayers` | 256 | `maxImageArrayLayers` |
| `maxColorAttachments` | 4 | `maxColorAttachments`, at most 8 |
| `maxDrawIndirectCount` | 1 | 1 without `multiDrawIndirect`; with it, `maxDrawIndirectCount`, at most 16,777,216 |
| `maxThreadsPerGroup` | 128 | `maxComputeWorkGroupInvocations` |
| `maxGroupSize` | 128 x 128 x 64 | `maxComputeWorkGroupSize` |
| `maxGroupSharedMemory` | 16,384 | `maxComputeSharedMemorySize` |
| `maxMeshTaskGroups`, `maxMeshTaskGroupsTotal` | none | 0: RojoRHI has no mesh shading on Android |
| `minWaveSize`, `maxWaveSize` | device | the device's `subgroupSize` |

`maxBufferSize` is rounded down because Vulkan may round a buffer's memory up to that alignment: a
buffer of the reported size still fits one memory object. A larger memory object is `OutOfMemory`,
whether a heap or a texture's own memory: any above `maxMemoryAllocationSize`, and a heap above
the driver's `maxBufferSize`.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Source | `MTL::Device` properties (`maxBufferLength`, `maxArgumentBufferSamplerCount`, `maxThreadsPerThreadgroup`) and the Apple7+ feature set tables | `D3D12_REQ_*` constants, `D3D12_FEATURE_D3D12_OPTIONS1` wave sizes, `D3D12_FEATURE_D3D12_OPTIONS19` heap sizes | `VkPhysicalDeviceLimits`, `VkPhysicalDeviceVulkan11Properties` and extension properties |
| Cost | cheap: mostly backend table constants | native | native |
