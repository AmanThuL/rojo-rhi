//----------------------------------------------------------------------------------------------------------------------
/// @file Samplers.h
/// @brief Declares the checks of the sampler rules of chapter 04, shared by every backend.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"

#include <cstdint>
#include <string>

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
} // namespace rojoRHI::core
