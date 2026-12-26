//----------------------------------------------------------------------------------------------------------------------
/// @file AndroidWindow.cpp
/// @brief Implements the examples' window over a NativeActivity, and runs an example's `main` from `android_main`.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Example.h"
#include "Common/Overlay.h"

#include <android/configuration.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <imgui.h>
#include <imgui_impl_android.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

// An example's `main`, which the Android build renames (Examples/xmake.lua), since a program may not call `main`. An example
// defines one of the two, and the other is null.
[[gnu::weak]] int exampleMain();
[[gnu::weak]] int exampleMain(int argc, char** argv);

namespace example {
    namespace {
        // The activity `android_main` was started for, on the thread that runs it. Each activity has a thread of its own, and
        // one that is finishing can still be there when the next starts in the same process.
        thread_local android_app* g_app = nullptr;
        thread_local bool g_closing = false;
        thread_local std::chrono::steady_clock::time_point g_start;
        // Whether this thread's activity holds Dear ImGui.
        thread_local bool g_overlay = false;
        // Dear ImGui and RojoRHI's adapter each keep one state for the whole process. An activity that is finishing can still be
        // drawing when the next one, on its own thread, sets up its overlay, so only one activity holds them at a time.
        std::mutex g_imguiMutex;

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
        // Handles events until `window` has a surface. An activity destroyed or closed first ends the process, as `exitFailure`
        // does, though nothing failed.
        void waitForSurface(const Window& window)
        {
            while (window.surface() == nullptr)
            {
                if (g_app->destroyRequested || g_closing)
                {
                    std::printf("window: closed before a surface arrived\n");
                    finishActivity();
                    std::_Exit(EXIT_SUCCESS);
                }
                processEvent(-1);
            }
        }

        // The words of the intent's string extra `args`, as in `am start ... --es args "--vertex"`.
        std::vector<std::string> intentArguments(ANativeActivity* activity)
        {
            JNIEnv* env = nullptr;
            if (activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
            {
                return {};
            }
            // `clazz` is the activity object, despite its name.
            const jmethodID getIntent = env->GetMethodID(env->GetObjectClass(activity->clazz), "getIntent", "()Landroid/content/Intent;");
            const jobject intent = env->CallObjectMethod(activity->clazz, getIntent);
            std::string text;
            if (intent != nullptr)
            {
                const jmethodID getStringExtra = env->GetMethodID(env->GetObjectClass(intent), "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;");
                const auto value = static_cast<jstring>(env->CallObjectMethod(intent, getStringExtra, env->NewStringUTF("args")));
                if (value != nullptr)
                {
                    if (const char* chars = env->GetStringUTFChars(value, nullptr))
                    {
                        text = chars;
                        env->ReleaseStringUTFChars(value, chars);
                    }
                }
            }
            activity->vm->DetachCurrentThread();

            std::istringstream stream(text);
            std::vector<std::string> words;
            for (std::string word; stream >> word;)
            {
                words.push_back(word);
            }
            return words;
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
                // The backend keeps the window it was given, and each surface is a new one.
                if (g_overlay)
                {
                    ImGui_ImplAndroid_Init(app->window);
                }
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
        // Escape ends the program, as on a desktop; everything else is the overlay's where there is one.
        g_app->onInputEvent = [](android_app*, AInputEvent* event) -> int32_t {
            if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY && AKeyEvent_getKeyCode(event) == AKEYCODE_ESCAPE)
            {
                g_closing = true;
                return 1;
            }
            return g_overlay ? ImGui_ImplAndroid_HandleInputEvent(event) : 0;
        };
        waitForSurface(*this);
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

    ImGuiContext* createOverlayContext(Window& window)
    {
        // Events are answered while waiting: the activity that holds ImGui may be waiting for Android's main thread, which may
        // be waiting for this one. The surface can go meanwhile, and the lock is taken only while there is one, so that no
        // activity waits for a surface, or ends the process, while it holds it.
        for (;;)
        {
            waitForSurface(window);
            if (g_imguiMutex.try_lock())
            {
                break;
            }
            processEvent(10);
        }

        IMGUI_CHECKVERSION();
        ImGuiContext* context = ImGui::CreateContext();
        // Sizes are in density-independent pixels, so text reads the same on every screen.
        // A configuration that names no density is not scaled.
        const int32_t density = AConfiguration_getDensity(g_app->config);
        const bool named = density != ACONFIGURATION_DENSITY_DEFAULT && density != ACONFIGURATION_DENSITY_ANY && density != ACONFIGURATION_DENSITY_NONE;
        const float scale = named ? float(density) / float(ACONFIGURATION_DENSITY_MEDIUM) : 1.0f;
        ImGui::GetStyle().ScaleAllSizes(scale);
        ImGui::GetStyle().FontScaleDpi = scale;
        ImGui_ImplAndroid_Init(g_app->window);
        g_overlay = true;
        return context;
    }

    void newOverlayPlatformFrame()
    {
        ImGui_ImplAndroid_NewFrame();
    }

    void destroyOverlayContext(ImGuiContext* context)
    {
        g_overlay = false;
        ImGui_ImplAndroid_Shutdown();
        ImGui::DestroyContext(context);
        g_imguiMutex.unlock();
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
    std::vector<std::string> arguments = example::intentArguments(app->activity);
    arguments.insert(arguments.begin(), "example");
    std::vector<char*> argv;
    for (std::string& argument : arguments)
    {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    int (*const withArguments)(int, char**) = &exampleMain;
    int (*const withoutArguments)() = &exampleMain;
    const int result = withArguments != nullptr ? withArguments(int(arguments.size()), argv.data()) : withoutArguments();
    std::printf("main returned %d\n", result);
    example::finishActivity();
}
