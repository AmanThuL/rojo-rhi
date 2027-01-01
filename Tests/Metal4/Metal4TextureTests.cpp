//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4TextureTests.cpp
/// @brief Tests Metal 4 textures, views and samplers against the native objects and the view and sampler tables.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Records.h"
#include "Core/Textures.h"
#include "Metal4Device.h"
#include "Metal4Resources.h"
#include "Support/Metal4/Metal4Readback.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    MTL::Texture* nativeOf(Device device, Texture texture)
    {
        return static_cast<MTL::Texture*>(DeviceImpl::of(device).core.pool<Texture>().native(texture));
    }

    MTL::Heap* nativeOf(Device device, Heap heap)
    {
        return static_cast<MTL::Heap*>(DeviceImpl::of(device).core.pool<Heap>().native(heap));
    }

    uint64_t viewEntry(Device device, uint32_t slot)
    {
        return static_cast<const MTL::ResourceID*>(DeviceImpl::of(device).viewTable->contents())[slot]._impl;
    }

    uint64_t samplerEntry(Device device, uint32_t slot)
    {
        return static_cast<const MTL::ResourceID*>(DeviceImpl::of(device).samplerTable->contents())[slot]._impl;
    }

    void runFrames(Device device, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            device.beginFrame();
            device.endFrame();
        }
    }

    struct Subresource
    {
        std::vector<std::byte> bytes;
        uint64_t bytesPerRow = 0;
        // Nonzero for Tex3D only.
        uint64_t bytesPerImage = 0;
        std::vector<std::byte> tight = {};
        // The bytes chapter 04 requires: the last row and slice unpadded.
        uint64_t minimumSize = 0;
    };

    // Every texel byte is distinct per `seed`.
    Subresource subresource(Format format, Extent3D extent, uint32_t mip, uint32_t seed, uint64_t rowPadding, uint64_t slicePadding, bool volume)
    {
        const core::FormatLayout layout = core::formatLayout(format);
        const Extent3D size = core::mipExtent(extent, mip);
        const uint64_t packedRow = (uint64_t{ size.width } + layout.blockWidth - 1) / layout.blockWidth * layout.blockBytes;
        const uint64_t rows = (uint64_t{ size.height } + layout.blockHeight - 1) / layout.blockHeight;
        const uint64_t slices = volume ? size.depth : 1;
        Subresource result;
        result.bytesPerRow = packedRow + rowPadding;
        result.bytesPerImage = volume ? result.bytesPerRow * rows + slicePadding : 0;
        const uint64_t imageStride = volume ? result.bytesPerImage : result.bytesPerRow * rows;
        result.bytes.assign(imageStride * slices, std::byte{ 0xEE });
        result.minimumSize = (volume ? result.bytesPerImage * (slices - 1) : 0) + result.bytesPerRow * (rows - 1) + packedRow;
        uint32_t counter = seed * 7919u;
        for (uint64_t slice = 0; slice < slices; ++slice)
        {
            for (uint64_t row = 0; row < rows; ++row)
            {
                for (uint64_t column = 0; column < packedRow; ++column)
                {
                    const auto value = static_cast<std::byte>(static_cast<uint8_t>(++counter * 31u + seed));
                    result.bytes[slice * imageStride + row * result.bytesPerRow + column] = value;
                    result.tight.push_back(value);
                }
            }
        }
        return result;
    }

    std::vector<TextureData> dataOf(const std::vector<Subresource>& subresources)
    {
        std::vector<TextureData> data;
        for (const Subresource& item : subresources)
        {
            data.push_back(TextureData{ item.bytes, item.bytesPerRow, item.bytesPerImage });
        }
        return data;
    }

    // Each payload is retained so a case can inspect it after retirement.
    struct Retired
    {
        std::vector<MTL::Texture*> views;
        std::vector<MTL::SamplerState*> samplers;
    };

    // One device is spied on at a time.
    core::RetireHooks g_original;
    Retired g_retired;

    void spyView(void* context, void* native)
    {
        static_cast<MTL::Texture*>(native)->retain();
        g_retired.views.push_back(static_cast<MTL::Texture*>(native));
        g_original.view(context, native);
    }

    void spySampler(void* context, void* native)
    {
        static_cast<MTL::SamplerState*>(native)->retain();
        g_retired.samplers.push_back(static_cast<MTL::SamplerState*>(native));
        g_original.sampler(context, native);
    }

    void spyOnRetirement(Device device)
    {
        core::DeviceCore& core = core::coreOf(device);
        g_original = core.retireHooks();
        g_retired = {};
        core::RetireHooks hooks = g_original;
        hooks.view = spyView;
        hooks.sampler = spySampler;
        core.setRetireHooks(hooks);
    }

    void releaseRetired()
    {
        const metal4::AutoreleasePool pool;
        for (MTL::Texture* view : g_retired.views)
        {
            view->release();
        }
        for (MTL::SamplerState* sampler : g_retired.samplers)
        {
            sampler->release();
        }
        g_retired = {};
    }

    MTL::Texture* retireView(Device device, ViewIndex view)
    {
        const size_t before = g_retired.views.size();
        device.destroy(view);
        runFrames(device, core::coreOf(device).framesInFlight() + 1);
        REQUIRE(g_retired.views.size() == before + 1);
        return g_retired.views.back();
    }
} // namespace

