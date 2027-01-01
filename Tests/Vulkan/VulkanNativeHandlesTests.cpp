//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanNativeHandlesTests.cpp
/// @brief Tests the native objects and adapter identity the Vulkan parity recorder reads.
//----------------------------------------------------------------------------------------------------------------------
#if defined(_WIN32)

#include "NativeHandles.h"

#include "Core/Recording.h"
#include "Support/RequireCreated.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kFramesInFlight = 2;

    Device makeDevice(bool scopeTimings = false)
    {
        const Result<Device> created = createDevice({ .scopeTimings = scopeTimings, .framesInFlight = kFramesInFlight, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }
} // namespace

TEST_CASE("Vulkan native resource lookups return the live objects and reject destroyed handles", "[vulkan]")
{
    Device device = makeDevice();
    DeviceImpl& impl = DeviceImpl::of(device);
    const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 256, .label = "test.buffer" }), "buffer");
    const Texture texture = test::requireCreated(
        device.createTexture(
            { .type = TextureType::Tex2D, .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled, .label = "test.texture" }
        ),
        "texture"
    );
    const Texture renderTarget = test::requireCreated(
        device.createTexture(
            { .type = TextureType::Tex2D,
              .format = Format::RGBA8Unorm,
              .extent = { 4, 4, 1 },
              .usage = TextureUsage::RenderTarget,
              .label = "test.renderTarget" }
        ),
        "render target"
    );
    const Heap heap = test::requireCreated(device.createHeap({ .size = 65'536, .label = "test.heap" }), "heap");

    vulkan::NativeBufferInfo bufferInfo;
    const VkBuffer nativeBuffer = vulkan::nativeBuffer(device, buffer, &bufferInfo);
    CHECK(nativeBuffer != VK_NULL_HANDLE);
    CHECK(nativeBuffer == vulkan::bufferPayload(impl.core, buffer)->buffer);
    CHECK(bufferInfo.size == 256);
    CHECK(bufferInfo.usage == vulkan::bufferCreateInfo(256).usage);

    vulkan::NativeTextureInfo textureInfo{};
    const VkImage nativeTexture = vulkan::nativeTexture(device, texture, &textureInfo);
    CHECK(nativeTexture != VK_NULL_HANDLE);
    CHECK(nativeTexture == static_cast<const vulkan::NativeTexture*>(impl.core.pool<Texture>().native(texture))->image);
    CHECK(textureInfo.image.format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(textureInfo.image.flags == VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    CHECK(textureInfo.attachmentViewCount == 0);

    vulkan::NativeTextureInfo targetInfo{};
    CHECK(vulkan::nativeTexture(device, renderTarget, &targetInfo) != VK_NULL_HANDLE);
    CHECK(targetInfo.image.format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(targetInfo.image.flags == 0u);

    const VkDeviceMemory nativeHeap = vulkan::nativeHeap(device, heap);
    CHECK(nativeHeap != VK_NULL_HANDLE);
    CHECK(nativeHeap == static_cast<const vulkan::HeapPayload*>(impl.core.pool<Heap>().native(heap))->memory.memory);

    for (const QueueType type : { QueueType::Graphics, QueueType::Compute, QueueType::Copy })
    {
        vulkan::NativeQueueInfo info{};
        const VkQueue queue = vulkan::nativeQueue(device, type, &info);
        const QueueImpl& expected = QueueImpl::of(device.queue(type));
        CHECK(queue != VK_NULL_HANDLE);
        CHECK(queue == expected.native);
        CHECK(info.family == expected.slot.family);
        CHECK(info.index == expected.slot.index);
        CHECK(info.flags == expected.slot.familyFlags);
    }

    device.destroy(buffer);
    device.destroy(renderTarget);
    device.destroy(texture);
    device.destroy(heap);
    CHECK(vulkan::nativeBuffer(device, buffer) == VK_NULL_HANDLE);
    CHECK(vulkan::nativeTexture(device, renderTarget) == VK_NULL_HANDLE);
    CHECK(vulkan::nativeTexture(device, texture) == VK_NULL_HANDLE);
    CHECK(vulkan::nativeHeap(device, heap) == VK_NULL_HANDLE);
    CHECK(vulkan::nativeBuffer(device, {}) == VK_NULL_HANDLE);
    CHECK(vulkan::nativeTexture(device, Texture{ buffer.bits }) == VK_NULL_HANDLE);
    destroyDevice(device);
}

TEST_CASE("Vulkan native inventory includes every frame slot's arena pages and pooled command buffers", "[vulkan]")
{
    Device device = makeDevice();
    DeviceImpl& impl = DeviceImpl::of(device);
    using vulkan::OwnBufferRole;
    CHECK(vulkan::nativeOwnBuffers(device, OwnBufferRole::ArenaPage).empty());
    CHECK(vulkan::nativeCommandLists(device).empty());

    std::vector<VkBuffer> pages;
    std::vector<VkCommandBuffer> commands;
#if defined(ROJORHI_VULKAN_SETS)
    std::vector<VkDeviceSize> offsets;
#endif
    for (int frame = 0; frame < 2; ++frame)
    {
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        const std::array<std::byte, 16> bytes{};
        (void)list.uploadFrameData(bytes);
        pages.push_back(vulkan::bufferPayload(impl.core, core::coreOf(list).page.buffer)->buffer);
#if defined(ROJORHI_VULKAN_SETS)
        offsets.push_back(vulkan::bufferPayload(impl.core, core::coreOf(list).page.buffer)->offset);
#endif
        commands.push_back(CommandListImpl::of(list).native.commands);
        list.end();
        device.queue(QueueType::Graphics).submit(std::array{ list });
        device.endFrame();
    }
#if defined(ROJORHI_VULKAN_SETS)
    // Pages are ranges of their memory's one buffer, so a page is its buffer and its offset.
    REQUIRE((pages.front() != pages.back() || offsets.front() != offsets.back()));
#else
    REQUIRE(pages.front() != pages.back());
#endif
    REQUIRE(commands.front() != commands.back());
    const auto foundPages = vulkan::nativeOwnBuffers(device, OwnBufferRole::ArenaPage);
    REQUIRE(foundPages.size() == pages.size());
    for (const VkBuffer page : pages)
    {
        CHECK(page != VK_NULL_HANDLE);
        CHECK(std::ranges::find(foundPages, page, &vulkan::NativeBufferInfo::buffer) != foundPages.end());
    }
#if defined(ROJORHI_VULKAN_SETS)
    for (const VkDeviceSize offset : offsets)
    {
        CHECK(std::ranges::find(foundPages, offset, &vulkan::NativeBufferInfo::offset) != foundPages.end());
    }
#endif
    const auto foundLists = vulkan::nativeCommandLists(device);
    REQUIRE(foundLists.size() == commands.size());
    for (const VkCommandBuffer buffer : commands)
    {
        CHECK(buffer != VK_NULL_HANDLE);
        CHECK(std::ranges::find(foundLists, buffer, &vulkan::NativeCommandList::buffer) != foundLists.end());
    }
    destroyDevice(device);
}

TEST_CASE("Vulkan native inventory returns the device's descriptor heaps, zero record and frame semaphore", "[vulkan]")
{
    Device device = makeDevice();
    const DeviceImpl& impl = DeviceImpl::of(device);
    using vulkan::OwnBufferRole;
#if defined(ROJORHI_VULKAN_SETS)
    // A `sets` build has no descriptor heap.
    CHECK(vulkan::nativeOwnBuffers(device, OwnBufferRole::ResourceHeap).empty());
    CHECK(vulkan::nativeOwnBuffers(device, OwnBufferRole::SamplerHeap).empty());
    const std::array roles{ OwnBufferRole::ZeroRecord };
    const std::array expected{ impl.zeroRecord.buffer };
#else
    const std::array roles{ OwnBufferRole::ResourceHeap, OwnBufferRole::SamplerHeap, OwnBufferRole::ZeroRecord };
    const std::array expected{ impl.heaps.resource.buffer, impl.heaps.sampler.buffer, impl.zeroRecord.buffer };
#endif
    for (size_t i = 0; i < roles.size(); ++i)
    {
        const auto found = vulkan::nativeOwnBuffers(device, roles[i]);
        REQUIRE(found.size() == 1);
        CHECK(found.front().buffer != VK_NULL_HANDLE);
        CHECK(found.front().buffer == expected[i]);
    }
    const VkSemaphore semaphore = vulkan::nativeFrameSemaphore(device);
    CHECK(semaphore != VK_NULL_HANDLE);
    CHECK(semaphore == impl.frames.semaphore());
    destroyDevice(device);
}

TEST_CASE("Vulkan native timestamp inventory returns scope and retained submission query pools", "[vulkan]")
{
    Device device = makeDevice(true);
    DeviceImpl& impl = DeviceImpl::of(device);
    using vulkan::TimestampPoolRole;
    CHECK(vulkan::nativeTimestampPools(device, TimestampPoolRole::Scope).empty());
    CHECK(vulkan::nativeTimestampPools(device, TimestampPoolRole::Submission).empty());
    if (impl.timestamps.validBits(QueueType::Graphics) == 0)
    {
        destroyDevice(device);
        SKIP("the graphics queue family has no timestamp bits");
    }
    if (!device.capabilities().scopeTimings)
    {
        destroyDevice(device);
        SKIP("the device reports no scope timings, and setSubmitTiming needs calibrated timestamps");
    }

    Queue queue = device.queue(QueueType::Graphics);
    const auto report = [](void*, const vulkan::SubmitTime&) {};
    vulkan::setSubmitTiming(queue, report, nullptr);
    vulkan::setSubmitTiming(queue, nullptr, nullptr);
    vulkan::setSubmitTiming(queue, report, nullptr);

    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.timed");
    for (uint32_t i = 0; i <= vulkan::ListTimestamps::kPoolQueries / 2; ++i)
    {
        list.beginScope("test.scope");
        list.endScope();
    }
    list.end();
    queue.submit(std::array{ list });
    device.endFrame();
    vulkan::setSubmitTiming(queue, nullptr, nullptr);

    const auto scopes = vulkan::nativeTimestampPools(device, TimestampPoolRole::Scope);
    const CommandListImpl* kept = &CommandListImpl::of(list);
    const auto& expectedScopes = kept->native.timestamps.pools;
    const uint32_t initialQueries = kept->native.timestamps.poolQueries();
    REQUIRE(scopes.size() == 2);
    REQUIRE(expectedScopes.size() == scopes.size());
    CHECK(initialQueries == vulkan::ListTimestamps::kPoolQueries);
    for (size_t i = 0; i < scopes.size(); ++i)
    {
        CHECK(scopes[i].pool != VK_NULL_HANDLE);
        CHECK(scopes[i].pool == expectedScopes[i]);
        CHECK(scopes[i].queryCount == initialQueries);
    }
    const auto submissions = vulkan::nativeTimestampPools(device, TimestampPoolRole::Submission);
    const auto& timings = QueueImpl::of(queue).timings;
    REQUIRE(timings.size() == 2);
    size_t expectedSubmissionCount = 0;
    for (const auto& timing : timings)
    {
        REQUIRE(timing->queryBlocks.size() == kFramesInFlight + 1);
        expectedSubmissionCount += timing->queryBlocks.size();
    }
    REQUIRE(submissions.size() == expectedSubmissionCount);

    size_t submissionIndex = 0;
    for (const auto& timing : timings)
    {
        for (const auto& block : timing->queryBlocks)
        {
            const auto& submission = submissions[submissionIndex++];
            CHECK(submission.pool != VK_NULL_HANDLE);
            CHECK(submission.pool == block->pool);
            CHECK(submission.queryCount == vulkan::SubmitTimingState::kPairs * 2);
        }
    }

    // Reusing the slot in frame 3 replaces the two 256-query pools with one 512-query pool; the inventory reports its
    // grown query count.
    device.beginFrame();
    device.endFrame();
    device.beginFrame();
    CommandList grownList = device.acquireCommandList(QueueType::Graphics, "test.timed");
    REQUIRE(&CommandListImpl::of(grownList) == kept);
    for (uint32_t i = 0; i <= vulkan::ListTimestamps::kPoolQueries / 2; ++i)
    {
        grownList.beginScope("test.scope");
        grownList.endScope();
    }
    grownList.end();
    queue.submit(std::array{ grownList });
    device.endFrame();

    const auto grownScopes = vulkan::nativeTimestampPools(device, TimestampPoolRole::Scope);
    REQUIRE(grownScopes.size() == 1);
    REQUIRE(kept->native.timestamps.pools.size() == 1);
    CHECK(grownScopes[0].pool != VK_NULL_HANDLE);
    CHECK(grownScopes[0].pool == kept->native.timestamps.pools[0]);
    CHECK(grownScopes[0].queryCount == kept->native.timestamps.poolQueries());
    CHECK(grownScopes[0].queryCount == 2u * vulkan::ListTimestamps::kPoolQueries);
    destroyDevice(device);
}

TEST_CASE("the Vulkan native LUID identifies the physical device R opened", "[vulkan]")
{
    Device device = makeDevice();
    const DeviceImpl& impl = DeviceImpl::of(device);
    VkPhysicalDeviceIDProperties id{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
    VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
    impl.vki.vkGetPhysicalDeviceProperties2(impl.physical, &properties);

    const auto luid = vulkan::deviceLuid(device);
    REQUIRE(id.deviceLUIDValid == VK_TRUE);
    REQUIRE(luid.has_value());
    CHECK(std::memcmp(luid->data(), id.deviceLUID, VK_LUID_SIZE) == 0);
    destroyDevice(device);
}

#endif
