//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Xess.cpp
/// @brief Implements the XeSS runtime's loading, the XeSS capability, XeSS context creation, destruction and execution.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Xess.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Base/Log.h"
#include "Core/CommandLists.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Records.h"
#include "Core/ScopeRecord.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Textures.h"
#include "D3D12Upscaler.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
#if defined(ROJORHI_D3D12_XESS)
    namespace {
        // The output extent the listed input scale range is read at; the quality settings' ratios do not depend on it.
        constexpr uint32_t kReferenceWidth = 3840;
        constexpr uint32_t kReferenceHeight = 2160;

        // The quality settings the backend chooses among, from native resolution to the smallest input extent.
        constexpr std::array kSettings{
            XESS_QUALITY_SETTING_AA,       XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS, XESS_QUALITY_SETTING_ULTRA_QUALITY,    XESS_QUALITY_SETTING_QUALITY,
            XESS_QUALITY_SETTING_BALANCED, XESS_QUALITY_SETTING_PERFORMANCE,        XESS_QUALITY_SETTING_ULTRA_PERFORMANCE
        };

        // The 1x1 `R16_FLOAT` texel of 1.0 an XeSS upscale binds for a null exposure.
        constexpr std::array<std::byte, 2> kExposureOne{ std::byte{ 0x00 }, std::byte{ 0x3C } };

        // The `R8_UNORM` texel of 0 an XeSS upscale's mask holds for a null reactive input: no change to XeSS's own decision.
        constexpr std::array<std::byte, 1> kMaskZero{ std::byte{ 0x00 } };

        // The responsive mask value XeSS clamps to: 1, so a reactive value of 1.0 ignores the history, as chapter 12 states,
        // rather than XeSS's default clamp of 0.8.
        constexpr float kMaxResponsive = 1.0f;

        // Returns the process-wide mutex held around every XeSS call but the execution and its exposure multiplier: XeSS
        // documents no thread safety, and the runtime module is one per process. It is a leaf.
        std::mutex& xessCalls()
        {
            static std::mutex mutex;
            return mutex;
        }

        // Returns the name of the XeSS result `result`.
        const char* resultName(xess_result_t result)
        {
            switch (result)
            {
            case XESS_RESULT_WARNING_NONEXISTING_FOLDER: return "XESS_RESULT_WARNING_NONEXISTING_FOLDER";
            case XESS_RESULT_WARNING_OLD_DRIVER: return "XESS_RESULT_WARNING_OLD_DRIVER";
            case XESS_RESULT_SUCCESS: return "XESS_RESULT_SUCCESS";
            case XESS_RESULT_ERROR_UNSUPPORTED_DEVICE: return "XESS_RESULT_ERROR_UNSUPPORTED_DEVICE";
            case XESS_RESULT_ERROR_UNSUPPORTED_DRIVER: return "XESS_RESULT_ERROR_UNSUPPORTED_DRIVER";
            case XESS_RESULT_ERROR_UNINITIALIZED: return "XESS_RESULT_ERROR_UNINITIALIZED";
            case XESS_RESULT_ERROR_INVALID_ARGUMENT: return "XESS_RESULT_ERROR_INVALID_ARGUMENT";
            case XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: return "XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY";
            case XESS_RESULT_ERROR_DEVICE: return "XESS_RESULT_ERROR_DEVICE";
            case XESS_RESULT_ERROR_NOT_IMPLEMENTED: return "XESS_RESULT_ERROR_NOT_IMPLEMENTED";
            case XESS_RESULT_ERROR_INVALID_CONTEXT: return "XESS_RESULT_ERROR_INVALID_CONTEXT";
            case XESS_RESULT_ERROR_OPERATION_IN_PROGRESS: return "XESS_RESULT_ERROR_OPERATION_IN_PROGRESS";
            case XESS_RESULT_ERROR_UNSUPPORTED: return "XESS_RESULT_ERROR_UNSUPPORTED";
            case XESS_RESULT_ERROR_CANT_LOAD_LIBRARY: return "XESS_RESULT_ERROR_CANT_LOAD_LIBRARY";
            case XESS_RESULT_ERROR_WRONG_CALL_ORDER: return "XESS_RESULT_ERROR_WRONG_CALL_ORDER";
            case XESS_RESULT_ERROR_UNKNOWN: return "XESS_RESULT_ERROR_UNKNOWN";
            }
            return "an unknown result";
        }

        // A call failed when it returned an error; the warnings XeSS returns are positive and leave the call done.
        bool failed(xess_result_t result)
        {
            return result < XESS_RESULT_SUCCESS;
        }

        // Resolves the export `name` of `module` into `entry`; returns false, and logs a warning, when it is missing.
        template<typename T> bool resolve(HMODULE module, const char* name, T& entry)
        {
            entry = reinterpret_cast<T>(GetProcAddress(module, name));
            if (entry == nullptr)
            {
                ROJORHI_LOG_WARN("the XeSS runtime exports no {} (error {}), so XeSS is unavailable", name, GetLastError());
                return false;
            }
            return true;
        }

        // The input extents one XeSS quality setting takes for an output extent.
        struct SettingRange
        {
            xess_quality_settings_t setting = XESS_QUALITY_SETTING_AA; // The setting.
            xess_2d_t optimal = {};                                    // The input extent the setting is tuned for.
            xess_2d_t min = {};                                        // The smallest input extent it takes.
            xess_2d_t max = {};                                        // The largest.
        };

        // Reads the input extents of `setting` for `output` on `context`. Returns nothing when XeSS refuses the setting. The
        // caller holds the XeSS mutex.
        std::optional<SettingRange> settingRangeOf(
            const d3d12::XessEntries& entries, xess_context_handle_t context, xess_2d_t output, xess_quality_settings_t setting
        )
        {
            SettingRange range;
            range.setting = setting;
            if (failed(entries.optimalInput(context, &output, setting, &range.optimal, &range.min, &range.max)) || range.optimal.x == 0 || range.optimal.y == 0)
            {
                return std::nullopt;
            }
            return range;
        }

        // Returns the `xess_init_flags_t` of `flags`. The exposure texture and the responsive mask are always taken, since
        // either may be null on any frame and the backend binds its own then; with AutoExposure XeSS computes the exposure.
        uint32_t initFlags(UpscalerFlags flags)
        {
            uint32_t native = XESS_INIT_FLAG_RESPONSIVE_PIXEL_MASK;
            if ((flags & UpscalerFlags::HDR) == UpscalerFlags::None)
            {
                native |= XESS_INIT_FLAG_LDR_INPUT_COLOR;
            }
            if ((flags & UpscalerFlags::ReversedDepth) != UpscalerFlags::None)
            {
                native |= XESS_INIT_FLAG_INVERTED_DEPTH;
            }
            native |= (flags & UpscalerFlags::AutoExposure) != UpscalerFlags::None ? XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE : XESS_INIT_FLAG_EXPOSURE_SCALE_TEXTURE;
            return native;
        }

        // Returns the error of a creation of `record` that XeSS refused in `what` with `result`: `OutOfMemory` when the device
        // ran out of memory, `Unsupported` when XeSS rejects the device, the driver or an argument, `DriverFailure` otherwise.
        Error refusal(const core::UpscalerRecord& record, std::string_view what, xess_result_t result)
        {
            ErrorCategory category = ErrorCategory::DriverFailure;
            switch (result)
            {
            case XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: category = ErrorCategory::OutOfMemory; break;
            case XESS_RESULT_ERROR_UNSUPPORTED_DEVICE:
            case XESS_RESULT_ERROR_UNSUPPORTED_DRIVER:
            case XESS_RESULT_ERROR_INVALID_ARGUMENT:
            case XESS_RESULT_ERROR_UNSUPPORTED: category = ErrorCategory::Unsupported; break;
            default: break;
            }
            return Error{ category,
                          std::format(
                              "{} refused XeSS upscaler \"{}\" of {}x{} to {}x{} with {} ({})",
                              what,
                              record.label,
                              record.input.width,
                              record.input.height,
                              record.output.width,
                              record.output.height,
                              resultName(result),
                              static_cast<int>(result)
                          ) };
        }

        // Returns the native resource of `texture` from the texture payloads `textures`, or `fallback` for a null handle.
        ID3D12Resource* resourceOr(const core::HandlePool<Texture, core::TextureRecord>& textures, Texture texture, ID3D12Resource* fallback)
        {
            if (texture.bits == 0)
            {
                return fallback;
            }
            return static_cast<const d3d12::TexturePayload*>(textures.native(texture))->resource;
        }
    } // namespace
