//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Dlss.cpp
/// @brief Implements NGX's initialization for a device, the DLSS capability, DLSS feature creation, release and evaluation.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Dlss.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Presentation.h"
#include "D3D12Resources.h"

#if defined(ROJORHI_D3D12_DLSS)
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#endif

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
#if defined(ROJORHI_D3D12_DLSS)
    namespace {
        // The project identifier NGX is initialized with when `DeviceDesc::applicationId` is empty: a custom engine names its
        // project with a GUID-like string, which the driver checks for that shape. It names RojoRHI, so every application
        // that leaves the field empty shares one NGX profile.
        constexpr const char* kProjectId = "8d0f5e2a-4b7c-4c1e-9a3d-2f6b7e1c0a95";

#define ROJORHI_VERSION_STRING_IMPL(major, minor, patch) #major "." #minor "." #patch
#define ROJORHI_VERSION_STRING(major, minor, patch) ROJORHI_VERSION_STRING_IMPL(major, minor, patch)
        // The engine version NGX is told, RojoRHI's version from `Include/rojoRHI/RHI.h`.
        constexpr const char* kEngineVersion = ROJORHI_VERSION_STRING(ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH);
#undef ROJORHI_VERSION_STRING
#undef ROJORHI_VERSION_STRING_IMPL

        // The quality modes the backend chooses among, from native resolution to the smallest render extent.
        constexpr std::array kModes{ NVSDK_NGX_PerfQuality_Value_DLAA,       NVSDK_NGX_PerfQuality_Value_UltraQuality,
                                     NVSDK_NGX_PerfQuality_Value_MaxQuality, NVSDK_NGX_PerfQuality_Value_Balanced,
                                     NVSDK_NGX_PerfQuality_Value_MaxPerf,    NVSDK_NGX_PerfQuality_Value_UltraPerformance };

        // The PCI vendor identifier of NVIDIA adapters, the only ones NGX runs on.
        constexpr UINT kNvidia = 0x10DE;

        // The milliseconds since the last frame an evaluation passes: `UpscaleParams` carries no frame time.
        constexpr float kFrameTimeMs = 1000.0f / 60.0f;

        // The 1x1 `R16_FLOAT` texel of 1.0 a DLSS upscale binds for a null exposure.
        constexpr std::array<std::byte, 2> kExposureOne{ std::byte{ 0x00 }, std::byte{ 0x3C } };

        // Returns the process-wide mutex held around every NGX call, the evaluation included: `nvsdk_ngx.h` says its methods
        // "are NOT thread safe", NGX is one per process, and an evaluation may otherwise overlap another device's creation or
        // shutdown. It is a leaf.
        std::mutex& ngxCalls()
        {
            static std::mutex mutex;
            return mutex;
        }

        // Returns the device NGX serves, or null: NGX serves one device of the process at a time, since another
        // device's initialization or shutdown left the first device's evaluation refused with `FAIL_NotInitialized` on the
        // RTX 3080 Ti. A device that lists DLSS holds it from its creation to its `shutdownDlss`. The NGX mutex guards it.
        const DeviceImpl*& ngxHolder()
        {
            static const DeviceImpl* holder = nullptr;
            return holder;
        }

        // Returns `result` as text, from NGX's own table, for messages.
        std::string resultName(NVSDK_NGX_Result result)
        {
            const wchar_t* name = GetNGXResultAsString(result);
            return std::format("{} (0x{:08X})", name != nullptr ? d3d12::utf8(name) : std::string("an unknown result"), static_cast<uint32_t>(result));
        }

        // The render extents one DLSS quality mode takes for an output extent.
        struct ModeRange
        {
            NVSDK_NGX_PerfQuality_Value mode = NVSDK_NGX_PerfQuality_Value_DLAA; // The mode.
            uint32_t optimalWidth = 0;                                           // The render width the mode is tuned for.
            uint32_t optimalHeight = 0;                                          // The render height the mode is tuned for.
            uint32_t minWidth = 0;                                               // The smallest render width the mode takes.
            uint32_t minHeight = 0;                                              // The smallest render height.
            uint32_t maxWidth = 0;                                               // The largest render width.
            uint32_t maxHeight = 0;                                              // The largest render height.
        };

        // Reads the render extents of `mode` for an output of `width` by `height` from the parameter map `parameters`, which
        // `NVSDK_NGX_D3D12_GetCapabilityParameters` made, through NGX's optimal-settings callback. Returns nothing when NGX
        // refuses the mode or reports no render extent for it. The caller holds the NGX mutex.
        std::optional<ModeRange> modeRangeOf(NVSDK_NGX_Parameter* parameters, uint32_t width, uint32_t height, NVSDK_NGX_PerfQuality_Value mode)
        {
            ModeRange range;
            range.mode = mode;
            float sharpness = 0.0f;
            const NVSDK_NGX_Result result = NGX_DLSS_GET_OPTIMAL_SETTINGS(
                parameters,
                width,
                height,
                mode,
                &range.optimalWidth,
                &range.optimalHeight,
                &range.maxWidth,
                &range.maxHeight,
                &range.minWidth,
                &range.minHeight,
                &sharpness
            );
            if (NVSDK_NGX_FAILED(result) || range.optimalWidth == 0 || range.optimalHeight == 0)
            {
                return std::nullopt;
            }
            return range;
        }

        // Returns the `NVSDK_NGX_DLSS_Feature_Flags` of `flags`. Motion is at the input extent and excludes the jitter
        // (chapter 12), so `MVLowRes` is always set and `MVJittered` never.
        int createFlags(UpscalerFlags flags)
        {
            int native = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
            if ((flags & UpscalerFlags::HDR) != UpscalerFlags::None)
            {
                native |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
            }
            if ((flags & UpscalerFlags::ReversedDepth) != UpscalerFlags::None)
            {
                native |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
            }
            if ((flags & UpscalerFlags::AutoExposure) != UpscalerFlags::None)
            {
                native |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
            }
            return native;
        }

        // Returns the error of a creation of `record` that NGX refused in `what` with `result`: `OutOfMemory` when the GPU ran
        // out of memory, `Unsupported` when NGX rejects the feature, a parameter or a format, `DriverFailure` otherwise.
        Error refusal(const core::UpscalerRecord& record, std::string_view what, NVSDK_NGX_Result result)
        {
            ErrorCategory category = ErrorCategory::DriverFailure;
            switch (result)
            {
            case NVSDK_NGX_Result_FAIL_OutOfGPUMemory: category = ErrorCategory::OutOfMemory; break;
            case NVSDK_NGX_Result_FAIL_FeatureNotSupported:
            case NVSDK_NGX_Result_FAIL_InvalidParameter:
            case NVSDK_NGX_Result_FAIL_UnsupportedInputFormat:
            case NVSDK_NGX_Result_FAIL_UnsupportedFormat:
            case NVSDK_NGX_Result_FAIL_UnsupportedParameter:
            case NVSDK_NGX_Result_FAIL_OutOfDate:
            case NVSDK_NGX_Result_FAIL_Denied: category = ErrorCategory::Unsupported; break;
            default: break;
            }
            return Error{ category,
                          std::format(
                              "{} refused DLSS upscaler \"{}\" of {}x{} to {}x{} with {}",
                              what,
                              record.label,
                              record.input.width,
                              record.input.height,
                              record.output.width,
                              record.output.height,
                              resultName(result)
                          ) };
        }

        // What the process found when it first initialized NGX for a device on one adapter.
        struct AdapterProbe
        {
            LUID luid = {};         // The adapter.
            bool available = false; // NGX initialized and reported DLSS available with no driver update needed.
        };

        // Returns the adapters probed so far; the NGX mutex guards it.
        std::vector<AdapterProbe>& adapterProbes()
        {
            static std::vector<AdapterProbe> probes;
            return probes;
        }

        // Why NGX left DLSS unavailable: the text, whether it lasts for the process (the adapter, its driver or NGX itself
        // refused) and the error a creation returns for it.
        struct NgxRefusal
        {
            std::string reason;
            bool lasting = false;
            ErrorCategory category = ErrorCategory::Unsupported;
        };

        // The refusal `result` of `what` makes: lasting for a refusal of the platform, the feature or the driver, and
        // otherwise one a later device may not meet, out of memory among them.
        NgxRefusal refusalOf(std::string_view what, NVSDK_NGX_Result result)
        {
            const bool lasting = result == NVSDK_NGX_Result_FAIL_FeatureNotSupported || result == NVSDK_NGX_Result_FAIL_PlatformError ||
                                 result == NVSDK_NGX_Result_FAIL_OutOfDate || result == NVSDK_NGX_Result_FAIL_Denied ||
                                 result == NVSDK_NGX_Result_FAIL_NotImplemented;
            const ErrorCategory category = result == NVSDK_NGX_Result_FAIL_OutOfGPUMemory ? ErrorCategory::OutOfMemory : ErrorCategory::Unsupported;
            return NgxRefusal{ std::format("{} returned {}", what, resultName(result)), lasting, category };
        }

        // Initializes NGX for `device` with `runtime`'s paths, as a custom engine with RojoRHI's project identifier, and
        // checks that its capability parameters report DLSS available with no driver update needed. Sets
        // `runtime.initialized` once the initialization succeeded, so the device shuts NGX down even when DLSS is then
        // unavailable. Returns why DLSS is unavailable, or nothing. The caller holds the NGX mutex.
        std::optional<NgxRefusal> initializeNgx(ID3D12Device12* device, d3d12::DlssRuntime& runtime)
        {
            const wchar_t* const paths[] = { runtime.directory.c_str() };
            NVSDK_NGX_FeatureCommonInfo info = {};
            info.PathListInfo.Path = paths;
            info.PathListInfo.Length = 1;
            const NVSDK_NGX_Result initialized = NVSDK_NGX_D3D12_Init_with_ProjectID(
                runtime.projectId.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngineVersion, runtime.dataPath.c_str(), device, &info, NVSDK_NGX_Version_API
            );
            if (NVSDK_NGX_FAILED(initialized))
            {
                return refusalOf("NVSDK_NGX_D3D12_Init_with_ProjectID", initialized);
            }
            runtime.initialized = true;
            NVSDK_NGX_Parameter* parameters = nullptr;
            if (const NVSDK_NGX_Result read = NVSDK_NGX_D3D12_GetCapabilityParameters(&parameters); NVSDK_NGX_FAILED(read) || parameters == nullptr)
            {
                return refusalOf("NVSDK_NGX_D3D12_GetCapabilityParameters", NVSDK_NGX_FAILED(read) ? read : NVSDK_NGX_Result_Fail);
            }
            int available = 0;
            int needsUpdate = 0;
            (void)NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
            (void)NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needsUpdate);
            int initResult = 0;
            (void)NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &initResult);
            (void)NVSDK_NGX_D3D12_DestroyParameters(parameters);
            if (available == 0 || needsUpdate != 0)
            {
                // The capability parameters are the driver's answer for the adapter, so the refusal lasts.
                return NgxRefusal{ std::format(
                                       "NGX reports DLSS {} (needs an updated driver: {}, feature initialization {})",
                                       available != 0 ? "available" : "not available",
                                       needsUpdate != 0 ? "yes" : "no",
                                       resultName(static_cast<NVSDK_NGX_Result>(initResult))
                                   ),
                                   true };
            }
            return std::nullopt;
        }

        // Records `create` into a command list of its own on `impl`'s device, executes it on a direct queue of its own and
        // waits for it, so the feature's initialization is complete before the creation returns. Each object counts one
        // `nativeCreateCalls`, the execution and the signal one `nativeSubmitCalls` each, and the wait its host calls. A
        // refusal by NGX is the error `refusal` gives. The caller holds the NGX mutex.
        template<typename Create> Result<void> runCreation(DeviceImpl& impl, const core::UpscalerRecord& record, Create&& create)
        {
            ID3D12Device12* device = impl.device();
            core::DeviceCounts& counts = impl.core.counts();
            D3D12_COMMAND_QUEUE_DESC queueDesc = {};
            queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            d3d12::Com<ID3D12CommandQueue> queue;
            if (const HRESULT created = device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(queue.put())); FAILED(created))
            {
                return std::unexpected(d3d12::failure(impl, created, "ID3D12Device::CreateCommandQueue for a DLSS creation"));
            }
            d3d12::setName(queue.get(), std::format("{}.dlssCreation", record.label));
            d3d12::Com<ID3D12CommandAllocator> allocator;
            if (const HRESULT created = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.put())); FAILED(created))
            {
                return std::unexpected(d3d12::failure(impl, created, "ID3D12Device::CreateCommandAllocator for a DLSS creation"));
            }
            d3d12::setName(allocator.get(), std::format("{}.dlssCreation", record.label));
            d3d12::Com<ID3D12GraphicsCommandList> list;
            if (const HRESULT created = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.get(), nullptr, IID_PPV_ARGS(list.put()));
                FAILED(created))
            {
                return std::unexpected(d3d12::failure(impl, created, "ID3D12Device::CreateCommandList for a DLSS creation"));
            }
            d3d12::setName(list.get(), std::format("{}.dlssCreation", record.label));
            d3d12::Com<ID3D12Fence> fence;
            if (const HRESULT created = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.put())); FAILED(created))
            {
                return std::unexpected(d3d12::failure(impl, created, "ID3D12Device::CreateFence for a DLSS creation"));
            }
            d3d12::setName(fence.get(), std::format("{}.dlssCreation", record.label));
            core::DeviceCounts::add(counts.nativeCreateCalls, 4);
            const NVSDK_NGX_Result result = create(list.get());
            if (const HRESULT closed = list->Close(); FAILED(closed))
            {
                return std::unexpected(d3d12::failure(impl, closed, "ID3D12GraphicsCommandList::Close for a DLSS creation"));
            }
            if (NVSDK_NGX_FAILED(result))
            {
                return std::unexpected(refusal(record, "NVSDK_NGX_D3D12_CreateFeature", result));
            }
            ID3D12CommandList* lists[] = { list.get() };
            queue->ExecuteCommandLists(1, lists);
            // The list runs once executed, so a returned error here would free its allocator and the feature under the GPU;
            // a failed signal is fatal, as every other signal of the backend's.
            d3d12::requireSucceeded(impl, queue->Signal(fence.get(), 1), "ID3D12CommandQueue::Signal for a DLSS creation");
            core::DeviceCounts::add(counts.nativeSubmitCalls, 2);
            const d3d12::FenceWait wait = d3d12::waitForFence(fence.get(), 1, UINT64_MAX, "the DLSS creation");
            core::DeviceCounts::add(counts.nativeHostCalls, wait.hostCalls);
            if (wait.completed == UINT64_MAX)
            {
                return std::unexpected(d3d12::failure(impl, device->GetDeviceRemovedReason(), "the DLSS creation's execution"));
            }
            return {};
        }

        // Returns the native resource of `texture` from the texture payloads `textures`, or null for a null handle.
        ID3D12Resource* resourceOf(const core::HandlePool<Texture, core::TextureRecord>& textures, Texture texture)
        {
            if (texture.bits == 0)
            {
                return nullptr;
            }
            return static_cast<const d3d12::TexturePayload*>(textures.native(texture))->resource;
        }
    } // namespace
