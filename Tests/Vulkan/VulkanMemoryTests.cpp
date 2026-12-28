//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanMemoryTests.cpp
/// @brief Tests the Vulkan memory type choice on recorded devices and the suballocator over a fake native interface.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <utility>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    constexpr VkMemoryPropertyFlags DL = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    constexpr VkMemoryPropertyFlags HV = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    constexpr VkMemoryPropertyFlags HC = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    constexpr VkMemoryPropertyFlags CACHED = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    constexpr VkMemoryPropertyFlags LAZY = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    constexpr VkMemoryPropertyFlags PROTECTED = VK_MEMORY_PROPERTY_PROTECTED_BIT;
    constexpr VkMemoryPropertyFlags AMD_COHERENT = VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD;
    constexpr VkMemoryPropertyFlags AMD_UNCACHED = VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;
    constexpr uint32_t kAll = ~0u;

    struct Heap
    {
        uint64_t size;
        bool deviceLocal;
    };

    struct Type
    {
        VkMemoryPropertyFlags flags;
        uint32_t heap;
    };

    VkPhysicalDeviceMemoryProperties memory(std::initializer_list<Heap> heaps, std::initializer_list<Type> types)
    {
        VkPhysicalDeviceMemoryProperties properties = {};
        for (const Heap& heap : heaps)
        {
            const VkMemoryHeapFlags flags = heap.deviceLocal ? VkMemoryHeapFlags{ VK_MEMORY_HEAP_DEVICE_LOCAL_BIT } : 0u;
            properties.memoryHeaps[properties.memoryHeapCount++] = { heap.size, flags };
        }
        for (const Type& type : types)
        {
            properties.memoryTypes[properties.memoryTypeCount++] = { type.flags, type.heap };
        }
        return properties;
    }

    // The RTX 3080 Ti on driver 621.14 with resizable BAR on, as this PC's vulkaninfo reports it (gpuinfo 53370 lists
    // the same heaps and types on driver 610.88).
    VkPhysicalDeviceMemoryProperties rebarOn()
    {
        return memory(
            { { 12'670'992'384, true }, { 51'219'550'208, false } },
            { { 0, 1 }, { DL, 0 }, { DL, 0 }, { HV | HC, 1 }, { HV | HC | CACHED, 1 }, { DL | HV | HC, 0 } }
        );
    }

    // gpuinfo 51993, the RTX 3080 Ti on driver 591.86 with resizable BAR off: the BAR type sits on a 224 MiB heap. The
    // report lists each heap's types; their order across heaps is the driver's as with resizable BAR on.
    VkPhysicalDeviceMemoryProperties rebarOff()
    {
        return memory(
            { { 12'673'089'536, true }, { 17'131'511'808, false }, { 224'395'264, true } },
            { { 0, 1 }, { DL, 0 }, { DL, 0 }, { HV | HC, 1 }, { HV | HC | CACHED, 1 }, { DL | HV | HC, 2 } }
        );
    }

    // gpuinfo 53560, KosmicKrisp (Mesa 26.2.99) on an Apple M4 Max: unified memory, one type.
    VkPhysicalDeviceMemoryProperties kosmicKrisp()
    {
        return memory({ { 40'200'896'512, true } }, { { DL | HV | HC | CACHED, 0 } });
    }

    // gpuinfo 53559, MoltenVK 1.4 (driver 0.2.2210) on an Apple M4 Max.
    VkPhysicalDeviceMemoryProperties moltenVk()
    {
        return memory({ { 51'539'607'552, true } }, { { DL, 0 }, { DL | HV | HC | CACHED, 0 }, { DL | LAZY, 0 } });
    }

    // gpuinfo 43310, the Samsung Xclipse 940 of the S24 FE, reported through a wrapper: two device-local heaps, each
    // type listed under its heap; the types are numbered in heap order here.
    VkPhysicalDeviceMemoryProperties xclipse940()
    {
        return memory(
            { { 5'597'298'688, true }, { 67'108'864, true } },
            { { DL | HV | HC, 0 },
              { DL, 0 },
              { DL | HV | HC | CACHED, 0 },
              { DL, 0 },
              { DL | HV | HC, 0 },
              { DL, 0 },
              { DL | HV | HC | CACHED, 0 },
              { DL, 0 },
              { DL | HV | HC, 1 },
              { DL, 1 },
              { DL, 1 },
              { DL | PROTECTED, 1 },
              { DL | HV | HC, 1 },
              { DL, 1 },
              { DL, 1 },
              { DL | PROTECTED, 1 } }
        );
    }

    uint32_t first(const VkPhysicalDeviceMemoryProperties& properties, MemoryUse use, uint32_t bits = kAll, bool smallBar = false)
    {
        const std::vector<uint32_t> types = chooseMemoryTypes(properties, use, bits, smallBar);
        REQUIRE_FALSE(types.empty());
        return types.front();
    }

    // Hands out distinct fake handles and records what is live; nothing is mapped.
    struct FakeNative
    {
        uint64_t next = 1;
        std::vector<std::pair<VkDeviceMemory, NativeRequest>> live;
        std::vector<uint64_t> headroom = std::vector<uint64_t>(VK_MAX_MEMORY_HEAPS, UINT64_MAX);
        std::set<uint32_t> failing;                   // Types whose allocations fail with `failCategory`.
        std::map<uint32_t, ErrorCategory> failByType; // Per-type failure overrides, checked before `failing`.
        ErrorCategory failCategory = ErrorCategory::OutOfMemory;
        std::vector<uint32_t> attempts;
        uint64_t allocations = 0;

        NativeMemory native()
        {
            NativeMemory memory;
            memory.context = this;
            memory.allocate = [](void* context, const NativeRequest& request) -> Result<NativeAllocation> {
                auto& self = *static_cast<FakeNative*>(context);
                self.attempts.push_back(request.type);
                if (const auto it = self.failByType.find(request.type); it != self.failByType.end())
                {
                    return std::unexpected(Error{ it->second, "fake" });
                }
                if (self.failing.contains(request.type))
                {
                    return std::unexpected(Error{ self.failCategory, "fake" });
                }
                const auto handle = reinterpret_cast<VkDeviceMemory>(self.next++);
                self.live.emplace_back(handle, request);
                ++self.allocations;
                return NativeAllocation{ handle, nullptr };
            };
            memory.free = [](void* context, VkDeviceMemory handle) {
                auto& self = *static_cast<FakeNative*>(context);
                std::erase_if(self.live, [&](const auto& entry) { return entry.first == handle; });
            };
            memory.headroom = [](void* context, uint32_t heap) { return static_cast<FakeNative*>(context)->headroom[heap]; };
            return memory;
        }
    };

    MemoryRequest bufferRequest(MemoryUse use, uint64_t size, uint64_t alignment = 256, uint32_t bits = kAll)
    {
        return MemoryRequest{ .use = use, .kind = BlockKind::Buffer, .requirements = { size, alignment, bits }, .label = "test" };
    }
} // namespace

TEST_CASE("each memory use takes its preferred type on the five recorded devices", "[vulkan]")
{
    // RTX 3080 Ti, resizable BAR on: Upload and frame pages in the BAR type on the VRAM heap.
    CHECK(uploadInDeviceMemory(rebarOn()));
    CHECK(first(rebarOn(), MemoryUse::Gpu) == 1);
    CHECK(first(rebarOn(), MemoryUse::Upload) == 5);
    CHECK(first(rebarOn(), MemoryUse::Readback) == 4);
    CHECK(first(rebarOn(), MemoryUse::ArenaPage) == 5);

    // Resizable BAR off: Upload in system memory, uncached first; frame pages still in the 224 MiB window.
    CHECK_FALSE(uploadInDeviceMemory(rebarOff()));
    CHECK(chooseMemoryTypes(rebarOff(), MemoryUse::Upload, kAll, false) == std::vector<uint32_t>{ 3, 4, 5 });
    CHECK(first(rebarOff(), MemoryUse::Readback) == 4);
    CHECK(first(rebarOff(), MemoryUse::ArenaPage) == 5);
    CHECK(first(rebarOff(), MemoryUse::Gpu) == 1);

    // KosmicKrisp: the one unified type serves every use.
    CHECK(uploadInDeviceMemory(kosmicKrisp()));
    for (const MemoryUse use : { MemoryUse::Gpu, MemoryUse::Upload, MemoryUse::Readback, MemoryUse::ArenaPage })
    {
        CHECK(chooseMemoryTypes(kosmicKrisp(), use, kAll, false) == std::vector<uint32_t>{ 0 });
    }

    // MoltenVK: the lazily allocated type is never chosen.
    CHECK(uploadInDeviceMemory(moltenVk()));
    CHECK(chooseMemoryTypes(moltenVk(), MemoryUse::Gpu, kAll, false) == std::vector<uint32_t>{ 0, 1 });
    CHECK(first(moltenVk(), MemoryUse::Upload) == 1);
    CHECK(first(moltenVk(), MemoryUse::Readback) == 1);

    // Xclipse 940: the larger heap first, and no protected type.
    CHECK(uploadInDeviceMemory(xclipse940()));
    CHECK(first(xclipse940(), MemoryUse::Gpu) == 1);
    CHECK(first(xclipse940(), MemoryUse::Upload) == 0);
    CHECK(first(xclipse940(), MemoryUse::Readback) == 2);
    for (const uint32_t type : chooseMemoryTypes(xclipse940(), MemoryUse::Gpu, kAll, false))
    {
        CHECK(type != 11);
        CHECK(type != 15);
    }
}

TEST_CASE("a forced small BAR puts Upload in system memory and keeps frame pages in the BAR type", "[vulkan]")
{
    CHECK(chooseMemoryTypes(rebarOn(), MemoryUse::Upload, kAll, true) == std::vector<uint32_t>{ 3, 4, 5 });
    CHECK(first(rebarOn(), MemoryUse::ArenaPage, kAll, true) == 5);
}

TEST_CASE("the memory type choice stays within the resource's memoryTypeBits", "[vulkan]")
{
    // Without the BAR type the next coherent host-visible type takes Upload, and with only the BAR type Gpu takes it.
    CHECK(first(rebarOn(), MemoryUse::Upload, kAll & ~(1u << 5)) == 3);
    CHECK(first(rebarOn(), MemoryUse::Gpu, 1u << 5) == 5);
    CHECK(first(rebarOn(), MemoryUse::Readback, 1u << 3) == 3);
    // No coherent host-visible type in the mask: nothing for Upload.
    CHECK(chooseMemoryTypes(rebarOn(), MemoryUse::Upload, (1u << 1) | (1u << 2), false).empty());
}

TEST_CASE("a block is the smaller of 256 MiB and an eighth of its heap", "[vulkan]")
{
    CHECK(blockSize(12'670'992'384) == uint64_t{ 256 } << 20);
    CHECK(blockSize(uint64_t{ 3 } << 30) == uint64_t{ 256 } << 20);
    CHECK(blockSize(uint64_t{ 1 } << 30) == uint64_t{ 128 } << 20);
    CHECK(blockSize(224'395'264) == 28'049'408);
}

TEST_CASE("a block's free ranges place by best fit, align, and merge their neighbours", "[vulkan]")
{
    RangeList ranges(1024);
    const auto a = ranges.allocate(100, 1);
    const auto b = ranges.allocate(100, 256);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(*a == 0);
    CHECK(*b == 256);
    CHECK(ranges.freeBytes() == 824);
    // The gap below b stays free, and best fit takes it for a request it holds.
    const auto c = ranges.allocate(100, 4);
    REQUIRE(c.has_value());
    CHECK(*c == 100);
    CHECK_FALSE(ranges.allocate(1024, 1).has_value());

    ranges.free(*a, 100);
    ranges.free(*c, 100);
    ranges.free(*b, 100);
    CHECK(ranges.empty());
    CHECK(ranges.freeRanges() == 1);
}

TEST_CASE("the suballocator shares blocks, keeps one empty block per type, and dedicates large resources", "[vulkan]")
{
    FakeNative fake;
    MemoryAllocator allocator;
    allocator.create(rebarOn(), fake.native(), false);

    std::vector<MemoryRange> ranges;
    for (int i = 0; i < 1000; ++i)
    {
        Result<MemoryRange> range = allocator.allocate(bufferRequest(MemoryUse::Gpu, 4096));
        REQUIRE(range.has_value());
        ranges.push_back(*range);
    }
    // 1,000 buffers of 4 KiB fit one 256 MiB block of type 1.
    CHECK(fake.allocations == 1);
    CHECK(allocator.blockCount(1) == 1);
    CHECK(fake.live.front().second.deviceAddress);

    // An image never shares a buffer block.
    Result<MemoryRange> image = allocator.allocate(MemoryRequest{ .use = MemoryUse::Gpu, .kind = BlockKind::Image, .requirements = { 4096, 4096, kAll } });
    REQUIRE(image.has_value());
    CHECK(image->memory != ranges.front().memory);
    CHECK(allocator.blockCount(1) == 2);

    // Larger than half a block, or wanted dedicated by the driver: an allocation of its own.
    Result<MemoryRange> large = allocator.allocate(bufferRequest(MemoryUse::Gpu, (uint64_t{ 128 } << 20) + 1));
    REQUIRE(large.has_value());
    CHECK(large->block == nullptr);
    MemoryRequest wanted = bufferRequest(MemoryUse::Gpu, 4096);
    wanted.dedicated = true;
    Result<MemoryRange> dedicated = allocator.allocate(wanted);
    REQUIRE(dedicated.has_value());
    CHECK(dedicated->block == nullptr);
    CHECK(fake.allocations == 4);
    allocator.free(*large);
    allocator.free(*dedicated);
    CHECK(fake.live.size() == 2);

    // Both blocks empty: the image block goes, since the buffer block is already empty, and one empty block stays.
    for (const MemoryRange& range : ranges)
    {
        allocator.free(range);
    }
    CHECK(allocator.blockCount(1) == 2);
    allocator.free(*image);
    CHECK(allocator.blockCount(1) == 1);
    CHECK(fake.live.size() == 1);
    allocator.destroyAll();
    CHECK(fake.live.empty());
}

TEST_CASE("the budget steers a new block to the next type and never refuses", "[vulkan]")
{
    FakeNative fake;
    MemoryAllocator allocator;
    allocator.create(rebarOn(), fake.native(), false);

    // The VRAM heap is over its budget: a new Upload block goes to system memory.
    fake.headroom[0] = 0;
    Result<MemoryRange> upload = allocator.allocate(bufferRequest(MemoryUse::Upload, 4096));
    REQUIRE(upload.has_value());
    CHECK(upload->type == 3);

    // Every Gpu type is on that heap, so the budget steers nowhere and the block is placed anyway.
    Result<MemoryRange> gpu = allocator.allocate(bufferRequest(MemoryUse::Gpu, 4096));
    REQUIRE(gpu.has_value());
    CHECK(gpu->type == 1);

    // A dedicated allocation steers the same way.
    Result<MemoryRange> large = allocator.allocate(bufferRequest(MemoryUse::Upload, uint64_t{ 200 } << 20));
    REQUIRE(large.has_value());
    CHECK(large->type == 3);
    allocator.free(*upload);
    allocator.free(*gpu);
    allocator.free(*large);
    allocator.destroyAll();
}

TEST_CASE("a native refusal falls to the next type, and OutOfMemory comes only when every type refuses", "[vulkan]")
{
    FakeNative fake;
    MemoryAllocator allocator;
    allocator.create(rebarOn(), fake.native(), false);

    fake.failing = { 5 };
    Result<MemoryRange> upload = allocator.allocate(bufferRequest(MemoryUse::Upload, 4096));
    REQUIRE(upload.has_value());
    CHECK(upload->type == 3);

    fake.failing = { 1, 2, 5 };
    Result<MemoryRange> gpu = allocator.allocate(bufferRequest(MemoryUse::Gpu, 4096));
    REQUIRE_FALSE(gpu.has_value());
    CHECK(gpu.error().category == ErrorCategory::OutOfMemory);
    Result<MemoryRange> heap = allocator.allocateHeap(MemoryUse::Gpu, kAll, 1 << 20, "test.heap");
    REQUIRE_FALSE(heap.has_value());
    CHECK(heap.error().category == ErrorCategory::OutOfMemory);

    // A mask no type of the use meets is Unsupported, not out of memory.
    Result<MemoryRange> none = allocator.allocate(bufferRequest(MemoryUse::Upload, 4096, 256, 1u << 1));
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().category == ErrorCategory::Unsupported);
    allocator.free(*upload);
    allocator.destroyAll();
}

TEST_CASE("a request steered to a type with small blocks takes an allocation of its own there", "[vulkan]")
{
    FakeNative fake;
    MemoryAllocator allocator;
    allocator.create(rebarOff(), fake.native(), false);

    // 64 MiB is under half a 256 MiB system-memory block, but system memory is over its budget, so it goes to the BAR
    // type, whose 224 MiB heap has blocks of 28 MiB.
    fake.headroom[1] = 0;
    Result<MemoryRange> upload = allocator.allocate(bufferRequest(MemoryUse::Upload, uint64_t{ 64 } << 20));
    REQUIRE(upload.has_value());
    CHECK(upload->type == 5);
    CHECK(upload->block == nullptr);
    CHECK(allocator.blockCount(5) == 0);
    allocator.free(*upload);
    allocator.destroyAll();
}

TEST_CASE("an allocation larger than every heap, or past the live-allocation limit, is refused before the driver", "[vulkan]")
{
    FakeNative fake;
    MemoryAllocator allocator;
    allocator.create(rebarOn(), fake.native(), false, 2);

    Result<MemoryRange> huge = allocator.allocateHeap(MemoryUse::Gpu, kAll, uint64_t{ 64 } << 30, "test.huge");
    REQUIRE_FALSE(huge.has_value());
    CHECK(huge.error().category == ErrorCategory::OutOfMemory);
    CHECK(fake.allocations == 0);

    Result<MemoryRange> first = allocator.allocateHeap(MemoryUse::Gpu, kAll, 1 << 20, "test.first");
    Result<MemoryRange> second = allocator.allocate(bufferRequest(MemoryUse::Gpu, 4096));
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    Result<MemoryRange> third = allocator.allocateHeap(MemoryUse::Gpu, kAll, 1 << 20, "test.third");
    REQUIRE_FALSE(third.has_value());
    CHECK(third.error().category == ErrorCategory::OutOfMemory);
    CHECK(fake.allocations == 2);

    // A freed allocation returns its place; the empty block stays and keeps its own.
    allocator.free(*first);
    third = allocator.allocateHeap(MemoryUse::Gpu, kAll, 1 << 20, "test.third");
    REQUIRE(third.has_value());
    allocator.free(*second);
    allocator.free(*third);
    allocator.destroyAll();
    CHECK(fake.live.empty());
}

TEST_CASE("hasMemorylessAttachments and Transient type choice share the same predicate and exclude ordinary uses", "[vulkan]")
{
    const auto checkOrdinaryExcludes = [](const VkPhysicalDeviceMemoryProperties& properties, uint32_t lazyType) {
        for (const MemoryUse use : { MemoryUse::Gpu, MemoryUse::Upload, MemoryUse::Readback, MemoryUse::ArenaPage, MemoryUse::DescriptorHeap })
        {
            for (const uint32_t type : chooseMemoryTypes(properties, use, kAll, false))
            {
                CHECK(type != lazyType);
            }
        }
    };

    // Recorded devices without lazily allocated memory report false and choose no transient type.
    for (const VkPhysicalDeviceMemoryProperties& properties : { rebarOn(), rebarOff(), kosmicKrisp(), xclipse940() })
    {
        CHECK_FALSE(hasMemorylessAttachments(properties));
        CHECK(chooseMemoryTypes(properties, MemoryUse::Transient, kAll, false).empty());
    }

    // MoltenVK exposes a device-local lazily allocated type that only Transient may pick.
    const VkPhysicalDeviceMemoryProperties mvk = moltenVk();
    CHECK(hasMemorylessAttachments(mvk));
    CHECK(chooseMemoryTypes(mvk, MemoryUse::Transient, kAll, false) == std::vector<uint32_t>{ 2 });
    checkOrdinaryExcludes(mvk, 2);

    // Device-local lazy comes before non-device-local lazy even when the lazy-only heap is larger; larger heap wins within a step.
    const VkPhysicalDeviceMemoryProperties mixed = memory(
        { { uint64_t{ 1 } << 30, true }, { uint64_t{ 2 } << 30, true }, { uint64_t{ 4 } << 30, false } },
        { { DL, 0 }, { LAZY, 2 }, { DL | LAZY, 0 }, { DL | LAZY, 1 }, { DL | LAZY | PROTECTED, 1 }, { LAZY | AMD_COHERENT, 2 }, { LAZY | AMD_UNCACHED, 2 } }
    );
    CHECK(hasMemorylessAttachments(mixed));
    CHECK(chooseMemoryTypes(mixed, MemoryUse::Transient, kAll, false) == std::vector<uint32_t>{ 3, 2, 1 });
    CHECK(chooseMemoryTypes(mixed, MemoryUse::Transient, 1u << 1, false) == std::vector<uint32_t>{ 1 });
    CHECK(chooseMemoryTypes(mixed, MemoryUse::Transient, 1u << 0, false).empty());
    for (const uint32_t lazyType : { 1u, 2u, 3u, 4u, 5u, 6u })
    {
        checkOrdinaryExcludes(mixed, lazyType);
    }

    // A device whose only lazy types are protected or AMD debug types reports false and picks none.
    const VkPhysicalDeviceMemoryProperties excluded = memory(
        { { uint64_t{ 1 } << 30, true } }, { { DL, 0 }, { DL | LAZY | PROTECTED, 0 }, { DL | LAZY | AMD_COHERENT, 0 }, { DL | LAZY | AMD_UNCACHED, 0 } }
    );
    CHECK_FALSE(hasMemorylessAttachments(excluded));
    CHECK(chooseMemoryTypes(excluded, MemoryUse::Transient, kAll, false).empty());

    // A device with only a non-device-local lazy type reports true and picks it.
    const VkPhysicalDeviceMemoryProperties lazyOnly = memory({ { uint64_t{ 1 } << 30, true }, { uint64_t{ 1 } << 30, false } }, { { DL, 0 }, { LAZY, 1 } });
    CHECK(hasMemorylessAttachments(lazyOnly));
    CHECK(chooseMemoryTypes(lazyOnly, MemoryUse::Transient, kAll, false) == std::vector<uint32_t>{ 1 });
    checkOrdinaryExcludes(lazyOnly, 1);
}

TEST_CASE("Transient memory allocates dedicated unmapped lazy memory and falls back to Gpu when unavailable or out of memory", "[vulkan]")
{
    const auto fakeImage = reinterpret_cast<VkImage>(uintptr_t{ 0x100 });
    const auto imageRequest = [&](uint64_t size, uint32_t bits = kAll, bool dedicated = false) {
        return MemoryRequest{
            .use = MemoryUse::Transient,
            .kind = BlockKind::Image,
            .requirements = { size, 4096, bits },
            .dedicated = dedicated,
            .dedicatedImage = fakeImage,
            .label = "test.transient",
        };
    };

    // Device-local lazy takes a dedicated, unmapped allocation even when the driver does not ask for one.
    {
        const VkPhysicalDeviceMemoryProperties profile =
            memory({ { uint64_t{ 1 } << 30, true }, { uint64_t{ 1 } << 30, false } }, { { DL, 0 }, { DL | LAZY | HV, 0 }, { LAZY, 1 } });
        FakeNative fake;
        MemoryAllocator allocator;
        allocator.create(profile, fake.native(), false);

        Result<MemoryRange> range = allocator.allocate(imageRequest(65'536));
        REQUIRE(range.has_value());
        CHECK(range->type == 1);
        CHECK(range->block == nullptr);
        CHECK(range->offset == 0);
        CHECK(range->host == nullptr);
        REQUIRE(fake.live.size() == 1);
        CHECK(fake.live.front().second.dedicatedImage == fakeImage);
        CHECK(fake.live.front().second.dedicatedBuffer == VK_NULL_HANDLE);
        CHECK_FALSE(fake.live.front().second.deviceAddress);
        CHECK_FALSE(fake.live.front().second.map);

        // Budget headroom steers from device-local lazy to lazy-only when the first heap lacks room.
        fake.headroom[0] = 0;
        Result<MemoryRange> steered = allocator.allocate(imageRequest(65'536));
        REQUIRE(steered.has_value());
        CHECK(steered->type == 2);
        CHECK(steered->block == nullptr);

        // Budget alone never refuses when no lazy heap has headroom.
        fake.headroom[1] = 0;
        Result<MemoryRange> overBudget = allocator.allocate(imageRequest(65'536));
        REQUIRE(overBudget.has_value());
        CHECK(overBudget->type == 1);

        // When every lazy type fails with OutOfMemory, fallback uses Gpu and keeps the caller's dedicated flag.
        fake.failing = { 1, 2 };
        Result<MemoryRange> fallback = allocator.allocate(imageRequest(65'536, kAll, false));
        REQUIRE(fallback.has_value());
        CHECK(fallback->type == 0);
        CHECK(fallback->block != nullptr);

        Result<MemoryRange> fallbackDedicated = allocator.allocate(imageRequest(65'536, kAll, true));
        REQUIRE(fallbackDedicated.has_value());
        CHECK(fallbackDedicated->type == 0);
        CHECK(fallbackDedicated->block == nullptr);

        // A non-OOM failure propagates instead of falling back to Gpu.
        fake.failCategory = ErrorCategory::DriverFailure;
        const Result<MemoryRange> lost = allocator.allocate(imageRequest(65'536));
        REQUIRE_FALSE(lost.has_value());
        CHECK(lost.error().category == ErrorCategory::DriverFailure);

        // A non-OOM failure on the first lazy type stops the walk immediately instead of being hidden by a later OOM.
        fake.failing.clear();
        fake.failCategory = ErrorCategory::OutOfMemory;
        fake.headroom[0] = UINT64_MAX;
        fake.headroom[1] = UINT64_MAX;
        fake.failByType = { { 1, ErrorCategory::DriverFailure }, { 2, ErrorCategory::OutOfMemory } };
        fake.attempts.clear();
        const Result<MemoryRange> firstLost = allocator.allocate(imageRequest(65'536));
        REQUIRE_FALSE(firstLost.has_value());
        CHECK(firstLost.error().category == ErrorCategory::DriverFailure);
        CHECK(fake.attempts == std::vector<uint32_t>{ 1 });

        // An OOM on the first lazy type moves on to the second lazy type and succeeds there.
        fake.failByType = { { 1, ErrorCategory::OutOfMemory } };
        fake.attempts.clear();
        Result<MemoryRange> secondLazy = allocator.allocate(imageRequest(65'536));
        REQUIRE(secondLazy.has_value());
        CHECK(secondLazy->type == 2);
        CHECK(secondLazy->block == nullptr);
        CHECK(secondLazy->offset == 0);
        CHECK(secondLazy->host == nullptr);
        CHECK(fake.attempts == std::vector<uint32_t>{ 1, 2 });
        CHECK(fake.live.back().second.dedicatedImage == fakeImage);
        fake.failByType.clear();

        allocator.free(*secondLazy);
        allocator.free(*fallbackDedicated);
        allocator.free(*fallback);
        allocator.free(*overBudget);
        allocator.free(*steered);
        allocator.free(*range);
        allocator.destroyAll();
        CHECK(fake.live.empty());
    }

    // No lazy type in memoryTypeBits, or no lazy type at all, falls back directly to Gpu.
    {
        FakeNative fake;
        MemoryAllocator allocator;
        allocator.create(moltenVk(), fake.native(), false);
        Result<MemoryRange> masked = allocator.allocate(imageRequest(4096, ~(1u << 2), false));
        REQUIRE(masked.has_value());
        CHECK(masked->type == 0);
        CHECK(masked->block != nullptr);
        allocator.free(*masked);
        allocator.destroyAll();
        CHECK(fake.live.empty());
    }

    // A request larger than the lazy heap, or hitting maxMemoryAllocationCount, falls back to Gpu before calling the driver.
    {
        const VkPhysicalDeviceMemoryProperties smallLazy = memory({ { uint64_t{ 64 } << 20, true }, { 4096, true } }, { { DL, 0 }, { DL | LAZY, 1 } });
        FakeNative fake;
        MemoryAllocator allocator;
        allocator.create(smallLazy, fake.native(), false, 1);

        Result<MemoryRange> tooBig = allocator.allocate(imageRequest(8192));
        REQUIRE(tooBig.has_value());
        CHECK(tooBig->type == 0);
        CHECK(tooBig->block != nullptr);
        CHECK(fake.allocations == 1);

        // With the one allowed live memory object held by the image block, a second transient image suballocates in it.
        Result<MemoryRange> limitFallback = allocator.allocate(imageRequest(4096));
        REQUIRE(limitFallback.has_value());
        CHECK(limitFallback->type == 0);
        CHECK(limitFallback->block == tooBig->block);
        CHECK(fake.allocations == 1);

        allocator.free(*limitFallback);
        allocator.free(*tooBig);
        allocator.destroyAll();
        CHECK(fake.live.empty());
    }
}
