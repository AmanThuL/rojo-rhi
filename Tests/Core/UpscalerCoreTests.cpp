//----------------------------------------------------------------------------------------------------------------------
/// @file UpscalerCoreTests.cpp
/// @brief Tests the record the core keeps for an upscaler and the kind resolution of its creation.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Upscalers.h"
#include "Support/RequireCreated.h"
#include "Support/UpscaleKit.h"

#include "Support/Death.h"

#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace rojoRHI;
using rojoRHI::test::UpscaleKit;

namespace {
    constexpr std::array<UpscalerSupport, 2> kShortList = { { { UpscalerKind::FSR, 0.5f, 1.0f }, { UpscalerKind::XeSS, 0.5f, 1.0f } } };

    const core::UpscalerRecord& recordOf(Device device, Upscaler upscaler)
    {
        return *core::coreOf(device).pool<Upscaler>().lookup(upscaler).record;
    }
} // namespace

TEST_CASE("the smallest content keeps its scale to the output within the maximum", "[core]")
{
    // 128 over 3 is 42.67: 42 would pass a maximum scale of 3, so 43.
    const Extent2D third = core::smallestContent({ 64, 64 }, { 128, 128 }, 3.0f);
    CHECK(third.width == 43);
    CHECK(third.height == 43);
    // An exact quotient is the smallest itself, per axis.
    const Extent2D half = core::smallestContent({ 100, 60 }, { 200, 120 }, 2.0f);
    CHECK(half.width == 100);
    CHECK(half.height == 60);
    // Never above the input, never below one texel.
    const Extent2D capped = core::smallestContent({ 10, 10 }, { 128, 128 }, 2.0f);
    CHECK(capped.width == 10);
    CHECK(capped.height == 10);
    const Extent2D one = core::smallestContent({ 1, 4 }, { 1, 4 }, 4.0f);
    CHECK(one.width == 1);
    CHECK(one.height == 1);
    // An output above 2^24 has no exact float: 16777217 over 4 is 4194304.25, so 4194305, not the 4194304 a float gives.
    const Extent2D wide = core::smallestContent({ 8388608, 1 }, { 16777217, 1 }, 4.0f);
    CHECK(wide.width == 4194305);
}

TEST_CASE("an upscaler's record keeps its description", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Upscaler upscaler = test::requireCreated(
        device.createUpscaler(
            UpscalerDesc{ .kind = UpscalerKind::FSR,
                          .input = { 40, 30 },
                          .output = { 80, 60 },
                          .color = Format::RGBA8Unorm,
                          .depth = Format::D32FloatS8,
                          .motion = Format::RG16Float,
                          .outputFormat = Format::BGRA8Unorm,
                          .flags = UpscalerFlags::HDR | UpscalerFlags::AutoExposure,
                          .label = "core.upscaler" }
        ),
        "upscaler"
    );
    const core::UpscalerRecord& record = recordOf(device, upscaler);
    CHECK(record.label == "core.upscaler");
    CHECK(record.kind == UpscalerKind::FSR);
    CHECK(record.input.width == 40);
    CHECK(record.input.height == 30);
    CHECK(record.output.width == 80);
    CHECK(record.output.height == 60);
    CHECK(record.color == Format::RGBA8Unorm);
    CHECK(record.depth == Format::D32FloatS8);
    CHECK(record.motion == Format::RG16Float);
    CHECK(record.outputFormat == Format::BGRA8Unorm);
    CHECK(record.flags == (UpscalerFlags::HDR | UpscalerFlags::AutoExposure));
    CHECK(record.lastFrame.frame == 0);
    destroyDevice(device);
}

TEST_CASE("an unlabelled upscaler takes the default label", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Upscaler upscaler = test::requireCreated(device.createUpscaler(UpscalerDesc{ .input = { 8, 8 }, .output = { 8, 8 } }), "upscaler");
    CHECK(recordOf(device, upscaler).label == "rojorhi.upscaler.unnamed");
    destroyDevice(device);
}

TEST_CASE("Auto resolves to the first kind the device lists", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::coreOf(device).capabilities().upscalers = kShortList;
    const Upscaler upscaler =
        test::requireCreated(device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::Auto, .input = { 8, 8 }, .output = { 8, 8 } }), "upscaler");
    CHECK(recordOf(device, upscaler).kind == UpscalerKind::FSR);
    destroyDevice(device);
}

TEST_CASE("Auto passes over XeSS for the next kind the device lists", "[core]")
{
    constexpr std::array<UpscalerSupport, 2> kXessFirst = { { { UpscalerKind::XeSS, 0.5f, 1.0f }, { UpscalerKind::FSR, 0.5f, 1.0f } } };
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::coreOf(device).capabilities().upscalers = kXessFirst;
    const Upscaler upscaler =
        test::requireCreated(device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::Auto, .input = { 8, 8 }, .output = { 8, 8 } }), "upscaler");
    CHECK(recordOf(device, upscaler).kind == UpscalerKind::FSR);
    destroyDevice(device);
}

TEST_CASE("Auto on a device that lists only XeSS is an error", "[core]")
{
    constexpr std::array<UpscalerSupport, 1> kXessOnly = { { { UpscalerKind::XeSS, 0.5f, 1.0f } } };
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::coreOf(device).capabilities().upscalers = kXessOnly;
    const Result<Upscaler> upscaler = device.createUpscaler(UpscalerDesc{ .input = { 8, 8 }, .output = { 8, 8 } });
    REQUIRE_FALSE(upscaler.has_value());
    CHECK(upscaler.error().category == ErrorCategory::Unsupported);
    CHECK(core::coreOf(device).pool<Upscaler>().liveCount() == 0);
    destroyDevice(device);
}

