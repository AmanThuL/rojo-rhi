//----------------------------------------------------------------------------------------------------------------------
/// @file FormatConformanceTests.cpp
/// @brief Exercises every format through each capability the device's format table reports for it, on a GPU.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

// The texel checks use a 4 by 4 texture (one block for a 4x4 block format, or two blocks wide by one block tall for ASTC). The left two columns hold one value
// and the right two hold another. Uncompressed 8-bit unorm channels use distinct even codes in (0, 255), RGB10A2Unorm
// uses distinct odd 10-bit color codes with 2-bit alpha codes 1/3 and 1, and uncompressed float channels use small
// binary fractions. The 16-bit unorm codes have distinct bytes and change on an 8-bit round trip. Uploads are
// checked byte for byte, and float conversions to 16-bit unorm may produce either code bracketing the float input;
// a blended sRGB target's color bytes are checked within one code of the expected code (the case's instrument, not a
// promise of chapter 15).
// Values a shader reads are compared exactly for floating-point channels. A missing channel returned by a
// four-component sampled, storage or multisample read of any color format is compared exactly against 0 for
// green and blue and 1 for alpha (integer 1 for unsigned formats). A normalized channel must lie within half a
// step of the stored code (0.5/255 for 8 bits), which identifies it; an sRGB color channel is re-encoded first and
// compared the same way. A linearly filtered sRGB color channel, a mean of decoded codes, is compared in linear space,
// within kSrgbMeanBound (1/255; the case's instrument, not a promise of chapter 15, part 3). A resolve is judged on the
// codes its target holds: the nearest code to the mean of the samples' codes, either one at a tie, or, for an sRGB
// color channel, the code of a value within `kSrgbMeanBound` of their linear mean (the case's instrument, not a
// promise of chapter 07). An unsigned-integer format is read with Load, never through a sampler, and every value it
// stores, reads, renders or clears is compared exactly; its 32-bit channels hold values above 2^24 except in a render
// target's clear, which VU-rojo-cmd-0075 bounds and the cases reach.
namespace {
    using Float4 = std::array<float, 4>;

    // What a shader reads or writes and a root carries: four floats' bits, or four unsigned integers.
    using Texel = std::array<uint32_t, 4>;

    constexpr uint32_t kEdge = 4;

    constexpr uint32_t kTexels = kEdge * kEdge;

    // The most samples a texture may have.
    constexpr uint32_t kMaxSamples = 8;

    // Every format the interface names.
    constexpr std::array kFormats{
        Format::BGRA8Unorm,      Format::RGBA8Unorm,
        Format::RGBA8Unorm_sRGB, Format::RGBA16Float,
        Format::RG16Float,       Format::R8Unorm,
        Format::BC1Unorm,        Format::BC1Unorm_sRGB,
        Format::D32Float,        Format::R16Float,
        Format::R32Float,        Format::D32FloatS8,
        Format::RGB10A2Unorm,    Format::R8Uint,
        Format::R16Uint,         Format::R32Uint,
        Format::RG16Uint,        Format::RG32Uint,
        Format::RGBA8Uint,       Format::RGBA16Uint,
        Format::RGBA32Uint,      Format::RG8Unorm,
        Format::R16Unorm,        Format::RG16Unorm,
        Format::RGBA16Unorm,     Format::RG32Float,
        Format::RGBA32Float,     Format::RG11B10Float,
        Format::RGB9E5Float,     Format::D16Unorm,
        Format::BC3Unorm,        Format::BC3Unorm_sRGB,
        Format::BC4Unorm,        Format::BC5Unorm,
        Format::BC6HUfloat,      Format::BC6HFloat,
        Format::BC7Unorm,        Format::BC7Unorm_sRGB,
        Format::ASTC4x4Unorm,    Format::ASTC4x4Unorm_sRGB,
        Format::ASTC5x5Unorm,    Format::ASTC5x5Unorm_sRGB,
        Format::ASTC6x6Unorm,    Format::ASTC6x6Unorm_sRGB,
        Format::ASTC8x8Unorm,    Format::ASTC8x8Unorm_sRGB,
        Format::ETC2RGB8Unorm,   Format::ETC2RGB8Unorm_sRGB,
        Format::ETC2RGBA8Unorm,  Format::ETC2RGBA8Unorm_sRGB,
        Format::EACR11Unorm,     Format::EACRG11Unorm,
    };

    struct ReadRoot
    {
        uint32_t view;
        uint32_t sampler;
        uint32_t samples;
        uint32_t layer; // The array layer readLayerSamplesMain reads.
        Addr output;
        std::array<float, 2> at{};
    };

    struct WriteRoot
    {
        uint32_t view;
        uint32_t pad0;
        uint32_t pad1;
        uint32_t pad2;
        Texel left;
        Texel right;
    };

    enum class Encoding
    {
        Unorm,
        Srgb,
        Float,
        UFloat,
        Depth,
        Uint,
    };

    struct Traits
    {
        std::string_view name;
        Encoding encoding;
        uint32_t channels;
        std::array<uint32_t, 4> maxCode{}; // Largest code of a normalized or unsigned-integer channel; 0 for floating-point.
        bool block = false;
    };

