//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanColorReadTests.cpp
/// @brief Tests Vulkan color attachment reads on the device: capability, heap slot recycling, pass recording and set pools.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/MessageScope.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanPipelines.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanSets.h"
#endif

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    constexpr uint32_t kEdge = 8;
    constexpr Extent3D kExtent{ kEdge, kEdge, 1 };
    constexpr Rect2D kArea{ 0, 0, kEdge, kEdge };
    constexpr Rect2D kLeft{ 0, 0, kEdge / 2, kEdge };
    constexpr Viewport kViewport{ .width = kEdge, .height = kEdge };
    constexpr Format kColorFormat = Format::RGBA16Float;
    constexpr ClearColor kClear{ 0.0f, 1.0f, 0.0f, 1.0f };
    constexpr std::array<uint16_t, 4> kClearedPixel{ 0, 0x3C00, 0, 0x3C00 };
    constexpr std::array<uint16_t, 4> kDrawnPixel{ 0x3400, 0x3800, 0x3A00, 0x3C00 };

    // Collects error messages across the process while it lives; declare before the device so teardown is covered too.
    class Errors
    {
      public:
        Errors() : m_scope(&collect, this)
        {
        }

        Errors(const Errors&) = delete;
        Errors& operator=(const Errors&) = delete;

        std::vector<std::string> messages()
        {
            const std::lock_guard lock(m_mutex);
            return m_messages;
        }

      private:
        static void collect(MessageSeverity severity, std::string_view message, void* user)
        {
            if (severity != MessageSeverity::Error)
            {
                return;
            }
            Errors& errors = *static_cast<Errors*>(user);
            const std::lock_guard lock(errors.m_mutex);
            errors.m_messages.emplace_back(message);
        }

        std::mutex m_mutex;
        std::vector<std::string> m_messages;
        // Declared last so the scope detaches and waits for in-flight calls before the state above is destroyed.
        test::MessageScope m_scope;
    };

    void checkNone(Errors& errors)
    {
        for (const std::string& message : errors.messages())
        {
            FAIL_CHECK(message);
        }
    }

    void requireColorAttachmentRead(Device device)
    {
        if (!device.capabilities().colorAttachmentRead)
        {
            SKIP("the Vulkan device does not report Capabilities::colorAttachmentRead");
        }
    }

    Texture colorReadTarget(Device device, std::string_view label = "test.colorread.target")
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = kColorFormat, .extent = kExtent, .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead, .label = label }
            ),
            "color-read texture"
        );
    }

    // Loads the standard library and marks `fsMain` with `readMask` so pipeline creation exercises the color-read bindings.
    ShaderLibrary standardLibraryWithColorReads(Device device, uint32_t readMask, std::string_view label)
    {
        const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), label), "shader library");
        if (readMask != 0)
        {
            const core::LookupStatus status = core::coreOf(device).pool<ShaderLibrary>().update(loaded, [&](core::ShaderLibraryRecord& record) {
                for (core::ShaderEntryRecord& entry : record.entries)
                {
                    if (entry.stage == core::ShaderStage::Fragment && entry.name == "fsMain")
                    {
                        entry.colorReads = readMask;
                    }
                }
            });
            REQUIRE(status == core::LookupStatus::Ok);
        }
        return loaded;
    }

    Pipeline standardPipeline(Device device, ShaderLibrary library, ColorWriteMask writeMask, std::string_view label)
    {
        const std::array targets{ ColorTarget{ .format = kColorFormat, .writeMask = writeMask } };
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = targets, .label = label }
            ),
            "graphics pipeline"
        );
    }

    std::array<uint16_t, 4> pixelAt(std::span<const std::byte> pixels, uint32_t x, uint32_t y)
    {
        std::array<uint16_t, 4> pixel{};
        const size_t offset = (size_t{ y } * kEdge + x) * sizeof(pixel);
        REQUIRE(pixels.size() >= offset + sizeof(pixel));
        std::memcpy(pixel.data(), pixels.data() + offset, sizeof(pixel));
        return pixel;
    }

