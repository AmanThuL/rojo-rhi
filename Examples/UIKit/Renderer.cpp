//----------------------------------------------------------------------------------------------------------------------
/// @file Renderer.cpp
/// @brief Implements the self-contained UIKit triangle renderer on RojoRHI's public interface.
//----------------------------------------------------------------------------------------------------------------------

#include "Renderer.h"

#include "Shaders.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <utility>

using namespace rojoRHI;

namespace {
#ifdef NDEBUG
    constexpr bool kValidation = false;
#else
    constexpr bool kValidation = true;
#endif

    struct Vertex
    {
        float position[4];
        float color[4];
    };

    constexpr std::array kVertices{
        Vertex{ { 0.0f, 0.7f, 0.0f, 1.0f }, { 1.0f, 0.3f, 0.2f, 1.0f } },
        Vertex{ { -0.6f, -0.45f, 0.0f, 1.0f }, { 0.2f, 1.0f, 0.4f, 1.0f } },
        Vertex{ { 0.6f, -0.45f, 0.0f, 1.0f }, { 0.3f, 0.4f, 1.0f, 1.0f } },
    };

    uikitExample::CreateFailure makeFailure(const char* stage, const Error& error)
    {
        return { stage, error.category, error.message };
    }
} // namespace

// Matches TriangleRoot in 02_Triangle/Triangle.slang. There is no vertex layout: the shader pulls vertices through
// `vertices`, an address into the frame's upload memory.
struct TriangleRoot
{
    Addr vertices;
    float angle;
    float aspect;
};

// The build checks TriangleRoot against the shader's layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

namespace uikitExample {
    const char* errorCategoryName(ErrorCategory category) noexcept
    {
        switch (category)
        {
        case ErrorCategory::Unsupported: return "Unsupported";
        case ErrorCategory::OutOfMemory: return "OutOfMemory";
        case ErrorCategory::DriverFailure: return "DriverFailure";
        case ErrorCategory::ShaderAbiMismatch: return "ShaderAbiMismatch";
        }
        return "Unknown";
    }

    TriangleRenderer::~TriangleRenderer()
    {
        destroy();
    }

