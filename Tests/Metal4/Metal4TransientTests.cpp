//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4TransientTests.cpp
/// @brief Tests Metal 4 memoryless storage, zero allocatedSize, residency exclusion and capability for Transient textures.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Metal4Device.h"
#include "Metal4Resources.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <array>
#include <cstdint>
#include <string_view>

using namespace rojoRHI;

namespace {
    MTL::Texture* nativeOf(Device device, Texture texture)
    {
        return static_cast<MTL::Texture*>(DeviceImpl::of(device).core.pool<Texture>().native(texture));
    }

    void runFrames(Device device, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            device.beginFrame();
            device.endFrame();
        }
    }

    struct Shape
    {
        std::string_view name;
        Format format;
        TextureUsage baseUsage;
        uint32_t samples;
    };
} // namespace

TEST_CASE("a Transient texture uses Memoryless storage with zero allocatedSize, and Private without the flag", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    CHECK(device.capabilities().memorylessAttachments);

    constexpr std::array<Shape, 4> kShapes{ {
        { "color", Format::RGBA16Float, TextureUsage::RenderTarget, 1u },
        { "depth", Format::D32Float, TextureUsage::DepthStencil, 1u },
        { "depth-stencil", Format::D32FloatS8, TextureUsage::DepthStencil, 1u },
        { "4x color", Format::RGBA16Float, TextureUsage::RenderTarget, 4u },
    } };
    constexpr Extent3D kExtent{ 256, 256, 1 };

    for (const Shape& shape : kShapes)
    {
        INFO(shape.name);
        if (shape.samples > 1 && (device.formatCapabilities(shape.format).sampleCounts & shape.samples) == 0)
        {
            continue;
        }
        const TextureDesc transientDesc{
            .format = shape.format, .extent = kExtent, .samples = shape.samples, .usage = shape.baseUsage | TextureUsage::Transient, .label = shape.name
        };
        const TextureDesc privateDesc{ .format = shape.format, .extent = kExtent, .samples = shape.samples, .usage = shape.baseUsage, .label = shape.name };
        {
            const metal4::AutoreleasePool pool;
            MTL::TextureDescriptor* transientDescriptor = metal4::textureDescriptor(transientDesc, false);
            CHECK(transientDescriptor->storageMode() == MTL::StorageModeMemoryless);
            transientDescriptor->release();
            MTL::TextureDescriptor* privateDescriptor = metal4::textureDescriptor(privateDesc, false);
            CHECK(privateDescriptor->storageMode() == MTL::StorageModePrivate);
            privateDescriptor->release();
        }
        const uint64_t before = device.counters().gpuAllocations;
        const Texture transient = test::requireCreated(device.createTexture(transientDesc), "transient texture");
        CHECK(device.counters().gpuAllocations == before + 1);
        MTL::Texture* transientNative = nativeOf(device, transient);
        CHECK(transientNative->storageMode() == MTL::StorageModeMemoryless);
        CHECK(transientNative->allocatedSize() == 0);
        CHECK_FALSE(impl.residency.contains(transientNative));

        const Texture ordinary = test::requireCreated(device.createTexture(privateDesc), "private texture");
        MTL::Texture* ordinaryNative = nativeOf(device, ordinary);
        CHECK(ordinaryNative->storageMode() == MTL::StorageModePrivate);
        CHECK(ordinaryNative->allocatedSize() > 0);
        CHECK(impl.residency.contains(ordinaryNative));

        device.destroy(transient);
        device.destroy(ordinary);
    }
    destroyDevice(device);
}

TEST_CASE("creating and destroying a Transient texture leaves the residency set unchanged across frames", "[metal4]")
{
    constexpr uint32_t kFramesInFlight = 2;
    Device device = test::requireCreated(createDevice({ .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);

    const Texture kept =
        test::requireCreated(device.createTexture({ .format = Format::R8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::Sampled }), "kept texture");
    MTL::Texture* keptNative = nativeOf(device, kept);
    // Commit the tables and sentinel texture so any later dirty mark comes only from the Transient textures.
    device.queue(QueueType::Graphics).submit({});
    REQUIRE(impl.residency.contains(keptNative));
    REQUIRE_FALSE(impl.residency.commitIfDirty());

    const Texture transientColor = test::requireCreated(
        device.createTexture(
            { .format = Format::RGBA16Float, .extent = { 64, 64, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Transient, .label = "test.color" }
        ),
        "transient color"
    );
    const Texture transientDepth = test::requireCreated(
        device.createTexture(
            { .format = Format::D32Float, .extent = { 64, 64, 1 }, .usage = TextureUsage::DepthStencil | TextureUsage::Transient, .label = "test.depth" }
        ),
        "transient depth"
    );
    MTL::Texture* colorNative = nativeOf(device, transientColor);
    MTL::Texture* depthNative = nativeOf(device, transientDepth);
    // Retained across retirement so `contains` may still inspect the objects after `retireTexture` runs.
    colorNative->retain();
    depthNative->retain();

    CHECK_FALSE(impl.residency.contains(colorNative));
    CHECK_FALSE(impl.residency.contains(depthNative));
    CHECK(impl.residency.contains(keptNative));
    CHECK_FALSE(impl.residency.commitIfDirty());

    device.destroy(transientColor);
    device.destroy(transientDepth);
    CHECK_FALSE(impl.residency.contains(colorNative));
    CHECK_FALSE(impl.residency.contains(depthNative));
    CHECK(impl.residency.contains(keptNative));
    CHECK_FALSE(impl.residency.commitIfDirty());

    runFrames(device, kFramesInFlight);
    CHECK_FALSE(impl.residency.contains(colorNative));
    CHECK_FALSE(impl.residency.contains(depthNative));
    CHECK(impl.residency.contains(keptNative));
    CHECK_FALSE(impl.residency.commitIfDirty());

    runFrames(device, 1);
    CHECK_FALSE(impl.residency.contains(colorNative));
    CHECK_FALSE(impl.residency.contains(depthNative));
    CHECK(impl.residency.contains(keptNative));
    CHECK_FALSE(impl.residency.commitIfDirty());

    {
        const metal4::AutoreleasePool pool;
        colorNative->release();
        depthNative->release();
    }
    device.destroy(kept);
    destroyDevice(device);
}