#if !defined(ROJORHI_VULKAN_SETS)
    // Fails the Nth `vkWriteResourceDescriptorsEXT` call (1-based) on the device while it lives.
    class FailNthResourceWrite
    {
      public:
        FailNthResourceWrite(DeviceImpl& impl, uint32_t failOn) : m_impl(impl)
        {
            s_remaining = failOn;
            s_hit = false;
            s_native = impl.vkd.vkWriteResourceDescriptorsEXT;
            impl.vkd.vkWriteResourceDescriptorsEXT = &write;
        }

        ~FailNthResourceWrite()
        {
            m_impl.vkd.vkWriteResourceDescriptorsEXT = s_native;
        }

        FailNthResourceWrite(const FailNthResourceWrite&) = delete;
        FailNthResourceWrite& operator=(const FailNthResourceWrite&) = delete;

        bool hit() const
        {
            return s_hit;
        }

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        write(VkDevice device, uint32_t resourceCount, const VkResourceDescriptorInfoEXT* resources, const VkHostAddressRangeEXT* descriptors) noexcept
        {
            if (s_remaining != 0 && --s_remaining == 0)
            {
                s_hit = true;
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            return s_native(device, resourceCount, resources, descriptors);
        }

        DeviceImpl& m_impl;
        static inline uint32_t s_remaining = 0;
        static inline bool s_hit = false;
        static inline PFN_vkWriteResourceDescriptorsEXT s_native = nullptr;
    };
#endif
} // namespace

TEST_CASE("colorAttachmentRead agrees with the device's local read feature and slot room", "[vulkan][colorread]")
{
    Errors errors;
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        const DeviceImpl& impl = DeviceImpl::of(*created);
        const Capabilities& capabilities = created->capabilities();
        const bool localRead = hasLocalRead(impl.floor);
#if defined(ROJORHI_VULKAN_SETS)
        const HeapSlots expected = setSlots(impl.floor.properties, localRead);
        CHECK(capabilities.colorAttachmentRead == expected.colorAttachmentRead);
        CHECK(capabilities.maxViews == expected.views);
        CHECK((impl.globalSet.colorReadSetLayout != VK_NULL_HANDLE) == capabilities.colorAttachmentRead);
        CHECK((impl.globalSet.colorReadPipelineLayout != VK_NULL_HANDLE) == capabilities.colorAttachmentRead);
#else
        const HeapSlots expected = heapSlots(impl.floor.properties.descriptorHeap, localRead);
        CHECK(capabilities.colorAttachmentRead == expected.colorAttachmentRead);
        CHECK(capabilities.maxViews == expected.views);
        CHECK(impl.heaps.resourceLayout.colorReadSlots == expected.colorReads);
        CHECK((impl.heaps.resourceLayout.colorReadOffset != 0) == capabilities.colorAttachmentRead);
#endif
        destroyDevice(*created);
    }
    checkNone(errors);
}

#if !defined(ROJORHI_VULKAN_SETS)
TEST_CASE("an AttachmentRead texture holds one color-read slot per attachment view until retirement", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        constexpr uint32_t framesInFlight = 2;
        test::GpuKit kit(framesInFlight);
        requireColorAttachmentRead(kit.device);
        DeviceImpl& impl = DeviceImpl::of(kit.device);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 0);

        const TextureDesc desc{ .type = TextureType::Tex2DArray,
                                .format = Format::RGBA8Unorm,
                                .extent = { 4, 4, 1 },
                                .mips = 2,
                                .layers = 3,
                                .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                .label = "test.colorread.slots" };
        const Texture texture = test::requireCreated(kit.device.createTexture(desc), "color-read texture");
        const NativeTexture* payload = texturePayload(impl.core, texture);
        REQUIRE(payload != nullptr);
        CHECK(payload->attachmentRead);
        CHECK(payload->colorReadSlotCount == 6);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 6);

        // Slots stay occupied after destroy until the open frame retires.
        kit.device.destroy(texture);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 6);
        for (uint32_t frame = 0; frame < framesInFlight; ++frame)
        {
            kit.nextFrame();
        }
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 0);

        const Texture reused = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = Format::RGBA8Unorm,
                             .extent = { 4, 4, 1 },
                             .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                             .label = "test.colorread.reused" }
            ),
            "reused color-read texture"
        );
        const NativeTexture* reusedPayload = texturePayload(impl.core, reused);
        REQUIRE(reusedPayload != nullptr);
        CHECK(reusedPayload->colorReadSlotCount == 1);
        CHECK(colorReadSlot(*reusedPayload, 0, 0) < 6);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 1);
        kit.device.destroy(reused);
    }
    checkNone(errors);
}

