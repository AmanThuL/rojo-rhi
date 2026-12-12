//----------------------------------------------------------------------------------------------------------------------
/// @file NativeMetal4.cpp
/// @brief Implements the native Metal 4 arm of the indexed-draw measurement through metal-cpp.
//----------------------------------------------------------------------------------------------------------------------
#include "IndexedDraw.h"

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>

#include <mach-o/dyld.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// The two calls @autoreleasepool lowers to; pushing a pool allocates nothing on the heap.
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void*);

namespace rojoRHI::measure {
    namespace {
        constexpr uint64_t kWaitMilliseconds = 60'000;
        constexpr uint32_t kArgumentBuffers = 4;
        constexpr uint64_t kArenaAlignment = 256;
        constexpr NS::UInteger kIndexBytes = 3 * sizeof(uint16_t);
        constexpr MTL::Viewport kViewport{ 0.0, 0.0, static_cast<double>(kTargetSize), static_cast<double>(kTargetSize), 0.0, 1.0 };
        constexpr MTL::ScissorRect kScissor{ 0, 0, kTargetSize, kTargetSize };

        class PoolScope
        {
          public:
            PoolScope() : m_pool(objc_autoreleasePoolPush())
            {
            }
            ~PoolScope()
            {
                objc_autoreleasePoolPop(m_pool);
            }
            PoolScope(const PoolScope&) = delete;
            PoolScope& operator=(const PoolScope&) = delete;

          private:
            void* m_pool;
        };

        NS::String* temporaryString(std::string_view text)
        {
            return NS::String::string(std::string(text).c_str(), NS::UTF8StringEncoding);
        }

        std::string describe(NS::Error* error)
        {
            if (error == nullptr || error->localizedDescription() == nullptr)
            {
                return "no error description";
            }
            return error->localizedDescription()->utf8String();
        }

        std::expected<std::filesystem::path, std::string> executableDirectory()
        {
            uint32_t size = 0;
            _NSGetExecutablePath(nullptr, &size);
            std::vector<char> path(size + 1, '\0');
            if (_NSGetExecutablePath(path.data(), &size) != 0)
            {
                return std::unexpected(std::string("_NSGetExecutablePath buffer too small"));
            }
            std::error_code error;
            const std::filesystem::path canonical = std::filesystem::canonical(path.data(), error);
            if (error)
            {
                return std::unexpected(std::format("cannot resolve executable path: {}", error.message()));
            }
            return canonical.parent_path();
        }

        struct FrameSlot
        {
            MTL4::CommandAllocator* allocator = nullptr;
            MTL4::CommandBuffer* commands = nullptr;
            MTL4::ArgumentTable* table = nullptr;
            MTL::Buffer* arena = nullptr;
            std::byte* arenaData = nullptr;
            uint64_t arenaAddress = 0;
            uint64_t arenaSize = 0;
            uint64_t arenaUsed = 0;

            uint64_t push(std::span<const std::byte> bytes)
            {
                const uint64_t offset = (arenaUsed + kArenaAlignment - 1) & ~(kArenaAlignment - 1);
                if (offset + bytes.size() > arenaSize)
                {
                    std::fprintf(
                        stderr,
                        "native arena overrun: %llu bytes at %llu of %llu\n",
                        static_cast<unsigned long long>(bytes.size()),
                        static_cast<unsigned long long>(offset),
                        static_cast<unsigned long long>(arenaSize)
                    );
                    std::abort();
                }
                std::memcpy(arenaData + offset, bytes.data(), bytes.size());
                arenaUsed = offset + bytes.size();
                return arenaAddress + offset;
            }
        };

        struct CommitFeedbackState
        {
            std::mutex mutex;
            std::condition_variable reported;
            bool done = false;
            bool failed = false;
            std::string errorMessage;
        };

