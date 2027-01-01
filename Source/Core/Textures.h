//----------------------------------------------------------------------------------------------------------------------
/// @file Textures.h
/// @brief Declares the checks of the texture, view and sampler rules of chapter 04 and the reservation of caller-owned heap slot ranges.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Records.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace rojoRHI::core {
    Extent3D mipExtent(const Extent3D& extent, uint32_t mip);

    // The one site of the description rules that creation and the placement query share.
    void checkTextureDesc(const DeviceCore& core, const TextureDesc& desc);

    // The description and label rules, and the texture is not Sparse.
    void checkTextureRequirementsQuery(const DeviceCore& core, const TextureDesc& desc);

    // The description, initial-data, label and requirement-independent placement rules; returns the resolved label. A
    // backend that may refuse a texture before sizing calls it first in `createTexture`, then `prepareCheckedTexture`.
    std::string checkTextureCreation(DeviceCore& core, const TextureDesc& desc, std::span<const TextureData> initial, const Placement& placement);

    // Builds a texture record from a label `checkTextureCreation` returned and checks a placed texture against
    // `requirements`; the record has no native payload yet.
    TextureRecord prepareCheckedTexture(
        DeviceCore& core,
        const TextureDesc& desc,
        std::span<const TextureData> initial,
        const Placement& placement,
        const PlacementRequirements& requirements,
        std::string label
    );

    // Runs `checkTextureCreation` and `prepareCheckedTexture` together. A backend that does not refuse before sizing
    // calls it first in `createTexture`; the record has no native payload yet.
    TextureRecord prepareTexture(
        DeviceCore& core, const TextureDesc& desc, std::span<const TextureData> initial, const Placement& placement, const PlacementRequirements& requirements
    );

    // A full native table is `OutOfMemory`, counting and tracking nothing; the caller still owns `record.native` and
    // releases it.
    Result<Texture> addTexture(DeviceCore& core, TextureRecord record);

    // Deferred as `DeviceCore::destroy` is.
    void destroyTexture(DeviceCore& core, Texture texture);

    // Every entry that takes a texture other than as a color attachment, a resolve target or in a barrier asks it.
    void checkNotSwapchainImage(bool swapchainImage, std::string_view label, std::string_view use);

    void checkNotSwapchainImage(const TextureRecord& texture, std::string_view use);

    // The one site of the subresource range rules, shared by views and barriers.
    void checkSubresourceRange(const TextureRecord& texture, const SubresourceRange& range);

    // The record's address is stable while the texture lives. A backend calls it first in `createView`, then `addView`.
    const TextureRecord& checkView(DeviceCore& core, Texture texture, const TextureViewDesc& desc);

    // A full heap is `OutOfMemory`, counting nothing; the caller still owns `native` and releases it. Otherwise the slot's
    // payload goes to the `view` retire hook when the slot retires or the device is destroyed.
    Result<ViewIndex> addView(DeviceCore& core, Texture texture, void* native);

    // Undoes `addView` when the backend's descriptor write fails before the slot is returned to the caller: decrements
    // the texture's view count and returns the slot to the free list at once without frame deferral.
    // `descriptorWrites` returns to what it was; `nativeCreateCalls` keeps the native call made.
    void abandonView(DeviceCore& core, ViewIndex view);

    // Asks the rules of `checkView` as one question. A backend calls it first in `writeView`, then `placeView`.
    const TextureRecord& checkViewWrite(DeviceCore& core, IndexRange range, uint32_t index, Texture texture, const TextureViewDesc& desc);

    // The replaced payload goes to the `view` retire hook once the open frame, or the next, retires. Returns false, placing
    // nothing, when a racing release took the range after the check; the caller then still owns `native` and releases it.
    bool placeView(DeviceCore& core, IndexRange range, uint32_t index, Texture texture, void* native);

    // Deferred to the retirement of the open frame, or of the next one.
    void destroyView(DeviceCore& core, ViewIndex view);
} // namespace rojoRHI::core

namespace rojoRHI::core {
    constexpr SamplerFilter samplerMagFilter(const SamplerDesc& desc)
    {
        return desc.magFilter.value_or(desc.filter);
    }

    constexpr SamplerAddress samplerAddressV(const SamplerDesc& desc)
    {
        return desc.addressV.value_or(desc.address);
    }

    constexpr SamplerAddress samplerAddressW(const SamplerDesc& desc)
    {
        return desc.addressW.value_or(desc.address);
    }

    // Returns the resolved label (an empty label becomes "rojorhi.sampler.unnamed").
    std::string checkSampler(DeviceCore& core, const SamplerDesc& desc);

    // A full heap is `OutOfMemory` and the caller keeps `native`; otherwise the slot owns it until the `sampler` retire hook.
    Result<SamplerIndex> addSampler(DeviceCore& core, void* native);

    // Undoes `addSampler` when the backend's descriptor write fails before the slot is returned to the caller: returns
    // the slot to the free list at once without frame deferral.
    // `descriptorWrites` returns to what it was; `nativeCreateCalls` keeps the native call made.
    void abandonSampler(DeviceCore& core, SamplerIndex sampler);

    // The slot frees when the open frame, or the next one, retires.
    void destroySampler(DeviceCore& core, SamplerIndex sampler);

    // Returns the resolved label (an empty label becomes "rojorhi.sampler.unnamed").
    std::string checkSamplerWrite(DeviceCore& core, IndexRange range, uint32_t index, const SamplerDesc& desc);

    // The replaced payload goes to the `sampler` retire hook once the open frame, or the next one, retires. False when a racing
    // release took the range after the check: nothing is placed and the caller keeps `native`.
    bool placeSampler(DeviceCore& core, IndexRange range, uint32_t index, void* native);

#if defined(ROJORHI_VULKAN_SETS)
    // As `placeSampler`, but the replaced payload, or null, is the caller's to release at once: the retire hook never
    // sees it. Empty where `placeSampler` returns false.
    std::optional<void*> placeSamplerNow(DeviceCore& core, IndexRange range, uint32_t index, void* native);
#endif
} // namespace rojoRHI::core

namespace rojoRHI::core {
    Result<IndexRange> reserveViews(DeviceCore& core, uint32_t count);

    Result<IndexRange> reserveSamplers(DeviceCore& core, uint32_t count);

    // The slots free when the open frame, or the next one, retires; the textures they described stop counting those views.
    void releaseRange(DeviceCore& core, IndexRange range);
} // namespace rojoRHI::core