TEST_CASE("a texture's initial data is in every mip and layer when createTexture returns", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const TextureDesc desc{
        .type = TextureType::Tex2DArray, .format = Format::RGBA8Unorm, .extent = { 16, 8, 1 }, .mips = 3, .layers = 2, .usage = TextureUsage::Sampled
    };
    std::vector<Subresource> subresources;
    for (uint32_t layer = 0; layer < desc.layers; ++layer)
    {
        for (uint32_t mip = 0; mip < desc.mips; ++mip)
        {
            // Mip 0 pads its rows; the others are tight.
            subresources.push_back(subresource(desc.format, desc.extent, mip, layer * 10 + mip + 1, mip == 0 ? 24 : 0, 0, false));
        }
    }
    const std::vector<TextureData> data = dataOf(subresources);
    const Texture texture = test::requireCreated(device.createTexture(desc, data), "texture");
    for (uint32_t layer = 0; layer < desc.layers; ++layer)
    {
        for (uint32_t mip = 0; mip < desc.mips; ++mip)
        {
            CAPTURE(layer, mip);
            const std::vector<std::byte> read = test::readTexture(device, texture, mip, layer);
            const Subresource& expected = subresources[mip + layer * desc.mips];
            REQUIRE(read.size() == expected.tight.size());
            CHECK(std::memcmp(read.data(), expected.tight.data(), read.size()) == 0);
        }
    }
    destroyDevice(device);
}

TEST_CASE("initial data of the minimum size, its last row and slice unpadded, arrives in full", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const TextureDesc arrayDesc{
        .type = TextureType::Tex2DArray, .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .mips = 2, .layers = 2, .usage = TextureUsage::Sampled
    };
    std::vector<Subresource> subresources;
    for (uint32_t layer = 0; layer < arrayDesc.layers; ++layer)
    {
        for (uint32_t mip = 0; mip < arrayDesc.mips; ++mip)
        {
            subresources.push_back(subresource(arrayDesc.format, arrayDesc.extent, mip, 150 + layer * 10 + mip, 24, 0, false));
        }
    }
    // The last entry is staged last, so nothing follows it in the staging buffer.
    subresources.back().bytes.resize(subresources.back().minimumSize);
    const std::vector<TextureData> arrayData = dataOf(subresources);
    const Texture array = test::requireCreated(device.createTexture(arrayDesc, arrayData), "texture");
    for (uint32_t layer = 0; layer < arrayDesc.layers; ++layer)
    {
        for (uint32_t mip = 0; mip < arrayDesc.mips; ++mip)
        {
            CAPTURE(layer, mip);
            // readTexture can end the case, so it is evaluated before the CHECK.
            const std::vector<std::byte> texels = test::readTexture(device, array, mip, layer);
            CHECK(texels == subresources[mip + layer * arrayDesc.mips].tight);
        }
    }
    const TextureDesc volumeDesc{ .type = TextureType::Tex3D, .format = Format::RGBA8Unorm, .extent = { 4, 4, 4 }, .usage = TextureUsage::Sampled };
    Subresource volume = subresource(volumeDesc.format, volumeDesc.extent, 0, 170, 8, 32, true);
    volume.bytes.resize(volume.minimumSize);
    const TextureData volumeData{ volume.bytes, volume.bytesPerRow, volume.bytesPerImage };
    const Texture texture = test::requireCreated(device.createTexture(volumeDesc, std::span(&volumeData, 1)), "texture");
    // readTexture can end the case, so it is evaluated before the CHECK.
    const std::vector<std::byte> texels = test::readTexture(device, texture, 0, 0);
    CHECK(texels == volume.tight);
    destroyDevice(device);
}

TEST_CASE("a cube texture's faces and a volume's slices receive their initial data", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const TextureDesc cubeDesc{
        .type = TextureType::CubeArray, .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .layers = 12, .usage = TextureUsage::Sampled
    };
    std::vector<Subresource> faces;
    for (uint32_t face = 0; face < cubeDesc.layers; ++face)
    {
        faces.push_back(subresource(cubeDesc.format, cubeDesc.extent, 0, face + 1, 0, 0, false));
    }
    const std::vector<TextureData> faceData = dataOf(faces);
    const Texture cubes = test::requireCreated(device.createTexture(cubeDesc, faceData), "texture");
    CHECK(nativeOf(device, cubes)->textureType() == MTL::TextureTypeCubeArray);
    CHECK(nativeOf(device, cubes)->arrayLength() == 2);
    for (uint32_t face = 0; face < cubeDesc.layers; ++face)
    {
        CAPTURE(face);
        // readTexture can end the case, so it is evaluated before the CHECK.
        const std::vector<std::byte> texels = test::readTexture(device, cubes, 0, face);
        CHECK(texels == faces[face].tight);
    }
    const TextureDesc volumeDesc{ .type = TextureType::Tex3D, .format = Format::RGBA8Unorm, .extent = { 4, 4, 4 }, .mips = 2, .usage = TextureUsage::Sampled };
    std::vector<Subresource> mips;
    for (uint32_t mip = 0; mip < volumeDesc.mips; ++mip)
    {
        // Rows and slices are both padded.
        mips.push_back(subresource(volumeDesc.format, volumeDesc.extent, mip, 40 + mip, 8, 32, true));
    }
    const std::vector<TextureData> volumeData = dataOf(mips);
    const Texture volume = test::requireCreated(device.createTexture(volumeDesc, volumeData), "texture");
    for (uint32_t mip = 0; mip < volumeDesc.mips; ++mip)
    {
        CAPTURE(mip);
        // readTexture can end the case, so it is evaluated before the CHECK.
        const std::vector<std::byte> texels = test::readTexture(device, volume, mip, 0);
        CHECK(texels == mips[mip].tight);
    }
    destroyDevice(device);
}