        struct NativeState
        {
            MTL::Device* device = nullptr;
            MTL4::CommandQueue* graphics = nullptr;
            MTL::SharedEvent* frameEvent = nullptr;
            MTL::ResidencySet* residency = nullptr;
            MTL4::Compiler* compiler = nullptr;
            MTL::Library* library = nullptr;
            MTL::RenderPipelineState* pipeline = nullptr;
            MTL::Buffer* indices = nullptr;
            std::array<MTL::Texture*, kFrameSlots> targets{};
            std::array<MTL4::RenderPassDescriptor*, kFrameSlots> passes{};
            std::array<FrameSlot, kFrameSlots> slots{};
            std::vector<NS::Object*> owned;
            std::unique_ptr<CommitFeedbackState> feedback = std::make_unique<CommitFeedbackState>();
            uint64_t frameValue = 0;
            bool abandoned = false;

            void own(NS::Object* object)
            {
                owned.push_back(object);
            }

            std::expected<void, std::string> commitAndWait(MTL4::CommandBuffer* commands, std::string_view label)
            {
                {
                    const std::lock_guard lock(feedback->mutex);
                    feedback->done = false;
                    feedback->failed = false;
                    feedback->errorMessage.clear();
                }

                MTL4::CommitOptions* options = MTL4::CommitOptions::alloc()->init();
                CommitFeedbackState* feedbackState = feedback.get();
                // Metal invokes the feedback handler on its completion thread; wrap it in an autorelease pool.
                options->addFeedbackHandler(^(MTL4::CommitFeedback* commitFeedback) {
                  NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
                  NS::Error* error = commitFeedback->error();
                  const bool failed = error != nullptr;
                  std::string message = failed ? describe(error) : std::string();
                  {
                      const std::lock_guard lock(feedbackState->mutex);
                      feedbackState->failed = failed;
                      feedbackState->errorMessage = std::move(message);
                      feedbackState->done = true;
                      feedbackState->reported.notify_all();
                  }
                  pool->release();
                });

                MTL4::CommandBuffer* const buffers[] = { commands };
                graphics->commit(buffers, 1, options);
                graphics->signalEvent(frameEvent, ++frameValue);

                bool feedbackCompleted = false;
                bool commitFailed = false;
                std::string errorMessage;
                {
                    std::unique_lock lock(feedback->mutex);
                    feedbackCompleted = feedback->reported.wait_for(lock, std::chrono::milliseconds(kWaitMilliseconds), [&] { return feedback->done; });
                    commitFailed = feedback->failed;
                    errorMessage = std::move(feedback->errorMessage);
                }

                if (!feedbackCompleted)
                {
                    // After a timeout the completion handler may still run, so neither options nor feedback is released.
                    abandoned = true;
                    return std::unexpected(std::format("{} wait timed out", label));
                }

                options->release();
                if (commitFailed)
                {
                    abandoned = true;
                    return std::unexpected(std::format("{} command buffer failed: {}", label, errorMessage));
                }

                if (!frameEvent->waitUntilSignaledValue(frameValue, kWaitMilliseconds))
                {
                    abandoned = true;
                    return std::unexpected(std::format("{} wait timed out", label));
                }
                return {};
            }

            ~NativeState()
            {
                if (!abandoned && frameValue > 0 && frameEvent != nullptr && !frameEvent->waitUntilSignaledValue(frameValue, kWaitMilliseconds))
                {
                    abandoned = true;
                }
                if (abandoned)
                {
                    (void)feedback.release();
                    return;
                }
                for (auto it = owned.rbegin(); it != owned.rend(); ++it)
                {
                    (*it)->release();
                }
            }
        };
    } // namespace

