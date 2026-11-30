//----------------------------------------------------------------------------------------------------------------------
/// @file FormatConformanceTests.cpp
/// @brief Exercises every format through each capability the device's format table reports for it, on a GPU.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"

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
#include <vector>

using namespace rojoRHI;

// Each case runs once per format, on a 4 by 4 texture (one BC1 block) whose left two columns hold one value and whose right
// two hold another. Values are exact: unorm channels are multiples of 1/3, which 8-bit, 10-bit and 2-bit channels all
// hold; float channels are small binary fractions. Every value a format stores, a clear, a draw, a blend sum, a resolve,
// a shader store or the re-encoding of an sRGB value, is exactly a whole code, so any conversion within ±0.6 ULP of the
// exact result (D3D's tolerance for float to unorm and to sRGB) gives that code; stored texels are compared byte for byte.
// Values a shader reads are compared exactly for float and depth channels. A normalized channel must lie within half a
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
        Format::BGRA8Unorm,    Format::RGBA8Unorm, Format::RGBA8Unorm_sRGB, Format::RGBA16Float, Format::RG16Float,  Format::R8Unorm,      Format::BC1Unorm,
        Format::BC1Unorm_sRGB, Format::D32Float,   Format::R16Float,        Format::R32Float,    Format::D32FloatS8, Format::RGB10A2Unorm, Format::R8Uint,
        Format::R16Uint,       Format::R32Uint,    Format::RG16Uint,        Format::RG32Uint,    Format::RGBA8Uint,  Format::RGBA16Uint,   Format::RGBA32Uint,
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
        Depth,
        Uint,
    };

    struct Traits
    {
        std::string_view name;
        Encoding encoding;
        uint32_t channels;
        std::array<uint32_t, 4> maxCode{}; // For an unsigned-integer format, the largest value of each channel.
        bool block = false;
    };

    Traits traitsOf(Format format)
    {
        constexpr std::array<uint32_t, 4> kEightBits{ 255, 255, 255, 255 };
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

    // The FormatOracle entry `stem` serves for the format's class: the `Uint` one for an unsigned-integer format.
    std::string entryOf(Format format, std::string_view stem)
    {
        return std::format("{}{}Main", stem, isUint(format) ? "Uint" : "");
    }

    // The FormatOracle entry that reads every sample through `rojoRHI::readSample` at the width of the format's channels:
    // `readSamples1` and `readSamples2` read one and two components, `readSamples` four.
    std::string samplesEntryOf(Format format)
    {
        const uint32_t channels = traitsOf(format).channels;
        return entryOf(format, channels == 4 ? std::string("readSamples") : std::format("readSamples{}", channels));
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

    // As stored: an sRGB color channel before decoding. The first channel is not zero, so a blend that ignored the
    // destination would show even in a one-channel format.
    Float4 leftOf(Format format)
    {
        switch (traitsOf(format).encoding)
        {
        case Encoding::Unorm:
        case Encoding::Srgb: return traitsOf(format).block ? Float4{ 0.0f, 0.0f, 0.0f, 1.0f } : Float4{ 1.0f / 3.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f };
        case Encoding::Float: return { 0.25f, -1.5f, 3.0f, 0.5f };
        case Encoding::Depth: return { 0.25f, 0.0f, 0.0f, 0.0f };
        case Encoding::Uint: FAIL_CHECK("an unsigned-integer format takes leftUintOf"); break;
        }
        return {};
    }

    // As stored. Each channel is at least the left one's, and the two codes of a normalized channel are both even or both
    // odd, so their mean is a code too.
    Float4 rightOf(Format format)
    {
        switch (traitsOf(format).encoding)
        {
        case Encoding::Unorm:
        case Encoding::Srgb: return traitsOf(format).block ? Float4{ 0.0f, 2.0f / 3.0f, 0.0f, 1.0f } : Float4{ 1.0f, 2.0f / 3.0f, 2.0f / 3.0f, 1.0f };
        case Encoding::Float: return { 0.75f, 2.5f, 3.0f, 1.5f };
        case Encoding::Depth: return { 0.75f, 0.0f, 0.0f, 0.0f };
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

    // Not for BC1, which packs blocks, or an unsigned-integer format, which `appendUintTexel` packs.
    void appendTexel(std::vector<std::byte>& bytes, Format format, const Float4& stored)
    {
        const auto byteOf = [&](size_t channel) { return static_cast<uint8_t>(codeOf(stored[channel], 255)); };
        switch (format)
        {
        case Format::RGBA8Unorm:
        case Format::RGBA8Unorm_sRGB: append(bytes, std::array{ byteOf(0), byteOf(1), byteOf(2), byteOf(3) }); break;
        case Format::BGRA8Unorm: append(bytes, std::array{ byteOf(2), byteOf(1), byteOf(0), byteOf(3) }); break;
        case Format::R8Unorm: append(bytes, byteOf(0)); break;
        case Format::RGB10A2Unorm:
            append(bytes, codeOf(stored[0], 1023) | (codeOf(stored[1], 1023) << 10) | (codeOf(stored[2], 1023) << 20) | (codeOf(stored[3], 3) << 30));
            break;
        case Format::RGBA16Float: append(bytes, std::array{ halfOf(stored[0]), halfOf(stored[1]), halfOf(stored[2]), halfOf(stored[3]) }); break;
        case Format::RG16Float: append(bytes, std::array{ halfOf(stored[0]), halfOf(stored[1]) }); break;
        case Format::R16Float: append(bytes, halfOf(stored[0])); break;
        case Format::R32Float:
        case Format::D32Float: append(bytes, stored[0]); break;
        default: FAIL("the format packs no texel");
        }
    }

    // BC1 is one block: color0 (0, 42 of 63, 0) expands to 170 of 255, color1 is black, and color0 > color1 picks the
    // four-color mode, so index 0 is color0 and index 1 color1; the left columns take index 1, the right index 0.
    std::vector<std::byte> imageOf(Format format)
    {
        if (traitsOf(format).block)
        {
            // Little-endian color0 0x0540 and color1 0x0000, then a row of indices per byte, texel x at bits 2x: 01 01 00 00.
            constexpr std::array<uint8_t, 8> kBlock{ 0x40, 0x05, 0x00, 0x00, 0x05, 0x05, 0x05, 0x05 };
            std::vector<std::byte> bytes;
            append(bytes, kBlock);
            return bytes;
        }
        std::vector<std::byte> bytes;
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

    // Every texel holds one side's value: the left one, or the right one when `right`. Not for BC1.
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

    std::string mismatch(Format format, const Float4& actual, const Float4& stored)
    {
        const Traits traits = traitsOf(format);
        bool agrees = true;
        for (size_t channel = 0; channel < traits.channels; ++channel)
        {
            if (traits.encoding != Encoding::Unorm && traits.encoding != Encoding::Srgb)
            {
                agrees = agrees && actual[channel] == stored[channel];
                continue;
            }
            const double read = srgbColor(traits, channel) ? encodeSrgb(actual[channel]) : actual[channel];
            agrees = agrees && std::fabs(read - stored[channel]) <= 0.5 / traits.maxCode[channel];
        }
        return describe(actual, visibleOf(format, stored), agrees);
    }

    // An unsigned-integer texel agrees channel by channel and exactly; any other compares as `mismatch` does.
    std::string mismatchTexel(Format format, const Texel& actual, bool right)
    {
        if (!isUint(format))
        {
            return mismatch(format, floatsOf(actual), right ? rightOf(format) : leftOf(format));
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
            else if (traits.encoding == Encoding::Unorm || traits.encoding == Encoding::Srgb)
            {
                agrees = agrees && std::fabs(static_cast<double>(actual[channel]) - mean[channel]) <= 0.5 / traits.maxCode[channel];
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
            : kit(gpu), library(*gpu.device.loadShaderLibrary(test::shaderLibraryFile("FormatOracle"), "FormatOracle")),
              drawLibrary(*gpu.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"))
        {
        }

        Pipeline compute(std::string_view entry) const
        {
            return *kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, entry }, .label = "test.formatKernel" });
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
            const SamplerIndex index = *kit.device.createSampler(
                SamplerDesc{ .filter = filter, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge, .label = "test.formatSampler" }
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
        return *device.createView(texture, TextureViewDesc{ .aspect = isDepth(format) ? TextureAspect::Depth : TextureAspect::Color });
    }

    void checkTexels(Format format, std::span<const Texel> values, uint32_t samples = 1)
    {
        for (uint32_t texel = 0; texel < kTexels; ++texel)
        {
            for (uint32_t sample = 0; sample < samples; ++sample)
            {
                const std::string difference = mismatchTexel(format, values[texel * samples + sample], texel % kEdge >= kEdge / 2);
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
                    const std::string difference = mismatchTexel(format, value, column >= kEdge / 2);
                    INFO(std::format("texel ({}, {}) sample {}: {}", column, texel / kEdge, sample, difference));
                    CHECK(difference.empty());
                    continue;
                }
                const bool left = mismatchTexel(format, value, false).empty();
                const bool right = mismatchTexel(format, value, true).empty();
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

    void checkStored(test::GpuKit& kit, Texture texture, Format format)
    {
        const std::vector<std::byte> actual = kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format);
        CHECK(actual == imageOf(format));
    }

    void storeTexels(test::GpuKit& kit, Format format, std::string_view stem)
    {
        const Oracle oracle(kit);
        const Pipeline pipeline = oracle.compute(entryOf(format, stem));
        const Texture texture = textureOf(kit.device, format, TextureUsage::Storage);
        const ViewIndex view = *kit.device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage });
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
} // namespace

TEST_CASE("every format with a packed size round-trips its texels through buffer copies", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    if (format == Format::D32FloatS8)
    {
        SKIP("chapter 07 copies no format with a stencil component (VU-rojo-cmd-0041); D32FloatS8 depth is read by sampling");
    }
    test::GpuKit kit;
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
    CHECK(kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format) == image);
}

TEST_CASE("a sampled format returns each texel through a nearest sampler", "[conformance]")
{
    test::requireGpu();
    // An unsigned-integer format is read with Load, never through a sampler (chapter 15).
    const Format format = GENERATE(from_range(formatsWhere(readThroughSampler)));
    CAPTURE(traitsOf(format).name);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).sampled, format, "sampled");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format);
    const ViewIndex view = sampledView(kit.device, texture, format);
    checkTexels(format, oracle.read("sampleTexelsMain", view, ReadRoot{ .sampler = oracle.sampler(SamplerFilter::Nearest) }, kTexels));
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
    test::GpuKit kit;
    checkClassCovers(kit.device, format, readThroughSampler, &FormatCapabilities::filterLinear, "filterLinear");
    requireReported(kit.device.formatCapabilities(format).filterLinear, format, "filterLinear");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format);
    const ViewIndex view = sampledView(kit.device, texture, format);
    // The centre of the texture lies halfway between columns 1 and 2 and between rows 1 and 2, which hold the same values.
    const ReadRoot root{ .sampler = oracle.sampler(SamplerFilter::Linear), .at = { 0.5f, 0.5f } };
    const std::string difference = mismatchMean(format, floatsOf(oracle.read("sampleAtMain", view, root, 1)[0]), leftOf(format), rightOf(format));
    INFO(difference);
    CHECK(difference.empty());
}

TEST_CASE("a storage-readable format loads each texel through rwTexture2D", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    test::GpuKit kit;
    requireReported(kit.device.formatCapabilities(format).storageRead, format, "storageRead");
    const Oracle oracle(kit);
    const Texture texture = filledTexture(kit, oracle, format, TextureUsage::Storage);
    const ViewIndex view = *kit.device.createView(texture, TextureViewDesc{ .usage = TextureUsage::Storage });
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
    const Pipeline pipeline = *kit.device.createPipeline(
        GraphicsPipelineDesc{ .vertex = { oracle.drawLibrary, "fullscreenVertexMain" },
                              .fragment = { oracle.library, "identityFragmentMain" },
                              .colors = targets,
                              .label = "test.formatIdentity" }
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
    CHECK(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, Format::R32Uint) == expected);
}

TEST_CASE("clearTexture writes a color-attachment format's clear exactly through its load actions", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(colorAttachmentClass)));
    CAPTURE(traitsOf(format).name);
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
    CHECK(kit.readTexture(target, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format) == uniformImageOf(format, false));
}