TEST_CASE("a full color-read descriptor range returns OutOfMemory and releases partial work", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        constexpr uint32_t framesInFlight = 2;
        test::GpuKit kit(framesInFlight);
        requireColorAttachmentRead(kit.device);
        DeviceImpl& impl = DeviceImpl::of(kit.device);
        REQUIRE(impl.heaps.resourceLayout.colorReadSlots == kColorReadSlots);

        std::vector<Texture> held;
        held.reserve(66);
        // 63 textures of 4 mips by 16 layers take 4,032 slots; one more of 3 mips by 20 layers reaches 4,092, leaving 4.
        const TextureDesc bulkDesc{ .type = TextureType::Tex2DArray,
                                    .format = Format::RGBA8Unorm,
                                    .extent = { 8, 8, 1 },
                                    .mips = 4,
                                    .layers = 16,
                                    .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                    .label = "test.colorread.bulk" };
        for (uint32_t i = 0; i < 63; ++i)
        {
            held.push_back(test::requireCreated(kit.device.createTexture(bulkDesc), "bulk color-read texture"));
        }
        const TextureDesc tailDesc{ .type = TextureType::Tex2DArray,
                                    .format = Format::RGBA8Unorm,
                                    .extent = { 8, 8, 1 },
                                    .mips = 3,
                                    .layers = 20,
                                    .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                    .label = "test.colorread.tail" };
        held.push_back(test::requireCreated(kit.device.createTexture(tailDesc), "tail color-read texture"));
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 4'092);

        // Requesting 8 slots when 4 remain must fail with OutOfMemory and release both the 4 partial slots and the views.
        const TextureDesc overDesc{ .type = TextureType::Tex2DArray,
                                    .format = Format::RGBA8Unorm,
                                    .extent = { 4, 4, 1 },
                                    .mips = 2,
                                    .layers = 4,
                                    .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                    .label = "test.colorread.overflow" };
        const PlacementRequirements req = kit.device.placementRequirements(overDesc);
        const Heap heap =
            test::requireCreated(kit.device.createHeap({ .size = req.size, .memory = Memory::Gpu, .label = "test.colorread.heap" }), "overflow heap");
        const uint64_t callsBefore = kit.device.counters().nativeCreateCalls;
        const uint64_t writesBefore = kit.device.counters().descriptorWrites;
        const Result<Texture> partialFail = kit.device.createTexture(overDesc, {}, { .heap = heap });
        REQUIRE_FALSE(partialFail.has_value());
        CHECK(partialFail.error().category == ErrorCategory::OutOfMemory);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 4'092);
        // 8 views created and 8 destroyed; the image never enters the texture pool.
        CHECK(kit.device.counters().nativeCreateCalls == callsBefore + 8 + 8);
        CHECK(kit.device.counters().descriptorWrites == writesBefore);
        kit.device.destroy(heap);

        // Filling the last 4 slots succeeds; one more slot is OutOfMemory.
        const TextureDesc capDesc{ .type = TextureType::Tex2DArray,
                                   .format = Format::RGBA8Unorm,
                                   .extent = { 4, 4, 1 },
                                   .mips = 2,
                                   .layers = 2,
                                   .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                   .label = "test.colorread.cap" };
        held.push_back(test::requireCreated(kit.device.createTexture(capDesc), "cap color-read texture"));
        CHECK(impl.heaps.colorReadSlots.assignedCount() == kColorReadSlots);

        const TextureDesc oneDesc{ .format = Format::RGBA8Unorm,
                                   .extent = { 4, 4, 1 },
                                   .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                   .label = "test.colorread.one" };
        const Result<Texture> fullFail = kit.device.createTexture(oneDesc);
        REQUIRE_FALSE(fullFail.has_value());
        CHECK(fullFail.error().category == ErrorCategory::OutOfMemory);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == kColorReadSlots);

        // Destroying one texture keeps the range full until retirement; once retired, a new creation succeeds.
        kit.device.destroy(held.back());
        held.pop_back();
        const Result<Texture> stillFull = kit.device.createTexture(oneDesc);
        REQUIRE_FALSE(stillFull.has_value());
        CHECK(stillFull.error().category == ErrorCategory::OutOfMemory);
        for (uint32_t frame = 0; frame < framesInFlight; ++frame)
        {
            kit.nextFrame();
        }
        CHECK(impl.heaps.colorReadSlots.assignedCount() == kColorReadSlots - 4);
        held.push_back(test::requireCreated(kit.device.createTexture(oneDesc), "post-retire color-read texture"));
        CHECK(impl.heaps.colorReadSlots.assignedCount() == kColorReadSlots - 3);

        for (const Texture texture : held)
        {
            kit.device.destroy(texture);
        }
    }
    checkNone(errors);
}

