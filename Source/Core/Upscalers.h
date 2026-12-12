//----------------------------------------------------------------------------------------------------------------------
/// @file Upscalers.h
/// @brief Declares the preparation of an upscaler's record and the checks of the upscaling rules of chapter 12, shared by every backend.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"

#include <string_view>

namespace rojoRHI::core {
    // Resolves `Auto` to the device's first kind; an unlisted kind is an error, never a substitution. Allocates nothing: the
    // backend stores its native object in `UpscalerRecord::native`, then allocates the record, so the payload is in place
    // before the handle exists.
    Result<UpscalerRecord> prepareUpscaler(DeviceCore& core, const UpscalerDesc& desc);

    // The smallest content, per axis, whose scale to the output stays within `maxScale` (output over input): at least 1 by 1
    // and at most `input`. MetalFX's range on Metal 4, and Null's model of it.
    Extent2D smallestContent(Extent2D input, Extent2D output, float maxScale);

    // The checked `Device::minInputContent`: the upscaler is live; returns its record's value.
    Extent2D minInputContent(DeviceCore& core, Upscaler upscaler);

    // Forms a scope named `params.label`, or `rojorhi.upscale.unnamed`. Release checks nothing, and locks only where
    // copying the label claims a frame-arena page.
    void upscale(CommandListCore& list, Upscaler upscaler, const UpscaleParams& params);

    // VU-rojo-upscale-0017: while an XeSS upscaler lives in the process, `call`, which reaches XeSS, runs on the thread that
    // created the first of them. Debug only; Release checks nothing and keeps no state.
    void checkXessThread(std::string_view call);

    // Counts a created upscaler of `kind` if it is XeSS, the first one fixing the process's XeSS thread; the backend calls
    // it once the record is allocated; a backend that never lists XeSS need not. Debug only.
    void noteUpscalerCreated(UpscalerKind kind);

    // Checks the thread of an XeSS upscaler's release (`call` names it) and uncounts it; the last release frees the
    // thread. Called by the device core as it releases an upscaler's record. Debug only.
    void noteUpscalerReleased(const UpscalerRecord& record, std::string_view call);
} // namespace rojoRHI::core
