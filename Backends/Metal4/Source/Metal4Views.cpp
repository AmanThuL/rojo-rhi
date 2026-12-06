//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Views.cpp
/// @brief Implements the view, sampler and reserved-range entries of the Metal 4 backend and the hooks of their slots.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Views.h"

#include <rojoRHI/RHI.h>

#include "Base/Log.h"
#include "Core/DeviceCore.h"
#include "Core/Label.h"
#include "Core/Ranges.h"
#include "Core/Records.h"
#include "Core/Samplers.h"
#include "Core/Textures.h"
#include "Metal4Common.h"
#include "Metal4Device.h"
#include "Metal4Formats.h"
#include "Metal4PipelineState.h"
#include "Metal4TextureDescriptor.h"

#include <Metal/Metal.hpp>

#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI {
    namespace {
        // Fatal in every build: chapter 04 makes a refused write fatal.
        [[noreturn]] void refused(std::string_view what)
        {
            ROJORHI_LOG_FATAL("Metal refused to create {}", what);
            std::abort();
        }

        void writeId(MTL::Buffer* table, uint32_t slot, MTL::ResourceID id)
        {
            static_cast<MTL::ResourceID*>(table->contents())[slot] = id;
        }

        // Returns +1: the texture itself, retained, when the view has its type, pixel format and whole range; null when
        // Metal refuses. The caller holds an autorelease pool.
        MTL::Texture* newView(const core::TextureRecord& texture, const TextureViewDesc& desc)
        {
            auto* parent = static_cast<MTL::Texture*>(texture.native);
            const SubresourceRange& range = desc.range;
            const uint32_t mips = range.mipCount == kAllMips ? texture.mips - range.baseMip : range.mipCount;
            const uint32_t layers = range.layerCount == kAllLayers ? texture.layers - range.baseLayer : range.layerCount;
            // Only D32FloatS8 has a stencil plane to view, and Metal samples it through an X32_Stencil8 view.
            const MTL::PixelFormat format = desc.aspect == TextureAspect::Stencil
                                                ? MTL::PixelFormatX32_Stencil8
                                                : metal4::pixelFormat(desc.format == Format::Undefined ? texture.format : desc.format);
            const MTL::TextureType type = metal4::textureType(desc.type, texture.samples);
            const bool whole = range.baseMip == 0 && mips == texture.mips && range.baseLayer == 0 && layers == texture.layers;
            if (whole && format == metal4::pixelFormat(texture.format) && type == metal4::textureType(texture.type, texture.samples))
            {
                parent->retain();
                return parent;
            }
            // Slices of cube types count faces, as RojoRHI's layers do.
            MTL::Texture* view = parent->newTextureView(format, type, NS::Range::Make(range.baseMip, mips), NS::Range::Make(range.baseLayer, layers));
            if (view != nullptr)
            {
                view->setLabel(metal4::makeString(std::format("{}.view", texture.label)));
            }
            return view;
        }

        // Returns +1, or null when Metal refuses. The caller holds an autorelease pool.
        MTL::SamplerState* newSampler(DeviceImpl& impl, const SamplerDesc& desc)
        {
            MTL::SamplerDescriptor* descriptor = metal4::samplerDescriptor(desc, core::resolveLabel(desc.label, "rojorhi.sampler.unnamed"));
            MTL::SamplerState* sampler = impl.device->newSamplerState(descriptor);
            descriptor->release();
            return sampler;
        }

        MTL::SamplerMinMagFilter minMagFilter(SamplerFilter filter)
        {
            return filter == SamplerFilter::Nearest ? MTL::SamplerMinMagFilterNearest : MTL::SamplerMinMagFilterLinear;
        }

        MTL::SamplerMipFilter mipFilter(SamplerFilter filter)
        {
            return filter == SamplerFilter::Nearest ? MTL::SamplerMipFilterNearest : MTL::SamplerMipFilterLinear;
        }

        MTL::SamplerAddressMode addressMode(SamplerAddress address)
        {
            switch (address)
            {
            case SamplerAddress::Repeat: return MTL::SamplerAddressModeRepeat;
            case SamplerAddress::MirrorRepeat: return MTL::SamplerAddressModeMirrorRepeat;
            case SamplerAddress::ClampToEdge: return MTL::SamplerAddressModeClampToEdge;
            case SamplerAddress::ClampToBorder: return MTL::SamplerAddressModeClampToBorderColor;
            }
            return MTL::SamplerAddressModeRepeat;
        }

        MTL::SamplerBorderColor borderColor(SamplerBorder border)
        {
            switch (border)
            {
            case SamplerBorder::TransparentBlack: return MTL::SamplerBorderColorTransparentBlack;
            case SamplerBorder::OpaqueBlack: return MTL::SamplerBorderColorOpaqueBlack;
            case SamplerBorder::OpaqueWhite: return MTL::SamplerBorderColorOpaqueWhite;
            }
            return MTL::SamplerBorderColorTransparentBlack;
        }
    } // namespace

    namespace metal4 {
        MTL::SamplerDescriptor* samplerDescriptor(const SamplerDesc& desc, std::string_view label)
        {
            constexpr float kNoUpperLodClamp = 1000.0f;
            const SamplerAddress addressV = core::samplerAddressV(desc);
            const SamplerAddress addressW = core::samplerAddressW(desc);
            MTL::SamplerDescriptor* descriptor = MTL::SamplerDescriptor::alloc()->init();
            descriptor->setMinFilter(minMagFilter(desc.filter));
            descriptor->setMagFilter(minMagFilter(core::samplerMagFilter(desc)));
            descriptor->setMipFilter(mipFilter(desc.mipFilter));
            descriptor->setSAddressMode(addressMode(desc.address));
            descriptor->setTAddressMode(addressMode(addressV));
            descriptor->setRAddressMode(addressMode(addressW));
            descriptor->setLodMinClamp(desc.minLod);
            descriptor->setLodMaxClamp(desc.maxLod >= kNoUpperLodClamp ? std::numeric_limits<float>::max() : desc.maxLod);
            if (desc.address == SamplerAddress::ClampToBorder || addressV == SamplerAddress::ClampToBorder || addressW == SamplerAddress::ClampToBorder)
            {
                descriptor->setBorderColor(borderColor(desc.border));
            }
            descriptor->setMaxAnisotropy(desc.maxAnisotropy);
            if (desc.compareEnable)
            {
                descriptor->setCompareFunction(compareFunction(desc.compare));
            }
            descriptor->setSupportArgumentBuffers(true);
            descriptor->setLabel(makeString(label));
            return descriptor;
        }

        void retireView([[maybe_unused]] void* context, void* native)
        {
            if (native == nullptr)
            {
                return;
            }
            const AutoreleasePool pool;
            static_cast<MTL::Texture*>(native)->release();
        }

        void retireSampler([[maybe_unused]] void* context, void* native)
        {
            if (native == nullptr)
            {
                return;
            }
            const AutoreleasePool pool;
            static_cast<MTL::SamplerState*>(native)->release();
        }
    } // namespace metal4

    Result<ViewIndex> Device::createView(Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::TextureRecord& record = core::checkView(impl.core, texture, desc);
        const metal4::AutoreleasePool pool;
        MTL::Texture* view = newView(record, desc);
        if (view == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, std::format("Metal refused a view of texture \"{}\"", record.label) });
        }
        const MTL::ResourceID id = view->gpuResourceID();
        Result<ViewIndex> index = core::addView(impl.core, texture, view);
        if (!index)
        {
            view->release();
            return index;
        }
        writeId(impl.viewTable, std::to_underlying(*index), id);
        return index;
    }

    void Device::writeView(IndexRange range, uint32_t index, Texture texture, const TextureViewDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const core::TextureRecord& record = core::checkViewWrite(impl.core, range, index, texture, desc);
        const metal4::AutoreleasePool pool;
        MTL::Texture* view = newView(record, desc);
        if (view == nullptr)
        {
            refused(std::format("a view of texture \"{}\" for slot {}", record.label, range.base + index));
        }
        const MTL::ResourceID id = view->gpuResourceID();
        if (!core::placeView(impl.core, range, index, texture, view))
        {
            // A racing release took the range after the check; the slot is not written.
            view->release();
            return;
        }
        writeId(impl.viewTable, range.base + index, id);
    }

    void Device::destroy(ViewIndex view) noexcept
    {
        core::destroyView(DeviceImpl::of(*this).core, view);
    }

    Result<IndexRange> Device::reserveViews(uint32_t count) noexcept
    {
        return core::reserveViews(DeviceImpl::of(*this).core, count);
    }

    Result<SamplerIndex> Device::createSampler(const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkSampler(impl.core, desc);
        const metal4::AutoreleasePool pool;
        MTL::SamplerState* sampler = newSampler(impl, desc);
        if (sampler == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::OutOfMemory, "Metal refused a sampler state" });
        }
        const MTL::ResourceID id = sampler->gpuResourceID();
        Result<SamplerIndex> index = core::addSampler(impl.core, sampler);
        if (!index)
        {
            sampler->release();
            return index;
        }
        writeId(impl.samplerTable, std::to_underlying(*index), id);
        return index;
    }

    void Device::writeSampler(IndexRange range, uint32_t index, const SamplerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkSamplerWrite(impl.core, range, index, desc);
        const metal4::AutoreleasePool pool;
        MTL::SamplerState* sampler = newSampler(impl, desc);
        if (sampler == nullptr)
        {
            refused(std::format("a sampler state for slot {}", range.base + index));
        }
        const MTL::ResourceID id = sampler->gpuResourceID();
        if (!core::placeSampler(impl.core, range, index, sampler))
        {
            // A racing release took the range after the check; the slot is not written.
            sampler->release();
            return;
        }
        writeId(impl.samplerTable, range.base + index, id);
    }

    void Device::destroy(SamplerIndex sampler) noexcept
    {
        core::destroySampler(DeviceImpl::of(*this).core, sampler);
    }

    Result<IndexRange> Device::reserveSamplers(uint32_t count) noexcept
    {
        return core::reserveSamplers(DeviceImpl::of(*this).core, count);
    }

    void Device::release(IndexRange range) noexcept
    {
        core::releaseRange(DeviceImpl::of(*this).core, range);
    }
} // namespace rojoRHI
