//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4CaptureTests.cpp
/// @brief Tests programmatic capture on Metal 4: the capability, the refusal without MTL_CAPTURE_ENABLED and the capture with it.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Metal4Device.h"
#include "Support/Backend.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>

using namespace rojoRHI;

namespace {
    bool captureEnabled()
    {
        const char* value = std::getenv("MTL_CAPTURE_ENABLED");
        return value != nullptr && std::string(value) == "1";
    }

    std::filesystem::path freshTracePath(const char* name)
    {
        std::filesystem::path path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove_all(path);
        return path;
    }

    // A `HeldCapture` runs this when it is reset or destroyed, so a failed check cannot leave Metal's process-global
    // capture running for the cases after it.
    void endHeldCapture(Device* device)
    {
        device->endCapture();
    }

    using HeldCapture = std::unique_ptr<Device, void (*)(Device*)>;

    // A case declares it after its device and resets it before `destroyDevice`.
    HeldCapture holdCapture()
    {
        return HeldCapture(nullptr, endHeldCapture);
    }

    Result<void> beginHeldCapture(Device& device, HeldCapture& held, const std::filesystem::path& path)
    {
        Result<void> started = device.beginCapture(path.string());
        if (started.has_value())
        {
            held.reset(&device);
        }
        return started;
    }
} // namespace

TEST_CASE("capture reports whether the process can write a GPU trace document", "[metal4]")
{
    // The manager answers false until the process has a Metal device, so the device comes first.
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    bool writable = false;
    {
        const metal4::AutoreleasePool pool;
        writable = MTL::CaptureManager::sharedCaptureManager()->supportsDestination(MTL::CaptureDestinationGPUTraceDocument);
    }
    const bool capture = device.capabilities().capture;
    WARN("capture: " << capture);
    CHECK(capture == writable);
    CHECK(capture == captureEnabled());
    destroyDevice(device);
}

TEST_CASE("beginCapture without MTL_CAPTURE_ENABLED is unsupported and leaves no capture in progress", "[metal4]")
{
    if (captureEnabled())
    {
        SKIP("MTL_CAPTURE_ENABLED is set");
    }
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Result<void> first = device.beginCapture("rojorhi-capture-disabled.gputrace");
    REQUIRE_FALSE(first.has_value());
    CHECK(first.error().category == ErrorCategory::Unsupported);
    CHECK(first.error().message.find("MTL_CAPTURE_ENABLED=1") != std::string::npos);

    // A refused start leaves the device not capturing, so a second call reaches the same refusal and not VU-rojo-diag-0008.
    const Result<void> second = device.beginCapture("rojorhi-capture-disabled.gputrace");
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error().category == ErrorCategory::Unsupported);
    destroyDevice(device);
}

TEST_CASE("a capture writes a gputrace document around a submission and a frame", "[metal4][capture]")
{
    if (!captureEnabled())
    {
        SKIP("MTL_CAPTURE_ENABLED is not set");
    }
    const std::filesystem::path path = freshTracePath("rojorhi-capture-test.gputrace");
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    HeldCapture held = holdCapture();
    const Counters before = device.counters();
    const Result<void> started = beginHeldCapture(device, held, path);
    INFO((started.has_value() ? std::string() : started.error().message));
    REQUIRE(started.has_value());
    CHECK(device.counters().nativeHostCalls == before.nativeHostCalls + 1);

    device.queue(QueueType::Graphics).submit({});
    device.beginFrame();
    device.endFrame();
    const Counters during = device.counters();
    held.reset();
    CHECK(device.counters().nativeHostCalls == during.nativeHostCalls + 1);

    REQUIRE(std::filesystem::exists(path));
    CHECK_FALSE(std::filesystem::is_empty(path));
    destroyDevice(device);
    std::filesystem::remove_all(path);
}