    Traits traitsOf(Format format)
    {
        constexpr std::array<uint32_t, 4> kEightBits{ 255, 255, 255, 255 };
        constexpr std::array<uint32_t, 4> kElevenBits{ 2047, 2047, 2047, 2047 };
        constexpr std::array<uint32_t, 4> kSixteenBits{ 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF };
        constexpr std::array<uint32_t, 4> kThirtyTwoBits{ 0xFFFF'FFFF, 0xFFFF'FFFF, 0xFFFF'FFFF, 0xFFFF'FFFF };
        switch (format)
        {
        case Format::BGRA8Unorm: return { "BGRA8Unorm", Encoding::Unorm, 4, kEightBits };
        case Format::RGBA8Unorm: return { "RGBA8Unorm", Encoding::Unorm, 4, kEightBits };
        case Format::RGBA8Unorm_sRGB: return { "RGBA8Unorm_sRGB", Encoding::Srgb, 4, kEightBits };
        case Format::RGBA16Float: return { "RGBA16Float", Encoding::Float, 4 };
        case Format::RG16Float: return { "RG16Float", Encoding::Float, 2 };
        case Format::R8Unorm: return { "R8Unorm", Encoding::Unorm, 1, kEightBits };
        case Format::BC1Unorm: return { "BC1Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::BC1Unorm_sRGB: return { "BC1Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::D32Float: return { "D32Float", Encoding::Depth, 1 };
        case Format::R16Float: return { "R16Float", Encoding::Float, 1 };
        case Format::R32Float: return { "R32Float", Encoding::Float, 1 };
        case Format::D32FloatS8: return { "D32FloatS8", Encoding::Depth, 1 };
        case Format::RGB10A2Unorm: return { "RGB10A2Unorm", Encoding::Unorm, 4, { 1023, 1023, 1023, 3 } };
        case Format::R8Uint: return { "R8Uint", Encoding::Uint, 1, kEightBits };
        case Format::R16Uint: return { "R16Uint", Encoding::Uint, 1, kSixteenBits };
        case Format::R32Uint: return { "R32Uint", Encoding::Uint, 1, kThirtyTwoBits };
        case Format::RG16Uint: return { "RG16Uint", Encoding::Uint, 2, kSixteenBits };
        case Format::RG32Uint: return { "RG32Uint", Encoding::Uint, 2, kThirtyTwoBits };
        case Format::RGBA8Uint: return { "RGBA8Uint", Encoding::Uint, 4, kEightBits };
        case Format::RGBA16Uint: return { "RGBA16Uint", Encoding::Uint, 4, kSixteenBits };
        case Format::RGBA32Uint: return { "RGBA32Uint", Encoding::Uint, 4, kThirtyTwoBits };
        case Format::RG8Unorm: return { "RG8Unorm", Encoding::Unorm, 2, kEightBits };
        case Format::R16Unorm: return { "R16Unorm", Encoding::Unorm, 1, kSixteenBits };
        case Format::RG16Unorm: return { "RG16Unorm", Encoding::Unorm, 2, kSixteenBits };
        case Format::RGBA16Unorm: return { "RGBA16Unorm", Encoding::Unorm, 4, kSixteenBits };
        case Format::RG32Float: return { "RG32Float", Encoding::Float, 2 };
        case Format::RGBA32Float: return { "RGBA32Float", Encoding::Float, 4 };
        case Format::RG11B10Float: return { "RG11B10Float", Encoding::UFloat, 3 };
        case Format::RGB9E5Float: return { "RGB9E5Float", Encoding::UFloat, 3 };
        case Format::D16Unorm: return { "D16Unorm", Encoding::Depth, 1, kSixteenBits };
        case Format::BC3Unorm: return { "BC3Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::BC3Unorm_sRGB: return { "BC3Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::BC4Unorm: return { "BC4Unorm", Encoding::Unorm, 1, kEightBits, true };
        case Format::BC5Unorm: return { "BC5Unorm", Encoding::Unorm, 2, kEightBits, true };
        case Format::BC6HUfloat: return { "BC6HUfloat", Encoding::UFloat, 3, {}, true };
        case Format::BC6HFloat: return { "BC6HFloat", Encoding::Float, 3, {}, true };
        case Format::BC7Unorm: return { "BC7Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::BC7Unorm_sRGB: return { "BC7Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::ASTC4x4Unorm: return { "ASTC4x4Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::ASTC4x4Unorm_sRGB: return { "ASTC4x4Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::ASTC5x5Unorm: return { "ASTC5x5Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::ASTC5x5Unorm_sRGB: return { "ASTC5x5Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::ASTC6x6Unorm: return { "ASTC6x6Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::ASTC6x6Unorm_sRGB: return { "ASTC6x6Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::ASTC8x8Unorm: return { "ASTC8x8Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::ASTC8x8Unorm_sRGB: return { "ASTC8x8Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::ETC2RGB8Unorm: return { "ETC2RGB8Unorm", Encoding::Unorm, 3, kEightBits, true };
        case Format::ETC2RGB8Unorm_sRGB: return { "ETC2RGB8Unorm_sRGB", Encoding::Srgb, 3, kEightBits, true };
        case Format::ETC2RGBA8Unorm: return { "ETC2RGBA8Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::ETC2RGBA8Unorm_sRGB: return { "ETC2RGBA8Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
        case Format::EACR11Unorm: return { "EACR11Unorm", Encoding::Unorm, 1, kElevenBits, true };
        case Format::EACRG11Unorm: return { "EACRG11Unorm", Encoding::Unorm, 2, kElevenBits, true };
        case Format::Undefined: break;
        }
        FAIL_CHECK("no traits for Format::Undefined");
        return {};
    }

    bool isDepth(Format format)
    {
        return traitsOf(format).encoding == Encoding::Depth;
    }

    bool isUint(Format format)
    {
        return traitsOf(format).encoding == Encoding::Uint;
    }

    bool isUnorm16(const Traits& traits)
    {
        return (traits.encoding == Encoding::Unorm || traits.encoding == Encoding::Depth) && traits.maxCode[0] == 0xFFFF;
    }

    // The FormatOracle entry `stem` serves for the format's class: the `Uint` one for an unsigned-integer format.
    std::string entryOf(Format format, std::string_view stem)
    {
        return std::format("{}{}Main", stem, isUint(format) ? "Uint" : "");
    }

    // The FormatOracle entry that reads every sample through `rojoRHI::readSample` at the width of the format's channels:
    // `readSamples1` and `readSamples2` read one and two components, `readSamples` three and four.
    std::string samplesEntryOf(Format format)
    {
        const uint32_t channels = traitsOf(format).channels;
        return entryOf(format, channels >= 3 ? std::string("readSamples") : std::format("readSamples{}", channels));
    }

    // The values of an unsigned-integer format, by the width of its channels. Each channel differs between the two sides.
    // The left side is also the cases' render-target clear, so its 32-bit channels stay within VU-rojo-cmd-0075's bound and
    // reach it; the right side takes the largest value and others above 2^24, which a storage clear, an upload, a draw or a
    // shader store writes exactly. Missing channels hold values other than 0 and 1.
    Texel leftUintOf(Format format)
    {
        switch (traitsOf(format).maxCode[0])
        {
        case 0xFF: return { 255, 2, 85, 3 };
        case 0xFFFF: return { 65'535, 2, 21'845, 3 };
        default: return { 16'777'216, 2, 16'777'215, 3 };
        }
    }

    Texel rightUintOf(Format format)
    {
        switch (traitsOf(format).maxCode[0])
        {
        case 0xFF: return { 7, 254, 170, 255 };
        case 0xFFFF: return { 7, 65'534, 43'690, 65'535 };
        default: return { 0xFFFF'FFFF, 0x89AB'CDEF, 16'777'217, 0x8000'0000 };
        }
    }

    Texel bitsOf(const Float4& value)
    {
        return std::bit_cast<Texel>(value);
    }

    Float4 floatsOf(const Texel& value)
    {
        return std::bit_cast<Float4>(value);
    }

    constexpr float unorm16(uint32_t code)
    {
        return static_cast<float>(code) / 65535.0f;
    }

    std::array<uint16_t, 2> unorm16Codes(float value)
    {
        const double scaled = static_cast<double>(value) * 65535.0;
        return { static_cast<uint16_t>(std::floor(scaled)), static_cast<uint16_t>(std::ceil(scaled)) };
    }

    bool matchesUnorm16Code(uint16_t actual, float value)
    {
        const auto [lower, upper] = unorm16Codes(value);
        return actual == lower || actual == upper;
    }

    bool isAstc(Format format)
    {
        switch (format)
        {
        case Format::ASTC4x4Unorm:
        case Format::ASTC4x4Unorm_sRGB:
        case Format::ASTC5x5Unorm:
        case Format::ASTC5x5Unorm_sRGB:
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6Unorm_sRGB:
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8Unorm_sRGB: return true;
        default: return false;
        }
    }

    uint32_t blockEdgeOf(Format format)
    {
        switch (format)
        {
        case Format::ASTC5x5Unorm:
        case Format::ASTC5x5Unorm_sRGB: return 5;
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6Unorm_sRGB: return 6;
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8Unorm_sRGB: return 8;
        default: return 4;
        }
    }

    constexpr std::array<uint8_t, 4> kAstcLeft{ 16, 204, 34, 84 };
    constexpr std::array<uint8_t, 4> kAstcRight{ 238, 18, 206, 188 };

    // ASTC 2D LDR constant-color void-extent block (Khronos Data Format Spec): bits [8:0] = 0x1FC, bit 9 = 0 (LDR),
    // bits [11:10] = 0b11 (2D), bits [63:12] = all 1s (min/max s/t = 0x1FFF), then R, G, B, A as little-endian UNORM16.
    // Replicating each 8-bit code c into c * 0x0101 makes both c16 / 65535 (UNORM) and (c16 >> 8) / 255 (sRGB) equal c / 255.
    constexpr std::array<uint8_t, 16> makeAstcVoidExtent(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        return { 0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, r, r, g, g, b, b, a, a };
    }

    // ETC2 RGB8 individual mode (diff = 0, flip = 0): bytes 0..2 hold 4-bit (R1|R2), (G1|G2), (B1|B2), expanded to
    // c * 17. Byte 3 selects codeword 0 ({+2, +8, -2, -8}) for both sub-blocks; all index bits 0 select modifier +2.
    // With flip = 0, sub-block 1 (high nibbles) covers columns 0..1 and sub-block 2 (low nibbles) covers columns 2..3.
    constexpr std::array<uint8_t, 8> makeEtc2Rgb(uint8_t r1, uint8_t g1, uint8_t b1, uint8_t r2, uint8_t g2, uint8_t b2)
    {
        return { static_cast<uint8_t>((r1 << 4) | r2), static_cast<uint8_t>((g1 << 4) | g2), static_cast<uint8_t>((b1 << 4) | b2), 0, 0, 0, 0, 0 };
    }

    // EAC 8-byte block (big-endian): table 13 (low nibble 0xD: {-1, -2, -3, -10, 0, 1, 2, 9}). Pixels are stored
    // column-major (i = 4*x + y), 3 bits MSB-first across bytes 2..7, so bytes 2..4 hold columns 0..1 and bytes 5..7
    // hold columns 2..3. Index 4 (0b100 -> 0x92, 0x49, 0x24) selects modifier 0; index 7 (0b111 -> 0xFF, 0xFF, 0xFF)
    // selects modifier +9. When `split` is false every texel uses modifier 0 (base for 8-bit alpha, base * 8 + 4 for
    // 11-bit unsigned); when `split` is true with multiplier 8, columns 2..3 add 9 * 8 = 72 (alpha) or 9 * 8 * 8 = 576 (11-bit).
    constexpr std::array<uint8_t, 8> makeEacBlock(uint8_t base, uint8_t multiplier = 1, bool split = false)
    {
        const auto mulTable = static_cast<uint8_t>((multiplier << 4) | 0x0D);
        if (split)
        {
            return { base, mulTable, 0x92, 0x49, 0x24, 0xFF, 0xFF, 0xFF };
        }
        return { base, mulTable, 0x92, 0x49, 0x24, 0x92, 0x49, 0x24 };
    }

    Float4 blockValueOf(Format format, bool right)
    {
        const float code170 = right ? 170.0f / 255.0f : 0.0f;
        const float code84 = right ? 84.0f / 255.0f : 0.0f;
        switch (format)
        {
        // Decoded-mean RGB exceeds encoded-mean decode by 0.229, 0.136 and 0.103 (each > 26 * kSrgbMeanBound).
        case Format::BC1Unorm:
        case Format::BC1Unorm_sRGB:
            return right ? Float4{ 255.0f / 255.0f, 85.0f / 255.0f, 222.0f / 255.0f, 1.0f } : Float4{ 33.0f / 255.0f, 251.0f / 255.0f, 74.0f / 255.0f, 1.0f };
        // Pairs the BC1 color block with kChannel84 alpha (left 0, right 84, mean 42).
        case Format::BC3Unorm:
        case Format::BC3Unorm_sRGB:
            return right ? Float4{ 255.0f / 255.0f, 85.0f / 255.0f, 222.0f / 255.0f, code84 } : Float4{ 33.0f / 255.0f, 251.0f / 255.0f, 74.0f / 255.0f, 0.0f };
        // Decoded-mean RGB exceeds encoded-mean decode by 0.235, 0.157 and 0.171 (each > 39 * kSrgbMeanBound).
        case Format::BC7Unorm:
        case Format::BC7Unorm_sRGB:
            return right ? Float4{ 8.0f / 255.0f, 200.0f / 255.0f, 16.0f / 255.0f, 192.0f / 255.0f }
                         : Float4{ 240.0f / 255.0f, 4.0f / 255.0f, 216.0f / 255.0f, 84.0f / 255.0f };
        case Format::BC4Unorm: return { code170, 0.0f, 0.0f, 1.0f };
        case Format::BC5Unorm: return { code170, code84, 0.0f, 1.0f };
        // Endpoint 0 is zero, so every linear mean is half of endpoint 1.
        case Format::BC6HUfloat: return right ? Float4{ 0x1.53cp+6f, 0x1.43cp+8f, 0x1.a3cp-4f, 1.0f } : Float4{ 0.0f, 0.0f, 0.0f, 1.0f };
        case Format::BC6HFloat: return right ? Float4{ -0x1.67cp+4f, -0x1.87cp+0f, 0x1.47cp+8f, 1.0f } : Float4{ 0.0f, 0.0f, 0.0f, 1.0f };
        // Decoded-mean RGB exceeds encoded-mean decode by 0.218, 0.146 and 0.129 (each > 32 * kSrgbMeanBound).
        case Format::ASTC4x4Unorm:
        case Format::ASTC4x4Unorm_sRGB:
        case Format::ASTC5x5Unorm:
        case Format::ASTC5x5Unorm_sRGB:
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6Unorm_sRGB:
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8Unorm_sRGB: {
            const std::array<uint8_t, 4> c = right ? kAstcRight : kAstcLeft;
            return {
                static_cast<float>(c[0]) / 255.0f, static_cast<float>(c[1]) / 255.0f, static_cast<float>(c[2]) / 255.0f, static_cast<float>(c[3]) / 255.0f
            };
        }
        // Decoded-mean RGB exceeds encoded-mean decode by 0.170, 0.111 and 0.190 (each > 28 * kSrgbMeanBound).
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGB8Unorm_sRGB:
            return right ? Float4{ 206.0f / 255.0f, 2.0f / 255.0f, 240.0f / 255.0f, 1.0f } : Float4{ 2.0f / 255.0f, 172.0f / 255.0f, 36.0f / 255.0f, 1.0f };
        // Pairs the ETC2 RGB8 block with kEacAlpha84 alpha (left 84, right 156).
        case Format::ETC2RGBA8Unorm:
        case Format::ETC2RGBA8Unorm_sRGB:
            return right ? Float4{ 206.0f / 255.0f, 2.0f / 255.0f, 240.0f / 255.0f, 156.0f / 255.0f }
                         : Float4{ 2.0f / 255.0f, 172.0f / 255.0f, 36.0f / 255.0f, 84.0f / 255.0f };
        case Format::EACR11Unorm: return { (right ? 1940.0f : 1364.0f) / 2047.0f, 0.0f, 0.0f, 1.0f };
        case Format::EACRG11Unorm: return { (right ? 1940.0f : 1364.0f) / 2047.0f, (right ? 1252.0f : 676.0f) / 2047.0f, 0.0f, 1.0f };
        default: FAIL_CHECK("the format packs no block"); return {};
        }
    }

    // As stored: an sRGB color channel before decoding. A blendable format's first channel is nonzero, so a blend that
    // ignored the destination would show even for one channel. The 8-bit unorm formats use distinct even codes in
    // (0, 255) on both sides (so missing channels of R8 and RG8 are never 0 or 1); RGB10A2Unorm uses distinct odd 10-bit
    // color codes that change on an 8-bit round trip with 2-bit alpha codes 1/3 and 1; the 16-bit unorm formats use odd
    // codes whose two bytes differ and that an 8-bit round trip changes. Each channel is paired with `rightOf` so its sum
    // is even and its mean is a code too.
    Float4 leftOf(Format format)
    {
        const Traits traits = traitsOf(format);
        if (traits.block)
        {
            return blockValueOf(format, false);
        }
        switch (traits.encoding)
        {
        case Encoding::Unorm:
            if (traits.maxCode[0] == 0xFFFF)
            {
                return { unorm16(0x1235), unorm16(0x2469), unorm16(0x369D), unorm16(0x4827) };
            }
            if (format == Format::RGB10A2Unorm)
            {
                return { 113.0f / 1023.0f, 227.0f / 1023.0f, 61.0f / 1023.0f, 1.0f / 3.0f };
            }
            [[fallthrough]];
        case Encoding::Srgb: return { 16.0f / 255.0f, 36.0f / 255.0f, 56.0f / 255.0f, 84.0f / 255.0f };
        case Encoding::Float: return { 0.25f, -1.5f, 3.0f, 0.5f };
        case Encoding::UFloat: return { 0.25f, 1.5f, 1.0f, 0.5f };
        case Encoding::Depth: return traits.maxCode[0] != 0 ? Float4{ unorm16(0x1235), 0.0f, 0.0f, 0.0f } : Float4{ 0.25f, 0.0f, 0.0f, 0.0f };
        case Encoding::Uint: FAIL_CHECK("an unsigned-integer format takes leftUintOf"); break;
        }
        return {};
    }

    // As stored. For uncompressed formats each channel is at least the left one's. Each normalized channel's codes
    // are both even or both odd, so their mean is a code too. For 8-bit sRGB channels, decoded-mean RGB exceeds
    // encoded-mean decode by 0.160, 0.174 and 0.179 (each > 40 * kSrgbMeanBound).
    Float4 rightOf(Format format)
    {
        const Traits traits = traitsOf(format);
        if (traits.block)
        {
            return blockValueOf(format, true);
        }
        switch (traits.encoding)
        {
        case Encoding::Unorm:
            if (traits.maxCode[0] == 0xFFFF)
            {
                return { unorm16(0x5679), unorm16(0x8ACF), unorm16(0xB975), unorm16(0xE39B) };
            }
            if (format == Format::RGB10A2Unorm)
            {
                return { 795.0f / 1023.0f, 913.0f / 1023.0f, 573.0f / 1023.0f, 1.0f };
            }
            [[fallthrough]];
        case Encoding::Srgb: return { 210.0f / 255.0f, 232.0f / 255.0f, 250.0f / 255.0f, 168.0f / 255.0f };
        case Encoding::Float: return { 0.75f, 2.5f, 3.0f, 1.5f };
        case Encoding::UFloat: return { 0.75f, 2.5f, 3.0f, 0.625f };
        case Encoding::Depth: return traits.maxCode[0] != 0 ? Float4{ unorm16(0x5679), 0.0f, 0.0f, 0.0f } : Float4{ 0.75f, 0.0f, 0.0f, 0.0f };
        case Encoding::Uint: FAIL_CHECK("an unsigned-integer format takes rightUintOf"); break;
        }
        return {};
    }

    // IEC 61966-2-1.
    float decodeSrgb(float value)
    {
        const double encoded = value;
        return static_cast<float>(encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4));
    }

    // What a shader reads, or writes to store, `stored`: sRGB color channels are decoded.
    Float4 visibleOf(Format format, Float4 stored)
    {
        if (traitsOf(format).encoding == Encoding::Srgb)
        {
            for (size_t channel = 0; channel < 3; ++channel)
            {
                stored[channel] = decodeSrgb(stored[channel]);
            }
        }
        return stored;
    }

    // Fills channels past the format's own with 0 for green and blue and 1 for alpha (integer 1 for unsigned formats).
    template<class T> std::array<T, 4> withAbsentDefaults(Format format, std::array<T, 4> values)
    {
        for (uint32_t channel = traitsOf(format).channels; channel < 4; ++channel)
        {
            values[channel] = channel == 3 ? T{ 1 } : T{ 0 };
        }
        return values;
    }

    // `value` is zero or a normal half-precision value held exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>(sign | (exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    // `value` is zero or a normal positive value held exactly with `mantissaBits` mantissa bits and a 5-bit exponent.
    uint32_t ufloatOf(float value, uint32_t mantissaBits)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        const uint32_t mantissa = (bits >> (23 - mantissaBits)) & ((1u << mantissaBits) - 1u);
        return (exponent << mantissaBits) | mantissa;
    }

    // `stored` holds non-negative values represented exactly at one shared exponent.
    uint32_t rgb9e5Of(const Float4& stored)
    {
        const float peak = std::max({ stored[0], stored[1], stored[2] });
        if (peak == 0.0f)
        {
            return 0;
        }
        int exponent = 0;
        (void)std::frexp(peak, &exponent);
        // Subnormal values (peak < 2^-15) share exponent 0 with scale 2^24, so (2^-24, 0, 0) packs as 0x00000001.
        const auto shared = static_cast<uint32_t>(std::max(0, exponent + 15));
        const double scale = std::ldexp(1.0, 24 - static_cast<int>(shared));
        const auto channel = [&](size_t index) { return static_cast<uint32_t>(std::lround(static_cast<double>(stored[index]) * scale)); };
        return channel(0) | (channel(1) << 9) | (channel(2) << 18) | (shared << 27);
    }

    template<class T> void append(std::vector<std::byte>& bytes, T value)
    {
        const auto* first = reinterpret_cast<const std::byte*>(&value);
        bytes.insert(bytes.end(), first, first + sizeof(value));
    }

    uint32_t codeOf(float stored, uint32_t maxCode)
    {
        return static_cast<uint32_t>(std::lround(static_cast<double>(stored) * maxCode));
    }

    void appendUintTexel(std::vector<std::byte>& bytes, Format format, const Texel& stored)
    {
        const Traits traits = traitsOf(format);
        for (uint32_t channel = 0; channel < traits.channels; ++channel)
        {
            switch (traits.maxCode[channel])
            {
            case 0xFF: append(bytes, static_cast<uint8_t>(stored[channel])); break;
            case 0xFFFF: append(bytes, static_cast<uint16_t>(stored[channel])); break;
            default: append(bytes, stored[channel]); break;
            }
        }
    }

    // Block-compressed and unsigned-integer formats have their own packing functions.
    void appendTexel(std::vector<std::byte>& bytes, Format format, const Float4& stored)
    {
        const auto byteOf = [&](size_t channel) { return static_cast<uint8_t>(codeOf(stored[channel], 255)); };
        const auto unorm16Of = [&](size_t channel) { return static_cast<uint16_t>(codeOf(stored[channel], 0xFFFF)); };
        switch (format)
        {
        case Format::RGBA8Unorm:
        case Format::RGBA8Unorm_sRGB: append(bytes, std::array{ byteOf(0), byteOf(1), byteOf(2), byteOf(3) }); break;
        case Format::BGRA8Unorm: append(bytes, std::array{ byteOf(2), byteOf(1), byteOf(0), byteOf(3) }); break;
        case Format::RG8Unorm: append(bytes, std::array{ byteOf(0), byteOf(1) }); break;
        case Format::R8Unorm: append(bytes, byteOf(0)); break;
        case Format::R16Unorm:
        case Format::D16Unorm: append(bytes, unorm16Of(0)); break;
        case Format::RG16Unorm: append(bytes, std::array{ unorm16Of(0), unorm16Of(1) }); break;
        case Format::RGBA16Unorm: append(bytes, std::array{ unorm16Of(0), unorm16Of(1), unorm16Of(2), unorm16Of(3) }); break;
        case Format::RGB10A2Unorm:
            append(bytes, codeOf(stored[0], 1023) | (codeOf(stored[1], 1023) << 10) | (codeOf(stored[2], 1023) << 20) | (codeOf(stored[3], 3) << 30));
            break;
        case Format::RGBA16Float: append(bytes, std::array{ halfOf(stored[0]), halfOf(stored[1]), halfOf(stored[2]), halfOf(stored[3]) }); break;
        case Format::RG16Float: append(bytes, std::array{ halfOf(stored[0]), halfOf(stored[1]) }); break;
        case Format::R16Float: append(bytes, halfOf(stored[0])); break;
        case Format::R32Float:
        case Format::D32Float: append(bytes, stored[0]); break;
        case Format::RG32Float: append(bytes, std::array{ stored[0], stored[1] }); break;
        case Format::RGBA32Float: append(bytes, std::array{ stored[0], stored[1], stored[2], stored[3] }); break;
        case Format::RG11B10Float: append(bytes, ufloatOf(stored[0], 6) | (ufloatOf(stored[1], 6) << 11) | (ufloatOf(stored[2], 5) << 22)); break;
        case Format::RGB9E5Float: append(bytes, rgb9e5Of(stored)); break;
        default: FAIL("the format packs no texel");
        }
    }

    void appendBlock(std::vector<std::byte>& bytes, Format format)
    {
        // RGB565 endpoints (31, 21, 27) = 0xFABB and (4, 62, 9) = 0x27C9 select 4-color mode (0xFABB > 0x27C9).
        // Each row selects indices 1, 1, 0, 0 (0x05), so left is (33, 251, 74) and right is (255, 85, 222).
        constexpr std::array<uint8_t, 8> kColor{ 0xBB, 0xFA, 0xC9, 0x27, 0x05, 0x05, 0x05, 0x05 };
        // Single-channel blocks store two 8-bit endpoints. Each row selects indices 0, 0, 1, 1.
        constexpr std::array<uint8_t, 8> kChannel170{ 0x00, 0xAA, 0x40, 0x02, 0x24, 0x40, 0x02, 0x24 };
        constexpr std::array<uint8_t, 8> kChannel84{ 0x00, 0x54, 0x40, 0x02, 0x24, 0x40, 0x02, 0x24 };
        // BC6H mode 11 stores two explicit 10-bit RGB endpoints: (0, 0, 0) and (0x2C0, 0x300, 0x180), unquantizing to
        // half (0x554F, 0x5D0F, 0x2E8F) unsigned or (0xCD9F, 0xBE1F, 0x5D1F) signed.
        constexpr std::array<uint8_t, 16> kHdr{ 0x03, 0x00, 0x00, 0x00, 0x00, 0x16, 0x60, 0xC0, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF };
        // BC7 mode 6 with zero p-bits stores 7-bit R=(120, 4), G=(2, 100), B=(108, 8), A=(42, 96), expanding to
        // (240, 4, 216, 84) and (8, 200, 16, 192). Both blocks select indices 0, 0, 15, 15 per row (one fewer bit first).
        constexpr std::array<uint8_t, 16> kRgba{ 0x40, 0x3C, 0x41, 0x40, 0x66, 0x23, 0x54, 0x60, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF };
        // Void-extent channels are kAstcLeft (16, 204, 34, 84) and, in filledTexture's right block, kAstcRight (238, 18, 206, 188).
        constexpr std::array<uint8_t, 16> kAstc = makeAstcVoidExtent(kAstcLeft[0], kAstcLeft[1], kAstcLeft[2], kAstcLeft[3]);
        // Individual-mode ETC2 RGB8 (diff = 0, flip = 0): bases (0, 170, 34) + 2 and (204, 0, 238) + 2 give (2, 172, 36)
        // and (206, 2, 240).
        constexpr std::array<uint8_t, 8> kEtc2Rgb = makeEtc2Rgb(0x0, 0xA, 0x2, 0xC, 0x0, 0xE);
        // EAC table 13, multiplier 8, indices 4 (mod 0) and 7 (mod +9): 84/156 (8-bit), 676/1252 and 1364/1940 (11-bit).
        constexpr std::array<uint8_t, 8> kEacAlpha84 = makeEacBlock(84, 8, true);
        constexpr std::array<uint8_t, 8> kEac170 = makeEacBlock(170, 8, true);
        switch (format)
        {
        case Format::BC1Unorm:
        case Format::BC1Unorm_sRGB: append(bytes, kColor); break;
        case Format::BC3Unorm:
        case Format::BC3Unorm_sRGB:
            append(bytes, kChannel84);
            append(bytes, kColor);
            break;
        case Format::BC4Unorm: append(bytes, kChannel170); break;
        case Format::BC5Unorm:
            append(bytes, kChannel170);
            append(bytes, kChannel84);
            break;
        case Format::BC6HUfloat:
        case Format::BC6HFloat: append(bytes, kHdr); break;
        case Format::BC7Unorm:
        case Format::BC7Unorm_sRGB: append(bytes, kRgba); break;
        case Format::ASTC4x4Unorm:
        case Format::ASTC4x4Unorm_sRGB:
        case Format::ASTC5x5Unorm:
        case Format::ASTC5x5Unorm_sRGB:
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6Unorm_sRGB:
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8Unorm_sRGB: append(bytes, kAstc); break;
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGB8Unorm_sRGB: append(bytes, kEtc2Rgb); break;
        case Format::ETC2RGBA8Unorm:
        case Format::ETC2RGBA8Unorm_sRGB:
            append(bytes, kEacAlpha84);
            append(bytes, kEtc2Rgb);
            break;
        case Format::EACR11Unorm: append(bytes, kEac170); break;
        case Format::EACRG11Unorm:
            append(bytes, kEac170);
            append(bytes, kEacAlpha84);
            break;
        default: FAIL("the format packs no block");
        }
    }

    std::vector<std::byte> imageOf(Format format)
    {
        std::vector<std::byte> bytes;
        if (traitsOf(format).block)
        {
            appendBlock(bytes, format);
            return bytes;
        }
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            const bool left = texel % kEdge < kEdge / 2;
            if (isUint(format))
            {
                appendUintTexel(bytes, format, left ? leftUintOf(format) : rightUintOf(format));
            }
            else
            {
                appendTexel(bytes, format, left ? leftOf(format) : rightOf(format));
            }
        }
        return bytes;
    }

    // Every texel of an uncompressed format holds the left value, or the right value when `right`.
    std::vector<std::byte> uniformImageOf(Format format, bool right)
    {
        std::vector<std::byte> bytes;
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            if (isUint(format))
            {
                appendUintTexel(bytes, format, right ? rightUintOf(format) : leftUintOf(format));
            }
            else
            {
                appendTexel(bytes, format, right ? rightOf(format) : leftOf(format));
            }
        }
        return bytes;
    }

    // What a shader writes or reads for one side: its unsigned values, or the bits of its visible floats.
    Texel shaderValueOf(Format format, bool right)
    {
        if (isUint(format))
        {
            return right ? rightUintOf(format) : leftUintOf(format);
        }
        return bitsOf(visibleOf(format, right ? rightOf(format) : leftOf(format)));
    }

    uint64_t rowBytesOf(Format format)
    {
        return imageOf(format).size() / (traitsOf(format).block ? 1 : kEdge);
    }

    // The mean in which `b` has the share `bShare` and `a` the rest.
    Float4 meanOf(const Float4& a, const Float4& b, float bShare = 0.5f)
    {
        Float4 mean{};
        for (size_t channel = 0; channel < 4; ++channel)
        {
            mean[channel] = a[channel] * (1.0f - bShare) + b[channel] * bShare;
        }
        return mean;
    }

    // IEC 61966-2-1.
    double encodeSrgb(double value)
    {
        return value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
    }

    std::string describe(const Float4& actual, const Float4& expected, bool agrees)
    {
        if (agrees)
        {
            return {};
        }
        return std::format(
            "({}, {}, {}, {}), expected ({}, {}, {}, {})", actual[0], actual[1], actual[2], actual[3], expected[0], expected[1], expected[2], expected[3]
        );
    }

    bool srgbColor(const Traits& traits, size_t channel)
    {
        return traits.encoding == Encoding::Srgb && channel < 3;
    }

    enum class TexelSource
    {
        Upload,
        RenderPass,
    };

    std::string mismatch(Format format, const Float4& actual, const Float4& stored, TexelSource source)
    {
        const Traits traits = traitsOf(format);
        const Float4 expected = withAbsentDefaults(format, visibleOf(format, stored));
        bool agrees = true;
        for (size_t channel = 0; channel < 4; ++channel)
        {
            if (channel >= traits.channels)
            {
                // Metal leaves a depth format's other components undefined.
                if (traits.encoding != Encoding::Depth)
                {
                    agrees = agrees && actual[channel] == expected[channel];
                }
                continue;
            }
            if (traits.maxCode[channel] == 0)
            {
                agrees = agrees && actual[channel] == stored[channel];
                continue;
            }
            if (source == TexelSource::RenderPass && isUnorm16(traits))
            {
                const auto [lower, upper] = unorm16Codes(stored[channel]);
                const double read = static_cast<double>(actual[channel]) * 65535.0;
                agrees = agrees && read >= lower - 0.5 && read <= upper + 0.5;
                continue;
            }
            const double read = srgbColor(traits, channel) ? encodeSrgb(actual[channel]) : actual[channel];
            // 11-bit EAC uses one step (1/2047) to cover val/2047, val/2048 and 16-bit scaling while rejecting any wrong
            // codeword or modifier (the nearest wrong modifier with multiplier 1 differs by 8/2047).
            const double tolerance = traits.maxCode[channel] == 2047 ? 1.0 / 2047.0 : 0.5 / traits.maxCode[channel];
            agrees = agrees && std::fabs(read - stored[channel]) <= tolerance;
        }
        return describe(actual, expected, agrees);
    }

    // An unsigned-integer texel agrees channel by channel and exactly; any other compares as `mismatch` does.
    std::string mismatchTexel(Format format, const Texel& actual, bool right, TexelSource source)
    {
        if (!isUint(format))
        {
            return mismatch(format, floatsOf(actual), right ? rightOf(format) : leftOf(format), source);
        }
        const Texel expected = withAbsentDefaults(format, right ? rightUintOf(format) : leftUintOf(format));
        bool agrees = true;
        for (uint32_t channel = 0; channel < 4; ++channel)
        {
            agrees = agrees && actual[channel] == expected[channel];
        }
        if (agrees)
        {
            return {};
        }
        return std::format(
            "({}, {}, {}, {}), expected ({}, {}, {}, {})", actual[0], actual[1], actual[2], actual[3], expected[0], expected[1], expected[2], expected[3]
        );
    }

    // 1/255, one 8-bit step, in linear space. This is the case's instrument, not a promise of the reference (chapter 15,
    // part 3, "Guaranteed capabilities"): it tells a filter in linear space from one in encoded space, which misses
    // the values the cases use by over 0.10. Filtering units decode sRGB at a limited precision (an RTX 3080 Ti returns
    // its means on a grid of 1/512; blocks allow twice this bound).
    constexpr double kSrgbMeanBound = 1.0 / 255.0;

    // `actual` against the mean of what a shader reads of `left` and `right`.
    std::string mismatchMean(Format format, const Float4& actual, const Float4& left, const Float4& right)
    {
        const Traits traits = traitsOf(format);
        const Float4 mean = meanOf(withAbsentDefaults(format, visibleOf(format, left)), withAbsentDefaults(format, visibleOf(format, right)));
        bool agrees = true;
        for (size_t channel = 0; channel < 4; ++channel)
        {
            if (channel >= traits.channels)
            {
                if (traits.encoding != Encoding::Depth)
                {
                    agrees = agrees && actual[channel] == mean[channel];
                }
                continue;
            }
            if (srgbColor(traits, channel))
            {
                const double exact = (static_cast<double>(decodeSrgb(left[channel])) + decodeSrgb(right[channel])) / 2.0;
                // A decoded block color may lie half a code off, up to 0.0045 in linear space, before the units' grid rounds the mean.
                agrees = agrees && std::fabs(actual[channel] - exact) <= (traits.block ? 2.0 : 1.0) * kSrgbMeanBound;
            }
            else if (format == Format::D16Unorm)
            {
                // The depth pass converts both texels before the sampler computes their mean.
                const auto [leftLower, leftUpper] = unorm16Codes(left[channel]);
                const auto [rightLower, rightUpper] = unorm16Codes(right[channel]);
                const double read = static_cast<double>(actual[channel]) * 65535.0;
                agrees = agrees && read >= (leftLower + rightLower) / 2.0 - 0.5 && read <= (leftUpper + rightUpper) / 2.0 + 0.5;
            }
            else if (traits.maxCode[channel] != 0)
            {
                const double tolerance = traits.maxCode[channel] == 2047 ? 1.0 / 2047.0 : 0.5 / traits.maxCode[channel];
                agrees = agrees && std::fabs(static_cast<double>(actual[channel]) - mean[channel]) <= tolerance;
            }
            else
            {
                agrees = agrees && actual[channel] == mean[channel];
            }
        }
        return describe(actual, mean, agrees);
    }

    // The codes a texel of a normalized color format holds, by channel, in the bytes `readTexture` returns it in.
    std::array<uint32_t, 4> codesIn(Format format, std::span<const std::byte> texel)
    {
        const Traits traits = traitsOf(format);
        std::array<uint32_t, 4> codes{};
        if (format == Format::RGB10A2Unorm)
        {
            uint32_t packed = 0;
            std::memcpy(&packed, texel.data(), sizeof(packed));
            return { packed & 1023, (packed >> 10) & 1023, (packed >> 20) & 1023, packed >> 30 };
        }
        const size_t width = traits.maxCode[0] == 0xFFFF ? 2 : 1;
        for (size_t channel = 0; channel < traits.channels; ++channel)
        {
            std::memcpy(&codes[channel], texel.data() + channel * width, width);
        }
        if (format == Format::BGRA8Unorm)
        {
            std::swap(codes[0], codes[2]);
        }
        return codes;
    }

    // The codes a sample of a normalized format holds, from what a shader read of it: linear for an sRGB color channel.
    std::array<uint32_t, 4> codesRead(Format format, const Float4& read)
    {
        const Traits traits = traitsOf(format);
        std::array<uint32_t, 4> codes{};
        for (size_t channel = 0; channel < traits.channels; ++channel)
        {
            const float stored = srgbColor(traits, channel) ? static_cast<float>(encodeSrgb(read[channel])) : read[channel];
            codes[channel] = codeOf(stored, traits.maxCode[channel]);
        }
        return codes;
    }

    // Whether `code` is the nearest to the mean of `samples` codes whose sum is `sum`; a mean halfway between two codes
    // allows both.
    bool isMeanCode(uint32_t code, uint64_t sum, uint32_t samples)
    {
        const int64_t distance = static_cast<int64_t>(uint64_t{ code } * samples) - static_cast<int64_t>(sum);
        return 2 * std::abs(distance) <= static_cast<int64_t>(samples);
    }

    // IEC 61966-2-1 for an 8-bit code, in double precision.
    double linearOfCode(uint32_t code)
    {
        const double encoded = code / 255.0;
        return encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
    }

    // For an sRGB color channel, `code` stores some value within kSrgbMeanBound of `mean`, the exact linear mean, as the
    // format rounds it. This threshold is the case's instrument, not a promise of the reference (chapter 07,
    // "ColorAttachment"): it tells a resolve in linear space from one on stored codes. Near white, codes 254 and 255 have
    // the mean 0.995551, and the values 0.991629 to 0.999473 store as 254 or 255. Near black, codes 0 and 1 have the mean
    // 0.000152, and the values 0 to 0.004073 store as 0 to 13.
    bool isLinearMeanCode(uint32_t code, double mean)
    {
        // What the double arithmetic here may be off by, in codes.
        constexpr double kArithmetic = 1e-9;
        const double least = 255.0 * encodeSrgb(std::max(mean - kSrgbMeanBound, 0.0)) - 0.5;
        const double most = 255.0 * encodeSrgb(std::min(mean + kSrgbMeanBound, 1.0)) + 0.5;
        return code >= least - kArithmetic && code <= most + kArithmetic;
    }

    std::string textOf(const std::array<double, 4>& codes)
    {
        return std::format("({:.2f}, {:.2f}, {:.2f}, {:.2f})", codes[0], codes[1], codes[2], codes[3]);
    }

    Float4 difference(const Float4& a, const Float4& b)
    {
        Float4 result{};
        for (size_t channel = 0; channel < 4; ++channel)
        {
            result[channel] = a[channel] - b[channel];
        }
        return result;
    }

    template<class T> std::vector<std::byte> bytesOf(std::span<const T> values)
    {
        std::vector<std::byte> bytes(values.size_bytes());
        std::memcpy(bytes.data(), values.data(), bytes.size());
        return bytes;
    }

    struct Oracle
    {
        explicit Oracle(test::GpuKit& gpu)
            : kit(gpu), library(test::requireCreated(gpu.device.loadShaderLibrary(test::shaderLibraryFile("FormatOracle"), "FormatOracle"), "shader library")),
              drawLibrary(test::requireCreated(gpu.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "draw shader library"))
        {
        }

        Pipeline compute(std::string_view entry) const
        {
            return test::requireCreated(
                kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, entry }, .label = "test.formatKernel" }), "pipeline"
            );
        }

        Pipeline color(Format format, uint32_t samples = 1, const BlendState& blend = {}) const
        {
            const std::array targets{ ColorTarget{ .format = format, .blend = blend } };
            Result<Pipeline> pipeline = kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                      .fragment = { library, entryOf(format, "colorFragment") },
                                      .colors = targets,
                                      .samples = samples,
                                      .label = "test.formatColor" }
            );
            if (!pipeline)
            {
                FAIL(pipeline.error().message);
            }
            return *pipeline;
        }

        Pipeline depth(Format format, uint32_t samples = 1) const
        {
            Result<Pipeline> pipeline = kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                                      .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Always },
                                      .depthFormat = format,
                                      .samples = samples,
                                      .label = "test.formatDepth" }
            );
            if (!pipeline)
            {
                FAIL(pipeline.error().message);
            }
            return *pipeline;
        }

        uint32_t sampler(SamplerFilter filter) const
        {
            const SamplerIndex index = test::requireCreated(
                kit.device.createSampler(
                    SamplerDesc{ .filter = filter, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.formatSampler" }
                ),
                "sampler"
            );
            return static_cast<uint32_t>(index);
        }

        std::vector<Texel> read(std::string_view entry, ViewIndex view, ReadRoot root, uint32_t count) const
        {
            const Pipeline pipeline = compute(entry);
            const std::vector<uint32_t> untouched(size_t{ count } * 4, 0xDEADBEEFu);
            const Buffer output = kit.buffer(untouched.size() * sizeof(uint32_t), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf<uint32_t>(untouched));
            root.view = static_cast<uint32_t>(view);
            root.output = kit.device.address(output);
            CommandList list = kit.list(QueueType::Graphics, "test.formatRead");
            list.setPipeline(pipeline);
            list.pushRoot(root);
            list.dispatch(1, 1, 1);
            kit.run(std::array{ list });
            const std::vector<std::byte> bytes = kit.readBuffer(output);
            std::vector<Texel> values(count);
            std::memcpy(values.data(), bytes.data(), values.size() * sizeof(Texel));
            return values;
        }

        test::GpuKit& kit;
        ShaderLibrary library;
        // DrawOracle, whose fullscreen vertex entry touches no reserved binding.
        ShaderLibrary drawLibrary;
    };

    Viewport viewportAt(float depth = 0.0f)
    {
        return Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge), .minDepth = depth, .maxDepth = depth };
    }

    constexpr Rect2D kRightHalf{ kEdge / 2, 0, kEdge / 2, kEdge };

    constexpr Rect2D kWhole{ 0, 0, kEdge, kEdge };

    // A split pass draws from the center of this column on. The fullscreen triangle has no edge inside the target and the
    // scissor admits whole texels, so the edge that decides coverage is the clip at the viewport's left side, the vertical
    // line through the column's centers; each sample of one of its texels holds the clear or the drawn value as its
    // position falls. The per-sample cases rest on the device's sample pattern placing a sample on each side of that line,
    // which the standard patterns do but D3D12's quality 0, the vendor's pattern, does not promise: a failure confined to
    // this column, with every sample on one side, is that assumption failing, not `rojoRHI::readSample`. The resolve case
    // counts each side's samples and rests on no pattern.
    constexpr uint32_t kSplitColumn = kEdge / 2 - 1;

    Texture textureOf(Device device, Format format, TextureUsage usage, uint32_t samples = 1, std::span<const TextureData> initial = {})
    {
        Result<Texture> texture = device.createTexture(
            TextureDesc{ .format = format, .extent = { kEdge, kEdge, 1 }, .samples = samples, .usage = usage, .label = "test.format" }, initial
        );
        if (!texture)
        {
            FAIL(texture.error().message);
        }
        return *texture;
    }

    // Clears to the left value through the member the format's class takes, then draws `color` over the right half, or,
    // when `split`, from the center of kSplitColumn on; `layer` is the attachment's array layer.
    void recordColorPass(
        CommandList list, Format format, Texture target, Pipeline pipeline, const Texel& color, Texture resolve = {}, bool split = false, uint32_t layer = 0
    )
    {
        ColorAttachment attachment{ .texture = target, .layer = layer, .load = LoadOp::Clear, .store = StoreOp::Store, .resolve = resolve };
        if (isUint(format))
        {
            const Texel clear = leftUintOf(format);
            attachment.clearUint = { clear[0], clear[1], clear[2], clear[3] };
        }
        else
        {
            const Float4 clear = visibleOf(format, leftOf(format));
            attachment.clear = { clear[0], clear[1], clear[2], clear[3] };
        }
        const std::array colors{ attachment };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kWhole, .label = "test.formatPass" });
        list.setPipeline(pipeline);
        if (split)
        {
            constexpr float kEdgeAt = static_cast<float>(kSplitColumn) + 0.5f;
            list.setViewport(
                Viewport{ .x = kEdgeAt, .width = static_cast<float>(kEdge) - kEdgeAt, .height = static_cast<float>(kEdge), .minDepth = 0.0f, .maxDepth = 0.0f }
            );
            list.setScissor(Rect2D{ kSplitColumn, 0, kEdge - kSplitColumn, kEdge });
        }
        else
        {
            list.setViewport(viewportAt());
            list.setScissor(kRightHalf);
        }
        list.pushRoot(color);
        list.draw(3);
        list.endRenderPass();
    }

    void recordDepthPass(CommandList list, Format format, Texture target, Pipeline pipeline)
    {
        list.beginRenderPass(
            RenderPassDesc{ .depth = { .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .clearDepth = leftOf(format)[0] },
                            .area = kWhole,
                            .label = "test.formatDepthPass" }
        );
        list.setPipeline(pipeline);
        list.setViewport(viewportAt(rightOf(format)[0]));
        list.setScissor(kRightHalf);
        list.draw(3);
        list.endRenderPass();
    }

    // Left in `ShaderRead` (`DepthStencilRead` for a depth format). A depth format is filled by a pass, any other by
    // initial data.
    Texture filledTexture(test::GpuKit& kit, const Oracle& oracle, Format format, TextureUsage usage = TextureUsage::None)
    {
        if (isAstc(format))
        {
            // Two void-extent blocks side by side ({ 2 * edge, edge, 1 }) so the left and right halves differ.
            std::vector<std::byte> bytes;
            append(bytes, makeAstcVoidExtent(kAstcLeft[0], kAstcLeft[1], kAstcLeft[2], kAstcLeft[3]));
            append(bytes, makeAstcVoidExtent(kAstcRight[0], kAstcRight[1], kAstcRight[2], kAstcRight[3]));
            const uint32_t edge = blockEdgeOf(format);
            const std::array initial{ TextureData{ .bytes = bytes, .bytesPerRow = bytes.size() } };
            return test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .format = format, .extent = { 2 * edge, edge, 1 }, .usage = TextureUsage::Sampled | usage, .label = "test.format" }, initial
                ),
                "texture"
            );
        }
        if (!isDepth(format))
        {
            const std::vector<std::byte> bytes = imageOf(format);
            const std::array initial{ TextureData{ .bytes = bytes, .bytesPerRow = rowBytesOf(format) } };
            return textureOf(kit.device, format, TextureUsage::Sampled | usage, 1, initial);
        }
        const Texture texture = textureOf(kit.device, format, TextureUsage::Sampled | TextureUsage::DepthStencil | usage);
        CommandList list = kit.list(QueueType::Graphics, "test.formatFill");
        test::transition(list, texture, Layout::Undefined, Layout::DepthStencilWrite);
        recordDepthPass(list, format, texture, oracle.depth(format));
        test::transition(list, texture, Layout::DepthStencilWrite, Layout::DepthStencilRead);
        kit.run(std::array{ list });
        return texture;
    }

    ViewIndex sampledView(Device device, Texture texture, Format format)
    {
        return test::requireCreated(
            device.createView(texture, TextureViewDesc{ .aspect = isDepth(format) ? TextureAspect::Depth : TextureAspect::Color }), "view"
        );
    }

    void checkTexels(Format format, std::span<const Texel> values, TexelSource source = TexelSource::Upload, uint32_t samples = 1)
    {
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            for (uint32_t sample = 0; sample < samples; ++sample)
            {
                const std::string difference = mismatchTexel(format, values[texel * samples + sample], texel % kEdge >= kEdge / 2, source);
                INFO(std::format("texel ({}, {}) sample {}: {}", texel % kEdge, texel / kEdge, sample, difference));
                CHECK(difference.empty());
            }
        }
    }

    // As checkTexels after a split pass: every sample of kSplitColumn holds one side's value, and, when `mixed`, the
    // column's texels each hold both, so a read that ignores its sample index fails there. Returns, for each row, how many
    // samples of its kSplitColumn texel hold the right value.
    std::array<uint32_t, kEdge> checkSplitTexels(Format format, std::span<const Texel> values, uint32_t samples, bool mixed = true)
    {
        std::array<uint32_t, kEdge> drawn{};
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            const uint32_t column = texel % kEdge;
            uint32_t lefts = 0;
            uint32_t rights = 0;
            for (uint32_t sample = 0; sample < samples; ++sample)
            {
                const Texel& value = values[texel * samples + sample];
                if (column != kSplitColumn)
                {
                    const std::string difference = mismatchTexel(format, value, column >= kEdge / 2, TexelSource::RenderPass);
                    INFO(std::format("texel ({}, {}) sample {}: {}", column, texel / kEdge, sample, difference));
                    CHECK(difference.empty());
                    continue;
                }
                const bool left = mismatchTexel(format, value, false, TexelSource::RenderPass).empty();
                const bool right = mismatchTexel(format, value, true, TexelSource::RenderPass).empty();
                INFO(std::format("texel ({}, {}) sample {} holds neither side's value", column, texel / kEdge, sample));
                CHECK((left || right));
                lefts += left ? 1 : 0;
                rights += right ? 1 : 0;
            }
            if (column == kSplitColumn)
            {
                INFO(std::format("texel ({}, {}): {} samples hold the left value, {} the right", column, texel / kEdge, lefts, rights));
                if (mixed)
                {
                    CHECK(lefts > 0);
                    CHECK(rights > 0);
                }
                drawn[texel / kEdge] = rights;
            }
        }
        return drawn;
    }

    // The first `samples` of each texel's kMaxSamples values, as an oracle's per-sample read stores them.
    std::vector<Texel> samplesOf(std::span<const Texel> values, uint32_t samples)
    {
        std::vector<Texel> read;
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            read.insert(read.end(), values.begin() + texel * kMaxSamples, values.begin() + texel * kMaxSamples + samples);
        }
        return read;
    }

    void checkUnorm16Bytes(std::span<const std::byte> actual, Format format, const Float4& left, const Float4& right, const Float4* blendSource = nullptr)
    {
        const size_t channels = traitsOf(format).channels;
        REQUIRE(actual.size() == kTexels * channels * sizeof(uint16_t));
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            const bool rightHalf = texel % kEdge >= kEdge / 2;
            for (size_t channel = 0; channel < channels; ++channel)
            {
                uint16_t code;
                std::memcpy(&code, actual.data() + (texel * channels + channel) * sizeof(code), sizeof(code));
                CAPTURE(texel, channel, code);
                if (rightHalf && blendSource != nullptr)
                {
                    // Blending adds the float draw value to the already quantized destination.
                    const auto [lower, upper] = unorm16Codes(left[channel]);
                    const float added = (*blendSource)[channel];
                    CHECK((matchesUnorm16Code(code, unorm16(lower) + added) || matchesUnorm16Code(code, unorm16(upper) + added)));
                }
                else
                {
                    CHECK(matchesUnorm16Code(code, (rightHalf ? right : left)[channel]));
                }
            }
        }
    }

    // With `resolvedSplit`, `texture` is a split pass's resolve target, whose kSplitColumn holds a mean the caller checks.
    void checkStored(test::GpuKit& kit, Texture texture, Format format, const Float4* blendSource = nullptr, bool resolvedSplit = false)
    {
        std::vector<std::byte> actual = kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
        if (resolvedSplit)
        {
            // The column takes the bytes imageOf has there, the left value's, so the comparisons below cover the other columns.
            const std::vector<std::byte> image = imageOf(format);
            REQUIRE(actual.size() == image.size());
            const size_t texelBytes = image.size() / kTexels;
            for (uint32_t row = 0; row < kEdge; ++row)
            {
                const size_t offset = (row * kEdge + kSplitColumn) * texelBytes;
                std::memcpy(actual.data() + offset, image.data() + offset, texelBytes);
            }
        }
        if (isUnorm16(traitsOf(format)))
        {
            checkUnorm16Bytes(actual, format, leftOf(format), rightOf(format), blendSource);
        }
        else if (blendSource != nullptr && traitsOf(format).encoding == Encoding::Srgb)
        {
            // Blending into an sRGB target decodes the destination, blends in linear space and encodes again. The
            // one-code threshold is the case's instrument, not a promise of the reference (chapter 15, "sRGB
            // formats"): it tells a blend on linear values from one on stored codes; the RGBA8Unorm_sRGB blend case
            // below covers precision. Adding the linear draw value in encoded space gives (179, 237, 255), missing
            // (210, 232, 250) by 31, 5 and 5 codes.
            const std::vector<std::byte> expected = imageOf(format);
            REQUIRE(actual.size() == expected.size());
            constexpr size_t kTexelBytes = 4;
            REQUIRE(expected.size() == kTexels * kTexelBytes);
            for (uint32_t texel = 0; texel < kTexels; ++texel)
            {
                const bool rightHalf = texel % kEdge >= kEdge / 2;
                for (size_t byte = 0; byte < kTexelBytes; ++byte)
                {
                    const size_t index = texel * kTexelBytes + byte;
                    const auto actualByte = std::to_integer<int>(actual[index]);
                    const auto expectedByte = std::to_integer<int>(expected[index]);
                    INFO(std::format("texel ({}, {}) byte {}: {}, expected {}", texel % kEdge, texel / kEdge, byte, actualByte, expectedByte));
                    if (rightHalf && byte < 3)
                    {
                        CHECK(std::abs(actualByte - expectedByte) <= 1);
                    }
                    else
                    {
                        CHECK(actualByte == expectedByte);
                    }
                }
            }
        }
        else
        {
            const std::vector<std::byte> expected = imageOf(format);
            CHECK(actual == expected);
        }
    }

    void checkUniformStored(test::GpuKit& kit, Texture texture, Format format, bool right)
    {
        const std::vector<std::byte> actual = kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
        if (isUnorm16(traitsOf(format)))
        {
            const Float4 value = right ? rightOf(format) : leftOf(format);
            checkUnorm16Bytes(actual, format, value, value);
        }
        else
        {
            const std::vector<std::byte> expected = uniformImageOf(format, right);
            CHECK(actual == expected);
        }
    }

    void storeTexels(test::GpuKit& kit, Format format, std::string_view stem)
    {
        const Oracle oracle(kit);
        const Pipeline pipeline = oracle.compute(entryOf(format, stem));
        const Texture texture = textureOf(kit.device, format, TextureUsage::Storage);
        const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage }), "view");
        CommandList list = kit.list(QueueType::Graphics, "test.formatStore");
        test::transition(list, texture, Layout::Undefined, Layout::ShaderWrite);
        list.setPipeline(pipeline);
        list.pushRoot(WriteRoot{ .view = static_cast<uint32_t>(view), .left = shaderValueOf(format, false), .right = shaderValueOf(format, true) });
        list.dispatch(1, 1, 1);
        test::transition(list, texture, Layout::ShaderWrite, Layout::CopySrc);
        kit.run(std::array{ list });
        checkStored(kit, texture, format);
    }

    // Chapter 15's classes, as the cases need them: a case iterates only the formats a class lets its capability apply
    // to, and skips only for what the device does not report.
    bool readThroughSampler(Format format)
    {
        return traitsOf(format).encoding != Encoding::Uint;
    }

    bool colorAttachmentClass(Format format)
    {
        return !traitsOf(format).block && traitsOf(format).encoding != Encoding::Depth;
    }

    bool resolveClass(Format format)
    {
        return colorAttachmentClass(format) && !isUint(format);
    }

    bool storageClass(Format format)
    {
        return colorAttachmentClass(format) && traitsOf(format).encoding != Encoding::Srgb;
    }

    std::vector<Format> formatsWhere(bool (*applies)(Format))
    {
        std::vector<Format> formats;
        std::ranges::copy_if(kFormats, std::back_inserter(formats), applies);
        return formats;
    }

    // A filtered case's guard: no format outside the class reports the capability on this device, so a format the class
    // includes and the filter leaves out fails here instead of vanishing. Checked once, at the first format iterated.
    void checkClassCovers(Device device, Format format, bool (*applies)(Format), bool FormatCapabilities::* capability, std::string_view name)
    {
        if (format != formatsWhere(applies).front())
        {
            return;
        }
        for (const Format outside : kFormats)
        {
            if (!applies(outside))
            {
                INFO(std::format("{} reports {} but its class is filtered out", traitsOf(outside).name, name));
                CHECK_FALSE(device.formatCapabilities(outside).*capability);
            }
        }
    }

    void requireReported(bool capability, Format format, std::string_view name)
    {
        if (!capability)
        {
            SKIP(std::format("the device does not report {} for {}", name, traitsOf(format).name));
        }
    }

    void skipPending(Format format)
    {
        if (const std::string_view pending = test::formatPending(format); !pending.empty())
        {
            SKIP(pending);
        }
    }
} // namespace

