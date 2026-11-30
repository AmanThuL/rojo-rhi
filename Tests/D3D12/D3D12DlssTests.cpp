//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12DlssTests.cpp
/// @brief Tests the D3D12 DLSS upscaler: NGX's initialization, the listed scale range, creation, refusals and retirement.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "D3D12Device.h"
#include "D3D12Dlss.h"
#include "D3D12Upscaler.h"
#include "Support/UpscaleKit.h"

#include <catch2/catch_test_macros.hpp>

#if defined(ROJORHI_D3D12_DLSS)
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace rojoRHI;

namespace {
    // Returns the references `device` holds, read with an `AddRef` and `Release` pair.
    ULONG references(ID3D12Device12* device)
    {
        device->AddRef();
        return device->Release();
    }

    // Returns true when `impl`'s adapter is an NVIDIA one.
    bool onNvidia(DeviceImpl& impl)
    {
        DXGI_ADAPTER_DESC1 adapter = {};
        return SUCCEEDED(impl.loaded.adapter->GetDesc1(&adapter)) && adapter.VendorId == 0x10DE;
    }

    // Skips the running case, with the reason, unless DLSS is compiled in and the adapter is an NVIDIA one. It reads the
    // adapter from a device of its own, destroyed before a skip, so a skip leaks no device.
    void requireDlss()
    {
        if (!d3d12::kDlssCompiledIn)
        {
            SKIP("DLSS is not compiled into this build");
        }
        Result<Device> created = createDevice();
        REQUIRE(created.has_value());
        const bool nvidia = onNvidia(DeviceImpl::of(*created));
        const bool available = DeviceImpl::of(*created).dlss.available;
        destroyDevice(*created);
        if (!nvidia)
        {
            SKIP("the adapter is not an NVIDIA one, and NGX runs on NVIDIA adapters alone");
        }
        // NGX may refuse a supported adapter, for a driver that needs updating, and the backend then omits DLSS as the
        // reference lets it; the skip names it, so a run that lost DLSS shows it.
        if (!available)
        {
            SKIP("NGX reports DLSS unavailable on this NVIDIA adapter (the device's warning gives NGX's reason)");
        }
    }

