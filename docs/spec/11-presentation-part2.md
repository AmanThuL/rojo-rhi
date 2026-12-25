# 11. Presentation (part 2)

**Status**: Accepted
**API version**: 1.4.0
**Entries**: none

This part states what presentation on Android adds to [part 1](11-presentation.md), which holds the
entries and their valid usage. Notation and cost classes follow [conventions](00-conventions.md).

## Android

Vulkan presents on Android from 1.4.0. Android is not a supported platform
([conventions](00-conventions.md)): what is marked as seen here was seen on the Android emulator's
Vulkan driver. On one phone chip, a Samsung Exynos 2400e, the tests have presented without the
validation layer, and one example app has drawn under it. Neither is acceptance.

### Present waits

Creating a swapchain needs present waits, as on Windows: `VK_KHR_present_id2`,
`VK_KHR_present_wait2` and `VK_KHR_swapchain_maintenance1`, with a surface that reports the two
present capabilities. **Most phones do not report present waits**: 51 of 252 devices on Vulkan 1.3
or 1.4 do, in vulkan.gpuinfo.org's Android reports on vendor drivers since 2026-06-01. On the others
`Device::createSwapchain` returns `ErrorCategory::Unsupported`, naming what is missing, until a
later release.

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