TEST_CASE("every format with a packed size round-trips its texels through buffer copies", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    if (format == Format::D32FloatS8)
    {
        SKIP("chapter 07 copies no format with a stencil component (VU-rojo-cmd-0041); D32FloatS8 depth is read by sampling");
    }
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).sampled, format, "sampled");
    const std::vector<std::byte> image = imageOf(format);
    const uint64_t rowBytes = rowBytesOf(format);
    const uint64_t rows = image.size() / rowBytes;
    constexpr uint32_t kPitch = 256;
    std::vector<std::byte> padded(kPitch * rows);
    for (uint64_t row = 0; row < rows; ++row)
    {
        std::memcpy(padded.data() + row * kPitch, image.data() + row * rowBytes, rowBytes);
    }
    const Buffer upload = kit.buffer(padded.size(), Memory::Upload, BufferUsage::None, padded);
    const Texture texture = textureOf(kit.device, format, TextureUsage::Sampled);
    CommandList list = kit.list(QueueType::Graphics, "test.formatCopy");
    test::transition(list, texture, Layout::Undefined, Layout::CopyDst);
    list.copyBufferToTexture(upload, BufferTextureLayout{ .rowPitch = kPitch }, texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } });
    test::transition(list, texture, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    const std::vector<std::byte> textureBytes = kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
    CHECK(textureBytes == image);
}

