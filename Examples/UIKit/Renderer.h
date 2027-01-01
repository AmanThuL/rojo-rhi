//----------------------------------------------------------------------------------------------------------------------
/// @file Renderer.h
/// @brief Declares the self-contained UIKit triangle renderer on RojoRHI's public interface.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstdint>
#include <optional>
#include <string>

namespace uikitExample {
    struct CreateFailure
    {
        std::string stage;
        rojoRHI::ErrorCategory category = rojoRHI::ErrorCategory::Unsupported;
        std::string message;
    };

    const char* errorCategoryName(rojoRHI::ErrorCategory category) noexcept;

    class TriangleRenderer
    {
      public:
        TriangleRenderer() = default;
        ~TriangleRenderer();

        TriangleRenderer(const TriangleRenderer&) = delete;
        TriangleRenderer& operator=(const TriangleRenderer&) = delete;
        TriangleRenderer(TriangleRenderer&&) = delete;
        TriangleRenderer& operator=(TriangleRenderer&&) = delete;

        // Creates the device, library, pipeline, drain fence and swapchain for `metalLayer`.
        // Returns the refusal without terminating; on failure nothing remains owned.
        // The caller sets `metalLayer`'s drawableSize to `initialExtent` before calling this.
        std::optional<CreateFailure> create(void* metalLayer, rojoRHI::Extent2D initialExtent);

        // Records and presents one frame at `extent`. No-op before create succeeds, after destroy, or at zero extent.
        void drawFrame(double timeSeconds, rojoRHI::Extent2D extent) noexcept;

        // Blocks until earlier graphics-queue submissions finish. Call outside a frame before backgrounding.
        void drain() noexcept;

        // Destroys every owned object and the device. Safe to call more than once.
        void destroy() noexcept;

        const std::string& adapterDescription() const noexcept
        {
            return m_adapterDescription;
        }

      private:
        rojoRHI::Device m_device;
        rojoRHI::Queue m_graphics;
        rojoRHI::ShaderLibrary m_library;
        rojoRHI::Pipeline m_pipeline;
        rojoRHI::Swapchain m_swapchain;
        rojoRHI::Fence m_drainFence;
        uint64_t m_drainValue = 0;
        rojoRHI::Extent2D m_swapchainExtent;
        std::string m_adapterDescription;
        bool m_hasDevice = false;
        bool m_hasSwapchain = false;
        bool m_ready = false;
        bool m_acquireMissed = false;
    };
} // namespace uikitExample
