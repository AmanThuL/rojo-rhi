//----------------------------------------------------------------------------------------------------------------------
/// @file FormatTests.cpp
/// @brief Tests the format enumeration and the capability rules chapter 15 states for every backend.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/FormatFloor.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <string_view>
#include <type_traits>

using namespace rojoRHI;

namespace {
    using test::Cell;
    using test::FloorRow;
    using test::kFloor;

    constexpr std::array kUnsignedFormats{ Format::R8Uint,   Format::R16Uint,   Format::R32Uint,    Format::RG16Uint,
                                           Format::RG32Uint, Format::RGBA8Uint, Format::RGBA16Uint, Format::RGBA32Uint };

    constexpr std::array kVersion12Formats{ Format::RG8Unorm,      Format::R16Unorm,     Format::RG16Unorm,   Format::RGBA16Unorm, Format::RG32Float,
                                            Format::RGBA32Float,   Format::RG11B10Float, Format::RGB9E5Float, Format::D16Unorm,    Format::BC3Unorm,
                                            Format::BC3Unorm_sRGB, Format::BC4Unorm,     Format::BC5Unorm,    Format::BC6HUfloat,  Format::BC6HFloat,
                                            Format::BC7Unorm,      Format::BC7Unorm_sRGB };

    constexpr std::array kVersion151Formats{ Format::ASTC4x4Unorm,  Format::ASTC4x4Unorm_sRGB,  Format::ASTC5x5Unorm,   Format::ASTC5x5Unorm_sRGB,
                                             Format::ASTC6x6Unorm,  Format::ASTC6x6Unorm_sRGB,  Format::ASTC8x8Unorm,   Format::ASTC8x8Unorm_sRGB,
                                             Format::ETC2RGB8Unorm, Format::ETC2RGB8Unorm_sRGB, Format::ETC2RGBA8Unorm, Format::ETC2RGBA8Unorm_sRGB,
                                             Format::EACR11Unorm,   Format::EACRG11Unorm };

    bool isUnsigned(Format format)
    {
        return std::ranges::find(kUnsignedFormats, format) != kUnsignedFormats.end();
    }

    bool isVersion12(Format format)
    {
        return std::ranges::find(kVersion12Formats, format) != kVersion12Formats.end();
    }

    bool isVersion151(Format format)
    {
        return std::ranges::find(kVersion151Formats, format) != kVersion151Formats.end();
    }

    void checkCell(Cell cell, bool reported)
    {
        if (cell == Cell::Yes)
        {
            CHECK(reported);
        }
        else if (cell == Cell::No)
        {
            CHECK_FALSE(reported);
        }
    }

    void checkNoCapabilityFlags(const FormatCapabilities& caps)
    {
        CHECK_FALSE(caps.sampled);
        CHECK_FALSE(caps.filterLinear);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.depthAttachment);
        CHECK_FALSE(caps.resolve);
        CHECK_FALSE(caps.sparse);
    }
} // namespace