TEST_CASE("a block-compressed format round-trips two distinct block rows through pitched buffer copies", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere([](Format candidate) { return traitsOf(candidate).block; })));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).sampled, format, "sampled");

    std::vector<std::byte> image;
    appendBlock(image, format);
    const size_t rowBytes = image.size();
    appendBlock(image, format);
    // Flipping the last byte makes a second valid block: it changes texel indices in BC, ETC2 and EAC fixtures and the
    // high byte of alpha in ASTC void-extent fixtures.
    image.back() ^= std::byte{ 0xFF };

    // Use a pitch above the 256-byte minimum and non-zero filler so ignoring rowPitch reads wrong bytes.
    constexpr uint32_t kPitch = 512;
    std::vector<std::byte> padded = test::pattern(2 * kPitch, 17);
    std::memcpy(padded.data(), image.data(), rowBytes);
    std::memcpy(padded.data() + kPitch, image.data() + rowBytes, rowBytes);
    const Buffer upload = kit.buffer(padded.size(), Memory::Upload, BufferUsage::None, padded);
    const uint32_t blockEdge = blockEdgeOf(format);
    const TextureRegion region{ .extent = { blockEdge, 2 * blockEdge, 1 } };
    const Result<Texture> copyResult =
        kit.device.createTexture(TextureDesc{ .format = format, .extent = region.extent, .usage = TextureUsage::Sampled, .label = "test.blockRowsCopy" });
    REQUIRE(copyResult.has_value());
    const Texture copiedTexture = *copyResult;

    // Use a pitch above rowBytes and non-zero filler so ignoring bytesPerRow reads wrong bytes.
    const size_t initialPitch = 2 * rowBytes;
    std::vector<std::byte> initialBytes = test::pattern(initialPitch + rowBytes, 31);
    std::memcpy(initialBytes.data(), image.data(), rowBytes);
    std::memcpy(initialBytes.data() + initialPitch, image.data() + rowBytes, rowBytes);
    const Result<Texture> initialResult = kit.device.createTexture(
        TextureDesc{ .format = format, .extent = region.extent, .usage = TextureUsage::Sampled, .label = "test.blockRowsInitialData" },
        std::array{ TextureData{ initialBytes, initialPitch, 0 } }
    );
    REQUIRE(initialResult.has_value());
    const Texture initializedTexture = *initialResult;

    // Seed the readback buffer from the CPU so padding bytes stay untouched and a wrong pitch leaves filler at kPitch.
    const std::vector<std::byte> readbackFiller = test::pattern(2 * kPitch, 53);
    const Buffer readback = kit.buffer(readbackFiller.size(), Memory::Readback);
    std::memcpy(kit.device.cpuPointer(readback), readbackFiller.data(), readbackFiller.size());

    CommandList list = kit.list(QueueType::Graphics, "test.blockRowCopy");
    test::transition(list, copiedTexture, Layout::Undefined, Layout::CopyDst);
    test::transition(list, initializedTexture, Layout::ShaderRead, Layout::CopySrc);
    list.copyBufferToTexture(upload, BufferTextureLayout{ .rowPitch = kPitch }, copiedTexture, region);
    test::transition(list, copiedTexture, Layout::CopyDst, Layout::CopySrc);
    list.copyTextureToBuffer(copiedTexture, region, readback, BufferTextureLayout{ .rowPitch = kPitch });
    kit.run(std::array{ list });
    std::vector<std::byte> expectedReadback = readbackFiller;
    std::memcpy(expectedReadback.data(), image.data(), rowBytes);
    std::memcpy(expectedReadback.data() + kPitch, image.data() + rowBytes, rowBytes);
    const std::vector<std::byte> readbackBytes = kit.read(readback);
    CHECK(readbackBytes == expectedReadback);
    const std::vector<std::byte> copiedTextureBytes = kit.readTexture(copiedTexture, region, format);
    CHECK(copiedTextureBytes == image);
    const std::vector<std::byte> initializedTextureBytes = kit.readTexture(initializedTexture, region, format);
    CHECK(initializedTextureBytes == image);
}

