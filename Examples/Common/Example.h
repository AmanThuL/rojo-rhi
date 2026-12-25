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

    // The window an example draws to and the native surface a swapchain presents to: a GLFW window with a CAMetalLayer on
    // macOS or an HWND on Windows (Example.cpp), and a NativeActivity's ANativeWindow on Android (Android/AndroidWindow.cpp).
    class Window
    {
      public:
        Window(const char* title, uint32_t width, uint32_t height);
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        // Handles the system's events; false once the program is to end. While there is no surface, on Android from a pause to
        // the resume, it waits inside, so `surface()` is there after a true return.
        bool poll();
        // Android takes the surface away on every pause. `release` then runs from inside `poll`, before the system gets the
        // window back: it destroys the swapchain on it. A desktop keeps one surface for the window's life and never calls it.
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
