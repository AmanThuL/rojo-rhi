//----------------------------------------------------------------------------------------------------------------------
/// @file NullFormatTests.cpp
/// @brief Tests what the Null backend reports for formats, which no other backend need match.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

using namespace rojoRHI;

TEST_CASE("the Null device reports every capability the reference allows a color format", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const Format format : { Format::BGRA8Unorm,
                                 Format::RGBA8Unorm,
                                 Format::RGBA16Float,
                                 Format::RG16Float,
                                 Format::R8Unorm,
                                 Format::R16Float,
                                 Format::R32Float,
                                 Format::RGB10A2Unorm,
                                 Format::RG8Unorm,
                                 Format::R16Unorm,
                                 Format::RG16Unorm,
                                 Format::RGBA16Unorm,
                                 Format::RG32Float,
                                 Format::RGBA32Float,
                                 Format::RG11B10Float })
    {
        CAPTURE(static_cast<uint32_t>(format));
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled);
        CHECK(caps.filterLinear);
        CHECK(caps.storageRead);
        CHECK(caps.storageWrite);
        CHECK(caps.colorAttachment);
        CHECK(caps.blend);
        CHECK(caps.resolve);
        CHECK(caps.sparse);
        CHECK_FALSE(caps.depthAttachment);
        CHECK(caps.sampleCounts == 0b1111);
    }
    destroyDevice(device);
}

TEST_CASE("the Null device reports no storage for an sRGB format", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const FormatCapabilities caps = device.formatCapabilities(Format::RGBA8Unorm_sRGB);
    CHECK(caps.sampled);
    CHECK(caps.colorAttachment);
    CHECK(caps.blend);
    CHECK_FALSE(caps.storageRead);
    CHECK_FALSE(caps.storageWrite);
    destroyDevice(device);
}

TEST_CASE("the Null device reports a block-compressed format as sampled only", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const Format format : { Format::BC1Unorm,
                                 Format::BC1Unorm_sRGB,
                                 Format::BC3Unorm,
                                 Format::BC3Unorm_sRGB,
                                 Format::BC4Unorm,
                                 Format::BC5Unorm,
                                 Format::BC6HUfloat,
                                 Format::BC6HFloat,
                                 Format::BC7Unorm,
                                 Format::BC7Unorm_sRGB })
    {
        CAPTURE(static_cast<uint32_t>(format));
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled);
        CHECK(caps.filterLinear);
        CHECK(caps.sparse);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.depthAttachment);
        CHECK_FALSE(caps.resolve);
        CHECK(caps.sampleCounts == 1);
    }
    for (const Format format : { Format::ASTC4x4Unorm,
                                 Format::ASTC4x4Unorm_sRGB,
                                 Format::ASTC5x5Unorm,
                                 Format::ASTC5x5Unorm_sRGB,
                                 Format::ASTC6x6Unorm,
                                 Format::ASTC6x6Unorm_sRGB,
                                 Format::ASTC8x8Unorm,
                                 Format::ASTC8x8Unorm_sRGB,
                                 Format::ETC2RGB8Unorm,
                                 Format::ETC2RGB8Unorm_sRGB,
                                 Format::ETC2RGBA8Unorm,
                                 Format::ETC2RGBA8Unorm_sRGB,
                                 Format::EACR11Unorm,
                                 Format::EACRG11Unorm })
    {
        CAPTURE(static_cast<uint32_t>(format));
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled);
        CHECK(caps.filterLinear);
        CHECK_FALSE(caps.sparse);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.depthAttachment);
        CHECK_FALSE(caps.resolve);
        CHECK(caps.sampleCounts == 1);
    }
    destroyDevice(device);
}

TEST_CASE("the Null device reports a depth format as a depth attachment without storage or color use", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const Format format : { Format::D32Float, Format::D32FloatS8, Format::D16Unorm })
    {
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled);
        CHECK(caps.filterLinear);
        CHECK(caps.depthAttachment);
        CHECK(caps.sparse);
        CHECK(caps.sampleCounts == 0b1111);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.resolve);
    }
    destroyDevice(device);
}

TEST_CASE("the Null device reports RGB9E5Float with storage writes and attachment roles but never storage reads", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const FormatCapabilities caps = device.formatCapabilities(Format::RGB9E5Float);
    CHECK(caps.sampled);
    CHECK(caps.filterLinear);
    CHECK_FALSE(caps.storageRead);
    CHECK(caps.storageWrite);
    CHECK(caps.colorAttachment);
    CHECK(caps.blend);
    CHECK(caps.resolve);
    CHECK(caps.sparse);
    CHECK_FALSE(caps.depthAttachment);
    CHECK(caps.sampleCounts == 0b1111);
    destroyDevice(device);
}

TEST_CASE("the Null device reports an unsigned-integer format as loaded, stored and rendered, never filtered, blended or resolved", "[null]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const Format format :
         { Format::R8Uint, Format::R16Uint, Format::R32Uint, Format::RG16Uint, Format::RG32Uint, Format::RGBA8Uint, Format::RGBA16Uint, Format::RGBA32Uint })
    {
        CAPTURE(static_cast<uint32_t>(format));
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled);
        CHECK(caps.storageRead);
        CHECK(caps.storageWrite);
        CHECK(caps.colorAttachment);
        CHECK(caps.sparse);
        CHECK(caps.sampleCounts == 0b1111);
        CHECK_FALSE(caps.filterLinear);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.resolve);
        CHECK_FALSE(caps.depthAttachment);
    }
    destroyDevice(device);
}