TEST_CASE("a BC1 texture's blocks arrive when the device supports BC", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    if (!device.formatCapabilities(Format::BC1Unorm).sampled)
    {
        destroyDevice(device);
        SKIP("the device does not support BC texture compression");
    }
    // 8 by 8 texels are 2 by 2 blocks at mip 0; mip 1 is one block and mip 2, 2 by 2 texels, a partial block.
    const TextureDesc desc{ .format = Format::BC1Unorm, .extent = { 8, 8, 1 }, .mips = 3, .usage = TextureUsage::Sampled };
    std::vector<Subresource> subresources;
    for (uint32_t mip = 0; mip < desc.mips; ++mip)
    {
        subresources.push_back(subresource(desc.format, desc.extent, mip, 70 + mip, mip == 0 ? 16 : 0, 0, false));
    }
    const std::vector<TextureData> data = dataOf(subresources);
    const Texture texture = test::requireCreated(device.createTexture(desc, data), "texture");
    for (uint32_t mip = 0; mip < desc.mips; ++mip)
    {
        CAPTURE(mip);
        // readTexture can end the case, so it is evaluated before the CHECK.
        const std::vector<std::byte> texels = test::readTexture(device, texture, mip, 0);
        CHECK(texels == subresources[mip].tight);
    }
    destroyDevice(device);
}

TEST_CASE("a placed texture's initial data arrives and the texture stays out of the residency set", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const TextureDesc desc{ .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .mips = 2, .usage = TextureUsage::Sampled };
    const PlacementRequirements requirements = device.placementRequirements(desc);
    const Heap heap = test::requireCreated(device.createHeap({ .size = requirements.size * 2 + requirements.alignment }), "heap");
    const uint64_t offset = (requirements.size + requirements.alignment - 1) / requirements.alignment * requirements.alignment;
    std::vector<Subresource> subresources;
    for (uint32_t mip = 0; mip < desc.mips; ++mip)
    {
        subresources.push_back(subresource(desc.format, desc.extent, mip, 90 + mip, 0, 0, false));
    }
    const std::vector<TextureData> data = dataOf(subresources);
    const Texture placed = test::requireCreated(device.createTexture(desc, data, { heap, offset }), "texture");
    MTL::Texture* native = nativeOf(device, placed);
    CHECK(native->heap() == nativeOf(device, heap));
    CHECK(native->heapOffset() == offset);
    CHECK(native->storageMode() == MTL::StorageModePrivate);
    CHECK(native->hazardTrackingMode() == MTL::HazardTrackingModeUntracked);
    CHECK_FALSE(impl.residency.contains(native));
    CHECK(impl.residency.contains(nativeOf(device, heap)));
    for (uint32_t mip = 0; mip < desc.mips; ++mip)
    {
        CAPTURE(mip);
        // readTexture can end the case, so it is evaluated before the CHECK.
        const std::vector<std::byte> texels = test::readTexture(device, placed, mip, 0);
        CHECK(texels == subresources[mip].tight);
    }
    const Texture dedicated = test::requireCreated(device.createTexture(desc), "texture");
    CHECK(nativeOf(device, dedicated)->storageMode() == MTL::StorageModePrivate);
    CHECK(impl.residency.contains(nativeOf(device, dedicated)));
    destroyDevice(device);
}

TEST_CASE("a dedicated texture leaves the residency set when its frame retires", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    DeviceImpl& impl = DeviceImpl::of(device);
    const Texture texture =
        test::requireCreated(device.createTexture({ .format = Format::R8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled }), "texture");
    MTL::Texture* native = nativeOf(device, texture);
    // Kept alive past retirement, so the set can still be asked about it.
    native->retain();
    device.destroy(texture);
    runFrames(device, 2);
    CHECK(impl.residency.contains(native));
    runFrames(device, 1);
    CHECK_FALSE(impl.residency.contains(native));
    {
        const metal4::AutoreleasePool pool;
        native->release();
    }
    destroyDevice(device);
}

TEST_CASE("a texture's descriptor maps its type, extent, layers, samples and usage", "[metal4]")
{
    const metal4::AutoreleasePool pool;
    CHECK(metal4::textureType(TextureType::Tex2D, 1) == MTL::TextureType2D);
    CHECK(metal4::textureType(TextureType::Tex2D, 4) == MTL::TextureType2DMultisample);
    CHECK(metal4::textureType(TextureType::Tex2DArray, 4) == MTL::TextureType2DMultisampleArray);
    CHECK(metal4::textureType(TextureType::Cube, 1) == MTL::TextureTypeCube);
    CHECK(metal4::textureType(TextureType::Tex1DArray, 1) == MTL::TextureType1DArray);
    MTL::TextureDescriptor* cube = metal4::textureDescriptor(
        { .type = TextureType::CubeArray, .format = Format::RGBA8Unorm_sRGB, .extent = { 8, 8, 1 }, .mips = 4, .layers = 18, .usage = TextureUsage::Sampled },
        false
    );
    CHECK(cube->textureType() == MTL::TextureTypeCubeArray);
    CHECK(cube->pixelFormat() == MTL::PixelFormatRGBA8Unorm_sRGB);
    CHECK(cube->arrayLength() == 3);
    CHECK(cube->mipmapLevelCount() == 4);
    CHECK(cube->storageMode() == MTL::StorageModePrivate);
    CHECK((cube->usage() & MTL::TextureUsageShaderRead) != 0);
    // Metal views an sRGB texture as its linear partner without the flag.
    CHECK((cube->usage() & MTL::TextureUsagePixelFormatView) == 0);
    CHECK((cube->usage() & (MTL::TextureUsageShaderWrite | MTL::TextureUsageRenderTarget)) == 0);
    cube->release();
    MTL::TextureDescriptor* target = metal4::textureDescriptor(
        { .type = TextureType::Tex2DArray,
          .format = Format::RGBA16Float,
          .extent = { 32, 16, 1 },
          .layers = 3,
          .samples = 4,
          .usage = TextureUsage::RenderTarget },
        true
    );
    CHECK(target->textureType() == MTL::TextureType2DMultisampleArray);
    CHECK(target->width() == 32);
    CHECK(target->height() == 16);
    CHECK(target->depth() == 1);
    CHECK(target->arrayLength() == 3);
    CHECK(target->sampleCount() == 4);
    CHECK(target->usage() == MTL::TextureUsageRenderTarget);
    CHECK(target->hazardTrackingMode() == MTL::HazardTrackingModeUntracked);
    target->release();
    MTL::TextureDescriptor* storage =
        metal4::textureDescriptor({ .type = TextureType::Tex3D, .format = Format::R32Float, .extent = { 8, 4, 2 }, .usage = TextureUsage::Storage }, false);
    CHECK(storage->depth() == 2);
    CHECK(storage->arrayLength() == 1);
    CHECK((storage->usage() & (MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite)) == (MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite));
    storage->release();
}

