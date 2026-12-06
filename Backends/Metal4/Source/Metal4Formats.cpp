//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Formats.cpp
/// @brief Implements the Metal 4 pixel format of each `Format`, its inverse, and the format table a Metal 4 device reports.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Formats.h"

#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "Metal4Sparse.h"

#include <Metal/Metal.hpp>

#include <cstdint>

namespace rojoRHI::metal4 {
    namespace {
        FormatCapabilities& entry(core::FormatTable& table, Format format)
        {
            return table[static_cast<uint32_t>(format)];
        }
    } // namespace

    MTL::PixelFormat pixelFormat(Format format)
    {
        switch (format)
        {
        case Format::Undefined: return MTL::PixelFormatInvalid;
        case Format::BGRA8Unorm: return MTL::PixelFormatBGRA8Unorm;
        case Format::RGBA8Unorm: return MTL::PixelFormatRGBA8Unorm;
        case Format::RGBA8Unorm_sRGB: return MTL::PixelFormatRGBA8Unorm_sRGB;
        case Format::RGBA16Float: return MTL::PixelFormatRGBA16Float;
        case Format::RG16Float: return MTL::PixelFormatRG16Float;
        case Format::R8Unorm: return MTL::PixelFormatR8Unorm;
        case Format::BC1Unorm: return MTL::PixelFormatBC1_RGBA;
        case Format::BC1Unorm_sRGB: return MTL::PixelFormatBC1_RGBA_sRGB;
        case Format::D32Float: return MTL::PixelFormatDepth32Float;
        case Format::R16Float: return MTL::PixelFormatR16Float;
        case Format::R32Float: return MTL::PixelFormatR32Float;
        case Format::D32FloatS8: return MTL::PixelFormatDepth32Float_Stencil8;
        case Format::RGB10A2Unorm: return MTL::PixelFormatRGB10A2Unorm;
        case Format::R8Uint: return MTL::PixelFormatR8Uint;
        case Format::R16Uint: return MTL::PixelFormatR16Uint;
        case Format::R32Uint: return MTL::PixelFormatR32Uint;
        case Format::RG16Uint: return MTL::PixelFormatRG16Uint;
        case Format::RG32Uint: return MTL::PixelFormatRG32Uint;
        case Format::RGBA8Uint: return MTL::PixelFormatRGBA8Uint;
        case Format::RGBA16Uint: return MTL::PixelFormatRGBA16Uint;
        case Format::RGBA32Uint: return MTL::PixelFormatRGBA32Uint;
        case Format::RG8Unorm: return MTL::PixelFormatRG8Unorm;
        case Format::R16Unorm: return MTL::PixelFormatR16Unorm;
        case Format::RG16Unorm: return MTL::PixelFormatRG16Unorm;
        case Format::RGBA16Unorm: return MTL::PixelFormatRGBA16Unorm;
        case Format::RG32Float: return MTL::PixelFormatRG32Float;
        case Format::RGBA32Float: return MTL::PixelFormatRGBA32Float;
        case Format::RG11B10Float: return MTL::PixelFormatRG11B10Float;
        case Format::RGB9E5Float: return MTL::PixelFormatRGB9E5Float;
        case Format::D16Unorm: return MTL::PixelFormatDepth16Unorm;
        case Format::BC3Unorm: return MTL::PixelFormatBC3_RGBA;
        case Format::BC3Unorm_sRGB: return MTL::PixelFormatBC3_RGBA_sRGB;
        case Format::BC4Unorm: return MTL::PixelFormatBC4_RUnorm;
        case Format::BC5Unorm: return MTL::PixelFormatBC5_RGUnorm;
        case Format::BC6HUfloat: return MTL::PixelFormatBC6H_RGBUfloat;
        case Format::BC6HFloat: return MTL::PixelFormatBC6H_RGBFloat;
        case Format::BC7Unorm: return MTL::PixelFormatBC7_RGBAUnorm;
        case Format::BC7Unorm_sRGB: return MTL::PixelFormatBC7_RGBAUnorm_sRGB;
        }
        return MTL::PixelFormatInvalid;
    }

