//----------------------------------------------------------------------------------------------------------------------
/// @file Formats.cpp
/// @brief Implements the per-class capability rules of chapter 15.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Formats.h"

#include "Base/Assert.h"
#include <algorithm>
#include <array>
#include <bit>

namespace rojoRHI::core {
    namespace {
        // Chapter 15 grants each class the capabilities `formatCeiling` sets and forbids the rest.
        enum class FormatClass
        {
            None,
            Color,
            ColorNoStorage,
            ColorNoStorageRead, // The shared-exponent format (`RGB9E5Float`): writable in storage where reported, never storage-read.
            Uint,               // Read by `Load`, never filtered, blended or resolved.
            BlockCompressed,
            BlockCompressedNoSparse, // ASTC, ETC2 and EAC: sampled and filtered only, never sparse (chapter 15).
            Depth,
        };

        FormatClass classOf(Format format)
        {
            switch (format)
            {
            case Format::Undefined: return FormatClass::None;
            case Format::RGBA8Unorm_sRGB: return FormatClass::ColorNoStorage;
            case Format::RGB9E5Float: return FormatClass::ColorNoStorageRead;
            case Format::BC1Unorm:
            case Format::BC1Unorm_sRGB:
            case Format::BC3Unorm:
            case Format::BC3Unorm_sRGB:
            case Format::BC4Unorm:
            case Format::BC5Unorm:
            case Format::BC6HUfloat:
            case Format::BC6HFloat:
            case Format::BC7Unorm:
            case Format::BC7Unorm_sRGB: return FormatClass::BlockCompressed;
            case Format::ASTC4x4Unorm:
            case Format::ASTC4x4Unorm_sRGB:
            case Format::ASTC5x5Unorm:
            case Format::ASTC5x5Unorm_sRGB:
            case Format::ASTC6x6Unorm:
            case Format::ASTC6x6Unorm_sRGB:
            case Format::ASTC8x8Unorm:
            case Format::ASTC8x8Unorm_sRGB:
            case Format::ETC2RGB8Unorm:
            case Format::ETC2RGB8Unorm_sRGB:
            case Format::ETC2RGBA8Unorm:
            case Format::ETC2RGBA8Unorm_sRGB:
            case Format::EACR11Unorm:
            case Format::EACRG11Unorm: return FormatClass::BlockCompressedNoSparse;
            case Format::D32Float:
            case Format::D32FloatS8:
            case Format::D16Unorm: return FormatClass::Depth;
            case Format::R8Uint:
            case Format::R16Uint:
            case Format::R32Uint:
            case Format::RG16Uint:
            case Format::RG32Uint:
            case Format::RGBA8Uint:
            case Format::RGBA16Uint:
            case Format::RGBA32Uint: return FormatClass::Uint;
            default: return FormatClass::Color;
            }
        }
    } // namespace

    FormatCapabilities formatCeiling(Format format)
    {
        FormatCapabilities caps;
        const FormatClass formatClass = classOf(format);
        if (formatClass == FormatClass::None)
        {
            return caps;
        }
        caps.sampled = true;
        caps.filterLinear = formatClass != FormatClass::Uint;
        if (formatClass == FormatClass::BlockCompressedNoSparse)
        {
            return caps;
        }
        caps.sparse = true;
        if (formatClass == FormatClass::BlockCompressed)
        {
            return caps;
        }
        caps.sampleCounts = 0b1111;
        if (formatClass == FormatClass::Depth)
        {
            caps.depthAttachment = true;
            return caps;
        }
        caps.colorAttachment = true;
        caps.blend = formatClass != FormatClass::Uint;
        caps.resolve = formatClass != FormatClass::Uint;
        if (formatClass == FormatClass::Color || formatClass == FormatClass::Uint)
        {
            caps.storageRead = true;
            caps.storageWrite = true;
        }
        else if (formatClass == FormatClass::ColorNoStorageRead)
        {
            caps.storageWrite = true;
        }
        return caps;
    }

    FormatTable formatCeilings()
    {
        FormatTable table;
        for (uint32_t value = 0; value < kFormatCount; ++value)
        {
            table[value] = formatCeiling(static_cast<Format>(value));
        }
        return table;
    }