TEST_CASE("a view of the whole texture stores the texture's own resource ID", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Texture texture = test::requireCreated(
        device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .mips = 4, .usage = TextureUsage::Sampled }), "texture"
    );
    const ViewIndex view = test::requireCreated(device.createView(texture, {}), "view");
    const uint64_t id = nativeOf(device, texture)->gpuResourceID()._impl;
    CHECK(id != 0);
    CHECK(viewEntry(device, std::to_underlying(view)) == id);
    // A Storage view of one mip of a one-mip texture is the texture too.
    const Texture storage =
        test::requireCreated(device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::Storage }), "texture");
    const ViewIndex storageView = test::requireCreated(device.createView(storage, { .usage = TextureUsage::Storage }), "view");
    CHECK(viewEntry(device, std::to_underlying(storageView)) == nativeOf(device, storage)->gpuResourceID()._impl);
    destroyDevice(device);
}

TEST_CASE("a view of one mip stores a new view's resource ID", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    spyOnRetirement(device);
    const Texture texture = test::requireCreated(
        device.createTexture({ .format = Format::RGBA16Float, .extent = { 8, 8, 1 }, .mips = 4, .usage = TextureUsage::Sampled }), "texture"
    );
    MTL::Texture* parent = nativeOf(device, texture);
    // Neither format has an sRGB partner or a stencil plane, so views of a mip or a face need no pixel-format views.
    CHECK((parent->usage() & MTL::TextureUsagePixelFormatView) == 0);
    const ViewIndex view = test::requireCreated(device.createView(texture, { .range = { .baseMip = 1, .mipCount = 1 } }), "view");
    const uint64_t entry = viewEntry(device, std::to_underlying(view));
    CHECK(entry != 0);
    CHECK(entry != parent->gpuResourceID()._impl);
    const Texture cube = test::requireCreated(
        device.createTexture(
            { .type = TextureType::CubeArray, .format = Format::RGBA16Float, .extent = { 4, 4, 1 }, .layers = 12, .usage = TextureUsage::Sampled }
        ),
        "texture"
    );
    const ViewIndex face = test::requireCreated(device.createView(cube, { .type = TextureType::Tex2D, .range = { .baseLayer = 9, .layerCount = 1 } }), "view");
    const uint64_t faceEntry = viewEntry(device, std::to_underlying(face));
    MTL::Texture* native = retireView(device, view);
    CHECK(native != parent);
    CHECK(native->parentTexture() == parent);
    CHECK(native->gpuResourceID()._impl == entry);
    CHECK(native->textureType() == MTL::TextureType2D);
    CHECK(native->mipmapLevelCount() == 1);
    CHECK(native->parentRelativeLevel() == 1);
    CHECK(native->width() == 4);
    MTL::Texture* faceView = retireView(device, face);
    CHECK(faceView->gpuResourceID()._impl == faceEntry);
    CHECK(faceView->textureType() == MTL::TextureType2D);
    CHECK(faceView->parentRelativeSlice() == 9);
    CHECK(faceView->mipmapLevelCount() == 1);
    destroyDevice(device);
    releaseRetired();
}

TEST_CASE("a stencil view of D32FloatS8 is an X32_Stencil8 view", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    spyOnRetirement(device);
    const Texture texture = test::requireCreated(
        device.createTexture({ .format = Format::D32FloatS8, .extent = { 8, 8, 1 }, .usage = TextureUsage::Sampled | TextureUsage::DepthStencil }), "texture"
    );
    MTL::Texture* parent = nativeOf(device, texture);
    CHECK((parent->usage() & MTL::TextureUsagePixelFormatView) != 0);
    // Without a Sampled usage no view of the stencil plane can be made, so the flag is not set.
    const Texture attachment =
        test::requireCreated(device.createTexture({ .format = Format::D32FloatS8, .extent = { 8, 8, 1 }, .usage = TextureUsage::DepthStencil }), "texture");
    CHECK((nativeOf(device, attachment)->usage() & MTL::TextureUsagePixelFormatView) == 0);
    const ViewIndex depth = test::requireCreated(device.createView(texture, { .aspect = TextureAspect::Depth }), "view");
    CHECK(viewEntry(device, std::to_underlying(depth)) == parent->gpuResourceID()._impl);
    const ViewIndex stencil = test::requireCreated(device.createView(texture, { .aspect = TextureAspect::Stencil }), "view");
    const uint64_t entry = viewEntry(device, std::to_underlying(stencil));
    MTL::Texture* native = retireView(device, stencil);
    CHECK(native->pixelFormat() == MTL::PixelFormatX32_Stencil8);
    CHECK(native->parentTexture() == parent);
    CHECK(native->gpuResourceID()._impl == entry);
    destroyDevice(device);
    releaseRetired();
}

