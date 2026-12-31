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
// and the right two hold another. Uncompressed 8-, 10- and 2-bit unorm channels use multiples of 1/3, and uncompressed
// float channels use small binary fractions. The 16-bit unorm codes have distinct bytes and change on an 8-bit round trip. Uploads are
// checked byte for byte, and float conversions to 16-bit unorm may produce either code bracketing the float input.
// Values a shader reads are compared exactly for floating-point channels. A normalized channel must lie within half a
// step of the stored code (0.5/255 for 8 bits), which identifies it; an sRGB color channel is re-encoded first and
// compared the same way. A linearly filtered sRGB color channel, the mean of two decoded codes, is compared in linear
// space, within one 8-bit step (1/255, kSrgbMeanBound). An unsigned-integer format is read with Load, never through a
// sampler, and every value it stores, reads, renders or clears is compared exactly; its 32-bit channels hold values above
// 2^24 except in a render target's clear, which VU-rojo-cmd-0075 bounds and the cases reach.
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
        case Format::ETC2RGB8Unorm: return { "ETC2RGB8Unorm", Encoding::Unorm, 4, kEightBits, true };
        case Format::ETC2RGB8Unorm_sRGB: return { "ETC2RGB8Unorm_sRGB", Encoding::Srgb, 4, kEightBits, true };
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
    // shader store writes exactly.
    Texel leftUintOf(Format format)
    {
        switch (traitsOf(format).maxCode[0])
        {
        case 0xFF: return { 255, 1, 85, 0 };
        case 0xFFFF: return { 65'535, 1, 21'845, 0 };
        default: return { 16'777'216, 1, 16'777'215, 0 };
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
        case Format::BC1Unorm:
        case Format::BC1Unorm_sRGB: return { 0.0f, code170, 0.0f, 1.0f };
        case Format::BC3Unorm:
        case Format::BC3Unorm_sRGB:
        case Format::BC7Unorm:
        case Format::BC7Unorm_sRGB: return { 0.0f, code170, 0.0f, code84 };
        case Format::BC4Unorm: return { code170, 0.0f, 0.0f, 1.0f };
        case Format::BC5Unorm: return { code170, code84, 0.0f, 1.0f };
        // The green endpoint's 10-bit code 0x300 expands to half 0x5D0F unsigned or 0xBE1F signed.
        case Format::BC6HUfloat: return { 0.0f, right ? 0x1.43cp+8f : 0.0f, 0.0f, 1.0f };
        case Format::BC6HFloat: return { 0.0f, right ? -0x1.87cp+0f : 0.0f, 0.0f, 1.0f };
        // Void-extent channels are kAstcLeft = (16, 204, 34, 84) on the left block and kAstcRight = (238, 18, 206, 188) on
        // the right block, replicated to 16 bits for exact c / 255 in UNORM and sRGB. Linear means (0.430, 0.305, 0.317)
        // exceed decodeSrgb of encoded means (0.212, 0.159, 0.188) by 0.218, 0.146 and 0.129 (each > 32 * kSrgbMeanBound).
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
        // Individual-mode ETC2 RGB8 (diff = 0, flip = 0): left sub-block base (0, 170, 34) + 2 = (2, 172, 36);
        // right sub-block base (204, 0, 238) + 2 = (206, 2, 240); alpha is 1. Linear means (0.309, 0.207, 0.445) exceed
        // decodeSrgb of encoded means (0.138, 0.095, 0.254) by 0.170, 0.111 and 0.190 (each > 28 * kSrgbMeanBound).
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGB8Unorm_sRGB:
            return right ? Float4{ 206.0f / 255.0f, 2.0f / 255.0f, 240.0f / 255.0f, 1.0f } : Float4{ 2.0f / 255.0f, 172.0f / 255.0f, 36.0f / 255.0f, 1.0f };
        // Same ETC2 RGB8 block preceded by makeEacBlock(84, 8, true): left index 4 (mod 0) gives 84, right index 7
        // (mod +9) gives 84 + 9 * 8 = 156.
        case Format::ETC2RGBA8Unorm:
        case Format::ETC2RGBA8Unorm_sRGB:
            return right ? Float4{ 206.0f / 255.0f, 2.0f / 255.0f, 240.0f / 255.0f, 156.0f / 255.0f }
                         : Float4{ 2.0f / 255.0f, 172.0f / 255.0f, 36.0f / 255.0f, 84.0f / 255.0f };
        // makeEacBlock(170, 8, true): left 170 * 8 + 4 = 1364, right 1364 + 9 * 8 * 8 = 1940 (mean 1652 / 2047).
        case Format::EACR11Unorm: return { (right ? 1940.0f : 1364.0f) / 2047.0f, 0.0f, 0.0f, 1.0f };
        // Green uses makeEacBlock(84, 8, true): left 84 * 8 + 4 = 676, right 676 + 9 * 8 * 8 = 1252 (mean 964 / 2047).
        case Format::EACRG11Unorm: return { (right ? 1940.0f : 1364.0f) / 2047.0f, (right ? 1252.0f : 676.0f) / 2047.0f, 0.0f, 1.0f };
        default: FAIL_CHECK("the format packs no block"); return {};
        }
    }

    // As stored: an sRGB color channel before decoding. A blendable format's first channel is nonzero, so a blend that
    // ignored the destination would show even for one channel. The 16-bit unorm formats use odd codes whose two bytes differ and
    // that an 8-bit round trip changes, paired with `rightOf` so each channel's sum is even and its mean is a code too.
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
            [[fallthrough]];
        case Encoding::Srgb: return { 1.0f / 3.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f };
        case Encoding::Float: return { 0.25f, -1.5f, 3.0f, 0.5f };
        case Encoding::UFloat: return { 0.25f, 1.5f, 1.0f, 1.0f };
        case Encoding::Depth: return traits.maxCode[0] != 0 ? Float4{ unorm16(0x1235), 0.0f, 0.0f, 0.0f } : Float4{ 0.25f, 0.0f, 0.0f, 0.0f };
        case Encoding::Uint: FAIL_CHECK("an unsigned-integer format takes leftUintOf"); break;
        }
        return {};
    }

    // As stored. For uncompressed formats each channel is at least the left one's. Each normalized channel's codes
    // are both even or both odd, so their mean is a code too.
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
            [[fallthrough]];
        case Encoding::Srgb: return { 1.0f, 2.0f / 3.0f, 2.0f / 3.0f, 1.0f };
        case Encoding::Float: return { 0.75f, 2.5f, 3.0f, 1.5f };
        case Encoding::UFloat: return { 0.75f, 2.5f, 3.0f, 1.0f };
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
        // RGB565 endpoints are green 170 and black. Each row selects indices 1, 1, 0, 0.
        constexpr std::array<uint8_t, 8> kColor{ 0x40, 0x05, 0x00, 0x00, 0x05, 0x05, 0x05, 0x05 };
        // Single-channel blocks store two 8-bit endpoints. Each row selects indices 0, 0, 1, 1.
        constexpr std::array<uint8_t, 8> kChannel170{ 0x00, 0xAA, 0x40, 0x02, 0x24, 0x40, 0x02, 0x24 };
        constexpr std::array<uint8_t, 8> kChannel84{ 0x00, 0x54, 0x40, 0x02, 0x24, 0x40, 0x02, 0x24 };
        // BC6H mode 11 stores two explicit 10-bit RGB endpoints. Only the second endpoint's green code is nonzero.
        constexpr std::array<uint8_t, 16> kHdr{ 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF };
        // BC7 mode 6 uses 7-bit RGBA endpoints and zero p-bits, giving green 170 and alpha 84 at the second endpoint.
        // Both blocks select indices 0, 0, 15, 15 per row, with one fewer bit for the first texel.
        constexpr std::array<uint8_t, 16> kRgba{ 0x40, 0x00, 0x00, 0x50, 0x05, 0x00, 0x00, 0x2A, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF };
        constexpr std::array<uint8_t, 16> kAstc = makeAstcVoidExtent(kAstcLeft[0], kAstcLeft[1], kAstcLeft[2], kAstcLeft[3]);
        constexpr std::array<uint8_t, 8> kEtc2Rgb = makeEtc2Rgb(0x0, 0xA, 0x2, 0xC, 0x0, 0xE);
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

    Float4 meanOf(const Float4& a, const Float4& b)
    {
        Float4 mean{};
        for (size_t channel = 0; channel < 4; ++channel)
        {
            mean[channel] = (a[channel] + b[channel]) / 2.0f;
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
        bool agrees = true;
        for (size_t channel = 0; channel < traits.channels; ++channel)
        {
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
        return describe(actual, visibleOf(format, stored), agrees);
    }

    // An unsigned-integer texel agrees channel by channel and exactly; any other compares as `mismatch` does.
    std::string mismatchTexel(Format format, const Texel& actual, bool right, TexelSource source)
    {
        if (!isUint(format))
        {
            return mismatch(format, floatsOf(actual), right ? rightOf(format) : leftOf(format), source);
        }
        const Texel expected = right ? rightUintOf(format) : leftUintOf(format);
        bool agrees = true;
        for (uint32_t channel = 0; channel < traitsOf(format).channels; ++channel)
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

    // 1/255, one 8-bit step, in linear space. Filtering units decode sRGB at a limited precision (an RTX 3080 Ti returns its means
    // on a grid of 1/512), and a step still separates the linear mean from a mean taken in encoded space, which misses the
    // values the cases use by over 0.09.
    constexpr double kSrgbMeanBound = 1.0 / 255.0;

    std::string mismatchMean(Format format, const Float4& actual, const Float4& left, const Float4& right)
    {
        const Traits traits = traitsOf(format);
        const Float4 mean = meanOf(visibleOf(format, left), visibleOf(format, right));
        bool agrees = true;
        for (size_t channel = 0; channel < traits.channels; ++channel)
        {
            if (srgbColor(traits, channel))
            {
                const double exact = (static_cast<double>(decodeSrgb(left[channel])) + decodeSrgb(right[channel])) / 2.0;
                agrees = agrees && std::fabs(actual[channel] - exact) <= kSrgbMeanBound;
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
    // position falls. The case rests on the device's sample pattern placing a sample on each side of that line, which
    // the standard patterns do but D3D12's quality 0, the vendor's pattern, does not promise: a failure confined to this
    // column, with every sample on one side, is that assumption failing, not `rojoRHI::readSample`.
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

    // As checkTexels after a split pass: every sample of kSplitColumn holds one side's value, and the column's texels
    // each hold both, so a read that ignores its sample index fails there.
    void checkSplitTexels(Format format, std::span<const Texel> values, uint32_t samples)
    {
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
                CHECK(lefts > 0);
                CHECK(rights > 0);
            }
        }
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

    void checkStored(test::GpuKit& kit, Texture texture, Format format, const Float4* blendSource = nullptr)
    {
        const std::vector<std::byte> actual = kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
        if (isUnorm16(traitsOf(format)))
        {
            checkUnorm16Bytes(actual, format, leftOf(format), rightOf(format), blendSource);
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

    constexpr uint32_t kPitch = 256;
    std::array<std::byte, 2 * kPitch> padded{};
    std::memcpy(padded.data(), image.data(), rowBytes);
    std::memcpy(padded.data() + kPitch, image.data() + rowBytes, rowBytes);
    const Buffer upload = kit.buffer(padded.size(), Memory::Upload, BufferUsage::None, padded);
    const uint32_t blockEdge = blockEdgeOf(format);
    const TextureRegion region{ .extent = { blockEdge, 2 * blockEdge, 1 } };
    const Result<Texture> copyResult =
        kit.device.createTexture(TextureDesc{ .format = format, .extent = region.extent, .usage = TextureUsage::Sampled, .label = "test.blockRowsCopy" });
    REQUIRE(copyResult.has_value());
    const Texture copiedTexture = *copyResult;

    const size_t initialPitch = 2 * rowBytes;
    std::vector<std::byte> initialBytes(initialPitch + rowBytes, std::byte{ 0 });
    std::memcpy(initialBytes.data(), image.data(), rowBytes);
    std::memcpy(initialBytes.data() + initialPitch, image.data() + rowBytes, rowBytes);
    const Result<Texture> initialResult = kit.device.createTexture(
        TextureDesc{ .format = format, .extent = region.extent, .usage = TextureUsage::Sampled, .label = "test.blockRowsInitialData" },
        std::array{ TextureData{ initialBytes, initialPitch, 0 } }
    );
    REQUIRE(initialResult.has_value());
    const Texture initializedTexture = *initialResult;

    CommandList list = kit.list(QueueType::Graphics, "test.blockRowCopy");
    test::transition(list, copiedTexture, Layout::Undefined, Layout::CopyDst);
    list.copyBufferToTexture(upload, BufferTextureLayout{ .rowPitch = kPitch }, copiedTexture, region);
    test::transition(list, copiedTexture, Layout::CopyDst, Layout::CopySrc);
    test::transition(list, initializedTexture, Layout::ShaderRead, Layout::CopySrc);
    kit.run(std::array{ list });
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

TEST_CASE("a resolvable format receives the mean of a multisampled pass's samples", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    skipPending(format);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    requireReported(capabilities.resolve, format, "resolve");
    // Every sample of a texel receives the same input. For 16-bit unorm, their mean stays within the input's two permitted codes.
    const uint32_t samples = capabilities.sampleCounts & ~1u & (0u - (capabilities.sampleCounts & ~1u));
    requireReported(samples != 0, format, "a sample count above 1");
    CAPTURE(samples);
    const Oracle oracle(kit);
    const Texture target = textureOf(kit.device, format, TextureUsage::RenderTarget, samples);
    const Texture resolve = textureOf(kit.device, format, TextureUsage::RenderTarget);
    CommandList list = kit.list(QueueType::Graphics, "test.formatResolve");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
    recordColorPass(list, format, target, oracle.color(format, samples), shaderValueOf(format, true), resolve);
    test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });
    checkStored(kit, resolve, format);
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
    // two-component elements back.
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
