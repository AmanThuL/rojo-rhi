//----------------------------------------------------------------------------------------------------------------------
/// @file NativeD3D12.cpp
/// @brief Implements the native D3D12 arm of the indexed-draw measurement.
//----------------------------------------------------------------------------------------------------------------------
#include "IndexedDraw.h"

#if defined(ROJORHI_MEASURE_BACKEND_D3D12)
#include "Shaders.h"

#include <windows.h>

#include <initguid.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace rojoRHI::measure {
    namespace {
        using Microsoft::WRL::ComPtr;

        constexpr DWORD kWaitMilliseconds = 60'000;
        constexpr uint64_t kArenaAlignment = 256;
        constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        constexpr D3D12_VIEWPORT kViewport{ 0.0f, 0.0f, static_cast<float>(kTargetSize), static_cast<float>(kTargetSize), 0.0f, 1.0f };
        constexpr D3D12_RECT kScissor{ 0, 0, kTargetSize, kTargetSize };

        std::unexpected<std::string> failed(std::string_view operation, HRESULT result)
        {
            return std::unexpected(std::format("{} failed with HRESULT 0x{:08X}", operation, static_cast<uint32_t>(result)));
        }

#if defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
        class DebugMessages
        {
          public:
            ~DebugMessages()
            {
                if (FAILED(detach()))
                {
                    std::terminate();
                }
            }

            std::expected<void, std::string> attach(ID3D12Device12& device)
            {
                ComPtr<ID3D12InfoQueue1> queue;
                if (const HRESULT got = device.QueryInterface(IID_PPV_ARGS(&queue)); FAILED(got))
                {
                    return failed("QueryInterface(ID3D12InfoQueue1)", got);
                }
                const HRESULT registered = queue->RegisterMessageCallback(onMessage, D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS, this, &m_cookie);
                if (FAILED(registered))
                {
                    return failed("ID3D12InfoQueue1::RegisterMessageCallback", registered);
                }
                m_queue = std::move(queue);
                return {};
            }

            HRESULT detach() noexcept
            {
                if (!m_queue)
                {
                    return S_OK;
                }
                const HRESULT unregistered = m_queue->UnregisterMessageCallback(m_cookie);
                if (SUCCEEDED(unregistered))
                {
                    m_queue.Reset();
                }
                return unregistered;
            }

            std::expected<void, std::string> check()
            {
                const std::lock_guard lock(m_mutex);
                if (!m_errors.empty())
                {
                    return std::unexpected(m_errors.front());
                }
                return {};
            }

          private:
            static void __stdcall onMessage(
                D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, LPCSTR description, void* context
            ) noexcept
            {
                if (severity == D3D12_MESSAGE_SEVERITY_ERROR || severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)
                {
                    auto& messages = *static_cast<DebugMessages*>(context);
                    const std::lock_guard lock(messages.m_mutex);
                    messages.m_errors.push_back(
                        std::format("D3D12 debug layer message {}: {}", static_cast<int>(id), description != nullptr ? description : "")
                    );
                }
            }

            std::mutex m_mutex;
            std::vector<std::string> m_errors;
            ComPtr<ID3D12InfoQueue1> m_queue;
            DWORD m_cookie = 0;
        };
#endif

        std::expected<void, std::string> setName(ID3D12Object& object, const wchar_t* label)
        {
            if (const HRESULT named = object.SetName(label); FAILED(named))
            {
                return failed("ID3D12Object::SetName", named);
            }
            return {};
        }

        std::expected<std::string, std::string> utf8(std::wstring_view text)
        {
            const int length = static_cast<int>(text.size());
            const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
            if (size == 0)
            {
                return failed("WideCharToMultiByte", HRESULT_FROM_WIN32(GetLastError()));
            }
            std::string result(static_cast<size_t>(size), '\0');
            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, result.data(), size, nullptr, nullptr) == 0)
            {
                return failed("WideCharToMultiByte", HRESULT_FROM_WIN32(GetLastError()));
            }
            return result;
        }

        std::expected<ComPtr<ID3D12DeviceFactory>, std::string> createFactory()
        {
            ComPtr<ID3D12SDKConfiguration1> configuration;
            if (const HRESULT got = D3D12GetInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&configuration)); FAILED(got))
            {
                return failed("D3D12GetInterface(CLSID_D3D12SDKConfiguration)", got);
            }
            std::wstring path(32'768, L'\0');
            const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (length == 0 || length == path.size())
            {
                return failed("GetModuleFileNameW", HRESULT_FROM_WIN32(GetLastError()));
            }
            path.resize(length);
            path.resize(path.find_last_of(L"\\/") + 1);
            path += L"D3D12\\";
            const auto runtime = utf8(path);
            if (!runtime)
            {
                return std::unexpected(runtime.error());
            }
            ComPtr<ID3D12DeviceFactory> factory;
            if (const HRESULT created = configuration->CreateDeviceFactory(D3D12_SDK_VERSION, runtime->c_str(), IID_PPV_ARGS(&factory)); FAILED(created))
            {
                return failed(std::format("CreateDeviceFactory({}, {})", D3D12_SDK_VERSION, *runtime), created);
            }
#if defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
            ComPtr<ID3D12Debug1> debug;
            if (const HRESULT got = factory->GetConfigurationInterface(CLSID_D3D12Debug, IID_PPV_ARGS(&debug)); FAILED(got))
            {
                return failed("GetConfigurationInterface(CLSID_D3D12Debug)", got);
            }
            debug->EnableDebugLayer();
#if defined(ROJORHI_D3D12_DEBUG_GBV)
            debug->SetEnableGPUBasedValidation(TRUE);
#endif
            ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> dred;
            if (const HRESULT got = factory->GetConfigurationInterface(CLSID_D3D12DeviceRemovedExtendedData, IID_PPV_ARGS(&dred)); FAILED(got))
            {
                return failed("GetConfigurationInterface(CLSID_D3D12DeviceRemovedExtendedData)", got);
            }
            dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            dred->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
#endif
            return factory;
        }

        template<class T> std::expected<void, std::string> checkFeature(ID3D12Device12& device, D3D12_FEATURE feature, T& data, std::string_view name)
        {
            if (const HRESULT checked = device.CheckFeatureSupport(feature, &data, static_cast<UINT>(sizeof(data))); FAILED(checked))
            {
                return failed(name, checked);
            }
            return {};
        }

        // Match the backend's hardware floor and its choice of heap for the CPU-written frame arena.
        std::expected<D3D12_HEAP_TYPE, std::string> frameHeap(ID3D12Device12& device)
        {
            D3D12_FEATURE_DATA_SHADER_MODEL model{ D3D_SHADER_MODEL_6_6 };
            if (const auto checked = checkFeature(device, D3D12_FEATURE_SHADER_MODEL, model, "CheckFeatureSupport(SHADER_MODEL)"); !checked)
            {
                return std::unexpected(checked.error());
            }
            D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
            if (const auto checked = checkFeature(device, D3D12_FEATURE_D3D12_OPTIONS, options, "CheckFeatureSupport(OPTIONS)"); !checked)
            {
                return std::unexpected(checked.error());
            }
            D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
            if (const auto checked = checkFeature(device, D3D12_FEATURE_D3D12_OPTIONS12, options12, "CheckFeatureSupport(OPTIONS12)"); !checked)
            {
                return std::unexpected(checked.error());
            }
            D3D12_FEATURE_DATA_D3D12_OPTIONS16 options16{};
            if (const auto checked = checkFeature(device, D3D12_FEATURE_D3D12_OPTIONS16, options16, "CheckFeatureSupport(OPTIONS16)"); !checked)
            {
                return std::unexpected(checked.error());
            }
            if (model.HighestShaderModel < D3D_SHADER_MODEL_6_6 || options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_3 ||
                !options.TypedUAVLoadAdditionalFormats || options.ResourceHeapTier < D3D12_RESOURCE_HEAP_TIER_2 || !options12.EnhancedBarriersSupported ||
                !options16.DynamicDepthBiasSupported)
            {
                return std::unexpected("does not meet the D3D12 hardware floor");
            }
            return options16.GPUUploadHeapSupported ? D3D12_HEAP_TYPE_GPU_UPLOAD : D3D12_HEAP_TYPE_UPLOAD;
        }

        struct DrawShaders
        {
            std::vector<std::byte> vertex;
            std::vector<std::byte> pixel;
        };

        // The embedded .d3d12lib lists each entry's length, followed by their signed DXIL in entry order.
        std::expected<DrawShaders, std::string> loadDrawShaders()
        {
            std::string_view library(reinterpret_cast<const char*>(embedded::kIndexedDrawLibrary), sizeof(embedded::kIndexedDrawLibrary));
            const auto nextLine = [&library]() -> std::string_view {
                const size_t newline = library.find('\n');
                if (newline == std::string_view::npos)
                {
                    return {};
                }
                const std::string_view line = library.substr(0, newline);
                library.remove_prefix(newline + 1);
                return line;
            };
            const auto parseSize = [](std::string_view token, size_t& size) {
                const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), size);
                return error == std::errc{} && end == token.data() + token.size();
            };
            const auto invalid = std::unexpected(std::string("invalid embedded IndexedDraw D3D12 shader library"));
            if (nextLine() != "rojorhi.d3d12.shaderlibrary" || !nextLine().starts_with("abi "))
            {
                return invalid;
            }
            struct Entry
            {
                size_t offset = 0;
                size_t size = 0;
            };
            Entry vertex;
            Entry pixel;
            size_t offset = 0;
            std::string_view line = nextLine();
            for (; line.starts_with("entry "); line = nextLine())
            {
                size_t size = 0;
                if (!parseSize(line.substr(line.find_last_of(' ') + 1), size) || size < 4 || size > library.size() || offset > library.size() - size)
                {
                    return invalid;
                }
                if (line.starts_with("entry drawVertex vertex "))
                {
                    vertex = { offset, size };
                }
                else if (line.starts_with("entry drawFragment fragment "))
                {
                    pixel = { offset, size };
                }
                offset += size;
            }
            if (line == "drawid" || line.starts_with("drawid "))
            {
                line = nextLine();
            }
            size_t total = 0;
            if (!line.starts_with("dxil ") || !parseSize(line.substr(5), total) || total != offset || total != library.size() || vertex.size == 0 ||
                pixel.size == 0 || !library.substr(vertex.offset, vertex.size).starts_with("DXBC") ||
                !library.substr(pixel.offset, pixel.size).starts_with("DXBC"))
            {
                return invalid;
            }
            // Like the harness's file reader, give each stage its own byte buffer.
            const auto payload = std::as_bytes(std::span(library.data(), library.size()));
            const auto vertexBytes = payload.subspan(vertex.offset, vertex.size);
            const auto pixelBytes = payload.subspan(pixel.offset, pixel.size);
            return DrawShaders{ { vertexBytes.begin(), vertexBytes.end() }, { pixelBytes.begin(), pixelBytes.end() } };
        }

        std::expected<void, std::string> createRootSignature(ID3D12Device12& device, ComPtr<ID3D12RootSignature>& root)
        {
            // As in NativeC2, only the vertex shader reads t0 and neither shader needs the draw-id constant.
            D3D12_ROOT_PARAMETER1 parameter{};
            parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            parameter.Descriptor = { 0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE };
            parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters = 1;
            desc.Desc_1_1.pParameters = &parameter;
            desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;

            ComPtr<ID3D12DeviceConfiguration> configuration;
            if (const HRESULT got = device.QueryInterface(IID_PPV_ARGS(&configuration)); FAILED(got))
            {
                return failed("QueryInterface(ID3D12DeviceConfiguration)", got);
            }
            ComPtr<ID3DBlob> blob;
            ComPtr<ID3DBlob> errors;
            if (const HRESULT serialized = configuration->SerializeVersionedRootSignature(&desc, &blob, &errors); FAILED(serialized))
            {
                std::string message = failed("SerializeVersionedRootSignature", serialized).error();
                if (errors && errors->GetBufferSize() != 0)
                {
                    const std::string_view detail(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
                    message += std::format(": {}", detail.substr(0, detail.find('\0')));
                }
                return std::unexpected(std::move(message));
            }
            if (const HRESULT created = device.CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)); FAILED(created))
            {
                return failed("CreateRootSignature", created);
            }
            return setName(*root.Get(), L"indexed-draw.root");
        }

        size_t alignUp(size_t value, size_t alignment)
        {
            return (value + alignment - 1) & ~(alignment - 1);
        }

        // Each subobject starts at a multiple of the pointer size, with its value at the value's own alignment.
        struct PipelineStream
        {
            std::array<uint64_t, 128> words{};
            size_t size = 0;
            bool overflow = false;
        };

        template<class Value> void addSubobject(PipelineStream& stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const Value& value)
        {
            const size_t valueAt = alignUp(stream.size + sizeof(type), alignof(Value));
            const size_t end = alignUp(valueAt + sizeof(Value), sizeof(void*));
            if (end > sizeof(stream.words))
            {
                stream.overflow = true;
                return;
            }
            auto* bytes = reinterpret_cast<std::byte*>(stream.words.data());
            std::memcpy(bytes + stream.size, &type, sizeof(type));
            std::memcpy(bytes + valueAt, &value, sizeof(Value));
            stream.size = end;
        }

        std::expected<void, std::string> createPipeline(ID3D12Device12& device, ID3D12RootSignature* root, ComPtr<ID3D12PipelineState>& pipeline)
        {
            const auto shaders = loadDrawShaders();
            if (!shaders)
            {
                return std::unexpected(shaders.error());
            }

            D3D12_BLEND_DESC blend{};
            for (D3D12_RENDER_TARGET_BLEND_DESC& target : blend.RenderTarget)
            {
                target = { FALSE,
                           FALSE,
                           D3D12_BLEND_ONE,
                           D3D12_BLEND_ZERO,
                           D3D12_BLEND_OP_ADD,
                           D3D12_BLEND_ONE,
                           D3D12_BLEND_ZERO,
                           D3D12_BLEND_OP_ADD,
                           D3D12_LOGIC_OP_NOOP,
                           D3D12_COLOR_WRITE_ENABLE_ALL };
            }
            constexpr D3D12_RASTERIZER_DESC2 kRasterizer{ D3D12_FILL_MODE_SOLID,
                                                          D3D12_CULL_MODE_NONE,
                                                          TRUE,
                                                          0.0f,
                                                          0.0f,
                                                          0.0f,
                                                          TRUE,
                                                          D3D12_LINE_RASTERIZATION_MODE_ALIASED,
                                                          0,
                                                          D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF };
            constexpr D3D12_DEPTH_STENCILOP_DESC1 kStencil{
                D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS, 0xFF, 0xFF
            };
            constexpr D3D12_DEPTH_STENCIL_DESC2 kDepthStencil{ FALSE, D3D12_DEPTH_WRITE_MASK_ZERO, D3D12_COMPARISON_FUNC_ALWAYS, FALSE, kStencil, kStencil,
                                                               FALSE };

            PipelineStream stream{};
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, root);
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, D3D12_SHADER_BYTECODE{ shaders->vertex.data(), shaders->vertex.size() });
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT, D3D12_INPUT_LAYOUT_DESC{});
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE{ shaders->pixel.data(), shaders->pixel.size() });
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, blend);
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, std::numeric_limits<UINT>::max());
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2, kRasterizer);
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2, kDepthStencil);
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY{ { kColorFormat }, 1 });
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT_UNKNOWN);
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC{ 1, 0 });
            addSubobject(stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS, D3D12_PIPELINE_STATE_FLAG_NONE);
            if (stream.overflow)
            {
                return std::unexpected("indexed-draw pipeline stream outgrew its storage");
            }

            const D3D12_PIPELINE_STATE_STREAM_DESC desc{ stream.size, stream.words.data() };
            if (const HRESULT created = device.CreatePipelineState(&desc, IID_PPV_ARGS(&pipeline)); FAILED(created))
            {
                return failed("CreatePipelineState", created);
            }
            return setName(*pipeline.Get(), L"indexed-draw");
        }

        struct FrameSlot
        {
            ComPtr<ID3D12CommandAllocator> allocator;
            ComPtr<ID3D12GraphicsCommandList9> list;
            ComPtr<ID3D12Resource> target;
            ComPtr<ID3D12Resource> arena;
            D3D12_RENDER_PASS_RENDER_TARGET_DESC color{};
            std::byte* arenaData = nullptr;
            D3D12_GPU_VIRTUAL_ADDRESS arenaAddress = 0;
            uint64_t arenaUsed = 0;

            D3D12_GPU_VIRTUAL_ADDRESS push(std::span<const std::byte> bytes)
            {
                // The arena has one aligned block for each iteration of the draw loop.
                const uint64_t offset = (arenaUsed + kArenaAlignment - 1) & ~(kArenaAlignment - 1);
                std::memcpy(arenaData + offset, bytes.data(), bytes.size());
                arenaUsed = offset + bytes.size();
                return arenaAddress + offset;
            }
        };

        struct NativeState
        {
            ComPtr<ID3D12DeviceFactory> factory;
            ComPtr<ID3D12Device12> device;
            ComPtr<ID3D12CommandQueue> queue;
            ComPtr<ID3D12Fence> fence;
            ComPtr<ID3D12RootSignature> root;
            ComPtr<ID3D12PipelineState> pipeline;
            ComPtr<ID3D12DescriptorHeap> views;
            ComPtr<ID3D12DescriptorHeap> samplers;
            ComPtr<ID3D12DescriptorHeap> rtvs;
            ComPtr<ID3D12Resource> indices;
            ComPtr<ID3D12Resource> staging;
            std::array<FrameSlot, kFrameSlots> slots;
            std::unique_ptr<void, decltype(&CloseHandle)> event{ nullptr, &CloseHandle };
            D3D12_HEAP_TYPE arenaHeap = D3D12_HEAP_TYPE_UPLOAD;
            uint64_t fenceValue = 0;
            bool inFlight = false;
#if defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
            DebugMessages debugMessages;
#endif

            std::expected<void, std::string> openDevice(std::string& gpuName);
            std::expected<void, std::string> createHeaps();
            std::expected<void, std::string> createSlot(FrameSlot& slot, D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint64_t arenaBytes);
            std::expected<void, std::string> createBuffer(D3D12_HEAP_TYPE heap, uint64_t bytes, const wchar_t* label, ComPtr<ID3D12Resource>& buffer);
            std::expected<void, std::string> uploadIndices(FrameSlot& slot);
            std::expected<void, std::string> signalAndWait(std::string_view label);
            std::expected<void, std::string> submitAndWait(ID3D12GraphicsCommandList9* list, std::string_view label);
            std::expected<void, std::string> readTarget(FrameSlot& slot, std::vector<std::byte>& bytes);
        };

        std::expected<void, std::string> NativeState::openDevice(std::string& gpuName)
        {
            auto createdFactory = createFactory();
            if (!createdFactory)
            {
                return std::unexpected(createdFactory.error());
            }
            factory = std::move(*createdFactory);
            ComPtr<IDXGIFactory6> dxgi;
            if (const HRESULT created = CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgi)); FAILED(created))
            {
                return failed("CreateDXGIFactory2", created);
            }

            std::string firstFailure;
            for (UINT index = 0; !device; ++index)
            {
                ComPtr<IDXGIAdapter1> adapter;
#if defined(ROJORHI_D3D12_ADAPTER_WARP)
                if (index != 0)
                {
                    break;
                }
                if (const HRESULT found = dxgi->EnumWarpAdapter(IID_PPV_ARGS(&adapter)); FAILED(found))
                {
                    return failed("EnumWarpAdapter", found);
                }
#else
                const HRESULT found = dxgi->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
                if (found == DXGI_ERROR_NOT_FOUND)
                {
                    break;
                }
                if (FAILED(found))
                {
                    return failed("EnumAdapterByGpuPreference", found);
                }
#endif
                DXGI_ADAPTER_DESC1 desc{};
                if (const HRESULT described = adapter->GetDesc1(&desc); FAILED(described))
                {
                    return failed("IDXGIAdapter1::GetDesc1", described);
                }
#if !defined(ROJORHI_D3D12_ADAPTER_WARP)
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                {
                    continue;
                }
#endif
                const auto name = utf8(desc.Description);
                if (!name)
                {
                    return std::unexpected(name.error());
                }
                ComPtr<ID3D12Device12> candidate;
                if (const HRESULT created = factory->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_2, IID_PPV_ARGS(&candidate)); FAILED(created))
                {
                    if (firstFailure.empty())
                    {
                        firstFailure = failed(std::format("CreateDevice at feature level 12_2 on {}", *name), created).error();
                    }
                    continue;
                }
                const auto heap = frameHeap(*candidate.Get());
                if (!heap)
                {
                    if (firstFailure.empty())
                    {
                        firstFailure = std::format("{}: {}", *name, heap.error());
                    }
                    continue;
                }
                device = std::move(candidate);
                arenaHeap = *heap;
                gpuName = *name;
            }
            if (!device)
            {
                return std::unexpected(firstFailure.empty() ? std::string("no D3D12 adapter of the configured kind") : std::move(firstFailure));
            }