TEST_CASE("a sampled format returns each texel through a nearest sampler", "[conformance]")
{
    test::requireGpu();
    // An unsigned-integer format is read with Load, never through a sampler (chapter 15).
    const Format format = GENERATE(from_range(formatsWhere(readThroughSampler)));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).sampled, format, "sampled");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format);
    const ViewIndex view = sampledView(kit.device, texture, format);
    const TexelSource source = isDepth(format) ? TexelSource::RenderPass : TexelSource::Upload;
    checkTexels(format, oracle.read("sampleTexelsMain", view, ReadRoot{ .sampler = oracle.sampler(SamplerFilter::Nearest) }, kTexels), source);
}

TEST_CASE("an unsigned-integer format returns each texel through Load of a sampled view", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(isUint)));
    CAPTURE(traitsOf(format).name);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).sampled, format, "sampled");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format);
    const ViewIndex view = sampledView(kit.device, texture, format);
    checkTexels(format, oracle.read("loadSampledTexelsUintMain", view, ReadRoot{}, kTexels));
}

TEST_CASE("a linearly filtered format returns the mean of the two texels a sample falls between", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(readThroughSampler)));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    checkClassCovers(kit.device, format, readThroughSampler, &FormatCapabilities::filterLinear, "filterLinear");
    requireReported(kit.device.formatCapabilities(format).filterLinear, format, "filterLinear");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format);
    const ViewIndex view = sampledView(kit.device, texture, format);
    // For 4x4 textures the centre lies halfway between columns 1 and 2 (rows 1 and 2 match). For two-block-wide ASTC
    // textures ({ 2 * edge, edge, 1 }), u = edge / (2 * edge) = 0.5 lies on the common edge between the two blocks.
    const uint32_t width = isAstc(format) ? 2 * blockEdgeOf(format) : kEdge;
    const ReadRoot root{ .sampler = oracle.sampler(SamplerFilter::Linear), .at = { static_cast<float>(width / 2) / static_cast<float>(width), 0.5f } };
    const std::string difference = mismatchMean(format, floatsOf(oracle.read("sampleAtMain", view, root, 1)[0]), leftOf(format), rightOf(format));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a storage-readable format loads each texel through rwTexture2D", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).storageRead, format, "storageRead");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format, TextureUsage::Storage);
    const ViewIndex view = test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage }), "view");
    CommandList list = kit.list(QueueType::Graphics, "test.formatToStorage");
    test::transition(list, texture, Layout::ShaderRead, Layout::ShaderWrite);
    kit.run(std::array{ list });
    checkTexels(format, oracle.read(entryOf(format, "loadTexels"), view, ReadRoot{}, kTexels));
}

