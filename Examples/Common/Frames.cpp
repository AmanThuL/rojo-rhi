//----------------------------------------------------------------------------------------------------------------------
/// @file Frames.cpp
/// @brief Implements the examples' swapchain on a window and their frame loop, the same on every platform.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Example.h"

#include <chrono>
#include <thread>

namespace example {
    WindowSwapchain::WindowSwapchain(Window& window, rojoRHI::Device device, const rojoRHI::SwapchainDesc& desc, std::span<const rojoRHI::PresentMode> modes)
        : m_window(window), m_device(device), m_desc(desc)
    {
        // Most Android phones have no present waits, which the default needs. `Images` needs less, and changes nothing where the
        // device and the surface offer what the default needs.
        m_desc.latencyBound = rojoRHI::LatencyBound::Images;
        // The surface reports no present modes: one it cannot provide makes createSwapchain fail. The last is left to `create`,
        // which reports the failure.
        for (size_t i = 0; i < modes.size() && !m_swapchain; ++i)
        {
            m_desc.mode = modes[i];
            if (i + 1 < modes.size())
            {
                m_desc.nativeSurface = window.surface();
                const rojoRHI::Extent2D before = window.extent();
                if (rojoRHI::Result<rojoRHI::Swapchain> created = device.createSwapchain(m_desc))
                {
                    m_swapchain = *created;
                    madeSince(before);
                }
            }
        }
        if (!m_swapchain)
        {
            create();
        }
        window.onSurfaceGoing([this] { destroy(); });
    }

    WindowSwapchain::~WindowSwapchain()
    {
        m_window.onSurfaceGoing({});
    }

    void WindowSwapchain::create()
    {
        m_desc.nativeSurface = m_window.surface();
        const rojoRHI::Extent2D before = m_window.extent();
        m_swapchain = check(m_device.createSwapchain(m_desc), "createSwapchain");
        madeSince(before);
    }

    void WindowSwapchain::madeSince(rojoRHI::Extent2D before)
    {
        const rojoRHI::Extent2D after = m_window.extent();
        m_extent = before.width == after.width && before.height == after.height ? before : rojoRHI::Extent2D{};
        m_misses = 0;
    }

    rojoRHI::Swapchain& WindowSwapchain::current(rojoRHI::Extent2D size)
    {
        if (!m_swapchain)
        {
            create();
        }
        if (size.width != m_extent.width || size.height != m_extent.height)
        {
            // A swapchain that can give no image returns at once, so one that a resize did not bring back, on a lost surface
            // say, is retried a few times a second.
            if (m_misses > 2)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            m_swapchain->resize(size);
            m_extent = size;
        }
        return *m_swapchain;
    }

    rojoRHI::Texture WindowSwapchain::acquire()
    {
        const rojoRHI::Texture image = m_swapchain->acquire();
        if (image == rojoRHI::Texture{})
        {
            // After a timeout the next `acquire` can still give the image. Out of date or left with no images, a swapchain gives
            // none until it is resized, so `current` does that after the second null image in a row.
            if (++m_misses > 1)
            {
                m_extent = {};
            }
        }
        else
        {
            m_misses = 0;
        }
        return image;
    }

    void WindowSwapchain::destroy()
    {
        if (m_swapchain)
        {
            m_device.destroy(*m_swapchain);
            m_swapchain.reset();
        }
    }

    void runFrames(
        Window& window,
        rojoRHI::Device device,
        WindowSwapchain& swapchain,
        rojoRHI::Extent2D extent,
        const std::function<void(rojoRHI::Extent2D)>& onResize,
        const std::function<void(rojoRHI::Texture image, rojoRHI::Extent2D extent)>& recordFrame,
        const std::function<void(rojoRHI::Extent2D extent)>& beforeFrame
    )
    {
        while (window.poll())
        {
            const rojoRHI::Extent2D size = window.extent();
            if (size.width == 0 || size.height == 0)
            {
                continue;
            }
            swapchain.current(size);
            if (size.width != extent.width || size.height != extent.height)
            {
                if (onResize)
                {
                    onResize(size);
                }
                extent = size;
            }

            if (beforeFrame)
            {
                beforeFrame(extent);
            }

            device.beginFrame();
            const rojoRHI::Texture image = swapchain.acquire();
            if (image == rojoRHI::Texture{})
            {
                device.endFrame();
                continue;
            }

            recordFrame(image, extent);
            device.endFrame();
        }
    }
} // namespace example