TEST_CASE("an sRGB texture has a linear view in its family", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    spyOnRetirement(device);
    const Texture texture =
        test::requireCreated(device.createTexture({ .format = Format::RGBA8Unorm_sRGB, .extent = { 8, 8, 1 }, .usage = TextureUsage::Sampled }), "texture");
    MTL::Texture* parent = nativeOf(device, texture);
    CHECK((parent->usage() & MTL::TextureUsagePixelFormatView) == 0);
    const ViewIndex linear = test::requireCreated(device.createView(texture, { .format = Format::RGBA8Unorm }), "view");
    const uint64_t entry = viewEntry(device, std::to_underlying(linear));
    CHECK(entry != parent->gpuResourceID()._impl);
    MTL::Texture* native = retireView(device, linear);
    CHECK(native->pixelFormat() == MTL::PixelFormatRGBA8Unorm);
    CHECK(native->parentTexture() == parent);
    CHECK(native->gpuResourceID()._impl == entry);
    destroyDevice(device);
    releaseRetired();
}

TEST_CASE("a linear texture has an sRGB view in its family and no format-view usage", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    spyOnRetirement(device);
    const Texture texture = test::requireCreated(
        device.createTexture({ .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .usage = TextureUsage::Sampled | TextureUsage::RenderTarget }), "texture"
    );
    MTL::Texture* parent = nativeOf(device, texture);
    CHECK((parent->usage() & MTL::TextureUsagePixelFormatView) == 0);
    const ViewIndex srgb = test::requireCreated(device.createView(texture, { .format = Format::RGBA8Unorm_sRGB }), "view");
    const uint64_t entry = viewEntry(device, std::to_underlying(srgb));
    MTL::Texture* native = retireView(device, srgb);
    CHECK(native->pixelFormat() == MTL::PixelFormatRGBA8Unorm_sRGB);
    CHECK(native->parentTexture() == parent);
    CHECK(native->gpuResourceID()._impl == entry);
    destroyDevice(device);
    releaseRetired();
}

TEST_CASE("writeView replaces a slot's view and its old view is released when the frame retires", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .framesInFlight = 2, .pipelineCacheData = false }), "device");
    spyOnRetirement(device);
    const TextureDesc desc{ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::Sampled };
    const Texture first = test::requireCreated(device.createTexture(desc), "texture");
    const Texture second = test::requireCreated(device.createTexture(desc), "texture");
    const IndexRange range = test::requireCreated(device.reserveViews(3), "views");
    device.writeView(range, 1, first, {});
    CHECK(viewEntry(device, range.base + 1) == nativeOf(device, first)->gpuResourceID()._impl);
    CHECK(viewEntry(device, range.base) == 0);
    device.writeView(range, 1, second, {});
    CHECK(viewEntry(device, range.base + 1) == nativeOf(device, second)->gpuResourceID()._impl);
    // The replaced view waits for frame 1, which retires when frame 3 begins.
    CHECK(g_retired.views.empty());
    runFrames(device, 2);
    CHECK(g_retired.views.empty());
    runFrames(device, 1);
    REQUIRE(g_retired.views.size() == 1);
    // A whole-texture view is the texture itself, retained.
    CHECK(g_retired.views[0] == nativeOf(device, first));
    device.destroy(first);
    device.release(range);
    runFrames(device, 3);
    REQUIRE(g_retired.views.size() == 2);
    CHECK(g_retired.views[1] == nativeOf(device, second));
    destroyDevice(device);
    releaseRetired();
}

TEST_CASE("a sampler stores its resource ID in the sampler table and honours compare and anisotropy", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    spyOnRetirement(device);
    const SamplerDesc desc{
        .filter = SamplerFilter::Linear,
        .mipFilter = SamplerFilter::Linear,
        .address = SamplerAddress::MirrorRepeat,
        .maxAnisotropy = 8,
        .compareEnable = true,
        .compare = CompareOp::GreaterOrEqual,
        .label = "test.shadow",
    };
    {
        const metal4::AutoreleasePool pool;
        MTL::SamplerDescriptor* descriptor = metal4::samplerDescriptor(desc, "test.shadow");
        CHECK(descriptor->minFilter() == MTL::SamplerMinMagFilterLinear);
        CHECK(descriptor->magFilter() == MTL::SamplerMinMagFilterLinear);
        CHECK(descriptor->mipFilter() == MTL::SamplerMipFilterLinear);
        CHECK(descriptor->sAddressMode() == MTL::SamplerAddressModeMirrorRepeat);
        CHECK(descriptor->tAddressMode() == MTL::SamplerAddressModeMirrorRepeat);
        CHECK(descriptor->rAddressMode() == MTL::SamplerAddressModeMirrorRepeat);
        CHECK(descriptor->maxAnisotropy() == 8);
        CHECK(descriptor->compareFunction() == MTL::CompareFunctionGreaterEqual);
        CHECK(descriptor->supportArgumentBuffers());
        CHECK(metal4::toStdString(descriptor->label()) == "test.shadow");
        descriptor->release();
        MTL::SamplerDescriptor* plain =
            metal4::samplerDescriptor({ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge }, "x");
        CHECK(plain->minFilter() == MTL::SamplerMinMagFilterNearest);
        CHECK(plain->mipFilter() == MTL::SamplerMipFilterNearest);
        CHECK(plain->sAddressMode() == MTL::SamplerAddressModeClampToEdge);
        CHECK(plain->maxAnisotropy() == 1);
        CHECK(plain->compareFunction() == MTL::CompareFunctionNever);
        plain->release();
    }
    const SamplerIndex sampler = test::requireCreated(device.createSampler(desc), "sampler");
    const uint64_t entry = samplerEntry(device, std::to_underlying(sampler));
    CHECK(entry != 0);
    const IndexRange range = test::requireCreated(device.reserveSamplers(2), "samplers");
    device.writeSampler(range, 1, {});
    const uint64_t written = samplerEntry(device, range.base + 1);
    CHECK(written != 0);
    CHECK(written != entry);
    device.destroy(sampler);
    device.release(range);
    runFrames(device, core::coreOf(device).framesInFlight() + 1);
    REQUIRE(g_retired.samplers.size() == 2);
    CHECK(g_retired.samplers[0]->gpuResourceID()._impl == entry);
    CHECK(g_retired.samplers[1]->gpuResourceID()._impl == written);
    destroyDevice(device);
    releaseRetired();
}

