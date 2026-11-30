//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Xess.h
/// @brief Declares how the D3D12 backend loads the XeSS runtime, lists XeSS, creates XeSS contexts and records them.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Upscaler.h"

#if defined(ROJORHI_D3D12_XESS)
#include <xess/xess_d3d12.h>
#endif

#include <optional>
#include <string_view>

namespace rojoRHI {
    struct CommandListImpl;
}

namespace rojoRHI::d3d12 {
    // Whether the XeSS SDK was compiled into this build: the build defines `ROJORHI_D3D12_XESS` when `xmake setup` fetched it.
#if defined(ROJORHI_D3D12_XESS)
    inline constexpr bool kXessCompiledIn = true;
#else
    inline constexpr bool kXessCompiledIn = false;
#endif

    // The file name of the XeSS runtime, loaded from beside the executable.
    inline constexpr std::wstring_view kXessRuntimeName = L"libxess.dll";

#if defined(ROJORHI_D3D12_XESS)
    // The XeSS runtime module, `libxess.dll`, and the entry points the backend calls. The module holds one reference from
    // `LoadLibraryExW`, which `unloadXess` releases.
    struct XessEntries
    {
        HMODULE module = nullptr;                                                // The runtime module.
        decltype(&xessGetVersion) getVersion = nullptr;                          // `xessGetVersion`.
        decltype(&xessD3D12CreateContext) createContext = nullptr;               // `xessD3D12CreateContext`.
        decltype(&xessD3D12Init) init = nullptr;                                 // `xessD3D12Init`.
        decltype(&xessD3D12Execute) execute = nullptr;                           // `xessD3D12Execute`.
        decltype(&xessDestroyContext) destroyContext = nullptr;                  // `xessDestroyContext`.
        decltype(&xessGetOptimalInputResolution) optimalInput = nullptr;         // `xessGetOptimalInputResolution`.
        decltype(&xessSetMaxResponsiveMaskValue) setMaxResponsiveMask = nullptr; // `xessSetMaxResponsiveMaskValue`.
        decltype(&xessSetExposureMultiplier) setExposureMultiplier = nullptr;    // `xessSetExposureMultiplier`.
        decltype(&xessSetVelocityScale) setVelocityScale = nullptr;              // `xessSetVelocityScale`.
    };
#else
    // The XeSS entry points of a build without the XeSS SDK: none.
    struct XessEntries
    {
    };
#endif

    // What a device keeps of the XeSS runtime: the module it opened at creation, whether a context could be created on the
    // device, and the input scale range its quality settings span.
    struct XessRuntime
    {
        std::optional<XessEntries> entries; // The runtime and its entry points; empty when none loaded.
        bool available = false;             // A probe context was created on the device.
        float minInputScale = 1.0f;         // The smallest input extent over the output extent the quality settings take.
        float maxInputScale = 1.0f;         // The largest.
    };

    // Loads `libxess.dll` from `directory` when XeSS is compiled in, resolves its entry points and probes `device` with a
    // context made and destroyed under the process-wide XeSS mutex, a leaf, since XeSS documents no thread safety; the probe
    // also reads the input scale range of the quality settings. Returns an empty runtime when the file is not there; a file
    // that does not load, misses an entry point or refuses the device logs a warning and lists nothing.
    XessRuntime loadXess(ID3D12Device12& device, std::wstring_view directory);

    // Frees the runtime module of `runtime`, if one loaded, and empties it. The device calls it once, after every XeSS context
    // has retired.
    void unloadXess(XessRuntime& runtime);

    // Creates and initializes the XeSS context of `record` into `payload`, with the quality setting whose input range holds
    // the input extent, the backend-owned exposure and mask it binds for null inputs, and the responsive mask clamp at 1.
    // Returns `Unsupported` when no setting takes the extent, the output format is sRGB or not the color format, or XeSS
    // refuses the description, `OutOfMemory` when it runs out of memory and `DriverFailure` otherwise.
    Result<void> createXess(DeviceImpl& impl, const core::UpscalerRecord& record, UpscalerPayload& payload);

    // Destroys the XeSS context of `payload` under the XeSS mutex. Logs and aborts, in every build, when XeSS refuses.
    void destroyXess(DeviceImpl& impl, UpscalerPayload& payload, std::string_view label);

    // Records the XeSS execution of `params` for `payload` on `list`, setting the exposure multiplier and the velocity scale
    // first when the pre-exposure or the motion scale changed, with no lock (ADR 0020). Logs and aborts, in every build, when XeSS refuses.
    void recordXess(CommandListImpl& list, UpscalerPayload& payload, const UpscaleParams& params);
} // namespace rojoRHI::d3d12
