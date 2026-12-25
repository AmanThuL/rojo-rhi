# Valid usage rules: `present`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Fix | Defined in |
| --- | --- | --- | --- |
| `VU-rojo-present-0001` | `nativeSurface` is not null. |  | [`SwapchainDesc`](../spec/11-presentation.md#swapchaindesc) |
| `VU-rojo-present-0002` | `nativeSurface` is the surface that `windowSystem` names for the compiled backend: for `Platform`, a `CA::MetalLayer*` on Metal 4 and an `HWND` on D3D12 and on Vulkan under Windows, and an `ANativeWindow*` on Vulkan under Android. |  | [`SwapchainDesc`](../spec/11-presentation.md#swapchaindesc) |
| `VU-rojo-present-0003` | `format` is one of the formats `ColorSpace` lists for `colorSpace`. |  | [`SwapchainDesc`](../spec/11-presentation.md#swapchaindesc) |
| `VU-rojo-present-0004` | `imageCount` is 2 or 3. |  | [`SwapchainDesc`](../spec/11-presentation.md#swapchaindesc) |
| `VU-rojo-present-0005` | `maxLatency` is at least 1 and at most `imageCount`. |  | [`SwapchainDesc`](../spec/11-presentation.md#swapchaindesc) |
| `VU-rojo-present-0006` | `desc.nativeSurface`, with `desc.nativeDisplay` where `windowSystem` is not `WindowSystem::Platform`, is not the surface of another swapchain of this device that has not been destroyed. |  | [`Device::createSwapchain`](../spec/11-presentation.md#devicecreateswapchain) |
| `VU-rojo-present-0007` | No frame is open: the call comes after `Device::endFrame` and before the next `Device::beginFrame`. |  | [`Swapchain::resize`](../spec/11-presentation.md#swapchainresize) |
| `VU-rojo-present-0008` | No image of this swapchain is acquired and not yet presented. |  | [`Swapchain::resize`](../spec/11-presentation.md#swapchainresize) |
| `VU-rojo-present-0009` | `extent.width` and `extent.height` are greater than zero. |  | [`Swapchain::resize`](../spec/11-presentation.md#swapchainresize) |
| `VU-rojo-present-0010` | A frame is open: the call comes between `Device::beginFrame` and `Device::endFrame`. |  | [`Swapchain::acquire`](../spec/11-presentation.md#swapchainacquire) |
| `VU-rojo-present-0011` | No image of this swapchain is acquired and not yet presented. |  | [`Swapchain::acquire`](../spec/11-presentation.md#swapchainacquire) |
| `VU-rojo-present-0012` | The returned texture is used only as a color attachment, including as the resolve target of a color attachment, and in texture barriers. |  | [`Swapchain::acquire`](../spec/11-presentation.md#swapchainacquire) |
| `VU-rojo-present-0013` | The returned texture is never passed to `Device::destroy`. |  | [`Swapchain::acquire`](../spec/11-presentation.md#swapchainacquire) |
| `VU-rojo-present-0014` | The first texture barrier on the returned texture after the call has `oldLayout` `Layout::Undefined`. Checked by the validation tracker. |  | [`Swapchain::acquire`](../spec/11-presentation.md#swapchainacquire) |
| `VU-rojo-present-0015` | The queue is the graphics queue. |  | [`Queue::present`](../spec/11-presentation.md#queuepresent) |
| `VU-rojo-present-0016` | The swapchain holds a non-null image acquired in this frame and not yet presented. |  | [`Queue::present`](../spec/11-presentation.md#queuepresent) |
| `VU-rojo-present-0017` | The call comes before the `Device::endFrame` that closes the frame of the acquire. |  | [`Queue::present`](../spec/11-presentation.md#queuepresent) |
| `VU-rojo-present-0018` | The last texture barrier on the image in work submitted to this queue before the call has `newLayout` `Layout::Present`. Checked by the validation tracker. |  | [`Queue::present`](../spec/11-presentation.md#queuepresent) |
| `VU-rojo-present-0019` | No command list submitted after the call references the image. Checked by the validation tracker. | Submit each list that uses the image before presenting it. | [`Queue::present`](../spec/11-presentation.md#queuepresent) |
| `VU-rojo-present-0020` | `nativeDisplay` is null when `windowSystem` is `WindowSystem::Platform` and not null otherwise. |  | [`SwapchainDesc`](../spec/11-presentation.md#swapchaindesc) |
