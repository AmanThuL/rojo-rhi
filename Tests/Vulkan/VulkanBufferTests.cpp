//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBufferTests.cpp
/// @brief Tests Vulkan buffers on the device: suballocation, staged initial data from many threads, the small-BAR seam.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Support/RequireCreated.h"
#include "TestSeams.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    Device makeDevice()
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    const vulkan::NativeBuffer& native(Device device, Buffer buffer)
    {
        const vulkan::NativeBuffer* payload = vulkan::bufferPayload(DeviceImpl::of(device).core, buffer);
        REQUIRE(payload != nullptr);
        return *payload;
    }

    // Whether the device has a host-visible coherent type outside device-local memory, where the small-BAR seam puts
    // Upload memory; a unified-memory device has none.
    bool hasSystemUploadType(Device device)
    {
        const VkPhysicalDeviceMemoryProperties& properties = DeviceImpl::of(device).memory.properties();
        constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t type = 0; type < properties.memoryTypeCount; ++type)
        {
            const VkMemoryPropertyFlags flags = properties.memoryTypes[type].propertyFlags;
            if ((flags & kHost) == kHost && (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)
            {
                return true;
            }
        }
        return false;
    }

    VkMemoryPropertyFlags typeFlags(Device device, Buffer buffer)
    {
        const DeviceImpl& impl = DeviceImpl::of(device);
        return impl.memory.properties().memoryTypes[native(device, buffer).memory.type].propertyFlags;
    }

    struct Copy
    {
        VkDeviceAddress source = 0;
        VkDeviceAddress destination = 0;
        uint64_t size = 0;
    };

    // Copies on the graphics queue, which the case alone submits to, and waits for the copies on the host.
    void copyOnGraphics(Device device, const std::vector<Copy>& copies)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        const QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.queueFamilyIndex = graphics.slot.family;
        VkCommandPool pool = VK_NULL_HANDLE;
        REQUIRE(impl.vkd.vkCreateCommandPool(impl.device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        allocate.commandPool = pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        VkCommandBuffer commands = VK_NULL_HANDLE;
        REQUIRE(impl.vkd.vkAllocateCommandBuffers(impl.device, &allocate, &commands) == VK_SUCCESS);
        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        REQUIRE(impl.vkd.vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS);
#if defined(ROJORHI_VULKAN_SETS)
        // Each address is resolved to its block's buffer and offset, as a `sets` build records copies.
        vulkan::BlockHit hit;
        for (const Copy& copy : copies)
        {
            const std::optional<vulkan::BlockRange> source = impl.blocks.find(copy.source, hit);
            const std::optional<vulkan::BlockRange> destination = impl.blocks.find(copy.destination, hit);
            REQUIRE(source.has_value());
            REQUIRE(destination.has_value());
            const VkBufferCopy2 region{ VK_STRUCTURE_TYPE_BUFFER_COPY_2, nullptr, source->offset, destination->offset, copy.size };
            VkCopyBufferInfo2 info{ VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2 };
            info.srcBuffer = source->buffer;
            info.dstBuffer = destination->buffer;
            info.regionCount = 1;
            info.pRegions = &region;
            impl.vkd.vkCmdCopyBuffer2(commands, &info);
        }
#else
        std::vector<VkDeviceMemoryCopyKHR> regions;
        for (const Copy& copy : copies)
        {
            VkDeviceMemoryCopyKHR region{ VK_STRUCTURE_TYPE_DEVICE_MEMORY_COPY_KHR };
            region.srcRange = { copy.source, copy.size };
            region.srcFlags = vulkan::kBufferRangeFlags;
            region.dstRange = { copy.destination, copy.size };
            region.dstFlags = vulkan::kBufferRangeFlags;
            regions.push_back(region);
        }
        VkCopyDeviceMemoryInfoKHR info{ VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_INFO_KHR };
        info.regionCount = static_cast<uint32_t>(regions.size());
        info.pRegions = regions.data();
        impl.vkd.vkCmdCopyMemoryKHR(commands, &info);
#endif
        // The copies' writes made visible to the host, which reads them once the wait returns.
        VkMemoryBarrier2 toHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        toHost.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &toHost;
        impl.vkd.vkCmdPipelineBarrier2(commands, &dependency);
        REQUIRE(impl.vkd.vkEndCommandBuffer(commands) == VK_SUCCESS);

        Result<VkSemaphore> semaphore = vulkan::createTimeline(impl, 0, "test.readback");
        REQUIRE(semaphore.has_value());
        VkCommandBufferSubmitInfo buffer{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
        buffer.commandBuffer = commands;
        VkSemaphoreSubmitInfo signal{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
        signal.semaphore = *semaphore;
        signal.value = 1;
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        REQUIRE(vulkan::submitNative(impl, graphics.native, graphics.submitLock, {}, { &signal, 1 }, { &buffer, 1 }, nullptr) == VK_SUCCESS);
        CHECK(vulkan::waitSemaphore(impl, *semaphore, 1, UINT64_MAX, "the test"));
        impl.vkd.vkDestroySemaphore(impl.device, *semaphore, nullptr);
        impl.vkd.vkDestroyCommandPool(impl.device, pool, nullptr);
    }

    // Memory types with these flags, on one device-local heap.
    VkPhysicalDeviceMemoryProperties memoryOfTypes(std::initializer_list<VkMemoryPropertyFlags> types)
    {
        VkPhysicalDeviceMemoryProperties properties{};
        properties.memoryHeapCount = 1;
        properties.memoryHeaps[0] = { uint64_t{ 1 } << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT };
        for (const VkMemoryPropertyFlags flags : types)
        {
            properties.memoryTypes[properties.memoryTypeCount++] = { flags, 0 };
        }
        return properties;
    }

    std::vector<std::byte> pattern(uint64_t size, uint32_t seed)
    {
        std::vector<std::byte> bytes(size);
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            bytes[i] = static_cast<std::byte>((i * 31 + seed * 7 + 1) & 0xFF);
        }
        return bytes;
    }

    // Reads `buffers` back into new Readback buffers through one copy each and compares them with what they were created with.
    void checkContents(Device device, const std::vector<Buffer>& buffers, const std::vector<std::vector<std::byte>>& expected)
    {
        std::vector<Buffer> readbacks;
        std::vector<Copy> copies;
        for (size_t i = 0; i < buffers.size(); ++i)
        {
            Result<Buffer> readback = device.createBuffer({ .size = expected[i].size(), .memory = Memory::Readback });
            REQUIRE(readback.has_value());
            readbacks.push_back(*readback);
            copies.push_back(Copy{ native(device, buffers[i]).address, native(device, *readback).address, expected[i].size() });
        }
        copyOnGraphics(device, copies);
        for (size_t i = 0; i < buffers.size(); ++i)
        {
            CHECK(std::memcmp(device.cpuPointer(readbacks[i]), expected[i].data(), expected[i].size()) == 0);
            device.destroy(readbacks[i]);
        }
    }
} // namespace

TEST_CASE("Gpu heaps require a memory type shared by buffers and every floor image format", "[vulkan]")
{
    constexpr uint32_t kBufferTypes = 0b011111;
    constexpr std::array<vulkan::ImageMemoryTypes, 4> kImageTypes{ {
        { "RGBA8Unorm", 0b111101 },
        { "D32Float", 0b111011 },
        { "D32FloatS8", 0b110111 },
        { "D16Unorm", 0b101111 },
    } };
    constexpr VkMemoryPropertyFlags kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const VkPhysicalDeviceMemoryProperties memory = memoryOfTypes({ kLocal, kLocal, kLocal, kLocal, kLocal, kLocal, kLocal });
    const Result<uint32_t> common = vulkan::gpuHeapTypes(memory, kBufferTypes, kImageTypes);
    REQUIRE(common.has_value());
    CHECK(*common == 0b000001);

    // Here D16Unorm requires a type the color format excludes.
    auto disjointD16Types = kImageTypes;
    disjointD16Types.back().types = 0b000010;
    const Result<uint32_t> none = vulkan::gpuHeapTypes(memory, kBufferTypes, disjointD16Types);
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().category == ErrorCategory::Unsupported);
    CHECK(none.error().message.find("buffers (0x1f)") != std::string::npos);
    CHECK(none.error().message.find("D16Unorm (0x2)") != std::string::npos);
    CHECK(none.error().message.find("RGBA8Unorm") == std::string::npos);

    auto disjointBufferTypes = kImageTypes;
    disjointBufferTypes[2].types = 0b0100000;
    disjointBufferTypes.back().types = 0b1000000;
    const Result<uint32_t> disjoint = vulkan::gpuHeapTypes(memory, kBufferTypes, disjointBufferTypes);
    REQUIRE_FALSE(disjoint.has_value());
    CHECK(disjoint.error().message.find("D32FloatS8 (0x20)") != std::string::npos);
    CHECK(disjoint.error().message.find("D16Unorm (0x40)") != std::string::npos);
    CHECK(disjoint.error().message.find("RGBA8Unorm") == std::string::npos);
}