TEST_CASE("a storage-readable and -writable format stores each texel through rwTexture2D", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    requireReported(capabilities.storageWrite, format, "storageWrite");
    requireReported(capabilities.storageRead, format, "storageRead");
    storeTexels(kit, format, "storeTexels");
}

TEST_CASE("a format with storage writes but no storage reads stores each texel through wTexture2D", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    requireReported(capabilities.storageWrite, format, "storageWrite");
    if (capabilities.storageRead)
    {
        SKIP(std::format("{} is read and written through rwTexture2D", traitsOf(format).name));
    }
    // Chapter 15: a format whose storage writes are not matched by reads is written through the write-only accessors.
    storeTexels(kit, format, "writeTexels");
}

TEST_CASE("a color-attachment format keeps the clear color and stores a drawn color", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).colorAttachment, format, "colorAttachment");
    const Oracle oracle(kit);
    const Texture target = textureOf(kit.device, format, TextureUsage::RenderTarget);
    CommandList list = kit.list(QueueType::Graphics, "test.formatColor");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    recordColorPass(list, format, target, oracle.color(format), shaderValueOf(format, true));
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    checkStored(kit, target, format);
}

TEST_CASE("an R32Uint target keeps the identity each fragment writes beside its integer clear", "[conformance]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Oracle oracle(kit);
    const std::array targets{ ColorTarget{ .format = Format::R32Uint } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { oracle.drawLibrary, "fullscreenVertexMain" },
                                  .fragment = { oracle.library, "identityFragmentMain" },
                                  .colors = targets,
                                  .label = "test.formatIdentity" }
        ),
        "pipeline"
    );
    const Texture target = textureOf(kit.device, Format::R32Uint, TextureUsage::RenderTarget);
    // Identities above 2^24, which no float holds, and a clear at VU-rojo-cmd-0075's bound.
    constexpr uint32_t kBase = 0xFFFF'0000u;
    constexpr uint32_t kNothing = 16'777'216;
    CommandList list = kit.list(QueueType::Graphics, "test.formatIdentity");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store, .clearUint = { kNothing, 0, 0, 0 } } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kWhole, .label = "test.formatIdentityPass" });
    list.setPipeline(pipeline);
    list.setViewport(viewportAt());
    list.setScissor(kRightHalf);
    list.pushRoot(Texel{ kBase, 0, 0, 0 });
    list.draw(3);
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    std::vector<std::byte> expected;
    for (uint32_t texel = 0; texel < kTexels; ++texel)
    {
        append(expected, texel % kEdge < kEdge / 2 ? kNothing : kBase + texel);
    }
    const std::vector<std::byte> targetBytes = kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::R32Uint);
    CHECK(targetBytes == expected);
}

TEST_CASE("clearTexture writes a color-attachment format's clear exactly through its load actions", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(colorAttachmentClass)));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    checkClassCovers(kit.device, format, colorAttachmentClass, &FormatCapabilities::colorAttachment, "colorAttachment");
    requireReported(kit.device.formatCapabilities(format).colorAttachment, format, "colorAttachment");
    const Texture target = textureOf(kit.device, format, TextureUsage::RenderTarget);
    // The left value, whose 32-bit unsigned channels reach VU-rojo-cmd-0075's bound of 16,777,216.
    ClearValue value;
    if (isUint(format))
    {
        const Texel clear = leftUintOf(format);
        value.colorUint = { clear[0], clear[1], clear[2], clear[3] };
    }
    else
    {
        const Float4 clear = visibleOf(format, leftOf(format));
        value.color = { clear[0], clear[1], clear[2], clear[3] };
    }
    CommandList list = kit.list(QueueType::Graphics, "test.formatClearTarget");
    test::transition(list, target, Layout::Undefined, Layout::CopyDst);
    list.clearTexture(target, {}, value);
    test::transition(list, target, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    checkUniformStored(kit, target, format, false);
}

TEST_CASE("clearTexture writes a storage-only format's clear exactly through its storage view", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(storageClass)));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    checkClassCovers(kit.device, format, storageClass, &FormatCapabilities::storageWrite, "storageWrite");
    requireReported(kit.device.formatCapabilities(format).storageWrite, format, "storageWrite");
    const Texture texture = textureOf(kit.device, format, TextureUsage::Storage);
    // An unsigned format takes the right value, which a storage clear writes in full: 0xFFFFFFFF in a 32-bit channel.
    ClearValue value;
    if (isUint(format))
    {
        const Texel clear = rightUintOf(format);
        value.colorUint = { clear[0], clear[1], clear[2], clear[3] };
    }
    else
    {
        const Float4 clear = visibleOf(format, rightOf(format));
        value.color = { clear[0], clear[1], clear[2], clear[3] };
    }
    CommandList list = kit.list(QueueType::Graphics, "test.formatClearStorage");
    test::transition(list, texture, Layout::Undefined, Layout::CopyDst);
    list.clearTexture(texture, {}, value);
    test::transition(list, texture, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });
    checkUniformStored(kit, texture, format, true);
}

TEST_CASE("a blendable format adds a drawn color to the cleared destination", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).blend, format, "blend");
    const Oracle oracle(kit);
    const BlendState add{ .enable = true, .dstColor = BlendFactor::One, .dstAlpha = BlendFactor::One };
    const Texture target = textureOf(kit.device, format, TextureUsage::RenderTarget);
    CommandList list = kit.list(QueueType::Graphics, "test.formatBlend");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    // The draw adds the right value less the left one, in the space blending works in, to the cleared left value.
    const Float4 added = difference(visibleOf(format, rightOf(format)), visibleOf(format, leftOf(format)));
    recordColorPass(list, format, target, oracle.color(format, 1, add), bitsOf(added));
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    checkStored(kit, target, format, &added);
}

// Checks RGBA8Unorm_sRGB blending over four destinations (bright and dark, under One/One and SrcAlpha/OneMinusSrcAlpha at
// 0.5, where alpha uses Zero/One to keep the destination code) so a blend on stored codes and one rounded to 8-bit
// linear space each miss by at least five codes. As in `checkStored`, the one-code threshold is the case's instrument,
// not a promise of the reference (chapter 15, "sRGB formats").
TEST_CASE("blending into RGBA8Unorm_sRGB separates linear blending from stored-code and 8-bit linear blends", "[conformance]")
{
    test::requireGpu();
    constexpr Format kFormat = Format::RGBA8Unorm_sRGB;
    CAPTURE(traitsOf(kFormat).name);
    skipPending(kFormat);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(kFormat).blend, kFormat, "blend");
    const Oracle oracle(kit);

    struct Case
    {
        bool alpha;
        bool checkPrecision; // false: bright/middle inputs catch a stored-code blend; true: dark inputs catch 8-bit linear.
        std::array<uint8_t, 4> dst;
        std::array<uint8_t, 3> targetOrSrc; // Target code for One/One; source code for alpha 0.5.
        uint8_t srcAlphaCode;               // One/One alpha added to dst[3]; unused for alpha 0.5 (which keeps dst[3]).
    };
    constexpr std::array<Case, kEdge> kCases{ {
        { false, false, { 16, 40, 56, 84 }, { 210, 180, 140 }, 84 },
        { false, true, { 6, 5, 7, 40 }, { 7, 6, 8 }, 50 },
        { true, false, { 240, 200, 30, 84 }, { 0, 16, 180 }, 0 },
        { true, true, { 4, 4, 6, 170 }, { 10, 8, 10 }, 0 },
    } };

    const auto roundCode = [](double value) { return static_cast<int>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0)); };
    const auto quantize8 = [](double value) { return std::round(std::clamp(value, 0.0, 1.0) * 255.0) / 255.0; };
    const auto srgbCode = [](double linear) { return 255.0 * encodeSrgb(std::clamp(linear, 0.0, 1.0)); };

    // Build source colors, expected codes and verify in double precision that inputs avoid ties and separate both faults.
    std::array<Float4, kEdge> sources{};
    std::array<std::array<int, 4>, kEdge> expected{};
    for (size_t column = 0; column < kEdge; ++column)
    {
        const Case& c = kCases[column];
        const double dstAlpha = c.dst[3] / 255.0;
        const double srcAlpha = c.alpha ? 0.5 : c.srcAlphaCode / 255.0;
        const double exactAlpha = 255.0 * (c.alpha ? dstAlpha : dstAlpha + srcAlpha);
        expected[column][3] = static_cast<int>(std::lround(exactAlpha));
        sources[column][3] = static_cast<float>(srcAlpha);
        REQUIRE(std::fabs(exactAlpha - expected[column][3]) <= 0.3);
        for (size_t ch = 0; ch < 3; ++ch)
        {
            const double dstLin = linearOfCode(c.dst[ch]);
            const double dstStored = c.dst[ch] / 255.0;
            const double srcLin = c.alpha ? linearOfCode(c.targetOrSrc[ch]) : linearOfCode(c.targetOrSrc[ch]) - dstLin;
            const double exactLin = c.alpha ? 0.5 * srcLin + 0.5 * dstLin : dstLin + srcLin;
            const double exactCode = srgbCode(exactLin);
            const int exp = static_cast<int>(std::lround(exactCode));
            sources[column][ch] = static_cast<float>(srcLin);
            expected[column][ch] = exp;
            REQUIRE(std::fabs(exactCode - exp) <= 0.3);
            if (!c.checkPrecision)
            {
                const double storedVal = c.alpha ? 0.5 * srcLin + 0.5 * dstStored : dstStored + srcLin;
                REQUIRE(std::abs(roundCode(storedVal) - exp) >= 5);
                REQUIRE(std::abs(roundCode(encodeSrgb(std::clamp(storedVal, 0.0, 1.0))) - exp) >= 5);
            }
            else
            {
                const int sumQuantized = roundCode(encodeSrgb(quantize8(exactLin)));
                REQUIRE(std::abs(sumQuantized - exp) >= 5);
                if (!c.alpha)
                {
                    // Under alpha 0.5, rounding dst alone loses at most 0.25 * 12.92 = 3.23 codes; One/One catches it too.
                    const int dstQuantized = roundCode(encodeSrgb(std::clamp(quantize8(dstLin) + srcLin, 0.0, 1.0)));
                    REQUIRE(std::abs(dstQuantized - exp) >= 5);
                }
            }
        }
    }

    // Seed exact destination bytes via copyBufferToTexture so each column begins at its exact code.
    constexpr uint32_t kPitch = 256;
    std::vector<std::byte> padded(kPitch * kEdge, std::byte{ 0 });
    for (uint32_t row = 0; row < kEdge; ++row)
    {
        for (uint32_t column = 0; column < kEdge; ++column)
        {
            std::memcpy(padded.data() + row * kPitch + column * 4, kCases[column].dst.data(), 4);
        }
    }
    const Buffer upload = kit.buffer(padded.size(), Memory::Upload, BufferUsage::None, padded);
    const Texture target = textureOf(kit.device, kFormat, TextureUsage::RenderTarget);
    const BlendState add{ .enable = true, .dstColor = BlendFactor::One, .dstAlpha = BlendFactor::One };
    const BlendState over{
        .enable = true,
        .srcColor = BlendFactor::SrcAlpha,
        .dstColor = BlendFactor::OneMinusSrcAlpha,
        .srcAlpha = BlendFactor::Zero,
        .dstAlpha = BlendFactor::One,
    };
    const Pipeline addPipeline = oracle.color(kFormat, 1, add);
    const Pipeline overPipeline = oracle.color(kFormat, 1, over);

    CommandList list = kit.list(QueueType::Graphics, "test.srgbBlendRounding");
    test::transition(list, target, Layout::Undefined, Layout::CopyDst);
    list.copyBufferToTexture(upload, BufferTextureLayout{ .rowPitch = kPitch }, target, TextureRegion{ .extent = { kEdge, kEdge, 1 } });
    test::transition(list, target, Layout::CopyDst, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Load, .store = StoreOp::Store } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kWhole, .label = "test.srgbBlendRoundingPass" });
    for (uint32_t column = 0; column < kEdge; ++column)
    {
        list.setPipeline(kCases[column].alpha ? overPipeline : addPipeline);
        list.setViewport(viewportAt());
        list.setScissor(Rect2D{ column, 0, 1, kEdge });
        list.pushRoot(bitsOf(sources[column]));
        list.draw(3);
    }
    list.endRenderPass();
    test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<std::byte> actual = kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, kFormat);
    constexpr size_t kTexelBytes = 4;
    REQUIRE(actual.size() == kTexels * kTexelBytes);
    for (uint32_t row = 0; row < kEdge; ++row)
    {
        for (uint32_t column = 0; column < kEdge; ++column)
        {
            for (size_t byte = 0; byte < kTexelBytes; ++byte)
            {
                const int actualByte = std::to_integer<int>(actual[(row * kEdge + column) * kTexelBytes + byte]);
                const int expectedByte = expected[column][byte];
                INFO(std::format("texel ({}, {}) byte {}: {}, expected {}", column, row, byte, actualByte, expectedByte));
                if (byte < 3)
                {
                    CHECK(std::abs(actualByte - expectedByte) <= 1);
                }
                else
                {
                    CHECK(actualByte == expectedByte);
                }
            }
        }
    }
}

