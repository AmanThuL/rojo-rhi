//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBlockTests.cpp
/// @brief Tests a `sets` build's block table and block size refusal, which need no device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "VulkanBlocks.h"
#include "VulkanDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    // The table only stores and compares handles.
    VkDeviceMemory memoryAt(uintptr_t n)
    {
        return reinterpret_cast<VkDeviceMemory>(n);
    }

    VkBuffer bufferAt(uintptr_t n)
    {
        return reinterpret_cast<VkBuffer>(n);
    }

    // A native interface that records each request and allocates nothing.
    struct RecordingNative
    {
        std::vector<NativeRequest> requests;

        static Result<NativeAllocation> allocate(void* context, const NativeRequest& request)
        {
            auto& self = *static_cast<RecordingNative*>(context);
            self.requests.push_back(request);
            return NativeAllocation{ memoryAt(self.requests.size()), nullptr };
        }

        static void free(void*, VkDeviceMemory)
        {
        }

        static uint64_t headroom(void*, uint32_t)
        {
            return UINT64_MAX;
        }
    };

    void checkRange(const std::optional<BlockRange>& range, uintptr_t buffer, VkDeviceSize offset)
    {
        REQUIRE(range.has_value());
        CHECK(range->buffer == bufferAt(buffer));
        CHECK(range->offset == offset);
    }
} // namespace

TEST_CASE("the block table gives the buffer and offset of an address from a block's first byte to its last", "[vulkan]")
{
    const auto table = std::make_unique<BlockTable>();
    BlockHit last;
    CHECK_FALSE(table->find(0x10000, last).has_value());

    REQUIRE(table->publish(memoryAt(1), { .base = 0x10000, .size = 0x1000, .buffer = bufferAt(1) }));
    REQUIRE(table->publish(memoryAt(2), { .base = 0x40000, .size = 0x100, .buffer = bufferAt(2) }));
    checkRange(table->find(0x10000, last), 1, 0);
    checkRange(table->find(0x10fff, last), 1, 0xfff);
    CHECK_FALSE(table->find(0x11000, last).has_value());
    CHECK_FALSE(table->find(0xffff, last).has_value());
    CHECK_FALSE(table->find(0, last).has_value());
    // A miss leaves the last hit, which the next hit in another block replaces.
    CHECK(last.slot == 0);
    checkRange(table->find(0x40010, last), 2, 0x10);
    CHECK(last.slot == 1);
    checkRange(table->find(0x10008, last), 1, 8);

    CHECK(table->liveCount() == 2);
    CHECK(table->highWater() == 2);
    const std::optional<Block> block = table->blockOf(memoryAt(2));
    REQUIRE(block.has_value());
    CHECK(block->base == 0x40000);
    CHECK(block->size == 0x100);
    CHECK(block->buffer == bufferAt(2));
    CHECK_FALSE(table->blockOf(memoryAt(3)).has_value());
}

TEST_CASE("a removed block is not found, and its slot is the lowest free one", "[vulkan]")
{
    const auto table = std::make_unique<BlockTable>();
    REQUIRE(table->publish(memoryAt(1), { .base = 0x1000, .size = 0x1000, .buffer = bufferAt(1) }));
    REQUIRE(table->publish(memoryAt(2), { .base = 0x2000, .size = 0x1000, .buffer = bufferAt(2) }));
    REQUIRE(table->publish(memoryAt(3), { .base = 0x3000, .size = 0x1000, .buffer = bufferAt(3) }));

    CHECK_FALSE(table->remove(memoryAt(4)).has_value());
    const std::optional<Block> removed = table->remove(memoryAt(2));
    REQUIRE(removed.has_value());
    CHECK(removed->buffer == bufferAt(2));
    CHECK_FALSE(table->remove(memoryAt(2)).has_value());
    BlockHit last;
    CHECK_FALSE(table->find(0x2000, last).has_value());
    CHECK(table->liveCount() == 2);
    CHECK(table->highWater() == 3);

    REQUIRE(table->publish(memoryAt(4), { .base = 0x4000, .size = 0x1000, .buffer = bufferAt(4) }));
    checkRange(table->find(0x4000, last), 4, 0);
    CHECK(last.slot == 1);
    CHECK(table->highWater() == 3);
}

