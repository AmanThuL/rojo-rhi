//----------------------------------------------------------------------------------------------------------------------
/// @file UpscalerTests.cpp
/// @brief Tests the reference behaviour of upscalers and upscales (chapter 12) that every backend shares.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/RequireCreated.h"
#include "Support/UpscaleKit.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <thread>

using namespace rojoRHI;
using rojoRHI::test::UpscaleKit;

namespace {
    // Two upscales write the same output, so a barrier lies between them (VU-rojo-sync-0021).
    void orderUpscales(CommandList list)
    {
        list.barrier(std::array<GlobalBarrier, 1>{ GlobalBarrier{ Stage::ComputeShader, Access::ShaderWrite, Stage::ComputeShader, Access::ShaderWrite } });
    }
} // namespace

TEST_CASE("an upscaler is created from the default description with Auto", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const UpscalerDesc desc{ .input = { 64, 64 }, .output = { 128, 128 } };
    const Result<Upscaler> upscaler = device.createUpscaler(desc);
    const std::span<const UpscalerSupport> listed = device.capabilities().upscalers;
    const auto first = std::ranges::find_if(listed, [](const UpscalerSupport& support) { return support.kind != UpscalerKind::XeSS; });
    if (first != listed.end())
    {
        if (upscaler.has_value())
        {
            device.destroy(*upscaler);
            destroyDevice(device);
        }
        else
        {
            // The reference lets creation refuse an extent ratio, a format or the platform's object, so a refusal of Auto is compared with the first listed
            // kind other than XeSS, created by name with the same descriptor, and that refusal must have the same category as Auto's. A refusal for memory on
            // either call is not compared and ends the case as a skip, because a retry after OutOfMemory may succeed.
            const UpscalerKind firstKind = first->kind;
            UpscalerDesc namedDesc = desc;
            namedDesc.kind = firstKind;
            const Result<Upscaler> named = device.createUpscaler(namedDesc);
            if (named.has_value())
            {
                device.destroy(*named);
            }
            destroyDevice(device);
            const Error& autoError = upscaler.error();
            INFO("Auto: category=" << static_cast<int>(autoError.category) << ", message=" << autoError.message);
            INFO("named kind=" << static_cast<int>(firstKind));
            if (autoError.category == ErrorCategory::OutOfMemory)
            {
                SKIP(
                    std::format(
                        "Auto was refused for memory (category={}, message={}), so the refusals are not compared",
                        static_cast<int>(autoError.category),
                        autoError.message
                    )
                );
            }
            else if (named.has_value())
            {
                FAIL("Auto was refused while the first listed kind other than XeSS accepts the same descriptor");
            }
            else
            {
                const Error& namedError = named.error();
                INFO("named: category=" << static_cast<int>(namedError.category) << ", message=" << namedError.message);
                if (namedError.category == ErrorCategory::OutOfMemory)
                {
                    SKIP(
                        std::format(
                            "the named kind was refused for memory (category={}, message={}), so the refusals are not compared",
                            static_cast<int>(namedError.category),
                            namedError.message
                        )
                    );
                }
                CHECK(namedError.category == autoError.category);
            }
        }
    }
    else
    {
        if (upscaler.has_value())
        {
            device.destroy(*upscaler);
        }
        destroyDevice(device);
        REQUIRE_FALSE(upscaler.has_value());
        CHECK(upscaler.error().category == ErrorCategory::Unsupported);
    }
}

TEST_CASE("every kind the device lists can be created", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const UpscalerSupport& support : device.capabilities().upscalers)
    {
        const Result<Upscaler> upscaler = device.createUpscaler(UpscalerDesc{ .kind = support.kind, .input = { 64, 64 }, .output = { 64, 64 } });
        CHECK(upscaler.has_value());
    }
    destroyDevice(device);
}

TEST_CASE("an upscaler at a listed kind's smallest input scale is created", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const UpscalerSupport& support : device.capabilities().upscalers)
    {
        const auto axis = static_cast<uint32_t>(std::ceil(128.0 * support.minInputScale));
        const Result<Upscaler> upscaler = device.createUpscaler(UpscalerDesc{ .kind = support.kind, .input = { axis, axis }, .output = { 128, 128 } });
        REQUIRE(upscaler.has_value());
        device.destroy(*upscaler);
    }
    destroyDevice(device);
}

TEST_CASE("each kind's smallest content lies within its input, and is MetalFX's listed minimum", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const UpscalerSupport& support : device.capabilities().upscalers)
    {
        const auto axis = static_cast<uint32_t>(std::ceil(128.0 * std::max(support.minInputScale, 0.5f)));
        const UpscalerDesc desc{ .kind = support.kind, .input = { axis, axis }, .output = { 128, 128 } };
        const Result<Upscaler> created = device.createUpscaler(desc);
        if (!created)
        {
            // The reference lets a listed kind refuse an extent (chapter 12).
            continue;
        }
        const Upscaler upscaler = *created;
        const Extent2D smallest = device.minInputContent(upscaler);
        CHECK(smallest.width >= 1);
        CHECK(smallest.height >= 1);
        CHECK(smallest.width <= desc.input.width);
        CHECK(smallest.height <= desc.input.height);
        // MetalFX's listed range is the content it takes, so its smallest is the least content within it: one texel less
        // falls below it. FSR takes any content, below its listed range too.
        if (support.kind == UpscalerKind::MetalFX)
        {
            const auto scaleOf = [&](uint32_t content) { return static_cast<double>(content) / static_cast<double>(desc.output.width); };
            const double least = support.minInputScale * (1.0 - 1e-6);
            CHECK(scaleOf(smallest.width) >= least);
            CHECK(scaleOf(smallest.height) >= least);
            CHECK((smallest.width == 1 || scaleOf(smallest.width - 1) < support.minInputScale));
            CHECK((smallest.height == 1 || scaleOf(smallest.height - 1) < support.minInputScale));
        }
        if (support.kind == UpscalerKind::FSR)
        {
            CHECK(smallest.width == 1);
            CHECK(smallest.height == 1);
        }
        // Fixed at creation.
        CHECK(device.minInputContent(upscaler).width == smallest.width);
        CHECK(device.minInputContent(upscaler).height == smallest.height);
        device.destroy(upscaler);
    }
    destroyDevice(device);
}