TEST_CASE("a kind missing from a shorter list is an error and a listed one still works", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::coreOf(device).capabilities().upscalers = kShortList;
    for (const char* label : { "core.upscaler.first", "core.upscaler.second" })
    {
        const Result<Upscaler> missing =
            device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::MetalFX, .input = { 8, 8 }, .output = { 8, 8 }, .label = label });
        REQUIRE_FALSE(missing.has_value());
        CHECK(missing.error().category == ErrorCategory::Unsupported);
        CHECK(missing.error().message.contains(label));
    }
    CHECK(core::coreOf(device).pool<Upscaler>().liveCount() == 0);
    CHECK(device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::XeSS, .input = { 8, 8 }, .output = { 8, 8 } }).has_value());
    destroyDevice(device);
}

TEST_CASE("Auto on a device that lists no kind is an error", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::coreOf(device).capabilities().upscalers = {};
    for (const char* label : { "core.upscaler.first", "core.upscaler.second" })
    {
        const Result<Upscaler> upscaler = device.createUpscaler(UpscalerDesc{ .input = { 8, 8 }, .output = { 8, 8 }, .label = label });
        REQUIRE_FALSE(upscaler.has_value());
        CHECK(upscaler.error().category == ErrorCategory::Unsupported);
        CHECK(upscaler.error().message.contains(label));
    }
    destroyDevice(device);
}

TEST_CASE("prepareUpscaler resolves Auto and rejects an unlisted kind without allocating", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    core::DeviceCore& core = core::coreOf(device);
    core.capabilities().upscalers = kShortList;
    const Result<core::UpscalerRecord> resolved =
        core::prepareUpscaler(core, UpscalerDesc{ .kind = UpscalerKind::Auto, .input = { 8, 8 }, .output = { 16, 16 }, .label = "core.prepared" });
    REQUIRE(resolved.has_value());
    CHECK(resolved->kind == UpscalerKind::FSR);
    CHECK(resolved->label == "core.prepared");
    CHECK(resolved->output.width == 16);
    CHECK(resolved->native == nullptr);
    CHECK(core.pool<Upscaler>().liveCount() == 0);
    const Result<core::UpscalerRecord> missing =
        core::prepareUpscaler(core, UpscalerDesc{ .kind = UpscalerKind::MetalFX, .input = { 8, 8 }, .output = { 8, 8 } });
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().category == ErrorCategory::Unsupported);
    CHECK(core.pool<Upscaler>().liveCount() == 0);
    destroyDevice(device);
}

TEST_CASE("an upscale stores the frame it was recorded in", "[core]")
{
#ifdef NDEBUG
    SKIP("the frame stamp is a Debug-tier check");
#endif
    UpscaleKit kit;
    kit.upscale();
    CHECK(core::coreOf(kit.kit.device).pool<Upscaler>().lookup(kit.upscaler).record->lastFrame.frame != 0);
    kit.kit.finish();
}

TEST_CASE("an upscaler created in a reused slot starts with no frame stamp", "[core]")
{
    UpscaleKit kit;
    kit.upscale();
    // The list that names the upscaler is submitted before the destroy (VU-rojo-device-0007).
    kit.nextFrame();
    kit.kit.device.destroy(kit.upscaler);
    // Retire the frame slots until the destroyed upscaler's slot is free to reuse.
    for (int frame = 0; frame < 3; ++frame)
    {
        kit.nextFrame();
    }
    const Upscaler reused = test::requireCreated(kit.kit.device.createUpscaler(kit.desc), "reused upscaler");
    CHECK(recordOf(kit.kit.device, reused).lastFrame.frame == 0);
    kit.kit.list.upscale(reused, kit.params);
    kit.kit.finish();
}

TEST_CASE("VU-rojo-upscale-0018 a DLSS upscale's content is below the upscaler's smallest", "[core][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-upscale-0018", [] {
        UpscalerDesc desc = UpscaleKit::defaultDesc();
        desc.kind = UpscalerKind::DLSS;
        UpscaleKit kit(QueueType::Graphics, desc);
        // Null models every kind but MetalFX as taking any content, so the case sets the smallest a DLSS mode would.
        core::coreOf(kit.kit.device).pool<Upscaler>().lookup(kit.upscaler).record->minInputContent = { 40, 40 };
        kit.params.inputContent = { 40, 39 };
        kit.upscale();
    });
}

TEST_CASE("a MetalFX or FSR upscale's content below the stored smallest is not VU-rojo-upscale-0018's", "[core]")
{
    for (const UpscalerKind kind : { UpscalerKind::MetalFX, UpscalerKind::FSR })
    {
        UpscalerDesc desc = UpscaleKit::defaultDesc();
        desc.kind = kind;
        UpscaleKit kit(QueueType::Graphics, desc);
        core::coreOf(kit.kit.device).pool<Upscaler>().lookup(kit.upscaler).record->minInputContent = { 40, 40 };
        kit.params.inputContent = { 32, 32 };
        kit.upscale();
        kit.kit.finish();
    }
}