    FormatLayout formatLayout(Format format)
    {
        switch (format)
        {
        case Format::Undefined: return {};
        case Format::R8Unorm:
        case Format::R8Uint: return { 1, 1, 1 };
        case Format::R16Float:
        case Format::R16Uint:
        case Format::RG8Unorm:
        case Format::R16Unorm:
        case Format::D16Unorm: return { 1, 1, 2 };
        case Format::RGBA16Float:
        case Format::RG32Uint:
        case Format::RGBA16Uint:
        case Format::RGBA16Unorm:
        case Format::RG32Float: return { 1, 1, 8 };
        case Format::RGBA32Uint:
        case Format::RGBA32Float: return { 1, 1, 16 };
        case Format::D32FloatS8: return {}; // No packed texel size: a copy layout never assumes one (chapter 15).
        case Format::BC1Unorm:
        case Format::BC1Unorm_sRGB:
        case Format::BC4Unorm: return { 4, 4, 8 };
        case Format::BC3Unorm:
        case Format::BC3Unorm_sRGB:
        case Format::BC5Unorm:
        case Format::BC6HUfloat:
        case Format::BC6HFloat:
        case Format::BC7Unorm:
        case Format::BC7Unorm_sRGB: return { 4, 4, 16 };
        case Format::ASTC4x4Unorm:
        case Format::ASTC4x4Unorm_sRGB: return { 4, 4, 16 };
        case Format::ASTC5x5Unorm:
        case Format::ASTC5x5Unorm_sRGB: return { 5, 5, 16 };
        case Format::ASTC6x6Unorm:
        case Format::ASTC6x6Unorm_sRGB: return { 6, 6, 16 };
        case Format::ASTC8x8Unorm:
        case Format::ASTC8x8Unorm_sRGB: return { 8, 8, 16 };
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGB8Unorm_sRGB:
        case Format::EACR11Unorm: return { 4, 4, 8 };
        case Format::ETC2RGBA8Unorm:
        case Format::ETC2RGBA8Unorm_sRGB:
        case Format::EACRG11Unorm: return { 4, 4, 16 };
        case Format::BGRA8Unorm:
        case Format::RGBA8Unorm:
        case Format::RGBA8Unorm_sRGB:
        case Format::RG16Float:
        case Format::D32Float:
        case Format::R32Float:
        case Format::RGB10A2Unorm:
        case Format::R32Uint:
        case Format::RG16Uint:
        case Format::RGBA8Uint:
        case Format::RG16Unorm:
        case Format::RG11B10Float:
        case Format::RGB9E5Float: return { 1, 1, 4 };
        }
        return {};
    }

    bool isBlockCompressed(Format format)
    {
        const FormatClass formatClass = classOf(format);
        return formatClass == FormatClass::BlockCompressed || formatClass == FormatClass::BlockCompressedNoSparse;
    }

    bool isBcFormat(Format format)
    {
        return classOf(format) == FormatClass::BlockCompressed;
    }

    bool isDepthFormat(Format format)
    {
        return classOf(format) == FormatClass::Depth;
    }

    bool isUnsignedInteger(Format format)
    {
        return classOf(format) == FormatClass::Uint;
    }

    UintChannels uintChannels(Format format)
    {
        constexpr uint32_t k8 = 0xFFu;
        constexpr uint32_t k16 = 0xFFFFu;
        constexpr uint32_t k32 = 0xFFFF'FFFFu;
        switch (format)
        {
        case Format::R8Uint: return { 1, k8 };
        case Format::R16Uint: return { 1, k16 };
        case Format::R32Uint: return { 1, k32 };
        case Format::RG16Uint: return { 2, k16 };
        case Format::RG32Uint: return { 2, k32 };
        case Format::RGBA8Uint: return { 4, k8 };
        case Format::RGBA16Uint: return { 4, k16 };
        case Format::RGBA32Uint: return { 4, k32 };
        default: return {};
        }
    }

    void checkClearUint(
        [[maybe_unused]] Format format, [[maybe_unused]] const ClearColorUint& value, [[maybe_unused]] bool renderTarget, [[maybe_unused]] const char* entry
    )
    {
        const UintChannels channels = uintChannels(format);
        [[maybe_unused]] const std::array<uint32_t, 4> components{ value.r, value.g, value.b, value.a };
        // Components of channels the format lacks are ignored (chapter 07).
        for (uint32_t channel = 0; channel < channels.count; ++channel)
        {
            ROJORHI_VU(
                components[channel] <= channels.max,
                "VU-rojo-cmd-0074",
                "{}: the unsigned clear component {} is {}, above {}, the largest value its channel holds",
                entry,
                channel,
                components[channel],
                channels.max
            );
            ROJORHI_VU(
                !renderTarget || components[channel] <= kMaxRenderTargetClearUint,
                "VU-rojo-cmd-0075",
                "{}: the unsigned clear component {} of a render target is {}, above {}",
                entry,
                channel,
                components[channel],
                kMaxRenderTargetClearUint
            );
        }
    }

