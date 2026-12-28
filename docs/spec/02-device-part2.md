# 02. Device (part 2)

**Status**: Accepted
**API version**: 1.4.4

This part specifies `Backend`, the enumeration that names a build's backend, the frame calls and
deferred destruction; the device's creation and teardown, its capabilities and the frame model are
in [part 1](02-device.md). Notation and cost classes follow [conventions](00-conventions.md).

## Entries

### `Backend`
```cpp
enum class Backend : uint8_t { Null, Metal4, D3D12, Vulkan };  // since 1.4.2
```
The backends a build can be configured with: `Null`, the test-only backend, `Metal4`, `D3D12` and
`Vulkan`. A build holds exactly one. [`Capabilities`](02-device.md#capabilities) reports it as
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