TEST_CASE("a last hit is read again from the table once another block has its address", "[vulkan]")
{
    const auto table = std::make_unique<BlockTable>();
    REQUIRE(table->publish(memoryAt(1), { .base = 0x8000, .size = 0x1000, .buffer = bufferAt(1) }));
    BlockHit last;
    checkRange(table->find(0x8010, last), 1, 0x10);
    const BlockHit stale = last;

    // The same slot and the same address, another buffer.
    REQUIRE(table->remove(memoryAt(1)).has_value());
    REQUIRE(table->publish(memoryAt(2), { .base = 0x8000, .size = 0x1000, .buffer = bufferAt(2) }));
    checkRange(table->find(0x8010, last), 2, 0x10);
    CHECK(last.slot == stale.slot);
    CHECK(last.version != stale.version);

    // The remembered slot now holds another range, and the address lies in another slot.
    REQUIRE(table->remove(memoryAt(2)).has_value());
    REQUIRE(table->publish(memoryAt(3), { .base = 0x20000, .size = 0x1000, .buffer = bufferAt(3) }));
    REQUIRE(table->publish(memoryAt(4), { .base = 0x8000, .size = 0x1000, .buffer = bufferAt(4) }));
    checkRange(table->find(0x8010, last), 4, 0x10);
    CHECK(last.slot == 1);

    // And then nothing holds it.
    REQUIRE(table->remove(memoryAt(4)).has_value());
    CHECK_FALSE(table->find(0x8010, last).has_value());
}

TEST_CASE("a full block table refuses a block and takes one again once a slot is free", "[vulkan]")
{
    const auto table = std::make_unique<BlockTable>();
    for (uint32_t i = 0; i < BlockTable::kCapacity; ++i)
    {
        REQUIRE(table->publish(memoryAt(i + 1), { .base = uint64_t{ i + 1 } * 0x1000, .size = 0x1000, .buffer = bufferAt(i + 1) }));
    }
    CHECK(table->liveCount() == BlockTable::kCapacity);
    CHECK(table->highWater() == BlockTable::kCapacity);
    const Block extra{ .base = 0x10'000'000, .size = 0x1000, .buffer = bufferAt(9999) };
    CHECK_FALSE(table->publish(memoryAt(9999), extra));
    CHECK(table->liveCount() == BlockTable::kCapacity);
    BlockHit last;
    checkRange(table->find(uint64_t{ BlockTable::kCapacity } * 0x1000 + 4, last), BlockTable::kCapacity, 4);

    REQUIRE(table->remove(memoryAt(100)).has_value());
    REQUIRE(table->publish(memoryAt(9999), extra));
    checkRange(table->find(0x10'000'000, last), 9999, 0);
    CHECK(last.slot == 99);
}

TEST_CASE("a reader finds a stable block while another thread publishes and removes blocks around it", "[vulkan]")
{
    const auto table = std::make_unique<BlockTable>();
    // The churned blocks take slot 0, which a scan for the stable block reads first.
    REQUIRE(table->publish(memoryAt(1), { .base = 0x5000, .size = 0x1000, .buffer = bufferAt(5) }));
    REQUIRE(table->publish(memoryAt(2), { .base = 0x100000, .size = 0x1000, .buffer = bufferAt(2) }));
    REQUIRE(table->remove(memoryAt(1)).has_value());

    constexpr uint32_t kRounds = 100'000;
    std::atomic<bool> done = false;
    std::thread writer([&] {
        for (uint32_t i = 0; !done.load(std::memory_order_relaxed); ++i)
        {
            const uint64_t n = 5 + i % 2;
            table->publish(memoryAt(1), { .base = n * 0x1000, .size = 0x1000, .buffer = bufferAt(static_cast<uintptr_t>(n)) });
            table->remove(memoryAt(1));
        }
    });

    uint32_t lost = 0;
    uint32_t torn = 0;
    BlockHit cached;
    for (uint32_t i = 0; i < kRounds; ++i)
    {
        BlockHit fresh;
        const std::optional<BlockRange> scanned = table->find(0x100008, fresh);
        const std::optional<BlockRange> again = table->find(0x100010, cached);
        lost += !scanned || scanned->buffer != bufferAt(2) || scanned->offset != 8;
        lost += !again || again->buffer != bufferAt(2) || again->offset != 0x10;
        // A churned address is absent or gives its own block's buffer, never the other's.
        BlockHit other;
        const std::optional<BlockRange> churned = table->find(0x5008, other);
        torn += churned && (churned->buffer != bufferAt(5) || churned->offset != 8);
    }
    done.store(true, std::memory_order_relaxed);
    writer.join();
    CHECK(lost == 0);
    CHECK(torn == 0);
}