TEST_CASE("an AttachmentRead texture counts its heap descriptor writes on success only", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        requireColorAttachmentRead(kit.device);
        DeviceImpl& impl = DeviceImpl::of(kit.device);

        const uint64_t plainBefore = kit.device.counters().descriptorWrites;
        const Texture plain = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .type = TextureType::Tex2DArray,
                             .format = Format::RGBA8Unorm,
                             .extent = { 4, 4, 1 },
                             .mips = 2,
                             .layers = 3,
                             .usage = TextureUsage::RenderTarget,
                             .label = "test.colorread.plainCounts" }
            ),
            "plain texture"
        );
        CHECK(kit.device.counters().descriptorWrites == plainBefore);

        const TextureDesc readableDesc{ .type = TextureType::Tex2DArray,
                                        .format = Format::RGBA8Unorm,
                                        .extent = { 4, 4, 1 },
                                        .mips = 2,
                                        .layers = 3,
                                        .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead,
                                        .label = "test.colorread.counts" };
        const uint64_t readableBefore = kit.device.counters().descriptorWrites;
        const Texture readable = test::requireCreated(kit.device.createTexture(readableDesc), "color-read texture");
        CHECK(kit.device.counters().descriptorWrites == readableBefore + 6);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 6);

        const uint64_t failedBefore = kit.device.counters().descriptorWrites;
        {
            const FailNthResourceWrite fail(impl, 3);
            const Result<Texture> failed = kit.device.createTexture(readableDesc);
            REQUIRE_FALSE(failed.has_value());
            CHECK(failed.error().category == ErrorCategory::OutOfMemory);
            CHECK(fail.hit());
        }
        CHECK(kit.device.counters().descriptorWrites == failedBefore);
        CHECK(impl.heaps.colorReadSlots.assignedCount() == 6);

        kit.device.destroy(readable);
        kit.device.destroy(plain);
    }
    checkNone(errors);
}
#endif

TEST_CASE("a pass with a readInPass attachment clears, stores and runs with no validation message", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        requireColorAttachmentRead(kit.device);
        const Texture target = colorReadTarget(kit.device);
        const ShaderLibrary writeLib = standardLibraryWithColorReads(kit.device, 0, "test.colorread.writeLib");
        const ShaderLibrary readLib = standardLibraryWithColorReads(kit.device, 1u, "test.colorread.readLib");
        const Pipeline writer = standardPipeline(kit.device, writeLib, ColorWriteMask::All, "test.colorread.writer");
        const Pipeline reader = standardPipeline(kit.device, readLib, ColorWriteMask::None, "test.colorread.reader");

        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear, .readInPass = true } };
        CommandList list = kit.list(QueueType::Graphics, "test.colorread.pass");
        test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.colorread.pass" });
        list.setViewport(kViewport);
        list.setScissor(kLeft);
        list.setPipeline(writer);
        list.draw(3);
        list.colorReadBarrier();
        list.setScissor(kArea);
        list.setPipeline(reader);
        list.draw(3);
        list.endRenderPass();
        test::transition(list, target, Layout::AttachmentRead, Layout::CopySrc);
        kit.run(std::array{ list });

        const std::vector<std::byte> pixels = kit.readTexture(target, TextureRegion{ .extent = kExtent }, kColorFormat);
        CHECK(pixelAt(pixels, 1, 1) == kDrawnPixel);
        CHECK(pixelAt(pixels, kEdge - 2, 1) == kClearedPixel);

        kit.device.destroy(reader);
        kit.device.destroy(writer);
        kit.device.destroy(readLib);
        kit.device.destroy(writeLib);
        kit.device.destroy(target);
    }
    checkNone(errors);
}

