//----------------------------------------------------------------------------------------------------------------------
/// @file AndroidWindow.cpp
/// @brief Implements the examples' window over a NativeActivity, and runs an example's `main` from `android_main`.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Example.h"

#include <android/log.h>
#include <android_native_app_glue.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// An example's `main`, which the Android build renames (Examples/xmake.lua), since a program may not call `main`.
int exampleMain();

namespace example {
    namespace {
        // The activity `android_main` was started for, on the thread that runs it. Each activity has a thread of its own, and
        // one that is finishing can still be there when the next starts in the same process.
        thread_local android_app* g_app = nullptr;
        thread_local bool g_closing = false;
        thread_local std::chrono::steady_clock::time_point g_start;

        // Android discards standard output and error. Bionic lets a program replace both streams, so each line goes to logcat,
        // tagged `rojorhi`, as it is written: RojoRHI's messages too, the last one before a failed check aborts.
        std::FILE* logcatStream(int priority)
        {
            std::FILE* stream = funopen(
                reinterpret_cast<void*>(intptr_t(priority)),
                nullptr,
                [](void* cookie, const char* text, int size) {
                    __android_log_print(int(reinterpret_cast<intptr_t>(cookie)), "rojorhi", "%.*s", size, text);
                    return size;
                },
                nullptr,
                nullptr
            );
            std::setvbuf(stream, nullptr, _IOLBF, 4000);
            return stream;
        }

        // Runs what the next event asks for, waiting up to `timeoutMs` for one (-1 for as long as it takes). False when
        // there was none.
        bool processEvent(int timeoutMs)
        {
            android_poll_source* source = nullptr;
            if (ALooper_pollOnce(timeoutMs, nullptr, nullptr, reinterpret_cast<void**>(&source)) < 0)
            {
                return false;
            }
            if (source != nullptr)
            {
                source->process(source->app, source);
            }
            return true;
        }

        // Ends the activity and answers the system until it is destroyed: Android's main thread waits for this one to answer
        // each lifecycle call.
        void finishActivity()
        {
            if (!g_app->destroyRequested)
            {
                ANativeActivity_finish(g_app->activity);
            }
            while (!g_app->destroyRequested)
            {
                processEvent(-1);
            }
        }
    } // namespace

    void exitFailure()
    {
        finishActivity();
        // The system's own threads run on, so nothing they may still use is destroyed.
        std::_Exit(EXIT_FAILURE);
    }

    // The manifest names the activity and the system sizes its window, so the title and size go unused.
    Window::Window(const char*, uint32_t, uint32_t)
    {
        g_closing = false;
        g_start = std::chrono::steady_clock::now();
        g_app->userData = this;
        g_app->onAppCmd = [](android_app* app, int32_t command) {
            Window& window = *static_cast<Window*>(app->userData);
            if (command == APP_CMD_INIT_WINDOW)
            {
                window.m_surface = app->window;
                std::printf("window: a surface of %ux%u arrived\n", window.extent().width, window.extent().height);
            }
            else if (command == APP_CMD_TERM_WINDOW && window.m_surface != nullptr)
            {
                // The system has the window back as soon as this returns.
                if (window.m_surfaceGoing)
                {
                    window.m_surfaceGoing();
                }
                window.m_surface = nullptr;
                std::printf("window: the surface is gone\n");
            }
        };
        // Escape ends the program, as on a desktop.
        g_app->onInputEvent = [](android_app*, AInputEvent* event) -> int32_t {
            if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_KEY || AKeyEvent_getKeyCode(event) != AKEYCODE_ESCAPE)
            {
                return 0;
            }
            g_closing = true;
            return 1;
        };
    }

    Window::~Window()
    {
        g_app->onAppCmd = nullptr;
        g_app->onInputEvent = nullptr;
        g_app->userData = nullptr;
    }

    bool Window::poll()
    {
        while (!g_app->destroyRequested && !g_closing)
        {
            // Waits only while there is nothing to draw to.
            if (!processEvent(m_surface != nullptr ? 0 : -1) && m_surface != nullptr)
            {
                return true;
            }
        }
        return false;
    }

    void Window::requestClose()
    {
        g_closing = true;
    }

    rojoRHI::Extent2D Window::extent() const
    {
        ANativeWindow* window = static_cast<ANativeWindow*>(m_surface);
        if (window == nullptr)
        {
            return {};
        }
        return { uint32_t(std::max(ANativeWindow_getWidth(window), 0)), uint32_t(std::max(ANativeWindow_getHeight(window), 0)) };
    }

    double Window::time() const
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    }
} // namespace example

void android_main(android_app* app)
{
    // Once a process, which can outlive an activity and come here again.
    [[maybe_unused]] static const bool redirected = [] {
        stdout = example::logcatStream(ANDROID_LOG_INFO);
        stderr = example::logcatStream(ANDROID_LOG_ERROR);
        return true;
    }();
    example::g_app = app;
    const int result = exampleMain();
    std::printf("main returned %d\n", result);
    example::finishActivity();
}
