//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Formats.cpp
/// @brief Implements the D3D12 translation of a Format and the format table a device reports.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Resources.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Formats.h"
#include "D3D12Common.h"

#include <cstdint>
#include <span>

namespace rojoRHI::d3d12 {
    namespace {
        bool isSrgb(Format format)
        {
            return format == Format::RGBA8Unorm_sRGB || format == Format::BC1Unorm_sRGB || format == Format::BC3Unorm_sRGB || format == Format::BC7Unorm_sRGB;
        }

        bool has(UINT flags, UINT flag)
        {
            return (flags & flag) == flag;
        }

        uint8_t dimensionBits(UINT support1)
        {
            uint8_t bits = 0;
            if (has(support1, D3D12_FORMAT_SUPPORT1_TEXTURE1D))
            {
                bits |= kTextureDim1D;
            }
            if (has(support1, D3D12_FORMAT_SUPPORT1_TEXTURE2D))
            {
                bits |= kTextureDim2D;
            }
            if (has(support1, D3D12_FORMAT_SUPPORT1_TEXTURE3D))
            {
                bits |= kTextureDim3D;
            }
            if (has(support1, D3D12_FORMAT_SUPPORT1_TEXTURECUBE))
            {
                bits |= kTextureDimCube;
            }
            return bits;
        }

