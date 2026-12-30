//----------------------------------------------------------------------------------------------------------------------
/// @file FormatFloor.h
/// @brief Declares the chapter 15 guaranteed-capabilities table for contract and backend floor tests.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <array>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace rojoRHI::test {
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

// The BC rows are required where the floor requires BC and reported where it does not: on the Android floor, and on Metal 4
// outside macOS, whose iOS floor takes what the device reports.
#if defined(ROJORHI_VULKAN_SETS) || (defined(ROJORHI_TEST_BACKEND_METAL4) && defined(TARGET_OS_OSX) && !TARGET_OS_OSX)
    inline constexpr bool kBCReported = true;
#else
    inline constexpr bool kBCReported = false;
#endif

#if defined(ROJORHI_VULKAN_SETS)
    // A `sets` build of the Vulkan backend runs on the Android floor, which guarantees a cell only where
    // Vulkan 1.3 requires it: a cell lost there is Reported. D32Float stays a depth attachment, and D32FloatS8 sampled
    // and a depth attachment, as design exceptions.
    inline constexpr std::array<FloorRow, 52> kFloor = [] {
        constexpr Cell Y = Cell::Yes;
        constexpr Cell N = Cell::No;
        constexpr Cell R = Cell::Reported;
        constexpr Cell B = kBCReported ? Cell::Reported : Cell::Yes;
        return std::array<FloorRow, 52>{ {
            { Format::BGRA8Unorm, Y, Y, R, R, Y, N, Y },      { Format::RGBA8Unorm, Y, Y, Y, Y, Y, N, Y },
            { Format::RGBA8Unorm_sRGB, Y, Y, N, N, Y, N, Y }, { Format::RGBA16Float, Y, Y, Y, Y, Y, N, Y },
            { Format::RG16Float, Y, Y, R, Y, Y, N, Y },       { Format::R8Unorm, Y, Y, Y, Y, Y, N, Y },
            { Format::BC1Unorm, B, B, N, N, N, N, N },        { Format::BC1Unorm_sRGB, B, B, N, N, N, N, N },
            { Format::D32Float, Y, R, N, N, N, Y, N },        { Format::R16Float, Y, Y, Y, Y, Y, N, Y },
            { Format::R32Float, Y, R, Y, Y, R, N, R },        { Format::D32FloatS8, Y, R, N, N, N, Y, N },
            { Format::RGB10A2Unorm, Y, Y, R, R, Y, N, Y },    { Format::R8Uint, Y, N, Y, Y, Y, N, N },
            { Format::R16Uint, Y, N, Y, Y, Y, N, N },         { Format::R32Uint, Y, N, Y, Y, Y, N, N },
            { Format::RG16Uint, Y, N, R, Y, Y, N, N },        { Format::RG32Uint, Y, N, R, Y, Y, N, N },
            { Format::RGBA8Uint, Y, N, Y, Y, Y, N, N },       { Format::RGBA16Uint, Y, N, Y, Y, Y, N, N },
            { Format::RGBA32Uint, Y, N, Y, Y, Y, N, N },      { Format::RG8Unorm, Y, Y, R, Y, Y, N, Y },
            { Format::R16Unorm, R, R, R, R, R, N, R },        { Format::RG16Unorm, R, R, R, R, R, N, R },
            { Format::RGBA16Unorm, R, R, R, R, R, N, R },     { Format::RG32Float, Y, R, R, Y, Y, N, R },
            { Format::RGBA32Float, Y, R, Y, Y, Y, N, R },     { Format::RG11B10Float, Y, Y, R, Y, R, N, R },
            { Format::RGB9E5Float, Y, Y, N, R, R, N, R },     { Format::D16Unorm, Y, R, N, N, N, Y, N },
            { Format::BC3Unorm, B, B, N, N, N, N, N },        { Format::BC3Unorm_sRGB, B, B, N, N, N, N, N },
            { Format::BC4Unorm, B, B, N, N, N, N, N },        { Format::BC5Unorm, B, B, N, N, N, N, N },
            { Format::BC6HUfloat, B, B, N, N, N, N, N },      { Format::BC6HFloat, B, B, N, N, N, N, N },
            { Format::BC7Unorm, B, B, N, N, N, N, N },        { Format::BC7Unorm_sRGB, B, B, N, N, N, N, N },
            { Format::ASTC4x4Unorm, R, R, N, N, N, N, N },    { Format::ASTC4x4Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ASTC5x5Unorm, R, R, N, N, N, N, N },    { Format::ASTC5x5Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ASTC6x6Unorm, R, R, N, N, N, N, N },    { Format::ASTC6x6Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ASTC8x8Unorm, R, R, N, N, N, N, N },    { Format::ASTC8x8Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ETC2RGB8Unorm, R, R, N, N, N, N, N },   { Format::ETC2RGB8Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ETC2RGBA8Unorm, R, R, N, N, N, N, N },  { Format::ETC2RGBA8Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::EACR11Unorm, R, R, N, N, N, N, N },     { Format::EACRG11Unorm, R, R, N, N, N, N, N },
        } };
    }();
