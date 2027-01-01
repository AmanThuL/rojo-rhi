//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4DeviceTests.cpp
/// @brief Tests a Metal 4 device against the native device it wraps: capabilities, formats, frames and ID tables.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "Metal4Device.h"
#include "Metal4Resources.h"
#include "Support/Backend.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <Metal/Metal.hpp>
#include <TargetConditionals.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>

using namespace rojoRHI;

namespace {
    MTL::Device* nativeOf(Device device)
    {
        return DeviceImpl::of(device).device;
    }

    void runFrames(Device device, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            device.beginFrame();
            device.endFrame();
        }
    }
} // namespace

TEST_CASE("a Metal 4 device names its adapter and its Apple family", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = nativeOf(device);
    const Capabilities& caps = device.capabilities();
    CHECK_FALSE(caps.adapterName.empty());
    {
        // name() is a +0 getter whose string the pool collects.
        const metal4::AutoreleasePool pool;
        CHECK(caps.adapterName == metal4::toStdString(native->name()));
    }
    constexpr std::array<std::pair<MTL::GPUFamily, const char*>, 4> families = { {
        { MTL::GPUFamilyApple10, "Apple10" },
        { MTL::GPUFamilyApple9, "Apple9" },
        { MTL::GPUFamilyApple8, "Apple8" },
        { MTL::GPUFamilyApple7, "Apple7" },
    } };
    std::string expected;
    for (const auto& [family, name] : families)
    {
        if (native->supportsFamily(family))
        {
            expected = name;
            break;
        }
    }
    REQUIRE_FALSE(expected.empty());
    CHECK(caps.floorName == expected);
    destroyDevice(device);
}

TEST_CASE("the limits a Metal 4 device reports come from the device", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = nativeOf(device);
    const Capabilities& caps = device.capabilities();
    const Limits& limits = caps.limits;
    CHECK(limits.maxBufferSize == native->maxBufferLength());
    CHECK(limits.maxAddrOffset == limits.maxBufferSize - 1);
    CHECK(limits.maxGroupSharedMemory == native->maxThreadgroupMemoryLength());
    CHECK(limits.maxSamplers == native->maxArgumentBufferSamplerCount());
    CHECK(limits.maxViews == 1'000'000);
    CHECK(caps.maxViews == limits.maxViews);
    CHECK(caps.maxSamplers == limits.maxSamplers);
    const MTL::Size threads = native->maxThreadsPerThreadgroup();
    CHECK(limits.maxThreadsPerGroup == threads.width);
    CHECK(limits.maxGroupSize[0] == threads.width);
    CHECK(limits.maxGroupSize[1] == threads.height);
    CHECK(limits.maxGroupSize[2] == threads.depth);
    // A storage clear is a dispatch of the clear kernel and takes no descriptor, so nothing bounds them in a frame.
    CHECK(limits.maxStorageClearsPerFrame == UINT32_MAX);
    destroyDevice(device);
}

