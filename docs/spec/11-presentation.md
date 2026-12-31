# 11. Presentation

**Status**: Accepted
**API version**: 1.5.2

A swapchain owns the images one native surface displays. Windowing stays the consumer's business:
RojoRHI never creates a window or a layer, and the surface arrives as an opaque pointer. While
acquired, an image is an ordinary `Texture` handle, ordered by the barriers of
[synchronization](09-synchronization.md) and submitted through the queues of
[queues and frames](10-queues-and-frames.md). Vulkan presents on Windows from 1.2.1, where it passed
T1 on one GPU, and on Android from 1.4.0 ([part 2](11-presentation-part2.md), with its conditions).

One frame of presentation runs in this order:

1. `Swapchain::acquire`, inside an open frame, returns the next image with undefined contents.
2. The caller transitions the image from `Layout::Undefined` to `Layout::ColorAttachment`, renders
   into it, and transitions it to `Layout::Present`, in command lists it submits to the graphics
   queue.
3. `Queue::present` on the graphics queue hands the image to the display before
   `Device::endFrame` ([device](02-device.md)).

Presentation setup, meaning creation, resizing and release, sits outside the frame loop and may
wait. The image extent is fixed between those calls: a new swapchain takes the surface's extent at
creation (the layer's `drawableSize` on Metal 4, the window's client extent on the D3D12 backend),
and only `Swapchain::resize` changes it afterwards; `acquire` never resizes. Because the swapchain
owns the extent, the consumer does not set the layer's `drawableSize` itself once the swapchain
exists. A swapchain is released with `Device::destroy` ([device](02-device.md)), deferred like a
resource; its native presentation objects go once its last present retires. On Vulkan under Win32 a
swapchain destroyed with work still in flight keeps its `VkSwapchainKHR` and `VkSurfaceKHR` until a
creation on the same window takes them over or destroys them, or until the device is destroyed. The
native surface, and the native display where one is named, must outlive the swapchain: each may be
destroyed only after `Device::destroy` on the swapchain and the retirement of every frame in flight
at that call. [Part 2](11-presentation-part2.md#pause-and-lost-surface) states both for Android.
[Part 2](11-presentation-part2.md#win32-window-threads) says what a presentation call on Win32 can
wait on.

### `ColorSpace`
```cpp
enum class ColorSpace : uint8_t { SRGB, ExtendedLinear, HDR10 };
```
How the display interprets the values written to a swapchain image. Each color space admits only
the formats listed, named in [formats and limits](15-formats-and-limits.md).

| Enumerator | Meaning | Formats |
|---|---|---|
| `SRGB` | Standard dynamic range, sRGB primaries and transfer; the shader writes sRGB-encoded values | `BGRA8Unorm`; `RGBA8Unorm`, since 1.4.0 |
| `ExtendedLinear` | Extended dynamic range (EDR): linear, sRGB primaries, values above 1.0 brighter than SDR white | `RGBA16Float` |
| `HDR10` | BT.2020 primaries, SMPTE ST 2084 (PQ) transfer | `RGB10A2Unorm` |

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `SRGB` | `CA::MetalLayer::setColorspace` with `kCGColorSpaceSRGB` | `DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709` | `VK_COLOR_SPACE_SRGB_NONLINEAR_KHR` |
| `ExtendedLinear` | `kCGColorSpaceExtendedLinearSRGB` with the layer's `wantsExtendedDynamicRangeContent` (set through the Objective-C runtime: metal-cpp has no wrapper) | `DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709` (scRGB) | `VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT`; *unverified*: no run has had a surface that offers it |
| `HDR10` | `kCGColorSpaceITUR_2100_PQ` with the layer's `wantsExtendedDynamicRangeContent` (set through the Objective-C runtime: metal-cpp has no wrapper); on iOS, `Unsupported` (*unverified*): Apple [names](https://developer.apple.com/videos/play/wwdc2022/10113/) 16-bit float and 10-bit BGRA buffers for extended range there, not `RGB10A2Unorm` | `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020` | `VK_COLOR_SPACE_HDR10_ST2084_EXT`; *unverified*: no run has had a surface that offers it |
| Cost | native | native: set through `IDXGISwapChain3::SetColorSpace1` after `CheckColorSpaceSupport`; a space it does not report with `DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT` makes creation return `Unsupported` naming it | native: the non-sRGB spaces need `VK_EXT_swapchain_colorspace` |

### `PresentMode`
```cpp
enum class PresentMode : uint8_t { Fifo, Mailbox, Immediate };
```
When a presented image reaches the display.

| Enumerator | Meaning |
|---|---|
| `Fifo` | Each image is shown for at least one vertical blank, in present order; never tears |
| `Mailbox` | Shown at the next vertical blank; a newer present replaces a queued one; does not tear, except that on Metal 4 a layer presented direct to the display may tear |
| `Immediate` | Shown as soon as possible; may tear |

A mode the surface or display cannot provide makes `Device::createSwapchain` return an error;
`Fifo` is always available.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `Fifo` | `CA::MetalLayer::setDisplaySyncEnabled(true)`; on iOS no call, since `displaySyncEnabled` does not exist there and its layers always sync (*unverified*) | `Present(1, 0)` | `VK_PRESENT_MODE_FIFO_KHR` |
| `Mailbox` | `CA::MetalLayer::setDisplaySyncEnabled(false)` while the window server composites the layer; on iOS, `Unsupported` (*unverified*) | `Present(0, 0)` on the flip model | `VK_PRESENT_MODE_MAILBOX_KHR` |
| `Immediate` | `CA::MetalLayer::setDisplaySyncEnabled(false)`; on iOS, `Unsupported` (*unverified*) | `Present(0, DXGI_PRESENT_ALLOW_TEARING)`, swapchain created with `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` | `VK_PRESENT_MODE_IMMEDIATE_KHR` |
| Cost | native: on macOS `Mailbox` and `Immediate` share one setting, and a layer presented direct to the display can tear in `Mailbox` | native: `Immediate` needs `DXGI_FEATURE_PRESENT_ALLOW_TEARING` from `IDXGIFactory5::CheckFeatureSupport`; without it creation returns `Unsupported` | native: `Mailbox` and `Immediate` are optional per surface |

### `WindowSystem`
```cpp
enum class WindowSystem : uint8_t { Platform, Xlib, Xcb, Wayland };  // since 1.2.0
```
Which window system `SwapchainDesc::nativeSurface` and `SwapchainDesc::nativeDisplay` name. No
windowing type enters `<rojoRHI/RHI.h>`; an X11 window identifier is held in `nativeSurface` by
value, as an `HWND` is.

| Enumerator | `nativeDisplay` | `nativeSurface` |
|---|---|---|
| `Platform` | null | `CA::MetalLayer*` on Metal 4; `HWND` on D3D12 and on Vulkan under Windows; `ANativeWindow*` on Vulkan under Android |
| `Xlib` | `Display*` | X11 `Window`, held by value |
| `Xcb` | `xcb_connection_t*` | `xcb_window_t`, held by value |
| `Wayland` | `wl_display*` | `wl_surface*` |

In API version 1.2 Metal 4, D3D12 and Null present to `Platform` only, and Vulkan, from 1.2.1, to
`Platform` on Win32 (from 1.4.0, on Android too); `Device::createSwapchain` refuses the other three
with `ErrorCategory::Unsupported`. Vulkan's cells below give the lowering where a release presents.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `Platform` | `Platform` only (`CA::MetalLayer*`) | `Platform` only (`HWND`) | `VkWin32SurfaceCreateInfoKHR` under Windows; `VkAndroidSurfaceCreateInfoKHR` under Android |
| `Xlib` | refused | refused | `VkXlibSurfaceCreateInfoKHR` |
| `Xcb` | refused | refused | `VkXcbSurfaceCreateInfoKHR` |
| `Wayland` | refused | refused | `VkWaylandSurfaceCreateInfoKHR` |
| Cost | native: `Platform` only | native: `Platform` only | native |

### `SwapchainDesc`
```cpp
struct SwapchainDesc {
    void* nativeSurface = nullptr;                       // surface named by windowSystem
    Format format = Format::BGRA8Unorm;
    ColorSpace colorSpace = ColorSpace::SRGB;
    uint32_t imageCount = 3;
    PresentMode mode = PresentMode::Fifo;
    uint32_t maxLatency = 2;
    std::string_view label;
    void* nativeDisplay = nullptr;                       // since 1.2.0
    WindowSystem windowSystem = WindowSystem::Platform;  // since 1.2.0
    LatencyBound latencyBound = LatencyBound::Display;   // since 1.4.1
};
```

| Field | Meaning |
|---|---|
| `nativeSurface` | The consumer-owned surface the images are displayed on |
| `format` | Format of every image; forms a pair with `colorSpace`. For `ColorSpace::SRGB` a portable program states `Capabilities::sdrSwapchainFormat` ([device](02-device-part2.md#capabilities)): an Android surface need not list the default, `BGRA8Unorm`, and creation then refuses it |
| `colorSpace` | How the display interprets image values |
| `imageCount` | Images the swapchain asks for. It rotates through exactly that many on D3D12, at most that many on Metal 4, where the count is the layer's maximum, and at least that many on Vulkan, where it is the swapchain's `minImageCount` except as [`LatencyBound`](11-presentation-part2.md#latencybound) says |
| `mode` | When a presented image reaches the display |
| `maxLatency` | Most presents of this swapchain that may be queued and not yet displayed; `acquire` waits while the limit is reached. Under `LatencyBound::Images` it may only size the images |
| `label` | Diagnostic label, copied at creation; defaults to `rojorhi.swapchain.unnamed` |
| `nativeDisplay` | The window system's connection that `nativeSurface` belongs to; null for `WindowSystem::Platform`; since 1.2.0 |
| `windowSystem` | Which window system `nativeSurface` and `nativeDisplay` name; since 1.2.0 |
| `latencyBound` | What bounds the queue of presents ([`LatencyBound`](11-presentation-part2.md#latencybound)); since 1.4.1 |

#### Valid usage
- `VU-rojo-present-0001` `nativeSurface` is not null.
- `VU-rojo-present-0002` `nativeSurface` is the surface that `windowSystem` names for the compiled
  backend: for `Platform`, a `CA::MetalLayer*` on Metal 4 and an `HWND` on D3D12 and on Vulkan under
  Windows, and an `ANativeWindow*` on Vulkan under Android.
- `VU-rojo-present-0003` `format` is one of the formats `ColorSpace` lists for `colorSpace`.
- `VU-rojo-present-0004` `imageCount` is 2 or 3.
- `VU-rojo-present-0005` `maxLatency` is at least 1 and at most `imageCount`.
- `VU-rojo-present-0020` `nativeDisplay` is null when `windowSystem` is `WindowSystem::Platform`
  and not null otherwise.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Surface | `CA::MetalLayer` | `HWND` | `VkSurfaceKHR` |
| Image count | `CA::MetalLayer::setMaximumDrawableCount` | `BufferCount` | `minImageCount`, the larger of `imageCount` and the surface's minimum; the driver may create more. Where `imageCount` is above the surface's `maxImageCount`, creation returns `ErrorCategory::Unsupported`. A swapchain bounded by its images counts [as part 2 says](11-presentation-part2.md#without-present-waits) |
| Latency | the backend counts pending presents: `Queue::present` adds one, and the presented handler it adds with `MTL::Drawable::addPresentedHandler`, which runs once the drawable is displayed or dropped, takes it away | `IDXGISwapChain2::SetMaximumFrameLatency` on a swapchain created with `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` | `vkWaitForPresent2KHR`, which needs `VK_KHR_present_id2` and `VK_KHR_present_wait2`, on identifiers the backend keeps rising across a re-creation, waiting on none below the new swapchain's first; creation refuses a device or a surface without them under `LatencyBound::Display` ([part 2](11-presentation-part2.md#latencybound) for `Images`) |
| Cost | cheap: `maxLatency` is enforced by the backend, since a layer has no latency setting | native | cheap: `maxLatency` is enforced by the backend through present waits |

### `Device::createSwapchain`
```cpp
Result<Swapchain> Device::createSwapchain(const SwapchainDesc& desc) noexcept;
```
Binds a swapchain to `desc.nativeSurface` for the graphics queue, at the surface's current extent.
Where the surface reports no extent of its own, as a Wayland surface does, the swapchain is created
with no images: `Swapchain::acquire` returns a null `Texture` until the first `Swapchain::resize`.
Creation returns `ErrorCategory::Unsupported` when the compiled backend, on its platform, does not
present to `desc.windowSystem`, and, naming the format, when the surface cannot take `desc.format`.
It returns an error for an unavailable color space or mode, or a refused surface. On Vulkan it also
returns `ErrorCategory::Unsupported`, naming what is missing, when the instance has no surface
extension for the window system and, under the default `LatencyBound::Display`, when the device does
not report `VK_KHR_swapchain`, `VK_KHR_present_id2`, `VK_KHR_present_wait2` and
`VK_KHR_swapchain_maintenance1`, when the surface reports no present-wait capability, or when the
graphics queue family has one queue ([part 2](11-presentation-part2.md#latencybound) has what
`Images` needs). These refusals are permanent. A Vulkan device at the floor may be unable to
present. Creation is presentation setup and may wait: when the surface's previous swapchain was
destroyed but its last present has not retired, D3D12 waits for that retirement, since DXGI binds
one swapchain to a window. Vulkan hands the window over through `oldSwapchain` while a frame that
used the old swapchain is in flight, and otherwise waits up to one second for its last present.
Creation is free-threaded. Two presentation setup calls on one window at once, two creations or a
creation and the `Device::destroy` of the window's swapchain, are not independent, since a window
binds one swapchain (`VU-rojo-present-0006`), and a caller orders them. On Vulkan a creation can
also return `ErrorCategory::Unsupported`, naming the cause, for a state that passes: another
thread's creation or destruction in progress on its window, whatever that call returns; and, while
work of the window's destroyed swapchain is pending, a last present that outlasts the one-second
wait, a lost surface, or an earlier creation that failed after it took the window over. None
outlasts the other call or that work.

#### Valid usage
- `VU-rojo-present-0006` `desc.nativeSurface`, with `desc.nativeDisplay` where `windowSystem` is
  not `WindowSystem::Platform`, is not the surface of another swapchain of this device that has not
  been destroyed.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | configure the `CA::MetalLayer`: `setDevice`, `setPixelFormat`, `setColorspace`, `setMaximumDrawableCount`, `setDisplaySyncEnabled`, `setFramebufferOnly`, `setAllowsNextDrawableTimeout(true)`, and `wantsExtendedDynamicRangeContent` (set through the Objective-C runtime: metal-cpp has no wrapper); on iOS (every path *unverified*) no `setDisplaySyncEnabled`, which does not exist there, and `Mailbox`, `Immediate` and `HDR10` return `Unsupported` before the layer changes | `IDXGIFactory2::CreateSwapChainForHwnd` on the graphics queue at the window's client extent, with `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `BufferCount` `imageCount` and `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`, plus `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` for `Immediate`; then `CheckColorSpaceSupport` and `SetColorSpace1`, `SetMaximumFrameLatency`, and `IDXGIFactory::MakeWindowAssociation` with `DXGI_MWA_NO_ALT_ENTER`; each back buffer from `GetBuffer` gets one render-target view in a CPU-only heap of the swapchain. A destroyed swapchain on the same window is released first, once the graphics queue signals a fence after its presents; otherwise the first `Device::beginFrame` that has waited for its frame releases it. A window destroyed after a fence that follows the last present completes, but before that release, as a host that waits on a fence may do, leaves no debug-layer message and no leaked reference on an RTX 3080 Ti, so the D3D12 backend needs no earlier release and no frame beyond the one stated above. | take over the surface of a destroyed swapchain for the same window while a frame that used it is in flight, passing its current handle, where it has one, as `oldSwapchain` at once; that swapchain is destroyed once the frame and its `VK_KHR_swapchain_maintenance1` present fences have passed, as a later presentation setup call on that window, `destroyDevice` or, on Android, `Device::beginFrame` finds it. Where its frames have passed, wait up to one second on its present fences, then destroy it with its surface and bind the window afresh, as with no destroyed swapchain. `vkGetPhysicalDeviceSurfaceSupportKHR` checks the graphics queue family. `vkGetPhysicalDeviceSurfaceCapabilities2KHR` queries the present-id-2 and present-wait-2 capabilities, then the backend checks the format and color space pair and the present mode. `vkCreateSwapchainKHR` uses `VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR` and `VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR` where the display is the latency bound, the surface's current extent and transform (the identity transform on Android), and opaque composite alpha where offered, else the lowest the surface lists. On Android the surface is made with `vkCreateAndroidSurfaceKHR`, only `SRGB` is taken and a window another producer holds is refused ([part 2](11-presentation-part2.md)). Each image from `vkGetSwapchainImagesKHR` gets one color-attachment view. A creation that finds another thread's creation or destruction in progress on the same window is refused at once: waiting could deadlock, since Win32 may send a message to the window's thread from inside `vkCreateSwapchainKHR`. [Part 2](11-presentation-part2.md#without-present-waits) has what a swapchain bounded by its images needs and changes. |
| `SRGB` formats | `MTL::PixelFormatBGRA8Unorm` for `BGRA8Unorm`; `RGBA8Unorm` is refused with `Unsupported`, since Apple's list of the formats a layer takes does not include it ([Apple](https://developer.apple.com/documentation/quartzcore/cametallayer/pixelformat), read 2026-12-23) | `DXGI_FORMAT_B8G8R8A8_UNORM` for `BGRA8Unorm` and `DXGI_FORMAT_R8G8B8A8_UNORM` for `RGBA8Unorm`; the flip model takes both | `VK_FORMAT_B8G8R8A8_UNORM` for `BGRA8Unorm` and `VK_FORMAT_R8G8B8A8_UNORM` for `RGBA8Unorm`; creation takes the stated one where `vkGetPhysicalDeviceSurfaceFormatsKHR` lists it with `VK_COLOR_SPACE_SRGB_NONLINEAR_KHR`, and otherwise returns `Unsupported` naming it |
| Cost | native | native | native |

### `Swapchain::resize`
```cpp
void Swapchain::resize(Extent2D extent) noexcept;
```
Sets the extent of every image of the swapchain to `extent`
([`Extent2D`](01-fundamentals.md#extent2d)). Resizing is presentation setup outside the frame loop:
the call waits until the graphics queue has finished all work that references this swapchain's
images, then replaces them. The next `acquire` returns an image of the new extent. An `extent` whose
width or height is above `Limits::maxTextureDimension2D` is not taken: the call does not wait and
replaces nothing, and it leaves the swapchain with no images. An extent the window system reports it
refuses leaves the swapchain with no images too, after the wait. On Vulkan that is one outside
the surface's `minScaledImageExtent` to `maxScaledImageExtent` where the surface offers stretch
scaling, and otherwise outside its `minImageExtent` to `maxImageExtent`, both the window's extent
under Win32 (*unverified*: no run has had a surface without scaling), or above the format's
`maxExtent` or the device's `maxFramebufferWidth` and `maxFramebufferHeight`. While the swapchain
has no images, `Swapchain::acquire` returns a null `Texture` at once, without its waits, until a
`resize` the swapchain can take. Resizing to the window's extent stays inside the surface's bounds,
and leaves the device's only for a window larger than the device renders to. A consumer resizes when
its window changes size and skips presentation while the window has a zero extent.

#### Valid usage
- `VU-rojo-present-0007` No frame is open: the call comes after `Device::endFrame` and before the
  next `Device::beginFrame`.
- `VU-rojo-present-0008` No image of this swapchain is acquired and not yet presented.
- `VU-rojo-present-0009` `extent.width` and `extent.height` are greater than zero.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `CA::MetalLayer::setDrawableSize` after waiting on the frame event of the last ended frame, which the graphics queue signals after every list that used the images; for an extent above `Limits::maxTextureDimension2D`, no call and no wait. Core Animation reports no refusal, so no in-range extent leaves the swapchain with no images | `IDXGISwapChain::ResizeBuffers` with the count, format and flags of creation, after waiting on the frame fence of the last ended frame, which the graphics queue signals after every list that used the images, and releasing every back-buffer reference; the back buffers are fetched again with `GetBuffer`. For an extent above `Limits::maxTextureDimension2D`, no call and no wait. A failed `ResizeBuffers` or `GetBuffer`, other than device removal, comes after the wait and leaves the swapchain with no images, with one warning | wait on the frame timeline semaphore for the last ended frame, and up to one second for the last present of the current swapchain; where that present is still pending, the re-creation is left to the acquire that finds it done, and otherwise re-create with `vkCreateSwapchainKHR` and `oldSwapchain` at `extent`, with `VkSwapchainPresentScalingCreateInfoKHR::scalingBehavior` `VK_PRESENT_SCALING_STRETCH_BIT_KHR` where the surface's `supportedPresentScaling` has it and `extent` is not the surface's current extent, as D3D12's `DXGI_SCALING_STRETCH`; an extent outside the surface's or the device's bounds creates no swapchain. The old swapchain is retired as it is passed as `oldSwapchain`, and destroyed once its last frame and its present fences have passed, as a later presentation setup call on that window or `destroyDevice` finds them. For an extent above `Limits::maxTextureDimension2D`, no call and no wait |
| Cost | native: no native call and no wait for an extent above `Limits::maxTextureDimension2D` | native: no native call and no wait for an extent above `Limits::maxTextureDimension2D` | native: no native call and no wait for an extent above `Limits::maxTextureDimension2D` |

### `Swapchain::acquire`
```cpp
Texture Swapchain::acquire() noexcept;
```
Returns the next image of the swapchain, labelled after the swapchain, with undefined contents. The
call first waits while `maxLatency` presents of this swapchain are pending, then until an image is
free (on a swapchain [bounded by its images](11-presentation-part2.md#latencybound), only the
latter). These are the only waits inside the frame loop besides frame pacing in `Device::beginFrame`
([device](02-device.md)). It returns a null `Texture` when no image became free within one second,
and when the swapchain has no images or can no longer present to its surface, each of which
lasts until `Swapchain::resize`. Where the platform has lost the surface itself, as Vulkan reports
with `VK_ERROR_SURFACE_LOST_KHR`, `resize` does not recover it, and the null results last until the
caller destroys the swapchain and creates another, which on Vulkan can be refused while the old
swapchain's work is pending (`Device::createSwapchain`). A lost surface is seen only on the Android
emulator ([part 2](11-presentation-part2.md#pause-and-lost-surface), with its limit under the
validation layer). A null result presents nothing this frame. The call never changes the extent.

The caller's first barrier on the image names `Layout::Undefined` as its old layout, on the first
acquire of an image and on every later one. That is the one rule every backend can honour: a
Vulkan image arrives in `VK_IMAGE_LAYOUT_UNDEFINED` on its first acquire and in
`VK_IMAGE_LAYOUT_PRESENT_SRC_KHR` afterwards, and a barrier from undefined is valid from either,
while a D3D12 back buffer is in `D3D12_BARRIER_LAYOUT_PRESENT` and Metal 4 has no layouts.

The image may be used only as a color attachment and in texture barriers. Its handle stays valid
until `Queue::present` on this swapchain; afterwards it is stale and fails the generation check. On
Metal 4 the next `Queue::submit` or `Queue::present` on the graphics queue waits for the drawable,
so every submission to that queue after the call is ordered after the display releases it.

#### Valid usage
- `VU-rojo-present-0010` A frame is open: the call comes between `Device::beginFrame` and
  `Device::endFrame`.
- `VU-rojo-present-0011` No image of this swapchain is acquired and not yet presented.
- `VU-rojo-present-0012` The returned texture is used only as a color attachment, including as the
  resolve target of a color attachment, and in texture barriers.
- `VU-rojo-present-0013` The returned texture is never passed to `Device::destroy`.
- `VU-rojo-present-0014` The first texture barrier on the returned texture after the call has
  `oldLayout` `Layout::Undefined`. Checked by the validation tracker.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `CA::MetalLayer::nextDrawable`; the next `Queue::submit` or `Queue::present` on the graphics queue calls `MTL4::CommandQueue::wait` with the drawable; with no images, no call | a wait of at most one second on `GetFrameLatencyWaitableObject`, then `GetCurrentBackBufferIndex`; the texture borrows that back buffer and its render-target view, which its retirement does not release; with no images, after an over-limit resize or a refused one, no call and no wait | `vkWaitForPresent2KHR` on earlier presents until fewer than `maxLatency` are queued, then `vkAcquireNextImageKHR` signalling a binary semaphore, the two under one deadline of one second (a swapchain bounded by its images waits on no present and takes [the steps of part 2](11-presentation-part2.md#latencybound)); `VK_TIMEOUT`, `VK_NOT_READY`, `VK_ERROR_OUT_OF_DATE_KHR` and `VK_ERROR_SURFACE_LOST_KHR` from either are the null result; `VK_SUBOPTIMAL_KHR` from the wait completes it and from the acquire returns the image; with no images, no call and no wait |
| Cost | cheap: the backend enforces `maxLatency` (one load below the limit, a wait at it) and files the drawable for the graphics queue's wait; one deadline of one second from the call bounds the latency wait, and `nextDrawable` keeps Core Animation's own one-second timeout, which hand-written code pays as well, so a null result takes about two seconds at worst; a swapchain with no images, of zero extent or after an over-limit resize, returns null at once, without the latency wait or `nextDrawable` | cheap: with no images, null at once, with no native call and no wait; otherwise one flag set on the image, which a later `Compute` submission reads (see [`Queue::submit`](10-queues-and-frames.md#queuesubmit) for what it costs) | native: with no images, null at once, with no native call and no wait; otherwise the semaphore joins the next graphics batch that drains pending acquires, including present's signal batch or the frame signal, or an earlier Compute acquire handoff on the spare queue. The batch waits at `COLOR_ATTACHMENT_OUTPUT` and begins with a barrier the backend recorded beforehand. An image's first acquire after a creation or a `resize` takes it from `VK_IMAGE_LAYOUT_UNDEFINED` to `VK_IMAGE_LAYOUT_PRESENT_SRC_KHR`, so an image no barrier has touched can be presented. A batch that takes only later acquires begins with one barrier that moves no layout. After a `resize` that left the re-creation to it, an acquire first waits on that last present and, where the wait ends inside its deadline, makes the one attempt to create the swapchain, returning null while the present is pending and when the deadline is spent. |

### `Queue::present`
```cpp
void Queue::present(Swapchain swapchain) noexcept;
```
Hands the swapchain's acquired image to the display once all work submitted earlier to this queue
completes, following the swapchain's `PresentMode`. The call does not wait. The caller transitions
the image back to `Layout::Present` first, in work submitted to this queue before the call. An
image that no barrier has touched since its acquire needs none: it is presented as acquired, with
undefined contents. Presentation is serialized with submission on the queue.

#### Valid usage
- `VU-rojo-present-0015` The queue is the graphics queue.
- `VU-rojo-present-0016` The swapchain holds a non-null image acquired in this frame and not yet
  presented.
- `VU-rojo-present-0017` The call comes before the `Device::endFrame` that closes the frame of
  the acquire.
- `VU-rojo-present-0018` The last texture barrier on the image in work submitted to this queue
  before the call has `newLayout` `Layout::Present`. Checked by the validation tracker.
- `VU-rojo-present-0019` No command list submitted after the call references the image. Checked by
  the validation tracker. *Fix:* Submit each list that uses the image before presenting it.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::CommandQueue::signalDrawable`, then `MTL::Drawable::present` | `IDXGISwapChain::Present` with the mode's sync interval and flags; `DXGI_STATUS_OCCLUDED`, returned for a window the display does not show, is a successful present | `vkQueueSubmit2` on the graphics queue, with no command buffer of the caller's: it signals a binary semaphore and carries any acquire not yet submitted, with its barrier. Then `vkQueuePresentKHR` on the same queue waits on that semaphore, with the present's identifier (`VkPresentId2KHR`, only where the display is the latency bound) and a present fence (`VkSwapchainPresentFenceInfoKHR`). A present that returns `VK_ERROR_OUT_OF_DATE_KHR` or `VK_ERROR_SURFACE_LOST_KHR` presents nothing. |
| Cost | native | native | cheap: one `vkQueueSubmit2` more than native. A native program signals the present's semaphore in its frame's last submission. `Queue::submit` cannot know that a present follows, so `Queue::present` signals it in a batch of its own. |
