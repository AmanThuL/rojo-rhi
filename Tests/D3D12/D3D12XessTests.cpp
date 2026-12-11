//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12XessTests.cpp
/// @brief Tests the D3D12 XeSS upscaler: the runtime's loading, the listed scale range, creation, refusals and retirement.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "D3D12Device.h"
#include "D3D12Presentation.h"
#include "D3D12Xess.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <vector>

using namespace rojoRHI;

namespace {
    // Returns the references `device` holds, read with an `AddRef` and `Release` pair.
    ULONG references(ID3D12Device12* device)
    {
        device->AddRef();
        return device->Release();
    }

    // Skips the running case, with the reason, unless XeSS is compiled in and its runtime takes the device. It reads that
    // from a device of its own, destroyed before a skip, so a skip leaks no device.
    void requireXess()
    {
        if (!d3d12::kXessCompiledIn)
        {
            SKIP("XeSS is not compiled into this build");
        }
        REQUIRE(std::filesystem::exists(std::filesystem::path(d3d12::executableDirectory()) / d3d12::kXessRuntimeName));
        Result<Device> created = createDevice();
        REQUIRE(created.has_value());
        const bool available = DeviceImpl::of(*created).xess.available;
        destroyDevice(*created);
        if (!available)
        {
            SKIP("the XeSS runtime does not take this adapter");
        }
    }

    // Returns the entry of XeSS in `listed`, or null when the device does not list it.
    const UpscalerSupport* findXess(std::span<const UpscalerSupport> listed)
    {
        const auto found = std::ranges::find(listed, UpscalerKind::XeSS, &UpscalerSupport::kind);
        return found == listed.end() ? nullptr : &*found;
    }

    // Returns the backend payload of `upscaler` on `impl`, which must be live.
    const d3d12::UpscalerPayload& payloadOf(DeviceImpl& impl, Upscaler upscaler)
    {
        const core::LookupResult<core::UpscalerRecord> found = impl.core.pool<Upscaler>().lookup(upscaler);
        REQUIRE(found.record != nullptr);
        REQUIRE(found.record->native != nullptr);
        return *static_cast<const d3d12::UpscalerPayload*>(found.record->native);
    }
} // namespace

TEST_CASE("loadXess finds nothing in an empty directory", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    const std::filesystem::path empty = std::filesystem::temp_directory_path() / std::format("rojorhi-xess-empty-{}", GetCurrentProcessId());
    std::filesystem::remove_all(empty);
    std::filesystem::create_directories(empty);
    for (const std::wstring& directory : { empty.wstring(), std::wstring() })
    {
        d3d12::XessRuntime runtime = d3d12::loadXess(*impl.device(), directory);
        CHECK_FALSE(runtime.entries.has_value());
        CHECK_FALSE(runtime.available);
        d3d12::unloadXess(runtime);
    }
    std::filesystem::remove_all(empty);
    destroyDevice(*created);
}

TEST_CASE("XeSS is listed when its runtime sits beside the executable and takes the adapter", "[d3d12]")
{
    requireXess();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const UpscalerSupport* xess = findXess(created->capabilities().upscalers);
    REQUIRE(xess != nullptr);
    std::printf("XeSS listed with input scale %.6f to %.6f\n", static_cast<double>(xess->minInputScale), static_cast<double>(xess->maxInputScale));
    CHECK(xess->minInputScale > 0.0f);
    CHECK(xess->minInputScale <= xess->maxInputScale);
    CHECK(xess->maxInputScale <= 1.0f);
    destroyDevice(*created);
}

#if defined(ROJORHI_D3D12_XESS)
TEST_CASE("the XeSS input scale range the device lists is the one an XeSS context reports for its quality settings", "[d3d12]")
{
    requireXess();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    const UpscalerSupport* listed = findXess(created->capabilities().upscalers);
    REQUIRE(listed != nullptr);
    const d3d12::XessEntries& entries = *impl.xess.entries;
    xess_version_t version = {};
    REQUIRE(entries.getVersion(&version) == XESS_RESULT_SUCCESS);
    std::printf("XeSS runtime version %u.%u.%u\n", version.major, version.minor, version.patch);
    xess_context_handle_t context = nullptr;
    REQUIRE(entries.createContext(impl.device(), &context) == XESS_RESULT_SUCCESS);
    constexpr std::array settings{ std::pair{ XESS_QUALITY_SETTING_AA, "AA" },
                                   std::pair{ XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS, "UltraQualityPlus" },
                                   std::pair{ XESS_QUALITY_SETTING_ULTRA_QUALITY, "UltraQuality" },
                                   std::pair{ XESS_QUALITY_SETTING_QUALITY, "Quality" },
                                   std::pair{ XESS_QUALITY_SETTING_BALANCED, "Balanced" },
                                   std::pair{ XESS_QUALITY_SETTING_PERFORMANCE, "Performance" },
                                   std::pair{ XESS_QUALITY_SETTING_ULTRA_PERFORMANCE, "UltraPerformance" } };
    // Each setting's input extents for the reference output the backend reads the range at, and for the 128x128 output the
    // conformance cases upscale to.
    std::vector<d3d12::ScaleRange> scales;
    for (const auto& [width, height] : { std::pair{ 3840u, 2160u }, std::pair{ 128u, 128u } })
    {
        for (const auto& [setting, name] : settings)
        {
            const xess_2d_t output{ width, height };
            xess_2d_t optimal = {};
            xess_2d_t min = {};
            xess_2d_t max = {};
            const xess_result_t result = entries.optimalInput(context, &output, setting, &optimal, &min, &max);
            std::printf(
                "XeSS %s for %ux%u: result %d, optimal %ux%u, min %ux%u, max %ux%u\n",
                name,
                width,
                height,
                static_cast<int>(result),
                optimal.x,
                optimal.y,
                min.x,
                min.y,
                max.x,
                max.y
            );
            if (width == 3840u && result >= XESS_RESULT_SUCCESS && optimal.x != 0 && optimal.y != 0)
            {
                scales.push_back(
                    d3d12::ScaleRange{ std::max(static_cast<float>(min.x) / 3840.0f, static_cast<float>(min.y) / 2160.0f),
                                       std::min(static_cast<float>(max.x) / 3840.0f, static_cast<float>(max.y) / 2160.0f) }
                );
            }
        }
    }
    REQUIRE(entries.destroyContext(context) == XESS_RESULT_SUCCESS);
    // The listed range is the part the settings cover without a gap.
    const d3d12::ScaleRange covered = d3d12::contiguousScales(scales);
    CHECK(listed->minInputScale == covered.min);
    CHECK(listed->maxInputScale == std::min(covered.max, 1.0f));
    destroyDevice(*created);
}
#endif