    std::expected<RunOutput, std::string> runNativeMetal4(const RunConfig& config)
    {
        NativeState state;
        RunOutput output;

        {
            PoolScope pool;

            state.device = MTL::CreateSystemDefaultDevice();
            if (state.device == nullptr)
            {
                return std::unexpected(std::string("no Metal device"));
            }
            state.own(state.device);
            if (!state.device->supportsFamily(MTL::GPUFamilyMetal4))
            {
                return std::unexpected(std::format("{} does not support Metal 4", state.device->name()->utf8String()));
            }
            output.gpuName = state.device->name()->utf8String();

            NS::Error* error = nullptr;
            MTL4::CommandQueueDescriptor* queueDesc = MTL4::CommandQueueDescriptor::alloc()->init();
            queueDesc->setLabel(temporaryString("indexed-draw.graphics"));
            state.graphics = state.device->newMTL4CommandQueue(queueDesc, &error);
            queueDesc->release();
            if (state.graphics == nullptr)
            {
                return std::unexpected("graphics queue: " + describe(error));
            }
            state.own(state.graphics);

            state.frameEvent = state.device->newSharedEvent();
            if (state.frameEvent == nullptr)
            {
                return std::unexpected(std::string("failed to create shared event"));
            }
            state.own(state.frameEvent);
            state.frameEvent->setLabel(temporaryString("indexed-draw.frame"));

            error = nullptr;
            MTL::ResidencySetDescriptor* residencyDesc = MTL::ResidencySetDescriptor::alloc()->init();
            residencyDesc->setLabel(temporaryString("indexed-draw.residency"));
            state.residency = state.device->newResidencySet(residencyDesc, &error);
            residencyDesc->release();
            if (state.residency == nullptr)
            {
                return std::unexpected("residency set: " + describe(error));
            }
            state.own(state.residency);
            state.graphics->addResidencySet(state.residency);

            error = nullptr;
            MTL4::CompilerDescriptor* compilerDesc = MTL4::CompilerDescriptor::alloc()->init();
            state.compiler = state.device->newCompiler(compilerDesc, &error);
            compilerDesc->release();
            if (state.compiler == nullptr)
            {
                return std::unexpected("compiler: " + describe(error));
            }
            state.own(state.compiler);

            const std::expected<std::filesystem::path, std::string> exeDir = executableDirectory();
            if (!exeDir)
            {
                return std::unexpected(exeDir.error());
            }
            const std::filesystem::path metallibPath = *exeDir / "Shaders" / "IndexedDraw.metallib";
            if (!std::filesystem::exists(metallibPath))
            {
                return std::unexpected(std::format("{} does not exist", metallibPath.string()));
            }
            error = nullptr;
            state.library = state.device->newLibrary(NS::URL::fileURLWithPath(temporaryString(metallibPath.string())), &error);
            if (state.library == nullptr)
            {
                return std::unexpected(std::format("library {}: {}", metallibPath.string(), describe(error)));
            }
            state.own(state.library);

            const auto makeFunction = [&](std::string_view name) {
                MTL4::LibraryFunctionDescriptor* fn = MTL4::LibraryFunctionDescriptor::alloc()->init();
                state.own(fn);
                fn->setLibrary(state.library);
                NS::String* fnName = NS::String::alloc()->init(std::string(name).c_str(), NS::UTF8StringEncoding);
                state.own(fnName);
                fn->setName(fnName);
                return fn;
            };

            MTL4::RenderPipelineDescriptor* pipelineDesc = MTL4::RenderPipelineDescriptor::alloc()->init();
            pipelineDesc->setVertexFunctionDescriptor(makeFunction("drawVertex"));
            pipelineDesc->setFragmentFunctionDescriptor(makeFunction("drawFragment"));
            pipelineDesc->colorAttachments()->object(0)->setPixelFormat(MTL::PixelFormatRGBA8Unorm);
            pipelineDesc->setSupportIndirectCommandBuffers(MTL4::IndirectCommandBufferSupportStateEnabled);
            pipelineDesc->setLabel(temporaryString("indexed-draw"));
            error = nullptr;
            state.pipeline = state.compiler->newRenderPipelineState(pipelineDesc, nullptr, &error);
            pipelineDesc->release();
            if (state.pipeline == nullptr)
            {
                return std::unexpected("render pipeline: " + describe(error));
            }
            state.own(state.pipeline);

            // Private index buffer uploaded once through a Shared staging buffer.
            state.indices = state.device->newBuffer(sizeof(kIndices), MTL::ResourceStorageModePrivate);
            MTL::Buffer* indexStaging = state.device->newBuffer(sizeof(kIndices), MTL::ResourceStorageModeShared);
            if (state.indices == nullptr || indexStaging == nullptr)
            {
                if (state.indices != nullptr)
                {
                    state.own(state.indices);
                }
                if (indexStaging != nullptr)
                {
                    state.own(indexStaging);
                }
                return std::unexpected(std::string("failed to allocate index buffer"));
            }
            state.own(state.indices);
            state.own(indexStaging);
            state.indices->setLabel(temporaryString("indexed-draw.indices"));
            indexStaging->setLabel(temporaryString("indexed-draw.indices.staging"));
            std::memcpy(indexStaging->contents(), kIndices.data(), sizeof(kIndices));
            state.residency->addAllocation(state.indices);
            state.residency->addAllocation(indexStaging);

            for (uint32_t slotIndex = 0; slotIndex < kFrameSlots; ++slotIndex)
            {
                MTL::TextureDescriptor* texDesc = MTL::TextureDescriptor::alloc()->init();
                texDesc->setTextureType(MTL::TextureType2D);
                texDesc->setPixelFormat(MTL::PixelFormatRGBA8Unorm);
                texDesc->setWidth(kTargetSize);
                texDesc->setHeight(kTargetSize);
                texDesc->setStorageMode(MTL::StorageModePrivate);
                texDesc->setUsage(MTL::TextureUsageRenderTarget);
                MTL::Texture* target = state.device->newTexture(texDesc);
                texDesc->release();
                if (target == nullptr)
                {
                    return std::unexpected(std::format("failed to create target texture {}", slotIndex));
                }
                state.own(target);
                target->setLabel(temporaryString(std::format("indexed-draw.target.{}", slotIndex)));
                state.residency->addAllocation(target);
                state.targets[slotIndex] = target;

                MTL4::RenderPassDescriptor* pass = MTL4::RenderPassDescriptor::alloc()->init();
                state.own(pass);
                MTL::RenderPassColorAttachmentDescriptor* color = pass->colorAttachments()->object(0);
                color->setTexture(target);
                color->setLoadAction(MTL::LoadActionClear);
                color->setStoreAction(MTL::StoreActionStore);
                color->setClearColor(MTL::ClearColor::Make(0.0, 0.0, 0.0, 0.0));
                state.passes[slotIndex] = pass;

                FrameSlot& slot = state.slots[slotIndex];
                slot.allocator = state.device->newCommandAllocator();
                slot.commands = state.device->newCommandBuffer();
                if (slot.allocator == nullptr || slot.commands == nullptr)
                {
                    if (slot.allocator != nullptr)
                    {
                        state.own(slot.allocator);
                    }
                    if (slot.commands != nullptr)
                    {
                        state.own(slot.commands);
                    }
                    return std::unexpected(std::format("failed to create command objects for slot {}", slotIndex));
                }
                state.own(slot.allocator);
                state.own(slot.commands);

                MTL4::ArgumentTableDescriptor* tableDesc = MTL4::ArgumentTableDescriptor::alloc()->init();
                tableDesc->setMaxBufferBindCount(kArgumentBuffers);
                tableDesc->setLabel(temporaryString(std::format("indexed-draw.arguments.{}", slotIndex)));
                error = nullptr;
                slot.table = state.device->newArgumentTable(tableDesc, &error);
                tableDesc->release();
                if (slot.table == nullptr)
                {
                    return std::unexpected(std::format("argument table {}: {}", slotIndex, describe(error)));
                }
                state.own(slot.table);

                const uint64_t arenaBytes = uint64_t{ config.k } * kArenaAlignment;
                slot.arena = state.device->newBuffer(arenaBytes, MTL::ResourceStorageModeShared);
                if (slot.arena == nullptr)
                {
                    return std::unexpected(std::format("failed to allocate {} arena bytes for slot {}", arenaBytes, slotIndex));
                }
                state.own(slot.arena);
                slot.arena->setLabel(temporaryString(std::format("indexed-draw.arena.{}", slotIndex)));
                std::memset(slot.arena->contents(), 0, arenaBytes);
                state.residency->addAllocation(slot.arena);
                slot.arenaData = static_cast<std::byte*>(slot.arena->contents());
                slot.arenaAddress = slot.arena->gpuAddress();
                slot.arenaSize = arenaBytes;
            }

            state.residency->commit();

            // Upload the index buffer once using slot 0's allocator and command buffer.
            FrameSlot& setupSlot = state.slots[0];
            setupSlot.allocator->reset();
            setupSlot.commands->beginCommandBuffer(setupSlot.allocator);
            MTL4::ComputeCommandEncoder* copyEncoder = setupSlot.commands->computeCommandEncoder();
            copyEncoder->copyFromBuffer(indexStaging, 0, state.indices, 0, sizeof(kIndices));
            copyEncoder->endEncoding();
            setupSlot.commands->endCommandBuffer();
            if (const std::expected<void, std::string> uploaded = state.commitAndWait(setupSlot.commands, "index upload"); !uploaded)
            {
                return std::unexpected(uploaded.error());
            }
        }

        const MTL::GPUAddress indicesAddress = state.indices->gpuAddress();

        const auto runFrame = [&](uint32_t frameIndex) -> std::expected<double, std::string> {
            void* pool = objc_autoreleasePoolPush();
            const uint32_t slotIndex = frameIndex % kFrameSlots;
            FrameSlot& slot = state.slots[slotIndex];
            slot.allocator->reset();
            slot.arenaUsed = 0;

            MTL4::CommandBuffer* commands = slot.commands;
            const uint64_t start = hostTicks();
            commands->beginCommandBuffer(slot.allocator);
            MTL4::RenderCommandEncoder* encoder = commands->renderCommandEncoder(state.passes[slotIndex]);
            encoder->setArgumentTable(slot.table, MTL::RenderStageVertex);
            encoder->setRenderPipelineState(state.pipeline);
            encoder->setViewport(kViewport);
            encoder->setScissorRect(kScissor);
            for (uint32_t repetition = 0; repetition < config.k; ++repetition)
            {
                const DrawRoot root = drawRoot(repetition);
                slot.table->setAddress(slot.push(std::as_bytes(std::span(&root, 1))), 0);
                encoder->drawIndexedPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger{ 3 }, MTL::IndexTypeUInt16, indicesAddress, kIndexBytes);
            }
            encoder->endEncoding();
            commands->endCommandBuffer();
            const uint64_t end = hostTicks();

            const std::expected<void, std::string> committed = state.commitAndWait(commands, std::format("frame {}", frameIndex));
            objc_autoreleasePoolPop(pool);
            if (!committed)
            {
                return std::unexpected(committed.error());
            }
            return ticksToNanoseconds(end - start);
        };

