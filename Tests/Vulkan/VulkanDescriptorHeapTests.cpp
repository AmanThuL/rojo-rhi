//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanDescriptorHeapTests.cpp
/// @brief Tests the layout of the Vulkan device's two descriptor heaps on reported heap properties, with no device.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    // The RTX 3080 Ti on driver 621.14, as vulkaninfo reports `VkPhysicalDeviceDescriptorHeapPropertiesEXT`.
    VkPhysicalDeviceDescriptorHeapPropertiesEXT rtx3080Ti()
    {
        VkPhysicalDeviceDescriptorHeapPropertiesEXT heap{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT };
        heap.samplerHeapAlignment = 0x20;
        heap.resourceHeapAlignment = 0x40;
        heap.maxSamplerHeapSize = 0x20000;
        heap.maxResourceHeapSize = 0x2000000;
        heap.minSamplerHeapReservedRange = 0x200;
        heap.minResourceHeapReservedRange = 0x17a00;
        heap.samplerDescriptorSize = 0x20;
        heap.imageDescriptorSize = 0x20;
        heap.bufferDescriptorSize = 0x10;
        heap.samplerDescriptorAlignment = 0x20;
        heap.imageDescriptorAlignment = 0x20;
        heap.bufferDescriptorAlignment = 0x8;
        return heap;
    }
} // namespace

TEST_CASE("the RTX 3080 Ti's resource heap holds every view slot, then the reserved range, and fills its largest size", "[vulkan]")
{
    const HeapLayout layout = resourceHeapLayout(rtx3080Ti());
    CHECK(layout.slots == 1'045'552);
    CHECK(layout.stride == 32);
    CHECK(layout.reservedOffset == layout.slots * 32);
    CHECK(layout.reservedSize == 0x17a00);
    CHECK(layout.size == 0x2000000);
    CHECK(layout.alignment == 0x40);
}

TEST_CASE("the RTX 3080 Ti's sampler heap holds 4,080 sampler slots, then the reserved range", "[vulkan]")
{
    const HeapLayout layout = samplerHeapLayout(rtx3080Ti());
    CHECK(layout.slots == 4'080);
    CHECK(layout.reservedOffset == 4'080 * 32);
    CHECK(layout.size == 0x20000);
    CHECK(layout.alignment == 0x20);
}

TEST_CASE("heaps of 2 GiB are laid out at 1,048,576 view slots and 4,096 sampler slots, then their reserved ranges", "[vulkan]")
{
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap = rtx3080Ti();
    heap.maxResourceHeapSize = 2ull << 30;
    heap.maxSamplerHeapSize = 2ull << 30;
    heap.imageDescriptorSize = 64;
    heap.imageDescriptorAlignment = 64;

    const HeapLayout resource = resourceHeapLayout(heap);
    CHECK(resource.slots == 1'048'576);
    CHECK(resource.reservedOffset == 67'108'864);
    CHECK(resource.size == 67'108'864 + 0x17a00);

    const HeapLayout sampler = samplerHeapLayout(heap);
    CHECK(sampler.slots == 4'096);
    CHECK(sampler.reservedOffset == 131'072);
    CHECK(sampler.size == 131'072 + 0x200);

    // Smaller descriptors make smaller heaps: the bounds are on slots and not on bytes.
    heap.imageDescriptorSize = 32;
    heap.imageDescriptorAlignment = 32;
    heap.samplerDescriptorSize = 16;
    heap.samplerDescriptorAlignment = 16;
    CHECK(resourceHeapLayout(heap).slots == 1'048'576);
    CHECK(resourceHeapLayout(heap).size == 33'554'432 + 0x17a00);
    CHECK(samplerHeapLayout(heap).slots == 4'096);
    CHECK(samplerHeapLayout(heap).size == 65'536 + 0x200);
}

TEST_CASE("a resource heap's reserved range starts where both the image and buffer descriptor alignments allow", "[vulkan]")
{
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap = rtx3080Ti();
    // Slots of 48 bytes, and a 64-byte buffer descriptor alignment for the reserved range's offset.
    heap.imageDescriptorSize = 48;
    heap.imageDescriptorAlignment = 16;
    heap.bufferDescriptorAlignment = 64;
    heap.minResourceHeapReservedRange = 256;
    // Four slots end at 192, a multiple of 64, and fill the heap.
    heap.maxResourceHeapSize = 4 * 48 + 256;
    HeapLayout layout = resourceHeapLayout(heap);
    CHECK(layout.slots == 4);
    CHECK(layout.reservedOffset == 192);
    CHECK(layout.size == heap.maxResourceHeapSize);
    // One byte less fits three slots by size, but they end at 144, which rounds to 192 and leaves the reserved range one
    // byte short, so the heap holds two, whose end at 96 rounds to 128.
    heap.maxResourceHeapSize -= 1;
    layout = resourceHeapLayout(heap);
    CHECK(layout.slots == 2);
    CHECK(layout.reservedOffset == 128);
    CHECK(layout.size == 128 + 256);
}

TEST_CASE("a resource heap with no reserved range fills its largest size with slots and binds its reservation at 0", "[vulkan]")
{
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap = rtx3080Ti();
    heap.imageDescriptorSize = 32;
    heap.imageDescriptorAlignment = 16;
    heap.bufferDescriptorAlignment = 64;
    heap.minResourceHeapReservedRange = 0;
    // Three slots end at 96, which a reservation would round to 128; with none, all three fit.
    heap.maxResourceHeapSize = 3 * 32;
    const HeapLayout layout = resourceHeapLayout(heap);
    CHECK(layout.slots == 3);
    CHECK(layout.reservedOffset == 0);
    CHECK(layout.reservedSize == 0);
    CHECK(layout.size == 3 * 32);
}