    Format formatOf(MTL::PixelFormat pixelFormat)
    {
        switch (pixelFormat)
        {
        case MTL::PixelFormatBGRA8Unorm: return Format::BGRA8Unorm;
        case MTL::PixelFormatRGBA8Unorm: return Format::RGBA8Unorm;
        case MTL::PixelFormatRGBA8Unorm_sRGB: return Format::RGBA8Unorm_sRGB;
        case MTL::PixelFormatRGBA16Float: return Format::RGBA16Float;
        case MTL::PixelFormatRG16Float: return Format::RG16Float;
        case MTL::PixelFormatR8Unorm: return Format::R8Unorm;
        case MTL::PixelFormatBC1_RGBA: return Format::BC1Unorm;
        case MTL::PixelFormatBC1_RGBA_sRGB: return Format::BC1Unorm_sRGB;
        case MTL::PixelFormatDepth32Float: return Format::D32Float;
        case MTL::PixelFormatR16Float: return Format::R16Float;
        case MTL::PixelFormatR32Float: return Format::R32Float;
        case MTL::PixelFormatDepth32Float_Stencil8: return Format::D32FloatS8;
        case MTL::PixelFormatRGB10A2Unorm: return Format::RGB10A2Unorm;
        case MTL::PixelFormatR8Uint: return Format::R8Uint;
        case MTL::PixelFormatR16Uint: return Format::R16Uint;
        case MTL::PixelFormatR32Uint: return Format::R32Uint;
        case MTL::PixelFormatRG16Uint: return Format::RG16Uint;
        case MTL::PixelFormatRG32Uint: return Format::RG32Uint;
        case MTL::PixelFormatRGBA8Uint: return Format::RGBA8Uint;
        case MTL::PixelFormatRGBA16Uint: return Format::RGBA16Uint;
        case MTL::PixelFormatRGBA32Uint: return Format::RGBA32Uint;
        case MTL::PixelFormatRG8Unorm: return Format::RG8Unorm;
        case MTL::PixelFormatR16Unorm: return Format::R16Unorm;
        case MTL::PixelFormatRG16Unorm: return Format::RG16Unorm;
        case MTL::PixelFormatRGBA16Unorm: return Format::RGBA16Unorm;
        case MTL::PixelFormatRG32Float: return Format::RG32Float;
        case MTL::PixelFormatRGBA32Float: return Format::RGBA32Float;
        case MTL::PixelFormatRG11B10Float: return Format::RG11B10Float;
        case MTL::PixelFormatRGB9E5Float: return Format::RGB9E5Float;
        case MTL::PixelFormatDepth16Unorm: return Format::D16Unorm;
        case MTL::PixelFormatBC3_RGBA: return Format::BC3Unorm;
        case MTL::PixelFormatBC3_RGBA_sRGB: return Format::BC3Unorm_sRGB;
        case MTL::PixelFormatBC4_RUnorm: return Format::BC4Unorm;
        case MTL::PixelFormatBC5_RGUnorm: return Format::BC5Unorm;
        case MTL::PixelFormatBC6H_RGBUfloat: return Format::BC6HUfloat;
        case MTL::PixelFormatBC6H_RGBFloat: return Format::BC6HFloat;
        case MTL::PixelFormatBC7_RGBAUnorm: return Format::BC7Unorm;
        case MTL::PixelFormatBC7_RGBAUnorm_sRGB: return Format::BC7Unorm_sRGB;
        default: return Format::Undefined;
        }
    }

    MTL::ClearColor clearColorOf(bool unsignedInteger, LoadOp load, const ClearColor& clear, const ClearColorUint& clearUint)
    {
        if (load == LoadOp::Clear && unsignedInteger)
        {
            return MTL::ClearColor(clearUint.r, clearUint.g, clearUint.b, clearUint.a);
        }
        return MTL::ClearColor(clear.r, clear.g, clear.b, clear.a);
    }

