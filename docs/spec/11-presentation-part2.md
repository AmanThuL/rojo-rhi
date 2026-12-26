# 11. Presentation (part 2)

**Status**: Accepted
**API version**: 1.4.1

This part states what bounds a swapchain's queue of presents, what a presentation call on Win32 can
wait on, and what presentation on Android adds to [part 1](11-presentation.md). Notation and cost
classes follow [conventions](00-conventions.md).

## Latency bound

### `LatencyBound`
```cpp
enum class LatencyBound : uint8_t { Display, Images };  // since 1.4.1
```
What `SwapchainDesc::latencyBound` accepts as the bound of the presents that wait to be displayed.

| Enumerator | Meaning |
|---|---|
| `Display` | The default. `maxLatency` is the most presents queued and not yet displayed; `Device::createSwapchain` refuses a device or surface where that cannot be kept |
| `Images` | The program accepts that the swapchain's images bound the queue where the display's bound cannot be kept, and that `maxLatency` sizes them |

`Images` asks for less, and an implementation that can give more does. Metal 4, D3D12 and Null keep
`maxLatency` against the display under either value. So does Vulkan where the device and the surface
offer all that `Display` needs: present waits and the `VK_KHR` forms of surface and swapchain
maintenance. Where they do not, `Images` keeps the rules below. No capability states which a surface
gives: a program that wants to know asks for `Display` first, and for `Images` where that is
refused.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| `Display` | the backend's one bound | the backend's one bound | present waits (`VK_KHR_present_id2`, `VK_KHR_present_wait2`), with `VK_KHR_swapchain_maintenance1` |
| `Images` | as `Display` | as `Display` | as `Display` where the device and the surface offer all it needs; otherwise the images, with `VK_PRESENT_MODE_FIFO_KHR` |
| Cost | native: the field changes nothing | native: the field changes nothing | cheap: without present waits, `acquire` also waits for the acquire's fence on the host |

### Without present waits

On Vulkan, a swapchain created with `Images` where not all that `Display` needs is offered needs
`VK_KHR_swapchain`, present fences (`VK_KHR_swapchain_maintenance1` or its EXT form, with the
surface extensions each depends on), a second queue in the graphics queue family and
`PresentMode::Fifo`. Without one of them creation returns `ErrorCategory::Unsupported`, naming it.

- **Images.** The swapchain asks for the surface's `minImageCount` plus `maxLatency` less one;
  `imageCount` does not set the count. `VU-rojo-present-0005` still holds, so `maxLatency` is at
  most `imageCount`. Where the count is above the surface's `maxImageCount`, creation returns
  `Unsupported`. A driver may create more images than asked: the swapchain takes them and logs one
  warning with the count, and as many more presents may wait as there are images more.
- **Acquire.** `acquire` returns an image once the acquire's fence has signalled, under its deadline
  of one second. Where the fence has not signalled by then, the result is null and the image stays
  the swapchain's for the next `acquire`.
- **Resize and destroy.** Such an image was acquired and never presented, so no present fence covers
  it. `resize` waits up to one second for its fence, and `Device::destroy` does not wait; where it
  has not signalled, the native swapchain stays with those released later.

**What is promised.** Presents are shown in order, one a vertical blank. `acquire` returns only an
image the presentation engine has let go. No more presents wait in the presentation engine's queue
than the swapchain has images; presents made before a `resize` may still be queued after it, beside
those of the new images. How long after that queue a present reaches the screen, through a
compositor or a remote desktop, is not bounded.
**Not promised: `maxLatency`.** Vulkan's text gives no bound below the number of images (Vulkan
1.4.368, `vkAcquireNextImageKHR`, `VkPresentModeKHR`).

**What was measured.** RojoRHI was measured in an app window on the Android emulator's Vulkan driver
and on a Samsung Exynos 2400e (Xclipse 940 GPU, driver 25.3.3), presenting as fast as possible and
counting by present waits. On both, when `acquire` returned, at most `maxLatency - 1` presents
waited to be displayed, so at most `maxLatency` waited once the new one was presented. In a separate
program on that chip, one more could still wait when `vkAcquireNextImageKHR` itself returned, before
the fence.

An NVIDIA GeForce RTX 3080 Ti (driver 621.14) keeps the display's bound, so there the same count was
taken in a test that withholds present waits from the swapchain. On the PC's own display the count
settled at the number of images, which was `maxLatency + 1`, in two runs. Over a remote desktop, in
one run, the swapchain with three images reached 15 or more, and the other two stayed at their
number of images. The count is not the queue itself. `acquire` had just returned an image, so the
engine held at most one image fewer than the swapchain has, and every present counted beyond that
had given its image back: at least one on the PC's own display, and at least 13 over the remote
desktop. Vulkan leaves the timing between a present's display and the end of its wait to the
implementation (Vulkan 1.4.368, `vkWaitForPresent2KHR`), so whether those had reached the screen is
not known.

## Win32 window threads

