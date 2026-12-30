//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4PlatformTests.cpp
/// @brief Tests the Metal 4 floor rule, the BC format table and the iOS simulator's refusal without opening a device.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "Metal4Device.h"
#include "Metal4Resources.h"

#include <catch2/catch_test_macros.hpp>

#include <TargetConditionals.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

using namespace rojoRHI;

TEST_CASE("the floor requires BC on macOS only, and a report without it still passes the other checks elsewhere", "[metal4]")
{
    CHECK(metal4::FloorReport{}.requiresBC == (TARGET_OS_OSX != 0));
    // A report that meets every other item of the floor.
    metal4::FloorReport report;
    report.metal4Family = true;
    report.apple7Family = true;
    report.readWriteTextureTier2 = true;
    report.samplers = 996;
    report.maxBufferLength = uint64_t{ 1 } << 32;
    report.maxThreadsPerThreadgroup = MTL::Size(1'024, 1'024, 64);
    report.maxThreadgroupMemoryLength = 32'768;
    report.bcTextureCompression = false;

    report.requiresBC = true;
    CHECK_FALSE(metal4::checkFloor(report).has_value());

    report.requiresBC = false;
    CHECK(metal4::checkFloor(report).has_value());
    report.bcTextureCompression = true;
    CHECK(metal4::checkFloor(report).has_value());

    report.bcTextureCompression = false;
    report.metal4Family = false;
    const Result<void> checked = metal4::checkFloor(report);
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().category == ErrorCategory::Unsupported);
    CHECK(checked.error().message.find("GPUFamilyMetal4") != std::string::npos);
}

namespace {
    bool sameCapabilities(const FormatCapabilities& a, const FormatCapabilities& b)
    {
        return a.sampled == b.sampled && a.filterLinear == b.filterLinear && a.storageRead == b.storageRead && a.storageWrite == b.storageWrite &&
               a.colorAttachment == b.colorAttachment && a.blend == b.blend && a.depthAttachment == b.depthAttachment && a.resolve == b.resolve &&
               a.sparse == b.sparse && a.sampleCounts == b.sampleCounts;
    }
} // namespace

TEST_CASE("the format table reports no BC format when the device has no BC support and changes nothing else", "[metal4]")
{
    constexpr std::array bcFormats{ Format::BC1Unorm, Format::BC1Unorm_sRGB, Format::BC3Unorm,  Format::BC3Unorm_sRGB, Format::BC4Unorm,
                                    Format::BC5Unorm, Format::BC6HUfloat,    Format::BC6HFloat, Format::BC7Unorm,      Format::BC7Unorm_sRGB };
    const core::FormatTable ceilings = core::formatCeilings();
    const core::FormatTable without = metal4::withBCSupport(ceilings, false);
    const core::FormatTable with = metal4::withBCSupport(ceilings, true);
    for (uint32_t value = 0; value < core::kFormatCount; ++value)
    {
        CAPTURE(value);
        CHECK(sameCapabilities(with[value], ceilings[value]));
        const bool isBC = std::find(bcFormats.begin(), bcFormats.end(), static_cast<Format>(value)) != bcFormats.end();
        if (!isBC)
        {
            CHECK(sameCapabilities(without[value], ceilings[value]));
        }
    }
    for (const Format format : bcFormats)
    {
        CAPTURE(static_cast<uint32_t>(format));
        const size_t value = static_cast<size_t>(format);
        // The ceiling gives a BC format something to lose.
        CHECK(ceilings[value].sampled);
        CHECK(ceilings[value].filterLinear);
        const FormatCapabilities& none = without[value];
        CHECK_FALSE(none.sampled);
        CHECK_FALSE(none.filterLinear);
        CHECK_FALSE(none.storageRead);
        CHECK_FALSE(none.storageWrite);
        CHECK_FALSE(none.colorAttachment);
        CHECK_FALSE(none.blend);
        CHECK_FALSE(none.depthAttachment);
        CHECK_FALSE(none.resolve);
        CHECK_FALSE(none.sparse);
        CHECK(sameCapabilities(none, FormatCapabilities{}));
    }
}

#if TARGET_OS_SIMULATOR
TEST_CASE("Metal 4 device creation in the iOS simulator refuses with GPUFamilyMetal4", "[metal4]")
{
    // The public interface exposes no adapter list or pre-device capability query; createDevice is the only entry.
    const Result<Device> created = createDevice();
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().category == ErrorCategory::Unsupported);
    INFO(created.error().message);
    CHECK(created.error().message.find("GPUFamilyMetal4") != std::string::npos);
}
#endif
