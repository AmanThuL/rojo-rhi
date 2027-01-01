//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Textures.cpp
/// @brief Implements the Metal 4 texture entries and retire hook, the texture type and descriptor of a description, and the pixel format table.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Resources.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Memory.h"
#include "Core/Records.h"
#include "Core/Textures.h"
#include "Metal4Device.h"

#include <Metal/Metal.hpp>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>

namespace rojoRHI {
    namespace {
        // The caller holds an autorelease pool.
        PlacementRequirements placedRequirements(MTL::Device* device, const TextureDesc& desc)
        {
            MTL::TextureDescriptor* descriptor = metal4::textureDescriptor(desc, true);
            const MTL::SizeAndAlign answer = device->heapTextureSizeAndAlign(descriptor);
            descriptor->release();
            return PlacementRequirements{ answer.size, answer.align };
        }

        // A placed texture lives in its heap, a swapchain image in the layer's set, and a Transient texture is
        // memoryless, which residency sets refuse.
        bool joinsResidency(TextureUsage usage, bool placed, bool swapchainImage)
        {
            return !placed && !swapchainImage && (usage & TextureUsage::Transient) == TextureUsage::None;
        }

        // The caller holds an autorelease pool.
        void discardTexture(DeviceImpl& impl, MTL::Texture* texture, TextureUsage usage, bool placed)
        {
            if (joinsResidency(usage, placed, false))
            {
                impl.residency.remove(texture);
            }
            texture->release();
        }

        const char* typeName(TextureType type)
        {
            switch (type)
            {
            case TextureType::Tex1D: return "Tex1D";
            case TextureType::Tex1DArray: return "Tex1DArray";
            case TextureType::Tex2D: return "Tex2D";
            case TextureType::Tex2DArray: return "Tex2DArray";
            case TextureType::Tex3D: return "Tex3D";
            case TextureType::Cube: return "Cube";
            case TextureType::CubeArray: return "CubeArray";
            }
            return "unknown";
        }

        const char* formatName(Format format)
        {
            switch (format)
            {
            case Format::Undefined: return "Undefined";
            case Format::BGRA8Unorm: return "BGRA8Unorm";
            case Format::RGBA8Unorm: return "RGBA8Unorm";
            case Format::RGBA8Unorm_sRGB: return "RGBA8Unorm_sRGB";
            case Format::RGBA16Float: return "RGBA16Float";
            case Format::RG16Float: return "RG16Float";
            case Format::R8Unorm: return "R8Unorm";
            case Format::BC1Unorm: return "BC1Unorm";
            case Format::BC1Unorm_sRGB: return "BC1Unorm_sRGB";
            case Format::D32Float: return "D32Float";
            case Format::R16Float: return "R16Float";
            case Format::R32Float: return "R32Float";
            case Format::D32FloatS8: return "D32FloatS8";
            case Format::RGB10A2Unorm: return "RGB10A2Unorm";
            case Format::R8Uint: return "R8Uint";
            case Format::R16Uint: return "R16Uint";
            case Format::R32Uint: return "R32Uint";
            case Format::RG16Uint: return "RG16Uint";
            case Format::RG32Uint: return "RG32Uint";
            case Format::RGBA8Uint: return "RGBA8Uint";
            case Format::RGBA16Uint: return "RGBA16Uint";
            case Format::RGBA32Uint: return "RGBA32Uint";
            case Format::RG8Unorm: return "RG8Unorm";
            case Format::R16Unorm: return "R16Unorm";
            case Format::RG16Unorm: return "RG16Unorm";
            case Format::RGBA16Unorm: return "RGBA16Unorm";
            case Format::RG32Float: return "RG32Float";
            case Format::RGBA32Float: return "RGBA32Float";
            case Format::RG11B10Float: return "RG11B10Float";
            case Format::RGB9E5Float: return "RGB9E5Float";
            case Format::D16Unorm: return "D16Unorm";
            case Format::BC3Unorm: return "BC3Unorm";
            case Format::BC3Unorm_sRGB: return "BC3Unorm_sRGB";
            case Format::BC4Unorm: return "BC4Unorm";
            case Format::BC5Unorm: return "BC5Unorm";
            case Format::BC6HUfloat: return "BC6HUfloat";
            case Format::BC6HFloat: return "BC6HFloat";
            case Format::BC7Unorm: return "BC7Unorm";
            case Format::BC7Unorm_sRGB: return "BC7Unorm_sRGB";
            case Format::ASTC4x4Unorm: return "ASTC4x4Unorm";
            case Format::ASTC4x4Unorm_sRGB: return "ASTC4x4Unorm_sRGB";
            case Format::ASTC5x5Unorm: return "ASTC5x5Unorm";
            case Format::ASTC5x5Unorm_sRGB: return "ASTC5x5Unorm_sRGB";
            case Format::ASTC6x6Unorm: return "ASTC6x6Unorm";
            case Format::ASTC6x6Unorm_sRGB: return "ASTC6x6Unorm_sRGB";
            case Format::ASTC8x8Unorm: return "ASTC8x8Unorm";
            case Format::ASTC8x8Unorm_sRGB: return "ASTC8x8Unorm_sRGB";
            case Format::ETC2RGB8Unorm: return "ETC2RGB8Unorm";
            case Format::ETC2RGB8Unorm_sRGB: return "ETC2RGB8Unorm_sRGB";
            case Format::ETC2RGBA8Unorm: return "ETC2RGBA8Unorm";
            case Format::ETC2RGBA8Unorm_sRGB: return "ETC2RGBA8Unorm_sRGB";
            case Format::EACR11Unorm: return "EACR11Unorm";
            case Format::EACRG11Unorm: return "EACRG11Unorm";
            }
            return "unknown";
        }
    } // namespace

