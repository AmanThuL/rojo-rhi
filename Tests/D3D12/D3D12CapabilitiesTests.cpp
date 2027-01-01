//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12CapabilitiesTests.cpp
/// @brief Tests what a D3D12 device reports: its floor name, adapter, limits, format table, and the format and heap mappings.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Formats.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"
#include "Support/Backend.h"

#include <catch2/catch_test_macros.hpp>

#include <dxcore_interface.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

using namespace rojoRHI;

namespace {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT supportOf(ID3D12Device12* device, DXGI_FORMAT format)
    {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
        support.Format = format;
        REQUIRE(SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, static_cast<UINT>(sizeof(support)))));
        return support;
    }

    // The adapter's kind as DXCore states it: software, integrated or discrete, or unknown where DXCore can't say. DXCore
    // is loaded at run time, so the test executable links nothing more.
    const char* adapterKind(const LUID& luid)
    {
        HMODULE dxcore = LoadLibraryExW(L"dxcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dxcore == nullptr)
        {
            return "unknown";
        }
        using Create = HRESULT(WINAPI*)(REFIID, void**);
        const auto create = reinterpret_cast<Create>(GetProcAddress(dxcore, "DXCoreCreateAdapterFactory"));
        const char* kind = "unknown";
        {
            d3d12::Com<IDXCoreAdapterFactory> factory;
            d3d12::Com<IDXCoreAdapter> adapter;
            if (create != nullptr && SUCCEEDED(create(IID_PPV_ARGS(factory.put()))) && SUCCEEDED(factory->GetAdapterByLuid(luid, IID_PPV_ARGS(adapter.put()))))
            {
                bool hardware = true;
                bool integrated = false;
                if (adapter->IsPropertySupported(DXCoreAdapterProperty::IsHardware) &&
                    SUCCEEDED(adapter->GetProperty(DXCoreAdapterProperty::IsHardware, &hardware)) && !hardware)
                {
                    kind = "software";
                }
                else if (
                    adapter->IsPropertySupported(DXCoreAdapterProperty::IsIntegrated) &&
                    SUCCEEDED(adapter->GetProperty(DXCoreAdapterProperty::IsIntegrated, &integrated))
                )
                {
                    kind = integrated ? "integrated" : "discrete";
                }
            }
        }
        FreeLibrary(dxcore);
        return kind;
    }
} // namespace

TEST_CASE("the floor name gives feature level 12_2 and the highest shader model", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    const std::string_view floor = created->capabilities().floorName;
    INFO("floor " << std::string(floor));
    REQUIRE(floor.starts_with("FL 12_2, SM 6."));
    CHECK((impl.features.shaderModel >> 4) == 6u);
    const std::string_view minor = floor.substr(std::string_view("FL 12_2, SM 6.").size());
    uint32_t parsed = UINT32_MAX;
    const std::from_chars_result parse = std::from_chars(minor.data(), minor.data() + minor.size(), parsed);
    REQUIRE(parse.ec == std::errc());
    CHECK(parse.ptr == minor.data() + minor.size());
    CHECK(parsed == (impl.features.shaderModel & 0xFu));
    destroyDevice(*created);
}

TEST_CASE("the adapter name is the adapter's description", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    DXGI_ADAPTER_DESC1 adapter = {};
    REQUIRE(SUCCEEDED(impl.loaded.adapter->GetDesc1(&adapter)));
    const std::string name(created->capabilities().adapterName);
    CHECK(name == d3d12::utf8(adapter.Description));
#if defined(ROJORHI_D3D12_ADAPTER_WARP)
    CHECK(name.find("Microsoft Basic Render Driver") != std::string::npos);
#endif
    destroyDevice(*created);
}

TEST_CASE("the device names the adapter it was created on", "[d3d12]")
{
    // Tools/d3d12_report.py reads this line to show which GPU the contract cases ran on, on a machine with more than one.
    // The kind tells two GPUs of one vendor apart, which the family the report shows cannot. The device is destroyed
    // before any assertion, so a failed one leaves no device behind for the cases after it.
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const std::string name(created->capabilities().adapterName);
    DXGI_ADAPTER_DESC1 adapter = {};
    const HRESULT described = DeviceImpl::of(*created).loaded.adapter->GetDesc1(&adapter);
    destroyDevice(*created);
    REQUIRE(SUCCEEDED(described));
    REQUIRE_FALSE(name.empty());
    std::printf("rojorhi.adapter: %s; %s\n", name.c_str(), adapterKind(adapter.AdapterLuid));
    std::fflush(stdout);
}

