//----------------------------------------------------------------------------------------------------------------------
/// @file PassKit.cpp
/// @brief Implements the helper that builds a device, a recording list, attachment textures and pipelines for the render pass tests.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/PassKit.h"

#include "Support/Backend.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_capture.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace rojoRHI::test {
    namespace {
        struct LiveKitEntry
        {
            uint64_t id = 0;
            std::source_location made;
            std::string testName;
        };

        struct LiveKitRegistry
        {
            std::mutex mutex;
            uint64_t nextId = 0;
            std::vector<LiveKitEntry> entries;
        };

        LiveKitRegistry& liveKitRegistry()
        {
            static LiveKitRegistry registry;
            return registry;
        }

        std::vector<LiveKitEntry> snapshotLiveKitDevices()
        {
            LiveKitRegistry& registry = liveKitRegistry();
            std::scoped_lock lock(registry.mutex);
            return registry.entries;
        }
    } // namespace

    PassKit::PassKit(QueueType listType, bool validation, bool scopeTimings, bool debugMarkers, std::source_location made)
        : type(listType), m_moveTargets(!validation)
    {
        const Result<Device> created =
            createDevice(DeviceDesc{ .validation = validation, .scopeTimings = scopeTimings, .debugMarkers = debugMarkers, .pipelineCacheData = false });
        device = requireCreated(created, "device");
        const std::string testName = Catch::getResultCapture().getCurrentTestName();
        {
            LiveKitRegistry& registry = liveKitRegistry();
            std::scoped_lock lock(registry.mutex);
            m_id = ++registry.nextId;
            registry.entries.push_back(LiveKitEntry{ .id = m_id, .made = made, .testName = testName });
        }
        device.beginFrame();
        acquireList();
    }

    void PassKit::acquireList()
    {
        list = device.acquireCommandList(type, "kit.list");
        m_simpleTarget = {};
    }

    ShaderLibrary PassKit::ensureLibrary()
    {
        if (library.bits == 0)
        {
            const std::vector<std::byte> blob = standardLibrary();
            library = requireCreated(device.loadShaderLibrary(blob, "kit.library"), "shader library");
        }
        return library;
    }

    Texture PassKit::target(Format format, uint32_t samples, uint32_t mips, uint32_t layers)
    {
        const Result<Texture> created = device.createTexture(
            TextureDesc{ .type = layers > 1 ? TextureType::Tex2DArray : TextureType::Tex2D,
                         .format = format,
                         .extent = { kSize, kSize, 1 },
                         .mips = mips,
                         .layers = layers,
                         .samples = samples,
                         .usage = TextureUsage::RenderTarget,
                         .label = "kit.target" }
        );
        const Texture texture = requireCreated(created, "color target");
        if (m_moveTargets && type == QueueType::Graphics)
        {
            // A new texture is Undefined (chapter 09), and a pass takes it in an attachment layout. The cases that only begin
            // and end passes record no barrier, so the kit moves the texture for them.
            moveNewTexture(list, texture, Layout::ColorAttachment);
        }
        return texture;
    }

    Texture PassKit::depthTarget(Format format, uint32_t samples)
    {
        const Result<Texture> created = device.createTexture(
            TextureDesc{ .format = format, .extent = { kSize, kSize, 1 }, .samples = samples, .usage = TextureUsage::DepthStencil, .label = "kit.depth" }
        );
        const Texture texture = requireCreated(created, "depth target");
        if (m_moveTargets && type == QueueType::Graphics)
        {
            moveNewTexture(list, texture, Layout::DepthStencilWrite);
        }
        return texture;
    }

    Pipeline PassKit::graphics(std::span<const Format> colors, Format depth, uint32_t samples, PrimitiveClass primitive, bool depthBias, bool mesh)
    {
        const ShaderLibrary loaded = ensureLibrary();
        std::vector<ColorTarget> targets;
        for (const Format format : colors)
        {
            targets.push_back(ColorTarget{ .format = format });
        }
        GraphicsPipelineDesc desc{ .primitive = primitive, .colors = targets, .depthFormat = depth, .samples = samples, .label = "kit.pipeline" };
        if (mesh)
        {
            desc.mesh = { loaded, "msMain" };
        }
        else
        {
            desc.vertex = { loaded, primitive == PrimitiveClass::Point ? "vsPointsMain" : "vsMain" };
        }
        desc.raster.depthBias = depthBias;
        return requireCreated(device.createPipeline(desc), "graphics pipeline");
    }

    Pipeline PassKit::graphicsWith(std::span<const ColorTarget> targets, Format depth, const DepthStencilState& depthStencil, uint32_t samples)
    {
        const ShaderLibrary loaded = ensureLibrary();
        GraphicsPipelineDesc desc{
            .vertex = { loaded, "vsMain" }, .depthStencil = depthStencil, .colors = targets, .depthFormat = depth, .samples = samples, .label = "kit.pipeline"
        };
        return requireCreated(device.createPipeline(desc), "graphics pipeline");
    }

    Pipeline PassKit::compute()
    {
        const ShaderLibrary loaded = ensureLibrary();
        return requireCreated(device.createPipeline(ComputePipelineDesc{ .compute = { loaded, "csMain" }, .label = "kit.compute" }), "compute pipeline");
    }

    void PassKit::beginSimplePass()
    {
        Texture color;
        if (m_moveTargets)
        {
            if (m_simpleTarget.bits == 0)
            {
                m_simpleTarget = target();
            }
            else
            {
                // The next pass loads the previous pass's contents before writing them.
                const std::array barriers{ TextureBarrier{ .texture = m_simpleTarget,
                                                           .srcStage = Stage::ColorAttachment,
                                                           .srcAccess = Access::ColorAttachmentWrite,
                                                           .dstStage = Stage::ColorAttachment,
                                                           .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                                                           .oldLayout = Layout::ColorAttachment,
                                                           .newLayout = Layout::ColorAttachment } };
                list.barrier({}, {}, barriers);
            }
            color = m_simpleTarget;
        }
        else
        {
            color = target();
            transition(list, color, Layout::Undefined, Layout::ColorAttachment);
        }
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = color } };
        list.beginRenderPass(fullPass(colors));
    }

    Buffer PassKit::buffer(BufferUsage usage, uint64_t size, Memory memory)
    {
        return requireCreated(device.createBuffer(BufferDesc{ .size = size, .memory = memory, .usage = usage, .label = "kit.buffer" }), "buffer");
    }

    Buffer PassKit::initializedBuffer(BufferUsage usage, std::span<const std::byte> initial)
    {
        return requireCreated(device.createBuffer(BufferDesc{ .size = initial.size(), .usage = usage, .label = "kit.buffer" }, initial), "initialized buffer");
    }

    Texture PassKit::texture(Format format, TextureUsage usage, uint32_t mips, uint32_t layers)
    {
        const Result<Texture> created = device.createTexture(
            TextureDesc{ .type = layers > 1 ? TextureType::Tex2DArray : TextureType::Tex2D,
                         .format = format,
                         .extent = { kSize, kSize, 1 },
                         .mips = mips,
                         .layers = layers,
                         .usage = usage,
                         .label = "kit.texture" }
        );
        return requireCreated(created, "texture");
    }

    void PassKit::readyToDraw(bool mesh)
    {
        constexpr std::array<Format, 1> colors = { Format::RGBA8Unorm };
        beginSimplePass();
        list.setPipeline(graphics(colors, Format::Undefined, 1, PrimitiveClass::Triangle, false, mesh));
        list.setViewport({ .width = static_cast<float>(kSize), .height = static_cast<float>(kSize) });
        list.setScissor({ 0, 0, kSize, kSize });
    }

    void PassKit::joinQueues()
    {
        if (m_join.bits == 0)
        {
            m_join = requireCreated(device.createFence(0, "kit.join"), "join fence");
        }
        for (const QueueType other : { QueueType::Compute, QueueType::Copy })
        {
            // The fence is signalled from two queues, so each signal waits on the one before it (VU-rojo-queue-0009); the
            // first waits on the initial value, which orders nothing.
            const std::array<FenceValue, 1> previous{ FenceValue{ m_join, m_joined } };
            const std::array<FenceValue, 1> joined{ FenceValue{ m_join, ++m_joined } };
            device.queue(other).submit({}, previous, joined);
            device.queue(QueueType::Graphics).submit({}, joined);
        }
    }

    void PassKit::finish()
    {
        list.end();
        const std::array<CommandList, 1> lists{ list };
        device.queue(type).submit(lists);
        joinQueues();
        device.endFrame();
        destroyDevice();
    }

    void PassKit::destroyDevice()
    {
        rojoRHI::destroyDevice(device);
        LiveKitRegistry& registry = liveKitRegistry();
        std::scoped_lock lock(registry.mutex);
        std::erase_if(registry.entries, [this](const LiveKitEntry& entry) { return entry.id == m_id; });
    }

    std::size_t liveKitDevices()
    {
        LiveKitRegistry& registry = liveKitRegistry();
        std::scoped_lock lock(registry.mutex);
        return registry.entries.size();
    }

    void abortOnLiveKitDevices()
    {
        const std::vector<LiveKitEntry> live = snapshotLiveKitDevices();
        if (live.empty())
        {
            return;
        }
        // A new kit opens a frame, so calling destroyDevice() without ending it breaks VU-rojo-device-0002.
        for (const LiveKitEntry& entry : live)
        {
            std::fprintf(
                stderr,
                "rojorhi.test.live-kit-device: %s ended with the device of the kit made at %s:%lu alive; "
                "finish the kit, or end its frame and call its destroyDevice()\n",
                entry.testName.c_str(),
                entry.made.file_name(),
                static_cast<unsigned long>(entry.made.line())
            );
        }
        std::fflush(stderr);
        std::abort();
    }

    void reportLiveKitDevices()
    {
        const std::vector<LiveKitEntry> live = snapshotLiveKitDevices();
        if (live.empty())
        {
            return;
        }
        for (const LiveKitEntry& entry : live)
        {
            std::fprintf(
                stderr,
                "rojorhi.test.live-kit-device: %s failed with the device of the kit made at %s:%lu still alive\n",
                entry.testName.c_str(),
                entry.made.file_name(),
                static_cast<unsigned long>(entry.made.line())
            );
        }
        std::fflush(stderr);
    }

    void forgetLiveKitDevices()
    {
        LiveKitRegistry& registry = liveKitRegistry();
        std::scoped_lock lock(registry.mutex);
        registry.entries.clear();
    }

    uint32_t smallestMultisampledCount(Device device, Format format, uint32_t compatibleCounts, bool requireResolve)
    {
        const FormatCapabilities capabilities = device.formatCapabilities(format);
        if (requireResolve && !capabilities.resolve)
        {
            return 0;
        }
        const uint32_t counts = capabilities.sampleCounts & compatibleCounts & ~1u;
        return counts & (0u - counts);
    }

    uint32_t requireDeathTestMultisampledCount(Format format, std::string_view formatNames, uint32_t compatibleCounts, bool requireResolve)
    {
#ifdef NDEBUG
        SKIP("death tests need a Debug build");
#endif
        const Device device = requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const uint32_t samples = smallestMultisampledCount(device, format, compatibleCounts, requireResolve);
        destroyDevice(device);
        if (samples == 0)
        {
            SKIP("the device reports no compatible multisampled count" << (requireResolve ? " with resolve support" : "") << " for " << formatNames);
        }
        return samples;
    }

    RenderPassDesc fullPass(std::span<const ColorAttachment> colors)
    {
        return RenderPassDesc{ .colors = colors, .area = { 0, 0, PassKit::kSize, PassKit::kSize }, .label = "kit.pass" };
    }

    Access accessesOf(Layout layout)
    {
        switch (layout)
        {
        case Layout::General: return Access::ShaderRead | Access::CopyRead | Access::CopyWrite;
        case Layout::ShaderRead:
        case Layout::DepthStencilRead: return Access::ShaderRead;
        case Layout::ShaderWrite: return Access::ShaderRead | Access::ShaderWrite;
        case Layout::ColorAttachment: return Access::ColorAttachmentRead | Access::ColorAttachmentWrite | Access::Resolve;
        case Layout::AttachmentRead: return Access::ColorAttachmentRead | Access::ColorAttachmentWrite;
        case Layout::DepthStencilWrite: return Access::DepthStencilRead | Access::DepthStencilWrite;
        case Layout::CopySrc: return Access::CopyRead;
        case Layout::CopyDst: return Access::CopyWrite;
        default: return Access::None;
        }
    }

    void transition(CommandList list, Texture texture, Layout oldLayout, Layout newLayout, const SubresourceRange& range)
    {
        // A source makes earlier writes available; reads before the barrier need its stage only.
        constexpr Access kWriteAccesses = Access::ShaderWrite | Access::ColorAttachmentWrite | Access::DepthStencilWrite | Access::CopyWrite | Access::Resolve;
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .range = range,
                                                                      .srcStage = Stage::All,
                                                                      .srcAccess = accessesOf(oldLayout) & kWriteAccesses,
                                                                      .dstStage = Stage::All,
                                                                      .dstAccess = accessesOf(newLayout),
                                                                      .oldLayout = oldLayout,
                                                                      .newLayout = newLayout } };
        list.barrier({}, {}, barriers);
    }

    void moveNewTexture(CommandList list, Texture texture, Layout newLayout)
    {
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .srcStage = Stage::None,
                                                                      .srcAccess = Access::None,
                                                                      .dstStage = Stage::All,
                                                                      .dstAccess = accessesOf(newLayout),
                                                                      .oldLayout = Layout::Undefined,
                                                                      .newLayout = newLayout } };
        list.barrier({}, {}, barriers);
    }
} // namespace rojoRHI::test