TEST_CASE("an allocation for one buffer alone carries that buffer's size, and a shared block carries none", "[vulkan]")
{
    VkPhysicalDeviceMemoryProperties properties = {};
    properties.memoryHeapCount = 1;
    properties.memoryHeaps[0] = { uint64_t{ 1 } << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT };
    properties.memoryTypeCount = 1;
    properties.memoryTypes[0] = { VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0 };

    RecordingNative native;
    MemoryAllocator allocator;
    allocator.create(
        properties, { .context = &native, .allocate = RecordingNative::allocate, .free = RecordingNative::free, .headroom = RecordingNative::headroom }, false
    );
    const auto request = [](uint64_t bufferSize, bool dedicated) {
        return MemoryRequest{ .requirements = { bufferSize + 16, 16, 1 }, .dedicated = dedicated, .label = "test.buffer", .singleBufferSize = bufferSize };
    };
    // The driver's wish, a buffer over half a block of 128 MiB, and a buffer that shares a block.
    const Result<MemoryRange> wished = allocator.allocate(request(4096, true));
    const Result<MemoryRange> large = allocator.allocate(request(uint64_t{ 100 } << 20, false));
    const Result<MemoryRange> shared = allocator.allocate(request(4096, false));
    REQUIRE(wished.has_value());
    REQUIRE(large.has_value());
    REQUIRE(shared.has_value());
    REQUIRE(native.requests.size() == 3);
    CHECK(native.requests[0].singleBufferSize == 4096);
    CHECK(native.requests[1].singleBufferSize == uint64_t{ 100 } << 20);
    CHECK(native.requests[2].singleBufferSize == 0);
    CHECK(native.requests[2].size == uint64_t{ 128 } << 20);
    allocator.free(*wished);
    allocator.free(*large);
    allocator.free(*shared);
    allocator.destroyAll();
}

TEST_CASE("a block's buffer longer than maxBufferSize is refused with OutOfMemory naming both", "[vulkan]")
{
    constexpr uint64_t limit = uint64_t{ 1 } << 30;
    CHECK(checkBlockSize(limit, limit, "test.heap").has_value());
    const Result<void> refused = checkBlockSize(limit + 1, limit, "test.heap");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::OutOfMemory);
    CHECK(refused.error().message.contains("test.heap"));
    CHECK(refused.error().message.contains("1073741825"));
    CHECK(refused.error().message.contains("1073741824"));
}

TEST_CASE("a memory object longer than maxMemoryAllocationSize is refused with OutOfMemory naming both", "[vulkan]")
{
    constexpr uint64_t limit = uint64_t{ 1 } << 30;
    DeviceImpl impl(DeviceDesc{});
    impl.floor.properties.v11.maxMemoryAllocationSize = limit;
    // Below the allocation limit, so a refusal that names this one instead fails the case.
    impl.floor.properties.v13.maxBufferSize = limit / 2;
    const NativeMemory memory = blockMemory(impl, NativeMemory{ .context = &impl, .allocate = [](void*, const NativeRequest&) -> Result<NativeAllocation> {
                                                                   return NativeAllocation{ memoryAt(1), nullptr };
                                                               } });
    const NativeRequest requests[] = {
        { .size = limit + 1, .deviceAddress = true, .label = "test.heap" },
        { .size = limit + 1, .deviceAddress = true, .label = "test.dedicatedBuffer", .singleBufferSize = limit + 1 },
        { .size = limit + 1, .dedicatedImage = reinterpret_cast<VkImage>(uintptr_t{ 1 }), .label = "test.dedicatedImage" },
    };
    for (const NativeRequest& request : requests)
    {
        CAPTURE(request.label);
        const Result<NativeAllocation> refused = memory.allocate(memory.context, request);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().category == ErrorCategory::OutOfMemory);
        CHECK(refused.error().message.contains(request.label));
        CHECK(refused.error().message.contains("1073741825"));
        CHECK(refused.error().message.contains("maxMemoryAllocationSize 1073741824"));
    }
    // At the limit the request reaches the device; image memory takes no block buffer.
    CHECK(memory.allocate(memory.context, { .size = limit, .label = "test.atLimit" }).has_value());
}