TEST_CASE("a sampler with only a filter, mip filter and address keeps the original descriptor defaults", "[metal4]")
{
    const metal4::AutoreleasePool pool;
    const SamplerDesc desc{ .filter = SamplerFilter::Nearest, .mipFilter = SamplerFilter::Nearest, .address = SamplerAddress::ClampToEdge };
    MTL::SamplerDescriptor* descriptor = metal4::samplerDescriptor(desc, "test.sampler.defaults");
    MTL::SamplerDescriptor* defaults = MTL::SamplerDescriptor::alloc()->init();
    CHECK(descriptor->minFilter() == MTL::SamplerMinMagFilterNearest);
    CHECK(descriptor->magFilter() == descriptor->minFilter());
    CHECK(descriptor->mipFilter() == MTL::SamplerMipFilterNearest);
    CHECK(descriptor->sAddressMode() == MTL::SamplerAddressModeClampToEdge);
    CHECK(descriptor->tAddressMode() == descriptor->sAddressMode());
    CHECK(descriptor->rAddressMode() == descriptor->sAddressMode());
    CHECK(descriptor->lodMinClamp() == 0.0f);
    CHECK(descriptor->lodMaxClamp() == std::numeric_limits<float>::max());
    CHECK(descriptor->borderColor() == defaults->borderColor());
    defaults->release();
    descriptor->release();
}

TEST_CASE("a sampler can set magnification and the second and third address modes independently", "[metal4]")
{
    const metal4::AutoreleasePool pool;
    const SamplerDesc desc{
        .filter = SamplerFilter::Linear,
        .address = SamplerAddress::Repeat,
        .magFilter = SamplerFilter::Nearest,
        .addressV = SamplerAddress::ClampToEdge,
        .addressW = SamplerAddress::MirrorRepeat,
    };
    MTL::SamplerDescriptor* descriptor = metal4::samplerDescriptor(desc, "test.sampler.filters-and-axes");
    CHECK(descriptor->minFilter() == MTL::SamplerMinMagFilterLinear);
    CHECK(descriptor->magFilter() == MTL::SamplerMinMagFilterNearest);
    CHECK(descriptor->sAddressMode() == MTL::SamplerAddressModeRepeat);
    CHECK(descriptor->tAddressMode() == MTL::SamplerAddressModeClampToEdge);
    CHECK(descriptor->rAddressMode() == MTL::SamplerAddressModeMirrorRepeat);
    descriptor->release();
}

TEST_CASE("a sampler maps its lod clamps and leaves the upper lod unclamped from 1000", "[metal4]")
{
    const metal4::AutoreleasePool pool;
    SamplerDesc desc{ .minLod = 1.0f, .maxLod = 3.0f };
    MTL::SamplerDescriptor* descriptor = metal4::samplerDescriptor(desc, "test.sampler.lod");
    CHECK(descriptor->lodMinClamp() == 1.0f);
    CHECK(descriptor->lodMaxClamp() == 3.0f);
    descriptor->release();
    for (const float maxLod : { 1000.0f, 5000.0f })
    {
        CAPTURE(maxLod);
        desc.maxLod = maxLod;
        descriptor = metal4::samplerDescriptor(desc, "test.sampler.lod");
        CHECK(descriptor->lodMaxClamp() == std::numeric_limits<float>::max());
        descriptor->release();
    }
}

TEST_CASE("a sampler uses its border color when the third axis alone clamps to border", "[metal4]")
{
    const metal4::AutoreleasePool pool;
    MTL::SamplerDescriptor* defaults = MTL::SamplerDescriptor::alloc()->init();
    const MTL::SamplerBorderColor defaultBorder = defaults->borderColor();
    defaults->release();
    for (const auto& [border, color] : {
             std::pair{ SamplerBorder::TransparentBlack, MTL::SamplerBorderColorTransparentBlack },
             std::pair{ SamplerBorder::OpaqueBlack, MTL::SamplerBorderColorOpaqueBlack },
             std::pair{ SamplerBorder::OpaqueWhite, MTL::SamplerBorderColorOpaqueWhite },
         })
    {
        CAPTURE(border);
        MTL::SamplerDescriptor* descriptor = metal4::samplerDescriptor({ .addressW = SamplerAddress::ClampToBorder, .border = border }, "test.sampler.border");
        CHECK(descriptor->sAddressMode() == MTL::SamplerAddressModeRepeat);
        CHECK(descriptor->tAddressMode() == MTL::SamplerAddressModeRepeat);
        CHECK(descriptor->rAddressMode() == MTL::SamplerAddressModeClampToBorderColor);
        CHECK(descriptor->borderColor() == color);
        descriptor->release();
        descriptor = metal4::samplerDescriptor({ .border = border }, "test.sampler.border");
        CHECK(descriptor->borderColor() == defaultBorder);
        descriptor->release();
    }
}

