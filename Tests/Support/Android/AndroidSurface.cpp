//----------------------------------------------------------------------------------------------------------------------
/// @file AndroidSurface.cpp
/// @brief Provides shared windows for presentation tests on Android, each the producer end of an `AImageReader`.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/Android/ReaderWindow.h"
#include "Support/Backend.h"

#if defined(ROJORHI_TEST_BACKEND_VULKAN)
#include "TestSeams.h"
#endif

#include <catch2/catch_test_macros.hpp>

#include <android/hardware_buffer.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace rojoRHI::test {
    namespace {
        constexpr uint32_t kSurfaceCount = 8;
        constexpr int32_t kSurfaceSize = 256;
    } // namespace

    void ReaderWindow::dropImages(void* self, AImageReader* reader)
    {
        ReaderWindow& window = *static_cast<ReaderWindow*>(self);
        const std::lock_guard lock(window.m_dropping);
        AImage* image = nullptr;
        while (!window.m_closing && AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK)
        {
            std::this_thread::sleep_for(window.m_held);
            AImage_delete(image);
        }
    }

    ReaderWindow::ReaderWindow(std::chrono::milliseconds held) : m_held(held)
    {
        // One image at the consumer at a time, the fewest a reader holds.
        const media_status_t made =
            AImageReader_newWithUsage(kSurfaceSize, kSurfaceSize, AIMAGE_FORMAT_RGBA_8888, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 1, &m_reader);
        if (made != AMEDIA_OK)
        {
            FAIL("AImageReader_newWithUsage for a test surface failed with status " << static_cast<int>(made));
        }
        AImageReader_ImageListener listener{ this, dropImages };
        media_status_t ready = AImageReader_setImageListener(m_reader, &listener);
        if (ready == AMEDIA_OK)
        {
            ready = AImageReader_getWindow(m_reader, &m_window);
        }
        if (ready != AMEDIA_OK)
        {
            AImageReader_delete(m_reader);
            FAIL("the AImageReader of a test surface gave no window, with status " << static_cast<int>(ready));
        }
        // The reader owns the window, and this reference keeps it past the reader.
        ANativeWindow_acquire(m_window);
    }

    ReaderWindow::~ReaderWindow()
    {
        loseConsumer();
        ANativeWindow_release(m_window);
    }

    void ReaderWindow::loseConsumer()
    {
        if (m_reader != nullptr)
        {
            // The deletion waits for the listener's thread while it holds the reader's lock, which taking an image needs too.
            // So the listener takes none from here on.
            {
                const std::lock_guard lock(m_dropping);
                m_closing = true;
            }
            AImageReader_delete(m_reader);
            m_reader = nullptr;
        }
    }

    // Each surface is a reader's window of 256 x 256, the extent a new swapchain takes, created on first use and alive
    // for the process.
    void* surface(uint32_t index)
    {
#if defined(ROJORHI_TEST_BACKEND_VULKAN)
        if (vulkan::sharedQueuesForced())
        {
            SKIP("Vulkan presentation needs a second queue in the graphics queue family, which has one");
        }
#endif
        if (index >= kSurfaceCount)
        {
            FAIL("the Android test support has surfaces 0 to 7, and the case asked for surface " << index);
        }
        static std::mutex mutex;
        // Never destroyed: the process ends with them, whatever still draws to one.
        static std::array<ReaderWindow*, kSurfaceCount> windows = {};
        const std::lock_guard lock(mutex);
        if (windows[index] == nullptr)
        {
            windows[index] = std::make_unique<ReaderWindow>().release();
        }
        return windows[index]->window();
    }
} // namespace rojoRHI::test