#else
    // Transcribed from the "Guaranteed capabilities" table of chapter 15. A row whose blend is the color cell repeats it.
    inline constexpr std::array<FloorRow, 52> kFloor = [] {
        constexpr Cell Y = Cell::Yes;
        constexpr Cell N = Cell::No;
        constexpr Cell R = Cell::Reported;
        constexpr Cell B = kBCReported ? Cell::Reported : Cell::Yes;
        return std::array<FloorRow, 52>{ {
            { Format::BGRA8Unorm, Y, Y, R, R, Y, N, Y },      { Format::RGBA8Unorm, Y, Y, Y, Y, Y, N, Y },
            { Format::RGBA8Unorm_sRGB, Y, Y, N, N, Y, N, Y }, { Format::RGBA16Float, Y, Y, Y, Y, Y, N, Y },
            { Format::RG16Float, Y, Y, R, Y, Y, N, Y },       { Format::R8Unorm, Y, Y, Y, Y, Y, N, Y },
            { Format::BC1Unorm, B, B, N, N, N, N, N },        { Format::BC1Unorm_sRGB, B, B, N, N, N, N, N },
            { Format::D32Float, Y, R, N, N, N, Y, N },        { Format::R16Float, Y, Y, Y, Y, Y, N, Y },
            { Format::R32Float, Y, R, Y, Y, R, N, R },        { Format::D32FloatS8, Y, R, N, N, N, Y, N },
            { Format::RGB10A2Unorm, Y, Y, R, R, Y, N, Y },    { Format::R8Uint, Y, N, Y, Y, Y, N, N },
            { Format::R16Uint, Y, N, Y, Y, Y, N, N },         { Format::R32Uint, Y, N, Y, Y, Y, N, N },
            { Format::RG16Uint, Y, N, R, Y, Y, N, N },        { Format::RG32Uint, Y, N, R, Y, Y, N, N },
            { Format::RGBA8Uint, Y, N, Y, Y, Y, N, N },       { Format::RGBA16Uint, Y, N, Y, Y, Y, N, N },
            { Format::RGBA32Uint, Y, N, Y, Y, Y, N, N },      { Format::RG8Unorm, Y, Y, R, Y, Y, N, Y },
            { Format::R16Unorm, Y, Y, R, Y, Y, N, Y },        { Format::RG16Unorm, Y, Y, R, Y, Y, N, Y },
            { Format::RGBA16Unorm, Y, Y, R, Y, Y, N, Y },     { Format::RG32Float, Y, R, R, Y, Y, N, Y },
            { Format::RGBA32Float, Y, R, Y, Y, Y, N, Y },     { Format::RG11B10Float, Y, Y, R, Y, Y, N, Y },
            { Format::RGB9E5Float, Y, Y, N, R, R, N, R },     { Format::D16Unorm, Y, Y, N, N, N, Y, N },
            { Format::BC3Unorm, B, B, N, N, N, N, N },        { Format::BC3Unorm_sRGB, B, B, N, N, N, N, N },
            { Format::BC4Unorm, B, B, N, N, N, N, N },        { Format::BC5Unorm, B, B, N, N, N, N, N },
            { Format::BC6HUfloat, B, B, N, N, N, N, N },      { Format::BC6HFloat, B, B, N, N, N, N, N },
            { Format::BC7Unorm, B, B, N, N, N, N, N },        { Format::BC7Unorm_sRGB, B, B, N, N, N, N, N },
            { Format::ASTC4x4Unorm, R, R, N, N, N, N, N },    { Format::ASTC4x4Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ASTC5x5Unorm, R, R, N, N, N, N, N },    { Format::ASTC5x5Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ASTC6x6Unorm, R, R, N, N, N, N, N },    { Format::ASTC6x6Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ASTC8x8Unorm, R, R, N, N, N, N, N },    { Format::ASTC8x8Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ETC2RGB8Unorm, R, R, N, N, N, N, N },   { Format::ETC2RGB8Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::ETC2RGBA8Unorm, R, R, N, N, N, N, N },  { Format::ETC2RGBA8Unorm_sRGB, R, R, N, N, N, N, N },
            { Format::EACR11Unorm, R, R, N, N, N, N, N },     { Format::EACRG11Unorm, R, R, N, N, N, N, N },
        } };
    }();
#endif
} // namespace rojoRHI::test
