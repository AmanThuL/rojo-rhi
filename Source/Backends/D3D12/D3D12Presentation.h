//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Presentation.h
/// @brief Declares the native state of a D3D12 swapchain, device presentation state and present-mode seam, and the FidelityFX runtime and upscaler payload.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Resources.h"

#include <api/include/ffx_api.h>
#include <dxgi1_6.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
    struct SwapchainImpl;
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    struct PresentFlags
    {
        UINT interval = 1;
        UINT flags = 0;
        UINT swapchainFlags = 0; // Creation and every `ResizeBuffers` take them.
    };

    // Held until the swapchain is freed: once `Device::beginFrame` has waited for the frame that destroyed it, at the
    // creation of a new swapchain on its window, or at device destruction. Each image's payload is that of the texture
    // `Swapchain::acquire` returns for it: it borrows the back buffer and its render-target view, and the texture's
    // retirement releases nothing of it.
    struct SwapchainNative
    {
        Com<IDXGISwapChain3> swapchain;                      // Flip model.
        HANDLE waitable = nullptr;                           // Closed when freed.
        Com<ID3D12DescriptorHeap> targets;                   // CPU-only: one render-target view per back buffer.
        std::vector<std::unique_ptr<TexturePayload>> images; // One reference to each back buffer.
        PresentFlags present;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        HRESULT presented = S_OK; // The D3D12 tests read it for occlusion.
        std::mutex mutex;         // Guards the back buffers of `images`; a leaf, never held across a wait.
    };

    // The frame is the open frame when it was destroyed, or the last ended one between frames.
    struct RetiredSwapchain
    {
        uint64_t frame = 0;
        std::unique_ptr<SwapchainImpl> swapchain;
    };

    // Each destroyed swapchain is freed once `Device::beginFrame` has waited for its frame. A window takes one
    // swapchain at a time, so a new swapchain on a destroyed one's window frees that one first, once the graphics queue
    // signals `fence` after its presents.
    struct Presentation
    {
        std::mutex mutex; // Guards every member; a leaf.
        std::vector<std::unique_ptr<SwapchainImpl>> swapchains;
        std::vector<RetiredSwapchain> retired; // In the order they were destroyed.
        Com<ID3D12Fence> fence;                // Signalled before a window is reused.
        uint64_t signalled = 0;
    };

    // `Fifo` presents with interval 1, `Mailbox` with 0, `Immediate` with 0 and DXGI_PRESENT_ALLOW_TEARING on a
    // swapchain created with DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING; every mode creates the swapchain with
    // DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT. `Immediate` without tearing is `Unsupported`.
    Result<PresentFlags> presentFlags(PresentMode mode, bool tearingSupported);

    // As chapter 11 maps it.
    DXGI_COLOR_SPACE_TYPE colorSpaceOf(ColorSpace colorSpace);

    // S_OK, or DXGI_STATUS_OCCLUDED for a window the display does not show.
    bool presentSucceeded(HRESULT result);

    // Once `Device::beginFrame` has waited for frame `waited`.
    void freePassedSwapchains(DeviceImpl& impl, uint64_t waited);

    // At device destruction, once no queue holds work; the presentation fence goes too.
    void releaseSwapchains(DeviceImpl& impl);
} // namespace rojoRHI::d3d12

struct NVSDK_NGX_Handle;
struct NVSDK_NGX_Parameter;
struct _xess_context_handle_t;

namespace rojoRHI::d3d12 {
    // Holds one reference from `LoadLibraryExW`, which `unloadFidelityFx` releases.
    struct FidelityFx
    {
        HMODULE module = nullptr;
        PfnFfxCreateContext create = nullptr;
        PfnFfxDestroyContext destroy = nullptr;
        PfnFfxConfigure configure = nullptr;
        PfnFfxQuery query = nullptr;
        PfnFfxDispatch dispatch = nullptr;
    };

    // Empty when no FidelityFX runtime loaded beside the executable.
    struct FsrRuntime
    {
        std::optional<FidelityFx> fidelityFx;
    };

    // The upscalers a device lists, in the order `Capabilities::upscalers` gives them; the capabilities view its storage.
    struct UpscalerList
    {
        std::array<UpscalerSupport, 3> entries = {}; // The listed kinds; the first `count` are valid.
        size_t count = 0;                            // How many kinds are listed.
    };