TEST_CASE("the floor check refuses a device below any floor item it reports", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const metal4::FloorReport met = metal4::floorReport(nativeOf(device));
    // The report the device gives carries its platform's rule, which the refusal below relies on.
    CHECK(met.requiresBC == (TARGET_OS_OSX != 0));
    CHECK(metal4::checkFloor(met).has_value());
    // Each item exactly at its floor is accepted.
    metal4::FloorReport atFloor = met;
    atFloor.samplers = 996;
    atFloor.maxBufferLength = uint64_t{ 1 } << 32;
    atFloor.maxThreadsPerThreadgroup = MTL::Size(1'024, 1'024, 64);
    atFloor.maxThreadgroupMemoryLength = 32'768;
    CHECK(metal4::checkFloor(atFloor).has_value());
    const auto lowered = [&](const char* name, auto change) {
        CAPTURE(name);
        metal4::FloorReport report = met;
        change(report);
        const Result<void> checked = metal4::checkFloor(report);
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().category == ErrorCategory::Unsupported);
        CHECK(checked.error().message.find(name) != std::string::npos);
    };
    lowered("GPUFamilyMetal4", [](metal4::FloorReport& r) { r.metal4Family = false; });
    lowered("GPUFamilyApple7", [](metal4::FloorReport& r) { r.apple7Family = false; });
    lowered("ReadWriteTextureTier2", [](metal4::FloorReport& r) { r.readWriteTextureTier2 = false; });
    lowered("samplers", [](metal4::FloorReport& r) { r.samplers = 995; });
    lowered("maxBufferLength", [](metal4::FloorReport& r) { r.maxBufferLength = (uint64_t{ 1 } << 32) - 1; });
    lowered("maxThreadsPerThreadgroup", [](metal4::FloorReport& r) { r.maxThreadsPerThreadgroup.width = 512; });
    lowered("maxThreadsPerThreadgroup", [](metal4::FloorReport& r) { r.maxThreadsPerThreadgroup.height = 512; });
    lowered("maxThreadsPerThreadgroup", [](metal4::FloorReport& r) { r.maxThreadsPerThreadgroup.depth = 32; });
    lowered("maxThreadgroupMemoryLength", [](metal4::FloorReport& r) { r.maxThreadgroupMemoryLength = 16'384; });
    lowered("supportsBCTextureCompression", [](metal4::FloorReport& r) {
        r.requiresBC = true;
        r.bcTextureCompression = false;
    });
    destroyDevice(device);
}

TEST_CASE("the format table follows the device's BC, float-filtering and sample-count support", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = nativeOf(device);
    const bool bc = native->supportsBCTextureCompression();
    CHECK(device.formatCapabilities(Format::BC1Unorm).sampled == bc);
    CHECK(device.formatCapabilities(Format::BC1Unorm_sRGB).sampled == bc);
    CHECK(device.formatCapabilities(Format::BC1Unorm).filterLinear == bc);
    CHECK(device.formatCapabilities(Format::R32Float).filterLinear == native->supports32BitFloatFiltering());
    for (uint32_t value = 1; value < core::kFormatCount; ++value)
    {
        const Format format = static_cast<Format>(value);
        if (!test::formatPending(format).empty())
        {
            continue;
        }
        CAPTURE(value);
        const FormatCapabilities ceiling = core::formatCeiling(format);
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK((caps.sampleCounts & 1u) == 1u);
        for (const uint32_t samples : { 2u, 4u, 8u })
        {
            CAPTURE(samples);
            const uint32_t bit = samples;
            const bool expected = (ceiling.sampleCounts & bit) != 0 && native->supportsTextureSampleCount(samples);
            CHECK(((caps.sampleCounts & bit) != 0) == expected);
        }
    }
    destroyDevice(device);
}

TEST_CASE("the device reports sampling and linear filtering for BC3 through BC7, ASTC, ETC2 and EAC formats", "[metal4]")
{
    constexpr std::array<std::pair<Format, const char*>, 8> kFormats = { {
        { Format::BC3Unorm, "BC3Unorm" },
        { Format::BC3Unorm_sRGB, "BC3Unorm_sRGB" },
        { Format::BC4Unorm, "BC4Unorm" },
        { Format::BC5Unorm, "BC5Unorm" },
        { Format::BC6HUfloat, "BC6HUfloat" },
        { Format::BC6HFloat, "BC6HFloat" },
        { Format::BC7Unorm, "BC7Unorm" },
        { Format::BC7Unorm_sRGB, "BC7Unorm_sRGB" },
    } };
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // macOS requires BC; elsewhere the device reports it.
    const bool bc = nativeOf(device)->supportsBCTextureCompression();
    for (const auto& [format, name] : kFormats)
    {
        INFO(name);
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled == bc);
        CHECK(caps.filterLinear == bc);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.depthAttachment);
        CHECK_FALSE(caps.resolve);
        CHECK(caps.sampleCounts == 1u);
    }
    constexpr std::array<std::pair<Format, const char*>, 14> kMobileFormats = { {
        { Format::ASTC4x4Unorm, "ASTC4x4Unorm" },
        { Format::ASTC4x4Unorm_sRGB, "ASTC4x4Unorm_sRGB" },
        { Format::ASTC5x5Unorm, "ASTC5x5Unorm" },
        { Format::ASTC5x5Unorm_sRGB, "ASTC5x5Unorm_sRGB" },
        { Format::ASTC6x6Unorm, "ASTC6x6Unorm" },
        { Format::ASTC6x6Unorm_sRGB, "ASTC6x6Unorm_sRGB" },
        { Format::ASTC8x8Unorm, "ASTC8x8Unorm" },
        { Format::ASTC8x8Unorm_sRGB, "ASTC8x8Unorm_sRGB" },
        { Format::ETC2RGB8Unorm, "ETC2RGB8Unorm" },
        { Format::ETC2RGB8Unorm_sRGB, "ETC2RGB8Unorm_sRGB" },
        { Format::ETC2RGBA8Unorm, "ETC2RGBA8Unorm" },
        { Format::ETC2RGBA8Unorm_sRGB, "ETC2RGBA8Unorm_sRGB" },
        { Format::EACR11Unorm, "EACR11Unorm" },
        { Format::EACRG11Unorm, "EACRG11Unorm" },
    } };
    for (const auto& [format, name] : kMobileFormats)
    {
        INFO(name);
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK(caps.sampled);
        CHECK(caps.filterLinear);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.depthAttachment);
        CHECK_FALSE(caps.resolve);
        CHECK_FALSE(caps.sparse);
        CHECK(caps.sampleCounts == 1u);
        CHECK(metal4::formatOf(metal4::pixelFormat(format)) == format);
    }
    destroyDevice(device);
}