// A split pass resolves kSplitColumn to the mean of its samples, so a resolve that takes one sample fails there. Each
// side's share of a texel is counted, not assumed: from the samples themselves, or, for a format that cannot be sampled,
// from an RGBA8Unorm target of the same sample count drawn by the same split, which assumes one sample pattern per count
// on a device. The verdict is on the bytes the resolve target holds. A row whose samples are all one side holds that
// side's value; a count at which no row holds both sides skips. A unorm mean is the nearest code, either one at a tie.
// Every float side is a multiple of 1/4, and every float format here holds their mean at any such share exactly. A device
// without `Capabilities::linearSrgbResolve` may average an sRGB format's stored codes instead of linear values. For an
// sRGB color channel, `isLinearMeanCode`'s `kSrgbMeanBound` allowance is the case's instrument, not a promise of the
// reference (chapter 07, "ColorAttachment").
TEST_CASE("a resolvable format receives the mean of a multisampled pass's samples", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(resolveClass)));
    const uint32_t samples = GENERATE(2u, 4u, 8u);
    CAPTURE(traitsOf(format).name, samples);
    skipPending(format);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    checkClassCovers(kit.device, format, resolveClass, &FormatCapabilities::resolve, "resolve");
    requireReported(capabilities.resolve, format, "resolve");
    requireReported((capabilities.sampleCounts & samples) != 0, format, std::format("{} samples", samples));
    // The format whose samples show where they fall: `format`, or RGBA8Unorm where `format` cannot be sampled.
    const Format counted = capabilities.sampled ? format : Format::RGBA8Unorm;
    const FormatCapabilities counting = kit.device.formatCapabilities(counted);
    requireReported(counting.sampled, counted, "sampled");
    requireReported((counting.sampleCounts & samples) != 0, counted, std::format("{} samples", samples));
    const Oracle oracle(kit);
    constexpr TextureUsage kReadTarget = TextureUsage::Sampled | TextureUsage::RenderTarget;
    const Texture target = textureOf(kit.device, format, capabilities.sampled ? kReadTarget : TextureUsage::RenderTarget, samples);
    const Texture counter = capabilities.sampled ? target : textureOf(kit.device, counted, kReadTarget, samples);
    const Texture resolve = textureOf(kit.device, format, TextureUsage::RenderTarget);
    CommandList list = kit.list(QueueType::Graphics, "test.formatResolve");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
    recordColorPass(list, format, target, oracle.color(format, samples), shaderValueOf(format, true), resolve, true);
    if (!capabilities.sampled)
    {
        test::transition(list, counter, Layout::Undefined, Layout::ColorAttachment);
        recordColorPass(list, counted, counter, oracle.color(counted, samples), shaderValueOf(counted, true), {}, true);
    }
    test::transition(list, counter, Layout::ColorAttachment, Layout::ShaderRead);
    test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    const ViewIndex samplesView = sampledView(kit.device, counter, counted);
    const std::vector<Texel> values = oracle.read(samplesEntryOf(counted), samplesView, ReadRoot{ .samples = samples }, kTexels * kMaxSamples);
    const std::vector<Texel> read = samplesOf(values, samples);
    const std::array<uint32_t, kEdge> drawn = checkSplitTexels(counted, read, samples, false);
    if (traitsOf(counted).channels < 3)
    {
        const std::vector<Texel> fourValues = oracle.read(entryOf(counted, "readSamples"), samplesView, ReadRoot{ .samples = samples }, kTexels * kMaxSamples);
        CHECK(checkSplitTexels(counted, samplesOf(fourValues, samples), samples, false) == drawn);
    }
    checkStored(kit, resolve, format, nullptr, true);

    const std::vector<std::byte> stored = kit.readTexture(resolve, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
    const size_t texelBytes = stored.size() / kTexels;
    // Columns 0 and kEdge - 1 hold the left and the right value as the target stores them.
    const auto texelAt = [&](uint32_t column, uint32_t row) {
        return std::span<const std::byte>(stored).subspan((row * kEdge + column) * texelBytes, texelBytes);
    };
    const Traits traits = traitsOf(format);
    const bool normalized = traits.maxCode[0] != 0;
    const bool srgb = traits.encoding == Encoding::Srgb;
    const bool linearPromised = kit.device.capabilities().linearSrgbResolve;
    uint32_t mixedRows = 0;
    for (uint32_t row = 0; row < kEdge; ++row)
    {
        const uint32_t rights = drawn[row];
        const std::span<const std::byte> actual = texelAt(kSplitColumn, row);
        INFO(std::format("texel ({}, {}), {} of {} samples drawn", kSplitColumn, row, rights, samples));
        if (rights == 0 || rights == samples)
        {
            CHECK(std::ranges::equal(actual, texelAt(rights == 0 ? 0 : kEdge - 1, row)));
            continue;
        }
        ++mixedRows;
        // A normalized format: the sums of the samples' codes, and the means of their decoded values for sRGB. A
        // floating-point one: the bytes of the mean.
        std::array<uint64_t, 4> sums{};
        std::array<double, 4> linear{};
        std::vector<std::byte> mean;
        std::string report;
        if (normalized)
        {
            for (uint32_t sample = 0; sample < samples; ++sample)
            {
                const std::array<uint32_t, 4> codes = capabilities.sampled ? codesRead(format, floatsOf(read[(row * kEdge + kSplitColumn) * samples + sample]))
                                                                           : codesIn(format, texelAt(sample < rights ? kEdge - 1 : 0, row));
                for (size_t channel = 0; channel < traits.channels; ++channel)
                {
                    sums[channel] += codes[channel];
                    linear[channel] += srgbColor(traits, channel) ? linearOfCode(codes[channel]) / samples : 0.0;
                }
            }
            const std::array<uint32_t, 4> codes = codesIn(format, actual);
            std::array<double, 4> result{};
            std::array<double, 4> ofCodes{};
            std::array<double, 4> ofLinear{};
            for (size_t channel = 0; channel < traits.channels; ++channel)
            {
                result[channel] = codes[channel];
                ofCodes[channel] = static_cast<double>(sums[channel]) / samples;
                ofLinear[channel] = srgbColor(traits, channel) ? 255.0 * encodeSrgb(linear[channel]) : ofCodes[channel];
            }
            report = std::format("codes {}, mean of the stored codes {}", textOf(result), textOf(ofCodes));
            if (srgb)
            {
                report += std::format(", linear mean {}", textOf(ofLinear));
            }
        }
        else
        {
            const float share = static_cast<float>(rights) / static_cast<float>(samples);
            appendTexel(mean, format, meanOf(leftOf(format), rightOf(format), share));
        }
        const auto accepts = [&](std::span<const std::byte> texel) {
            if (!normalized)
            {
                return std::ranges::equal(texel, mean);
            }
            const std::array<uint32_t, 4> codes = codesIn(format, texel);
            bool ofCodes = true;
            bool ofLinear = true;
            for (size_t channel = 0; channel < traits.channels; ++channel)
            {
                const bool nearest = isMeanCode(codes[channel], sums[channel], samples);
                ofCodes = ofCodes && nearest;
                ofLinear = ofLinear && (srgbColor(traits, channel) ? isLinearMeanCode(codes[channel], linear[channel]) : nearest);
            }
            return srgb ? ofLinear || (!linearPromised && ofCodes) : ofCodes;
        };
        INFO(report);
        CHECK(accepts(actual));
        // Either side's stored value fails the same rule, so no resolve that takes one sample passes it.
        CHECK_FALSE(accepts(texelAt(0, row)));
        CHECK_FALSE(accepts(texelAt(kEdge - 1, row)));
    }
    if (mixedRows == 0)
    {
        SKIP(std::format("no row of {} holds both sides among its {} samples, so no mean was checked", traits.name, samples));
    }
}

// The drawn half of a color format begins inside kSplitColumn, so its texels hold both values among their samples and a
// read that ignores the sample index fails; a depth format's pass covers whole texels.
TEST_CASE("each reported sample count of a format holds the clear and the drawn value, read sample by sample", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    const uint32_t samples = GENERATE(2u, 4u, 8u);
    CAPTURE(traitsOf(format).name, samples);
    skipPending(format);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    // A count of 1 is the single-sample attachment the color and depth cases render to.
    requireReported((capabilities.sampleCounts & samples) != 0, format, std::format("{} samples", samples));
    requireReported(capabilities.colorAttachment || capabilities.depthAttachment, format, "an attachment");
    // The samples are read through a sampled view.
    requireReported(capabilities.sampled, format, "sampled");
    const Oracle oracle(kit);
    CommandList list = kit.list(QueueType::Graphics, "test.formatSamples");
    Texture target;
    if (isDepth(format))
    {
        target = textureOf(kit.device, format, TextureUsage::Sampled | TextureUsage::DepthStencil, samples);
        test::transition(list, target, Layout::Undefined, Layout::DepthStencilWrite);
        recordDepthPass(list, format, target, oracle.depth(format, samples));
        test::transition(list, target, Layout::DepthStencilWrite, Layout::DepthStencilRead);
    }
    else
    {
        target = textureOf(kit.device, format, TextureUsage::Sampled | TextureUsage::RenderTarget, samples);
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        recordColorPass(list, format, target, oracle.color(format, samples), shaderValueOf(format, true), {}, true);
        test::transition(list, target, Layout::ColorAttachment, Layout::ShaderRead);
    }
    kit.run(std::array{ list });
    const ViewIndex view = sampledView(kit.device, target, format);
    // Read through `rojoRHI::readSample` at the format's own width, so the one- and two-channel formats read one- and
    // two-component elements back, then through the four-component entry so a color format's missing channels are
    // checked too.
    const std::vector<Texel> values = oracle.read(samplesEntryOf(format), view, ReadRoot{ .samples = samples }, kTexels * kMaxSamples);
    const std::vector<Texel> read = samplesOf(values, samples);
    if (isDepth(format))
    {
        checkTexels(format, read, TexelSource::RenderPass, samples);
    }
    else
    {
        checkSplitTexels(format, read, samples);
    }
    if (traitsOf(format).channels < 3)
    {
        const std::vector<Texel> fourValues = oracle.read(entryOf(format, "readSamples"), view, ReadRoot{ .samples = samples }, kTexels * kMaxSamples);
        const std::vector<Texel> fourRead = samplesOf(fourValues, samples);
        if (isDepth(format))
        {
            checkTexels(format, fourRead, TexelSource::RenderPass, samples);
        }
        else
        {
            checkSplitTexels(format, fourRead, samples);
        }
    }
}

TEST_CASE("readSample reads the layer and the sample it names from a multisample array", "[conformance]")
{
    test::requireGpu();
    constexpr Format kFormat = Format::RGBA8Unorm;
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(kFormat);
    const uint32_t samples = capabilities.sampleCounts & ~1u & (0u - (capabilities.sampleCounts & ~1u));
    requireReported(samples != 0, kFormat, "a sample count above 1");
    CAPTURE(samples);
    const Oracle oracle(kit);
    const Result<Texture> created = kit.device.createTexture(
        TextureDesc{ .type = TextureType::Tex2DArray,
                     .format = kFormat,
                     .extent = { kEdge, kEdge, 1 },
                     .layers = 3,
                     .samples = samples,
                     .usage = TextureUsage::Sampled | TextureUsage::RenderTarget,
                     .label = "test.formatLayers" }
    );
    REQUIRE(created);
    const Texture target = *created;
    CommandList list = kit.list(QueueType::Graphics, "test.formatLayers");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    // Layers 0 and 2 hold the right value everywhere, so a read of either fails at column 0, which layer 1 keeps left.
    const Float4 right = visibleOf(kFormat, rightOf(kFormat));
    for (const uint32_t layer : { 0u, 2u })
    {
        const std::array colors{ ColorAttachment{
            .texture = target, .layer = layer, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = { right[0], right[1], right[2], right[3] } } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kWhole, .label = "test.formatLayer" });
        list.endRenderPass();
    }
    recordColorPass(list, kFormat, target, oracle.color(kFormat, samples), shaderValueOf(kFormat, true), {}, true, 1);
    test::transition(list, target, Layout::ColorAttachment, Layout::ShaderRead);
    kit.run(std::array{ list });
    const ViewIndex view = test::requireCreated(kit.device.createView(target, TextureViewDesc{ .type = TextureType::Tex2DArray }), "view");
    const std::vector<Texel> values = oracle.read("readLayerSamplesMain", view, ReadRoot{ .samples = samples, .layer = 1 }, kTexels * kMaxSamples);
    checkSplitTexels(kFormat, samplesOf(values, samples), samples);
}

