//----------------------------------------------------------------------------------------------------------------------
/// @file Backend.h
/// @brief Declares what the tests need from the compiled backend: its library blobs, native surfaces and whether it runs on a GPU.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace rojoRHI::test {
    // Entries vsMain, fsMain, tsMain, msMain, msLinesMain, csMain and vsPointsMain, read from the packaged `Shaders/Standard`
    // file beside the test binary in the backend's library format (`Standard.nulllib` on Null).
    std::vector<std::byte> standardLibrary();

    std::vector<std::byte> libraryStampedWith(uint32_t abi);

    // Well-formed for another backend; the compiled backend must refuse it with `DriverFailure`.
    std::vector<std::byte> foreignLibrary();

    // `name` is a file of `Shaders/Tests/` without its extension, read in the compiled backend's format from beside the test
    // binary. Fails the running case when the file is missing or empty.
    std::vector<std::byte> shaderLibraryFile(std::string_view name);

    // The library `name` as release `release` packaged it, kept in the source tree as `Tests/Fixtures/<release>/<name>` in the
    // compiled backend's format. Empty where the backend keeps none (Metal 4, Vulkan); where it keeps them, a missing one
    // fails the case.
    std::vector<std::byte> releasedLibraryFile(std::string_view release, std::string_view name);

    // Distinct for each `index` below 8 and alive for the process.
    void* surface(uint32_t index = 0);

    // Reads an acquired image before present, from the native texture where there is one.
    Extent2D swapchainImageExtent(Device device, Texture image);

    // Reads the native swapchain extent where the test backend exposes one.
    std::optional<Extent2D> nativeSwapchainExtent(Swapchain swapchain);

    bool runsOnGpu();

    // True where creating a Tex1D or Tex1DArray texture with `TextureUsage::RenderTarget` fails with `Unsupported` (Metal 4, whose
    // render pass has no attachment of a 1D type); false where it succeeds, so a pass can draw into it.
    bool refusesOneDimensionalRenderTargets();

    // True where `Device::wait` blocks until its value or its timeout; false on Null, whose work completes at submission.
    bool hostWaitsBlock();

    // True on a Vulkan `sets` build, where a memory block has the one native buffer and a buffer is a range of it, so
    // creating one makes a native object only when it takes a new memory object.
    bool buffersAreBlockRanges();

    // True where chapter 11 lets `Device::createSwapchain` refuse a color space the surface or display does not present
    // (D3D12 after `CheckColorSpaceSupport`, Vulkan from the surface's formats). False where every `ColorSpace` must be
    // created (Null, Metal 4).
    bool colorSpaceMayBeRefused(Device device, void* surface, Format format, ColorSpace colorSpace);

    // True where chapter 11 lets swapchain creation refuse a non-Fifo mode unavailable on the surface or display.
    bool presentModeMayBeRefused(Device device, void* surface, PresentMode mode);

    // True when the requested image count exceeds the surface's maximum.
    bool imageCountMayBeRefused(Device device, void* surface, uint32_t imageCount);

    // True when the requested extent is outside the surface's Fifo bounds. With stretch scaling, each concrete scaled
    // endpoint applies independently. Without stretch, the unscaled bounds apply.
    bool resizeExtentMayBeRefused(Device device, Swapchain swapchain, Extent2D extent);

    // Why the runtime ends the process at the clear of a texture that an earlier barrier in the same list moved to a layout
    // other than `CopyDst`, before the tracker judges the list at submission; empty when it lets the tracker judge it. A
    // death case that records such a clear skips with the reason.
    std::string_view misplacedClearEndsRecording();

    // Why the device never completes a submitted upscale, or empty when it completes one: a case that submits an upscale
    // skips with the reason.
    std::string_view upscalesNeverComplete();

    // Why the device is known to fuse a precise file's multiply and add, or empty when it is not: the precision case then
    // accepts the fused result as well as the exact one, and skips with the reason on the fused one.
    std::string_view fusesPreciseArithmetic();

    // Why the backend does not implement `format` yet, or empty when it does: a case that tests or iterates over `format`
    // skips with the reason.
    std::string_view formatPending(Format format);
} // namespace rojoRHI::test
