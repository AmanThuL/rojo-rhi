# 02. Device (part 2)

**Status**: Accepted
**API version**: 1.4.1

This part specifies deferred destruction; the device's creation and teardown, its capabilities and
the frame calls are in [part 1](02-device.md). Notation and cost classes follow
[conventions](00-conventions.md).

## Entries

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