TEST_CASE("a kind the device does not list is an error, never a substitution", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::span<const UpscalerSupport> listed = device.capabilities().upscalers;
    for (const UpscalerKind kind : { UpscalerKind::MetalFX, UpscalerKind::DLSS, UpscalerKind::FSR, UpscalerKind::XeSS })
    {
        if (std::ranges::find(listed, kind, &UpscalerSupport::kind) == listed.end())
        {
            const Result<Upscaler> upscaler = device.createUpscaler(UpscalerDesc{ .kind = kind, .input = { 64, 64 }, .output = { 64, 64 } });
            REQUIRE_FALSE(upscaler.has_value());
            CHECK(upscaler.error().category == ErrorCategory::Unsupported);
        }
    }
    destroyDevice(device);
}

TEST_CASE("an upscaler with every flag and an equal output extent is created", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const UpscalerFlags flags = UpscalerFlags::HDR | UpscalerFlags::ReversedDepth | UpscalerFlags::AutoExposure;
    // 64 by 32 texels: DLSS refuses an axis under 32 texels, an extent the reference lets an implementation refuse.
    for (const UpscalerSupport& support : device.capabilities().upscalers)
    {
        CAPTURE(static_cast<int>(support.kind));
        const Result<Upscaler> upscaler =
            device.createUpscaler(UpscalerDesc{ .kind = support.kind, .input = { 64, 32 }, .output = { 64, 32 }, .flags = flags });
        INFO((upscaler ? std::string() : upscaler.error().message));
        CHECK(upscaler.has_value());
    }
    destroyDevice(device);
}

TEST_CASE("a valid upscale records on a graphics list", "[contract]")
{
    UpscaleKit kit;
    kit.upscale();
    kit.kit.finish();
}

TEST_CASE("an upscale with the optional inputs, a content rectangle and a label records", "[contract]")
{
    UpscaleKit kit;
    kit.params.exposure = kit.exposureTexture();
    kit.params.reactive = kit.reactiveTexture();
    // A content inside the input, and at least the upscaler's smallest (VU-rojo-upscale-0018).
    const Extent2D least = kit.kit.device.minInputContent(kit.upscaler);
    kit.params.inputContent = { std::max(32u, least.width), std::max(48u, least.height) };
    kit.params.jitterX = 0.25f;
    kit.params.jitterY = -0.25f;
    kit.params.preExposure = 2.0f;
    kit.params.sharpness = 1.0f;
    kit.params.reset = true;
    kit.params.label = "test.upscale";
    kit.upscale();
    kit.kit.finish();
}

TEST_CASE("an upscale takes a content rectangle equal to the whole input", "[contract]")
{
    UpscaleKit kit;
    kit.params.inputContent = kit.desc.input;
    kit.upscale();
    kit.kit.finish();
}

TEST_CASE("an upscale takes a content rectangle of the upscaler's smallest content", "[contract]")
{
    UpscaleKit kit;
    kit.params.inputContent = kit.kit.device.minInputContent(kit.upscaler);
    kit.upscale();
    kit.kit.finish();
}

TEST_CASE("two upscalers each upscale once in the same frame", "[contract]")
{
    UpscaleKit kit;
    const Upscaler other = test::requireCreated(kit.kit.device.createUpscaler(kit.desc), "second upscaler");
    kit.upscale();
    orderUpscales(kit.kit.list);
    kit.kit.list.upscale(other, kit.params);
    kit.kit.finish();
}

TEST_CASE("an upscaler upscales again in a later frame", "[contract]")
{
    UpscaleKit kit;
    kit.upscale();
    kit.nextFrame();
    orderUpscales(kit.kit.list);
    kit.upscale();
    kit.kit.finish();
}

TEST_CASE("a destroyed upscaler is gone after its frame slot retires", "[contract]")
{
    UpscaleKit kit;
    kit.kit.device.destroy(kit.upscaler);
    kit.kit.finish();
}

TEST_CASE("the last XeSS upscaler's release frees XeSS for another thread", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const auto upscalers = device.capabilities().upscalers;
    if (std::ranges::find(upscalers, UpscalerKind::XeSS, &UpscalerSupport::kind) == upscalers.end())
    {
        destroyDevice(device);
        SKIP("the device lists no XeSS upscaler");
    }
    UpscalerDesc desc = UpscaleKit::defaultDesc();
    desc.kind = UpscalerKind::XeSS;
    const Result<Upscaler> first = device.createUpscaler(desc);
    REQUIRE(first.has_value());
    // Device::destroy is free-threaded; the release itself runs in this thread's destroyDevice.
    std::thread([&] { device.destroy(*first); }).join();
    destroyDevice(device);
    bool created = false;
    // A thread cannot REQUIRE, so it counts a refused device and the main thread checks the count after the join.
    std::atomic<int> refusedDevices{ 0 };
    std::thread([&] {
        const Result<Device> otherCreated = createDevice({ .pipelineCacheData = false });
        if (!otherCreated)
        {
            ++refusedDevices;
            return;
        }
        Device other = *otherCreated;
        const Result<Upscaler> second = other.createUpscaler(desc);
        created = second.has_value();
        destroyDevice(other);
    }).join();
    REQUIRE(refusedDevices.load() == 0);
    CHECK(created);
}