On Vulkan under Win32 a presentation call made off the window's thread can wait on that thread:
swapchain creation and destruction, acquire and present may send the window a message and block
until its thread has processed it (Vulkan 1.4.368, `vkCreateWin32SurfaceKHR`). A consumer that
presents from another thread keeps its message loop running, and never has the window's thread wait
on the presenting thread. DXGI's overview warns of such a wait for a full-screen swap chain during a
mode change (multithread considerations), which the D3D12 backend never creates.

## Android

Vulkan presents on Android from 1.4.0. Android is not a supported platform
([conventions](00-conventions.md)): what is marked as seen here was seen on the Android emulator's
Vulkan driver. On one phone chip, a Samsung Exynos 2400e, the tests have presented without the
validation layer, and one example app has drawn under it. Neither is acceptance.

### Present waits

Under `LatencyBound::Display`, creating a swapchain needs present waits, as on Windows:
`VK_KHR_present_id2`, `VK_KHR_present_wait2` and `VK_KHR_swapchain_maintenance1`, with a surface
that reports the two present capabilities. **Most phones do not report present waits**: 51 of 252
devices on Vulkan 1.3 or 1.4 do, in vulkan.gpuinfo.org's Android reports on vendor drivers since
2026-06-01. On the others `Device::createSwapchain` returns `ErrorCategory::Unsupported`, naming
what is missing, and a program that accepts [the images as the bound](#without-present-waits) asks
for `LatencyBound::Images`.

It refuses the same way where the graphics queue family has one queue, as
[part 1](11-presentation.md) states for Vulkan; how many phones that is has not been counted.
`createDevice` still opens on both kinds of device, and no `Capabilities` field promises
presentation.

### Window

With `WindowSystem::Platform`, `SwapchainDesc::nativeSurface` is an `ANativeWindow*`. No check can
tell one from another pointer, so `VU-rojo-present-0002` is not checked on Android. RojoRHI calls no
`ANativeWindow` function and links nothing for presentation: the pointer goes to
`vkCreateAndroidSurfaceKHR`. A new swapchain takes the surface's current extent, the size of the
window's buffers.

A window takes one surface at a time. Creation on a window that another producer holds (another
device's swapchain, one that device destroyed and still retains, EGL or a `Canvas`) returns
`ErrorCategory::Unsupported`, naming `VK_ERROR_NATIVE_WINDOW_IN_USE_KHR`. A swapchain the same
device destroyed on that window is taken over or released, as [part 1](11-presentation.md) states.

### Format, color space and transform

- A program states `Capabilities::sdrSwapchainFormat`, `RGBA8Unorm` there. A surface need not list
  `BGRA8Unorm`, the default of `SwapchainDesc::format`; the emulator's does not, and creation
  refuses it with an error that names the capability.
- `ColorSpace::SRGB` is the only color space: creation returns `ErrorCategory::Unsupported` for the
  others, whatever the surface lists.
- The swapchain asks for the identity pre-transform, so the compositor rotates the image and the
  consumer renders for the window as it is. Where the display is rotated against the panel, a
  surface may then report `VK_SUBOPTIMAL_KHR`, from `acquire` or `present`. It is a success: the
  swapchain is not created again. The consumer calls `Swapchain::resize` when the window's size
  changes.
- Composite alpha is opaque where the surface offers it, else the first it offers of
  pre-multiplied, post-multiplied and inherited. The emulator offers inherited alone, so the
  window's own format decides whether the image is blended. Screenshots of an image with an alpha of
  0 there: opaque in a `NativeActivity` as it comes, blended with what is behind it once the program
  gave the window an `RGBA_8888` format and a translucent theme. What a phone does is *unverified*,
  so a program that wants an opaque window writes an alpha of 1.

### Pause and lost surface

Android takes the window away whenever the program leaves the foreground, so this is every pause and
not an error. A program stops presenting and destroys the swapchain when Android reports the window
going, before it returns from that callback, and creates another when a window arrives.

The native swapchain and its surface may outlive `Device::destroy` where the GPU still has work on
them. A later `Device::beginFrame` releases them once that work has passed, or `destroyDevice` does,
or a new swapchain on the same window takes them over. Until then RojoRHI makes no other call on the
window, and the program may release its own reference to it. A test holds this on the emulator, with
the window released while the frame is pending.

A loss the program was not told of, as when the window's consumer goes under a running swapchain, is
a lost surface: `acquire` returns a null `Texture` until the caller destroys the swapchain and
creates another on a live window. A creation on the lost window returns an error. Seen on the
emulator with the `AImageReader` behind the window deleted, the loss found by `acquire`.

With the Khronos validation layer 1.4.363, a loss that a present wait or a present meets first draws
`VUID-vkWaitForPresent2KHR-None-10815` or `VUID-VkPresentInfoKHR-presentId2Supported-10822`, since
the layer asks the lost surface for capabilities it cannot answer. A build that enables the layer
ends there, as for every validation error. A program that destroys its swapchain in the callback, as
above, does not meet it.