#endif

    namespace d3d12 {
        XessRuntime loadXess([[maybe_unused]] ID3D12Device12& device, [[maybe_unused]] std::wstring_view directory)
        {
            XessRuntime runtime;
#if defined(ROJORHI_D3D12_XESS)
            if (directory.empty())
            {
                return runtime;
            }
            std::wstring path(directory);
            path += L'\\';
            path += kXessRuntimeName;
            // An absent runtime is a supported state: the executable does not ship XeSS.
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            {
                return runtime;
            }
            // The runtime's own imports are searched in its directory and the default directories, never the current
            // directory or the PATH.
            const HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (module == nullptr)
            {
                ROJORHI_LOG_WARN("LoadLibraryExW of {} failed with error {}, so XeSS is unavailable", utf8(path), GetLastError());
                return runtime;
            }
            XessEntries entries;
            entries.module = module;
            const bool resolved = resolve(module, "xessGetVersion", entries.getVersion) && resolve(module, "xessD3D12CreateContext", entries.createContext) &&
                                  resolve(module, "xessD3D12Init", entries.init) && resolve(module, "xessD3D12Execute", entries.execute) &&
                                  resolve(module, "xessDestroyContext", entries.destroyContext) &&
                                  resolve(module, "xessGetOptimalInputResolution", entries.optimalInput) &&
                                  resolve(module, "xessSetMaxResponsiveMaskValue", entries.setMaxResponsiveMask) &&
                                  resolve(module, "xessSetExposureMultiplier", entries.setExposureMultiplier) &&
                                  resolve(module, "xessSetVelocityScale", entries.setVelocityScale);
            if (!resolved)
            {
                FreeLibrary(module);
                return runtime;
            }
            runtime.entries = entries;
            // A context made and destroyed at once tells whether XeSS takes the device and driver, and reads the input ranges.
            const std::lock_guard oneAtATime(xessCalls());
            xess_context_handle_t context = nullptr;
            if (const xess_result_t created = entries.createContext(static_cast<ID3D12Device*>(&device), &context); failed(created))
            {
                ROJORHI_LOG_WARN("xessD3D12CreateContext returned {} ({}), so XeSS is unavailable", resultName(created), static_cast<int>(created));
                return runtime;
            }
            // The range is what the settings cover without a gap, per axis the more cautious bound.
            std::vector<ScaleRange> scales;
            for (const xess_quality_settings_t setting : kSettings)
            {
                if (const std::optional<SettingRange> range = settingRangeOf(entries, context, xess_2d_t{ kReferenceWidth, kReferenceHeight }, setting);
                    range.has_value())
                {
                    scales.push_back(
                        ScaleRange{ std::max(
                                        static_cast<float>(range->min.x) / static_cast<float>(kReferenceWidth),
                                        static_cast<float>(range->min.y) / static_cast<float>(kReferenceHeight)
                                    ),
                                    std::min(
                                        static_cast<float>(range->max.x) / static_cast<float>(kReferenceWidth),
                                        static_cast<float>(range->max.y) / static_cast<float>(kReferenceHeight)
                                    ) }
                    );
                }
            }
            if (const xess_result_t destroyed = entries.destroyContext(context); failed(destroyed))
            {
                ROJORHI_LOG_ERROR("xessDestroyContext of the probe context returned {} ({})", resultName(destroyed), static_cast<int>(destroyed));
                std::abort();
            }
            const ScaleRange covered = contiguousScales(scales);
            if (covered.max <= 0.0f)
            {
                ROJORHI_LOG_WARN("XeSS reports no input extent for any quality setting, so XeSS is unavailable");
                return runtime;
            }
            runtime.available = true;
            runtime.minInputScale = covered.min;
            runtime.maxInputScale = std::min(covered.max, 1.0f);
#endif
            return runtime;
        }

        void unloadXess([[maybe_unused]] XessRuntime& runtime)
        {
#if defined(ROJORHI_D3D12_XESS)
            if (runtime.entries.has_value())
            {
                FreeLibrary(runtime.entries->module);
            }
#endif
            runtime = XessRuntime{};
        }

        Result<void> createXess(DeviceImpl& impl, const core::UpscalerRecord& record, UpscalerPayload& payload)
        {
#if defined(ROJORHI_D3D12_XESS)
            ROJORHI_INTERNAL_ASSERT(impl.xess.available && impl.xess.entries.has_value(), "the D3D12 device listed XeSS with no XeSS runtime");
            const XessEntries& entries = *impl.xess.entries;
            // XeSS writes the output through an unordered-access view of the resource's own format, which an sRGB format has not,
            // and its guide requires the output in the color input's format.
            if (record.outputFormat == Format::RGBA8Unorm_sRGB || record.outputFormat != record.color)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "XeSS upscaler \"{}\" has output format {} and color format {}; XeSS writes the output in the color "
                               "input's format, and never an sRGB one",
                               record.label,
                               static_cast<uint32_t>(record.outputFormat),
                               static_cast<uint32_t>(record.color)
                           ) }
                );
            }
            // XeSS reads an exposure texture and a responsive mask on every frame it was initialized for; these stand in for a
            // null exposure, which the reference reads as 1.0, and a null reactive input.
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
            Result<Com<ID3D12Resource>> mask =
                createUpscaleInput(impl, DXGI_FORMAT_R8_UNORM, record.input.width, record.input.height, kMaskZero, std::format("{}.mask", record.label));
            if (!mask)
            {
                return std::unexpected(std::move(mask.error()));
            }
            payload.mask = std::move(*mask);
            const std::lock_guard oneAtATime(xessCalls());
            xess_context_handle_t context = nullptr;
            if (const xess_result_t created = entries.createContext(static_cast<ID3D12Device*>(impl.device()), &context); failed(created))
            {
                return std::unexpected(refusal(record, "xessD3D12CreateContext", created));
            }
            payload.xess = context;
            // xess.h requires the input's aspect ratio to be the output's, so a creation whose input height is more than one
            // texel off the height that ratio gives its width is refused here, before a first execution could be.
            const int64_t scaledHeight = (int64_t{ record.input.width } * record.output.height + record.output.width / 2) / record.output.width;
            if (std::abs(scaledHeight - int64_t{ record.input.height }) > 1)
            {
                return std::unexpected(
                    Error{ ErrorCategory::Unsupported,
                           std::format(
                               "XeSS takes an input of its output's aspect ratio, and the {}x{} input of upscaler \"{}\" "
                               "is not that of its {}x{} output",
                               record.input.width,
                               record.input.height,
                               record.label,
                               record.output.width,
                               record.output.height
                           ) }
                );
            }
            // The setting whose input range holds the input extent and is tuned nearest to it.
            const xess_2d_t output{ record.output.width, record.output.height };
            std::optional<SettingRange> chosen;
            std::string ranges;
            for (const xess_quality_settings_t setting : kSettings)
            {
                const std::optional<SettingRange> range = settingRangeOf(entries, context, output, setting);
                if (!range.has_value())
                {
                    continue;
                }
                ranges += std::format(" {}x{} to {}x{};", range->min.x, range->min.y, range->max.x, range->max.y);
                const bool holds = record.input.width >= range->min.x && record.input.width <= range->max.x && record.input.height >= range->min.y &&
                                   record.input.height <= range->max.y;
                const auto distance = [&](const SettingRange& candidate) {
                    return std::abs(static_cast<int64_t>(candidate.optimal.x) - record.input.width) +
                           std::abs(static_cast<int64_t>(candidate.optimal.y) - record.input.height);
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
                               "no XeSS quality setting takes the {}x{} input of upscaler \"{}\" to its {}x{} output; the settings take{}",
                               record.input.width,
                               record.input.height,
                               record.label,
                               record.output.width,
                               record.output.height,
                               ranges.empty() ? std::string(" none") : ranges
                           ) }
                );
            }
            if (const xess_result_t clamped = entries.setMaxResponsiveMask(context, kMaxResponsive); failed(clamped))
            {
                return std::unexpected(refusal(record, "xessSetMaxResponsiveMaskValue", clamped));
            }
            payload.minContent = { chosen->min.x, chosen->min.y };
            xess_d3d12_init_params_t init = {};
            init.outputResolution = output;
            init.qualitySetting = chosen->setting;
            init.initFlags = initFlags(record.flags);
            init.creationNodeMask = 1;
            init.visibleNodeMask = 1;
            if (const xess_result_t initialized = entries.init(context, &init); failed(initialized))
            {
                return std::unexpected(refusal(record, "xessD3D12Init", initialized));
            }
            return {};