#if defined(ROJORHI_VULKAN_SETS)
TEST_CASE("two reading passes and a reused command list bind set 1 and reset their descriptor pool", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        constexpr uint32_t framesInFlight = 2;
        test::GpuKit kit(framesInFlight);
        requireColorAttachmentRead(kit.device);
        const Texture first = colorReadTarget(kit.device, "test.colorread.first");
        const Texture second = colorReadTarget(kit.device, "test.colorread.second");
        const ShaderLibrary writeLib = standardLibraryWithColorReads(kit.device, 0, "test.colorread.writeLib");
        const ShaderLibrary readLib = standardLibraryWithColorReads(kit.device, 1u, "test.colorread.readLib");
        const Pipeline writer = standardPipeline(kit.device, writeLib, ColorWriteMask::All, "test.colorread.writer");
        const Pipeline reader = standardPipeline(kit.device, readLib, ColorWriteMask::None, "test.colorread.reader");

        CommandList list = kit.list(QueueType::Graphics, "test.colorread.twoPasses");
        const CommandListImpl* firstListPtr = &CommandListImpl::of(list);
        CHECK(firstListPtr->native.colorReadSets.pools.empty());

        test::transition(list, first, Layout::Undefined, Layout::AttachmentRead);
        test::transition(list, second, Layout::Undefined, Layout::AttachmentRead);

        const std::array firstColors{ ColorAttachment{ .texture = first, .load = LoadOp::Clear, .clear = kClear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = kArea, .label = "pass1" });
        list.setViewport(kViewport);
        list.setScissor(kArea);
        list.setPipeline(writer);
        list.draw(3);
        list.colorReadBarrier();
        // First reading pipeline bind in the pass binds set 1; switching back and forth keeps it bound.
        list.setPipeline(reader);
        CHECK(firstListPtr->native.passColorReadSetBound);
        const uint64_t callsBeforeSecondBind = firstListPtr->core.counts.nativeRecordCalls;
        list.setPipeline(writer);
        list.setPipeline(reader);
        // Two pipeline binds and two topology sets, no second set-1 bind.
        CHECK(firstListPtr->core.counts.nativeRecordCalls == callsBeforeSecondBind + 4);
        list.draw(3);
        list.endRenderPass();
        CHECK(firstListPtr->native.passColorReadSet == VK_NULL_HANDLE);
        CHECK_FALSE(firstListPtr->native.passColorReadSetBound);

        const std::array between{ GlobalBarrier{ .srcStage = Stage::ColorAttachment,
                                                 .srcAccess = Access::ColorAttachmentWrite,
                                                 .dstStage = Stage::ColorAttachment,
                                                 .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite } };
        list.barrier(between);

        const std::array secondColors{ ColorAttachment{ .texture = second, .load = LoadOp::Clear, .clear = kClear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = secondColors, .area = kArea, .label = "pass2" });
        list.setViewport(kViewport);
        list.setScissor(kArea);
        list.colorReadBarrier();
        list.setPipeline(reader);
        list.draw(3);
        list.endRenderPass();

        CHECK(firstListPtr->native.colorReadSets.pools.size() == 1);
        CHECK(firstListPtr->native.colorReadSets.poolIndex == 0);
        CHECK(firstListPtr->native.colorReadSets.usedInPool == 2);
        kit.run(std::array{ list });

        // Frame 3 reuses frame 1's slot, resetting both the command pool and the color-read descriptor pool.
        for (uint32_t frame = 0; frame < framesInFlight; ++frame)
        {
            kit.nextFrame();
        }
        CommandList reused = kit.list(QueueType::Graphics, "test.colorread.reused");
        const CommandListImpl* reusedPtr = &CommandListImpl::of(reused);
        CHECK(reusedPtr == firstListPtr);
        CHECK(reusedPtr->native.colorReadSets.pools.size() == 1);
        CHECK(reusedPtr->native.colorReadSets.poolIndex == 0);
        CHECK(reusedPtr->native.colorReadSets.usedInPool == 0);
        CHECK_FALSE(reusedPtr->native.colorReadSets.used);

        reused.barrier(between);
        reused.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = kArea, .label = "pass3" });
        reused.setViewport(kViewport);
        reused.setScissor(kArea);
        reused.colorReadBarrier();
        reused.setPipeline(reader);
        reused.draw(3);
        reused.endRenderPass();
        CHECK(reusedPtr->native.colorReadSets.pools.size() == 1);
        CHECK(reusedPtr->native.colorReadSets.usedInPool == 1);
        kit.run(std::array{ reused });

        kit.device.destroy(reader);
        kit.device.destroy(writer);
        kit.device.destroy(readLib);
        kit.device.destroy(writeLib);
        kit.device.destroy(second);
        kit.device.destroy(first);
    }
    checkNone(errors);
}

