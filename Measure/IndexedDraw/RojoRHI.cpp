//----------------------------------------------------------------------------------------------------------------------
/// @file RojoRHI.cpp
/// @brief Implements the RojoRHI arm of the indexed-draw measurement.
//----------------------------------------------------------------------------------------------------------------------
#include "IndexedDraw.h"
#include "Shaders.h"

#include <rojoRHI/RHI.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::measure {
    namespace {
#ifdef NDEBUG
        constexpr bool kValidation = false;
#else
        constexpr bool kValidation = true;
#endif
        constexpr uint64_t kWaitTimeoutNs = 60'000'000'000;
        constexpr Viewport kViewport{ .width = static_cast<float>(kTargetSize), .height = static_cast<float>(kTargetSize) };
        constexpr Rect2D kScissor{ .x = 0, .y = 0, .width = kTargetSize, .height = kTargetSize };
        constexpr std::array<ColorTarget, 1> kColorTargets{ ColorTarget{ .format = Format::RGBA8Unorm } };
        constexpr TextureRegion kTargetRegion{ .extent = Extent3D{ kTargetSize, kTargetSize, 1 } };
        constexpr BufferTextureLayout kTargetRows{ .rowPitch = kTargetSize * 4 };

        struct RojoState
        {
            Device device;
            bool open = false;
            bool abandoned = false;
            ShaderLibrary library;
            Buffer indices;
            Fence frameFence;
            std::array<Texture, kFrameSlots> targets{};
            Pipeline pipeline;
            Buffer readback;

            ~RojoState()
            {
                if (!open || abandoned)
                {
                    return;
                }
                if (readback != Buffer{})
                {
                    device.destroy(readback);
                }
                if (pipeline != Pipeline{})
                {
                    device.destroy(pipeline);
                }
                for (auto it = targets.rbegin(); it != targets.rend(); ++it)
                {
                    if (*it != Texture{})
                    {
                        device.destroy(*it);
                    }
                }
                if (frameFence != Fence{})
                {
                    device.destroy(frameFence);
                }
                if (indices != Buffer{})
                {
                    device.destroy(indices);
                }
                if (library != ShaderLibrary{})
                {
                    device.destroy(library);
                }
                destroyDevice(device);
            }
        };

        template<class T> std::expected<T, std::string> expect(Result<T> result, std::string_view what)
        {
            if (!result)
            {
                return std::unexpected(std::format("{}: {}", what, result.error().message));
            }
            return *result;
        }
    } // namespace

    std::expected<RunOutput, std::string> runRojoRHI(const RunConfig& config)
    {
        RojoState state;

        const std::expected<Device, std::string> createdDevice = expect(
            createDevice(
                DeviceDesc{
                    .validation = kValidation,
                    .enableCapture = false,
                    .scopeTimings = false,
                    .framesInFlight = kFrameSlots,
                    .pipelineCache = {},
                    .label = "indexed-draw",
                    .debugMarkers = false,
                    .pipelineCacheData = false,
                }
            ),
            "createDevice"
        );
        if (!createdDevice)
        {
            return std::unexpected(createdDevice.error());
        }
        state.device = *createdDevice;
        state.open = true;

        RunOutput output;
        output.gpuName = std::string(state.device.capabilities().adapterName);

        const std::expected<ShaderLibrary, std::string> library =
            expect(state.device.loadShaderLibrary(embedded::kIndexedDrawLibrary, "indexed-draw"), "loadShaderLibrary");
        if (!library)
        {
            return std::unexpected(library.error());
        }
        state.library = *library;

        const std::expected<Buffer, std::string> indices = expect(
            state.device.createBuffer(
                BufferDesc{ .size = sizeof(kIndices), .memory = Memory::Gpu, .usage = BufferUsage::Index, .label = "indexed-draw.indices" },
                std::as_bytes(std::span(kIndices))
            ),
            "createBuffer(indices)"
        );
        if (!indices)
        {
            return std::unexpected(indices.error());
        }
        state.indices = *indices;

        const std::expected<Fence, std::string> fence = expect(state.device.createFence(0, "indexed-draw.frame"), "createFence");
        if (!fence)
        {
            return std::unexpected(fence.error());
        }
        state.frameFence = *fence;

        std::array<std::array<ColorAttachment, 1>, kFrameSlots> attachments{};
        std::array<TextureBarrier, kFrameSlots> setupBarriers{};
        for (uint32_t slot = 0; slot < kFrameSlots; ++slot)
        {
            const std::string label = std::format("indexed-draw.target.{}", slot);
            const std::expected<Texture, std::string> texture = expect(
                state.device.createTexture(
                    TextureDesc{ .format = Format::RGBA8Unorm, .extent = { kTargetSize, kTargetSize, 1 }, .usage = TextureUsage::RenderTarget, .label = label }
                ),
                label
            );
            if (!texture)
            {
                return std::unexpected(texture.error());
            }
            state.targets[slot] = *texture;
            attachments[slot][0] = ColorAttachment{ .texture = *texture, .load = LoadOp::Clear, .store = StoreOp::Store };
            setupBarriers[slot] = TextureBarrier{ .texture = *texture,
                                                  .srcStage = Stage::ColorAttachment,
                                                  .dstStage = Stage::ColorAttachment,
                                                  .dstAccess = Access::ColorAttachmentWrite,
                                                  .oldLayout = Layout::Undefined,
                                                  .newLayout = Layout::ColorAttachment };
        }

        Queue graphics = state.device.queue(QueueType::Graphics);
        uint64_t fenceValue = 0;

        // Move the three slot targets into ColorAttachment once before the measured frames.
        state.device.beginFrame();
        CommandList setupList = state.device.acquireCommandList(QueueType::Graphics, "indexed-draw.setup");
        setupList.barrier({}, {}, setupBarriers);
        setupList.end();
        const std::array<CommandList, 1> setupLists{ setupList };
        const std::array<FenceValue, 1> setupSignal{ FenceValue{ state.frameFence, ++fenceValue } };
        graphics.submit(setupLists, {}, setupSignal);
        state.device.endFrame();
        if (!state.device.wait(setupSignal[0], kWaitTimeoutNs))
        {
            state.abandoned = true;
            return std::unexpected(std::string("setup wait timed out"));
        }

        const std::expected<Pipeline, std::string> pipeline = expect(
            state.device.createPipeline(
                GraphicsPipelineDesc{
                    .vertex = ShaderEntry{ state.library, "drawVertex" },
                    .fragment = ShaderEntry{ state.library, "drawFragment" },
                    .colors = kColorTargets,
                    .label = "indexed-draw",
                }
            ),
            "createPipeline"
        );
        if (!pipeline)
        {
            return std::unexpected(pipeline.error());
        }
        state.pipeline = *pipeline;

        const auto runFrame = [&](uint32_t frameIndex) -> std::expected<double, std::string> {
            const uint32_t slot = frameIndex % kFrameSlots;
            state.device.beginFrame();

            const uint64_t start = hostTicks();
            CommandList list = state.device.acquireCommandList(QueueType::Graphics, "indexed-draw");
            list.beginRenderPass(RenderPassDesc{ .colors = attachments[slot], .area = kScissor, .label = "indexed-draw" });
            list.setPipeline(state.pipeline);
            list.setViewport(kViewport);
            list.setScissor(kScissor);
            for (uint32_t repetition = 0; repetition < config.k; ++repetition)
            {
                (void)list.pushRoot(drawRoot(repetition));
                list.drawIndexed(state.indices, IndexType::UInt16, 3);
            }
            list.endRenderPass();
            list.end();
            const uint64_t end = hostTicks();

            const std::array<CommandList, 1> lists{ list };
            const std::array<FenceValue, 1> signal{ FenceValue{ state.frameFence, ++fenceValue } };
            graphics.submit(lists, {}, signal);
            state.device.endFrame();
            if (!state.device.wait(signal[0], kWaitTimeoutNs))
            {
                state.abandoned = true;
                return std::unexpected(std::format("frame {} wait timed out", frameIndex));
            }
            return ticksToNanoseconds(end - start);
        };

        if (config.check)
        {
            if (const std::expected<double, std::string> frame = runFrame(0); !frame)
            {
                return std::unexpected(frame.error());
            }

            const std::expected<Buffer, std::string> staging = expect(
                state.device.createBuffer(BufferDesc{ .size = kTargetBytes, .memory = Memory::Readback, .label = "indexed-draw.readback" }),
                "createBuffer(readback)"
            );
            if (!staging)
            {
                return std::unexpected(staging.error());
            }
            state.readback = *staging;

            const std::array<TextureBarrier, 1> toCopy{ TextureBarrier{ .texture = state.targets[0],
                                                                        .srcStage = Stage::ColorAttachment,
                                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                                        .dstStage = Stage::Copy,
                                                                        .dstAccess = Access::CopyRead,
                                                                        .oldLayout = Layout::ColorAttachment,
                                                                        .newLayout = Layout::CopySrc } };
            state.device.beginFrame();
            CommandList readbackList = state.device.acquireCommandList(QueueType::Graphics, "indexed-draw.readback");
            readbackList.barrier({}, {}, toCopy);
            readbackList.copyTextureToBuffer(state.targets[0], kTargetRegion, state.readback, kTargetRows);
            readbackList.end();
            const std::array<CommandList, 1> lists{ readbackList };
            const std::array<FenceValue, 1> signal{ FenceValue{ state.frameFence, ++fenceValue } };
            graphics.submit(lists, {}, signal);
            state.device.endFrame();
            if (!state.device.wait(signal[0], kWaitTimeoutNs))
            {
                state.abandoned = true;
                return std::unexpected(std::string("readback wait timed out"));
            }

            const std::byte* bytes = state.device.cpuPointer(state.readback);
            output.targetBytes.assign(bytes, bytes + kTargetBytes);
            return output;
        }

        for (uint32_t frame = 0; frame < config.warmup; ++frame)
        {
            if (const std::expected<double, std::string> elapsed = runFrame(frame); !elapsed)
            {
                return std::unexpected(elapsed.error());
            }
        }

        output.cpuNs.reserve(config.frames);
        for (uint32_t frame = 0; frame < config.frames; ++frame)
        {
            const std::expected<double, std::string> elapsed = runFrame(config.warmup + frame);
            if (!elapsed)
            {
                return std::unexpected(elapsed.error());
            }
            output.cpuNs.push_back(*elapsed);
        }
        return output;
    }
} // namespace rojoRHI::measure