TEST_CASE("a device creates a sampler with independent axes, magnification, lod clamps and a border", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const SamplerDesc desc{
        .magFilter = SamplerFilter::Nearest,
        .addressV = SamplerAddress::ClampToEdge,
        .addressW = SamplerAddress::ClampToBorder,
        .minLod = 1.0f,
        .maxLod = 3.0f,
        .border = SamplerBorder::OpaqueWhite,
    };
    const SamplerIndex sampler = test::requireCreated(device.createSampler(desc), "sampler");
    device.destroy(sampler);
    destroyDevice(device);
}

TEST_CASE("placement requirements of a texture are the device's size and alignment for the placed descriptor", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    MTL::Device* native = DeviceImpl::of(device).device;
    const metal4::AutoreleasePool pool;
    for (const TextureDesc& desc : {
             TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 33, 17, 1 }, .mips = 3, .usage = TextureUsage::Sampled },
             TextureDesc{ .type = TextureType::Cube, .format = Format::RGBA16Float, .extent = { 64, 64, 1 }, .layers = 6, .usage = TextureUsage::Sampled },
             TextureDesc{ .format = Format::D32Float, .extent = { 128, 64, 1 }, .samples = 4, .usage = TextureUsage::DepthStencil },
         })
    {
        CAPTURE(static_cast<int>(desc.format));
        const PlacementRequirements requirements = device.placementRequirements(desc);
        MTL::TextureDescriptor* descriptor = metal4::textureDescriptor(desc, true);
        const MTL::SizeAndAlign expected = native->heapTextureSizeAndAlign(descriptor);
        descriptor->release();
        CHECK(requirements.size == expected.size);
        CHECK(requirements.alignment == expected.align);
    }
    destroyDevice(device);
}

TEST_CASE("Metal refuses depth and mobile block formats in 1D and 1D array textures, and depth, ETC2 and EAC in 3D", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Heap heap = test::requireCreated(device.createHeap({ .size = 1u << 16 }), "heap");
    const auto checkRefusal = [&device, heap](const TextureDesc& desc) {
        CAPTURE(desc.format, desc.type, desc.usage);
        const PlacementRequirements requirements = device.placementRequirements(desc);
        CHECK(requirements.size == 0u);
        CHECK(requirements.alignment == 0u);
        for (const Placement placement : { Placement{}, Placement{ .heap = heap } })
        {
            CAPTURE(placement.heap.bits != 0);
            const Result<Texture> texture = device.createTexture(desc, {}, placement);
            REQUIRE_FALSE(texture.has_value());
            CHECK(texture.error().category == ErrorCategory::Unsupported);
        }
    };
    for (const Format format : { Format::D16Unorm,
                                 Format::D32Float,
                                 Format::D32FloatS8,
                                 Format::ETC2RGB8Unorm,
                                 Format::ETC2RGB8Unorm_sRGB,
                                 Format::ETC2RGBA8Unorm,
                                 Format::ETC2RGBA8Unorm_sRGB,
                                 Format::EACR11Unorm,
                                 Format::EACRG11Unorm })
    {
        checkRefusal({ .type = TextureType::Tex1D, .format = format, .extent = { 16, 1, 1 }, .usage = TextureUsage::Sampled });
        checkRefusal({ .type = TextureType::Tex1DArray, .format = format, .extent = { 16, 1, 1 }, .layers = 2, .usage = TextureUsage::Sampled });
        checkRefusal({ .type = TextureType::Tex3D, .format = format, .extent = { 16, 16, 4 }, .usage = TextureUsage::Sampled });
    }
    for (const Format format : { Format::ASTC4x4Unorm,
                                 Format::ASTC4x4Unorm_sRGB,
                                 Format::ASTC5x5Unorm,
                                 Format::ASTC5x5Unorm_sRGB,
                                 Format::ASTC6x6Unorm,
                                 Format::ASTC6x6Unorm_sRGB,
                                 Format::ASTC8x8Unorm,
                                 Format::ASTC8x8Unorm_sRGB })
    {
        checkRefusal({ .type = TextureType::Tex1D, .format = format, .extent = { 16, 1, 1 }, .usage = TextureUsage::Sampled });
        checkRefusal({ .type = TextureType::Tex1DArray, .format = format, .extent = { 16, 1, 1 }, .layers = 2, .usage = TextureUsage::Sampled });
    }
    checkRefusal({ .type = TextureType::Tex1D, .format = Format::D32Float, .extent = { 16, 1, 1 }, .usage = TextureUsage::DepthStencil });
    device.destroy(heap);
    destroyDevice(device);
}