    MTL::ClearColor clearColorOf(const MTL::Texture* texture, LoadOp load, const ClearColor& clear, const ClearColorUint& clearUint)
    {
        return clearColorOf(load == LoadOp::Clear && core::isUnsignedInteger(formatOf(texture->pixelFormat())), load, clear, clearUint);
    }

    core::FormatTable metalFormatTable(MTL::Device* device)
    {
        // Chapter 15 part 3 gives every BC format BC1's sampled and filterLinear row. The core ceiling supplies it,
        // and checkFloor requires supportsBCTextureCompression. Sparse residency is reported per device below.
        core::FormatTable table = core::formatCeilings();
        for (uint32_t value = 0; value < core::kFormatCount; ++value)
        {
            const MTL::PixelFormat native = pixelFormat(static_cast<Format>(value));
            if (native == MTL::PixelFormatInvalid)
            {
                table[value] = FormatCapabilities{};
                continue;
            }
            FormatCapabilities& capabilities = table[value];
            // A format is sparse when the device tiles its 2D textures with 64 KiB pages.
            capabilities.sparse = capabilities.sparse && sparseFormat(device, native);
            // Each count follows supportsTextureSampleCount; bit i of the mask is a count of 1 << i, so count n is bit mask n.
            for (const uint32_t samples : { 2u, 4u, 8u })
            {
                if (!device->supportsTextureSampleCount(samples))
                {
                    capabilities.sampleCounts &= ~samples;
                }
            }
        }
        // Filter and Resolve for 32-bit float channels follow supports32BitFloatFiltering (chapter 15 and the
        // Metal Feature Set Tables' pixel-format footnote 6). Blend stays at the ceiling.
        const bool floatFilter = device->supports32BitFloatFiltering();
        for (const Format format : { Format::R32Float, Format::RG32Float, Format::RGBA32Float })
        {
            entry(table, format).filterLinear = floatFilter;
            entry(table, format).resolve = floatFilter;
        }
        // Storage reads go through the ABI's read_write rwTexture accessors, and read-write texture tier 2 lists none
        // of BGRA8Unorm, RG16Float and RGB10A2Unorm (Metal Feature Set Tables, May 2026). Apple7 and later list Write
        // for all three, and the write-only conformance cases read every texel back bit-exact through wTexture
        // (access::write), so they keep storageWrite.
        entry(table, Format::BGRA8Unorm).storageRead = false;
        entry(table, Format::RGB10A2Unorm).storageRead = false;
        entry(table, Format::RG16Float).storageRead = false;
        // Chapter 15's normalized and float formats outside read-write texture tier 2 retain write-only storage access.
        for (const Format format : { Format::RG8Unorm, Format::R16Unorm, Format::RG16Unorm, Format::RGBA16Unorm, Format::RG32Float, Format::RG11B10Float })
        {
            entry(table, format).storageRead = false;
        }
        // The unsigned-integer formats: Apple7 and later list Write, Color and MSAA for all eight, and Filter, Blend and
        // Resolve for none, which the core's ceiling already leaves out. Read-write texture tier 1 lists R32Uint and tier 2
        // R8Uint, R16Uint, RGBA8Uint, RGBA16Uint and RGBA32Uint, but neither lists RG16Uint or RG32Uint (Metal Feature Set
        // Tables, 23 October 2026).
        entry(table, Format::RG16Uint).storageRead = false;
        entry(table, Format::RG32Uint).storageRead = false;
        // Depth32Float and Depth32Float_Stencil8: the Apple7 and Apple8 columns list MSAA and Resolve, and Apple9 and later add
        // Filter (Metal Feature Set Tables, May 2026, depth and stencil pixel formats).
        const bool depthFilter = device->supportsFamily(MTL::GPUFamilyApple9);
        entry(table, Format::D32Float).filterLinear = depthFilter;
        entry(table, Format::D32FloatS8).filterLinear = depthFilter;
        return table;
    }
} // namespace rojoRHI::metal4