#endif

    namespace d3d12 {
        DlssRuntime loadDlss([[maybe_unused]] DeviceImpl& impl, [[maybe_unused]] std::wstring_view directory, [[maybe_unused]] std::string_view applicationId)
        {
            DlssRuntime runtime;
#if defined(ROJORHI_D3D12_DLSS)
            DXGI_ADAPTER_DESC1 adapter = {};
            if (directory.empty() || FAILED(impl.loaded.adapter->GetDesc1(&adapter)) || adapter.VendorId != kNvidia)
            {
                return runtime;
            }
            std::wstring path(directory);
            path += L'\\';
            path += kDlssRuntimeName;
            // An absent runtime is a supported state: the executable does not ship DLSS.
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            {
                return runtime;
            }
            // NGX writes its logs and temporary files under the application data path, which must be writable.
            std::array<wchar_t, MAX_PATH + 1> temporary{};
            const DWORD length = GetTempPathW(static_cast<DWORD>(temporary.size()), temporary.data());
            if (length == 0 || length > MAX_PATH)
            {
                ROJORHI_LOG_WARN("GetTempPathW failed with error {}, so DLSS is unavailable", GetLastError());
                return runtime;
            }
            runtime.directory = directory;
            runtime.projectId = applicationId.empty() ? std::string(kProjectId) : std::string(applicationId);
            runtime.dataPath.assign(temporary.data(), length);
            // Initializing NGX costs seconds, so the process probes each adapter once: the first device on it initializes
            // NGX and reads whether DLSS is available, and keeps NGX initialized; a later device lists what the probe found and
            // initializes NGX at its first DLSS upscaler. The driver and its NGX core do not change while the process runs.
            // A device created while another holds NGX calls none of it and lists no DLSS for its life.
            const std::lock_guard oneAtATime(ngxCalls());
            if (ngxHolder() != nullptr)
            {
                ROJORHI_LOG_WARN("NGX serves another device of the process, so DLSS is unavailable on this device for its life");
                return runtime;
            }
            for (const AdapterProbe& probe : adapterProbes())
            {
                if (probe.luid.LowPart == adapter.AdapterLuid.LowPart && probe.luid.HighPart == adapter.AdapterLuid.HighPart)
                {
                    runtime.available = probe.available;
                    if (runtime.available)
                    {
                        ngxHolder() = &impl;
                    }
                    return runtime;
                }
            }
            // Only a lasting answer is kept: a transient refusal leaves the adapter unprobed, so the next device asks again.
            // The device holds NGX once it initialized, as `shutdownDlss` then shuts NGX down, whether DLSS proves available.
            const std::optional<NgxRefusal> refused = initializeNgx(impl.device(), runtime);
            if (runtime.initialized)
            {
                ngxHolder() = &impl;
            }
            if (!refused.has_value() || refused->lasting)
            {
                adapterProbes().push_back(AdapterProbe{ adapter.AdapterLuid, !refused.has_value() });
            }
            if (refused.has_value())
            {
                ROJORHI_LOG_WARN("{}, so DLSS is unavailable", refused->reason);
                return runtime;
            }
            runtime.available = true;
#endif
            return runtime;
        }

        void shutdownDlss([[maybe_unused]] DeviceImpl& impl)
        {
#if defined(ROJORHI_D3D12_DLSS)
            const std::lock_guard oneAtATime(ngxCalls());
            if (impl.dlss.initialized)
            {
                if (const NVSDK_NGX_Result shut = NVSDK_NGX_D3D12_Shutdown1(impl.device()); NVSDK_NGX_FAILED(shut))
                {
                    ROJORHI_LOG_WARN("NVSDK_NGX_D3D12_Shutdown1 returned {}", resultName(shut));
                }
            }
            // The holder is released after its shutdown, so the next device's initialization follows it.
            if (ngxHolder() == &impl)
            {
                ngxHolder() = nullptr;
            }
#endif
            impl.dlss = DlssRuntime{};
        }

        Result<void> createDlss(DeviceImpl& impl, const core::UpscalerRecord& record, UpscalerPayload& payload)
        {
#if defined(ROJORHI_D3D12_DLSS)
            ROJORHI_INTERNAL_ASSERT(impl.dlss.available, "the D3D12 device listed DLSS with no NGX runtime");
            // NGX writes the output through an unordered-access view of the resource's own format, which an sRGB format has not.
            if (record.outputFormat == Format::RGBA8Unorm_sRGB)
            {
                return std::unexpected(
                    Error{
                        ErrorCategory::Unsupported,
                        std::format("DLSS upscaler \"{}\" has an sRGB output format, which NGX cannot write through an unordered-access view", record.label) }
                );
            }
            // A 1x1 exposure of 1.0 stands in for a null exposure, which the reference reads as 1.0; DLSS computes its own with
            // AutoExposure.
            if ((record.flags & UpscalerFlags::AutoExposure) == UpscalerFlags::None)
            {
                Result<Com<ID3D12Resource>> exposure =
                    createUpscaleInput(impl, DXGI_FORMAT_R16_FLOAT, 1, 1, kExposureOne, std::format("{}.exposure", record.label));
                if (!exposure)
                {
                    return std::unexpected(std::move(exposure.error()));
                }
                payload.exposure = std::move(*exposure);
            }
            const std::lock_guard oneAtATime(ngxCalls());
            ROJORHI_INTERNAL_ASSERT(ngxHolder() == &impl, "a D3D12 device listed DLSS without holding NGX");
            // A device whose adapter was probed by another device initializes NGX at its first DLSS upscaler; destroyDevice
            // shuts it down.
            if (!impl.dlss.initialized)
            {
                if (const std::optional<NgxRefusal> refused = initializeNgx(impl.device(), impl.dlss); refused.has_value())
                {
                    return std::unexpected(Error{ refused->category, std::format("DLSS upscaler \"{}\": {}", record.label, refused->reason) });
                }
            }
            if (const NVSDK_NGX_Result read = NVSDK_NGX_D3D12_GetCapabilityParameters(&payload.dlssParameters); NVSDK_NGX_FAILED(read))
            {
                payload.dlssParameters = nullptr;
                return std::unexpected(refusal(record, "NVSDK_NGX_D3D12_GetCapabilityParameters", read));
            }
            // The mode whose render range holds the input extent and is tuned nearest to it.
            std::optional<ModeRange> chosen;
            std::string ranges;
            for (const NVSDK_NGX_PerfQuality_Value mode : kModes)
            {
                const std::optional<ModeRange> range = modeRangeOf(payload.dlssParameters, record.output.width, record.output.height, mode);
                if (!range.has_value())
                {
                    continue;
                }
                ranges += std::format(" {}x{} to {}x{};", range->minWidth, range->minHeight, range->maxWidth, range->maxHeight);
                const bool holds = record.input.width >= range->minWidth && record.input.width <= range->maxWidth && record.input.height >= range->minHeight &&
                                   record.input.height <= range->maxHeight;
                const auto distance = [&](const ModeRange& candidate) {
                    return std::abs(static_cast<int64_t>(candidate.optimalWidth) - record.input.width) +
                           std::abs(static_cast<int64_t>(candidate.optimalHeight) - record.input.height);
                };
                if (holds && (!chosen.has_value() || distance(*range) < distance(*chosen)))
                {
                    chosen = range;
                }
            }
            if (!chosen.has_value())
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "no DLSS quality mode renders the {}x{} input of upscaler \"{}\" to its {}x{} output; the modes take{}",
                               record.input.width,
                               record.input.height,
                               record.label,
                               record.output.width,
                               record.output.height,
                               ranges.empty() ? std::string(" none") : ranges
                           ) }
                );
            }
            NVSDK_NGX_DLSS_Create_Params create = {};
            create.Feature.InWidth = record.input.width;
            create.Feature.InHeight = record.input.height;
            create.Feature.InTargetWidth = record.output.width;
            create.Feature.InTargetHeight = record.output.height;
            create.Feature.InPerfQualityValue = chosen->mode;
            create.InFeatureCreateFlags = createFlags(record.flags);
            create.InEnableOutputSubrects = false;
            payload.minContent = { chosen->minWidth, chosen->minHeight };
            NVSDK_NGX_Parameter* parameters = payload.dlssParameters;
            // A released feature frees its memory at once rather than keeping it cached for the next creation, so a destroyed
            // upscaler holds nothing of the device.
            NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
            return runCreation(impl, record, [&](ID3D12GraphicsCommandList* list) {
                return NGX_D3D12_CREATE_DLSS_EXT(list, 1, 1, &payload.dlss, parameters, &create);
            });
