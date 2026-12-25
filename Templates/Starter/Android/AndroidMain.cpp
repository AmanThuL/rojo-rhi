// Runs the starter's `main` in an Android app: a NativeActivity with no window of its own to draw to. The CMake build
// renames `main`, since a program may not call it. Delete this file and Android/ if you do not want the app.
#include <android/log.h>
#include <android_native_app_glue.h>

#include <cstdint>
#include <cstdio>

int starterMain();

namespace {
    // Android discards standard output and error. Bionic lets a program replace both streams, so each line goes to
    // logcat, tagged `rojorhi`, as it is written.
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
} // namespace

void android_main(android_app* app)
{
    // Once a process, which can outlive an activity and come here again.
    [[maybe_unused]] static const bool redirected = [] {
        stdout = logcatStream(ANDROID_LOG_INFO);
        stderr = logcatStream(ANDROID_LOG_ERROR);
        return true;
    }();
    const int result = starterMain();
    std::fflush(stderr); // Text with no newline at its end is still in the stream.
    std::printf("main returned %d\n", result);

    // The activity ends before this returns: Android's main thread waits for this one to answer each lifecycle call.
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested)
    {
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0 && source != nullptr)
        {
            source->process(app, source);
        }
    }
}