namespace {
    // A driver that rounds a buffer's memory size up to `kRounding`, as `maintenance4` lets it.
    constexpr uint64_t kRounding = 4'096;
    VkDeviceSize createdBytes = 0;
    int liveBuffers = 0;

    void useRoundingDriver(DeviceImpl& impl)
    {
        impl.vkd.vkCreateBuffer = [](VkDevice, const VkBufferCreateInfo* info, const VkAllocationCallbacks*, VkBuffer* buffer) {
            createdBytes = info->size;
            ++liveBuffers;
            *buffer = bufferAt(1);
            return VK_SUCCESS;
        };
        impl.vkd.vkGetBufferMemoryRequirements2 = [](VkDevice, const VkBufferMemoryRequirementsInfo2*, VkMemoryRequirements2* requirements) {
            requirements->memoryRequirements = { (createdBytes + kRounding - 1) / kRounding * kRounding, kRounding, 1 };
        };
        impl.vkd.vkDestroyBuffer = [](VkDevice, VkBuffer, const VkAllocationCallbacks*) { --liveBuffers; };
        impl.vkd.vkBindBufferMemory2 = [](VkDevice, uint32_t, const VkBindBufferMemoryInfo*) { return VK_SUCCESS; };
        impl.vkd.vkGetBufferDeviceAddress = [](VkDevice, const VkBufferDeviceAddressInfo*) { return VkDeviceAddress{ 0x10000 }; };
    }
} // namespace

TEST_CASE("the allocation limit judges the size allocated after the driver's rounding", "[vulkan]")
{
    constexpr uint64_t oneGiB = uint64_t{ 1 } << 30;
    DeviceImpl impl(DeviceDesc{});
    impl.floor.properties.v11.maxMemoryAllocationSize = oneGiB + 100;
    impl.floor.properties.v13.maxBufferSize = 4 * oneGiB;
    useRoundingDriver(impl);
    const NativeMemory memory = blockMemory(
        impl,
        NativeMemory{ .context = &impl,
                      .allocate = [](void*, const NativeRequest&) -> Result<NativeAllocation> { return NativeAllocation{ memoryAt(1), nullptr }; },
                      .free = [](void*, VkDeviceMemory) {} }
    );

    // A heap below the limit whose block buffer's memory is rounded past it.
    const Result<NativeAllocation> refused = memory.allocate(memory.context, { .size = oneGiB + 1, .deviceAddress = true, .label = "test.heap" });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::OutOfMemory);
    CHECK(refused.error().message.contains("test.heap"));
    CHECK(refused.error().message.contains("1073745920"));
    CHECK(refused.error().message.contains("maxMemoryAllocationSize 1073741924"));
    CHECK(liveBuffers == 0);

    // A buffer of exactly Limits::maxBufferSize, the limit aligned down, is allocated.
    impl.bufferAlignment = kRounding;
    REQUIRE(reportCapabilities(impl).has_value());
    const uint64_t largest = impl.core.capabilities().limits.maxBufferSize;
    CHECK(largest == oneGiB);
    const NativeRequest atLimit{ .size = largest, .deviceAddress = true, .label = "test.atLimit", .singleBufferSize = largest };
    const Result<NativeAllocation> allocated = memory.allocate(memory.context, atLimit);
    REQUIRE(allocated.has_value());
    memory.free(memory.context, allocated->memory);
    CHECK(liveBuffers == 0);
}
