//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTextureTests.cpp
/// @brief Tests Vulkan texture mapping helpers without a device and dedicated and placed textures with readback on the GPU.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Memory.h"
#include "Support/Death.h"
#include "Support/MessageScope.h"
#include "Support/RequireCreated.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    class MessageCollection
    {
      public:
        MessageCollection()
            : m_scope(
                  [](MessageSeverity severity, std::string_view, void* user) {
                      if (severity != MessageSeverity::Info)
                      {
                          static_cast<MessageCollection*>(user)->m_count.fetch_add(1, std::memory_order_relaxed);
                      }
                  },
                  this
              )
        {
        }

        size_t count() const
        {
            return m_count.load(std::memory_order_relaxed);
        }

      private:
        std::atomic_size_t m_count{ 0 };
        // Declared last so the scope detaches and waits for in-flight calls before `m_count` is destroyed.
        test::MessageScope m_scope;
    };

    // The public counter sees an image when the pool publishes it. This probe counts and blocks every attempt at dispatch.
    class ImageCreateProbe
    {
      public:
        explicit ImageCreateProbe(Device device) : m_entry(DeviceImpl::of(device).vkd.vkCreateImage), m_native(m_entry)
        {
            s_probe = this;
            m_entry = observe;
        }

        ~ImageCreateProbe()
        {
            m_entry = m_native;
            s_probe = nullptr;
        }

        ImageCreateProbe(const ImageCreateProbe&) = delete;
        ImageCreateProbe& operator=(const ImageCreateProbe&) = delete;

        size_t count() const
        {
            return m_count;
        }

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL observe(VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage*) noexcept
        {
            ++s_probe->m_count;
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }

        static inline thread_local ImageCreateProbe* s_probe = nullptr;
        PFN_vkCreateImage& m_entry;
        PFN_vkCreateImage m_native;
        size_t m_count = 0;
    };

    class SizeOverride
    {
      public:
        SizeOverride(uint64_t& entry, uint64_t value) : m_entry(entry), m_original(std::exchange(entry, value))
        {
        }

        ~SizeOverride()
        {
            m_entry = m_original;
        }

        SizeOverride(const SizeOverride&) = delete;
        SizeOverride& operator=(const SizeOverride&) = delete;

      private:
        uint64_t& m_entry;
        uint64_t m_original;
    };

    // The native queries still decide support and fill the other properties, including alignment and memory types.
    class ImageRequirementsOverride
    {
      public:
        ImageRequirementsOverride(Device device, VkDeviceSize limit, VkDeviceSize size)
            : m_impl(DeviceImpl::of(device)), m_nativeFormatProperties(m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2),
              m_nativeMemoryRequirements(m_impl.vkd.vkGetDeviceImageMemoryRequirements), m_limit(limit), m_size(size)
        {
            s_override = this;
            m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2 = formatProperties;
            m_impl.vkd.vkGetDeviceImageMemoryRequirements = memoryRequirements;
        }

        ~ImageRequirementsOverride()
        {
            m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2 = m_nativeFormatProperties;
            m_impl.vkd.vkGetDeviceImageMemoryRequirements = m_nativeMemoryRequirements;
            s_override = nullptr;
        }

        ImageRequirementsOverride(const ImageRequirementsOverride&) = delete;
        ImageRequirementsOverride& operator=(const ImageRequirementsOverride&) = delete;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        formatProperties(VkPhysicalDevice physical, const VkPhysicalDeviceImageFormatInfo2* info, VkImageFormatProperties2* properties) noexcept
        {
            const VkResult result = s_override->m_nativeFormatProperties(physical, info, properties);
            if (result == VK_SUCCESS)
            {
                properties->imageFormatProperties.maxResourceSize = s_override->m_limit;
            }
            return result;
        }

        static VKAPI_ATTR void VKAPI_CALL
        memoryRequirements(VkDevice device, const VkDeviceImageMemoryRequirements* info, VkMemoryRequirements2* requirements) noexcept
        {
            s_override->m_nativeMemoryRequirements(device, info, requirements);
            requirements->memoryRequirements.size = s_override->m_size;
        }

        static inline thread_local ImageRequirementsOverride* s_override = nullptr;
        DeviceImpl& m_impl;
        PFN_vkGetPhysicalDeviceImageFormatProperties2 m_nativeFormatProperties;
        PFN_vkGetDeviceImageMemoryRequirements m_nativeMemoryRequirements;
        VkDeviceSize m_limit;
        VkDeviceSize m_size;
    };

    constexpr TextureDesc kSampledDepthVolume{
        .type = TextureType::Tex3D,
        .format = Format::D32FloatS8,
        .extent = { 8, 8, 8 },
        .usage = TextureUsage::Sampled,
        .label = "test.refused",
    };

    Device makeDevice()
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    struct TextureTestResources
    {
        TextureTestResources() = default;

        ~TextureTestResources()
        {
            if (placed.bits != 0)
            {
                device.destroy(placed);
            }
            if (dedicated.bits != 0)
            {
                device.destroy(dedicated);
            }
            if (heap.bits != 0)
            {
                device.destroy(heap);
            }
            destroyDevice(device);
        }

        TextureTestResources(const TextureTestResources&) = delete;
        TextureTestResources& operator=(const TextureTestResources&) = delete;

        Device device = makeDevice();
        Heap heap = {};
        Texture dedicated = {};
        Texture placed = {};
    };

    // Some devices accept a sampled 3D D32_SFLOAT_S8_UINT image (the RTX 3080 Ti on driver 621.14 does), so the
    // unarmed hook refuses it at the dispatch entry and forwards other queries.
    class DepthVolumeRefusal
    {
      public:
        struct Query
        {
            size_t count;
            VkImageTiling tiling;
            VkImageUsageFlags usage;
            VkImageCreateFlags flags;
            bool hasNext;
        };

        explicit DepthVolumeRefusal(Device device) : m_impl(DeviceImpl::of(device)), m_native(m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2)
        {
            s_refusal = this;
            m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2 = formatProperties;
        }

        ~DepthVolumeRefusal()
        {
            m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2 = m_native;
            s_refusal = nullptr;
        }

        DepthVolumeRefusal(const DepthVolumeRefusal&) = delete;
        DepthVolumeRefusal& operator=(const DepthVolumeRefusal&) = delete;

        Query takeQuery()
        {
            return std::exchange(m_query, Query{});
        }

        void armExitOnQuery()
        {
            m_exitOnQuery = true;
        }

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        formatProperties(VkPhysicalDevice physical, const VkPhysicalDeviceImageFormatInfo2* info, VkImageFormatProperties2* properties) noexcept
        {
            if (s_refusal->m_exitOnQuery)
            {
                std::_Exit(0);
            }
            if (info->format == VK_FORMAT_D32_SFLOAT_S8_UINT && info->type == VK_IMAGE_TYPE_3D)
            {
                s_refusal->m_query = Query{
                    .count = s_refusal->m_query.count + 1,
                    .tiling = info->tiling,
                    .usage = info->usage,
                    .flags = info->flags,
                    .hasNext = info->pNext != nullptr,
                };
                properties->imageFormatProperties = {};
                return VK_ERROR_FORMAT_NOT_SUPPORTED;
            }
            return s_refusal->m_native(physical, info, properties);
        }

        static inline thread_local DepthVolumeRefusal* s_refusal = nullptr;
        DeviceImpl& m_impl;
        PFN_vkGetPhysicalDeviceImageFormatProperties2 m_native;
        Query m_query{};
        bool m_exitOnQuery = false;
    };

    const vulkan::NativeTexture& nativeTexture(Device device, Texture texture)
    {
        const vulkan::NativeTexture* payload = vulkan::texturePayload(DeviceImpl::of(device).core, texture);
        REQUIRE(payload != nullptr);
        return *payload;
    }

    std::vector<std::byte> pattern(uint64_t size, uint32_t seed)
    {
        std::vector<std::byte> bytes(size);
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            bytes[i] = static_cast<std::byte>((i * 29 + seed * 13 + 3) & 0xFF);
        }
        return bytes;
    }

    uint64_t alignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) / alignment * alignment;
    }

    // Reads every mip and layer of an RGBA8Unorm texture back into Readback buffers through copyTextureToBuffer.
    std::vector<std::vector<std::byte>> readBackMips(Device device, Texture texture, const TextureDesc& desc)
    {
        const Fence fence = test::requireCreated(device.createFence(0, "test.readback"), "readback fence");
        device.beginFrame();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.readback");
        const std::array<TextureBarrier, 1> toCopySrc{ TextureBarrier{ .texture = texture,
                                                                       .srcStage = Stage::FragmentShader | Stage::ComputeShader,
                                                                       .srcAccess = Access::ShaderRead,
                                                                       .dstStage = Stage::Copy,
                                                                       .dstAccess = Access::CopyRead,
                                                                       .oldLayout = Layout::ShaderRead,
                                                                       .newLayout = Layout::CopySrc } };
        list.barrier({}, {}, toCopySrc);

        struct ReadbackEntry
        {
            Buffer buffer;
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t rowPitch = 0;
        };
        std::vector<ReadbackEntry> entries;
        entries.reserve(size_t{ desc.mips } * desc.layers);
        for (uint32_t layer = 0; layer < desc.layers; ++layer)
        {
            for (uint32_t mip = 0; mip < desc.mips; ++mip)
            {
                const uint32_t width = std::max(desc.extent.width >> mip, 1u);
                const uint32_t height = std::max(desc.extent.height >> mip, 1u);
                const uint32_t rowPitch = static_cast<uint32_t>(alignUp(uint64_t{ width } * 4, 256));
                const Buffer readback = test::requireCreated(
                    device.createBuffer({ .size = uint64_t{ rowPitch } * height, .memory = Memory::Readback, .label = "test.readback" }), "readback buffer"
                );
                list.copyTextureToBuffer(
                    texture,
                    TextureRegion{ .mip = mip, .layer = layer, .layers = 1, .extent = { width, height, 1 } },
                    readback,
                    BufferTextureLayout{ .offset = 0, .rowPitch = rowPitch, .rowsPerImage = 0 }
                );
                entries.push_back(ReadbackEntry{ readback, width, height, rowPitch });
            }
        }
        list.end();
        const std::array<CommandList, 1> lists{ list };
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        device.queue(QueueType::Graphics).submit(lists, {}, signal);
        REQUIRE(device.wait(signal[0], UINT64_MAX));
        device.endFrame();

        std::vector<std::vector<std::byte>> results;
        results.reserve(entries.size());
        for (const ReadbackEntry& entry : entries)
        {
            const std::byte* mapped = device.cpuPointer(entry.buffer);
            REQUIRE(mapped != nullptr);
            const uint64_t tightRow = uint64_t{ entry.width } * 4;
            std::vector<std::byte> tight(tightRow * entry.height);
            for (uint32_t row = 0; row < entry.height; ++row)
            {
                std::memcpy(tight.data() + uint64_t{ row } * tightRow, mapped + uint64_t{ row } * entry.rowPitch, tightRow);
            }
            results.push_back(std::move(tight));
            device.destroy(entry.buffer);
        }
        device.destroy(fence);
        return results;
    }
} // namespace