TEST_CASE("Format enumerators keep the values chapter 15 lists", "[contract]")
{
    static_assert(std::is_same_v<std::underlying_type_t<Format>, uint32_t>);
    CHECK(static_cast<uint32_t>(Format::Undefined) == 0);
    CHECK(static_cast<uint32_t>(Format::BGRA8Unorm) == 1);
    CHECK(static_cast<uint32_t>(Format::RGBA8Unorm) == 2);
    CHECK(static_cast<uint32_t>(Format::RGBA8Unorm_sRGB) == 3);
    CHECK(static_cast<uint32_t>(Format::RGBA16Float) == 4);
    CHECK(static_cast<uint32_t>(Format::RG16Float) == 5);
    CHECK(static_cast<uint32_t>(Format::R8Unorm) == 6);
    CHECK(static_cast<uint32_t>(Format::BC1Unorm) == 7);
    CHECK(static_cast<uint32_t>(Format::BC1Unorm_sRGB) == 8);
    CHECK(static_cast<uint32_t>(Format::D32Float) == 9);
    CHECK(static_cast<uint32_t>(Format::R16Float) == 10);
    CHECK(static_cast<uint32_t>(Format::R32Float) == 11);
    CHECK(static_cast<uint32_t>(Format::D32FloatS8) == 12);
    CHECK(static_cast<uint32_t>(Format::RGB10A2Unorm) == 13);
    CHECK(static_cast<uint32_t>(Format::R8Uint) == 14);
    CHECK(static_cast<uint32_t>(Format::R16Uint) == 15);
    CHECK(static_cast<uint32_t>(Format::R32Uint) == 16);
    CHECK(static_cast<uint32_t>(Format::RG16Uint) == 17);
    CHECK(static_cast<uint32_t>(Format::RG32Uint) == 18);
    CHECK(static_cast<uint32_t>(Format::RGBA8Uint) == 19);
    CHECK(static_cast<uint32_t>(Format::RGBA16Uint) == 20);
    CHECK(static_cast<uint32_t>(Format::RGBA32Uint) == 21);
    CHECK(static_cast<uint32_t>(Format::RG8Unorm) == 22);
    CHECK(static_cast<uint32_t>(Format::R16Unorm) == 23);
    CHECK(static_cast<uint32_t>(Format::RG16Unorm) == 24);
    CHECK(static_cast<uint32_t>(Format::RGBA16Unorm) == 25);
    CHECK(static_cast<uint32_t>(Format::RG32Float) == 26);
    CHECK(static_cast<uint32_t>(Format::RGBA32Float) == 27);
    CHECK(static_cast<uint32_t>(Format::RG11B10Float) == 28);
    CHECK(static_cast<uint32_t>(Format::RGB9E5Float) == 29);
    CHECK(static_cast<uint32_t>(Format::D16Unorm) == 30);
    CHECK(static_cast<uint32_t>(Format::BC3Unorm) == 31);
    CHECK(static_cast<uint32_t>(Format::BC3Unorm_sRGB) == 32);
    CHECK(static_cast<uint32_t>(Format::BC4Unorm) == 33);
    CHECK(static_cast<uint32_t>(Format::BC5Unorm) == 34);
    CHECK(static_cast<uint32_t>(Format::BC6HUfloat) == 35);
    CHECK(static_cast<uint32_t>(Format::BC6HFloat) == 36);
    CHECK(static_cast<uint32_t>(Format::BC7Unorm) == 37);
    CHECK(static_cast<uint32_t>(Format::BC7Unorm_sRGB) == 38);
    CHECK(static_cast<uint32_t>(Format::ASTC4x4Unorm) == 39);
    CHECK(static_cast<uint32_t>(Format::ASTC4x4Unorm_sRGB) == 40);
    CHECK(static_cast<uint32_t>(Format::ASTC5x5Unorm) == 41);
    CHECK(static_cast<uint32_t>(Format::ASTC5x5Unorm_sRGB) == 42);
    CHECK(static_cast<uint32_t>(Format::ASTC6x6Unorm) == 43);
    CHECK(static_cast<uint32_t>(Format::ASTC6x6Unorm_sRGB) == 44);
    CHECK(static_cast<uint32_t>(Format::ASTC8x8Unorm) == 45);
    CHECK(static_cast<uint32_t>(Format::ASTC8x8Unorm_sRGB) == 46);
    CHECK(static_cast<uint32_t>(Format::ETC2RGB8Unorm) == 47);
    CHECK(static_cast<uint32_t>(Format::ETC2RGB8Unorm_sRGB) == 48);
    CHECK(static_cast<uint32_t>(Format::ETC2RGBA8Unorm) == 49);
    CHECK(static_cast<uint32_t>(Format::ETC2RGBA8Unorm_sRGB) == 50);
    CHECK(static_cast<uint32_t>(Format::EACR11Unorm) == 51);
    CHECK(static_cast<uint32_t>(Format::EACRG11Unorm) == 52);
}

TEST_CASE("a default FormatCapabilities supports nothing and one sample", "[contract]")
{
    const FormatCapabilities caps;
    checkNoCapabilityFlags(caps);
    CHECK(caps.sampleCounts == 1);
}

namespace {
    void checkRow(Device device, const FloorRow& row)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        const FormatCapabilities caps = device.formatCapabilities(row.format);
        checkCell(row.sampled, caps.sampled);
        checkCell(row.filterLinear, caps.filterLinear);
        checkCell(row.storageRead, caps.storageRead);
        checkCell(row.storageWrite, caps.storageWrite);
        checkCell(row.color, caps.colorAttachment);
        checkCell(row.blend, caps.blend);
        checkCell(row.depth, caps.depthAttachment);
    }

    // Checks the floor rows of the unsigned-integer formats when `unsigned_` is set, the API version 1.0 ones when it is not.
    void checkFloor(bool unsigned_)
    {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        for (const FloorRow& row : kFloor)
        {
            if (isVersion12(row.format) || isVersion151(row.format) || isUnsigned(row.format) != unsigned_)
            {
                continue;
            }
            checkRow(device, row);
        }
        destroyDevice(device);
    }
} // namespace

TEST_CASE("every format but the unsigned-integer ones reports at least its guaranteed capabilities and none the reference forbids", "[contract]")
{
    checkFloor(false);
}

TEST_CASE("every unsigned-integer format reports at least its guaranteed capabilities and none the reference forbids", "[contract]")
{
    checkFloor(true);
}