TEST_CASE("a second device cannot begin a capture while one is in progress", "[metal4][capture]")
{
    if (!captureEnabled())
    {
        SKIP("MTL_CAPTURE_ENABLED is not set");
    }
    const std::filesystem::path path = freshTracePath("rojorhi-capture-first.gputrace");
    const std::filesystem::path other = freshTracePath("rojorhi-capture-second.gputrace");
    Device first = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    Device second = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    HeldCapture held = holdCapture();
    REQUIRE(beginHeldCapture(first, held, path).has_value());

    const Result<void> refused = second.beginCapture(other.string());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::Unsupported);

    held.reset();
    destroyDevice(second);
    destroyDevice(first);
    std::filesystem::remove_all(path);
    std::filesystem::remove_all(other);
}

TEST_CASE("a capture path below a regular file is refused and leaves no capture running", "[metal4][capture]")
{
    if (!captureEnabled())
    {
        SKIP("MTL_CAPTURE_ENABLED is not set");
    }
    // Metal creates missing directories, so the parent that cannot be one is a regular file.
    const std::filesystem::path file = freshTracePath("rojorhi-not-a-directory");
    std::ofstream(file) << "x";
    const std::filesystem::path missing = file / "x.gputrace";
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    HeldCapture held = holdCapture();
    const Result<void> refused = beginHeldCapture(device, held, missing);
    REQUIRE_FALSE(refused.has_value());
    WARN("below a regular file: " << refused.error().message);

    // Nothing was left running, so a valid capture starts on the same device afterwards.
    const std::filesystem::path path = freshTracePath("rojorhi-capture-after.gputrace");
    CHECK(beginHeldCapture(device, held, path).has_value());
    held.reset();
    destroyDevice(device);
    std::filesystem::remove_all(path);
    std::filesystem::remove_all(file);
}

TEST_CASE("a capture writes a gputrace document containing a pass with a later counted draw", "[metal4][capture]")
{
    if (!captureEnabled())
    {
        SKIP("MTL_CAPTURE_ENABLED is not set");
    }
    const std::filesystem::path path = freshTracePath("rojorhi-capture-inpass-counted.gputrace");
    Device device = test::requireCreated(createDevice({ .enableCapture = true, .pipelineCacheData = false }), "device");
    const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    const std::array colorTargets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Pipeline pipeline = test::requireCreated(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = colorTargets, .label = "test.pipeline" }
        ),
        "pipeline"
    );
    const Texture target = test::requireCreated(
        device.createTexture(TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.target" }),
        "texture"
    );
    const std::array<DrawIndirectArgs, 4> draws{
        DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
        DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
        DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
        DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 },
    };
    const Buffer args = test::requireCreated(
        device.createBuffer(BufferDesc{ .size = sizeof(draws), .usage = BufferUsage::IndirectArgs, .label = "test.args" }, std::as_bytes(std::span(draws))),
        "args buffer"
    );
    const uint32_t drawCount = 3;
    const Buffer count = test::requireCreated(
        device.createBuffer(
            BufferDesc{ .size = sizeof(drawCount), .usage = BufferUsage::IndirectArgs, .label = "test.count" }, std::as_bytes(std::span(&drawCount, 1))
        ),
        "count buffer"
    );
    const Fence fence = test::requireCreated(device.createFence(0, "test.done"), "fence");
    HeldCapture held = holdCapture();
    const Result<void> started = beginHeldCapture(device, held, path);
    INFO((started.has_value() ? std::string() : started.error().message));
    REQUIRE(started.has_value());

    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.inPassCapture");
    test::moveNewTexture(list, target, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = { 0, 0, 16, 16 }, .label = "test.inPassCapture" });
    list.setPipeline(pipeline);
    list.setViewport(Viewport{ .width = 16.0f, .height = 16.0f });
    list.setScissor(Rect2D{ 0, 0, 16, 16 });
    list.draw(3);
    list.drawIndirect(device.address(args), 4, device.address(count));
    list.draw(3);
    list.endRenderPass();
    list.end();
    device.queue(QueueType::Graphics).submit(std::array{ list }, {}, std::array{ FenceValue{ fence, 1 } });
    REQUIRE(device.wait({ fence, 1 }, UINT64_MAX));
    device.endFrame();
    held.reset();

    REQUIRE(std::filesystem::exists(path));
    CHECK_FALSE(std::filesystem::is_empty(path));
    destroyDevice(device);
    std::filesystem::remove_all(path);
}