    std::optional<CreateFailure> TriangleRenderer::create(void* metalLayer, Extent2D initialExtent)
    {
        destroy();

        // pipelineCacheData is false because this example never persists a pipeline archive.
        Result<Device> deviceResult = createDevice({ .validation = kValidation, .label = "uikit.triangle", .pipelineCacheData = false });
        if (!deviceResult)
        {
            return makeFailure("createDevice", deviceResult.error());
        }
        m_device = *deviceResult;
        m_hasDevice = true;
        m_graphics = m_device.queue(QueueType::Graphics);

        const Capabilities& caps = m_device.capabilities();
        m_adapterDescription.assign(caps.adapterName);
        if (!caps.floorName.empty())
        {
            m_adapterDescription += " (";
            m_adapterDescription += caps.floorName;
            m_adapterDescription += ")";
        }

        const Format swapchainFormat = caps.sdrSwapchainFormat;
        Result<ShaderLibrary> libraryResult = m_device.loadShaderLibrary(embedded::kTriangleLibrary, "uikit.triangle");
        if (!libraryResult)
        {
            CreateFailure failure = makeFailure("loadShaderLibrary", libraryResult.error());
            destroy();
            return failure;
        }
        m_library = *libraryResult;

        const std::array colors{ ColorTarget{ .format = swapchainFormat } };
        Result<Pipeline> pipelineResult = m_device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { m_library, "triangleVertex" }, .fragment = { m_library, "triangleFragment" }, .colors = colors, .label = "uikit.triangle" }
        );
        if (!pipelineResult)
        {
            CreateFailure failure = makeFailure("createPipeline", pipelineResult.error());
            destroy();
            return failure;
        }
        m_pipeline = *pipelineResult;

        Result<Fence> fenceResult = m_device.createFence(0, "uikit.drain");
        if (!fenceResult)
        {
            CreateFailure failure = makeFailure("createFence", fenceResult.error());
            destroy();
            return failure;
        }
        m_drainFence = *fenceResult;

        // iOS layers accept PresentMode::Fifo and ColorSpace::SRGB with Capabilities::sdrSwapchainFormat.
        Result<Swapchain> swapchainResult = m_device.createSwapchain(
            SwapchainDesc{ .nativeSurface = metalLayer,
                           .format = swapchainFormat,
                           .colorSpace = ColorSpace::SRGB,
                           .imageCount = 3,
                           .mode = PresentMode::Fifo,
                           .maxLatency = 2,
                           .label = "uikit.triangle" }
        );
        if (!swapchainResult)
        {
            CreateFailure failure = makeFailure("createSwapchain", swapchainResult.error());
            destroy();
            return failure;
        }
        m_swapchain = *swapchainResult;
        m_hasSwapchain = true;
        m_swapchainExtent = initialExtent;
        m_ready = true;
        return std::nullopt;
    }

    void TriangleRenderer::drawFrame(double timeSeconds, Extent2D extent) noexcept
    {
        if (!m_ready || extent.width == 0 || extent.height == 0)
        {
            return;
        }

        // Resizing waits for earlier frames using the swapchain images and must happen outside beginFrame/endFrame.
        if (extent.width != m_swapchainExtent.width || extent.height != m_swapchainExtent.height)
        {
            m_swapchain.resize(extent);
            m_swapchainExtent = extent;
        }

        // A slot's command lists and upload memory are reused, so this waits for the frame that last used them.
        m_device.beginFrame();
        const Texture image = m_swapchain.acquire();
        // No image; the open frame must still be closed without presenting.
        if (image == Texture{})
        {
            if (!m_acquireMissed)
            {
                m_acquireMissed = true;
                std::fprintf(stderr, "rojorhi-uikit: acquire returned no image\n");
                std::fflush(stderr);
            }
            m_device.endFrame();
            return;
        }
        m_acquireMissed = false;

        CommandList list = m_device.acquireCommandList(QueueType::Graphics, "frame");
        // Barriers are invalid inside a render pass, so the image takes its attachment layout first. Undefined
        // discards the old contents, which the clear replaces anyway.
        const std::array toRender{ TextureBarrier{ .texture = image,
                                                   .dstStage = Stage::ColorAttachment,
                                                   .dstAccess = Access::ColorAttachmentWrite,
                                                   .oldLayout = Layout::Undefined,
                                                   .newLayout = Layout::ColorAttachment } };
        list.barrier({}, {}, toRender);

        const std::array attachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .clear = { 0.02f, 0.02f, 0.03f, 1.0f } } };
        list.beginRenderPass({ .colors = attachments, .area = { 0, 0, extent.width, extent.height }, .label = "triangle" });
        list.setPipeline(m_pipeline);
        list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
        list.setScissor({ 0, 0, extent.width, extent.height });
        // The vertices are uploaded every frame, because an uploadFrameData address is valid only in the frame that made it.
        list.pushRoot(
            TriangleRoot{ .vertices = list.uploadFrameData(std::as_bytes(std::span(kVertices))),
                          .angle = float(timeSeconds),
                          .aspect = float(extent.width) / float(extent.height) }
        );
        list.draw(3);
        list.endRenderPass();

        // present takes the image in Layout::Present, ordered after the pass's color writes.
        const std::array toPresent{ TextureBarrier{ .texture = image,
                                                    .srcStage = Stage::ColorAttachment,
                                                    .srcAccess = Access::ColorAttachmentWrite,
                                                    .oldLayout = Layout::ColorAttachment,
                                                    .newLayout = Layout::Present } };
        list.barrier({}, {}, toPresent);
        list.end();

        m_graphics.submit(std::array{ list });
        m_graphics.present(m_swapchain);
        m_device.endFrame();
    }

    void TriangleRenderer::drain() noexcept
    {
        if (!m_ready)
        {
            return;
        }
        // A fence-only submission outside a frame drains earlier graphics-queue work before entering background.
        const std::array signals{ FenceValue{ m_drainFence, ++m_drainValue } };
        m_graphics.submit({}, {}, signals);
        (void)m_device.wait({ m_drainFence, m_drainValue }, UINT64_MAX);
    }

    void TriangleRenderer::destroy() noexcept
    {
        if (!m_hasDevice)
        {
            return;
        }
        if (m_pipeline != Pipeline{})
        {
            m_device.destroy(m_pipeline);
            m_pipeline = {};
        }
        if (m_library != ShaderLibrary{})
        {
            m_device.destroy(m_library);
            m_library = {};
        }
        if (m_drainFence != Fence{})
        {
            m_device.destroy(m_drainFence);
            m_drainFence = {};
        }
        if (m_hasSwapchain)
        {
            m_device.destroy(m_swapchain);
            m_swapchain = {};
            m_hasSwapchain = false;
        }
        destroyDevice(m_device);
        m_device = {};
        m_graphics = {};
        m_hasDevice = false;
        m_ready = false;
        m_acquireMissed = false;
        m_swapchainExtent = {};
        m_drainValue = 0;
        m_adapterDescription.clear();
    }
} // namespace uikitExample