TEST_CASE("every 1.2 format reports at least its guaranteed capabilities and none the reference forbids", "[contract]")
{
    const Format format = GENERATE(from_range(kVersion12Formats));
    const auto row = std::ranges::find(kFloor, format, &FloorRow::format);
    REQUIRE(row != kFloor.end());
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    if (const std::string_view pending = test::formatPending(format); !pending.empty())
    {
        CAPTURE(static_cast<uint32_t>(format));
        INFO(pending);
        const FormatCapabilities caps = device.formatCapabilities(format);
        checkNoCapabilityFlags(caps);
        CHECK(caps.sampleCounts == FormatCapabilities{}.sampleCounts);
    }
    else
    {
        checkRow(device, *row);
    }
    destroyDevice(device);
}

TEST_CASE("every 1.5.1 block format reports only sampling and filtering, never sparse or multisampled", "[contract]")
{
    const Format format = GENERATE(from_range(kVersion151Formats));
    const auto row = std::ranges::find(kFloor, format, &FloorRow::format);
    REQUIRE(row != kFloor.end());
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    CAPTURE(static_cast<uint32_t>(format));
    checkRow(device, *row);
    const FormatCapabilities caps = device.formatCapabilities(format);
    CHECK_FALSE(caps.storageRead);
    CHECK_FALSE(caps.storageWrite);
    CHECK_FALSE(caps.colorAttachment);
    CHECK_FALSE(caps.blend);
    CHECK_FALSE(caps.depthAttachment);
    CHECK_FALSE(caps.resolve);
    CHECK_FALSE(caps.sparse);
    CHECK(caps.sampleCounts == 1u);
    destroyDevice(device);
}

TEST_CASE("an unsigned-integer format is never filtered, blended or resolved on any device", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const Format format : kUnsignedFormats)
    {
        CAPTURE(static_cast<uint32_t>(format));
        const FormatCapabilities caps = device.formatCapabilities(format);
        CHECK_FALSE(caps.filterLinear);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.resolve);
        CHECK_FALSE(caps.depthAttachment);
    }
    destroyDevice(device);
}

TEST_CASE("the unsigned clears default to zero and leave a 1.0 initializer's members as they were", "[contract]")
{
    const ClearColorUint zero;
    CHECK(zero.r == 0);
    CHECK(zero.g == 0);
    CHECK(zero.b == 0);
    CHECK(zero.a == 0);
    // Written against API version 1.0, whose members end before the unsigned ones.
    const ClearValue value{ .color = { 1.0f, 0.5f, 0.25f, 1.0f }, .depth = 0.5f, .stencil = 7 };
    CHECK(value.color.g == 0.5f);
    CHECK(value.depth == 0.5f);
    CHECK(value.stencil == 7);
    CHECK(value.colorUint.r == 0);
    CHECK(value.colorUint.a == 0);
    const ColorAttachment attachment{ .mip = 1, .layer = 2, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = { 0.0f, 1.0f, 0.0f, 1.0f } };
    CHECK(attachment.mip == 1);
    CHECK(attachment.layer == 2);
    CHECK(attachment.load == LoadOp::Clear);
    CHECK(attachment.clear.g == 1.0f);
    CHECK(attachment.clearUint.r == 0);
    CHECK(attachment.clearUint.a == 0);
    const ColorAttachment unsignedClear{ .load = LoadOp::Clear, .clearUint = { 0xFFFF'FFFFu, 1, 2, 3 } };
    CHECK(unsignedClear.clearUint.r == 0xFFFF'FFFFu);
    CHECK(unsignedClear.clear.r == 0.0f);
}

TEST_CASE("a capability that depends on an attachment role is reported only with that role", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const FloorRow& row : kFloor)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        const FormatCapabilities caps = device.formatCapabilities(row.format);
        if (caps.blend || caps.resolve)
        {
            CHECK(caps.colorAttachment);
        }
        CHECK_FALSE((caps.colorAttachment && caps.depthAttachment));
        CHECK((caps.sampleCounts & 1u) == 1u);
        if (!caps.colorAttachment && !caps.depthAttachment)
        {
            CHECK(caps.sampleCounts == 1);
        }
    }
    destroyDevice(device);
}

TEST_CASE("formatCapabilities returns the same value on every call", "[contract]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const FloorRow& row : kFloor)
    {
        const FormatCapabilities first = device.formatCapabilities(row.format);
        device.beginFrame();
        device.endFrame();
        const FormatCapabilities second = device.formatCapabilities(row.format);
        CHECK(first.sampled == second.sampled);
        CHECK(first.sampleCounts == second.sampleCounts);
        CHECK(first.storageWrite == second.storageWrite);
    }
    destroyDevice(device);
}