    bool samplesSupported(uint32_t samples, const FormatCapabilities& capabilities)
    {
        const bool valid = samples == 1 || samples == 2 || samples == 4 || samples == 8;
        return valid && ((capabilities.sampleCounts >> std::countr_zero(samples)) & 1) != 0;
    }

    bool hasStencilPlane(Format format)
    {
        return format == Format::D32FloatS8;
    }

    Format srgbCounterpart(Format format)
    {
        switch (format)
        {
        case Format::RGBA8Unorm: return Format::RGBA8Unorm_sRGB;
        case Format::RGBA8Unorm_sRGB: return Format::RGBA8Unorm;
        case Format::BC1Unorm: return Format::BC1Unorm_sRGB;
        case Format::BC1Unorm_sRGB: return Format::BC1Unorm;
        case Format::BC3Unorm: return Format::BC3Unorm_sRGB;
        case Format::BC3Unorm_sRGB: return Format::BC3Unorm;
        case Format::BC7Unorm: return Format::BC7Unorm_sRGB;
        case Format::BC7Unorm_sRGB: return Format::BC7Unorm;
        case Format::ASTC4x4Unorm: return Format::ASTC4x4Unorm_sRGB;
        case Format::ASTC4x4Unorm_sRGB: return Format::ASTC4x4Unorm;
        case Format::ASTC5x5Unorm: return Format::ASTC5x5Unorm_sRGB;
        case Format::ASTC5x5Unorm_sRGB: return Format::ASTC5x5Unorm;
        case Format::ASTC6x6Unorm: return Format::ASTC6x6Unorm_sRGB;
        case Format::ASTC6x6Unorm_sRGB: return Format::ASTC6x6Unorm;
        case Format::ASTC8x8Unorm: return Format::ASTC8x8Unorm_sRGB;
        case Format::ASTC8x8Unorm_sRGB: return Format::ASTC8x8Unorm;
        case Format::ETC2RGB8Unorm: return Format::ETC2RGB8Unorm_sRGB;
        case Format::ETC2RGB8Unorm_sRGB: return Format::ETC2RGB8Unorm;
        case Format::ETC2RGBA8Unorm: return Format::ETC2RGBA8Unorm_sRGB;
        case Format::ETC2RGBA8Unorm_sRGB: return Format::ETC2RGBA8Unorm;
        default: return Format::Undefined;
        }
    }

    TileExtent standardTileExtent(Format format, TextureType type)
    {
        // D3D12 standard tile shapes, D3D12_TILED_RESOURCES_TIER standard swizzle, indexed by bits per texel (per block for a
        // block-compressed format): 8, 16, 32, 64, 128. Sparse textures are single-sample (VU-rojo-texture-0008), so the
        // multisampled shapes of the D3D12 table are not needed.
        constexpr TileExtent shapes2D[] = { { 256, 256, 1 }, { 256, 128, 1 }, { 128, 128, 1 }, { 128, 64, 1 }, { 64, 64, 1 } };
        constexpr TileExtent shapes3D[] = { { 64, 32, 32 }, { 32, 32, 32 }, { 32, 32, 16 }, { 32, 16, 16 }, { 16, 16, 16 } };
        const FormatLayout layout = formatLayout(format);
        // D32FloatS8 has no packed size; its two planes tile as a 64-bit texel, as D3D12 tiles D32_FLOAT_S8X24_UINT.
        const uint32_t blockBytes = layout.blockBytes != 0 ? layout.blockBytes : 8;
        ROJORHI_INTERNAL_ASSERT(blockBytes >= 1 && blockBytes <= 16 && std::has_single_bit(blockBytes), "a format has a block of an unsupported size");
        if (type == TextureType::Tex1D || type == TextureType::Tex1DArray)
        {
            return TileExtent{ 65536 / blockBytes * layout.blockWidth, 1, 1 };
        }
        const uint32_t index = static_cast<uint32_t>(std::min(std::countr_zero(blockBytes), 4));
        TileExtent extent = type == TextureType::Tex3D ? shapes3D[index] : shapes2D[index];
        extent.width *= layout.blockWidth;
        extent.height *= layout.blockHeight;
        return extent;
    }

    void checkQueryFormat([[maybe_unused]] Format format)
    {
        ROJORHI_VU(static_cast<uint32_t>(format) < kFormatCount, "VU-rojo-format-0001", "{} is not a Format enumerator", static_cast<uint32_t>(format));
        ROJORHI_VU(format != Format::Undefined, "VU-rojo-format-0005", "formatCapabilities was called with Format::Undefined");
    }
} // namespace rojoRHI::core