    // Returns the entry of DLSS in `listed`, or null when the device does not list it.
    const UpscalerSupport* findDlss(std::span<const UpscalerSupport> listed)
    {
        const auto found = std::ranges::find(listed, UpscalerKind::DLSS, &UpscalerSupport::kind);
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

TEST_CASE("loadDlss initializes nothing for an empty directory", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    const std::filesystem::path empty = std::filesystem::temp_directory_path() / std::format("rojorhi-dlss-empty-{}", GetCurrentProcessId());
    std::filesystem::remove_all(empty);
    std::filesystem::create_directories(empty);
    for (const std::wstring& directory : { empty.wstring(), std::wstring() })
    {
        const d3d12::DlssRuntime runtime = d3d12::loadDlss(impl, directory, {});
        CHECK_FALSE(runtime.initialized);
        CHECK_FALSE(runtime.available);
    }
    std::filesystem::remove_all(empty);
    destroyDevice(*created);
}

TEST_CASE("DLSS is listed on an NVIDIA adapter when its runtime sits beside the executable", "[d3d12]")
{
    requireDlss();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    REQUIRE(std::filesystem::exists(std::filesystem::path(d3d12::executableDirectory()) / d3d12::kDlssRuntimeName));
    REQUIRE(impl.dlss.available);
    const UpscalerSupport* dlss = findDlss(created->capabilities().upscalers);
    REQUIRE(dlss != nullptr);
    std::printf("DLSS listed with input scale %.6f to %.6f\n", static_cast<double>(dlss->minInputScale), static_cast<double>(dlss->maxInputScale));
    CHECK(dlss->minInputScale > 0.0f);
    CHECK(dlss->minInputScale <= dlss->maxInputScale);
    CHECK(dlss->maxInputScale <= 1.0f);
    // On an NVIDIA adapter DLSS is the vendor's own kind, which Auto creates.
    CHECK(created->capabilities().upscalers.front().kind == UpscalerKind::DLSS);
    destroyDevice(*created);
    // The process probed the adapter at its first device; a later device on it, created once no other holds NGX, takes the
    // answer and leaves NGX to its first DLSS upscaler.
    Result<Device> later = createDevice();
    REQUIRE(later.has_value());
    CHECK(DeviceImpl::of(*later).dlss.available);
    CHECK_FALSE(DeviceImpl::of(*later).dlss.initialized);
    destroyDevice(*later);
}

#if defined(ROJORHI_D3D12_DLSS)
TEST_CASE("the DLSS input scale range the device lists is the one NGX reports for its quality modes", "[d3d12]")
{
    requireDlss();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const UpscalerSupport* dlss = findDlss(created->capabilities().upscalers);
    REQUIRE(dlss != nullptr);
    // The first DLSS upscaler initializes NGX for the device, which the capability parameters need.
    const Result<Upscaler> upscaler = created->createUpscaler(UpscalerDesc{ .kind = UpscalerKind::DLSS, .input = { 64, 64 }, .output = { 128, 128 } });
    INFO((upscaler ? std::string() : upscaler.error().message));
    REQUIRE(upscaler.has_value());
    NVSDK_NGX_Parameter* parameters = nullptr;
    REQUIRE(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_GetCapabilityParameters(&parameters)));
    constexpr std::array modes{ std::pair{ NVSDK_NGX_PerfQuality_Value_DLAA, "DLAA" },
                                std::pair{ NVSDK_NGX_PerfQuality_Value_UltraQuality, "UltraQuality" },
                                std::pair{ NVSDK_NGX_PerfQuality_Value_MaxQuality, "MaxQuality" },
                                std::pair{ NVSDK_NGX_PerfQuality_Value_Balanced, "Balanced" },
                                std::pair{ NVSDK_NGX_PerfQuality_Value_MaxPerf, "MaxPerf" },
                                std::pair{ NVSDK_NGX_PerfQuality_Value_UltraPerformance, "UltraPerformance" } };
    // Each mode's render extents for a 3840x2160 output, which the listed range was read at, and for the 128x128 output the
    // conformance cases upscale to.
    std::vector<d3d12::ScaleRange> scales;
    for (const auto& [width, height] : { std::pair{ 3840u, 2160u }, std::pair{ 128u, 128u } })
    {
        for (const auto& [mode, name] : modes)
        {
            unsigned int optimalWidth = 0;
            unsigned int optimalHeight = 0;
            unsigned int maxWidth = 0;
            unsigned int maxHeight = 0;
            unsigned int minWidth = 0;
            unsigned int minHeight = 0;
            float sharpness = 0.0f;
            const NVSDK_NGX_Result result = NGX_DLSS_GET_OPTIMAL_SETTINGS(
                parameters, width, height, mode, &optimalWidth, &optimalHeight, &maxWidth, &maxHeight, &minWidth, &minHeight, &sharpness
            );
            std::printf(
                "DLSS %s for %ux%u: result 0x%08X, optimal %ux%u, min %ux%u, max %ux%u\n",
                name,
                width,
                height,
                static_cast<unsigned>(result),
                optimalWidth,
                optimalHeight,
                minWidth,
                minHeight,
                maxWidth,
                maxHeight
            );
            if (width == 3840u && NVSDK_NGX_SUCCEED(result) && optimalWidth != 0 && optimalHeight != 0)
            {
                scales.push_back(
                    d3d12::ScaleRange{ std::max(static_cast<float>(minWidth) / 3840.0f, static_cast<float>(minHeight) / 2160.0f),
                                       std::min(static_cast<float>(maxWidth) / 3840.0f, static_cast<float>(maxHeight) / 2160.0f) }
                );
            }
        }
    }
    REQUIRE(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_DestroyParameters(parameters)));
    // The listed range is the part the modes cover without a gap; a scale between two modes that neither takes is not listed.
    const d3d12::ScaleRange covered = d3d12::contiguousScales(scales);
    CHECK(dlss->minInputScale == covered.min);
    CHECK(dlss->maxInputScale == std::min(covered.max, 1.0f));
    destroyDevice(*created);
}
#endif