    namespace metal4 {
        void retireTexture(void* context, core::TextureRecord& record)
        {
            auto* texture = static_cast<MTL::Texture*>(record.native);
            if (texture == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            const AutoreleasePool pool;
            if (joinsResidency(record.usage, record.heap.bits != 0, record.swapchainImage))
            {
                impl.residency.remove(texture);
            }
            texture->release();
            record.native = nullptr;
        }
    } // namespace metal4

    PlacementRequirements Device::placementRequirements(const TextureDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkTextureRequirementsQuery(impl.core, desc);
        if (!metal4::createsTexture(desc))
        {
            return PlacementRequirements{};
        }
        const metal4::AutoreleasePool pool;
        return placedRequirements(impl.device, desc);
    }

    Result<Texture> Device::createTexture(const TextureDesc& desc, std::span<const TextureData> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        std::string label = core::checkTextureCreation(impl.core, desc, initial, placement);
        if (!metal4::createsTexture(desc))
        {
            // A 1D texture that asks for RenderTarget is refused whatever its format, so the message names the usage the caller can drop.
            const bool oneRowTarget =
                (desc.type == TextureType::Tex1D || desc.type == TextureType::Tex1DArray) && (desc.usage & TextureUsage::RenderTarget) != TextureUsage::None;
            return std::unexpected(
                Error{
                    ErrorCategory::Unsupported,
                    std::format(
                        "the device cannot create the texture \"{}\" with format {} and type {}{}",
                        label,
                        formatName(desc.format),
                        typeName(desc.type),
                        oneRowTarget ? ": the RenderTarget usage is not supported on a 1D texture, because Metal has no render pass attachment of a 1D type"
                                     : ""
                    ),
                }
            );
        }
        const bool placed = placement.heap.bits != 0;
        const metal4::AutoreleasePool pool;
        PlacementRequirements requirements;
        if (placed)
        {
            requirements = placedRequirements(impl.device, desc);
        }
        core::TextureRecord record = core::prepareCheckedTexture(impl.core, desc, initial, placement, requirements, std::move(label));
        const bool sparse = (desc.usage & TextureUsage::Sparse) != TextureUsage::None;
        // A type Metal does not tile has no tile shape, so it is refused before a native texture exists.
        if (sparse && metal4::sparseTileExtent(impl.device, metal4::textureType(desc.type, desc.samples), metal4::pixelFormat(desc.format)).width == 0)
        {
            return std::unexpected(
                Error{ ErrorCategory::Unsupported, std::format("the device has no sparse tile for a {} texture, \"{}\"", typeName(desc.type), record.label) }
            );
        }
        MTL::TextureDescriptor* descriptor = metal4::textureDescriptor(desc, placed);
        MTL::Texture* texture = nullptr;
        if (placed)
        {
            auto* heap = static_cast<MTL::Heap*>(core::checkedHeap(impl.core, placement.heap).native);
            texture = heap->newTexture(descriptor, placement.offset);
        }
        else
        {
            texture = impl.device->newTexture(descriptor);
        }
        descriptor->release();
        if (texture == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("no device memory for texture \"{}\"", record.label) });
        }
        texture->setLabel(metal4::makeString(record.label));
        if (sparse)
        {
            // Set before the handle exists: the core reads the shape without the pool's lock.
            record.tiles = metal4::measureTiles(impl.device, texture, desc.mips);
        }
        if (joinsResidency(desc.usage, placed, false))
        {
            impl.residency.add(texture);
        }
        if (!initial.empty())
        {
            if (Result<void> uploaded = impl.stager.uploadTexture(impl, record, initial, texture); !uploaded)
            {
                discardTexture(impl, texture, desc.usage, placed);
                return std::unexpected(std::move(uploaded.error()));
            }
        }
        record.native = texture;
        Result<Texture> handle = core::addTexture(impl.core, std::move(record));
        if (!handle)
        {
            discardTexture(impl, texture, desc.usage, placed);
        }
        return handle;
    }

    void Device::destroy(Texture texture) noexcept
    {
        core::destroyTexture(DeviceImpl::of(*this).core, texture);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    namespace {
        bool hasUsage(TextureUsage usage, TextureUsage flag)
        {
            return (usage & flag) != TextureUsage::None;
        }

        bool isEtc2OrEac(Format format)
        {
            switch (format)
            {
            case Format::ETC2RGB8Unorm:
            case Format::ETC2RGB8Unorm_sRGB:
            case Format::ETC2RGBA8Unorm:
            case Format::ETC2RGBA8Unorm_sRGB:
            case Format::EACR11Unorm:
            case Format::EACRG11Unorm: return true;
            default: return false;
            }
        }

        MTL::TextureUsage textureUsage(Format format, TextureUsage usage)
        {
            MTL::TextureUsage native = MTL::TextureUsageUnknown;
            if (hasUsage(usage, TextureUsage::Sampled))
            {
                native |= MTL::TextureUsageShaderRead;
            }
            if (hasUsage(usage, TextureUsage::Storage))
            {
                native |= MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite;
            }
            if (hasUsage(usage, TextureUsage::RenderTarget) || hasUsage(usage, TextureUsage::DepthStencil))
            {
                native |= MTL::TextureUsageRenderTarget;
            }
            // Metal takes no texture usage flag for TextureUsage::AttachmentRead.
            // Metal accepts a view of the sRGB or linear partner without the flag, so only the stencil plane of a
            // depth-stencil format, read through an X32_Stencil8 view of a Sampled texture, needs it. The flag costs
            // bandwidth where it is set, so no other texture carries it.
            if (core::hasStencilPlane(format) && hasUsage(usage, TextureUsage::Sampled))
            {
                native |= MTL::TextureUsagePixelFormatView;
            }
            return native;
        }
    } // namespace

    MTL::TextureType textureType(TextureType type, uint32_t samples)
    {
        switch (type)
        {
        case TextureType::Tex1D: return MTL::TextureType1D;
        case TextureType::Tex1DArray: return MTL::TextureType1DArray;
        case TextureType::Tex2D: return samples > 1 ? MTL::TextureType2DMultisample : MTL::TextureType2D;
        case TextureType::Tex2DArray: return samples > 1 ? MTL::TextureType2DMultisampleArray : MTL::TextureType2DArray;
        case TextureType::Tex3D: return MTL::TextureType3D;
        case TextureType::Cube: return MTL::TextureTypeCube;
        case TextureType::CubeArray: return MTL::TextureTypeCubeArray;
        }
        return MTL::TextureType2D;
    }

    bool createsTexture(const TextureDesc& desc)
    {
        // This predicate covers Metal's descriptor validation beyond the core checks. A missed rule still aborts in Metal.
        // The Metal Shading Language Specification, section 2.9, defines depth textures for 2D and cube types.
        // Probed on Apple M4 Pro (macOS 27.3.1): Metal aborts for every block-compressed format (BC, ASTC, ETC2, EAC) in 1D
        // and 1D array textures, and for ETC2 and EAC in 3D textures. ASTC and BC work in 3D.
        // Metal has no render pass attachment of a 1D texture type: on the same device its validation layer aborts the first render
        // pass that names one ("MTLRenderPassAttachmentDescriptor texture must not be MTLTextureType1D"), so a 1D or 1D array
        // texture that states RenderTarget is refused at creation. A Tex2D of height 1 is the substitute.
        if (desc.type == TextureType::Tex1D || desc.type == TextureType::Tex1DArray)
        {
            if (hasUsage(desc.usage, TextureUsage::RenderTarget))
            {
                return false;
            }
            return !core::isDepthFormat(desc.format) && !core::isBlockCompressed(desc.format);
        }
        if (desc.type == TextureType::Tex3D)
        {
            return !core::isDepthFormat(desc.format) && !isEtc2OrEac(desc.format);
        }
        return true;
    }

    MTL::TextureDescriptor* textureDescriptor(const TextureDesc& desc, bool placed)
    {
        MTL::TextureDescriptor* descriptor = MTL::TextureDescriptor::alloc()->init();
        descriptor->setTextureType(textureType(desc.type, desc.samples));
        descriptor->setPixelFormat(pixelFormat(desc.format));
        descriptor->setWidth(desc.extent.width);
        descriptor->setHeight(desc.extent.height);
        descriptor->setDepth(desc.extent.depth);
        descriptor->setMipmapLevelCount(desc.mips);
        uint32_t arrayLength = 1;
        switch (desc.type)
        {
        case TextureType::Tex1DArray:
        case TextureType::Tex2DArray: arrayLength = desc.layers; break;
        // RojoRHI counts faces, Metal counts cubes.
        case TextureType::Cube:
        case TextureType::CubeArray: arrayLength = desc.layers / 6; break;
        case TextureType::Tex1D:
        case TextureType::Tex2D:
        case TextureType::Tex3D: break;
        }
        descriptor->setArrayLength(arrayLength);
        descriptor->setSampleCount(desc.samples);
        descriptor->setStorageMode(hasUsage(desc.usage, TextureUsage::Transient) ? MTL::StorageModeMemoryless : MTL::StorageModePrivate);
        descriptor->setUsage(textureUsage(desc.format, desc.usage));
        if (placed)
        {
            descriptor->setHazardTrackingMode(MTL::HazardTrackingModeUntracked);
        }
        // A Sparse texture is a placement sparse texture whose tiles map onto 64 KiB pages of a heap.
        if (hasUsage(desc.usage, TextureUsage::Sparse))
        {
            descriptor->setPlacementSparsePageSize(MTL::SparsePageSize64);
        }
        return descriptor;
    }
} // namespace rojoRHI::metal4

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
        case Format::ASTC4x4Unorm: return MTL::PixelFormatASTC_4x4_LDR;
        case Format::ASTC4x4Unorm_sRGB: return MTL::PixelFormatASTC_4x4_sRGB;
        case Format::ASTC5x5Unorm: return MTL::PixelFormatASTC_5x5_LDR;
        case Format::ASTC5x5Unorm_sRGB: return MTL::PixelFormatASTC_5x5_sRGB;
        case Format::ASTC6x6Unorm: return MTL::PixelFormatASTC_6x6_LDR;
        case Format::ASTC6x6Unorm_sRGB: return MTL::PixelFormatASTC_6x6_sRGB;
        case Format::ASTC8x8Unorm: return MTL::PixelFormatASTC_8x8_LDR;
        case Format::ASTC8x8Unorm_sRGB: return MTL::PixelFormatASTC_8x8_sRGB;
        case Format::ETC2RGB8Unorm: return MTL::PixelFormatETC2_RGB8;
        case Format::ETC2RGB8Unorm_sRGB: return MTL::PixelFormatETC2_RGB8_sRGB;
        case Format::ETC2RGBA8Unorm: return MTL::PixelFormatEAC_RGBA8;
        case Format::ETC2RGBA8Unorm_sRGB: return MTL::PixelFormatEAC_RGBA8_sRGB;
        case Format::EACR11Unorm: return MTL::PixelFormatEAC_R11Unorm;
        case Format::EACRG11Unorm: return MTL::PixelFormatEAC_RG11Unorm;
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
        case MTL::PixelFormatASTC_4x4_LDR: return Format::ASTC4x4Unorm;
        case MTL::PixelFormatASTC_4x4_sRGB: return Format::ASTC4x4Unorm_sRGB;
        case MTL::PixelFormatASTC_5x5_LDR: return Format::ASTC5x5Unorm;
        case MTL::PixelFormatASTC_5x5_sRGB: return Format::ASTC5x5Unorm_sRGB;
        case MTL::PixelFormatASTC_6x6_LDR: return Format::ASTC6x6Unorm;
        case MTL::PixelFormatASTC_6x6_sRGB: return Format::ASTC6x6Unorm_sRGB;
        case MTL::PixelFormatASTC_8x8_LDR: return Format::ASTC8x8Unorm;
        case MTL::PixelFormatASTC_8x8_sRGB: return Format::ASTC8x8Unorm_sRGB;
        case MTL::PixelFormatETC2_RGB8: return Format::ETC2RGB8Unorm;
        case MTL::PixelFormatETC2_RGB8_sRGB: return Format::ETC2RGB8Unorm_sRGB;
        case MTL::PixelFormatEAC_RGBA8: return Format::ETC2RGBA8Unorm;
        case MTL::PixelFormatEAC_RGBA8_sRGB: return Format::ETC2RGBA8Unorm_sRGB;
        case MTL::PixelFormatEAC_R11Unorm: return Format::EACR11Unorm;
        case MTL::PixelFormatEAC_RG11Unorm: return Format::EACRG11Unorm;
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

    core::FormatTable withBCSupport(core::FormatTable table, bool supportsBC)
    {
        if (!supportsBC)
        {
            for (uint32_t value = 0; value < core::kFormatCount; ++value)
            {
                if (core::isBcFormat(static_cast<Format>(value)))
                {
                    table[value] = FormatCapabilities{};
                }
            }
        }
        return table;
    }

    core::FormatTable metalFormatTable(MTL::Device* device)
    {
        // Chapter 15 part 3 gives every BC format BC1's sampled and filterLinear row. The core ceiling supplies it where the
        // device reports supportsBCTextureCompression, which macOS's floor requires and iOS's does not; without it the BC
        // formats report nothing. Sparse residency is reported per device below.
        const bool bc = device->supportsBCTextureCompression();
        core::FormatTable table = withBCSupport(core::formatCeilings(), bc);
        for (uint32_t value = 0; value < core::kFormatCount; ++value)
        {
            if (!bc && core::isBcFormat(static_cast<Format>(value)))
            {
                continue; // Already reported as nothing; the device is not asked about a format it lacks.
            }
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
