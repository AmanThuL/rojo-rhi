//----------------------------------------------------------------------------------------------------------------------
/// @file DeviceDeathTests.cpp
/// @brief Death tests for the valid-usage rules of the device chapter and the object-handle and label rules it relies on.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Death.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace rojoRHI;

TEST_CASE("VU-rojo-device-0001 framesInFlight is not 2 or 3", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0001", [] { (void)createDevice({ .framesInFlight = 4, .pipelineCacheData = false }); });
}

TEST_CASE("VU-rojo-device-0002 destroyDevice runs while a frame is open", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0002", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        device.beginFrame();
        destroyDevice(device);
    });
}

TEST_CASE("VU-rojo-device-0003 beginFrame runs while a frame is open", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        device.beginFrame();
        device.beginFrame();
    });
}

TEST_CASE("VU-rojo-device-0004 endFrame runs with no frame open", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0004", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        device.endFrame();
    });
}

TEST_CASE("VU-rojo-core-0004 a default-constructed Device calls a member", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0004", [] {
        Device device;
        device.beginFrame();
    });
}

TEST_CASE("VU-rojo-core-0006 a label is not valid UTF-8", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0006", [] { (void)createDevice({ .label = "bad\xFF", .pipelineCacheData = false }); });
}

TEST_CASE("VU-rojo-core-0007 a label contains a NUL character", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0007", [] { (void)createDevice({ .label = std::string_view("a\0b", 3), .pipelineCacheData = false }); });
}

TEST_CASE("VU-rojo-core-0004 a default-constructed Swapchain is destroyed", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0004", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        device.destroy(Swapchain{});
    });
}

TEST_CASE("VU-rojo-core-0001 a null Buffer is destroyed", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0001", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        device.destroy(Buffer{});
    });
}

TEST_CASE("VU-rojo-core-0002 a Buffer is destroyed twice", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0002", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 64 }), "buffer");
        device.destroy(buffer);
        device.destroy(buffer);
    });
}

TEST_CASE("VU-rojo-core-0003 a Buffer's bits are destroyed as a Texture", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 64 }), "buffer");
        device.destroy(Texture{ buffer.bits });
    });
}

TEST_CASE("VU-rojo-core-0001 a null Buffer is looked up", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0001", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        (void)device.address(Buffer{});
    });
}

TEST_CASE("VU-rojo-core-0002 a destroyed Buffer is looked up", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0002", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 64 }), "buffer");
        device.destroy(buffer);
        (void)device.address(buffer);
    });
}

TEST_CASE("VU-rojo-core-0003 a Texture's bits are looked up as a Buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-core-0003", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const Texture texture =
            test::requireCreated(device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled }), "texture");
        (void)device.address(Buffer{ texture.bits });
    });
}

TEST_CASE("VU-rojo-device-0011 applicationId is too short to be a GUID", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0011", [] {
        (void)createDevice({ .pipelineCacheData = false, .applicationId = "8d0f5e2a-4b7c-4c1e-9a3d-2f6b7e1c0a9" });
    });
}

TEST_CASE("VU-rojo-device-0011 applicationId has a non-hexadecimal digit", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0011", [] {
        (void)createDevice({ .pipelineCacheData = false, .applicationId = "8d0f5e2a-4b7c-4c1e-9a3d-2f6b7e1c0a9g" });
    });
}

TEST_CASE("VU-rojo-device-0011 applicationId has a hyphen out of place", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-device-0011", [] {
        (void)createDevice({ .pipelineCacheData = false, .applicationId = "8d0f5e2a4-b7c-4c1e-9a3d-2f6b7e1c0a95" });
    });
}