TEST_CASE("a depth format keeps a cleared and a drawn depth for copies and sampling", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    requireReported(capabilities.depthAttachment, format, "depthAttachment");
    // The depth is read back through a sampled view, and through a copy where chapter 07 allows one.
    requireReported(capabilities.sampled, format, "sampled");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format);
    // Chapter 07 copies no format with a stencil component, so D32FloatS8's depth is read by sampling alone.
    if (format != Format::D32FloatS8)
    {
        CommandList list = kit.list(QueueType::Graphics, "test.formatToCopy");
        test::transition(list, texture, Layout::DepthStencilRead, Layout::CopySrc);
        kit.run(std::array{ list });
        checkStored(kit, texture, format);
        CommandList back = kit.list(QueueType::Graphics, "test.formatToRead");
        test::transition(back, texture, Layout::CopySrc, Layout::DepthStencilRead);
        kit.run(std::array{ back });
    }
    const ViewIndex view = sampledView(kit.device, texture, format);
    checkTexels(format, oracle.read("sampleTexelsMain", view, ReadRoot{ .sampler = oracle.sampler(SamplerFilter::Nearest) }, kTexels), TexelSource::RenderPass);
}

TEST_CASE("ASTC 5x5, 6x6 and 8x8, ETC2 and EAC preserve distinct blocks at non-multiple extents across copies, mips and sampling", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(
        Format::ASTC5x5Unorm,
        Format::ASTC5x5Unorm_sRGB,
        Format::ASTC6x6Unorm,
        Format::ASTC6x6Unorm_sRGB,
        Format::ASTC8x8Unorm,
        Format::ASTC8x8Unorm_sRGB,
        Format::ETC2RGB8Unorm,
        Format::ETC2RGBA8Unorm,
        Format::EACR11Unorm,
        Format::EACRG11Unorm
    );
    CAPTURE(traitsOf(format).name);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).sampled, format, "sampled");
    const Oracle oracle(kit);
    const uint32_t sampler = oracle.sampler(SamplerFilter::Nearest);
    const uint32_t edge = blockEdgeOf(format);
    const uint32_t blockBytes = (format == Format::ETC2RGB8Unorm || format == Format::EACR11Unorm) ? 8u : 16u;
    constexpr uint32_t kWidth = 19;
    constexpr uint32_t kHeight = 17;
    constexpr uint32_t kMips = 3;
    const auto divCeil = [](uint32_t value, uint32_t divisor) { return (value + divisor - 1) / divisor; };
    const auto alignUp = [](uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; };
    const auto mipDim = [](uint32_t base, uint32_t mip) { return std::max(base >> mip, 1u); };
    // Encodes a distinct constant-color block for each id in [0, 31], using values the format holds without clamping.
    const auto encodeBlock = [](Format fmt, uint32_t id, std::vector<std::byte>& out) -> Float4 {
        if (isAstc(fmt))
        {
            const std::array<uint8_t, 4> c{
                static_cast<uint8_t>(19 + id * 10),
                static_cast<uint8_t>(41 + id * 9),
                static_cast<uint8_t>(73 + id * 7),
                static_cast<uint8_t>(101 + id * 6),
            };
            append(out, makeAstcVoidExtent(c[0], c[1], c[2], c[3]));
            return {
                static_cast<float>(c[0]) / 255.0f, static_cast<float>(c[1]) / 255.0f, static_cast<float>(c[2]) / 255.0f, static_cast<float>(c[3]) / 255.0f
            };
        }
        if (fmt == Format::ETC2RGB8Unorm || fmt == Format::ETC2RGBA8Unorm)
        {
            // (r4, g4) uniquely identifies id in [0, 31]; every 4-bit value stays <= 14 so base + 2 never clamps.
            const auto r4 = static_cast<uint8_t>(id % 8);
            const auto g4 = static_cast<uint8_t>((id / 8) * 3 + 1);
            const auto b4 = static_cast<uint8_t>((id * 3 + 2) % 15);
            uint8_t alpha = 255;
            if (fmt == Format::ETC2RGBA8Unorm)
            {
                alpha = static_cast<uint8_t>(25 + id * 7);
                append(out, makeEacBlock(alpha));
            }
            append(out, makeEtc2Rgb(r4, g4, b4, r4, g4, b4));
            return { static_cast<float>(r4 * 17 + 2) / 255.0f,
                     static_cast<float>(g4 * 17 + 2) / 255.0f,
                     static_cast<float>(b4 * 17 + 2) / 255.0f,
                     static_cast<float>(alpha) / 255.0f };
        }
        const auto rBase = static_cast<uint8_t>(11 + id * 7);
        append(out, makeEacBlock(rBase));
        if (fmt == Format::EACRG11Unorm)
        {
            const auto gBase = static_cast<uint8_t>(233 - id * 6);
            append(out, makeEacBlock(gBase));
            return { static_cast<float>(rBase * 8 + 4) / 2047.0f, static_cast<float>(gBase * 8 + 4) / 2047.0f, 0.0f, 1.0f };
        }
        return { static_cast<float>(rBase * 8 + 4) / 2047.0f, 0.0f, 0.0f, 1.0f };
    };

    // Build distinct constant-color blocks for every block position of all three mips (19x17, 9x8, 4x4).
    std::array<std::vector<std::byte>, kMips> mipBytes;
    std::array<std::vector<Float4>, kMips> mipColors;
    std::array<std::vector<std::byte>, kMips> initialStorage;
    std::array<TextureData, kMips> initialData;
    uint32_t nextId = 0;
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        const uint32_t bw = divCeil(mipDim(kWidth, mip), edge);
        const uint32_t bh = divCeil(mipDim(kHeight, mip), edge);
        const uint64_t tightRow = uint64_t{ bw } * blockBytes;
        const uint64_t paddedRow = tightRow + blockBytes;
        mipBytes[mip].reserve(tightRow * bh);
        initialStorage[mip].assign(paddedRow * bh, std::byte{ 0 });
        for (uint32_t by = 0; by < bh; ++by)
        {
            for (uint32_t bx = 0; bx < bw; ++bx)
            {
                const size_t offset = mipBytes[mip].size();
                mipColors[mip].push_back(encodeBlock(format, nextId++, mipBytes[mip]));
                std::memcpy(initialStorage[mip].data() + by * paddedRow + bx * blockBytes, mipBytes[mip].data() + offset, blockBytes);
            }
        }
        initialData[mip] = TextureData{ .bytes = initialStorage[mip], .bytesPerRow = paddedRow };
    }

    const TextureDesc desc{ .format = format, .extent = { kWidth, kHeight, 1 }, .mips = kMips, .usage = TextureUsage::Sampled, .label = "test.blockNonMul" };
    const Texture initialized = test::requireCreated(kit.device.createTexture(desc, initialData), "initialized");
    const Texture copied = test::requireCreated(kit.device.createTexture(desc), "copied");
    const Texture destination = test::requireCreated(kit.device.createTexture(desc), "destination");
    const Texture aligned = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = format,
                         .extent = { divCeil(kWidth, edge) * edge, divCeil(kHeight, edge) * edge, 1 },
                         .usage = TextureUsage::Sampled,
                         .label = "test.blockAligned" }
        ),
        "aligned"
    );
    const Texture roundTripped = test::requireCreated(
        kit.device.createTexture(
            TextureDesc{ .format = format, .extent = { kWidth, kHeight, 1 }, .usage = TextureUsage::Sampled, .label = "test.blockRoundTrip" }
        ),
        "roundTripped"
    );

    constexpr uint32_t kPitch = 256;
    std::array<uint64_t, kMips> mipOffsets{};
    uint64_t uploadSize = 512;
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        uploadSize = alignUp(uploadSize, 512);
        mipOffsets[mip] = uploadSize;
        uploadSize += uint64_t{ divCeil(mipDim(kHeight, mip), edge) } * kPitch;
    }
    std::vector<std::byte> uploadBytes(uploadSize, std::byte{ 0 });
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        const uint32_t bw = divCeil(mipDim(kWidth, mip), edge);
        const uint32_t bh = divCeil(mipDim(kHeight, mip), edge);
        const uint64_t tightRow = uint64_t{ bw } * blockBytes;
        for (uint32_t by = 0; by < bh; ++by)
        {
            std::memcpy(uploadBytes.data() + mipOffsets[mip] + by * kPitch, mipBytes[mip].data() + by * tightRow, tightRow);
        }
    }
    const Buffer upload = kit.buffer(uploadSize, Memory::Upload, BufferUsage::None, uploadBytes);

    CommandList list = kit.list(QueueType::Graphics, "test.blockCopies");
    test::transition(list, initialized, Layout::ShaderRead, Layout::CopySrc);
    test::transition(list, copied, Layout::Undefined, Layout::CopyDst);
    test::transition(list, destination, Layout::Undefined, Layout::CopyDst);
    test::transition(list, aligned, Layout::Undefined, Layout::CopyDst);
    test::transition(list, roundTripped, Layout::Undefined, Layout::CopyDst);
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        list.copyBufferToTexture(
            upload,
            BufferTextureLayout{ .offset = mipOffsets[mip], .rowPitch = kPitch },
            copied,
            TextureRegion{ .mip = mip, .extent = { mipDim(kWidth, mip), mipDim(kHeight, mip), 1 } }
        );
    }
    test::transition(list, copied, Layout::CopyDst, Layout::CopySrc);
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        const TextureRegion region{ .mip = mip, .extent = { mipDim(kWidth, mip), mipDim(kHeight, mip), 1 } };
        list.copyTexture(copied, region, destination, region);
    }
    list.copyTexture(
        copied,
        TextureRegion{ .extent = { kWidth, kHeight, 1 } },
        aligned,
        TextureRegion{ .extent = { divCeil(kWidth, edge) * edge, divCeil(kHeight, edge) * edge, 1 } }
    );
    test::transition(list, aligned, Layout::CopyDst, Layout::CopySrc);
    list.copyTexture(
        aligned,
        TextureRegion{ .extent = { divCeil(kWidth, edge) * edge, divCeil(kHeight, edge) * edge, 1 } },
        roundTripped,
        TextureRegion{ .extent = { kWidth, kHeight, 1 } }
    );
    test::transition(list, destination, Layout::CopyDst, Layout::CopyDst);
    // Clamp the destination block to mip 0 so ASTC 8x8's block (2, 1) stops at width 19 instead of 24.
    const uint32_t movedW = std::min(edge, kWidth - 2 * edge);
    const uint32_t movedH = std::min(edge, kHeight - edge);
    list.copyTexture(
        aligned,
        TextureRegion{ .offset = { edge, edge, 0 }, .extent = { edge, edge, 1 } },
        destination,
        TextureRegion{ .offset = { 2 * edge, edge, 0 }, .extent = { movedW, movedH, 1 } }
    );
    test::transition(list, destination, Layout::CopyDst, Layout::CopySrc);
    test::transition(list, roundTripped, Layout::CopyDst, Layout::CopySrc);
    kit.run(std::array{ list });

    std::vector<std::byte> expectedDestMip0 = mipBytes[0];
    const uint32_t bw0 = divCeil(kWidth, edge);
    std::memcpy(expectedDestMip0.data() + (1 * bw0 + 2) * blockBytes, mipBytes[0].data() + (1 * bw0 + 1) * blockBytes, blockBytes);
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        CAPTURE(mip);
        const TextureRegion region{ .mip = mip, .extent = { mipDim(kWidth, mip), mipDim(kHeight, mip), 1 } };
        CHECK(kit.readTexture(initialized, region, format) == mipBytes[mip]);
        CHECK(kit.readTexture(copied, region, format) == mipBytes[mip]);
        CHECK(kit.readTexture(destination, region, format) == (mip == 0 ? expectedDestMip0 : mipBytes[mip]));
    }
    CHECK(kit.readTexture(roundTripped, TextureRegion{ .extent = { kWidth, kHeight, 1 } }, format) == mipBytes[0]);

    CommandList toRead = kit.list(QueueType::Graphics, "test.blockToRead");
    test::transition(toRead, initialized, Layout::CopySrc, Layout::ShaderRead);
    test::transition(toRead, copied, Layout::CopySrc, Layout::ShaderRead);
    test::transition(toRead, destination, Layout::CopySrc, Layout::ShaderRead);
    kit.run(std::array{ toRead });

    const auto checkSamples = [&](Texture texture, bool movedBlock) {
        for (uint32_t mip = 0; mip < kMips; ++mip)
        {
            const uint32_t mipW = mipDim(kWidth, mip);
            const uint32_t mipH = mipDim(kHeight, mip);
            const uint32_t bw = divCeil(mipW, edge);
            const uint32_t bh = divCeil(mipH, edge);
            const ViewIndex view =
                test::requireCreated(kit.device.createView(texture, TextureViewDesc{ .range = { .baseMip = mip, .mipCount = 1 } }), "mip view");
            for (uint32_t by = 0; by < bh; ++by)
            {
                for (uint32_t bx = 0; bx < bw; ++bx)
                {
                    const uint32_t colorIndex = (movedBlock && mip == 0 && bx == 2 && by == 1) ? (1 * bw + 1) : (by * bw + bx);
                    const Float4& expected = mipColors[mip][colorIndex];
                    const std::array<std::pair<uint32_t, uint32_t>, 2> corners{ {
                        { bx * edge, by * edge },
                        { std::min((bx + 1) * edge - 1, mipW - 1), std::min((by + 1) * edge - 1, mipH - 1) },
                    } };
                    for (const auto& [x, y] : corners)
                    {
                        const ReadRoot root{ .sampler = sampler,
                                             .at = { (static_cast<float>(x) + 0.5f) / static_cast<float>(mipW),
                                                     (static_cast<float>(y) + 0.5f) / static_cast<float>(mipH) } };
                        const std::string diff = mismatch(format, floatsOf(oracle.read("sampleAtMain", view, root, 1)[0]), expected, TexelSource::Upload);
                        INFO(std::format("mip {} block ({}, {}) texel ({}, {}): {}", mip, bx, by, x, y, diff));
                        CHECK(diff.empty());
                    }
                }
            }
        }
    };
    checkSamples(initialized, false);
    checkSamples(copied, false);
    checkSamples(destination, true);
}