        if (config.check)
        {
            if (const std::expected<double, std::string> frame = runFrame(0); !frame)
            {
                return std::unexpected(frame.error());
            }

            PoolScope pool;
            MTL::Buffer* staging = state.device->newBuffer(kTargetBytes, MTL::ResourceStorageModeShared);
            if (staging == nullptr)
            {
                return std::unexpected(std::string("failed to allocate readback buffer"));
            }
            state.own(staging);
            staging->setLabel(temporaryString("indexed-draw.readback"));
            state.residency->addAllocation(staging);
            state.residency->commit();

            FrameSlot& slot = state.slots[1];
            slot.allocator->reset();
            slot.commands->beginCommandBuffer(slot.allocator);
            MTL4::ComputeCommandEncoder* encoder = slot.commands->computeCommandEncoder();
            const MTL::Size extent = MTL::Size::Make(kTargetSize, kTargetSize, 1);
            encoder->copyFromTexture(state.targets[0], 0, 0, MTL::Origin::Make(0, 0, 0), extent, staging, 0, kTargetSize * 4, 0);
            encoder->endEncoding();
            slot.commands->endCommandBuffer();
            if (const std::expected<void, std::string> readback = state.commitAndWait(slot.commands, "readback"); !readback)
            {
                return std::unexpected(readback.error());
            }

            const auto* bytes = static_cast<const std::byte*>(staging->contents());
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