TEST_CASE("reading render passes fold their descriptor writes into counters at submission", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        constexpr uint32_t framesInFlight = 2;
        test::GpuKit kit(framesInFlight);
        requireColorAttachmentRead(kit.device);
        const Texture first = colorReadTarget(kit.device, "test.colorread.countFirst");
        const Texture second = colorReadTarget(kit.device, "test.colorread.countSecond");
        const Texture plain = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = kColorFormat, .extent = kExtent, .usage = TextureUsage::RenderTarget, .label = "test.plain" }),
            "plain texture"
        );
        const uint64_t writesBefore = kit.device.counters().descriptorWrites;

        CommandList list = kit.list(QueueType::Graphics, "test.colorread.counts");
        const CommandListImpl* listPtr = &CommandListImpl::of(list);
        CHECK(listPtr->native.descriptorWrites == 0);
        test::transition(list, first, Layout::Undefined, Layout::AttachmentRead);
        test::transition(list, second, Layout::Undefined, Layout::AttachmentRead);
        test::transition(list, plain, Layout::Undefined, Layout::ColorAttachment);

        const std::array twoColors{
            ColorAttachment{ .texture = first, .load = LoadOp::Clear, .clear = kClear, .readInPass = true },
            ColorAttachment{ .texture = second, .load = LoadOp::Clear, .clear = kClear, .readInPass = true },
        };
        list.beginRenderPass(RenderPassDesc{ .colors = twoColors, .area = kArea, .label = "twoReads" });
        list.endRenderPass();

        const std::array between{ GlobalBarrier{ .srcStage = Stage::ColorAttachment,
                                                 .srcAccess = Access::ColorAttachmentWrite,
                                                 .dstStage = Stage::ColorAttachment,
                                                 .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite } };
        list.barrier(between);

        const std::array oneColor{ ColorAttachment{ .texture = first, .load = LoadOp::Clear, .clear = kClear, .readInPass = true } };
        list.beginRenderPass(RenderPassDesc{ .colors = oneColor, .area = kArea, .label = "oneRead" });
        list.endRenderPass();

        const std::array plainColors{ ColorAttachment{ .texture = plain, .load = LoadOp::Clear, .clear = kClear } };
        list.beginRenderPass(RenderPassDesc{ .colors = plainColors, .area = kArea, .label = "noRead" });
        list.endRenderPass();

        CHECK(listPtr->native.descriptorWrites == 3);
        CHECK(kit.device.counters().descriptorWrites == writesBefore);
        kit.run(std::array{ list });
        CHECK(kit.device.counters().descriptorWrites == writesBefore + 3);

        CommandList ordinary = kit.list(QueueType::Graphics, "test.colorread.ordinaryCount");
        ordinary.barrier(between);
        ordinary.beginRenderPass(RenderPassDesc{ .colors = plainColors, .area = kArea, .label = "plainOnly" });
        ordinary.endRenderPass();
        CHECK(CommandListImpl::of(ordinary).native.descriptorWrites == 0);
        kit.run(std::array{ ordinary });
        CHECK(kit.device.counters().descriptorWrites == writesBefore + 3);

        for (uint32_t frame = 0; frame < framesInFlight; ++frame)
        {
            kit.nextFrame();
        }
        CommandList reused = kit.list(QueueType::Graphics, "test.colorread.reusedCount");
        CHECK(&CommandListImpl::of(reused) == listPtr);
        CHECK(CommandListImpl::of(reused).native.descriptorWrites == 0);
        kit.run(std::array{ reused });
        CHECK(kit.device.counters().descriptorWrites == writesBefore + 3);

        kit.device.destroy(plain);
        kit.device.destroy(second);
        kit.device.destroy(first);
    }
    checkNone(errors);
}