TEST_CASE("the format table narrows storage, R32Float resolve and depth filtering as the Apple family tables state", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = nativeOf(device);
    for (const Format format : { Format::BGRA8Unorm, Format::RGB10A2Unorm, Format::RG16Float })
    {
        CAPTURE(static_cast<uint32_t>(format));
        CHECK_FALSE(device.formatCapabilities(format).storageRead);
        CHECK(device.formatCapabilities(format).storageWrite);
    }
    // Read-write texture tiers 1 and 2 leave out the two-channel unsigned formats; the other six load, and all eight store.
    for (const Format format :
         { Format::R8Uint, Format::R16Uint, Format::R32Uint, Format::RG16Uint, Format::RG32Uint, Format::RGBA8Uint, Format::RGBA16Uint, Format::RGBA32Uint })
    {
        CAPTURE(static_cast<uint32_t>(format));
        const bool twoChannel = format == Format::RG16Uint || format == Format::RG32Uint;
        CHECK(device.formatCapabilities(format).storageRead == !twoChannel);
        CHECK(device.formatCapabilities(format).storageWrite);
        CHECK(device.formatCapabilities(format).colorAttachment);
    }
    const FormatCapabilities r32 = device.formatCapabilities(Format::R32Float);
    CHECK(r32.resolve == native->supports32BitFloatFiltering());
    CHECK(r32.blend);
    const bool depthFilter = native->supportsFamily(MTL::GPUFamilyApple9);
    CHECK(device.formatCapabilities(Format::D32Float).filterLinear == depthFilter);
    CHECK(device.formatCapabilities(Format::D32FloatS8).filterLinear == depthFilter);
    destroyDevice(device);
}

TEST_CASE("the device reports no conservative raster, upload in device memory and mesh tasks on Apple9", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = nativeOf(device);
    const Capabilities& caps = device.capabilities();
    CHECK_FALSE(caps.conservativeRaster);
    CHECK(caps.uploadInDeviceMemory);
    CHECK(caps.meshTasks);
    CHECK(caps.meshTasksIndirect == native->supportsFamily(MTL::GPUFamilyApple9));
    CHECK(caps.wireframe);
    CHECK(caps.vertexStageWrites);
    CHECK(caps.indirectDrawCount);
    CHECK(caps.float16);
    CHECK(caps.colorAttachmentRead);
    CHECK(caps.memorylessAttachments);
    CHECK(caps.linearSrgbResolve);
    CHECK(caps.scopeTimings);
    destroyDevice(device);
}

TEST_CASE("placementSparse follows the device, and a format is sparse when the device tiles its 2D textures at 64 KiB", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = nativeOf(device);
    CHECK(device.capabilities().placementSparse == native->supportsPlacementSparse());
    for (uint32_t value = 1; value < core::kFormatCount; ++value)
    {
        const auto format = static_cast<Format>(value);
        if (!test::formatPending(format).empty())
        {
            continue;
        }
        CAPTURE(value);
        const FormatCapabilities caps = device.formatCapabilities(format);
        // A device without BC reports a BC format as nothing at all, and Metal is not asked for its tile.
        if (!native->supportsBCTextureCompression() && !caps.sampled && core::formatCeiling(format).sampled)
        {
            CHECK_FALSE(caps.sparse);
            continue;
        }
        const MTL::Size tile = native->sparseTileSize(MTL::TextureType2D, metal4::pixelFormat(format), 1, MTL::SparsePageSize64);
        CHECK(caps.sparse == (core::formatCeiling(format).sparse && native->supportsPlacementSparse() && tile.width != 0));
    }
    destroyDevice(device);
}