TEST_CASE("Gpu heaps require a shared memory type the allocator takes for Memory::Gpu", "[vulkan]")
{
    constexpr VkMemoryPropertyFlags kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    constexpr std::array<vulkan::ImageMemoryTypes, 1> kSecondType{ { { "D32Float", 0b10 } } };
    constexpr std::array<vulkan::ImageMemoryTypes, 1> kBothTypes{ { { "D32Float", 0b11 } } };

    const Result<uint32_t> hostOnly = vulkan::gpuHeapTypes(memoryOfTypes({ kLocal, kHost }), 0b11, kSecondType);
    REQUIRE_FALSE(hostOnly.has_value());
    CHECK(hostOnly.error().category == ErrorCategory::Unsupported);
    CHECK(hostOnly.error().message.find("(0x2)") != std::string::npos);
    CHECK(hostOnly.error().message.find("is one the allocator takes for Memory::Gpu") != std::string::npos);

    // One eligible type is enough, and the answer keeps every common type.
    CHECK(vulkan::gpuHeapTypes(memoryOfTypes({ kLocal, kHost }), 0b11, kBothTypes) == uint32_t{ 0b11 });
    // Unified memory.
    CHECK(vulkan::gpuHeapTypes(memoryOfTypes({ kHost, kLocal | kHost }), 0b11, kSecondType) == uint32_t{ 0b10 });

    for (const VkMemoryPropertyFlags never : { VK_MEMORY_PROPERTY_PROTECTED_BIT, VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD })
    {
        const Result<uint32_t> refused = vulkan::gpuHeapTypes(memoryOfTypes({ kLocal, kLocal | never }), 0b11, kSecondType);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().category == ErrorCategory::Unsupported);
    }
}