TEST_CASE("a device's applicationId is NGX's project identifier, and RojoRHI's own when it is empty", "[d3d12]")
{
    requireDlss();
    constexpr std::string_view kApplication = "0f1e2d3c-4b5a-4968-8776-a5b4c3d2e1f0";
    for (const std::string_view id : { kApplication, std::string_view() })
    {
        CAPTURE(id);
        Result<Device> created = createDevice(DeviceDesc{ .framesInFlight = 2, .applicationId = id });
        REQUIRE(created.has_value());
        Device device = *created;
        CHECK(DeviceImpl::of(device).dlss.projectId == (id.empty() ? std::string("8d0f5e2a-4b7c-4c1e-9a3d-2f6b7e1c0a95") : std::string(id)));
        const Result<Upscaler> upscaler =
            device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::DLSS, .input = { 64, 64 }, .output = { 128, 128 }, .label = "test.dlss" });
        INFO((upscaler ? std::string() : upscaler.error().message));
        CHECK(upscaler.has_value());
        destroyDevice(device);
    }
}

TEST_CASE("a device created while another holds NGX lists no DLSS, and the holder's DLSS upscales keep succeeding", "[d3d12]")
{
    requireDlss();
    UpscalerDesc desc = test::UpscaleKit::defaultDesc();
    desc.kind = UpscalerKind::DLSS;
    test::UpscaleKit kit(QueueType::Graphics, desc);
    std::atomic<bool> done = false;
    std::atomic<int> listed = 0;
    std::atomic<int> refused = 0;
    // NGX serves one device of the process at a time (ADR 0056): the other thread's devices call no NGX entry.
    std::thread other([&] {
        for (int round = 0; round < 3; ++round)
        {
            Result<Device> device = createDevice(DeviceDesc{ .framesInFlight = 2 });
            if (device.has_value())
            {
                if (std::ranges::any_of(device->capabilities().upscalers, [](const UpscalerSupport& s) { return s.kind == UpscalerKind::DLSS; }))
                {
                    listed.fetch_add(1);
                }
                if (const Result<Upscaler> upscaler = device->createUpscaler(desc);
                    !upscaler.has_value() && upscaler.error().category == ErrorCategory::Unsupported)
                {
                    refused.fetch_add(1);
                }
                destroyDevice(*device);
            }
        }
        done.store(true);
    });
    int frames = 0;
    while (!done.load() || frames < 3)
    {
        kit.upscale();
        kit.nextFrame();
        ++frames;
    }
    other.join();
    CHECK(listed.load() == 0);
    CHECK(refused.load() == 3);
    CHECK(frames >= 3);
    // The holder's device is destroyed here, so its hold does not outlive the case.
    kit.kit.finish();
}

TEST_CASE("a device created while another holds NGX lists no DLSS for its life, and one created after the holder lists it", "[d3d12]")
{
    requireDlss();
    const auto listsDlss = [](const Device& device) {
        return std::ranges::any_of(device.capabilities().upscalers, [](const UpscalerSupport& s) { return s.kind == UpscalerKind::DLSS; });
    };
    Result<Device> holder = createDevice();
    REQUIRE(holder.has_value());
    CHECK(listsDlss(*holder));
    Result<Device> second = createDevice();
    REQUIRE(second.has_value());
    CHECK_FALSE(listsDlss(*second));
    destroyDevice(*holder);
    // The second device's list is fixed at its creation, so the holder's destruction adds no DLSS to it.
    CHECK_FALSE(listsDlss(*second));
    UpscalerDesc desc = test::UpscaleKit::defaultDesc();
    desc.kind = UpscalerKind::DLSS;
    const Result<Upscaler> refused = second->createUpscaler(desc);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::Unsupported);
    destroyDevice(*second);
    Result<Device> next = createDevice();
    REQUIRE(next.has_value());
    CHECK(listsDlss(*next));
    UpscalerDesc created = desc;
    Result<Upscaler> upscaler = next->createUpscaler(created);
    CHECK(upscaler.has_value());
    if (upscaler.has_value())
    {
        next->destroy(*upscaler);
    }
    destroyDevice(*next);
}