TEST_CASE("Metal refuses a RenderTarget 1D or 1D array texture and names the usage, and still creates one without it", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Heap heap = test::requireCreated(device.createHeap({ .size = 1u << 16 }), "heap");
    const auto describe = [](TextureType type, TextureUsage usage) {
        return TextureDesc{ .type = type,
                            .format = Format::RGBA8Unorm,
                            .extent = { 16, 1, 1 },
                            .layers = type == TextureType::Tex1DArray ? 2u : 1u,
                            .usage = usage,
                            .label = "test.row" };
    };
    for (const TextureType type : { TextureType::Tex1D, TextureType::Tex1DArray })
    {
        for (const TextureUsage usage : { TextureUsage::RenderTarget, TextureUsage::RenderTarget | TextureUsage::Sampled })
        {
            const TextureDesc desc = describe(type, usage);
            CAPTURE(desc.type, desc.usage);
            const PlacementRequirements requirements = device.placementRequirements(desc);
            CHECK(requirements.size == 0u);
            CHECK(requirements.alignment == 0u);
            for (const Placement placement : { Placement{}, Placement{ .heap = heap } })
            {
                CAPTURE(placement.heap.bits != 0);
                const Result<Texture> texture = device.createTexture(desc, {}, placement);
                REQUIRE_FALSE(texture.has_value());
                CHECK(texture.error().category == ErrorCategory::Unsupported);
                CHECK(texture.error().message.find("RenderTarget") != std::string::npos);
                CHECK(texture.error().message.find("RGBA8Unorm") != std::string::npos);
            }
        }
        for (const TextureUsage usage : { TextureUsage::Sampled, TextureUsage::Storage, TextureUsage::Sampled | TextureUsage::Storage })
        {
            const TextureDesc desc = describe(type, usage);
            CAPTURE(desc.type, desc.usage);
            const PlacementRequirements requirements = device.placementRequirements(desc);
            CHECK(requirements.size > 0u);
            CHECK(requirements.alignment > 0u);
            const Result<Texture> texture = device.createTexture(desc);
            REQUIRE(texture.has_value());
            device.destroy(*texture);
        }
    }
    // A 2D texture one texel high is the substitute, and Metal takes it as an attachment.
    const TextureDesc flat{ .type = TextureType::Tex2D,
                            .format = Format::RGBA8Unorm,
                            .extent = { 16, 1, 1 },
                            .usage = TextureUsage::RenderTarget | TextureUsage::Sampled,
                            .label = "test.flat" };
    const PlacementRequirements flatRequirements = device.placementRequirements(flat);
    CHECK(flatRequirements.size > 0u);
    const Result<Texture> flatTexture = device.createTexture(flat);
    REQUIRE(flatTexture.has_value());
    device.destroy(*flatTexture);
    device.destroy(heap);
    destroyDevice(device);
}

TEST_CASE("Metal reports placement requirements and creates ASTC and BC 3D textures", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    for (const Format format : { Format::ASTC4x4Unorm,
                                 Format::ASTC4x4Unorm_sRGB,
                                 Format::ASTC5x5Unorm,
                                 Format::ASTC5x5Unorm_sRGB,
                                 Format::ASTC6x6Unorm,
                                 Format::ASTC6x6Unorm_sRGB,
                                 Format::ASTC8x8Unorm,
                                 Format::ASTC8x8Unorm_sRGB,
                                 Format::BC1Unorm,
                                 Format::BC7Unorm })
    {
        CAPTURE(format);
        if (core::isBcFormat(format) && !device.formatCapabilities(format).sampled)
        {
            continue;
        }
        const core::FormatLayout layout = core::formatLayout(format);
        const TextureDesc desc{
            .type = TextureType::Tex3D, .format = format, .extent = { layout.blockWidth * 2, layout.blockHeight * 2, 4 }, .usage = TextureUsage::Sampled
        };
        const PlacementRequirements requirements = device.placementRequirements(desc);
        CHECK(requirements.size > 0u);
        CHECK(requirements.alignment > 0u);
        const Texture texture = test::requireCreated(device.createTexture(desc), "texture");
        device.destroy(texture);
    }
    destroyDevice(device);
}

TEST_CASE("Metal reports placement requirements and creates a sampled 2D depth texture", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const TextureDesc desc{ .type = TextureType::Tex2D, .format = Format::D32Float, .extent = { 16, 16, 1 }, .usage = TextureUsage::Sampled };
    const PlacementRequirements requirements = device.placementRequirements(desc);
    CHECK(requirements.size > 0u);
    CHECK(requirements.alignment > 0u);
    const Texture texture = test::requireCreated(device.createTexture(desc), "texture");
    device.destroy(texture);
    destroyDevice(device);
}

TEST_CASE("a staged texture counts one staging buffer and one submission, and empty initial data stages nothing", "[metal4]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const TextureDesc desc{ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .mips = 2, .usage = TextureUsage::Sampled };
    std::vector<Subresource> subresources;
    for (uint32_t mip = 0; mip < desc.mips; ++mip)
    {
        subresources.push_back(subresource(desc.format, desc.extent, mip, 120 + mip, 0, 0, false));
    }
    const std::vector<TextureData> data = dataOf(subresources);
    const std::vector<TextureData> empty(desc.mips);
    const Counters start = device.counters();
    (void)test::requireCreated(device.createTexture(desc), "texture");
    const Counters plain = device.counters();
    (void)test::requireCreated(device.createTexture(desc, empty), "texture");
    const Counters undefined = device.counters();
    (void)test::requireCreated(device.createTexture(desc, data), "texture");
    const Counters staged = device.counters();
    CHECK(plain.nativeSubmitCalls == start.nativeSubmitCalls);
    CHECK(undefined.nativeSubmitCalls == plain.nativeSubmitCalls);
    CHECK(undefined.nativeCreateCalls - plain.nativeCreateCalls == plain.nativeCreateCalls - start.nativeCreateCalls);
    CHECK(staged.nativeSubmitCalls == undefined.nativeSubmitCalls + 1);
    CHECK(staged.nativeCreateCalls - undefined.nativeCreateCalls == plain.nativeCreateCalls - start.nativeCreateCalls + 1);
    // The new texture joined the device set, which the staging commit makes resident first; the staging buffer joins and
    // leaves the stager's own set, one commit each.
    CHECK(staged.nativeHostCalls == undefined.nativeHostCalls + 3);
    destroyDevice(device);
}
