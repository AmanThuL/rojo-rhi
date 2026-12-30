//----------------------------------------------------------------------------------------------------------------------
/// @file FormatDeathTests.cpp
/// @brief Death tests for the valid-usage rules of the formats chapter: the format queries and their use by a texture or a view.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/Death.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using namespace rojoRHI;

TEST_CASE("VU-rojo-format-0001 a Format value is not an enumerator", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0001", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        (void)device.formatCapabilities(static_cast<Format>(static_cast<uint32_t>(Format::EACRG11Unorm) + 1));
    });
}

TEST_CASE("VU-rojo-format-0005 formatCapabilities is asked about Undefined", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0005", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        (void)device.formatCapabilities(Format::Undefined);
    });
}

TEST_CASE("VU-rojo-format-0003 a Sampled texture is created in a format the device cannot sample", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        FormatCapabilities capabilities = device.formatCapabilities(Format::RGBA8Unorm);
        capabilities.sampled = false;
        core::coreOf(device).setFormatCapabilities(Format::RGBA8Unorm, capabilities);
        (void)device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled });
    });
}

TEST_CASE("VU-rojo-format-0003 a Storage view reinterprets the format as one without storage", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Texture texture =
            test::requireCreated(device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Storage }), "texture");
        (void)device.createView(texture, TextureViewDesc{ .format = Format::RGBA8Unorm_sRGB, .usage = TextureUsage::Storage });
    });
}

TEST_CASE("VU-rojo-format-0003 a Storage view is made of RGB9E5Float without storage write", "[contract][death]")
{
    if (const std::string_view pending = test::formatPending(Format::RGB9E5Float); !pending.empty())
    {
        SKIP(pending);
    }
    {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const bool writable = device.formatCapabilities(Format::RGB9E5Float).storageWrite;
        destroyDevice(device);
        if (!writable)
        {
            SKIP("the device does not report storageWrite for RGB9E5Float");
        }
    }
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Texture texture =
            test::requireCreated(device.createTexture({ .format = Format::RGB9E5Float, .extent = { 4, 4, 1 }, .usage = TextureUsage::Storage }), "texture");
        // RGB9E5Float never reports storageRead, so dropping storageWrite leaves no storage access for a Storage view.
        FormatCapabilities capabilities = device.formatCapabilities(Format::RGB9E5Float);
        capabilities.storageWrite = false;
        core::coreOf(device).setFormatCapabilities(Format::RGB9E5Float, capabilities);
        (void)device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage });
    });
}

TEST_CASE("VU-rojo-format-0003 a Sampled ASTC5x5Unorm texture is created on a device that does not report it", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        core::coreOf(device).setFormatCapabilities(Format::ASTC5x5Unorm, FormatCapabilities{});
        (void)device.createTexture({ .format = Format::ASTC5x5Unorm, .extent = { 5, 5, 1 }, .usage = TextureUsage::Sampled });
    });
}

TEST_CASE("VU-rojo-format-0007 a BC texture is not a multiple of 4 wide", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0007", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        test::requireSampled(device, Format::BC1Unorm);
        (void)device.createTexture({ .format = Format::BC1Unorm, .extent = { 6, 8, 1 }, .usage = TextureUsage::Sampled });
    });
}

TEST_CASE("VU-rojo-format-0007 a BC7Unorm texture is not a multiple of 4 high", "[contract][death]")
{
    if (const std::string_view pending = test::formatPending(Format::BC7Unorm); !pending.empty())
    {
        SKIP(pending);
    }
    ROJORHI_EXPECT_DEATH("VU-rojo-format-0007", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        test::requireSampled(device, Format::BC7Unorm);
        (void)device.createTexture({ .format = Format::BC7Unorm, .extent = { 8, 6, 1 }, .usage = TextureUsage::Sampled });
    });
}