#else
            (void)impl;
            (void)payload;
            ROJORHI_INTERNAL_ASSERT(false, "the D3D12 device listed DLSS in a build without the DLSS SDK");
            return std::unexpected(
                Error{ ErrorCategory::Unsupported, std::format("DLSS upscaler \"{}\": DLSS is not compiled into this build", record.label) }
            );
#endif
        }

        void destroyDlss([[maybe_unused]] UpscalerPayload& payload, [[maybe_unused]] std::string_view label)
        {
#if defined(ROJORHI_D3D12_DLSS)
            const std::lock_guard oneAtATime(ngxCalls());
            if (payload.dlss != nullptr)
            {
                if (const NVSDK_NGX_Result released = NVSDK_NGX_D3D12_ReleaseFeature(payload.dlss); NVSDK_NGX_FAILED(released))
                {
                    ROJORHI_LOG_ERROR("NVSDK_NGX_D3D12_ReleaseFeature for upscaler \"{}\" returned {}", label, resultName(released));
                    std::abort();
                }
                payload.dlss = nullptr;
            }
            if (payload.dlssParameters != nullptr)
            {
                if (const NVSDK_NGX_Result destroyed = NVSDK_NGX_D3D12_DestroyParameters(payload.dlssParameters); NVSDK_NGX_FAILED(destroyed))
                {
                    ROJORHI_LOG_ERROR("NVSDK_NGX_D3D12_DestroyParameters for upscaler \"{}\" returned {}", label, resultName(destroyed));
                    std::abort();
                }
                payload.dlssParameters = nullptr;
            }
#endif
        }

        void recordDlss([[maybe_unused]] CommandListImpl& list, [[maybe_unused]] UpscalerPayload& payload, [[maybe_unused]] const UpscaleParams& params)
        {
#if defined(ROJORHI_D3D12_DLSS)
            // The payloads are fixed from creation to retirement, so each is read with a lock-free lookup.
            const core::HandlePool<Texture, core::TextureRecord>& textures = list.core.device->pool<Texture>();
            const auto& color = *static_cast<const d3d12::TexturePayload*>(textures.native(params.color));
            NVSDK_NGX_D3D12_DLSS_Eval_Params eval = {};
            eval.Feature.pInColor = color.resource;
            eval.Feature.pInOutput = resourceOf(textures, params.output);
            // DLSS removed its sharpening pass; the reference lets an implementation without one ignore `sharpness`.
            eval.Feature.InSharpness = 0.0f;
            eval.pInDepth = resourceOf(textures, params.depth);
            eval.pInMotionVectors = resourceOf(textures, params.motion);
            eval.InJitterOffsetX = params.jitterX;
            eval.InJitterOffsetY = params.jitterY;
            // A non-zero content is at least the chosen mode's smallest render extent (VU-rojo-upscale-0018), which NGX takes.
            const bool wholeInput = params.inputContent.width == 0 && params.inputContent.height == 0;
            eval.InRenderSubrectDimensions.Width = wholeInput ? color.width : params.inputContent.width;
            eval.InRenderSubrectDimensions.Height = wholeInput ? color.height : params.inputContent.height;
            eval.InReset = params.reset ? 1 : 0;
            // The NGX helper passes 1 for a zero scale, so a zero, which chapter 12 makes no motion on its axis, goes as the
            // smallest normal float: it scales any vector to well under a pixel's billionth.
            const auto scale = [](float value) { return value == 0.0f ? std::numeric_limits<float>::min() : value; };
            eval.InMVScaleX = scale(params.motionScaleX);
            eval.InMVScaleY = scale(params.motionScaleY);
            ID3D12Resource* exposure = resourceOf(textures, params.exposure);
            eval.pInExposureTexture = exposure != nullptr ? exposure : payload.exposure.get();
            // `reactive` is not passed: the DLSS guide says the bias-current-color mask is not used by the latest models and
            // should not be used, so DLSS ignores it as chapter 12 lets an implementation ignore the mask.
            eval.InPreExposure = params.preExposure;
            eval.InExposureScale = 1.0f;
            eval.InFrameTimeDeltaInMsec = kFrameTimeMs;
            auto* native = static_cast<ID3D12GraphicsCommandList*>(list.state.list.get());
            // Held in every build, across the evaluation alone; the parameter map is the upscaler's own.
            NVSDK_NGX_Result result = NVSDK_NGX_Result_Fail;
            {
                const std::lock_guard oneAtATime(ngxCalls());
                result = NGX_D3D12_EVALUATE_DLSS_EXT(native, payload.dlss, payload.dlssParameters, &eval);
            }
            core::noteNativeCall(list.core);
            if (NVSDK_NGX_FAILED(result))
            {
                ROJORHI_LOG_FATAL("NGX_D3D12_EVALUATE_DLSS_EXT refused the upscale \"{}\" with {}", list.core.scopeLog.back().label, resultName(result));
                std::abort();
            }
#endif
        }
    } // namespace d3d12
} // namespace rojoRHI
