//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Upscaler.cpp
/// @brief Implements the FidelityFX runtime's loading, the upscaler list, upscaler creation, the upscale and the retire hook.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Upscaler.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Base/Log.h"
#include "Core/CommandLists.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Records.h"
#include "Core/ScopeRecord.h"
#include "Core/Upscalers.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Dlss.h"
#include "D3D12Formats.h"
#include "D3D12ListState.h"
#include "D3D12Scopes.h"
#include "D3D12Stager.h"
#include "D3D12Textures.h"
#include "D3D12Xess.h"

#include <api/include/dx12/ffx_api_dx12.h>
#include <api/include/ffx_api.h>
#include <api/include/ffx_api_types.h>
#include <upscalers/include/ffx_upscale.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        // It loads the upscaler module beside it.
        constexpr const wchar_t* kLoaderName = L"amd_fidelityfx_loader_dx12.dll";

        constexpr std::string_view kMissingRuntime =
            "; FSR needs the FidelityFX runtime, amd_fidelityfx_loader_dx12.dll beside the executable, and none loaded";

        // The PCI vendor identifier of the adapters whose own upscaler, DLSS, `Auto` prefers.
        constexpr UINT kNvidia = 0x10DE;

        // The return code of a FidelityFX call that succeeded, as the type the calls return.
        constexpr ffxReturnCode_t kOk = FFX_API_RETURN_OK;

        // The smallest input extent, in texels per axis, an FSR upscaler is created for. FidelityFX makes internal surfaces at
        // half the largest render size, so a one-texel axis gives one of zero texels, which the runtime refuses.
        constexpr uint32_t kMinInput = 2;

        // The legacy state an upscale's inputs are passed in: `Layout::ShaderRead` is `LAYOUT_SHADER_RESOURCE`, which the
        // enhanced-barrier mapping of legacy states gives `NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE`.
        constexpr uint32_t kInputState = static_cast<uint32_t>(FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);

        // The legacy state an upscale's output is passed in: `Layout::ShaderWrite` is `LAYOUT_UNORDERED_ACCESS`, which the same
        // mapping gives `UNORDERED_ACCESS`.
        constexpr uint32_t kOutputState = static_cast<uint32_t>(FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);

        // The milliseconds since the last frame an upscale passes: `UpscaleParams` carries no frame time, so every upscale
        // stands for a 60 Hz frame.
        constexpr float kFrameTimeMs = 1000.0f / 60.0f;

        // The camera an upscale passes, which `UpscaleParams` does not carry: a near plane at 0.1 and a far plane at 100 view
        // units, a vertical field of view of one radian and one view unit to the metre.
        constexpr float kCameraNear = 0.1f;
        constexpr float kCameraFar = 100.0f;
        constexpr float kCameraFovRadians = 1.0f;
        constexpr float kMetresPerViewUnit = 1.0f;

        // Held around every FidelityFX query, context creation and context destruction: the loader is one per process,
        // whichever device loaded it, and documents no thread safety. A leaf.
        std::mutex& fidelityFxCalls()
        {
            static std::mutex mutex;
            return mutex;
        }

        const char* returnCodeName(ffxReturnCode_t code)
        {
            switch (code)
            {
            case FFX_API_RETURN_OK: return "FFX_API_RETURN_OK";
            case FFX_API_RETURN_ERROR: return "FFX_API_RETURN_ERROR";
            case FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE: return "FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE";
            case FFX_API_RETURN_ERROR_RUNTIME_ERROR: return "FFX_API_RETURN_ERROR_RUNTIME_ERROR";
            case FFX_API_RETURN_NO_PROVIDER: return "FFX_API_RETURN_NO_PROVIDER";
            case FFX_API_RETURN_ERROR_MEMORY: return "FFX_API_RETURN_ERROR_MEMORY";
            case FFX_API_RETURN_ERROR_PARAMETER: return "FFX_API_RETURN_ERROR_PARAMETER";
            case FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE: return "FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE";
            }
            return "an unknown return code";
        }

        template<typename T> bool resolve(HMODULE module, const char* name, T& entry)
        {
            entry = reinterpret_cast<T>(GetProcAddress(module, name));
            if (entry == nullptr)
            {
                ROJORHI_LOG_WARN("the FidelityFX loader exports no {} (error {}), so FSR is unavailable", name, GetLastError());
                return false;
            }
            return true;
        }

        // Every upscaler takes a per-frame content extent, so dynamic resolution is always enabled.
        uint32_t createFlags(UpscalerFlags flags)
        {
            uint32_t native = static_cast<uint32_t>(FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION);
            if ((flags & UpscalerFlags::HDR) != UpscalerFlags::None)
            {
                native |= static_cast<uint32_t>(FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE);
            }
            if ((flags & UpscalerFlags::ReversedDepth) != UpscalerFlags::None)
            {
                native |= static_cast<uint32_t>(FFX_UPSCALE_ENABLE_DEPTH_INVERTED);
            }
            if ((flags & UpscalerFlags::AutoExposure) != UpscalerFlags::None)
            {
                native |= static_cast<uint32_t>(FFX_UPSCALE_ENABLE_AUTO_EXPOSURE);
            }
            return native;
        }

        // `OutOfMemory` for a failed allocation, `Unsupported` when no provider takes the description, `DriverFailure`
        // otherwise.
        Error refusal(const core::UpscalerRecord& record, ffxReturnCode_t code)
        {
            const ffxReturnCode_t memory = FFX_API_RETURN_ERROR_MEMORY;
            const ffxReturnCode_t noProvider = FFX_API_RETURN_NO_PROVIDER;
            const ErrorCategory category = code == memory       ? ErrorCategory::OutOfMemory
                                           : code == noProvider ? ErrorCategory::Unsupported
                                                                : ErrorCategory::DriverFailure;
            return Error{ category,
                          std::format(
                              "ffxCreateContext refused FSR upscaler \"{}\" of {}x{} to {}x{} with {} ({})",
                              record.label,
                              record.input.width,
                              record.input.height,
                              record.output.width,
                              record.output.height,
                              returnCodeName(code),
                              code
                          ) };
        }

        // The input is the largest render size and the output the upscale size. Creation is synchronous and takes the
        // FidelityFX mutex. A FidelityFX context is no `ID3D12Object`, so it takes no name.
        Result<ffxContext> createContext(DeviceImpl& impl, const core::UpscalerRecord& record)
        {
            ffxCreateBackendDX12Desc backend = {};
            backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
            backend.device = impl.device();
            ffxCreateContextDescUpscaleVersion version = {};
            version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
            version.header.pNext = &backend.header;
            version.version = FFX_UPSCALER_VERSION;
            ffxCreateContextDescUpscale upscale = {};
            upscale.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
            upscale.header.pNext = &version.header;
            upscale.flags = createFlags(record.flags);
            upscale.maxRenderSize = { record.input.width, record.input.height };
            upscale.maxUpscaleSize = { record.output.width, record.output.height };
            upscale.fpMessage = nullptr;
            ffxContext context = nullptr;
            std::unique_lock oneAtATime(fidelityFxCalls());
            const ffxReturnCode_t code = impl.fsr.fidelityFx->create(&context, &upscale.header, nullptr);
            oneAtATime.unlock();
            if (code != kOk)
            {
                return std::unexpected(refusal(record, code));
            }
            return context;
        }

        // The surface format is the one a view of `viewUsage` reads: the depth plane of a depth format as a float, and
        // the linear counterpart of an sRGB format a `Storage` view writes.
        FfxApiResource describe(const d3d12::TexturePayload& texture, uint32_t usage, uint32_t state, TextureUsage viewUsage)
        {
            const TextureAspect aspect = core::isDepthFormat(texture.format) ? TextureAspect::Depth : TextureAspect::Color;
            FfxApiResource resource = {};
            resource.resource = texture.resource;
            resource.description.type = static_cast<uint32_t>(FFX_API_RESOURCE_TYPE_TEXTURE2D);
            resource.description.format = ffxApiGetSurfaceFormatDX12(d3d12::viewFormat(texture.format, Format::Undefined, aspect, viewUsage));
            resource.description.width = texture.width;
            resource.description.height = texture.height;
            resource.description.depth = 1;
            resource.description.mipCount = 1;
            resource.description.flags = static_cast<uint32_t>(FFX_API_RESOURCE_FLAGS_NONE);
            resource.description.usage = usage;
            resource.state = state;
            return resource;
        }

        // A depth format is a depth target, with a stencil target when it has a stencil plane; any other is read only.
        // A null handle gives an empty description, which FidelityFX takes as no input.
        FfxApiResource describeInput(const core::HandlePool<Texture, core::TextureRecord>& textures, Texture texture)
        {
            if (texture.bits == 0)
            {
                return FfxApiResource{};
            }
            const auto& payload = *static_cast<const d3d12::TexturePayload*>(textures.native(texture));
            uint32_t usage = static_cast<uint32_t>(FFX_API_RESOURCE_USAGE_READ_ONLY);
            if (core::isDepthFormat(payload.format))
            {
                usage = static_cast<uint32_t>(FFX_API_RESOURCE_USAGE_DEPTHTARGET);
                if (core::hasStencilPlane(payload.format))
                {
                    usage |= static_cast<uint32_t>(FFX_API_RESOURCE_USAGE_STENCILTARGET);
                }
            }
            return describe(payload, usage, kInputState, TextureUsage::Sampled);
        }

        // Under the FidelityFX mutex. Logs and aborts, in every build, when the runtime refuses.
        void destroyContext(d3d12::FsrRuntime& runtime, ffxContext context, std::string_view label)
        {
            ROJORHI_INTERNAL_ASSERT(runtime.fidelityFx.has_value(), "an FSR context outlived the FidelityFX runtime that made it");
            std::unique_lock oneAtATime(fidelityFxCalls());
            const ffxReturnCode_t code = runtime.fidelityFx->destroy(&context, nullptr);
            oneAtATime.unlock();
            if (code != kOk)
            {
                ROJORHI_LOG_ERROR("ffxDestroyContext for upscaler \"{}\" returned {} ({})", label, returnCodeName(code), code);
                std::abort();
            }
        }

        // Records the FSR dispatch of `params` for `context` on `list`, with no lock (ADR 0020). Logs and aborts, in every
        // build, when FidelityFX refuses.
        void recordFsr(CommandListImpl& list, ffxContext context, const UpscaleParams& params)
        {
            const DeviceImpl& impl = d3d12::deviceOf(list);
            ROJORHI_INTERNAL_ASSERT(impl.fsr.fidelityFx.has_value(), "an FSR upscale was recorded on a D3D12 device with no FidelityFX runtime");
            // The payloads are fixed from creation to retirement, so each is read with one load and no lock (ADR 0020).
            const core::HandlePool<Texture, core::TextureRecord>& textures = list.core.device->pool<Texture>();
            const auto& color = *static_cast<const d3d12::TexturePayload*>(textures.native(params.color));
            const auto& output = *static_cast<const d3d12::TexturePayload*>(textures.native(params.output));
            ffxDispatchDescUpscale desc = {};
            desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
            desc.commandList = static_cast<ID3D12GraphicsCommandList*>(list.state.list.get());
            // The caller's barriers left the inputs in Layout::ShaderRead and the output in Layout::ShaderWrite (chapter 12), so
            // FidelityFX's own legacy barriers start from, and return to, the states those layouts map to.
            desc.color = describeInput(textures, params.color);
            desc.depth = describeInput(textures, params.depth);
            desc.motionVectors = describeInput(textures, params.motion);
            desc.exposure = describeInput(textures, params.exposure);
            desc.reactive = describeInput(textures, params.reactive);
            desc.output = describe(output, static_cast<uint32_t>(FFX_API_RESOURCE_USAGE_UAV), kOutputState, TextureUsage::Storage);
            desc.jitterOffset = { params.jitterX, params.jitterY };
            desc.motionVectorScale = { params.motionScaleX, params.motionScaleY };
            // The inputs have the upscaler's input extent and the output its output extent; the content is anchored at the origin.
            const bool wholeInput = params.inputContent.width == 0 && params.inputContent.height == 0;
            const Extent2D content = wholeInput ? Extent2D{ color.width, color.height } : params.inputContent;
            desc.renderSize = { content.width, content.height };
            desc.upscaleSize = { output.width, output.height };
            desc.enableSharpening = params.sharpness > 0.0f;
            desc.sharpness = params.sharpness;
            desc.frameTimeDelta = kFrameTimeMs;
            desc.preExposure = params.preExposure;
            desc.reset = params.reset;
            desc.cameraNear = kCameraNear;
            desc.cameraFar = kCameraFar;
            desc.cameraFovAngleVertical = kCameraFovRadians;
            desc.viewSpaceToMetersFactor = kMetresPerViewUnit;
            desc.flags = 0;
            const ffxReturnCode_t code = impl.fsr.fidelityFx->dispatch(&context, &desc.header);
            core::noteNativeCall(list.core);
            if (code != kOk)
            {
                ROJORHI_LOG_FATAL("ffxDispatch refused the upscale \"{}\" with {} ({})", list.core.scopeLog.back().label, returnCodeName(code), code);
                std::abort();
            }
        }

        // Returns what a refusal of `kind` adds when the kind's runtime did not load on `impl`, so the caller learns why; empty
        // when the runtime loaded or the kind has none on D3D12.
        std::string missingRuntime(const DeviceImpl& impl, UpscalerKind kind)
        {
            switch (kind)
            {
            case UpscalerKind::FSR: return impl.fsr.fidelityFx.has_value() ? std::string() : std::string(kMissingRuntime);
            case UpscalerKind::DLSS:
                if (!d3d12::kDlssCompiledIn)
                {
                    return "; DLSS is not compiled into this build, whose third-party directory held no DLSS SDK";
                }
                return impl.dlss.available ? std::string()
                                           : std::string("; DLSS needs an NVIDIA adapter whose driver offers it and nvngx_dlss.dll beside the executable");
            case UpscalerKind::XeSS:
                if (!d3d12::kXessCompiledIn)
                {
                    return "; XeSS is not compiled into this build, whose third-party directory held no XeSS SDK";
                }
                return impl.xess.available ? std::string() : std::string("; XeSS needs libxess.dll beside the executable and an adapter it accepts");
            case UpscalerKind::Auto:
            case UpscalerKind::MetalFX: break;
            }
            return {};
        }

        // Destroys the vendor context `payload` holds, under its runtime's mutex, and releases the backend-owned inputs, each
        // counting one `nativeCreateCalls`.
        void destroyPayload(DeviceImpl& impl, d3d12::UpscalerPayload& payload, std::string_view label)
        {
            switch (payload.kind)
            {
            case UpscalerKind::FSR:
                if (payload.fsr != nullptr)
                {
                    destroyContext(impl.fsr, payload.fsr, label);
                    payload.fsr = nullptr;
                }
                break;
            case UpscalerKind::DLSS: d3d12::destroyDlss(payload, label); break;
            case UpscalerKind::XeSS: d3d12::destroyXess(impl, payload, label); break;
            case UpscalerKind::Auto:
            case UpscalerKind::MetalFX: ROJORHI_INTERNAL_ASSERT(false, "a D3D12 upscaler payload holds a kind the backend never creates"); break;
            }
            for (d3d12::Com<ID3D12Resource>* input : { &payload.exposure, &payload.mask })
            {
                if (*input)
                {
                    input->reset();
                    core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
                }
            }
        }
    } // namespace

    namespace d3d12 {
        std::optional<FidelityFx> loadFidelityFx(std::wstring_view directory)
        {
            if (directory.empty())
            {
                return std::nullopt;
            }
            std::wstring path(directory);
            path += L'\\';
            path += kLoaderName;
            // An absent loader is a supported state: the executable does not ship FSR. Only a file that is there is loaded, so
            // a loader of the same name elsewhere is never picked up.
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            {
                return std::nullopt;
            }
            // The loader's own imports are searched in its directory and the default directories, never the current
            // directory or the PATH.
            const HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (module == nullptr)
            {
                ROJORHI_LOG_WARN("LoadLibraryExW of {} failed with error {}, so FSR is unavailable", utf8(path), GetLastError());
                return std::nullopt;
            }
            FidelityFx fidelityFx;
            fidelityFx.module = module;
            const bool resolved = resolve(module, "ffxCreateContext", fidelityFx.create) && resolve(module, "ffxDestroyContext", fidelityFx.destroy) &&
                                  resolve(module, "ffxConfigure", fidelityFx.configure) && resolve(module, "ffxQuery", fidelityFx.query) &&
                                  resolve(module, "ffxDispatch", fidelityFx.dispatch);
            if (!resolved)
            {
                FreeLibrary(module);
                return std::nullopt;
            }
            return fidelityFx;
        }

        void unloadFidelityFx(FsrRuntime& runtime)
        {
            if (runtime.fidelityFx.has_value())
            {
                FreeLibrary(runtime.fidelityFx->module);
                runtime.fidelityFx.reset();
            }
        }

        bool fsrAvailable(const FidelityFx& fidelityFx, ID3D12Device12& device)
        {
            // A zero count with no output arrays asks for the number of versions the device can create.
            uint64_t count = 0;
            ffxQueryDescGetVersions query = {};
            query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
            query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
            query.device = static_cast<ID3D12Device*>(&device);
            query.outputCount = &count;
            std::unique_lock oneAtATime(fidelityFxCalls());
            const ffxReturnCode_t code = fidelityFx.query(nullptr, &query.header);
            oneAtATime.unlock();
            if (code != kOk)
            {
                ROJORHI_LOG_WARN("the FidelityFX version query returned {} ({}), so FSR is unavailable", returnCodeName(code), code);
                return false;
            }
            return count > 0;
        }

        ScaleRange contiguousScales(std::span<const ScaleRange> ranges)
        {
            ScaleRange covered{ 0.0f, 0.0f };
            for (const ScaleRange& range : ranges)
            {
                covered.max = std::max(covered.max, range.max);
            }
            covered.min = covered.max;
            // Extend downwards while some mode's interval reaches the covered one; each pass takes at least one mode in.
            for (bool grew = true; grew;)
            {
                grew = false;
                for (const ScaleRange& range : ranges)
                {
                    if (range.max >= covered.min && range.min < covered.min)
                    {
                        covered.min = range.min;
                        grew = true;
                    }
                }
            }
            return covered;
        }

        Result<Com<ID3D12Resource>> createUpscaleInput(
            DeviceImpl& impl, DXGI_FORMAT format, uint32_t width, uint32_t height, std::span<const std::byte> texel, std::string_view label
        )
        {
            D3D12_RESOURCE_DESC1 native = {};
            native.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            native.Width = width;
            native.Height = height;
            native.DepthOrArraySize = 1;
            native.MipLevels = 1;
            native.Format = format;
            native.SampleDesc.Count = 1;
            native.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            D3D12_HEAP_PROPERTIES heap = {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            Com<ID3D12Resource> resource;
            if (const HRESULT created = impl.device()->CreateCommittedResource3(
                    &heap, D3D12_HEAP_FLAG_NONE, &native, D3D12_BARRIER_LAYOUT_COPY_DEST, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(resource.put())
                );
                FAILED(created))
            {
                return std::unexpected(failure(impl, created, std::format("ID3D12Device10::CreateCommittedResource3 for \"{}\"", label)));
            }
            setName(resource.get(), label);
            // A texture of the backend's own, outside the texture pool, so it counts its creation and allocation here.
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            core::DeviceCounts::add(impl.core.counts().gpuAllocations);
            std::vector<std::byte> texels;
            texels.reserve(size_t{ width } * height * texel.size());
            for (size_t i = 0; i < size_t{ width } * height; ++i)
            {
                texels.insert(texels.end(), texel.begin(), texel.end());
            }
            const std::array<SubresourceData, 1> data{ SubresourceData{ .bytes = texels, .bytesPerRow = uint64_t{ width } * texel.size() } };
            if (Result<void> uploaded = impl.stager.uploadTexture(impl, resource.get(), data); !uploaded)
            {
                return std::unexpected(std::move(uploaded.error()));
            }
            return resource;
        }

        std::span<const UpscalerSupport> listUpscalers(DeviceImpl& impl)
        {
            DXGI_ADAPTER_DESC1 adapter = {};
            const UINT vendor = SUCCEEDED(impl.loaded.adapter->GetDesc1(&adapter)) ? adapter.VendorId : 0;
            // FidelityFX's documented quality modes run from native AA (1.0x) to ultra performance (3.0x); the range is not
            // read from the runtime. DLSS and XeSS report theirs at load.
            const bool fsr = impl.fsr.fidelityFx.has_value() && fsrAvailable(*impl.fsr.fidelityFx, *impl.device());
            const UpscalerSupport kFsr{ UpscalerKind::FSR, 1.0f / 3.0f, 1.0f };
            const UpscalerSupport kDlss{ UpscalerKind::DLSS, impl.dlss.minInputScale, impl.dlss.maxInputScale };
            const UpscalerSupport kXess{ UpscalerKind::XeSS, impl.xess.minInputScale, impl.xess.maxInputScale };
            UpscalerList& list = impl.upscalerList;
            list.count = 0;
            const auto add = [&](bool available, const UpscalerSupport& support) {
                if (available)
                {
                    list.entries[list.count++] = support;
                }
            };
            // NVIDIA's own kind comes first; XeSS, which narrows the caller's threading (VU-rojo-upscale-0017), always comes
            // after FSR, so the first entry is the kind `Auto` creates.
            if (vendor == kNvidia)
            {
                add(impl.dlss.available, kDlss);
                add(fsr, kFsr);
            }
            else
            {
                add(fsr, kFsr);
                add(impl.dlss.available, kDlss);
            }
            add(impl.xess.available, kXess);
            return std::span<const UpscalerSupport>(list.entries.data(), list.count);
        }

        void retireUpscaler(void* context, core::UpscalerRecord& record)
        {
            if (record.native == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            std::unique_ptr<UpscalerPayload> payload(static_cast<UpscalerPayload*>(record.native));
            record.native = nullptr;
            destroyPayload(impl, *payload, record.label);
        }
    } // namespace d3d12

    void CommandList::upscale(Upscaler upscaler, const UpscaleParams& params) noexcept
    {
        CommandListImpl& list = CommandListImpl::of(*this);
        // The core checks the upscale and records its scope last in the scope log.
        core::upscale(list.core, upscaler, params);
        // The payload is fixed from creation to retirement, so it is read with an acquire load and no lock (ADR 0041).
        auto& payload = *static_cast<d3d12::UpscalerPayload*>(list.core.device->pool<Upscaler>().native(upscaler));
        // The upscale's scope, a PIX event and a timestamp pair when timed, brackets the vendor's work alone.
        d3d12::beginNativeScope(list, params.label);
        switch (payload.kind)
        {
        case UpscalerKind::FSR: recordFsr(list, payload.fsr, params); break;
        case UpscalerKind::DLSS: d3d12::recordDlss(list, payload, params); break;
        case UpscalerKind::XeSS: d3d12::recordXess(list, payload, params); break;
        case UpscalerKind::Auto:
        case UpscalerKind::MetalFX: ROJORHI_INTERNAL_ASSERT(false, "a D3D12 upscaler payload holds a kind the backend never creates"); break;
        }
        d3d12::endNativeScope(list);
        // The vendor set its own heaps, root signature and pipeline on the list.
        d3d12::resumeAfterVendorWork(list);
    }

    Result<Upscaler> Device::createUpscaler(const UpscalerDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        // The descriptor is checked and the kind resolved first; a kind the device does not list never reaches its runtime.
        Result<core::UpscalerRecord> prepared = core::prepareUpscaler(impl.core, desc);
        if (!prepared)
        {
            Error error = std::move(prepared.error());
            if (error.category == ErrorCategory::Unsupported)
            {
                if (desc.kind == UpscalerKind::Auto)
                {
                    error.message += missingRuntime(impl, UpscalerKind::FSR);
                }
                else
                {
                    error.message += missingRuntime(impl, desc.kind);
                }
            }
            return std::unexpected(std::move(error));
        }
        core::UpscalerRecord record = std::move(*prepared);
        auto payload = std::make_unique<d3d12::UpscalerPayload>();
        payload->kind = record.kind;
        switch (record.kind)
        {
        case UpscalerKind::FSR: {
            ROJORHI_INTERNAL_ASSERT(impl.fsr.fidelityFx.has_value(), "the D3D12 device listed FSR with no FidelityFX runtime");
            if (record.input.width < kMinInput || record.input.height < kMinInput)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "FSR upscaler \"{}\" has an input of {}x{}; FidelityFX makes surfaces at half the input extent, so an "
                               "input under {} texels in an axis is refused",
                               record.label,
                               record.input.width,
                               record.input.height,
                               kMinInput
                           ) }
                );
            }
            Result<ffxContext> context = createContext(impl, record);
            if (!context)
            {
                return std::unexpected(std::move(context.error()));
            }
            payload->fsr = *context;
            break;
        }
        case UpscalerKind::DLSS:
            if (Result<void> created = d3d12::createDlss(impl, record, *payload); !created)
            {
                destroyPayload(impl, *payload, record.label);
                return std::unexpected(std::move(created.error()));
            }
            break;
        case UpscalerKind::XeSS:
            if (Result<void> created = d3d12::createXess(impl, record, *payload); !created)
            {
                destroyPayload(impl, *payload, record.label);
                return std::unexpected(std::move(created.error()));
            }
            break;
        case UpscalerKind::Auto:
        case UpscalerKind::MetalFX: ROJORHI_INTERNAL_ASSERT(false, "the D3D12 device listed an upscaler kind it has no runtime for"); break;
        }
        core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        record.native = payload.get();
        // FSR takes any content, down to one texel in each axis; DLSS and XeSS take their chosen mode's smallest render
        // extent, read at creation, so the value costs no SDK call (chapter 12, VU-rojo-upscale-0018).
        record.minInputContent = record.kind == UpscalerKind::FSR ? Extent2D{ 1, 1 } : payload->minContent;
        const std::string label = record.label;
        const UpscalerKind kind = record.kind;
        const Upscaler upscaler = impl.core.pool<Upscaler>().allocate(std::move(record));
        if (upscaler.bits == 0)
        {
            destroyPayload(impl, *payload, label);
            return std::unexpected(core::tableFull("upscaler", impl.core.pool<Upscaler>().capacity()));
        }
        core::noteUpscalerCreated(kind);
        (void)payload.release();
        return upscaler;
    }

    Extent2D Device::minInputContent(Upscaler upscaler) const noexcept
    {
        return core::minInputContent(DeviceImpl::of(*this).core, upscaler);
    }
} // namespace rojoRHI