TEST_CASE("a command list with more reading passes than one descriptor pool holds allocates a second pool", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        struct ReadStoreRoot
        {
            Addr destination;
            uint32_t edge;
            uint32_t pad = 0;
        };
        static_assert(sizeof(ReadStoreRoot) == 16);
        static_assert(offsetof(ReadStoreRoot, destination) == 0);
        static_assert(offsetof(ReadStoreRoot, edge) == 8);

        constexpr uint32_t framesInFlight = 2;
        constexpr uint32_t kPasses = ListColorReadSets::kSetsPerPool + 2;
        constexpr uint32_t kPixels = kEdge * kEdge;
        constexpr uint64_t kPassBytes = uint64_t{ kPixels } * 4u * sizeof(float);
        constexpr uint64_t kTotalBytes = kPasses * kPassBytes;

        test::GpuKit kit(framesInFlight);
        requireColorAttachmentRead(kit.device);
        const std::array attachments{
            colorReadTarget(kit.device, "test.colorread.manyPasses0"),
            colorReadTarget(kit.device, "test.colorread.manyPasses1"),
        };
        const ShaderLibrary oracle =
            test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("ColorReadOracle"), "ColorReadOracle"), "ColorReadOracle library");
        const std::array colorTargets{ ColorTarget{ .format = kColorFormat, .writeMask = ColorWriteMask::None } };
        const Pipeline reader = test::requireCreated(
            kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { oracle, "fullscreenVertexMain" },
                                      .fragment = { oracle, "readStoreFragmentMain" },
                                      .colors = colorTargets,
                                      .label = "test.colorread.poolReader" }
            ),
            "readStore pipeline"
        );

        const auto passColor = [](uint32_t round, uint32_t pass) {
            const uint32_t index = round * kPasses + pass + 1;
            return ClearColor{ static_cast<float>(index) * 0.25f, static_cast<float>(pass + 1) * 0.125f, (pass + round) % 2 == 0 ? 0.5f : 1.5f, 1.0f };
        };
        const std::vector<float> sentinelFloats(kPasses * kPixels * 4u, -1.0f);
        const std::span<const std::byte> sentinelBytes = std::as_bytes(std::span(sentinelFloats));
        const std::array between{ GlobalBarrier{ .srcStage = Stage::ColorAttachment | Stage::FragmentShader,
                                                 .srcAccess = Access::ColorAttachmentWrite | Access::ColorAttachmentRead,
                                                 .dstStage = Stage::ColorAttachment,
                                                 .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite } };

        const auto recordAndCheck = [&](uint32_t round, CommandList list, const CommandListImpl* listPtr) {
            const Buffer output = kit.buffer(kTotalBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes);
            const Buffer readback = kit.buffer(kTotalBytes, Memory::Readback);
            if (round == 0)
            {
                test::transition(list, attachments[0], Layout::Undefined, Layout::AttachmentRead);
                test::transition(list, attachments[1], Layout::Undefined, Layout::AttachmentRead);
            }
            for (uint32_t pass = 0; pass < kPasses; ++pass)
            {
                if (round > 0 || pass > 0)
                {
                    list.barrier(between);
                }
                const ClearColor clear = passColor(round, pass);
                const std::array colors{ ColorAttachment{
                    .texture = attachments[(pass + round) % 2], .load = LoadOp::Clear, .store = StoreOp::Store, .clear = clear, .readInPass = true } };
                list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "many" });
                list.setViewport(kViewport);
                list.setScissor(kArea);
                list.colorReadBarrier();
                list.setPipeline(reader);
                const uint64_t offset = uint64_t{ pass } * kPassBytes;
                list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output) + offset, .edge = kEdge });
                const std::array accesses{ ResourceAccess{
                    .buffer = output, .offset = offset, .size = kPassBytes, .stage = Stage::FragmentShader, .access = Access::ShaderWrite } };
                list.declareAccess(accesses);
                list.draw(3);
                list.endRenderPass();
            }
            CHECK(listPtr->native.colorReadSets.pools.size() == 2);
            CHECK(listPtr->native.colorReadSets.poolIndex == 1);
            CHECK(listPtr->native.colorReadSets.usedInPool == 2);

            const std::array toCopy{ BufferBarrier{ .buffer = output,
                                                    .size = kTotalBytes,
                                                    .srcStage = Stage::FragmentShader,
                                                    .srcAccess = Access::ShaderWrite,
                                                    .dstStage = Stage::Copy,
                                                    .dstAccess = Access::CopyRead } };
            list.barrier({}, toCopy);
            list.copyBuffer(output, 0, readback, 0, kTotalBytes);
            kit.run(std::array{ list });

            const std::vector<std::byte> bytes = kit.read(readback);
            REQUIRE(bytes.size() == kTotalBytes);
            for (uint32_t pass = 0; pass < kPasses; ++pass)
            {
                const ClearColor clear = passColor(round, pass);
                const std::array<float, 4> expected{ clear.r, clear.g, clear.b, clear.a };
                const auto expectedBits = std::bit_cast<std::array<uint32_t, 4>>(expected);
                for (uint32_t pixel = 0; pixel < kPixels; ++pixel)
                {
                    std::array<float, 4> actual{};
                    const size_t offset = (size_t{ pass } * kPixels + pixel) * sizeof(actual);
                    std::memcpy(actual.data(), bytes.data() + offset, sizeof(actual));
                    if (std::bit_cast<std::array<uint32_t, 4>>(actual) != expectedBits)
                    {
                        CAPTURE(round, pass, pixel, actual[0], actual[1], actual[2], actual[3], expected[0], expected[1], expected[2], expected[3]);
                        FAIL_CHECK("pool rollover pass read back unexpected color");
                        break;
                    }
                }
            }
        };

        CommandList list = kit.list(QueueType::Graphics, "test.colorread.overflowPool");
        const CommandListImpl* listPtr = &CommandListImpl::of(list);
        recordAndCheck(0, list, listPtr);

        for (uint32_t frame = 0; frame < framesInFlight; ++frame)
        {
            kit.nextFrame();
        }
        CommandList reused = kit.list(QueueType::Graphics, "test.colorread.afterOverflow");
        const CommandListImpl* reusedPtr = &CommandListImpl::of(reused);
        CHECK(reusedPtr == listPtr);
        CHECK(reusedPtr->native.colorReadSets.pools.size() == 2);
        CHECK(reusedPtr->native.colorReadSets.poolIndex == 0);
        CHECK(reusedPtr->native.colorReadSets.usedInPool == 0);
        CHECK_FALSE(reusedPtr->native.colorReadSets.used);
        recordAndCheck(1, reused, reusedPtr);

        kit.device.destroy(reader);
        kit.device.destroy(oracle);
        kit.device.destroy(attachments[1]);
        kit.device.destroy(attachments[0]);
    }
    checkNone(errors);
}
#endif