TEST_CASE("createUpscaler with DLSS creates an NGX feature and destroy retires it", "[d3d12]")
{
    requireDlss();
    Result<Device> created = createDevice(DeviceDesc{ .framesInFlight = 2 });
    REQUIRE(created.has_value());
    Device device = *created;
    DeviceImpl& impl = DeviceImpl::of(device);
    REQUIRE(findDlss(device.capabilities().upscalers) != nullptr);
    ID3D12Device12* native = impl.device();
    const ULONG baseline = references(native);
    device.beginFrame();
    const Counters before = device.counters();
    const Result<Upscaler> upscaler =
        device.createUpscaler(UpscalerDesc{ .kind = UpscalerKind::DLSS, .input = { 64, 64 }, .output = { 128, 128 }, .label = "test.dlss" });
    INFO((upscaler ? std::string() : upscaler.error().message));
    REQUIRE(upscaler.has_value());
    // The exposure stand-in and its staging buffer, the creation's queue, allocator, list and fence, and the pool's record,
    // which stands for the feature; the payload is one allocation.
    CHECK(device.counters().nativeCreateCalls == before.nativeCreateCalls + 7);
    CHECK(device.counters().cpuAllocations == before.cpuAllocations + 1);
    const d3d12::UpscalerPayload& payload = payloadOf(impl, *upscaler);
    CHECK(payload.kind == UpscalerKind::DLSS);
    CHECK(payload.dlss != nullptr);
    CHECK(payload.dlssParameters != nullptr);
    CHECK(payload.exposure);
    CHECK_FALSE(payload.mask);
    // The feature's objects are children of the device, each holding a reference to it.
    const ULONG live = references(native);
    CHECK(live > baseline);
    device.destroy(*upscaler);
    for (uint32_t frame = 1; frame < impl.core.framesInFlight(); ++frame)
    {
        device.endFrame();
        device.beginFrame();
    }
    device.endFrame();
    const Counters held = device.counters();
    // This frame reuses the slot of the frame the upscaler was destroyed in, so its feature is released.
    device.beginFrame();
    const Counters after = device.counters();
    CHECK(after.deferredDestructionsRetired == held.deferredDestructionsRetired + 1);
    // The pool's record and the exposure stand-in.
    CHECK(after.nativeCreateCalls == held.nativeCreateCalls + 2);
    CHECK(impl.core.pool<Upscaler>().liveCount() == 0u);
    // The release frees the feature's memory (FreeMemOnReleaseFeature), but NGX keeps state of its own on the device until
    // NVSDK_NGX_D3D12_Shutdown1, which destroyDevice calls before its Debug check that no reference outlives the device; on
    // the RTX 3080 Ti that state held 2 references after the first feature.
    const ULONG released = references(native);
    UNSCOPED_INFO("device references: " << baseline << " before, " << live << " live, " << released << " after the release");
    CHECK(released < live);
    device.endFrame();
    destroyDevice(device);
}

TEST_CASE("createUpscaler refuses a DLSS sRGB output, an input no quality mode takes and an extent NGX refuses with Unsupported", "[d3d12]")
{
    requireDlss();
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    REQUIRE(findDlss(created->capabilities().upscalers) != nullptr);
    const UpscalerDesc srgb{
        .kind = UpscalerKind::DLSS, .input = { 64, 64 }, .output = { 128, 128 }, .outputFormat = Format::RGBA8Unorm_sRGB, .label = "test.srgb"
    };
    const UpscalerDesc tiny{ .kind = UpscalerKind::DLSS, .input = { 8, 8 }, .output = { 128, 128 }, .label = "test.tiny" };
    // NGX itself refuses an axis under 32 texels (NVSDK_NGX_Result_FAIL_InvalidParameter on the RTX 3080 Ti), and a
    // parameter refusal is Unsupported.
    const UpscalerDesc narrow{ .kind = UpscalerKind::DLSS, .input = { 32, 16 }, .output = { 32, 16 }, .label = "test.narrow" };
    for (const UpscalerDesc& desc : { srgb, tiny, narrow })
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