        Result<D3D12_FEATURE_DATA_FORMAT_SUPPORT> supportOf(ID3D12Device12* device, DXGI_FORMAT format)
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
            support.Format = format;
            if (const HRESULT result = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, static_cast<UINT>(sizeof(support))); FAILED(result))
            {
                return std::unexpected(hresultError(result, "D3D12_FEATURE_FORMAT_SUPPORT"));
            }
            return support;
        }

        Result<bool> multisampled(ID3D12Device12* device, DXGI_FORMAT format, uint32_t samples)
        {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels = {};
            levels.Format = format;
            levels.SampleCount = samples;
            levels.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
            if (const HRESULT result = device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, static_cast<UINT>(sizeof(levels)));
                FAILED(result))
            {
                return std::unexpected(hresultError(result, "D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS"));
            }
            return levels.NumQualityLevels > 0;
        }

        // Never more than the core's ceiling.
        Result<FormatCapabilities> queryFormat(ID3D12Device12* device, Format format)
        {
            FormatCapabilities caps;
            const DXGI_FORMAT native = dxgiFormat(format);
            if (native == DXGI_FORMAT_UNKNOWN)
            {
                return caps;
            }
            const FormatCapabilities ceiling = core::formatCeiling(format);
            // A depth texture is sampled through its depth-plane view, whose format determines sampling support.
            const bool depth = core::isDepthFormat(format);
            const Result<D3D12_FEATURE_DATA_FORMAT_SUPPORT> shaderSupport =
                supportOf(device, depth ? viewFormat(format, Format::Undefined, TextureAspect::Depth, TextureUsage::Sampled) : native);
            if (!shaderSupport)
            {
                return std::unexpected(shaderSupport.error());
            }
            const D3D12_FEATURE_DATA_FORMAT_SUPPORT shader = *shaderSupport;
            D3D12_FEATURE_DATA_FORMAT_SUPPORT target = shader;
            if (depth)
            {
                const Result<D3D12_FEATURE_DATA_FORMAT_SUPPORT> targetSupport = supportOf(device, native);
                if (!targetSupport)
                {
                    return std::unexpected(targetSupport.error());
                }
                target = *targetSupport;
            }
            const UINT shader1 = static_cast<UINT>(shader.Support1);
            const UINT shader2 = static_cast<UINT>(shader.Support2);
            const UINT target1 = static_cast<UINT>(target.Support1);
            // SHADER_SAMPLE is what a filtered read needs, SHADER_LOAD what an unfiltered one needs (Support1).
            caps.filterLinear = ceiling.filterLinear && has(shader1, D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE);
            caps.sampled = ceiling.sampled && (caps.filterLinear || has(shader1, D3D12_FORMAT_SUPPORT1_SHADER_LOAD));
            // Typed UAV loads and stores are separate bits of Support2.
            caps.storageRead = ceiling.storageRead && has(shader2, D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD);
            caps.storageWrite = ceiling.storageWrite && has(shader2, D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE);
            // RENDER_TARGET and DEPTH_STENCIL (Support1) gate the attachment roles; blending and resolving apply to a color
            // attachment only.
            caps.colorAttachment = ceiling.colorAttachment && has(target1, D3D12_FORMAT_SUPPORT1_RENDER_TARGET);
            caps.depthAttachment = ceiling.depthAttachment && has(target1, D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL);
            caps.blend = caps.colorAttachment && ceiling.blend && has(target1, D3D12_FORMAT_SUPPORT1_BLENDABLE);
            caps.resolve = caps.colorAttachment && ceiling.resolve && has(target1, D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE);
            // TILED (Support2) is what a reserved texture of the format needs; the device-wide tier gates Sparse as a whole. A
            // format with a stencil plane tiles each plane as its own subresources, which a TileMapping cannot name, so it is
            // never sparse.
            caps.sparse = ceiling.sparse && !core::hasStencilPlane(format) && has(static_cast<UINT>(target.Support2), D3D12_FORMAT_SUPPORT2_TILED);
            // One sample always works; D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS answers 2, 4 and 8 for an attachment.
            caps.sampleCounts = 1;
            if (caps.colorAttachment || caps.depthAttachment)
            {
                for (uint32_t bit = 1; bit < 4; ++bit)
                {
                    if (((ceiling.sampleCounts >> bit) & 1u) == 0)
                    {
                        continue;
                    }
                    const Result<bool> counted = multisampled(device, native, 1u << bit);
                    if (!counted)
                    {
                        return std::unexpected(counted.error());
                    }
                    if (*counted)
                    {
                        caps.sampleCounts |= 1u << bit;
                    }
                }
            }
            return caps;
        }
    } // namespace

    DXGI_FORMAT dxgiFormat(Format format)
    {
        switch (format)
        {
        case Format::Undefined: return DXGI_FORMAT_UNKNOWN;
        case Format::BGRA8Unorm: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case Format::RGBA8Unorm: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA8Unorm_sRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case Format::RGBA16Float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case Format::RG16Float: return DXGI_FORMAT_R16G16_FLOAT;
        case Format::R8Unorm: return DXGI_FORMAT_R8_UNORM;
        case Format::BC1Unorm: return DXGI_FORMAT_BC1_UNORM;
        case Format::BC1Unorm_sRGB: return DXGI_FORMAT_BC1_UNORM_SRGB;
        case Format::D32Float: return DXGI_FORMAT_D32_FLOAT;
        case Format::R16Float: return DXGI_FORMAT_R16_FLOAT;
        case Format::R32Float: return DXGI_FORMAT_R32_FLOAT;
        case Format::D32FloatS8: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        case Format::RGB10A2Unorm: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case Format::R8Uint: return DXGI_FORMAT_R8_UINT;
        case Format::R16Uint: return DXGI_FORMAT_R16_UINT;
        case Format::R32Uint: return DXGI_FORMAT_R32_UINT;
        case Format::RG16Uint: return DXGI_FORMAT_R16G16_UINT;
        case Format::RG32Uint: return DXGI_FORMAT_R32G32_UINT;
        case Format::RGBA8Uint: return DXGI_FORMAT_R8G8B8A8_UINT;
        case Format::RGBA16Uint: return DXGI_FORMAT_R16G16B16A16_UINT;
        case Format::RGBA32Uint: return DXGI_FORMAT_R32G32B32A32_UINT;
        case Format::RG8Unorm: return DXGI_FORMAT_R8G8_UNORM;
        case Format::R16Unorm: return DXGI_FORMAT_R16_UNORM;
        case Format::RG16Unorm: return DXGI_FORMAT_R16G16_UNORM;
        case Format::RGBA16Unorm: return DXGI_FORMAT_R16G16B16A16_UNORM;
        case Format::RG32Float: return DXGI_FORMAT_R32G32_FLOAT;
        case Format::RGBA32Float: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case Format::RG11B10Float: return DXGI_FORMAT_R11G11B10_FLOAT;
        case Format::RGB9E5Float: return DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
        case Format::D16Unorm: return DXGI_FORMAT_D16_UNORM;
        case Format::BC3Unorm: return DXGI_FORMAT_BC3_UNORM;
        case Format::BC3Unorm_sRGB: return DXGI_FORMAT_BC3_UNORM_SRGB;
        case Format::BC4Unorm: return DXGI_FORMAT_BC4_UNORM;
        case Format::BC5Unorm: return DXGI_FORMAT_BC5_UNORM;
        case Format::BC6HUfloat: return DXGI_FORMAT_BC6H_UF16;
        case Format::BC6HFloat: return DXGI_FORMAT_BC6H_SF16;
        case Format::BC7Unorm: return DXGI_FORMAT_BC7_UNORM;
        case Format::BC7Unorm_sRGB: return DXGI_FORMAT_BC7_UNORM_SRGB;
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
        case Format::EACRG11Unorm: return DXGI_FORMAT_UNKNOWN;
        }
        return DXGI_FORMAT_UNKNOWN;
    }

    DXGI_FORMAT resourceFormat(Format format, TextureUsage usage, bool relaxedCasting)
    {
        const bool sampled = (usage & TextureUsage::Sampled) == TextureUsage::Sampled;
        if (core::isDepthFormat(format) && sampled)
        {
            switch (format)
            {
            case Format::D16Unorm: return DXGI_FORMAT_R16_TYPELESS;
            case Format::D32Float: return DXGI_FORMAT_R32_TYPELESS;
            case Format::D32FloatS8: return DXGI_FORMAT_R32G8X24_TYPELESS;
            default: return DXGI_FORMAT_UNKNOWN;
            }
        }
        if (!relaxedCasting)
        {
            switch (format)
            {
            case Format::RGBA8Unorm:
            case Format::RGBA8Unorm_sRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
            case Format::BC1Unorm:
            case Format::BC1Unorm_sRGB: return DXGI_FORMAT_BC1_TYPELESS;
            case Format::BC3Unorm:
            case Format::BC3Unorm_sRGB: return DXGI_FORMAT_BC3_TYPELESS;
            case Format::BC7Unorm:
            case Format::BC7Unorm_sRGB: return DXGI_FORMAT_BC7_TYPELESS;
            default: break;
            }
        }
        return dxgiFormat(format);
    }

    std::span<const DXGI_FORMAT> castableFormats(Format format)
    {
        static constexpr DXGI_FORMAT kRgba8[] = { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM };
        static constexpr DXGI_FORMAT kBc1[] = { DXGI_FORMAT_BC1_UNORM_SRGB, DXGI_FORMAT_BC1_UNORM };
        static constexpr DXGI_FORMAT kBc3[] = { DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC3_UNORM };
        static constexpr DXGI_FORMAT kBc7[] = { DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC7_UNORM };
        switch (format)
        {
        case Format::RGBA8Unorm:
        case Format::RGBA8Unorm_sRGB: return kRgba8;
        case Format::BC1Unorm:
        case Format::BC1Unorm_sRGB: return kBc1;
        case Format::BC3Unorm:
        case Format::BC3Unorm_sRGB: return kBc3;
        case Format::BC7Unorm:
        case Format::BC7Unorm_sRGB: return kBc7;
        default: return {};
        }
    }

    DXGI_FORMAT viewFormat(Format texture, Format view, TextureAspect aspect, TextureUsage viewUsage)
    {
        if (aspect == TextureAspect::Stencil)
        {
            ROJORHI_INTERNAL_ASSERT(core::hasStencilPlane(texture), "a stencil view needs a format with a stencil plane");
            return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
        }
        if (aspect == TextureAspect::Depth)
        {
            switch (texture)
            {
            case Format::D16Unorm: return DXGI_FORMAT_R16_UNORM;
            case Format::D32Float: return DXGI_FORMAT_R32_FLOAT;
            case Format::D32FloatS8: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            default: return DXGI_FORMAT_UNKNOWN;
            }
        }
        Format chosen = view == Format::Undefined ? texture : view;
        if ((viewUsage & TextureUsage::Storage) == TextureUsage::Storage && isSrgb(chosen))
        {
            chosen = core::srgbCounterpart(chosen);
        }
        return dxgiFormat(chosen);
    }

    DXGI_FORMAT dsvFormat(Format format)
    {
        return core::isDepthFormat(format) ? dxgiFormat(format) : DXGI_FORMAT_UNKNOWN;
    }

    Result<core::FormatTable> queryFormatTable(ID3D12Device12* device)
    {
        core::FormatTable table;
        for (uint32_t value = 0; value < core::kFormatCount; ++value)
        {
            const Result<FormatCapabilities> caps = queryFormat(device, static_cast<Format>(value));
            if (!caps)
            {
                return std::unexpected(caps.error());
            }
            table[value] = *caps;
        }
        return table;
    }

    Result<TextureDimensionTable> queryTextureDimensions(ID3D12Device12* device, bool relaxedCasting)
    {
        TextureDimensionTable table = {};
        for (uint32_t value = 0; value < core::kFormatCount; ++value)
        {
            const auto format = static_cast<Format>(value);
            const DXGI_FORMAT plain = resourceFormat(format, TextureUsage::None, relaxedCasting);
            if (plain == DXGI_FORMAT_UNKNOWN)
            {
                continue;
            }
            const Result<D3D12_FEATURE_DATA_FORMAT_SUPPORT> plainSupport = supportOf(device, plain);
            if (!plainSupport)
            {
                return std::unexpected(plainSupport.error());
            }
            const uint8_t plainBits = dimensionBits(static_cast<UINT>(plainSupport->Support1));
            table[textureDimensionIndex(format, false)] = plainBits;

            const DXGI_FORMAT sampled = resourceFormat(format, TextureUsage::Sampled, relaxedCasting);
            if (sampled == plain)
            {
                table[textureDimensionIndex(format, true)] = plainBits;
            }
            else
            {
                const Result<D3D12_FEATURE_DATA_FORMAT_SUPPORT> sampledSupport = supportOf(device, sampled);
                if (!sampledSupport)
                {
                    return std::unexpected(sampledSupport.error());
                }
                table[textureDimensionIndex(format, true)] = dimensionBits(static_cast<UINT>(sampledSupport->Support1));
            }
        }
        return table;
    }
} // namespace rojoRHI::d3d12