TEST_CASE("frames past the first framesInFlight wait on the frame event", "[metal4]")
{
    const uint32_t framesInFlight = GENERATE(2u, 3u);
    CAPTURE(framesInFlight);
    Device device = test::requireCreated(createDevice({ .framesInFlight = framesInFlight, .pipelineCacheData = false }), "device");
    const Counters start = device.counters();
    runFrames(device, framesInFlight);
    const Counters early = device.counters();
    CHECK(early.nativeHostCalls == start.nativeHostCalls);
    CHECK(early.nativeSubmitCalls == start.nativeSubmitCalls + framesInFlight);
    MTL::SharedEvent* frameEvent = DeviceImpl::of(device).frameEvent;
    for (uint64_t frame = framesInFlight + 1; frame <= 2 * framesInFlight; ++frame)
    {
        CAPTURE(frame);
        device.beginFrame();
        // The frame whose slot this one reuses has completed.
        CHECK(frameEvent->signaledValue() >= frame - framesInFlight);
        device.endFrame();
    }
    const Counters late = device.counters();
    CHECK(late.nativeHostCalls == start.nativeHostCalls + framesInFlight);
    CHECK(late.nativeSubmitCalls == start.nativeSubmitCalls + 2 * framesInFlight);
    REQUIRE(frameEvent->waitUntilSignaledValue(2 * framesInFlight, 10'000));
    CHECK(frameEvent->signaledValue() == 2 * framesInFlight);
    destroyDevice(device);
}

TEST_CASE("two devices pace their frames independently", "[metal4]")
{
    Device first = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    Device second = test::requireCreated(createDevice({ .framesInFlight = 3, .pipelineCacheData = false }), "device");
    CHECK(DeviceImpl::of(first).frameEvent != DeviceImpl::of(second).frameEvent);
    const Counters firstStart = first.counters();
    const Counters secondStart = second.counters();
    second.beginFrame();
    runFrames(first, 6);
    second.endFrame();
    CHECK(first.counters().nativeHostCalls == firstStart.nativeHostCalls + 4);
    CHECK(second.counters().nativeHostCalls == secondStart.nativeHostCalls);
    CHECK(second.counters().nativeSubmitCalls == secondStart.nativeSubmitCalls + 1);
    MTL::SharedEvent* firstEvent = DeviceImpl::of(first).frameEvent;
    MTL::SharedEvent* secondEvent = DeviceImpl::of(second).frameEvent;
    REQUIRE(firstEvent->waitUntilSignaledValue(6, 10'000));
    REQUIRE(secondEvent->waitUntilSignaledValue(1, 10'000));
    CHECK(firstEvent->signaledValue() == 6);
    CHECK(secondEvent->signaledValue() == 1);
    destroyDevice(second);
    runFrames(first, 2);
    CHECK(first.counters().nativeHostCalls == firstStart.nativeHostCalls + 6);
    destroyDevice(first);
}

TEST_CASE("the view and sampler tables are resident Shared buffers of maxViews and maxSamplers entries", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Capabilities& caps = device.capabilities();
    REQUIRE(impl.viewTable != nullptr);
    REQUIRE(impl.samplerTable != nullptr);
    CHECK(impl.viewTable->length() == uint64_t{ caps.maxViews } * sizeof(MTL::ResourceID));
    CHECK(impl.samplerTable->length() == uint64_t{ caps.maxSamplers } * sizeof(MTL::ResourceID));
    CHECK(impl.viewTable->storageMode() == MTL::StorageModeShared);
    CHECK(impl.samplerTable->storageMode() == MTL::StorageModeShared);
    CHECK(impl.residency.contains(impl.viewTable));
    CHECK(impl.residency.contains(impl.samplerTable));
    destroyDevice(device);
}