TEST_CASE("createUpscaler with XeSS creates an XeSS context and destroy retires it", "[d3d12]")
{
    requireXess();
    Result<Device> created = createDevice(DeviceDesc{ .framesInFlight = 2 });
    REQUIRE(created.has_value());
    Device device = *created;
    DeviceImpl& impl = DeviceImpl::of(device);
    REQUIRE(findXess(device.capabilities().upscalers) != nullptr);
    ID3D12Device12* native = impl.device();
    const ULONG baseline = references(native);
    device.beginFrame();
    const Counters before = device.counters();
    const Result<Upscaler> upscaler =
        device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::XeSS, .input = { 64, 64 }, .output = { 128, 128 }, .label = "test.xess" });
    INFO((upscaler ? std::string() : upscaler.error().message));
    REQUIRE(upscaler.has_value());
    // The exposure and mask stand-ins with a staging buffer each, and the pool's record, which stands for the context; the
    // payload is one allocation.
    CHECK(device.counters().nativeCreateCalls == before.nativeCreateCalls + 5);
    CHECK(device.counters().cpuAllocations == before.cpuAllocations + 1);
    const d3d12::UpscalerPayload& payload = payloadOf(impl, *upscaler);
    CHECK(payload.kind == UpscalerKind::XeSS);
    CHECK(payload.xess != nullptr);
    CHECK(payload.exposure);
    CHECK(payload.mask);
    device.destroy(*upscaler);
    for (uint32_t frame = 1; frame < impl.core.framesInFlight(); ++frame)
    {
        device.endFrame();
        device.beginFrame();
    }
    device.endFrame();
    const Counters held = device.counters();
    // This frame reuses the slot of the frame the upscaler was destroyed in, so its context is destroyed.
    device.beginFrame();
    const Counters after = device.counters();
    CHECK(after.deferredDestructionsRetired == held.deferredDestructionsRetired + 1);
    // The pool's record and the two stand-ins.
    CHECK(after.nativeCreateCalls == held.nativeCreateCalls + 3);
    CHECK(impl.core.pool<Upscaler>().liveCount() == 0u);
    CHECK(references(native) == baseline);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("createUpscaler with AutoExposure makes no XeSS exposure stand-in", "[d3d12]")
{
    requireXess();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    const Result<Upscaler> upscaler = created->createUpscaler(
        UpscalerDesc{ .kind = UpscalerKind::XeSS, .input = { 64, 64 }, .output = { 128, 128 }, .flags = UpscalerFlags::AutoExposure, .label = "test.xess" }
    );
    INFO((upscaler ? std::string() : upscaler.error().message));
    REQUIRE(upscaler.has_value());
    CHECK_FALSE(payloadOf(impl, *upscaler).exposure);
    CHECK(payloadOf(impl, *upscaler).mask);
    created->destroy(*upscaler);
    destroyDevice(*created);
}

TEST_CASE("createUpscaler refuses an XeSS output format XeSS cannot write and an input no setting takes with Unsupported", "[d3d12]")
{
    requireXess();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    const UpscalerDesc srgb{
        .kind = UpscalerKind::XeSS, .input = { 64, 64 }, .output = { 128, 128 }, .outputFormat = Format::RGBA8Unorm_sRGB, .label = "test.srgb"
    };
    const UpscalerDesc other{
        .kind = UpscalerKind::XeSS, .input = { 64, 64 }, .output = { 128, 128 }, .outputFormat = Format::RGBA8Unorm, .label = "test.other"
    };
    const UpscalerDesc tiny{ .kind = UpscalerKind::XeSS, .input = { 8, 8 }, .output = { 128, 128 }, .label = "test.tiny" };
    for (const UpscalerDesc& desc : { srgb, other, tiny })
    {
        CAPTURE(desc.label);
        const Result<Upscaler> upscaler = created->createUpscaler(desc);
        REQUIRE_FALSE(upscaler.has_value());
        INFO(upscaler.error().message);
        CHECK(upscaler.error().category == ErrorCategory::Unsupported);
        CHECK(upscaler.error().message.find(desc.label) != std::string::npos);
    }
    CHECK(impl.core.pool<Upscaler>().liveCount() == 0u);
    destroyDevice(*created);
}