#else
            (void)impl;
            (void)payload;
            ROJORHI_INTERNAL_ASSERT(false, "the D3D12 device listed XeSS in a build without the XeSS SDK");
            return std::unexpected(
                Error{ ErrorCategory::Unsupported, std::format("XeSS upscaler \"{}\": XeSS is not compiled into this build", record.label) }
            );
#endif
        }

        void destroyXess([[maybe_unused]] DeviceImpl& impl, [[maybe_unused]] UpscalerPayload& payload, [[maybe_unused]] std::string_view label)
        {
#if defined(ROJORHI_D3D12_XESS)
            if (payload.xess == nullptr)
            {
                return;
            }
            ROJORHI_INTERNAL_ASSERT(impl.xess.entries.has_value(), "an XeSS context outlived the XeSS runtime that made it");
            const std::lock_guard oneAtATime(xessCalls());
            if (const xess_result_t destroyed = impl.xess.entries->destroyContext(payload.xess); failed(destroyed))
            {
                ROJORHI_LOG_ERROR("xessDestroyContext for upscaler \"{}\" returned {} ({})", label, resultName(destroyed), static_cast<int>(destroyed));
                std::abort();
            }
            payload.xess = nullptr;
#endif
        }

        void recordXess([[maybe_unused]] CommandListImpl& list, [[maybe_unused]] UpscalerPayload& payload, [[maybe_unused]] const UpscaleParams& params)
        {
#if defined(ROJORHI_D3D12_XESS)
            const DeviceImpl& impl = d3d12::deviceOf(list);
            ROJORHI_INTERNAL_ASSERT(impl.xess.entries.has_value(), "an XeSS upscale was recorded on a D3D12 device with no XeSS runtime");
            const XessEntries& entries = *impl.xess.entries;
            // XeSS divides its exposure by nothing of its own: a pre-exposed color input takes the inverse pre-exposure as the
            // exposure multiplier, which XeSS applies to every exposure it uses. Only this upscaler's one upscale of the frame
            // writes it (VU-rojo-upscale-0008).
            const float multiplier = 1.0f / params.preExposure;
            if (multiplier != payload.exposureMultiplier)
            {
                if (const xess_result_t set = entries.setExposureMultiplier(payload.xess, multiplier); failed(set))
                {
                    ROJORHI_LOG_FATAL("xessSetExposureMultiplier refused the upscale \"{}\" with {}", list.core.scopeLog.back().label, resultName(set));
                    std::abort();
                }
                payload.exposureMultiplier = multiplier;
                core::noteNativeCall(list.core);
            }
            // XeSS scales the motion it reads by its velocity scale, which `motionScaleX` and `motionScaleY` give.
            if (params.motionScaleX != payload.velocityScaleX || params.motionScaleY != payload.velocityScaleY)
            {
                if (const xess_result_t set = entries.setVelocityScale(payload.xess, params.motionScaleX, params.motionScaleY); failed(set))
                {
                    ROJORHI_LOG_FATAL("xessSetVelocityScale refused the upscale \"{}\" with {}", list.core.scopeLog.back().label, resultName(set));
                    std::abort();
                }
                payload.velocityScaleX = params.motionScaleX;
                payload.velocityScaleY = params.motionScaleY;
                core::noteNativeCall(list.core);
            }
            // The payloads are fixed from creation to retirement, so each is read with one load and no lock (ADR 0020).
            const core::HandlePool<Texture, core::TextureRecord>& textures = list.core.device->pool<Texture>();
            const auto& color = *static_cast<const d3d12::TexturePayload*>(textures.native(params.color));
            xess_d3d12_execute_params_t execute = {};
            execute.pColorTexture = color.resource;
            execute.pVelocityTexture = resourceOr(textures, params.motion, nullptr);
            execute.pDepthTexture = resourceOr(textures, params.depth, nullptr);
            execute.pExposureScaleTexture = resourceOr(textures, params.exposure, payload.exposure.get());
            execute.pResponsivePixelMaskTexture = resourceOr(textures, params.reactive, payload.mask.get());
            execute.pOutputTexture = resourceOr(textures, params.output, nullptr);
            execute.jitterOffsetX = params.jitterX;
            execute.jitterOffsetY = params.jitterY;
            execute.exposureScale = 1.0f;
            execute.resetHistory = params.reset ? 1u : 0u;
            // A non-zero content is at least the chosen setting's smallest input (VU-rojo-upscale-0018), within XeSS's range.
            const bool wholeInput = params.inputContent.width == 0 && params.inputContent.height == 0;
            execute.inputWidth = wholeInput ? color.width : params.inputContent.width;
            execute.inputHeight = wholeInput ? color.height : params.inputContent.height;
            auto* native = static_cast<ID3D12GraphicsCommandList*>(list.state.list.get());
            const xess_result_t result = entries.execute(payload.xess, native, &execute);
            core::noteNativeCall(list.core);
            if (failed(result))
            {
                ROJORHI_LOG_FATAL(
                    "xessD3D12Execute refused the upscale \"{}\" with {} ({})", list.core.scopeLog.back().label, resultName(result), static_cast<int>(result)
                );
                std::abort();
            }
#endif
        }
    } // namespace d3d12
} // namespace rojoRHI
