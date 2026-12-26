#pragma once

#include <rojoRHI/RHI.h>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

struct GLFWwindow;

namespace example {
#ifdef NDEBUG
    inline constexpr bool kValidation = false;
#else
    inline constexpr bool kValidation = true;
#endif

#if defined(__ANDROID__)
    // Ends the activity, then the process: Android starts a process that ends under its activity again, and again.
    [[noreturn]] void exitFailure();
#else
    [[noreturn]] inline void exitFailure()
    {
        std::exit(EXIT_FAILURE);
    }
#endif

    template<class T> T check(rojoRHI::Result<T> result, std::string_view what)
    {
        if (!result)
        {
            std::fprintf(stderr, "%.*s failed: %s\n", int(what.size()), what.data(), result.error().message.c_str());
            exitFailure();
        }
        return *std::move(result);
    }

    // Whether an indirect draw can take its count from the GPU, as every desktop floor requires and Vulkan on the Android floor
    // may not. Without it the caller zeroes its `records` before the cull and draws them all, since a zero record draws
    // nothing. Where one draw cannot take that many, it destroys `device` and ends the program.
    inline bool indirectCount(rojoRHI::Device device, uint32_t records)
    {
        const rojoRHI::Capabilities& caps = device.capabilities();
        if (caps.limits.maxDrawIndirectCount < records)
        {
            std::fprintf(stderr, "this device cannot draw %u records indirectly\n", records);
            destroyDevice(device);
            exitFailure();
        }
        return caps.indirectDrawCount;
    }

    // The window an example draws to and the native surface a swapchain presents to: a GLFW window with a CAMetalLayer on
    // macOS or an HWND on Windows (Example.cpp), and a NativeActivity's ANativeWindow on Android (Android/AndroidWindow.cpp).
    class Window
    {
      public:
        // On Android it returns once the first surface has arrived, so `surface()` and `extent()` are there for the setup, as
        // on a desktop. An activity closed before then ends the process.
        Window(const char* title, uint32_t width, uint32_t height);
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        // Handles the system's events; false once the program is to end. While there is no surface, on Android from a pause to
        // the resume, it waits inside, so `surface()` is there after a true return.
        bool poll();
        // Android takes the surface away on every pause. `release` then runs before the system gets the window back, to destroy
        // the swapchain on it: from inside `poll`, from the Overlay's setup or from `exitFailure`, which handle events too. A
        // desktop keeps one surface for the window's life and never calls it.
        void onSurfaceGoing(std::function<void()> release)
        {
            m_surfaceGoing = std::move(release);
        }
        // Ends the loop at the next `poll`, as closing the window does.
        void requestClose();
        GLFWwindow* handle() const
        {
            return m_window;
        }
        void* surface() const
        {
            return m_surface;
        }
        rojoRHI::Extent2D extent() const;
        double time() const;

      private:
        GLFWwindow* m_window = nullptr;
        void* m_surface = nullptr;
        std::function<void()> m_surfaceGoing;
    };

    // An example's swapchain on a window's surface. Android takes the surface away on every pause: the swapchain goes before
    // the system has the window back, and `current` makes one on the next surface from the same desc. A desktop keeps the first.
    // Only this class resizes it.
    class WindowSwapchain
    {
      public:
        // `desc.nativeSurface` is taken from the window, `desc.latencyBound` is always `Images`, and `desc.label` must outlive
        // this object. A non-empty `modes` is tried in order in place of `desc.mode`, and the first `createSwapchain` accepts is kept.
        WindowSwapchain(Window& window, rojoRHI::Device device, const rojoRHI::SwapchainDesc& desc, std::span<const rojoRHI::PresentMode> modes = {});

        ~WindowSwapchain();

        WindowSwapchain(const WindowSwapchain&) = delete;
        WindowSwapchain& operator=(const WindowSwapchain&) = delete;

        // The swapchain for a frame of `size`, the extent the caller read after `poll`, which is not zero. Called with no frame
        // open: it makes the swapchain again where the surface went, and resizes it where its images are not of that size or
        // the last two `acquire`s returned none. Android may rotate the surface during an example's setup, or during a creation,
        // which would leave a render area larger than the image.
        rojoRHI::Swapchain& current(rojoRHI::Extent2D size);
        // `Swapchain::acquire`, inside the frame. After a null image the caller ends the frame and calls `current` again.
        rojoRHI::Texture acquire();
        // The swapchain `current` returned, for the rest of that frame.
        rojoRHI::Swapchain get() const
        {
            return *m_swapchain;
        }
        rojoRHI::PresentMode mode() const
        {
            return m_desc.mode;
        }
        // Call before destroyDevice.
        void destroy();

      private:
        void create();
        void madeSince(rojoRHI::Extent2D before);

        Window& m_window;
        rojoRHI::Device m_device;
        rojoRHI::SwapchainDesc m_desc;
        std::optional<rojoRHI::Swapchain> m_swapchain;
        // The size of the swapchain's images; zero where a resize is due.
        rojoRHI::Extent2D m_extent;
        // The null images `acquire` returned in a row.
        uint32_t m_misses = 0;
    };

    // Runs the frame loop: polls events, has the swapchain follow the framebuffer size and calls `onResize` when that
    // changes, calls `beforeFrame` with the frame's extent, opens the frame with `Device::beginFrame`, acquires a
    // swapchain image, calls `recordFrame`, and closes the frame with `Device::endFrame`. `extent` is the size the
    // example created its resources with, used as the loop's first resize baseline. `beforeFrame` is for work that
    // must run with no device frame open, such as starting an ImGui frame.
    void runFrames(
        Window& window,
        rojoRHI::Device device,
        WindowSwapchain& swapchain,
        rojoRHI::Extent2D extent,
        const std::function<void(rojoRHI::Extent2D)>& onResize,
        const std::function<void(rojoRHI::Texture image, rojoRHI::Extent2D extent)>& recordFrame,
        const std::function<void(rojoRHI::Extent2D extent)>& beforeFrame = {}
    );
} // namespace example