TEST_CASE("clearTexture writes a storage-only format's clear exactly through its storage view", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(formatsWhere(storageClass)));
    CAPTURE(traitsOf(format).name);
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
    CHECK(kit.readTexture(texture, TextureRegion{ .extent = { kEdge, kEdge, 1 } }, format) == uniformImageOf(format, true));
}

TEST_CASE("a blendable format adds a drawn color to the cleared destination", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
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
    checkStored(kit, target, format);
}

TEST_CASE("a resolvable format receives the mean of a multisampled pass's samples", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
    test::GpuKit kit;
    const FormatCapabilities capabilities = kit.device.formatCapabilities(format);
    requireReported(capabilities.resolve, format, "resolve");
    // The smallest multisampled count the format supports; every sample of a texel holds one value, so the mean is exact.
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
        checkTexels(format, read, samples);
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
    const ViewIndex view = *kit.device.createView(target, TextureViewDesc{ .type = TextureType::Tex2DArray });
    const std::vector<Texel> values = oracle.read("readLayerSamplesMain", view, ReadRoot{ .samples = samples, .layer = 1 }, kTexels * kMaxSamples);
    checkSplitTexels(kFormat, samplesOf(values, samples), samples);
}

TEST_CASE("a depth format keeps a cleared and a drawn depth for copies and sampling", "[conformance]")
{
    test::requireGpu();
    const Format format = GENERATE(from_range(kFormats));
    CAPTURE(traitsOf(format).name);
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
    checkTexels(format, oracle.read("sampleTexelsMain", view, ReadRoot{ .sampler = oracle.sampler(SamplerFilter::Nearest) }, kTexels));
}