TEST_CASE("a pass without readInPass allocates no color-read pool and pushes no color-read indices", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const Texture target = test::requireCreated(
            kit.device.createTexture(TextureDesc{ .format = kColorFormat, .extent = kExtent, .usage = TextureUsage::RenderTarget, .label = "test.plain" }),
            "plain color texture"
        );
        CommandList list = kit.list(QueueType::Graphics, "test.colorread.plainPass");
        const CommandListImpl& impl = CommandListImpl::of(list);
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        const uint64_t callsBefore = impl.core.counts.nativeRecordCalls;
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kClear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "plain" });
        list.endRenderPass();
        const uint64_t callsAfter = impl.core.counts.nativeRecordCalls;

        // vkCmdBeginRendering, stencil ref, blend constants, depth bias, vkCmdEndRendering: no push data or set bind.
        CHECK(callsAfter - callsBefore == 5);
#if defined(ROJORHI_VULKAN_SETS)
        CHECK(impl.native.colorReadSets.pools.empty());
        CHECK_FALSE(impl.native.colorReadSets.used);
        CHECK(impl.native.passColorReadSet == VK_NULL_HANDLE);
#else
        CHECK(DeviceImpl::of(kit.device).heaps.colorReadSlots.assignedCount() == 0);
#endif
        kit.run(std::array{ list });
        kit.device.destroy(target);
    }
    checkNone(errors);
}

TEST_CASE("a Vulkan library's colorreads line reaches the entry and pipeline records", "[vulkan][colorread]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        std::vector<std::byte> blob = test::standardLibrary();
        const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
        const size_t at = text.find("\nspirv ");
        REQUIRE(at != std::string_view::npos);
        constexpr std::string_view kLine = "colorreads fsMain 1\n";
        const auto* bytes = reinterpret_cast<const std::byte*>(kLine.data());
        blob.insert(blob.begin() + static_cast<std::ptrdiff_t>(at + 1), bytes, bytes + kLine.size());

        const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(blob, "test.colorread.line"), "shader library");
        core::DeviceCore& core = DeviceImpl::of(kit.device).core;
        const core::ShaderLibraryRecord* libRecord = core.pool<ShaderLibrary>().lookup(library).record;
        REQUIRE(libRecord != nullptr);
        bool sawFragment = false;
        for (const core::ShaderEntryRecord& entry : libRecord->entries)
        {
            if (entry.stage == core::ShaderStage::Fragment && entry.name == "fsMain")
            {
                sawFragment = true;
                CHECK(entry.colorReads == 1);
            }
            else
            {
                CHECK(entry.colorReads == 0);
            }
        }
        CHECK(sawFragment);
        if (kit.device.capabilities().colorAttachmentRead)
        {
            const Pipeline pipeline = standardPipeline(kit.device, library, ColorWriteMask::None, "test.colorread.linePipe");
#ifndef NDEBUG
            const core::PipelineRecord* pipeRecord = core.pool<Pipeline>().lookup(pipeline).record;
            REQUIRE(pipeRecord != nullptr);
            CHECK(pipeRecord->colorReads == 1);
#endif
            kit.device.destroy(pipeline);
        }
        kit.device.destroy(library);
    }
    checkNone(errors);
}
