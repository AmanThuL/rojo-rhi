//----------------------------------------------------------------------------------------------------------------------
/// @file FormatTests.cpp
/// @brief Tests the format enumeration and the capability rules chapter 15 states for every backend.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string_view>
#include <type_traits>

using namespace rojoRHI;

namespace {
    // A cell of chapter 15's guaranteed-capabilities table: required, forbidden, or left to the device to report.
    enum class Cell
    {
        Yes,
        No,
        Reported
    };

    struct FloorRow
    {
        Format format;
        Cell sampled;
        Cell filterLinear;
        Cell storageRead;
        Cell storageWrite;
        Cell color; // The "color attachment and blend" column: both members, unless `blend` says otherwise.
        Cell depth;
        Cell blend; // "never blended" in the color column.
    };

    constexpr Cell Y = Cell::Yes;
    constexpr Cell N = Cell::No;
    constexpr Cell R = Cell::Reported;

    // Transcribed from the "Guaranteed capabilities" table of chapter 15. A row whose blend is the color cell repeats it.
    constexpr std::array<FloorRow, 21> kFloor = { {
        { Format::BGRA8Unorm, Y, Y, R, R, Y, N, Y },   { Format::RGBA8Unorm, Y, Y, Y, Y, Y, N, Y },    { Format::RGBA8Unorm_sRGB, Y, Y, N, N, Y, N, Y },
        { Format::RGBA16Float, Y, Y, Y, Y, Y, N, Y },  { Format::RG16Float, Y, Y, R, Y, Y, N, Y },     { Format::R8Unorm, Y, Y, Y, Y, Y, N, Y },
        { Format::BC1Unorm, Y, Y, N, N, N, N, N },     { Format::BC1Unorm_sRGB, Y, Y, N, N, N, N, N }, { Format::D32Float, Y, R, N, N, N, Y, N },
        { Format::R16Float, Y, Y, Y, Y, Y, N, Y },     { Format::R32Float, Y, R, Y, Y, R, N, R },      { Format::D32FloatS8, Y, R, N, N, N, Y, N },
        { Format::RGB10A2Unorm, Y, Y, R, R, Y, N, Y }, { Format::R8Uint, Y, N, Y, Y, Y, N, N },        { Format::R16Uint, Y, N, Y, Y, Y, N, N },
        { Format::R32Uint, Y, N, Y, Y, Y, N, N },      { Format::RG16Uint, Y, N, R, Y, Y, N, N },      { Format::RG32Uint, Y, N, R, Y, Y, N, N },
        { Format::RGBA8Uint, Y, N, Y, Y, Y, N, N },    { Format::RGBA16Uint, Y, N, Y, Y, Y, N, N },    { Format::RGBA32Uint, Y, N, Y, Y, Y, N, N },
    } };

    constexpr std::array kUnsignedFormats{ Format::R8Uint,   Format::R16Uint,   Format::R32Uint,    Format::RG16Uint,
                                           Format::RG32Uint, Format::RGBA8Uint, Format::RGBA16Uint, Format::RGBA32Uint };

    bool isUnsigned(Format format)
    {
        return std::ranges::find(kUnsignedFormats, format) != kUnsignedFormats.end();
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
}

TEST_CASE("a default FormatCapabilities supports nothing and one sample", "[contract]")
{
    const FormatCapabilities caps;
    CHECK_FALSE(caps.sampled);
    CHECK_FALSE(caps.filterLinear);
    CHECK_FALSE(caps.storageRead);
    CHECK_FALSE(caps.storageWrite);
    CHECK_FALSE(caps.colorAttachment);
    CHECK_FALSE(caps.blend);
    CHECK_FALSE(caps.depthAttachment);
    CHECK_FALSE(caps.resolve);
    CHECK_FALSE(caps.sparse);
    CHECK(caps.sampleCounts == 1);
}

namespace {
    // Checks the floor rows of the unsigned-integer formats when `unsigned_` is set, the others when it is not.
    void checkFloor(bool unsigned_)
    {
        Device device = *createDevice({ .pipelineCacheData = false });
        for (const FloorRow& row : kFloor)
        {
            if (isUnsigned(row.format) != unsigned_)
            {
                continue;
            }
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

TEST_CASE("an unsigned-integer format is never filtered, blended or resolved on any device", "[contract]")
{
    Device device = *createDevice({ .pipelineCacheData = false });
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
    Device device = *createDevice({ .pipelineCacheData = false });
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
    Device device = *createDevice({ .pipelineCacheData = false });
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