TEST_CASE("the limits are the D3D12 column of the reference", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const Capabilities& capabilities = created->capabilities();
    const Limits& limits = capabilities.limits;
    CHECK(limits.maxViews >= 996'926u);
    CHECK(limits.maxViews == capabilities.maxViews);
    CHECK(limits.maxSamplers == 2'048u);
    CHECK(limits.maxSamplers == capabilities.maxSamplers);
    CHECK(limits.maxRootBlockSize == 65'536u);
    CHECK(limits.rootAlignment == 256u);
    CHECK(limits.frameDataAlignment == 256u);
    CHECK(limits.maxBufferSize > 0u);
    CHECK(limits.maxTextureDimension1D == 16'384u);
    CHECK(limits.maxTextureDimension2D == 16'384u);
    CHECK(limits.maxTextureDimension3D == 2'048u);
    CHECK(limits.maxTextureDimensionCube == 16'384u);
    CHECK(limits.maxTextureLayers == 2'048u);
    CHECK(limits.maxColorAttachments == 8u);
    CHECK(limits.maxColorBytesPerSample == 64u);
    CHECK(limits.maxSamplerAnisotropy == 16u);
    CHECK(limits.maxStorageClearsPerFrame == 1'024u);
    CHECK(limits.maxDrawIndirectCount == 16'777'216u);
    CHECK(limits.maxDispatchGroups == 65'535u);
    CHECK(limits.maxThreadsPerGroup == 1'024u);
    CHECK(limits.maxGroupSize[0] == 1'024u);
    CHECK(limits.maxGroupSize[1] == 1'024u);
    CHECK(limits.maxGroupSize[2] == 64u);
    CHECK(limits.maxGroupSharedMemory == 32'768u);
    CHECK(limits.maxMeshTaskGroups == 65'535u);
    CHECK(limits.maxMeshTaskGroupsTotal == 4'194'304u);
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
    REQUIRE(SUCCEEDED(DeviceImpl::of(*created).device()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, static_cast<UINT>(sizeof(options1)))));
    CHECK(limits.minWaveSize == options1.WaveLaneCountMin);
    CHECK(limits.maxWaveSize == options1.WaveLaneCountMax);
    destroyDevice(*created);
}

TEST_CASE("maxAddrOffset is the raw-view reach", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    CHECK(created->capabilities().limits.maxAddrOffset == (1ull << 29) - 1);
    destroyDevice(*created);
}

TEST_CASE("capabilities report the features the device has", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const Capabilities& capabilities = created->capabilities();
    const uint32_t tier = DeviceImpl::of(*created).features.conservativeRasterTier;
    WARN("ConservativeRasterizationTier " << tier);
    CHECK(capabilities.conservativeRaster == (tier >= 1));
    CHECK(capabilities.meshTasks);
    CHECK(capabilities.meshTasksIndirect);
    CHECK(capabilities.wireframe);
    CHECK(capabilities.vertexStageWrites);
    CHECK(capabilities.indirectDrawCount);
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4 = {};
    REQUIRE(SUCCEEDED(DeviceImpl::of(*created).device()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &options4, static_cast<UINT>(sizeof(options4)))));
    CHECK(capabilities.float16 == (options4.Native16BitShaderOpsSupported != FALSE));
    CHECK(capabilities.waveOps);
    CHECK_FALSE(capabilities.colorAttachmentRead);
    CHECK_FALSE(capabilities.memorylessAttachments);
    CHECK(capabilities.linearSrgbResolve);
    CHECK(capabilities.scopeTimings);
    CHECK(capabilities.sdrSwapchainFormat == Format::BGRA8Unorm);
    destroyDevice(*created);
}

TEST_CASE("uploadInDeviceMemory follows GPUUploadHeapSupported", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    D3D12_FEATURE_DATA_D3D12_OPTIONS16 options = {};
    REQUIRE(SUCCEEDED(DeviceImpl::of(*created).device()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &options, static_cast<UINT>(sizeof(options)))));
    CHECK(created->capabilities().uploadInDeviceMemory == (options.GPUUploadHeapSupported != FALSE));
    destroyDevice(*created);
}

TEST_CASE("every format the table reports as sampled is sampleable by D3D12", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    ID3D12Device12* native = DeviceImpl::of(*created).device();
    for (uint32_t value = 1; value < core::kFormatCount; ++value)
    {
        const Format format = static_cast<Format>(value);
        CAPTURE(value);
        const FormatCapabilities caps = created->formatCapabilities(format);
        if (caps.sampled)
        {
            // A depth format is sampled through its float view.
            const DXGI_FORMAT shader = core::isDepthFormat(format) ? d3d12::viewFormat(format, Format::Undefined, TextureAspect::Depth, TextureUsage::Sampled)
                                                                   : d3d12::dxgiFormat(format);
            const UINT support = static_cast<UINT>(supportOf(native, shader).Support1);
            CHECK((support & (D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE | D3D12_FORMAT_SUPPORT1_SHADER_LOAD)) != 0);
        }
    }
    destroyDevice(*created);
}

TEST_CASE("the format table never exceeds the core's ceilings", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    for (uint32_t value = 1; value < core::kFormatCount; ++value)
    {
        const Format format = static_cast<Format>(value);
        CAPTURE(value);
        const FormatCapabilities caps = created->formatCapabilities(format);
        const FormatCapabilities ceiling = core::formatCeiling(format);
        CHECK((!caps.sampled || ceiling.sampled));
        CHECK((!caps.filterLinear || ceiling.filterLinear));
        CHECK((!caps.storageRead || ceiling.storageRead));
        CHECK((!caps.storageWrite || ceiling.storageWrite));
        CHECK((!caps.colorAttachment || ceiling.colorAttachment));
        CHECK((!caps.blend || ceiling.blend));
        CHECK((!caps.depthAttachment || ceiling.depthAttachment));
        CHECK((!caps.resolve || ceiling.resolve));
        CHECK((!caps.sparse || ceiling.sparse));
        CHECK((caps.sampleCounts & ~ceiling.sampleCounts) == 0u);
    }
    destroyDevice(*created);
}

TEST_CASE("an sRGB format is created castable or typeless", "[d3d12]")
{
    CHECK(d3d12::resourceFormat(Format::RGBA8Unorm_sRGB, TextureUsage::Sampled, false) == DXGI_FORMAT_R8G8B8A8_TYPELESS);
    CHECK(d3d12::resourceFormat(Format::BC1Unorm_sRGB, TextureUsage::Sampled, false) == DXGI_FORMAT_BC1_TYPELESS);
    CHECK(d3d12::resourceFormat(Format::RGBA8Unorm_sRGB, TextureUsage::Sampled, true) == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    const std::span<const DXGI_FORMAT> castable = d3d12::castableFormats(Format::RGBA8Unorm_sRGB);
    REQUIRE(castable.size() == 2);
    CHECK(castable[0] == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    CHECK(castable[1] == DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(d3d12::castableFormats(Format::RGBA16Float).empty());
}

TEST_CASE("the BC3 through BC7 textures use their DXGI formats and sRGB families", "[d3d12]")
{
    struct Row
    {
        Format format;
        DXGI_FORMAT typed;
        DXGI_FORMAT withoutRelaxedCasting;
        std::span<const DXGI_FORMAT> castable;
    };
    static constexpr DXGI_FORMAT kBc3[] = { DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC3_UNORM };
    static constexpr DXGI_FORMAT kBc7[] = { DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC7_UNORM };
    constexpr Row kRows[] = {
        { Format::BC3Unorm, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_TYPELESS, kBc3 },
        { Format::BC3Unorm_sRGB, DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC3_TYPELESS, kBc3 },
        { Format::BC4Unorm, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_UNORM, {} },
        { Format::BC5Unorm, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM, {} },
        { Format::BC6HUfloat, DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC6H_UF16, {} },
        { Format::BC6HFloat, DXGI_FORMAT_BC6H_SF16, DXGI_FORMAT_BC6H_SF16, {} },
        { Format::BC7Unorm, DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_TYPELESS, kBc7 },
        { Format::BC7Unorm_sRGB, DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC7_TYPELESS, kBc7 },
    };
    for (const Row& row : kRows)
    {
        CAPTURE(static_cast<uint32_t>(row.format));
        CHECK(d3d12::dxgiFormat(row.format) == row.typed);
        CHECK(d3d12::resourceFormat(row.format, TextureUsage::Sampled, true) == row.typed);
        CHECK(d3d12::resourceFormat(row.format, TextureUsage::Sampled, false) == row.withoutRelaxedCasting);
        CHECK(std::ranges::is_permutation(d3d12::castableFormats(row.format), row.castable));
    }
    CHECK(d3d12::viewFormat(Format::BC3Unorm, Format::BC3Unorm_sRGB, TextureAspect::Color, TextureUsage::Sampled) == DXGI_FORMAT_BC3_UNORM_SRGB);
    CHECK(d3d12::viewFormat(Format::BC3Unorm_sRGB, Format::BC3Unorm, TextureAspect::Color, TextureUsage::Sampled) == DXGI_FORMAT_BC3_UNORM);
    CHECK(d3d12::viewFormat(Format::BC7Unorm, Format::BC7Unorm_sRGB, TextureAspect::Color, TextureUsage::Sampled) == DXGI_FORMAT_BC7_UNORM_SRGB);
    CHECK(d3d12::viewFormat(Format::BC7Unorm_sRGB, Format::BC7Unorm, TextureAspect::Color, TextureUsage::Sampled) == DXGI_FORMAT_BC7_UNORM);
}

TEST_CASE("the ASTC, ETC2 and EAC formats have no DXGI format and report every capability false", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    for (const Format format : { Format::ASTC4x4Unorm,
                                 Format::ASTC4x4Unorm_sRGB,
                                 Format::ASTC5x5Unorm,
                                 Format::ASTC5x5Unorm_sRGB,
                                 Format::ASTC6x6Unorm,
                                 Format::ASTC6x6Unorm_sRGB,
                                 Format::ASTC8x8Unorm,
                                 Format::ASTC8x8Unorm_sRGB,
                                 Format::ETC2RGB8Unorm,
                                 Format::ETC2RGB8Unorm_sRGB,
                                 Format::ETC2RGBA8Unorm,
                                 Format::ETC2RGBA8Unorm_sRGB,
                                 Format::EACR11Unorm,
                                 Format::EACRG11Unorm })
    {
        CAPTURE(static_cast<uint32_t>(format));
        CHECK(d3d12::dxgiFormat(format) == DXGI_FORMAT_UNKNOWN);
        CHECK(d3d12::resourceFormat(format, TextureUsage::Sampled, false) == DXGI_FORMAT_UNKNOWN);
        CHECK(d3d12::resourceFormat(format, TextureUsage::Sampled, true) == DXGI_FORMAT_UNKNOWN);
        CHECK(d3d12::castableFormats(format).empty());
        const FormatCapabilities caps = created->formatCapabilities(format);
        CHECK_FALSE(caps.sampled);
        CHECK_FALSE(caps.filterLinear);
        CHECK_FALSE(caps.storageRead);
        CHECK_FALSE(caps.storageWrite);
        CHECK_FALSE(caps.colorAttachment);
        CHECK_FALSE(caps.blend);
        CHECK_FALSE(caps.depthAttachment);
        CHECK_FALSE(caps.resolve);
        CHECK_FALSE(caps.sparse);
        CHECK(caps.sampleCounts == 1u);
    }
    destroyDevice(*created);
}

TEST_CASE("a sampled depth texture is created typeless and viewed per aspect", "[d3d12]")
{
    CHECK(d3d12::resourceFormat(Format::D32Float, TextureUsage::Sampled | TextureUsage::DepthStencil, false) == DXGI_FORMAT_R32_TYPELESS);
    CHECK(d3d12::resourceFormat(Format::D32FloatS8, TextureUsage::Sampled | TextureUsage::DepthStencil, true) == DXGI_FORMAT_R32G8X24_TYPELESS);
    CHECK(d3d12::resourceFormat(Format::D32Float, TextureUsage::DepthStencil, false) == DXGI_FORMAT_D32_FLOAT);
    CHECK(d3d12::viewFormat(Format::D32Float, Format::Undefined, TextureAspect::Depth, TextureUsage::Sampled) == DXGI_FORMAT_R32_FLOAT);
    CHECK(d3d12::viewFormat(Format::D32FloatS8, Format::Undefined, TextureAspect::Depth, TextureUsage::Sampled) == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
    CHECK(d3d12::viewFormat(Format::D32FloatS8, Format::Undefined, TextureAspect::Stencil, TextureUsage::Sampled) == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT);
    CHECK(d3d12::dsvFormat(Format::D32Float) == DXGI_FORMAT_D32_FLOAT);
    CHECK(d3d12::dsvFormat(Format::D32FloatS8) == DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
    CHECK(d3d12::viewFormat(Format::RGBA8Unorm, Format::RGBA8Unorm_sRGB, TextureAspect::Color, TextureUsage::Sampled) == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    CHECK(d3d12::viewFormat(Format::RGBA8Unorm_sRGB, Format::Undefined, TextureAspect::Color, TextureUsage::Storage) == DXGI_FORMAT_R8G8B8A8_UNORM);
}

TEST_CASE("Upload memory maps to the GPU upload heap only when reported", "[d3d12]")
{
    CHECK(d3d12::heapType(Memory::Upload, true) == D3D12_HEAP_TYPE_GPU_UPLOAD);
    CHECK(d3d12::heapType(Memory::Upload, false) == D3D12_HEAP_TYPE_UPLOAD);
    CHECK(d3d12::heapType(Memory::Gpu, true) == D3D12_HEAP_TYPE_DEFAULT);
    CHECK(d3d12::heapType(Memory::Readback, false) == D3D12_HEAP_TYPE_READBACK);
}
