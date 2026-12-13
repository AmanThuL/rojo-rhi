#pragma once

#include <rojoRHI/RHI.h>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string_view>
#include <utility>

struct GLFWwindow;

namespace example {
#ifdef NDEBUG
    inline constexpr bool kValidation = false;
#else
    inline constexpr bool kValidation = true;
#endif

    template<class T> T check(rojoRHI::Result<T> result, std::string_view what)
    {
        if (!result)
        {
            std::fprintf(stderr, "%.*s failed: %s\n", int(what.size()), what.data(), result.error().message.c_str());
            std::exit(EXIT_FAILURE);
        }
        return *std::move(result);
    }

    // A GLFW window and the native surface a swapchain presents to: a CAMetalLayer on macOS, an HWND on Windows.
    class Window
    {
      public:
        Window(const char* title, uint32_t width, uint32_t height);
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        bool poll();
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
    };

    // Runs the frame loop: polls events, resizes the swapchain and calls `onResize` when the framebuffer size
    // changes, calls `beforeFrame` with the frame's extent, opens the frame with `Device::beginFrame`, acquires a
    // swapchain image, calls `recordFrame`, and closes the frame with `Device::endFrame`. `extent` is the size the
    // example created its resources with, used as the loop's first resize baseline. `beforeFrame` is for work that
    // must run with no device frame open, such as starting an ImGui frame.
    void runFrames(
        Window& window,
        rojoRHI::Device device,
        rojoRHI::Swapchain swapchain,
        rojoRHI::Extent2D extent,
        const std::function<void(rojoRHI::Extent2D)>& onResize,
        const std::function<void(rojoRHI::Texture image, rojoRHI::Extent2D extent)>& recordFrame,
        const std::function<void(rojoRHI::Extent2D extent)>& beforeFrame = {}
    );
} // namespace example
