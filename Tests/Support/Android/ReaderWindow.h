//----------------------------------------------------------------------------------------------------------------------
/// @file ReaderWindow.h
/// @brief Declares an Android window with no activity behind it: the producer end of an `AImageReader`.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <android/native_window.h>
#include <media/NdkImageReader.h>

#include <chrono>
#include <mutex>

namespace rojoRHI::test {
    // A 256 x 256 `ANativeWindow` that a test binary run from `adb shell` can present to. The reader's listener takes each
    // presented image and drops it, as a compositor that shows every image would.
    class ReaderWindow
    {
      public:
        // Fails the running case when the reader cannot be made. The listener holds each image for `held` before it drops it, as
        // a compositor that shows one image each vertical blank would.
        explicit ReaderWindow(std::chrono::milliseconds held = {});
        ~ReaderWindow();

        ReaderWindow(const ReaderWindow&) = delete;
        ReaderWindow& operator=(const ReaderWindow&) = delete;

        ANativeWindow* window() const
        {
            return m_window;
        }

        // Deletes the reader, the window's consumer, so a surface on the window is lost. The window object lives until
        // this one goes: chapter 11 has the native surface outlive its swapchain.
        void loseConsumer();

      private:
        // Runs on a thread of the reader's own, once for an image the producer queues.
        static void dropImages(void* self, AImageReader* reader);

        AImageReader* m_reader = nullptr;
        ANativeWindow* m_window = nullptr;
        std::chrono::milliseconds m_held;
        std::mutex m_dropping; // Held while the listener takes images.
        bool m_closing = false;
    };
} // namespace rojoRHI::test
