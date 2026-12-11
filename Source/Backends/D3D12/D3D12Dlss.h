//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Dlss.h
/// @brief Declares how the D3D12 backend initializes NGX for a device, lists DLSS, creates DLSS features and records them.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Presentation.h"

#include <string>
#include <string_view>

namespace rojoRHI {
    struct CommandListImpl;
}

namespace rojoRHI::d3d12 {
    // Whether the DLSS SDK was compiled into this build: the build defines `ROJORHI_D3D12_DLSS` when `xmake setup` fetched it.
#if defined(ROJORHI_D3D12_DLSS)
    inline constexpr bool kDlssCompiledIn = true;
#else
    inline constexpr bool kDlssCompiledIn = false;
#endif

    // The file name of the DLSS runtime, which NGX loads from beside the executable.
    inline constexpr std::wstring_view kDlssRuntimeName = L"nvngx_dlss.dll";

    // What a device keeps of NGX: whether DLSS is available on its adapter, which fixes the listing at creation, and whether
    // NGX was initialized for the device, which the first device on an adapter does at creation, any other at its first DLSS
    // upscaler, under the NGX mutex, and `shutdownDlss` undoes. The listed input scales are what DLSS's quality modes cover without a gap, 0.5 to 1, ultra
    // performance taking a third alone; `NGX_DLSS_GET_OPTIMAL_SETTINGS` reported them, and a [d3d12] case checks them.
    struct DlssRuntime
    {
        bool available = false;     // NGX, initialized for a device on the adapter, reported DLSS available.
        bool initialized = false;   // NGX was initialized for the device; guarded by the NGX mutex.
        float minInputScale = 0.5f; // The smallest render extent over the output extent the modes take without a gap.
        float maxInputScale = 1.0f; // The largest.
        std::wstring directory;     // The directory NGX loads `nvngx_dlss.dll` from: the executable's.
        std::wstring dataPath;      // The writable application data path NGX is given: the temporary directory.
        std::string projectId;      // `DeviceDesc::applicationId`, or RojoRHI's own when that is empty.
    };

    // Reads whether DLSS is available on `impl`'s adapter when DLSS is compiled in, the adapter is an NVIDIA one and
    // `nvngx_dlss.dll` sits in `directory`; otherwise returns a runtime that lists nothing. Initializing NGX costs seconds, so
    // the process probes each adapter once: the first device on it initializes NGX and reads `SuperSampling.Available` and
    // `SuperSampling.NeedsUpdatedDriver`, and later devices take that answer. Each NGX call runs under the process-wide NGX
    // mutex, a leaf, since NGX documents no thread safety. A refusal logs a warning and leaves DLSS unavailable. NGX serves
    // one device of the process at a time: a device that lists DLSS holds it until `shutdownDlss`, and a device created while
    // another holds it lists no DLSS for its life, with a warning.
    DlssRuntime loadDlss(DeviceImpl& impl, std::wstring_view directory, std::string_view applicationId);

    // Shuts NGX down for `impl`'s device when it was initialized for it, releases the device's hold on NGX, and empties the runtime. The device calls it once,
    // after every DLSS feature has retired and before the device is released.
    void shutdownDlss(DeviceImpl& impl);

    // Creates the DLSS feature of `record` into `payload`: NGX's initialization for the device when it is the first, a
    // parameter map, the quality mode whose render range holds the input extent, and the feature, recorded on a command list
    // of its own and executed and waited for on a queue of its own. Returns `Unsupported` when no mode takes the extent, the
    // output format is sRGB, NGX does not initialize for the device, or NGX refuses the description,
    // `OutOfMemory` when it runs out of memory and `DriverFailure` otherwise.
    Result<void> createDlss(DeviceImpl& impl, const core::UpscalerRecord& record, UpscalerPayload& payload);

    // Releases the DLSS feature and the parameter map of `payload` under the NGX mutex. Logs and aborts, in every build,
    // when NGX refuses.
    void destroyDlss(UpscalerPayload& payload, std::string_view label);

    // Records the DLSS evaluation of `params` for `payload` on `list`, under the process-wide NGX lock. Logs and aborts, in every
    // build, when NGX refuses.
    void recordDlss(CommandListImpl& list, UpscalerPayload& payload, const UpscaleParams& params);
} // namespace rojoRHI::d3d12