    // The native payload of an upscaler record: its kind, the vendor context of that kind, and the backend-owned inputs a
    // DLSS or XeSS upscale binds in place of a null exposure or reactive texture. It is allocated at creation, counted in
    // `cpuAllocations`, fixed until retirement except for the XeSS values last set, which only the one upscale an upscaler
    // records per frame writes (VU-rojo-upscale-0008), and freed by `retireUpscaler`.
    struct UpscalerPayload
    {
        UpscalerKind kind = UpscalerKind::FSR;         // The kind created; never `Auto`.
        ffxContext fsr = nullptr;                      // The FidelityFX upscale context of an FSR upscaler.
        NVSDK_NGX_Handle* dlss = nullptr;              // The NGX DLSS feature of a DLSS upscaler.
        NVSDK_NGX_Parameter* dlssParameters = nullptr; // The parameter map the DLSS feature was created and is evaluated with.
        _xess_context_handle_t* xess = nullptr;        // The XeSS context of an XeSS upscaler.
        Com<ID3D12Resource> exposure;                  // A 1x1 `R16_FLOAT` of 1.0 for a null `exposure`; null when unused.
        Com<ID3D12Resource> mask;                      // An `R8_UNORM` of zeros at the input extent for a null `reactive`.
        float exposureMultiplier = 1.0f;               // The XeSS exposure multiplier last set: the inverse pre-exposure.
        float velocityScaleX = 1.0f;                   // The XeSS velocity scale last set along x: `motionScaleX`.
        float velocityScaleY = 1.0f;                   // The XeSS velocity scale last set along y: `motionScaleY`.
        Extent2D minContent = {};                      // The smallest content the chosen DLSS mode or XeSS setting takes.
    };

    // Loads `amd_fidelityfx_loader_dx12.dll` from `directory`, searching its dependencies there and in the default
    // directories, and resolves `ffxCreateContext`, `ffxDestroyContext`, `ffxConfigure`, `ffxQuery` and `ffxDispatch`.
    // Returns nothing, and holds no module, when the file is not there, does not load or misses an entry point.
    std::optional<FidelityFx> loadFidelityFx(std::wstring_view directory);

    // Once, after every upscale context has retired.
    void unloadFidelityFx(FsrRuntime& runtime);

    // Under the process-wide FidelityFX mutex, a leaf every query, create and destroy call into the runtime takes: the
    // loader is one per process and documents no thread safety.
    bool fsrAvailable(const FidelityFx& fidelityFx, ID3D12Device12& device);

    // An interval of input scales, an input extent over the output extent per axis.
    struct ScaleRange
    {
        float min = 1.0f; // The smallest scale.
        float max = 1.0f; // The largest scale.
    };

    // Returns the widest interval of `ranges`, the input scales of an upscaler's quality modes, that ends at the largest scale
    // any of them reaches and is covered without a gap: a scale between two modes that neither takes is never listed. Empty
    // `ranges` give the interval [0, 0].
    ScaleRange contiguousScales(std::span<const ScaleRange> ranges);

    // Creates a `width` by `height` 2D texture of `format`, every texel of which holds the `texel` bytes, named `label`, for an
    // upscale to read in place of a null input: a committed resource the stager fills and leaves in
    // `D3D12_BARRIER_LAYOUT_SHADER_RESOURCE`. Counts one `nativeCreateCalls`; a failed native call is `d3d12::failure`'s error.
    Result<Com<ID3D12Resource>> createUpscaleInput(
        DeviceImpl& impl, DXGI_FORMAT format, uint32_t width, uint32_t height, std::span<const std::byte> texel, std::string_view label
    );

    // Fills the device's upscaler list from the runtimes it loaded and returns it: DLSS first on an NVIDIA adapter, then
    // FSR, then DLSS elsewhere, then XeSS last, each available kind with its input scale range. `Auto` creates the first,
    // never XeSS (VU-rojo-upscale-0017). The span views `impl`'s storage.
    std::span<const UpscalerSupport> listUpscalers(DeviceImpl& impl);

    // Destroys the vendor context of a retiring upscaler record, releases the backend-owned inputs and frees the payload.
    // `context` is the `DeviceImpl`; a null payload is skipped. It runs under the upscaler pool's lock and takes the mutex
    // of the kind's runtime. Logs and aborts, in every build, when the runtime refuses the destruction.
    void retireUpscaler(void* context, core::UpscalerRecord& record);
} // namespace rojoRHI::d3d12