#if defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
            if (const auto attached = debugMessages.attach(*device.Get()); !attached)
            {
                return attached;
            }
#endif
            return setName(*device.Get(), L"indexed-draw");
        }

        std::expected<void, std::string> NativeState::createHeaps()
        {
            const auto create = [&](D3D12_DESCRIPTOR_HEAP_TYPE type,
                                    UINT count,
                                    D3D12_DESCRIPTOR_HEAP_FLAGS flags,
                                    const wchar_t* label,
                                    ComPtr<ID3D12DescriptorHeap>& heap) -> std::expected<void, std::string> {
                const D3D12_DESCRIPTOR_HEAP_DESC desc{ type, count, flags, 0 };
                if (const HRESULT created = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)); FAILED(created))
                {
                    return failed(std::format("CreateDescriptorHeap (type {})", static_cast<int>(type)), created);
                }
                return setName(*heap.Get(), label);
            };
            if (auto made = create(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65'536, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"indexed-draw.views", views);
                !made)
            {
                return made;
            }
            if (auto made = create(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2'048, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, L"indexed-draw.samplers", samplers);
                !made)
            {
                return made;
            }
            // NativeC2 reserves descriptors 0 and 1 for the ABI's null raw views.
            const D3D12_CPU_DESCRIPTOR_HANDLE first = views->GetCPUDescriptorHandleForHeapStart();
            const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = DXGI_FORMAT_R32_TYPELESS;
            srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Buffer.NumElements = 1;
            srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            device->CreateShaderResourceView(nullptr, &srv, first);
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = DXGI_FORMAT_R32_TYPELESS;
            uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = 1;
            uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            device->CreateUnorderedAccessView(nullptr, nullptr, &uav, { first.ptr + step });
            return create(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kFrameSlots, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, L"indexed-draw.rtv", rtvs);
        }

        std::expected<void, std::string> NativeState::createBuffer(D3D12_HEAP_TYPE heap, uint64_t bytes, const wchar_t* label, ComPtr<ID3D12Resource>& buffer)
        {
            D3D12_HEAP_PROPERTIES properties{};
            properties.Type = heap;
            D3D12_RESOURCE_DESC1 desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = bytes;
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            const HRESULT created = device->CreateCommittedResource3(
                &properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&buffer)
            );
            if (FAILED(created))
            {
                return failed(std::format("CreateCommittedResource3 for {}-byte buffer", bytes), created);
            }
            return setName(*buffer.Get(), label);
        }

        std::expected<void, std::string> NativeState::createSlot(FrameSlot& slot, D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint64_t arenaBytes)
        {
            D3D12_HEAP_PROPERTIES properties{};
            properties.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC1 desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = kTargetSize;
            desc.Height = kTargetSize;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.Format = kColorFormat;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            const HRESULT created = device->CreateCommittedResource3(
                &properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_BARRIER_LAYOUT_RENDER_TARGET, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&slot.target)
            );
            if (FAILED(created))
            {
                return failed("CreateCommittedResource3 for color target", created);
            }
            if (auto named = setName(*slot.target.Get(), L"indexed-draw.target"); !named)
            {
                return named;
            }
            D3D12_RENDER_TARGET_VIEW_DESC view{};
            view.Format = kColorFormat;
            view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            device->CreateRenderTargetView(slot.target.Get(), &view, rtv);
            slot.color.cpuDescriptor = rtv;
            slot.color.BeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR;
            slot.color.BeginningAccess.Clear.ClearValue.Format = kColorFormat;
            slot.color.EndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE;

            if (const HRESULT allocated = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)); FAILED(allocated))
            {
                return failed("CreateCommandAllocator", allocated);
            }
            if (auto named = setName(*slot.allocator.Get(), L"indexed-draw.allocator"); !named)
            {
                return named;
            }
            const HRESULT listed = device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&slot.list));
            if (FAILED(listed))
            {
                return failed("CreateCommandList1", listed);
            }
            if (auto named = setName(*slot.list.Get(), L"indexed-draw.list"); !named)
            {
                return named;
            }
            if (auto made = createBuffer(arenaHeap, arenaBytes, L"indexed-draw.arena", slot.arena); !made)
            {
                return made;
            }
            void* mapped = nullptr;
            const D3D12_RANGE noRead{ 0, 0 };
            if (const HRESULT result = slot.arena->Map(0, &noRead, &mapped); FAILED(result))
            {
                return failed("Map of frame arena", result);
            }
            std::memset(mapped, 0, static_cast<size_t>(arenaBytes));
            slot.arenaData = static_cast<std::byte*>(mapped);
            slot.arenaAddress = slot.arena->GetGPUVirtualAddress();
            return {};
        }

        std::expected<void, std::string> NativeState::signalAndWait(std::string_view label)
        {
            if (const HRESULT signaled = queue->Signal(fence.Get(), ++fenceValue); FAILED(signaled))
            {
                return failed(std::format("{} Signal", label), signaled);
            }
            if (fence->GetCompletedValue() < fenceValue)
            {
                if (const HRESULT armed = fence->SetEventOnCompletion(fenceValue, event.get()); FAILED(armed))
                {
                    return failed(std::format("{} SetEventOnCompletion", label), armed);
                }
                const DWORD waited = WaitForSingleObject(event.get(), kWaitMilliseconds);
                if (waited == WAIT_TIMEOUT)
                {
                    return std::unexpected(std::format("{} wait timed out", label));
                }
                if (waited != WAIT_OBJECT_0)
                {
                    return failed(std::format("{} WaitForSingleObject", label), HRESULT_FROM_WIN32(GetLastError()));
                }
            }
            return {};
        }

        std::expected<void, std::string> NativeState::submitAndWait(ID3D12GraphicsCommandList9* list, std::string_view label)
        {
            ID3D12CommandList* const lists[] = { list };
            queue->ExecuteCommandLists(1, lists);
            inFlight = true;
            auto waited = signalAndWait(label);
            const HRESULT reason = device->GetDeviceRemovedReason();
            inFlight = !waited && reason == S_OK;
            if (reason != S_OK)
            {
                return failed(std::format("{} GetDeviceRemovedReason", label), reason);
            }
            return waited;
        }

        std::expected<void, std::string> NativeState::uploadIndices(FrameSlot& slot)
        {
            if (auto made = createBuffer(D3D12_HEAP_TYPE_DEFAULT, sizeof(kIndices), L"indexed-draw.indices", indices); !made)
            {
                return made;
            }
            if (auto made = createBuffer(D3D12_HEAP_TYPE_UPLOAD, sizeof(kIndices), L"indexed-draw.indices.staging", staging); !made)
            {
                return made;
            }
            const D3D12_RANGE noRead{ 0, 0 };
            void* mapped = nullptr;
            if (const HRESULT result = staging->Map(0, &noRead, &mapped); FAILED(result))
            {
                return failed("Map of index staging buffer", result);
            }
            std::memcpy(mapped, kIndices.data(), sizeof(kIndices));
            staging->Unmap(0, nullptr);
            if (const HRESULT reset = slot.list->Reset(slot.allocator.Get(), nullptr); FAILED(reset))
            {
                return failed("index upload command list Reset", reset);
            }
            slot.list->CopyBufferRegion(indices.Get(), 0, staging.Get(), 0, sizeof(kIndices));
            if (const HRESULT closed = slot.list->Close(); FAILED(closed))
            {
                return failed("index upload command list Close", closed);
            }
            if (auto uploaded = submitAndWait(slot.list.Get(), "index upload"); !uploaded)
            {
                return uploaded;
            }
            staging.Reset();
            return {};
        }

        std::expected<void, std::string> NativeState::readTarget(FrameSlot& slot, std::vector<std::byte>& bytes)
        {
            const D3D12_RESOURCE_DESC desc = slot.target->GetDesc();
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            UINT64 total = 0;
            device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
            if (auto made = createBuffer(D3D12_HEAP_TYPE_READBACK, total, L"indexed-draw.readback", staging); !made)
            {
                return made;
            }
            if (const HRESULT reset = slot.allocator->Reset(); FAILED(reset))
            {
                return failed("readback command allocator Reset", reset);
            }
            if (const HRESULT reset = slot.list->Reset(slot.allocator.Get(), nullptr); FAILED(reset))
            {
                return failed("readback command list Reset", reset);
            }
            D3D12_TEXTURE_BARRIER barrier{};
            barrier.SyncBefore = D3D12_BARRIER_SYNC_RENDER_TARGET;
            barrier.SyncAfter = D3D12_BARRIER_SYNC_COPY;
            barrier.AccessBefore = D3D12_BARRIER_ACCESS_RENDER_TARGET;
            barrier.AccessAfter = D3D12_BARRIER_ACCESS_COPY_SOURCE;
            barrier.LayoutBefore = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
            barrier.LayoutAfter = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
            barrier.pResource = slot.target.Get();
            D3D12_BARRIER_GROUP group{};
            group.Type = D3D12_BARRIER_TYPE_TEXTURE;
            group.NumBarriers = 1;
            group.pTextureBarriers = &barrier;
            slot.list->Barrier(1, &group);

            D3D12_TEXTURE_COPY_LOCATION source{};
            source.pResource = slot.target.Get();
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION destination{};
            destination.pResource = staging.Get();
            destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint = footprint;
            slot.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
            if (const HRESULT closed = slot.list->Close(); FAILED(closed))
            {
                return failed("readback command list Close", closed);
            }
            if (auto copied = submitAndWait(slot.list.Get(), "readback"); !copied)
            {
                return copied;
            }
            bytes.resize(kTargetBytes);
            const D3D12_RANGE read{ 0, static_cast<SIZE_T>(total) };
            void* mapped = nullptr;
            if (const HRESULT result = staging->Map(0, &read, &mapped); FAILED(result))
            {
                return failed("Map of readback buffer", result);
            }
            constexpr size_t kRowBytes = kTargetSize * 4;
            const auto* rows = static_cast<const std::byte*>(mapped) + footprint.Offset;
            for (size_t row = 0; row < kTargetSize; ++row)
            {
                std::memcpy(bytes.data() + row * kRowBytes, rows + row * footprint.Footprint.RowPitch, kRowBytes);
            }
            const D3D12_RANGE noWrite{ 0, 0 };
            staging->Unmap(0, &noWrite);
            return {};
        }

        std::expected<RunOutput, std::string> run(NativeState& state, const RunConfig& config)
        {
            RunOutput output;
            if (const auto opened = state.openDevice(output.gpuName); !opened)
            {
                return std::unexpected(opened.error());
            }
            const D3D12_COMMAND_QUEUE_DESC queueDesc{ D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
            if (const HRESULT created = state.device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&state.queue)); FAILED(created))
            {
                return failed("CreateCommandQueue", created);
            }
            if (const auto named = setName(*state.queue.Get(), L"indexed-draw.graphics"); !named)
            {
                return std::unexpected(named.error());
            }
            if (const HRESULT created = state.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state.fence)); FAILED(created))
            {
                return failed("CreateFence", created);
            }
            if (const auto named = setName(*state.fence.Get(), L"indexed-draw.frame"); !named)
            {
                return std::unexpected(named.error());
            }
            state.event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            if (!state.event)
            {
                return failed("CreateEventW", HRESULT_FROM_WIN32(GetLastError()));
            }
            if (const auto made = createRootSignature(*state.device.Get(), state.root); !made)
            {
                return std::unexpected(made.error());
            }
            if (const auto made = createPipeline(*state.device.Get(), state.root.Get(), state.pipeline); !made)
            {
                return std::unexpected(made.error());
            }
            if (const auto made = state.createHeaps(); !made)
            {
                return std::unexpected(made.error());
            }
            D3D12_CPU_DESCRIPTOR_HANDLE rtv = state.rtvs->GetCPUDescriptorHandleForHeapStart();
            const UINT rtvStep = state.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            for (FrameSlot& slot : state.slots)
            {
                if (const auto made = state.createSlot(slot, rtv, uint64_t{ config.k } * kArenaAlignment); !made)
                {
                    return std::unexpected(made.error());
                }
                rtv.ptr += rtvStep;
            }
            if (const auto uploaded = state.uploadIndices(state.slots[0]); !uploaded)
            {
                return std::unexpected(uploaded.error());
            }
            const D3D12_INDEX_BUFFER_VIEW indexView{ state.indices->GetGPUVirtualAddress(), static_cast<UINT>(sizeof(kIndices)), DXGI_FORMAT_R16_UINT };
            const std::array<ID3D12DescriptorHeap*, 2> heaps{ state.views.Get(), state.samplers.Get() };

            const auto runFrame = [&](uint64_t frameIndex) -> std::expected<double, std::string> {
                FrameSlot& slot = state.slots[frameIndex % kFrameSlots];
                ID3D12GraphicsCommandList9* list = slot.list.Get();
                if (const HRESULT reset = slot.allocator->Reset(); FAILED(reset))
                {
                    return failed(std::format("frame {} command allocator Reset", frameIndex), reset);
                }
                slot.arenaUsed = 0;

                const uint64_t start = hostTicks();
                if (const HRESULT reset = list->Reset(slot.allocator.Get(), nullptr); FAILED(reset))
                {
                    return failed(std::format("frame {} command list Reset", frameIndex), reset);
                }
                list->SetDescriptorHeaps(static_cast<UINT>(heaps.size()), heaps.data());
                list->SetGraphicsRootSignature(state.root.Get());
                list->RSSetViewports(1, &kViewport);
                list->RSSetScissorRects(1, &kScissor);
                list->SetPipelineState(state.pipeline.Get());
                list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                list->IASetIndexBuffer(&indexView);
                list->BeginRenderPass(1, &slot.color, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
                for (uint32_t repetition = 0; repetition < config.k; ++repetition)
                {
                    const DrawRoot root = drawRoot(repetition);
                    list->SetGraphicsRootShaderResourceView(0, slot.push(std::as_bytes(std::span(&root, 1))));
                    list->DrawIndexedInstanced(3, 1, 0, 0, 0);
                }
                list->EndRenderPass();
                if (const HRESULT closed = list->Close(); FAILED(closed))
                {
                    return failed(std::format("frame {} command list Close", frameIndex), closed);
                }
                const uint64_t end = hostTicks();

                if (const auto submitted = state.submitAndWait(list, std::format("frame {}", frameIndex)); !submitted)
                {
                    return std::unexpected(submitted.error());
                }
#if defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
                if (const auto checked = state.debugMessages.check(); !checked)
                {
                    return std::unexpected(checked.error());
                }
#endif
                return ticksToNanoseconds(end - start);
            };

            if (config.check)
            {
                if (const auto frame = runFrame(0); !frame)
                {
                    return std::unexpected(frame.error());
                }
                if (const auto read = state.readTarget(state.slots[0], output.targetBytes); !read)
                {
                    return std::unexpected(read.error());
                }
                return output;
            }
            for (uint32_t frame = 0; frame < config.warmup; ++frame)
            {
                if (const auto elapsed = runFrame(frame); !elapsed)
                {
                    return std::unexpected(elapsed.error());
                }
            }
            output.cpuNs.reserve(config.frames);
            for (uint32_t frame = 0; frame < config.frames; ++frame)
            {
                const auto elapsed = runFrame(uint64_t{ config.warmup } + frame);
                if (!elapsed)
                {
                    return std::unexpected(elapsed.error());
                }
                output.cpuNs.push_back(*elapsed);
            }
            return output;
        }
    } // namespace

    std::expected<RunOutput, std::string> runNativeD3D12(const RunConfig& config)
    {
        auto state = std::make_unique<NativeState>();
        auto result = run(*state, config);
#if defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
        const HRESULT unregistered = state->debugMessages.detach();
        if (const auto checked = state->debugMessages.check(); !checked)
        {
            if (result)
            {
                result = std::unexpected(checked.error());
            }
            else if (result.error() != checked.error())
            {
                result.error().append("\n").append(checked.error());
            }
        }
        if (FAILED(unregistered))
        {
            // The runtime may still call back into this state.
            (void)state.release();
            if (result)
            {
                return failed("ID3D12InfoQueue1::UnregisterMessageCallback", unregistered);
            }
            return result;
        }
#endif
        if (state->inFlight)
        {
            // A failed fence wait may leave the GPU using these objects until the process exits.
            (void)state.release();
        }
        return result;
    }
} // namespace rojoRHI::measure
#endif
