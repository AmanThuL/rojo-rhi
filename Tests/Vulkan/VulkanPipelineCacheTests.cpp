//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelineCacheTests.cpp
/// @brief Tests the Vulkan pipeline cache blob's header and the check of the driver's cache header, with no device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "VulkanPipelineCache.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    VkPhysicalDeviceProperties device()
    {
        VkPhysicalDeviceProperties properties{};
        properties.vendorID = 0x10de;
        properties.deviceID = 0x2208;
        for (uint32_t i = 0; i < VK_UUID_SIZE; ++i)
        {
            properties.pipelineCacheUUID[i] = static_cast<uint8_t>(i * 7 + 1);
        }
        return properties;
    }

    // A driver's cache bytes: its version-one header for `properties`, then `extra` bytes of its own.
    std::vector<std::byte> driverCache(const VkPhysicalDeviceProperties& properties, size_t extra)
    {
        VkPipelineCacheHeaderVersionOne header{};
        header.headerSize = sizeof(header);
        header.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
        header.vendorID = properties.vendorID;
        header.deviceID = properties.deviceID;
        std::memcpy(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE);
        std::vector<std::byte> bytes(sizeof(header) + extra, std::byte{ 0x5a });
        std::memcpy(bytes.data(), &header, sizeof(header));
        return bytes;
    }

    std::vector<std::byte> blobOf(std::string_view header, const std::vector<std::byte>& cache)
    {
        std::vector<std::byte> blob(header.size());
        std::memcpy(blob.data(), header.data(), header.size());
        blob.insert(blob.end(), cache.begin(), cache.end());
        return blob;
    }

    std::string reasonOf(const std::vector<std::byte>& blob, const VkPhysicalDeviceProperties& properties)
    {
        const auto cache = cacheBytesOf(blob, properties);
        REQUIRE_FALSE(cache.has_value());
        return std::string(cache.error());
    }
} // namespace

TEST_CASE("a Vulkan pipeline cache blob gives back the driver's bytes it was written around", "[vulkan]")
{
    const VkPhysicalDeviceProperties properties = device();
    const std::vector<std::byte> cache = driverCache(properties, 100);
    const std::vector<std::byte> blob = blobOf(cacheBlobHeader(cache.size()), cache);
    const auto read = cacheBytesOf(blob, properties);
    REQUIRE(read.has_value());
    CHECK(std::vector<std::byte>(read->begin(), read->end()) == cache);

    // A device that could make no cache writes `cache 0`, which reads as no bytes and no refusal.
    const std::vector<std::byte> none = blobOf(cacheBlobHeader(0), {});
    const auto empty = cacheBytesOf(none, properties);
    REQUIRE(empty.has_value());
    CHECK(empty->empty());
}

TEST_CASE("a Vulkan pipeline cache blob of another backend, blob version or RojoRHI version is refused", "[vulkan]")
{
    const VkPhysicalDeviceProperties properties = device();
    const std::vector<std::byte> cache = driverCache(properties, 8);
    const std::string header = cacheBlobHeader(cache.size());
    std::string d3d12 = header;
    d3d12.replace(0, std::string_view("rojorhi.vulkan.pipelinecache").size(), "rojorhi.d3d12.pipelinecache");
    CHECK(reasonOf(blobOf(d3d12, cache), properties) == "was not written by the Vulkan backend");
    CHECK(reasonOf({ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 }, std::byte{ 4 } }, properties) == "was not written by the Vulkan backend");
    std::string version = header;
    version.replace(version.find("version 1"), 9, "version 2");
    CHECK(reasonOf(blobOf(version, cache), properties) == "has another blob version");
    std::string rojorhi = header;
    rojorhi.replace(rojorhi.find("\nrojorhi ") + 9, 1, "9");
    CHECK(reasonOf(blobOf(rojorhi, cache), properties) == "was written by another RojoRHI version");
    // One byte more or less than the cache line counts.
    std::vector<std::byte> longer = blobOf(header, cache);
    longer.push_back(std::byte{ 0 });
    CHECK(reasonOf(longer, properties) == "has a cache line that does not count the bytes after it");
    std::vector<std::byte> shorter = blobOf(header, cache);
    shorter.pop_back();
    CHECK(reasonOf(shorter, properties) == "has a cache line that does not count the bytes after it");
}

TEST_CASE("a Vulkan pipeline cache blob written on another device or by another driver is refused", "[vulkan]")
{
    const VkPhysicalDeviceProperties properties = device();
    const std::vector<std::byte> cache = driverCache(properties, 8);
    const std::vector<std::byte> blob = blobOf(cacheBlobHeader(cache.size()), cache);

    VkPhysicalDeviceProperties vendor = properties;
    vendor.vendorID = 0x1002;
    CHECK(reasonOf(blob, vendor) == "was written on another device");
    VkPhysicalDeviceProperties model = properties;
    model.deviceID = 0x2204;
    CHECK(reasonOf(blob, model) == "was written on another device");
    VkPhysicalDeviceProperties driver = properties;
    driver.pipelineCacheUUID[15] ^= 0xff;
    CHECK(reasonOf(blob, driver) == "was written by another driver");

    // Cache bytes shorter than Vulkan's header, or whose header is not version one.
    const std::vector<std::byte> stub(8, std::byte{ 0 });
    CHECK(reasonOf(blobOf(cacheBlobHeader(stub.size()), stub), properties) == "holds cache bytes too short for Vulkan's cache header");
    std::vector<std::byte> other = cache;
    const uint32_t two = 2;
    std::memcpy(other.data() + sizeof(uint32_t), &two, sizeof(two));
    CHECK(reasonOf(blobOf(cacheBlobHeader(other.size()), other), properties) == "holds cache bytes whose Vulkan cache header is not version one");
    // Version one's header is exactly 32 bytes (VUID-VkPipelineCacheHeaderVersionOne-headerSize-04967).
    std::vector<std::byte> longer = cache;
    const uint32_t size = sizeof(VkPipelineCacheHeaderVersionOne) + 1;
    std::memcpy(longer.data(), &size, sizeof(size));
    CHECK(reasonOf(blobOf(cacheBlobHeader(longer.size()), longer), properties) == "holds cache bytes whose Vulkan cache header is not version one");
}