TEST_CASE("every Layout maps to its chapter 09 VkImageLayout on every device", "[vulkan]")
{
    CHECK(vulkan::imageLayout(Layout::Undefined) == VK_IMAGE_LAYOUT_UNDEFINED);
    CHECK(vulkan::imageLayout(Layout::General) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(vulkan::imageLayout(Layout::ShaderRead) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(vulkan::imageLayout(Layout::ShaderWrite) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(vulkan::imageLayout(Layout::ColorAttachment) == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    CHECK(vulkan::imageLayout(Layout::DepthStencilWrite) == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    CHECK(vulkan::imageLayout(Layout::DepthStencilRead) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(vulkan::imageLayout(Layout::CopySrc) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(vulkan::imageLayout(Layout::CopyDst) == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(vulkan::imageLayout(Layout::Present) == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    CHECK(vulkan::imageLayout(Layout::AttachmentRead) == VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ);
}

TEST_CASE("a placed texture discard with prior writes collects a separate availability barrier for aliased heap bytes", "[vulkan]")
{
    vulkan::NativeTexture dedicated;
    dedicated.image = reinterpret_cast<VkImage>(0x1001);
    dedicated.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    dedicated.placed = false;

    vulkan::NativeTexture placed;
    placed.image = dedicated.image;
    placed.aspect = dedicated.aspect;
    placed.placed = true;

    const TextureBarrier discard{
        .srcStage = Stage::ComputeShader,
        .srcAccess = Access::None,
        .dstStage = Stage::ColorAttachment,
        .dstAccess = Access::ColorAttachmentWrite,
        .oldLayout = Layout::Undefined,
        .newLayout = Layout::ColorAttachment,
    };

    vulkan::ListNative batch;
    auto& aliasing = batch.aliasing;
    auto& images = batch.images;
    vulkan::appendTextureBarrier(discard, dedicated, batch);
    CHECK(aliasing.empty());
    CHECK(batch.globals.empty());
    REQUIRE(images.size() == 1);
    CHECK(images[0].srcAccessMask == VK_ACCESS_2_SHADER_WRITE_BIT);
    CHECK(images[0].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
    CHECK(images[0].newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    aliasing.clear();
    images.clear();
    vulkan::appendTextureBarrier(discard, placed, batch);
    REQUIRE(aliasing.size() == 1);
    CHECK(batch.globals.empty());
    REQUIRE(images.size() == 1);
    CHECK(aliasing[0].srcStageMask == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    CHECK(aliasing[0].srcAccessMask == VK_ACCESS_2_SHADER_WRITE_BIT);
    CHECK(aliasing[0].dstStageMask == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    CHECK(aliasing[0].dstAccessMask == VK_ACCESS_2_NONE);
    CHECK(images[0].srcAccessMask == VK_ACCESS_2_SHADER_WRITE_BIT);
    CHECK(images[0].dstAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    vulkan::appendTextureBarrier(discard, placed, batch);
    CHECK(aliasing.size() == 1);
    CHECK(images.size() == 2);

    aliasing.clear();
    images.clear();
    TextureBarrier discardWithoutWrites = discard;
    discardWithoutWrites.srcStage = Stage::None;
    vulkan::appendTextureBarrier(discardWithoutWrites, placed, batch);
    CHECK(aliasing.empty());
    REQUIRE(images.size() == 1);
    CHECK(images[0].srcAccessMask == VK_ACCESS_2_NONE);

    // Non-discard barriers on placed textures keep the image barrier alone.
    const TextureBarrier transition{
        .srcStage = Stage::ColorAttachment,
        .srcAccess = Access::ColorAttachmentWrite,
        .dstStage = Stage::FragmentShader,
        .dstAccess = Access::ShaderRead,
        .oldLayout = Layout::ColorAttachment,
        .newLayout = Layout::ShaderRead,
    };
    aliasing.clear();
    images.clear();
    vulkan::appendTextureBarrier(transition, placed, batch);
    CHECK(aliasing.empty());
    CHECK(batch.globals.empty());
    REQUIRE(images.size() == 1);
    CHECK(images[0].srcAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
}

TEST_CASE("imageFormatInfo and checkImageFormatProperties reject descriptors past physical-device limits", "[vulkan]")
{
    const TextureDesc base{ .type = TextureType::Cube,
                            .format = Format::RGBA8Unorm,
                            .extent = { 64, 64, 1 },
                            .mips = 4,
                            .layers = 6,
                            .samples = 1,
                            .usage = TextureUsage::Sampled | TextureUsage::RenderTarget };
    vulkan::ImageCreateDesc createDesc = vulkan::imageCreateDesc(base);
    createDesc.link();
    const VkPhysicalDeviceImageFormatInfo2 info = vulkan::imageFormatInfo(createDesc);
    CHECK(info.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2);
    CHECK(info.pNext == &createDesc.formatList);
    CHECK(info.format == createDesc.info.format);
    CHECK(info.type == createDesc.info.imageType);
    CHECK(info.tiling == createDesc.info.tiling);
    CHECK(info.usage == createDesc.info.usage);
    CHECK(info.flags == createDesc.info.flags);

    const VkImageFormatProperties limits{
        .maxExtent = { 1024, 1024, 1 },
        .maxMipLevels = 11,
        .maxArrayLayers = 64,
        .sampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT,
        .maxResourceSize = uint64_t{ 1 } << 30,
    };
    CHECK(vulkan::checkImageFormatProperties(base, limits).has_value());

    auto expectUnsupported = [](const Result<void>& result, std::string_view expectedProperty) {
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().category == ErrorCategory::Unsupported);
        CHECK(result.error().message.find("RGBA8Unorm") != std::string::npos);
        CHECK(result.error().message.find(expectedProperty) != std::string::npos);
    };

    TextureDesc tooWide = base;
    tooWide.extent = { 2048, 2048, 1 };
    expectUnsupported(vulkan::checkImageFormatProperties(tooWide, limits), "maxExtent");

    TextureDesc tooManyMips = base;
    tooManyMips.mips = 12;
    expectUnsupported(vulkan::checkImageFormatProperties(tooManyMips, limits), "maxMipLevels");

    TextureDesc tooManyLayers = base;
    tooManyLayers.type = TextureType::CubeArray;
    tooManyLayers.layers = 72;
    expectUnsupported(vulkan::checkImageFormatProperties(tooManyLayers, limits), "maxArrayLayers");

    TextureDesc badSamples = base;
    badSamples.type = TextureType::Tex2D;
    badSamples.layers = 1;
    badSamples.mips = 1;
    badSamples.samples = 8;
    expectUnsupported(vulkan::checkImageFormatProperties(badSamples, limits), "sampleCounts");
}

TEST_CASE("Vulkan refuses an image whose size exceeds maxResourceSize", "[vulkan]")
{
    const TextureDesc desc{ .type = TextureType::Tex2DArray, .format = Format::RGBA32Float };
    const VkImageFormatProperties properties{ .maxResourceSize = 1024 };
    CHECK(vulkan::checkImageResourceSize(desc, properties.maxResourceSize - 1, properties).has_value());
    CHECK(vulkan::checkImageResourceSize(desc, properties.maxResourceSize, properties).has_value());

    const Result<void> oversized = vulkan::checkImageResourceSize(desc, properties.maxResourceSize + 1, properties);
    REQUIRE_FALSE(oversized.has_value());
    CHECK(oversized.error().category == ErrorCategory::Unsupported);
    CHECK(oversized.error().message.find("maxResourceSize") != std::string::npos);
}

TEST_CASE("VK_EXT_depth_range_unrestricted is enabled when offered and not required by the floor", "[vulkan]")
{
    const auto named = [](const char* name) {
        VkExtensionProperties properties = {};
        std::ranges::copy(std::string_view(name), properties.extensionName);
        return properties;
    };
    std::vector<VkExtensionProperties> extensions = { named(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME),
                                                      named(VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME),
                                                      named(VK_KHR_DEVICE_ADDRESS_COMMANDS_EXTENSION_NAME),
                                                      named(VK_EXT_MESH_SHADER_EXTENSION_NAME),
                                                      named(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) };
    const vulkan::ExtensionSet without = vulkan::extensionSet(extensions);
    CHECK_FALSE(without.depthRangeUnrestricted);
    const std::vector<const char*> withoutEnabled = vulkan::enabledExtensions(without);
    CHECK(std::ranges::none_of(withoutEnabled, [](const char* n) { return std::string_view(n) == VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME; }));

    extensions.push_back(named(VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME));
    const vulkan::ExtensionSet with = vulkan::extensionSet(extensions);
    CHECK(with.depthRangeUnrestricted);
    const std::vector<const char*> withEnabled = vulkan::enabledExtensions(with);
    CHECK(std::ranges::any_of(withEnabled, [](const char* n) { return std::string_view(n) == VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME; }));
}

TEST_CASE("memoryImageCopy zeros unused strides and splitMemoryImageCopies splits unrepresentable row and image strides", "[vulkan]")
{
    constexpr VkDeviceAddress kBase = 0x2000'0000ull;

    // One block row of one image: both stride fields are 0 even when rowPitch exceeds 0x7FFFFFFF.
    const BufferTextureLayout hugePitch{ .offset = 512, .rowPitch = 0x8000'0000u, .rowsPerImage = 0 };
    const TextureRegion oneRow{ .offset = { 0, 0, 0 }, .extent = { 8, 1, 1 } };
    CHECK(vulkan::memoryImageCopySplit(Format::RGBA8Unorm, hugePitch, oneRow) == vulkan::CopySplitKind::None);
    const VkDeviceMemoryImageCopyKHR singleRowCopy = vulkan::memoryImageCopy(kBase, Format::RGBA8Unorm, hugePitch, oneRow, VK_IMAGE_LAYOUT_GENERAL);
    CHECK(singleRowCopy.addressRowLength == 0);
    CHECK(singleRowCopy.addressImageHeight == 0);
    CHECK(singleRowCopy.addressRange.size == 32);

    // One image with multiple rows: addressImageHeight is 0 even with a huge rowsPerImage.
    const BufferTextureLayout hugeImageHeightSingle{ .offset = 0, .rowPitch = 256, .rowsPerImage = 0x4000'0000u };
    const TextureRegion oneImage{ .layers = 1, .extent = { 8, 8, 1 } };
    CHECK(vulkan::memoryImageCopySplit(Format::BC1Unorm, hugeImageHeightSingle, oneImage) == vulkan::CopySplitKind::None);
    const VkDeviceMemoryImageCopyKHR singleImageCopy =
        vulkan::memoryImageCopy(kBase, Format::BC1Unorm, hugeImageHeightSingle, oneImage, VK_IMAGE_LAYOUT_GENERAL);
    CHECK(singleImageCopy.addressRowLength == 128);
    CHECK(singleImageCopy.addressImageHeight == 0);

    // Unrepresentable row stride (> 0x7FFFFFFF bytes) over a 6x6 BC1 mip-edge region (2 block rows) splits per block row.
    const TextureRegion bc1MipEdge{ .mip = 1, .layer = 0, .layers = 1, .offset = { 0, 0, 0 }, .extent = { 6, 6, 1 } };
    CHECK(vulkan::memoryImageCopySplit(Format::BC1Unorm, hugePitch, bc1MipEdge) == vulkan::CopySplitKind::PerRow);
    const std::vector<VkDeviceMemoryImageCopyKHR> rowRegions =
        vulkan::splitMemoryImageCopies(kBase, Format::BC1Unorm, hugePitch, bc1MipEdge, VK_IMAGE_LAYOUT_GENERAL);
    REQUIRE(rowRegions.size() == 2);
    CHECK(rowRegions[0].addressRange.address == kBase + 512);
    CHECK(rowRegions[0].addressRange.size == 16);
    CHECK(rowRegions[0].addressRowLength == 0);
    CHECK(rowRegions[0].addressImageHeight == 0);
    CHECK(rowRegions[0].imageOffset.y == 0);
    CHECK(rowRegions[0].imageExtent.height == 4);
    CHECK(rowRegions[1].addressRange.address == kBase + 512 + 0x8000'0000ull);
    CHECK(rowRegions[1].addressRange.size == 16);
    CHECK(rowRegions[1].addressRowLength == 0);
    CHECK(rowRegions[1].addressImageHeight == 0);
    CHECK(rowRegions[1].imageOffset.y == 4);
    CHECK(rowRegions[1].imageExtent.height == 2);

    // Representable row stride with imageHeight > UINT32_MAX (BC1 rowsPerImage = 0x4000'0000 -> 2^32 texels) across 2 layers splits per image.
    const BufferTextureLayout overflowHeight{ .offset = 1024, .rowPitch = 256, .rowsPerImage = 0x4000'0000u };
    const TextureRegion twoLayers{ .mip = 0, .layer = 1, .layers = 2, .offset = { 0, 0, 0 }, .extent = { 8, 8, 1 } };
    CHECK(vulkan::memoryImageCopySplit(Format::BC1Unorm, overflowHeight, twoLayers) == vulkan::CopySplitKind::PerImage);
    const std::vector<VkDeviceMemoryImageCopyKHR> imageRegions =
        vulkan::splitMemoryImageCopies(kBase, Format::BC1Unorm, overflowHeight, twoLayers, VK_IMAGE_LAYOUT_GENERAL);
    REQUIRE(imageRegions.size() == 2);
    CHECK(imageRegions[0].addressRange.address == kBase + 1024);
    CHECK(imageRegions[0].addressImageHeight == 0);
    CHECK(imageRegions[0].imageSubresource.baseArrayLayer == 1);
    CHECK(imageRegions[0].imageSubresource.layerCount == 1);
    CHECK(imageRegions[1].addressRange.address == kBase + 1024 + uint64_t{ 256 } * 0x4000'0000ull);
    CHECK(imageRegions[1].addressImageHeight == 0);
    CHECK(imageRegions[1].imageSubresource.baseArrayLayer == 2);
    CHECK(imageRegions[1].imageSubresource.layerCount == 1);
}

TEST_CASE("planTextureStagingChunks keeps small textures in one chunk and splits large subresources into bounded chunks", "[vulkan]")
{
    const TextureDesc smallDesc{ .format = Format::RGBA8Unorm, .extent = { 8, 8, 1 }, .mips = 2, .usage = TextureUsage::Sampled };
    const std::vector<std::byte> mip0(8 * 8 * 4);
    const std::vector<std::byte> mip1(4 * 4 * 4);
    const std::array<TextureData, 2> smallInitial{ TextureData{ mip0, 32, 0 }, TextureData{ mip1, 16, 0 } };
    const std::vector<vulkan::StagingChunk> single = vulkan::planTextureStagingChunks(smallDesc, smallInitial, uint64_t{ 64 } << 20);
    REQUIRE(single.size() == 1);
    REQUIRE(single[0].pieces.size() == 2);
    CHECK(single[0].pieces[0].bufferOffset == 0);
    CHECK(single[0].pieces[1].bufferOffset == 256);
    CHECK(single[0].bytes == 320);

    // Force chunking at 96 bytes on a 6x6 BC1 mip-edge texture (2 block rows of 16 bytes each -> fits in 1 chunk) vs 24 bytes (1 block row per chunk).
    const TextureDesc bc1Desc{ .format = Format::BC1Unorm, .extent = { 6, 6, 1 }, .mips = 1, .usage = TextureUsage::Sampled };
    const std::vector<std::byte> bc1Bytes(32);
    const std::array<TextureData, 1> bc1Initial{ TextureData{ bc1Bytes, 16, 0 } };
    const std::vector<vulkan::StagingChunk> splitRows = vulkan::planTextureStagingChunks(bc1Desc, bc1Initial, 24);
    REQUIRE(splitRows.size() == 2);
    CHECK(splitRows[0].bytes == 16);
    CHECK(splitRows[0].pieces[0].imageOffset.y == 0);
    CHECK(splitRows[0].pieces[0].imageExtent.height == 4);
    CHECK(splitRows[1].bytes == 16);
    CHECK(splitRows[1].pieces[0].imageOffset.y == 4);
    CHECK(splitRows[1].pieces[0].imageExtent.height == 2);

    // When a single row exceeds the chunk cap, it gets a chunk of its own sized to that row.
    const std::vector<vulkan::StagingChunk> wideRow = vulkan::planTextureStagingChunks(bc1Desc, bc1Initial, 8);
    REQUIRE(wideRow.size() == 2);
    CHECK(wideRow[0].bytes == 16);
    CHECK(wideRow[1].bytes == 16);
}

TEST_CASE("planBlockCopyScratchGroups splits oversized block-compressed mip-edge copies to fit one arena page", "[vulkan]")
{
    const TextureRegion src{ .mip = 0, .layer = 0, .layers = 1, .offset = { 0, 0, 0 }, .extent = { 16, 12, 1 } };
    const TextureRegion dst{ .mip = 1, .layer = 0, .layers = 1, .offset = { 0, 0, 0 }, .extent = { 14, 10, 1 } };
    // 4 blocks wide x 3 block rows = 12 BC1 blocks = 96 bytes total, 32 bytes per block row.
    const std::vector<vulkan::BlockCopyGroup> oneGroup = vulkan::planBlockCopyScratchGroups(Format::BC1Unorm, src, dst, 1024);
    REQUIRE(oneGroup.size() == 1);
    CHECK(oneGroup[0].bytes == 96);

    // Cap at 64 bytes -> 2 block rows in the first group (64 bytes), 1 block row in the second (32 bytes, clamped to dst height 2).
    const std::vector<vulkan::BlockCopyGroup> split = vulkan::planBlockCopyScratchGroups(Format::BC1Unorm, src, dst, 64);
    REQUIRE(split.size() == 2);
    CHECK(split[0].bytes == 64);
    CHECK(split[0].src.offset.y == 0);
    CHECK(split[0].src.extent.height == 8);
    CHECK(split[0].dst.offset.y == 0);
    CHECK(split[0].dst.extent.height == 8);
    CHECK(split[1].bytes == 32);
    CHECK(split[1].src.offset.y == 8);
    CHECK(split[1].src.extent.height == 4);
    CHECK(split[1].dst.offset.y == 8);
    CHECK(split[1].dst.extent.height == 2);

    const VkBufferImageCopy2 read = vulkan::tightBufferImageCopy(256, VK_IMAGE_ASPECT_COLOR_BIT, split[1].src);
    CHECK(read.sType == VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2);
    CHECK(read.bufferOffset == 256);
    CHECK(read.bufferRowLength == 0);
    CHECK(read.bufferImageHeight == 0);
    CHECK(read.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(read.imageSubresource.mipLevel == 0);
    CHECK(read.imageSubresource.baseArrayLayer == 0);
    CHECK(read.imageSubresource.layerCount == 1);
    CHECK(read.imageOffset.y == 8);
    CHECK(read.imageExtent.width == 16);
    CHECK(read.imageExtent.height == 4);
    CHECK(read.imageExtent.depth == 1);
}

TEST_CASE("Vulkan maps the BC3 to BC7, ASTC, ETC2 and EAC formats to native texel blocks", "[vulkan]")
{
    CHECK(vulkan::nativeFormat(Format::BC3Unorm) == VK_FORMAT_BC3_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC3Unorm_sRGB) == VK_FORMAT_BC3_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC4Unorm) == VK_FORMAT_BC4_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC5Unorm) == VK_FORMAT_BC5_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC6HUfloat) == VK_FORMAT_BC6H_UFLOAT_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC6HFloat) == VK_FORMAT_BC6H_SFLOAT_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC7Unorm) == VK_FORMAT_BC7_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::BC7Unorm_sRGB) == VK_FORMAT_BC7_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC4x4Unorm) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC4x4Unorm_sRGB) == VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC5x5Unorm) == VK_FORMAT_ASTC_5x5_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC5x5Unorm_sRGB) == VK_FORMAT_ASTC_5x5_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC6x6Unorm) == VK_FORMAT_ASTC_6x6_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC6x6Unorm_sRGB) == VK_FORMAT_ASTC_6x6_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC8x8Unorm) == VK_FORMAT_ASTC_8x8_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ASTC8x8Unorm_sRGB) == VK_FORMAT_ASTC_8x8_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ETC2RGB8Unorm) == VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ETC2RGB8Unorm_sRGB) == VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ETC2RGBA8Unorm) == VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::ETC2RGBA8Unorm_sRGB) == VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
    CHECK(vulkan::nativeFormat(Format::EACR11Unorm) == VK_FORMAT_EAC_R11_UNORM_BLOCK);
    CHECK(vulkan::nativeFormat(Format::EACRG11Unorm) == VK_FORMAT_EAC_R11G11_UNORM_BLOCK);
}

TEST_CASE("Vulkan copy helpers compute block-size strides for ASTC 5x5 and 6x6", "[vulkan]")
{
    const TextureRegion src{ .mip = 0, .layer = 0, .layers = 1, .offset = { 0, 0, 0 }, .extent = { 13, 11, 1 } };
    const TextureRegion dst{ .mip = 0, .layer = 0, .layers = 1, .offset = { 0, 0, 0 }, .extent = { 15, 15, 1 } };
    // 13x11 in 5x5 blocks is 3x3 blocks of 16 B = 144 B total, 48 B a block row; 15x15 is also 3x3 blocks.
    const std::vector<vulkan::BlockCopyGroup> five = vulkan::planBlockCopyScratchGroups(Format::ASTC5x5Unorm, src, dst, 64);
    REQUIRE(five.size() == 3);
    CHECK(five[0].src.offset.y == 0);
    CHECK(five[0].src.extent.height == 5);
    CHECK(five[2].src.offset.y == 10);
    CHECK(five[2].src.extent.height == 1);
    CHECK(five[2].dst.extent.height == 5);
    CHECK(five[2].bytes == 48);

    // 13x11 in 6x6 blocks is 3x2 blocks of 16 B; rowPitch 256 -> 16 blocks * 6 texels = 96 texel row length.
    const VkDeviceMemoryImageCopyKHR copy = vulkan::memoryImageCopy(0x1000, Format::ASTC6x6Unorm, { .rowPitch = 256 }, src, VK_IMAGE_LAYOUT_GENERAL);
    CHECK(copy.addressRowLength == 96);
    CHECK(copy.addressRange.size == 256 + 48);
}

TEST_CASE("buffer-to-image address copies require absolute texel-block alignment", "[vulkan]")
{
    CHECK(vulkan::isImageCopyAddressAligned(0x1000 + 512, Format::RGBA32Float));
    CHECK_FALSE(vulkan::isImageCopyAddressAligned(0x1008 + 512, Format::RGBA32Float));
    CHECK(vulkan::isImageCopyAddressAligned(0x1008 + 512, Format::RGBA16Float));
    CHECK(vulkan::isImageCopyAddressAligned(0x1002, Format::R16Unorm));
    CHECK_FALSE(vulkan::isImageCopyAddressAligned(0x1002, Format::D16Unorm));
    CHECK(vulkan::isImageCopyAddressAligned(0x1004, Format::D16Unorm));
}

TEST_CASE("the stager retains the failed upload's resources until teardown drains them", "[vulkan]")
{
    const auto image = reinterpret_cast<VkImage>(uintptr_t{ 1 });
    const auto buffer = reinterpret_cast<VkBuffer>(uintptr_t{ 2 });
    const auto memory = reinterpret_cast<VkDeviceMemory>(uintptr_t{ 3 });
    vulkan::StagerResources retained;
    retained.retain({ .image = image }, { .buffer = buffer, .memory = { .memory = memory }, .ownsMemory = true });
    CHECK(retained.objects[0].image == image);
    CHECK(retained.objects[1].buffer == buffer);
    const auto drained = retained.take();
    CHECK(drained[0].image == image);
    CHECK(drained[1].buffer == buffer);
    CHECK(drained[1].memory.memory == memory);
    CHECK(drained[1].ownsMemory);
    CHECK(retained.objects[0].image == VK_NULL_HANDLE);
    CHECK(retained.objects[1].buffer == VK_NULL_HANDLE);
}

TEST_CASE("handleStagerWaitResult retains resources only when the upload queue fallback also fails", "[vulkan]")
{
    struct IdleProbe
    {
        VkResult result = VK_SUCCESS;
        uint32_t calls = 0;
    };
    const auto idleCallback = [](void* context) -> VkResult {
        auto* probe = static_cast<IdleProbe*>(context);
        ++probe->calls;
        return probe->result;
    };

    IdleProbe probe;
    const vulkan::StagerWaitOutcome ok = vulkan::handleStagerWaitResult(VK_SUCCESS, "Device::createTexture", idleCallback, &probe);
    CHECK(ok.result.has_value());
    CHECK(ok.safeToFree);
    CHECK(probe.calls == 0);

    const vulkan::StagerWaitOutcome lost = vulkan::handleStagerWaitResult(VK_ERROR_DEVICE_LOST, "Device::createTexture", idleCallback, &probe);
    REQUIRE_FALSE(lost.result.has_value());
    CHECK(lost.result.error().category == ErrorCategory::DriverFailure);
    CHECK(lost.result.error().message.find("VK_ERROR_DEVICE_LOST") != std::string::npos);
    CHECK(lost.safeToFree);
    CHECK(probe.calls == 0);

    probe = { VK_SUCCESS, 0 };
    const vulkan::StagerWaitOutcome idled = vulkan::handleStagerWaitResult(VK_ERROR_OUT_OF_HOST_MEMORY, "Device::createBuffer", idleCallback, &probe);
    REQUIRE_FALSE(idled.result.has_value());
    CHECK(idled.result.error().category == ErrorCategory::OutOfMemory);
    CHECK(idled.safeToFree);
    CHECK(probe.calls == 1);

    probe = { VK_ERROR_DEVICE_LOST, 0 };
    const vulkan::StagerWaitOutcome idleLost = vulkan::handleStagerWaitResult(VK_ERROR_OUT_OF_HOST_MEMORY, "Device::createBuffer", idleCallback, &probe);
    REQUIRE_FALSE(idleLost.result.has_value());
    CHECK(idleLost.safeToFree);
    CHECK(probe.calls == 1);

    uint32_t errorLogs = 0;
    vulkan::StagerWaitOutcome retained;
    {
        const test::MessageScope scope(
            [](MessageSeverity severity, std::string_view message, void* user) noexcept {
                if (severity == MessageSeverity::Error && message.find("vkQueueWaitIdle failed") != std::string_view::npos)
                {
                    ++*static_cast<uint32_t*>(user);
                }
            },
            &errorLogs
        );
        probe = { VK_ERROR_UNKNOWN, 0 };
        retained = vulkan::handleStagerWaitResult(VK_ERROR_OUT_OF_HOST_MEMORY, "Device::createTexture", idleCallback, &probe);
    }
    REQUIRE_FALSE(retained.result.has_value());
    CHECK(retained.result.error().category == ErrorCategory::OutOfMemory);
    CHECK_FALSE(retained.safeToFree);
    CHECK(probe.calls == 1);
    CHECK(errorLogs == 1);
}

TEST_CASE("ForceAddressRead nests and clears on destruction", "[vulkan]")
{
    CHECK_FALSE(vulkan::addressReadForced());
    {
        const vulkan::ForceAddressRead outer;
        CHECK(vulkan::addressReadForced());
        {
            const vulkan::ForceAddressRead inner;
            CHECK(vulkan::addressReadForced());
        }
        CHECK(vulkan::addressReadForced());
    }
    CHECK_FALSE(vulkan::addressReadForced());
}

TEST_CASE("ForceBufferUpload nests and clears on destruction", "[vulkan]")
{
    CHECK_FALSE(vulkan::bufferUploadForced());
    {
        const vulkan::ForceBufferUpload outer;
        CHECK(vulkan::bufferUploadForced());
        {
            const vulkan::ForceBufferUpload inner;
            CHECK(vulkan::bufferUploadForced());
        }
        CHECK(vulkan::bufferUploadForced());
    }
    CHECK_FALSE(vulkan::bufferUploadForced());
}

TEST_CASE("imageAspect returns color, depth, and depth-stencil aspect masks for each format class", "[vulkan]")
{
    CHECK(vulkan::imageAspect(Format::RGBA8Unorm) == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(vulkan::imageAspect(Format::RGBA16Float) == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(vulkan::imageAspect(Format::BC1Unorm) == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(vulkan::imageAspect(Format::RGBA32Uint) == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(vulkan::imageAspect(Format::RGB9E5Float) == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(vulkan::imageAspect(Format::D32Float) == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(vulkan::imageAspect(Format::D16Unorm) == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(vulkan::imageAspect(Format::D32FloatS8) == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));
}

TEST_CASE("imageCreateDesc maps TextureDesc types, usages, samples and mutable sRGB format lists", "[vulkan]")
{
    const vulkan::ImageCreateDesc rgba = vulkan::imageCreateDesc(
        TextureDesc{ .type = TextureType::Cube,
                     .format = Format::RGBA8Unorm,
                     .extent = { 16, 16, 1 },
                     .mips = 3,
                     .layers = 6,
                     .samples = 1,
                     .usage = TextureUsage::Sampled | TextureUsage::RenderTarget }
    );
    CHECK(rgba.info.imageType == VK_IMAGE_TYPE_2D);
    CHECK(rgba.info.format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(rgba.info.extent.width == 16);
    CHECK(rgba.info.extent.height == 16);
    CHECK(rgba.info.extent.depth == 1);
    CHECK(rgba.info.mipLevels == 3);
    CHECK(rgba.info.arrayLayers == 6);
    CHECK(rgba.info.samples == VK_SAMPLE_COUNT_1_BIT);
    CHECK(rgba.info.tiling == VK_IMAGE_TILING_OPTIMAL);
    CHECK(rgba.info.sharingMode == VK_SHARING_MODE_EXCLUSIVE);
    CHECK(rgba.info.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED);
    CHECK((rgba.info.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) != 0);
    CHECK((rgba.info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0);
    CHECK(rgba.hasFormatList);
    CHECK(rgba.viewFormats[0] == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(rgba.viewFormats[1] == VK_FORMAT_R8G8B8A8_SRGB);
    CHECK(
        rgba.info.usage ==
        (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
    );

    const vulkan::ImageCreateDesc depth = vulkan::imageCreateDesc(
        TextureDesc{ .type = TextureType::Tex2D,
                     .format = Format::D32FloatS8,
                     .extent = { 32, 32, 1 },
                     .mips = 1,
                     .layers = 1,
                     .samples = 4,
                     .usage = TextureUsage::DepthStencil }
    );
    CHECK(depth.info.format == VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK(depth.info.samples == VK_SAMPLE_COUNT_4_BIT);
    CHECK((depth.info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0);
    CHECK_FALSE(depth.hasFormatList);
    CHECK(depth.info.usage == (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));

    const vulkan::ImageCreateDesc volume =
        vulkan::imageCreateDesc(TextureDesc{ .type = TextureType::Tex3D, .format = Format::R16Float, .extent = { 8, 8, 4 }, .usage = TextureUsage::Storage });
    CHECK(volume.info.imageType == VK_IMAGE_TYPE_3D);
    CHECK(volume.info.extent.depth == 4);
    CHECK(volume.info.usage == (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));

    const vulkan::ImageCreateDesc localRead = vulkan::imageCreateDesc(
        TextureDesc{ .type = TextureType::Tex2D,
                     .format = Format::RGBA8Unorm,
                     .extent = { 16, 16, 1 },
                     .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead }
    );
    CHECK(
        localRead.info.usage ==
        (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
    );
}

TEST_CASE("imageCreateDesc drops transfers and mutable sRGB lists for Transient textures", "[vulkan]")
{
    const TextureDesc colorDesc{
        .type = TextureType::Tex2D,
        .format = Format::RGBA8Unorm,
        .extent = { 16, 16, 1 },
        .usage = TextureUsage::RenderTarget | TextureUsage::Transient,
    };
    vulkan::ImageCreateDesc color = vulkan::imageCreateDesc(colorDesc);
    color.link();
    CHECK(color.info.flags == 0u);
    CHECK_FALSE(color.hasFormatList);
    CHECK(color.info.pNext == nullptr);
    CHECK(color.info.usage == (VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    const VkPhysicalDeviceImageFormatInfo2 colorInfo = vulkan::imageFormatInfo(color);
    CHECK(colorInfo.usage == color.info.usage);
    CHECK(colorInfo.flags == 0u);
    CHECK(colorInfo.pNext == nullptr);

    const vulkan::ImageCreateDesc depth = vulkan::imageCreateDesc(
        TextureDesc{ .type = TextureType::Tex2D,
                     .format = Format::D32FloatS8,
                     .extent = { 16, 16, 1 },
                     .samples = 4,
                     .usage = TextureUsage::DepthStencil | TextureUsage::Transient }
    );
    CHECK(depth.info.flags == 0u);
    CHECK_FALSE(depth.hasFormatList);
    CHECK(depth.info.samples == VK_SAMPLE_COUNT_4_BIT);
    CHECK(depth.info.usage == (VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT));

    const vulkan::ImageCreateDesc localRead = vulkan::imageCreateDesc(
        TextureDesc{ .type = TextureType::Tex2D,
                     .format = Format::RGBA16Float,
                     .extent = { 16, 16, 1 },
                     .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead | TextureUsage::Transient }
    );
    CHECK(localRead.info.flags == 0u);
    CHECK_FALSE(localRead.hasFormatList);
    CHECK(localRead.info.usage == (VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT));
}

TEST_CASE("imageCreateDesc sets MUTABLE_FORMAT and a format list only for Sampled or Storage textures with an sRGB partner", "[vulkan]")
{
    const auto checkMutable = [](Format format, TextureUsage usage, VkFormat self, VkFormat partner) {
        CAPTURE(static_cast<uint32_t>(format), static_cast<uint32_t>(usage));
        vulkan::ImageCreateDesc desc = vulkan::imageCreateDesc(TextureDesc{ .format = format, .extent = { 16, 16, 1 }, .usage = usage });
        desc.link();
        CHECK((desc.info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0);
        CHECK(desc.hasFormatList);
        CHECK(desc.viewFormats[0] == self);
        CHECK(desc.viewFormats[1] == partner);
        CHECK(desc.formatList.viewFormatCount == 2u);
        CHECK(desc.formatList.pViewFormats == desc.viewFormats.data());
        CHECK(desc.info.pNext == &desc.formatList);
        const VkPhysicalDeviceImageFormatInfo2 info = vulkan::imageFormatInfo(desc);
        CHECK((info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0);
        CHECK(info.pNext == &desc.formatList);
    };
    const auto checkImmutable = [](Format format, TextureUsage usage) {
        CAPTURE(static_cast<uint32_t>(format), static_cast<uint32_t>(usage));
        vulkan::ImageCreateDesc desc = vulkan::imageCreateDesc(TextureDesc{ .format = format, .extent = { 16, 16, 1 }, .usage = usage });
        desc.link();
        CHECK((desc.info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0);
        CHECK_FALSE(desc.hasFormatList);
        CHECK(desc.info.pNext == nullptr);
        const VkPhysicalDeviceImageFormatInfo2 info = vulkan::imageFormatInfo(desc);
        CHECK((info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0);
        CHECK(info.pNext == nullptr);
    };

    // RenderTarget only (and with AttachmentRead) cannot have partner-format views.
    checkImmutable(Format::RGBA8Unorm, TextureUsage::RenderTarget);
    checkImmutable(Format::RGBA8Unorm_sRGB, TextureUsage::RenderTarget);
    checkImmutable(Format::RGBA8Unorm, TextureUsage::RenderTarget | TextureUsage::AttachmentRead);

    // Sampled and Storage textures with an sRGB partner keep MUTABLE_FORMAT and the two-format list.
    checkMutable(Format::RGBA8Unorm, TextureUsage::RenderTarget | TextureUsage::Sampled, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB);
    checkMutable(Format::RGBA8Unorm, TextureUsage::Storage, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB);
    checkMutable(Format::RGBA8Unorm, TextureUsage::Sampled, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB);
    checkMutable(Format::RGBA8Unorm_sRGB, TextureUsage::Sampled, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM);
    checkMutable(Format::BC1Unorm, TextureUsage::Sampled, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK);

    // Formats without an sRGB partner stay immutable even when Sampled or Storage.
    checkImmutable(Format::BGRA8Unorm, TextureUsage::Sampled);
    checkImmutable(Format::RGBA16Float, TextureUsage::Sampled);
    checkImmutable(Format::RGBA16Float, TextureUsage::Storage);
    checkImmutable(Format::R8Unorm, TextureUsage::Sampled | TextureUsage::Storage);
    checkImmutable(Format::D32Float, TextureUsage::Sampled);
    checkImmutable(Format::D32FloatS8, TextureUsage::Sampled);
}

TEST_CASE("copyTexture moves bytes unchanged between immutable sRGB and linear RenderTarget-only textures", "[vulkan]")
{
    Device device = makeDevice();
    MessageCollection messages;
    const Texture linear = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm, .extent = { 4, 4, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.copy.linear" }
        ),
        "linear render target"
    );
    const Texture srgb = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm_sRGB, .extent = { 4, 4, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.copy.srgb" }
        ),
        "srgb render target"
    );
    const Texture srgbDst = test::requireCreated(
        device.createTexture(
            TextureDesc{ .format = Format::RGBA8Unorm_sRGB, .extent = { 4, 4, 1 }, .usage = TextureUsage::RenderTarget, .label = "test.copy.srgbDst" }
        ),
        "srgb destination render target"
    );
    constexpr uint32_t kWidth = 4;
    constexpr uint32_t kHeight = 4;
    constexpr uint32_t kRowPitch = 256;
    constexpr uint64_t kBufferBytes = uint64_t{ kRowPitch } * kHeight;
    constexpr std::array<uint8_t, 4> kTexel{ 0x12, 0x34, 0x56, 0x78 };
    constexpr std::array<uint8_t, 4> kOtherTexel{ 0x9A, 0xBC, 0xDE, 0xF0 };
    const auto fillBytes = [](const std::array<uint8_t, 4>& texel) {
        std::vector<std::byte> bytes(kBufferBytes);
        for (uint32_t row = 0; row < kHeight; ++row)
        {
            for (uint32_t x = 0; x < kWidth; ++x)
            {
                std::memcpy(bytes.data() + uint64_t{ row } * kRowPitch + uint64_t{ x } * 4, texel.data(), texel.size());
            }
        }
        return bytes;
    };
    const Buffer upload = test::requireCreated(
        device.createBuffer({ .size = kBufferBytes, .memory = Memory::Upload, .label = "test.copy.upload" }, fillBytes(kTexel)), "upload buffer"
    );
    const Buffer uploadOther = test::requireCreated(
        device.createBuffer({ .size = kBufferBytes, .memory = Memory::Upload, .label = "test.copy.uploadOther" }, fillBytes(kOtherTexel)),
        "sentinel upload buffer"
    );
    const Buffer readback =
        test::requireCreated(device.createBuffer({ .size = kBufferBytes, .memory = Memory::Readback, .label = "test.copy.readback" }), "readback buffer");
    const Buffer readbackRoundTrip = test::requireCreated(
        device.createBuffer({ .size = kBufferBytes, .memory = Memory::Readback, .label = "test.copy.readbackRoundTrip" }), "round-trip readback buffer"
    );
    const Fence fence = test::requireCreated(device.createFence(0, "test.copy.fence"), "copy fence");
    const TextureRegion region{ .mip = 0, .layer = 0, .layers = 1, .extent = { kWidth, kHeight, 1 } };
    const BufferTextureLayout layout{ .offset = 0, .rowPitch = kRowPitch, .rowsPerImage = 0 };

    device.beginFrame();
    CommandList list = device.acquireCommandList(QueueType::Graphics, "test.copy.srgbPair");
    const std::array<TextureBarrier, 3> toCopyDst{
        TextureBarrier{ .texture = srgb,
                        .srcStage = Stage::None,
                        .srcAccess = Access::None,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::CopyDst },
        TextureBarrier{ .texture = linear,
                        .srcStage = Stage::None,
                        .srcAccess = Access::None,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::CopyDst },
        TextureBarrier{ .texture = srgbDst,
                        .srcStage = Stage::None,
                        .srcAccess = Access::None,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::CopyDst },
    };
    list.barrier({}, {}, toCopyDst);
    list.copyBufferToTexture(upload, layout, srgb, region);
    list.copyBufferToTexture(uploadOther, layout, linear, region);
    list.copyBufferToTexture(uploadOther, layout, srgbDst, region);

    const std::array<TextureBarrier, 2> beforeSrgbToLinear{
        TextureBarrier{ .texture = srgb,
                        .srcStage = Stage::Copy,
                        .srcAccess = Access::CopyWrite,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyRead,
                        .oldLayout = Layout::CopyDst,
                        .newLayout = Layout::CopySrc },
        TextureBarrier{ .texture = linear,
                        .srcStage = Stage::Copy,
                        .srcAccess = Access::CopyWrite,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyWrite,
                        .oldLayout = Layout::CopyDst,
                        .newLayout = Layout::CopyDst },
    };
    list.barrier({}, {}, beforeSrgbToLinear);
    list.copyTexture(srgb, region, linear, region);

    const std::array<TextureBarrier, 2> beforeLinearToSrgb{
        TextureBarrier{ .texture = linear,
                        .srcStage = Stage::Copy,
                        .srcAccess = Access::CopyWrite,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyRead,
                        .oldLayout = Layout::CopyDst,
                        .newLayout = Layout::CopySrc },
        TextureBarrier{ .texture = srgbDst,
                        .srcStage = Stage::Copy,
                        .srcAccess = Access::CopyWrite,
                        .dstStage = Stage::Copy,
                        .dstAccess = Access::CopyWrite,
                        .oldLayout = Layout::CopyDst,
                        .newLayout = Layout::CopyDst },
    };
    list.barrier({}, {}, beforeLinearToSrgb);
    list.copyTextureToBuffer(linear, region, readback, layout);
    list.copyTexture(linear, region, srgbDst, region);

    const std::array<TextureBarrier, 1> srgbDstToSrc{ TextureBarrier{ .texture = srgbDst,
                                                                      .srcStage = Stage::Copy,
                                                                      .srcAccess = Access::CopyWrite,
                                                                      .dstStage = Stage::Copy,
                                                                      .dstAccess = Access::CopyRead,
                                                                      .oldLayout = Layout::CopyDst,
                                                                      .newLayout = Layout::CopySrc } };
    list.barrier({}, {}, srgbDstToSrc);
    list.copyTextureToBuffer(srgbDst, region, readbackRoundTrip, layout);
    list.end();

    const std::array<CommandList, 1> lists{ list };
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    device.queue(QueueType::Graphics).submit(lists, {}, signal);
    REQUIRE(device.wait(signal[0], UINT64_MAX));
    device.endFrame();

    const auto checkBytes = [&](Buffer buffer) {
        const std::byte* mapped = device.cpuPointer(buffer);
        REQUIRE(mapped != nullptr);
        for (uint32_t row = 0; row < kHeight; ++row)
        {
            for (uint32_t x = 0; x < kWidth; ++x)
            {
                CAPTURE(row, x);
                CHECK(std::memcmp(mapped + uint64_t{ row } * kRowPitch + uint64_t{ x } * 4, kTexel.data(), kTexel.size()) == 0);
            }
        }
    };
    checkBytes(readback);
    checkBytes(readbackRoundTrip);

    device.destroy(fence);
    device.destroy(readbackRoundTrip);
    device.destroy(readback);
    device.destroy(uploadOther);
    device.destroy(upload);
    device.destroy(srgbDst);
    device.destroy(srgb);
    device.destroy(linear);
    destroyDevice(device);
    CHECK(messages.count() == 0u);
}

TEST_CASE("a barrier from Undefined after a pass widens write access for color, depth and AttachmentRead without aliasing barriers", "[vulkan]")
{
    vulkan::NativeTexture image;
    image.image = reinterpret_cast<VkImage>(0x2002);
    image.placed = false;

    vulkan::ListNative batch;
    image.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    vulkan::appendTextureBarrier(
        TextureBarrier{ .srcStage = Stage::ColorAttachment,
                        .srcAccess = Access::None,
                        .dstStage = Stage::ColorAttachment,
                        .dstAccess = Access::ColorAttachmentWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::ColorAttachment },
        image,
        batch
    );
    CHECK(batch.aliasing.empty());
    REQUIRE(batch.images.size() == 1);
    CHECK(batch.images[0].srcStageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    CHECK(batch.images[0].srcAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    CHECK(batch.images[0].dstStageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    CHECK(batch.images[0].dstAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    CHECK(batch.images[0].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
    CHECK(batch.images[0].newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    batch.images.clear();
    image.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    vulkan::appendTextureBarrier(
        TextureBarrier{ .srcStage = Stage::DepthStencil,
                        .srcAccess = Access::None,
                        .dstStage = Stage::DepthStencil,
                        .dstAccess = Access::DepthStencilWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::DepthStencilWrite },
        image,
        batch
    );
    CHECK(batch.aliasing.empty());
    REQUIRE(batch.images.size() == 1);
    CHECK(batch.images[0].srcStageMask == (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT));
    CHECK(batch.images[0].srcAccessMask == VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    CHECK(batch.images[0].subresourceRange.aspectMask == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));

    batch.images.clear();
    image.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    vulkan::appendTextureBarrier(
        TextureBarrier{ .srcStage = Stage::ColorAttachment,
                        .srcAccess = Access::None,
                        .dstStage = Stage::ColorAttachment,
                        .dstAccess = Access::ColorAttachmentWrite,
                        .oldLayout = Layout::Undefined,
                        .newLayout = Layout::AttachmentRead },
        image,
        batch
    );
    CHECK(batch.aliasing.empty());
    REQUIRE(batch.images.size() == 1);
    CHECK(batch.images[0].srcAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    CHECK((batch.images[0].dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) != 0);
    CHECK((batch.images[0].dstAccessMask & VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT) != 0);
    CHECK(batch.images[0].newLayout == VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ);
}

TEST_CASE("memoryImageCopy converts row pitch and rows per image to texels for uncompressed and BC1 formats", "[vulkan]")
{
    constexpr VkDeviceAddress kBase = 0x1000'0000ull;

    // Uncompressed RGBA8Unorm: 4 bytes/texel, rowPitch 256 -> 64 texels, rowsPerImage 6 -> 6 texels, 2 layers.
    const VkDeviceMemoryImageCopyKHR rgba = vulkan::memoryImageCopy(
        kBase,
        Format::RGBA8Unorm,
        BufferTextureLayout{ .offset = 512, .rowPitch = 256, .rowsPerImage = 6 },
        TextureRegion{ .mip = 1, .layer = 2, .layers = 2, .offset = { 3, 4, 0 }, .extent = { 5, 4, 1 } },
        VK_IMAGE_LAYOUT_GENERAL
    );
    CHECK(rgba.sType == VK_STRUCTURE_TYPE_DEVICE_MEMORY_IMAGE_COPY_KHR);
    CHECK(rgba.addressRange.address == kBase + 512);
    // 1 image stride (256 * 6) + 3 row strides (256 * 3) + 5 texels * 4 bytes = 1536 + 768 + 20 = 2324.
    CHECK(rgba.addressRange.size == 2324);
    CHECK(rgba.addressFlags == vulkan::kBufferRangeFlags);
    CHECK(rgba.addressRowLength == 64);
    CHECK(rgba.addressImageHeight == 6);
    CHECK(rgba.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(rgba.imageSubresource.mipLevel == 1);
    CHECK(rgba.imageSubresource.baseArrayLayer == 2);
    CHECK(rgba.imageSubresource.layerCount == 2);
    CHECK(rgba.imageLayout == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(rgba.imageOffset.x == 3);
    CHECK(rgba.imageOffset.y == 4);
    CHECK(rgba.imageOffset.z == 0);
    CHECK(rgba.imageExtent.width == 5);
    CHECK(rgba.imageExtent.height == 4);
    CHECK(rgba.imageExtent.depth == 1);

    // Block-compressed BC1Unorm: 4x4 blocks of 8 bytes. rowPitch 256 -> 32 blocks -> 128 texels;
    // rowsPerImage 3 block rows -> 12 texels; 6x6 mip-edge region is 2x2 blocks.
    const VkDeviceMemoryImageCopyKHR bc1 = vulkan::memoryImageCopy(
        kBase,
        Format::BC1Unorm,
        BufferTextureLayout{ .offset = 1024, .rowPitch = 256, .rowsPerImage = 3 },
        TextureRegion{ .mip = 2, .layer = 0, .layers = 2, .offset = { 0, 0, 0 }, .extent = { 6, 6, 1 } },
        VK_IMAGE_LAYOUT_GENERAL
    );
    CHECK(bc1.addressRange.address == kBase + 1024);
    // 1 image stride (256 * 3) + 1 block-row stride (256) + 2 blocks * 8 bytes = 768 + 256 + 16 = 1040.
    CHECK(bc1.addressRange.size == 1040);
    CHECK(bc1.addressRowLength == 128);
    CHECK(bc1.addressImageHeight == 12);
    CHECK(bc1.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(bc1.imageExtent.width == 6);
    CHECK(bc1.imageExtent.height == 6);

    // rowsPerImage 0 passes 0 to Vulkan (tightly packed to region height) and depth format picks DEPTH aspect.
    const VkDeviceMemoryImageCopyKHR depth = vulkan::memoryImageCopy(
        kBase,
        Format::D32Float,
        BufferTextureLayout{ .offset = 0, .rowPitch = 256, .rowsPerImage = 0 },
        TextureRegion{ .extent = { 4, 4, 1 } },
        VK_IMAGE_LAYOUT_GENERAL
    );
    CHECK(depth.addressRowLength == 64);
    CHECK(depth.addressImageHeight == 0);
    CHECK(depth.addressRange.size == 3 * 256 + 16);
    CHECK(depth.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
}

TEST_CASE("a dedicated Vulkan texture with initial data reads every mip back through copyTextureToBuffer", "[vulkan]")
{
    Device device = makeDevice();
    const TextureDesc desc{ .type = TextureType::Tex2DArray,
                            .format = Format::RGBA8Unorm,
                            .extent = { 16, 8, 1 },
                            .mips = 4,
                            .layers = 2,
                            .usage = TextureUsage::Sampled,
                            .label = "test.dedicated.texture" };
    std::vector<std::vector<std::byte>> expected;
    std::vector<TextureData> initial;
    for (uint32_t layer = 0; layer < desc.layers; ++layer)
    {
        for (uint32_t mip = 0; mip < desc.mips; ++mip)
        {
            const uint32_t width = std::max(desc.extent.width >> mip, 1u);
            const uint32_t height = std::max(desc.extent.height >> mip, 1u);
            const uint64_t rowBytes = uint64_t{ width } * 4;
            expected.push_back(pattern(rowBytes * height, layer * desc.mips + mip + 1));
            initial.push_back(TextureData{ expected.back(), rowBytes, 0 });
        }
    }
    const Counters before = device.counters();
    const Result<Texture> created = device.createTexture(desc, initial);
    REQUIRE(created.has_value());
    CHECK(device.counters().nativeCreateCalls > before.nativeCreateCalls);
    CHECK(nativeTexture(device, *created).ownsMemory);

    const std::vector<std::vector<std::byte>> actual = readBackMips(device, *created, desc);
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
    {
        CAPTURE(i);
        CHECK(actual[i] == expected[i]);
    }
    device.destroy(*created);
    destroyDevice(device);
}

TEST_CASE("a placed Vulkan texture with initial data reads every mip back through copyTextureToBuffer", "[vulkan]")
{
    Device device = makeDevice();
    const TextureDesc desc{ .format = Format::RGBA8Unorm, .extent = { 16, 16, 1 }, .mips = 5, .usage = TextureUsage::Sampled, .label = "test.placed.texture" };
    const PlacementRequirements requirements = device.placementRequirements(desc);
    CHECK(requirements.size > 0);
    CHECK(requirements.alignment > 0);
    const Heap heap = test::requireCreated(
        device.createHeap({ .size = requirements.alignment + requirements.size, .memory = Memory::Gpu, .label = "test.texture.heap" }), "texture heap"
    );

    std::vector<std::vector<std::byte>> expected;
    std::vector<TextureData> initial;
    for (uint32_t mip = 0; mip < desc.mips; ++mip)
    {
        const uint32_t width = std::max(desc.extent.width >> mip, 1u);
        const uint32_t height = std::max(desc.extent.height >> mip, 1u);
        const uint64_t rowBytes = uint64_t{ width } * 4;
        expected.push_back(pattern(rowBytes * height, mip + 20));
        initial.push_back(TextureData{ expected.back(), rowBytes, 0 });
    }
    const Result<Texture> placed = device.createTexture(desc, initial, { .heap = heap, .offset = requirements.alignment });
    REQUIRE(placed.has_value());
    CHECK_FALSE(nativeTexture(device, *placed).ownsMemory);
    CHECK(nativeTexture(device, *placed).memory.offset == requirements.alignment);

    const std::vector<std::vector<std::byte>> actual = readBackMips(device, *placed, desc);
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
    {
        CAPTURE(i);
        CHECK(actual[i] == expected[i]);
    }
    device.destroy(*placed);
    device.destroy(heap);
    destroyDevice(device);
}

TEST_CASE("a texture above maxResourceSize returns no placement and an Unsupported error", "[vulkan]")
{
    TextureTestResources resources;
    Device device = resources.device;
    MessageCollection messages;
    TextureDesc desc{ .type = TextureType::Tex2DArray,
                      .format = Format::RGBA32Float,
                      .extent = { 1, 1, 1 },
                      .mips = 1,
                      .usage = TextureUsage::Sampled,
                      .label = "test.oversized" };
    const DeviceImpl& impl = DeviceImpl::of(device);
    const VkPhysicalDeviceImageFormatInfo2 info{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .format = VK_FORMAT_R32G32B32A32_SFLOAT,
        .type = VK_IMAGE_TYPE_2D,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .flags = 0,
    };
    VkImageFormatProperties2 properties{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
    const VkResult queried = impl.vki.vkGetPhysicalDeviceImageFormatProperties2(impl.physical, &info, &properties);
    if (queried == VK_ERROR_FORMAT_NOT_SUPPORTED)
    {
        SKIP("the Vulkan device does not support sampled RGBA32Float 2D arrays");
    }
    REQUIRE(queried == VK_SUCCESS);

    const VkImageFormatProperties& nativeLimits = properties.imageFormatProperties;
    const Limits& limits = device.capabilities().limits;
    const uint32_t maxWidth = std::min(nativeLimits.maxExtent.width, limits.maxTextureDimension2D);
    const uint32_t maxHeight = std::min(nativeLimits.maxExtent.height, limits.maxTextureDimension2D);
    const uint32_t maxLayers = std::min(nativeLimits.maxArrayLayers, limits.maxTextureLayers);
    const uint32_t edge = std::min(maxWidth, maxHeight);
    const auto layersOverLimit = [&](const Extent3D& extent) {
        // Divide before multiplying by bytes per texel so even the largest uint32_t extents fit the calculation.
        return nativeLimits.maxResourceSize / 16 / (uint64_t{ extent.width } * extent.height) + 1;
    };
    desc.extent = { edge, edge, 1 };
    uint64_t layers = layersOverLimit(desc.extent);
    if (layers > maxLayers)
    {
        desc.extent = { maxWidth, maxHeight, 1 };
        layers = layersOverLimit(desc.extent);
    }
    if (layers > maxLayers)
    {
        SKIP("no sampled RGBA32Float 2D array within the extent and layer limits exceeds maxResourceSize");
    }
    desc.layers = static_cast<uint32_t>(layers);
    CAPTURE(desc.extent.width, desc.extent.height, desc.layers, nativeLimits.maxResourceSize);

    const ImageCreateProbe probe(device);
    const PlacementRequirements none = device.placementRequirements(desc);
    CHECK(probe.count() == 0u);
    const uint64_t beforeDedicated = device.counters().nativeCreateCalls;
    const Result<Texture> dedicated = device.createTexture(desc);
    resources.dedicated = dedicated.value_or(Texture{});
    CHECK(probe.count() == 0u);
    CHECK(device.counters().nativeCreateCalls == beforeDedicated);
    if (dedicated)
    {
        FAIL("the oversized texture was created");
    }
    if (dedicated.error().category != ErrorCategory::Unsupported)
    {
        FAIL("the oversized texture reached native creation: " << dedicated.error().message);
    }
    CHECK(dedicated.error().message.find("maxResourceSize") != std::string::npos);
    CHECK(dedicated.error().message.find(desc.label) != std::string::npos);
    if (none.size != 0 || none.alignment != 0)
    {
        FAIL("placementRequirements returned size " << none.size << " and alignment " << none.alignment << " for the oversized texture");
    }
    CHECK(messages.count() == 0u);
}

TEST_CASE("VU-rojo-heap-0003 a refused texture is placed past the end of its heap", "[vulkan][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-heap-0003", [] {
        TextureTestResources resources;
        Device device = resources.device;
        DepthVolumeRefusal refusal(device);
        const PlacementRequirements none = device.placementRequirements(kSampledDepthVolume);
        REQUIRE(none.size == 0u);
        REQUIRE(none.alignment == 0u);
        const Result<Heap> heap = device.createHeap({ .size = 65536, .memory = Memory::Gpu });
        REQUIRE(heap.has_value());
        resources.heap = *heap;
        // Reaching the native query before the placement check must fail the death test.
        refusal.armExitOnQuery();
        // A backend may round the heap up, so use an aligned offset far past any rounding.
        resources.placed = device.createTexture(kSampledDepthVolume, {}, { resources.heap, 1ull << 40 }).value_or(Texture{});
    });
}

TEST_CASE("a texture type the format cannot have returns no placement and an Unsupported error", "[vulkan]")
{
    constexpr std::string_view kFormatUnsupported = "texture format D32FloatS8 (Tex3D) is not supported for the requested tiling, usage and flags";
    TextureTestResources resources;
    Device device = resources.device;
    MessageCollection messages;
    DepthVolumeRefusal refusal(device);
    const ImageCreateProbe probe(device);
    const auto checkQuery = [&refusal] {
        constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        const auto query = refusal.takeQuery();
        REQUIRE(query.count == 1u);
        CHECK(query.tiling == VK_IMAGE_TILING_OPTIMAL);
        CHECK(query.usage == kUsage);
        CHECK(query.flags == 0u);
        CHECK_FALSE(query.hasNext);
    };

    const PlacementRequirements none = device.placementRequirements(kSampledDepthVolume);
    CHECK(none.size == 0u);
    CHECK(none.alignment == 0u);
    checkQuery();
    TextureDesc labelled = kSampledDepthVolume;
    labelled.label = "test.refused.query";
    const PlacementRequirements labelledNone = device.placementRequirements(labelled);
    CHECK(labelledNone.size == 0u);
    CHECK(labelledNone.alignment == 0u);
    CHECK(probe.count() == 0u);
    checkQuery();

    const Result<Texture> dedicated = device.createTexture(kSampledDepthVolume);
    resources.dedicated = dedicated.value_or(Texture{});
    CHECK(probe.count() == 0u);
    REQUIRE_FALSE(dedicated.has_value());
    CHECK(dedicated.error().category == ErrorCategory::Unsupported);
    CHECK(dedicated.error().message.find(kSampledDepthVolume.label) != std::string::npos);
    CHECK(dedicated.error().message.find(kFormatUnsupported) != std::string::npos);
    checkQuery();

    const TextureDesc supported{ .format = Format::D32Float, .extent = { 8, 8, 1 }, .usage = TextureUsage::DepthStencil };
    const PlacementRequirements heapRequirements = device.placementRequirements(supported);
    CHECK(probe.count() == 0u);
    REQUIRE(heapRequirements.size > 0u);
    const Result<Heap> heap = device.createHeap({ .size = heapRequirements.size, .memory = Memory::Gpu, .label = "test.heap" });
    REQUIRE(heap.has_value());
    resources.heap = *heap;
    const Result<Texture> placed = device.createTexture(kSampledDepthVolume, {}, { .heap = resources.heap });
    resources.placed = placed.value_or(Texture{});
    CHECK(probe.count() == 0u);
    REQUIRE_FALSE(placed.has_value());
    CHECK(placed.error().category == ErrorCategory::Unsupported);
    CHECK(placed.error().message.find(kSampledDepthVolume.label) != std::string::npos);
    CHECK(placed.error().message.find(kFormatUnsupported) != std::string::npos);
    checkQuery();
    CHECK(messages.count() == 0u);
}

TEST_CASE("a texture whose native size alone exceeds maxResourceSize is refused before vkCreateImage", "[vulkan]")
{
    TextureTestResources resources;
    Device device = resources.device;
    constexpr TextureDesc desc{
        .type = TextureType::Tex2D, .format = Format::RGBA32Float, .extent = { 64, 64, 1 }, .mips = 1, .usage = TextureUsage::Sampled, .label = "test.padded"
    };
    constexpr VkDeviceSize kMaxResourceSize = 1ull << 31;
    constexpr VkDeviceSize kOversizedRequirement = kMaxResourceSize + 1;
    constexpr VkDeviceSize packedBytes = uint64_t{ desc.extent.width } * desc.extent.height * 16;
    static_assert(packedBytes < kMaxResourceSize);
    DeviceImpl& impl = DeviceImpl::of(device);
    const uint64_t granularity = impl.floor.properties.core.properties.limits.bufferImageGranularity;

    {
        const ImageCreateProbe probe(device);
        const PlacementRequirements real = device.placementRequirements(desc);
        CHECK(probe.count() == 0u);
        REQUIRE(real.size > 0u);
        REQUIRE(real.size < kMaxResourceSize);
        REQUIRE(real.alignment > 0u);
        const Result<Heap> heap = device.createHeap({ .size = real.size, .memory = Memory::Gpu, .label = "test.heap" });
        REQUIRE(heap.has_value());
        resources.heap = *heap;

        {
            const ImageRequirementsOverride requirementsOverride(device, kMaxResourceSize, kOversizedRequirement);
            const PlacementRequirements none = device.placementRequirements(desc);
            CHECK(none.size == 0u);
            CHECK(none.alignment == 0u);
            CHECK(probe.count() == 0u);

            const uint64_t before = device.counters().nativeCreateCalls;
            const Result<Texture> dedicated = device.createTexture(desc);
            resources.dedicated = dedicated.value_or(Texture{});

            // Make the injected size fit the core's heap bounds so a missed refusal reaches the probe. The probe
            // blocks image creation and the real heap stays sized for the unmodified requirement.
            core::HeapRecord& heapRecord = core::checkedHeap(impl.core, resources.heap);
            const SizeOverride heapSizeOverride(heapRecord.size, alignUp(kOversizedRequirement, granularity));
            const Result<Texture> placed = device.createTexture(desc, {}, { .heap = resources.heap });
            resources.placed = placed.value_or(Texture{});

            CHECK(probe.count() == 0u);
            CHECK(device.counters().nativeCreateCalls == before);
            REQUIRE_FALSE(dedicated.has_value());
            CHECK(dedicated.error().category == ErrorCategory::Unsupported);
            CHECK(dedicated.error().message.find("maxResourceSize") != std::string::npos);
            REQUIRE_FALSE(placed.has_value());
            CHECK(placed.error().category == ErrorCategory::Unsupported);
            CHECK(placed.error().message.find("maxResourceSize") != std::string::npos);
        }
        {
            const ImageRequirementsOverride requirementsOverride(device, kMaxResourceSize, kMaxResourceSize);
            const PlacementRequirements atLimit = device.placementRequirements(desc);
            CHECK(atLimit.size == alignUp(kMaxResourceSize, granularity));
            CHECK(atLimit.alignment == real.alignment);
            CHECK(probe.count() == 0u);
        }
        {
            constexpr VkDeviceSize kUnalignedLimit = kMaxResourceSize + 4 * 1024;
            constexpr VkDeviceSize kGranularity = 64 * 1024;
            const SizeOverride granularityOverride(impl.floor.properties.core.properties.limits.bufferImageGranularity, kGranularity);
            const ImageRequirementsOverride requirementsOverride(device, kUnalignedLimit, kUnalignedLimit);
            const PlacementRequirements rounded = device.placementRequirements(desc);
            CHECK(rounded.size == kMaxResourceSize + kGranularity);
            CHECK(probe.count() == 0u);
        }

        const PlacementRequirements restored = device.placementRequirements(desc);
        CHECK(restored.size == real.size);
        CHECK(restored.alignment == real.alignment);
        CHECK(probe.count() == 0u);
    }

    const Result<Texture> dedicated = device.createTexture(desc);
    REQUIRE(dedicated.has_value());
    resources.dedicated = *dedicated;
    const Result<Texture> placed = device.createTexture(desc, {}, { .heap = resources.heap });
    REQUIRE(placed.has_value());
    resources.placed = *placed;
}