TEST_CASE("5,000 Vulkan buffers made without a heap share a few memory objects and have distinct addresses", "[vulkan]")
{
    Device device = makeDevice();
    const Counters before = device.counters();
    std::vector<Buffer> buffers;
    std::set<uint64_t> addresses;
    for (int i = 0; i < 5'000; ++i)
    {
        Result<Buffer> buffer = device.createBuffer({ .size = 256 + static_cast<uint64_t>(i % 7) * 64 });
        REQUIRE(buffer.has_value());
        buffers.push_back(*buffer);
        const Addr addr = device.address(*buffer);
        addresses.insert(uint64_t{ addr.lo } | uint64_t{ addr.hi } << 32);
    }
    const Counters after = device.counters();
    CHECK(addresses.size() == buffers.size());
    // One block holds them all; KosmicKrisp's maxMemoryAllocationCount is 4,096.
    CHECK(after.gpuAllocations - before.gpuAllocations < 16);
#if defined(ROJORHI_VULKAN_SETS)
    // A buffer is a range of its block's buffer and makes no native object of its own.
    CHECK(after.nativeCreateCalls - before.nativeCreateCalls < 32);
#else
    CHECK(after.nativeCreateCalls - before.nativeCreateCalls >= 5'000);
#endif
    for (const Buffer buffer : buffers)
    {
        device.destroy(buffer);
    }
    destroyDevice(device);
}

TEST_CASE("a destroyed Vulkan buffer's range returns to its block only once its frame retires", "[vulkan]")
{
    Device device = makeDevice();
    const Buffer first = test::requireCreated(device.createBuffer({ .size = 4096 }), "first buffer");
    const uint64_t offset = native(device, first).memory.offset;
    const VkDeviceMemory block = native(device, first).memory.memory;
    device.beginFrame();
    device.destroy(first);
    device.endFrame();
    // The range is still held: the next buffer goes after it.
    const Buffer second = test::requireCreated(device.createBuffer({ .size = 4096 }), "second buffer");
    CHECK(native(device, second).memory.memory == block);
    CHECK(native(device, second).memory.offset != offset);
    for (int frame = 0; frame < 2; ++frame)
    {
        device.beginFrame();
        device.endFrame();
    }
    // Its frame has retired, and best fit takes the range back.
    const Buffer third = test::requireCreated(device.createBuffer({ .size = 4096 }), "third buffer");
    CHECK(native(device, third).memory.memory == block);
    CHECK(native(device, third).memory.offset == offset);
    device.destroy(second);
    device.destroy(third);
    destroyDevice(device);
}

TEST_CASE("Gpu buffers created with initial data on many threads read back what they were given", "[vulkan]")
{
    Device device = makeDevice();
    constexpr uint32_t kThreads = 4;
    constexpr uint32_t kPerThread = 16;
    std::vector<std::vector<Buffer>> made(kThreads);
    std::vector<std::vector<std::vector<std::byte>>> data(kThreads);
    const uint64_t submitsBefore = device.counters().nativeSubmitCalls;
    {
        std::vector<std::jthread> threads;
        for (uint32_t t = 0; t < kThreads; ++t)
        {
            threads.emplace_back([&, t] {
                for (uint32_t i = 0; i < kPerThread; ++i)
                {
                    // From 4 bytes to 1 MiB, and one buffer past half a block, which is dedicated.
                    const uint64_t size = t == 0 && i == kPerThread - 1 ? uint64_t{ 129 } << 20 : uint64_t{ 4 } << (i * 2 % 20);
                    data[t].push_back(pattern(size, t * kPerThread + i));
                    Result<Buffer> buffer = device.createBuffer({ .size = size, .usage = BufferUsage::ShaderWrite }, data[t].back());
                    if (buffer)
                    {
                        made[t].push_back(*buffer);
                    }
                }
            });
        }
    }
    std::vector<Buffer> buffers;
    std::vector<std::vector<std::byte>> expected;
    for (uint32_t t = 0; t < kThreads; ++t)
    {
        REQUIRE(made[t].size() == kPerThread);
        buffers.insert(buffers.end(), made[t].begin(), made[t].end());
        expected.insert(expected.end(), data[t].begin(), data[t].end());
    }
    // Each upload is one submission on the upload queue.
    CHECK(device.counters().nativeSubmitCalls - submitsBefore == kThreads * kPerThread);
    checkContents(device, buffers, expected);
    for (const Buffer buffer : buffers)
    {
        device.destroy(buffer);
    }
    destroyDevice(device);
}

TEST_CASE("every queue is in the graphics family and buffers are exclusive, with or without forced sharing", "[vulkan]")
{
    const auto check = [](bool shared) {
        Device device = makeDevice();
        const DeviceImpl& impl = DeviceImpl::of(device);
        const QueueImpl& graphics = impl.queues[static_cast<size_t>(QueueType::Graphics)];
        for (const QueueImpl& queue : impl.queues)
        {
            CHECK(queue.slot.family == graphics.slot.family);
        }
        CHECK(impl.upload.slot.family == graphics.slot.family);
        CHECK(vulkan::bufferCreateInfo(256).sharingMode == VK_SHARING_MODE_EXCLUSIVE);
        // Under forced sharing each type keeps its own fence state but submits on the graphics VkQueue, under one lock.
        const QueueImpl& copy = impl.queues[static_cast<size_t>(QueueType::Copy)];
        if (shared)
        {
            for (const QueueImpl& queue : impl.queues)
            {
                CHECK(queue.native == graphics.native);
                CHECK(queue.submitLock != nullptr);
                CHECK(queue.submitLock == graphics.submitLock);
                CHECK(queue.progress.semaphore != VK_NULL_HANDLE);
            }
            CHECK(impl.upload.native == graphics.native);
            CHECK(impl.upload.submitLock == graphics.submitLock);
            CHECK(copy.progress.semaphore != graphics.progress.semaphore);
        }
#if defined(ROJORHI_VULKAN_PRESENTS)
        else if (const auto& spare = impl.queueChoice.spare)
        {
            const uint32_t queueCount = impl.queueChoice.count(graphics.slot.family);
            const VkQueue nativeSpare = impl.presentation.spareQueue;
            REQUIRE(nativeSpare != VK_NULL_HANDLE);
            CHECK(graphics.slot.index == 0);
            CHECK(graphics.native != nativeSpare);
            CHECK(graphics.submitLock == nullptr);
            CHECK(spare->family == graphics.slot.family);
            CHECK(spare->index == 1);
            const std::mutex* spareLock = &impl.submitLocks[queueCount - 1];
            CHECK(impl.presentation.spareSubmitLock == spareLock);
            const auto checkSlot = [&](const vulkan::QueueSlot& slot, VkQueue native, const std::mutex* lock, uint32_t dedicatedIndex) {
                const bool aliased = dedicatedIndex >= queueCount;
                CHECK(slot.index == (aliased ? 1u : dedicatedIndex));
                CHECK(native != graphics.native);
                CHECK((native == nativeSpare) == aliased);
                CHECK(lock == (aliased ? spareLock : nullptr));
            };
            const QueueImpl& compute = impl.queues[static_cast<size_t>(QueueType::Compute)];
            checkSlot(compute.slot, compute.native, compute.submitLock, 2);
            checkSlot(copy.slot, copy.native, copy.submitLock, 3);
            checkSlot(impl.upload.slot, impl.upload.native, impl.upload.submitLock, 4);
        }
#endif
        else if (impl.upload.native != graphics.native)
        {
            // A distinct upload queue means every work queue got its own slot.
            const QueueImpl& compute = impl.queues[static_cast<size_t>(QueueType::Compute)];
            CHECK(compute.slot.index == 1);
            CHECK(copy.slot.index == 2);
            CHECK(impl.upload.slot.index == 3);
            CHECK(graphics.submitLock == nullptr);
            CHECK(compute.submitLock == nullptr);
            CHECK(copy.submitLock == nullptr);
            CHECK(impl.upload.submitLock == nullptr);
        }
        destroyDevice(device);
    };
    SECTION("the device's own choice")
    {
        check(false);
    }
    SECTION("under ForceSharedQueues")
    {
        const vulkan::ForceSharedQueues seam;
        check(true);
    }
}

TEST_CASE("with the small-BAR seam, Upload memory is system memory and still serves initial data and staging", "[vulkan]")
{
    {
        Device device = makeDevice();
        const Buffer upload = test::requireCreated(device.createBuffer({ .size = 256, .memory = Memory::Upload }), "baseline upload buffer");
        // On the tested machine, with resizable BAR, Upload is in the BAR type exactly when the capability says so.
        CHECK(((typeFlags(device, upload) & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) == device.capabilities().uploadInDeviceMemory);
        device.destroy(upload);
        destroyDevice(device);
    }

    const vulkan::ForceSmallBar seam;
    Device device = makeDevice();
    CHECK_FALSE(device.capabilities().uploadInDeviceMemory);
    const std::vector<std::byte> bytes = pattern(4096, 5);
    const Buffer upload = test::requireCreated(device.createBuffer({ .size = 4096, .memory = Memory::Upload }, bytes), "small-BAR upload buffer");
    if (hasSystemUploadType(device))
    {
        CHECK((typeFlags(device, upload) & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0);
    }
    CHECK(std::memcmp(device.cpuPointer(upload), bytes.data(), bytes.size()) == 0);
    // A Gpu buffer's initial data goes through a staging buffer, now in system memory.
    const Buffer gpu = test::requireCreated(device.createBuffer({ .size = 4096 }, bytes), "gpu buffer");
    checkContents(device, { gpu }, { bytes });
    device.destroy(upload);
    device.destroy(gpu);
    destroyDevice(device);
}

TEST_CASE("a Gpu heap's memory type takes both buffers and images, and a buffer placed in it reads back its data", "[vulkan]")
{
    Device device = makeDevice();
    const DeviceImpl& impl = DeviceImpl::of(device);
    CHECK(impl.heapTypes[static_cast<size_t>(Memory::Gpu)] != 0);
    const Heap heap = test::requireCreated(device.createHeap({ .size = 1 << 20, .memory = Memory::Gpu }), "heap");
    const PlacementRequirements requirements = device.placementRequirements({ .size = 4096 });
    CHECK(requirements.alignment >= impl.floor.properties.core.properties.limits.bufferImageGranularity);
    const std::vector<std::byte> bytes = pattern(4096, 9);
    const Buffer placed =
        test::requireCreated(device.createBuffer({ .size = 4096 }, bytes, { .heap = heap, .offset = requirements.alignment }), "placed buffer");
    CHECK(native(device, placed).memory.offset == requirements.alignment);
    CHECK_FALSE(native(device, placed).ownsMemory);
    checkContents(device, { placed }, { bytes });
    device.destroy(placed);
    device.destroy(heap);
    destroyDevice(device);
}
