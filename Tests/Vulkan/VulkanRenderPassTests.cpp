//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanRenderPassTests.cpp
/// @brief Tests Vulkan attachment and draw mappings, and checks their results on a GPU.
//----------------------------------------------------------------------------------------------------------------------

#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"
#include "TestSeams.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    constexpr uint32_t kEdge = 8;
    constexpr Extent3D kExtent{ kEdge, kEdge, 1 };
    constexpr Rect2D kArea{ 0, 0, kEdge, kEdge };
    constexpr Rect2D kLeft{ 0, 0, kEdge / 2, kEdge };
    constexpr Rect2D kRight{ kEdge / 2, 0, kEdge / 2, kEdge };
    constexpr Viewport kViewport{ .width = kEdge, .height = kEdge };
    constexpr ClearColor kClear{ 0.0f, 1.0f, 0.0f, 1.0f };
    constexpr Format kColorFormat = Format::RGBA16Float;
    constexpr std::array<uint16_t, 4> kClearedPixel{ 0, 0x3C00, 0, 0x3C00 };
    constexpr std::array<uint16_t, 4> kDrawnPixel{ 0x3400, 0x3800, 0x3A00, 0x3C00 };

    Texture colorTarget(Device device, uint32_t samples = 1)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = kColorFormat, .extent = kExtent, .samples = samples, .usage = TextureUsage::RenderTarget, .label = "test.color" }
            ),
            "color texture"
        );
    }

    Pipeline solidPipeline(Device device, Format depth = Format::Undefined)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile("DrawOracle");
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(blob, "DrawOracle"), "DrawOracle library");
        constexpr std::array targets{ ColorTarget{ .format = kColorFormat } };
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                                      .fragment = { library, "solidFragmentMain" },
                                      .depthStencil = { .depthTest = depth != Format::Undefined, .depthCompare = CompareOp::Less },
                                      .colors = targets,
                                      .depthFormat = depth,
                                      .label = "test.solid" }
            ),
            "solid pipeline"
        );
    }

    std::vector<std::byte> readColor(test::GpuKit& kit, CommandList list, Texture target)
    {
        test::transition(list, target, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });
        return kit.readTexture(target, TextureRegion{ .extent = kExtent }, kColorFormat);
    }

    template<typename Channel> std::array<Channel, 4> pixelAt(std::span<const std::byte> pixels, uint32_t x, uint32_t y)
    {
        std::array<Channel, 4> pixel;
        const size_t offset = (size_t{ y } * kEdge + x) * sizeof(pixel);
        REQUIRE(pixels.size() >= offset + sizeof(pixel));
        std::memcpy(pixel.data(), pixels.data() + offset, sizeof(pixel));
        return pixel;
    }

    // The two sides of the resolved texels, as sRGB codes: the clear, and what the draw writes.
    constexpr std::array<int, 4> kClearCodes{ 0, 0, 0, 51 };
    constexpr std::array<int, 4> kDrawnCodes{ 137, 188, 225, 153 };
    // The linear values of the drawn color codes, and the drawn alpha.
    constexpr std::array<float, 4> kDrawnColor{ 0.250158285f, 0.502886458f, 0.752942217f, 0.6f };
    // What this case allows a texel half clear and half drawn to store when averaged in linear space: the codes of
    // values within 1/255 of the linear mean (the case's allowance, not a rule of chapter 07), and alpha's mean, 102.
    constexpr std::array<int, 4> kLinearLeast{ 98, 136, 164, 102 };
    constexpr std::array<int, 4> kLinearMost{ 101, 138, 166, 102 };

    bool storesLinearMean(const std::array<uint8_t, 4>& pixel)
    {
        bool stored = true;
        for (size_t channel = 0; channel < 4; ++channel)
        {
            stored = stored && pixel[channel] >= kLinearLeast[channel] && pixel[channel] <= kLinearMost[channel];
        }
        return stored;
    }

    // The nearest code to the mean of the two sides' codes, either one at a tie: (68.5, 94, 112.5, 102).
    bool storesCodeMean(const std::array<uint8_t, 4>& pixel)
    {
        bool stored = true;
        for (size_t channel = 0; channel < 4; ++channel)
        {
            stored = stored && std::abs(2 * pixel[channel] - kClearCodes[channel] - kDrawnCodes[channel]) <= 1;
        }
        return stored;
    }

    // While one lives, records what each color attachment `device` submits to vkCmdBeginRendering chains, and forwards
    // the call.
    class RenderingProbe
    {
      public:
        struct Attachment
        {
            bool resolving = false;
            bool chained = false; // A VkRenderingAttachmentFlagsInfoKHR is in its chain.
            VkRenderingAttachmentFlagsKHR flags = 0;
        };

        explicit RenderingProbe(Device device) : m_entry(DeviceImpl::of(device).vkd.vkCmdBeginRendering), m_native(m_entry)
        {
            s_probe = this;
            m_entry = observe;
        }

        ~RenderingProbe()
        {
            m_entry = m_native;
            s_probe = nullptr;
        }

        RenderingProbe(const RenderingProbe&) = delete;
        RenderingProbe& operator=(const RenderingProbe&) = delete;

        std::vector<Attachment> attachments;

      private:
        static VKAPI_ATTR void VKAPI_CALL observe(VkCommandBuffer commands, const VkRenderingInfo* info)
        {
            for (uint32_t i = 0; i < info->colorAttachmentCount; ++i)
            {
                const VkRenderingAttachmentInfo& attachment = info->pColorAttachments[i];
                Attachment seen{ .resolving = attachment.resolveImageView != VK_NULL_HANDLE };
                for (auto* item = static_cast<const VkBaseInStructure*>(attachment.pNext); item != nullptr; item = item->pNext)
                {
                    if (item->sType == VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_FLAGS_INFO_KHR)
                    {
                        seen.chained = true;
                        seen.flags = reinterpret_cast<const VkRenderingAttachmentFlagsInfoKHR*>(item)->flags;
                    }
                }
                s_probe->attachments.push_back(seen);
            }
            s_probe->m_native(commands, info);
        }

        static inline thread_local RenderingProbe* s_probe = nullptr;
        PFN_vkCmdBeginRendering& m_entry;
        PFN_vkCmdBeginRendering m_native;
    };

    // Resolves a 4x target of `format` cleared to kClearCodes' values and drawn with kDrawnColor from the center of
    // column 3 on, and returns that column's resolved texels, each with two standard sample locations on each side.
    std::vector<std::array<uint8_t, 4>> resolveHalves(test::GpuKit& kit, Format format)
    {
        constexpr uint32_t samples = 4;
        constexpr uint32_t column = kEdge / 2 - 1;
        const auto target = [&](uint32_t count) {
            return test::requireCreated(
                kit.device.createTexture(
                    TextureDesc{ .format = format, .extent = kExtent, .samples = count, .usage = TextureUsage::RenderTarget, .label = "test.halves" }
                ),
                "halves target"
            );
        };
        const Texture multisample = target(samples);
        const Texture resolve = target(1);
        const ShaderLibrary vertexLibrary =
            test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("DrawOracle"), "DrawOracle"), "DrawOracle library");
        const ShaderLibrary fragmentLibrary =
            test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("FormatOracle"), "FormatOracle"), "FormatOracle library");
        const std::array targets{ ColorTarget{ .format = format } };
        const Pipeline pipeline = test::requireCreated(
            kit.device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { vertexLibrary, "fullscreenVertexMain" },
                                      .fragment = { fragmentLibrary, "colorFragmentMain" },
                                      .colors = targets,
                                      .samples = samples,
                                      .label = "test.halves" }
            ),
            "halves pipeline"
        );
        const std::array colors{ ColorAttachment{
            .texture = multisample, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = { 0.0f, 0.0f, 0.0f, 0.2f }, .resolve = resolve } };
        CommandList list = kit.list(QueueType::Graphics, "test.halves");
        test::transition(list, multisample, Layout::Undefined, Layout::ColorAttachment);
        test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
        list.setPipeline(pipeline);
        constexpr float edge = static_cast<float>(column) + 0.5f;
        list.setViewport(Viewport{ .x = edge, .width = static_cast<float>(kEdge) - edge, .height = kEdge });
        list.setScissor(Rect2D{ column, 0, kEdge - column, kEdge });
        list.pushRoot(kDrawnColor);
        list.draw(3);
        list.endRenderPass();
        test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
        kit.run(std::array{ list });
        const std::vector<std::byte> pixels = kit.readTexture(resolve, TextureRegion{ .extent = kExtent }, format);
        std::vector<std::array<uint8_t, 4>> halved;
        for (uint32_t y = 0; y < kEdge; ++y)
        {
            halved.push_back(pixelAt<uint8_t>(pixels, column, y));
        }
        return halved;
    }

    // Records one sRGB and one linear resolve under a probe. The sRGB one chains the flag when `asked` and nothing
    // otherwise, the linear one never anything. Returns the sRGB texels.
    std::vector<std::array<uint8_t, 4>> checkResolveChains(test::GpuKit& kit, bool asked)
    {
        RenderingProbe probe(kit.device);
        std::vector<std::array<uint8_t, 4>> halved = resolveHalves(kit, Format::RGBA8Unorm_sRGB);
        resolveHalves(kit, Format::RGBA8Unorm);
        REQUIRE(probe.attachments.size() == 2);
        CHECK(probe.attachments[0].resolving);
        CHECK(probe.attachments[0].chained == asked);
        const VkRenderingAttachmentFlagsKHR flags = asked ? VK_RENDERING_ATTACHMENT_RESOLVE_ENABLE_TRANSFER_FUNCTION_BIT_KHR : 0;
        CHECK(probe.attachments[0].flags == flags);
        CHECK(probe.attachments[1].resolving);
        CHECK_FALSE(probe.attachments[1].chained);
        return halved;
    }

    // What the physical device reports, queried again here: the backend's decisions play no part in it.
    struct NativeSrgbResolve
    {
        bool maintenance10 = false;
        bool applies = false;
        bool control = false;
    };

    NativeSrgbResolve nativeSrgbResolve(const DeviceImpl& impl)
    {
        const PhysicalDeviceReport report = queryPhysicalDevice(impl.vki, impl.physical);
        const bool enabled = report.query.extensions.maintenance10 && report.query.features.maintenance10.maintenance10 != VK_FALSE;
        return { enabled,
                 enabled && report.query.properties.maintenance10.resolveSrgbFormatAppliesTransferFunction != VK_FALSE,
                 enabled && report.query.properties.maintenance10.resolveSrgbFormatSupportsTransferFunctionControl != VK_FALSE };
    }

} // namespace

TEST_CASE("Vulkan maps every attachment load and store operation", "[vulkan]")
{
    CHECK(loadOpOf(LoadOp::Load) == VK_ATTACHMENT_LOAD_OP_LOAD);
    CHECK(loadOpOf(LoadOp::Clear) == VK_ATTACHMENT_LOAD_OP_CLEAR);
    CHECK(loadOpOf(LoadOp::DontCare) == VK_ATTACHMENT_LOAD_OP_DONT_CARE);
    CHECK(storeOpOf(StoreOp::Store) == VK_ATTACHMENT_STORE_OP_STORE);
    CHECK(storeOpOf(StoreOp::DontCare) == VK_ATTACHMENT_STORE_OP_DONT_CARE);
}

TEST_CASE("Vulkan chooses the clear value member by color format class", "[vulkan]")
{
    constexpr ClearColor color{ 0.25f, 0.5f, 0.75f, 1.0f };
    constexpr ClearColorUint colorUint{ 1, 2, 3, 4 };
    const Format nonInteger = GENERATE(Format::RGBA8Unorm, Format::RGBA16Float);
    const VkClearColorValue floating = colorClearValue(nonInteger, color, colorUint);
    CHECK(floating.float32[0] == color.r);
    CHECK(floating.float32[1] == color.g);
    CHECK(floating.float32[2] == color.b);
    CHECK(floating.float32[3] == color.a);
    const VkClearColorValue integer = colorClearValue(Format::RGBA8Uint, color, colorUint);
    CHECK(integer.uint32[0] == colorUint.r);
    CHECK(integer.uint32[1] == colorUint.g);
    CHECK(integer.uint32[2] == colorUint.b);
    CHECK(integer.uint32[3] == colorUint.a);
}

TEST_CASE("Vulkan maps every direct draw topology and index type", "[vulkan]")
{
    CHECK(topologyOf(PrimitiveTopology::PointList) == VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
    CHECK(topologyOf(PrimitiveTopology::LineList) == VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
    CHECK(topologyOf(PrimitiveTopology::LineStrip) == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
    CHECK(topologyOf(PrimitiveTopology::TriangleList) == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    CHECK(topologyOf(PrimitiveTopology::TriangleStrip) == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
    CHECK(indexTypeOf(IndexType::UInt16) == VK_INDEX_TYPE_UINT16);
    CHECK(indexTypeOf(IndexType::UInt32) == VK_INDEX_TYPE_UINT32);
}

TEST_CASE("Vulkan moves the viewport origin to the bottom and flips its height", "[vulkan]")
{
    const VkViewport viewport = viewportOf(Viewport{ 3, 5, 7, 11, 0.25f, 0.75f });
    CHECK(viewport.x == 3.0f);
    CHECK(viewport.y == 16.0f);
    CHECK(viewport.width == 7.0f);
    CHECK(viewport.height == -11.0f);
    CHECK(viewport.minDepth == 0.25f);
    CHECK(viewport.maxDepth == 0.75f);
}

TEST_CASE("Vulkan attachment views name one mip and one layer with the attachment aspects", "[vulkan]")
{
    const auto [format, type, nativeFormat, nativeType, aspect, expectedUsage] = GENERATE(
        table<Format, TextureType, VkFormat, VkImageViewType, VkImageAspectFlags, VkImageUsageFlags>({
            { Format::RGBA8Unorm,
              TextureType::Tex1DArray,
              VK_FORMAT_R8G8B8A8_UNORM,
              VK_IMAGE_VIEW_TYPE_1D,
              VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT },
            { Format::RGBA8Unorm_sRGB,
              TextureType::Cube,
              VK_FORMAT_R8G8B8A8_SRGB,
              VK_IMAGE_VIEW_TYPE_2D,
              VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT },
            { Format::D32Float,
              TextureType::Tex2D,
              VK_FORMAT_D32_SFLOAT,
              VK_IMAGE_VIEW_TYPE_2D,
              VK_IMAGE_ASPECT_DEPTH_BIT,
              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT },
            { Format::D32FloatS8,
              TextureType::Tex2DArray,
              VK_FORMAT_D32_SFLOAT_S8_UINT,
              VK_IMAGE_VIEW_TYPE_2D,
              VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT },
        })
    );
    const NativeTexture texture{ .format = format, .type = type };
    VkImageViewUsageCreateInfo usage;
    const VkImageViewCreateInfo view = attachmentViewInfo(texture, 2, 3, imageAspect(format), usage);
    CHECK(view.sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    CHECK(view.pNext == &usage);
    CHECK(usage.sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
    CHECK(usage.pNext == nullptr);
    CHECK(usage.usage == expectedUsage);
    CHECK(view.format == nativeFormat);
    CHECK(view.viewType == nativeType);
    CHECK(view.subresourceRange.aspectMask == aspect);
    CHECK(view.subresourceRange.baseMipLevel == 2);
    CHECK(view.subresourceRange.levelCount == 1);
    CHECK(view.subresourceRange.baseArrayLayer == 3);
    CHECK(view.subresourceRange.layerCount == 1);
}

TEST_CASE("a render pass clears a color target and draws a triangle over it", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Texture target = colorTarget(kit.device);
    const Pipeline pipeline = solidPipeline(kit.device);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kClear } };
    CommandList list = kit.list(QueueType::Graphics, "test.triangle");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
    list.setPipeline(pipeline);
    list.setViewport(kViewport);
    list.setScissor(kLeft);
    list.draw(3);
    list.endRenderPass();
    const std::vector<std::byte> pixels = readColor(kit, list, target);
    CHECK(pixelAt<uint16_t>(pixels, 1, 1) == kDrawnPixel);
    CHECK(pixelAt<uint16_t>(pixels, kEdge - 2, 1) == kClearedPixel);
}

TEST_CASE("an indexed draw reads its index buffer from the bound address", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Texture target = colorTarget(kit.device);
    const Pipeline pipeline = solidPipeline(kit.device);
    // The first buffer holds UInt32 indices 0, 1, 2. Its little-endian UInt16 words are 0, 0, 1, 0, 2, 0, so
    // either group of three UInt16 indices is degenerate. The second buffer has a triangle at UInt16 index 3.
    const std::array<uint32_t, 3> sharedIndices{ 0, 1, 2 };
    const std::array<uint16_t, 6> otherIndices{ 0, 0, 0, 0, 1, 2 };
    const Buffer shared = kit.buffer(sizeof(sharedIndices), Memory::Upload, BufferUsage::Index, std::as_bytes(std::span(sharedIndices)));
    const Buffer other = kit.buffer(sizeof(otherIndices), Memory::Upload, BufferUsage::Index, std::as_bytes(std::span(otherIndices)));
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kClear } };
    CommandList list = kit.list(QueueType::Graphics, "test.indexed");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
    list.setPipeline(pipeline);
    list.setViewport(kViewport);
    list.setScissor(kLeft);
    list.drawIndexed(shared, IndexType::UInt32, 3);
    list.setScissor(kRight);
    list.drawIndexed(shared, IndexType::UInt16, 3);
    list.setScissor(Rect2D{ kEdge / 2, kEdge / 2, kEdge / 2, kEdge / 2 });
    list.drawIndexed(other, IndexType::UInt16, 3, 1, 3);
    list.endRenderPass();
    const std::vector<std::byte> pixels = readColor(kit, list, target);
    CHECK(pixelAt<uint16_t>(pixels, 1, 1) == kDrawnPixel);
    CHECK(pixelAt<uint16_t>(pixels, kEdge - 2, 1) == kClearedPixel);
    CHECK(pixelAt<uint16_t>(pixels, kEdge - 2, kEdge - 2) == kDrawnPixel);
}

TEST_CASE("a reacquired list binds its index buffer again", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Pipeline pipeline = solidPipeline(kit.device);
    constexpr std::array<uint16_t, 3> indices{ 0, 1, 2 };
    const Buffer buffer = kit.buffer(sizeof(indices), Memory::Upload, BufferUsage::Index, std::as_bytes(std::span(indices)));
    const auto recordDraw = [&](Texture target) {
        const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kClear } };
        CommandList list = kit.list(QueueType::Graphics, "test.reacquiredIndexBuffer");
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
        list.setPipeline(pipeline);
        list.setViewport(kViewport);
        list.setScissor(kLeft);
        list.drawIndexed(buffer, IndexType::UInt16, 3);
        list.endRenderPass();
        return list;
    };

    const Texture firstTarget = colorTarget(kit.device);
    kit.run(std::array{ recordDraw(firstTarget) });

    // With GpuKit's default two frames in flight, frame 3 reuses frame 1's slot. The pool resets its used count,
    // so the first Graphics list in each frame uses the same pool entry.
    kit.nextFrame();
    kit.nextFrame();
    const Texture target = colorTarget(kit.device);
    CommandList list = recordDraw(target);
    const std::vector<std::byte> pixels = readColor(kit, list, target);
    CHECK(pixelAt<uint16_t>(pixels, 1, 1) == kDrawnPixel);
}

TEST_CASE("a multisample color target resolves into its resolve target at endRenderPass", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    // The RTX 3080 Ti uses Vulkan's standard locations. The Vulkan test can check this limit on the selected device.
    if (!DeviceImpl::of(kit.device).floor.properties.core.properties.limits.standardSampleLocations)
    {
        SKIP("the Vulkan device does not report standard sample locations");
    }
    constexpr uint32_t samples = 4;
    const Texture multisample = colorTarget(kit.device, samples);
    const Texture resolve = colorTarget(kit.device);
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("PullOracle"), "PullOracle"), "PullOracle library");
    constexpr std::array targets{ ColorTarget{ .format = kColorFormat } };
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "pullVertexMain" },
                                  .fragment = { library, "pullFragmentMain" },
                                  .colors = targets,
                                  .samples = samples,
                                  .label = "test.resolve" }
        ),
        "pull pipeline"
    );
    // The diagonal goes through pixels between the fully covered top left and the clear bottom right.
    constexpr std::array positions{
        std::array{ -1.0f, 1.0f, 0.0f, 1.0f },
        std::array{ 1.0f, 1.0f, 0.0f, 1.0f },
        std::array{ -1.0f, -1.0f, 0.0f, 1.0f },
    };
    const std::array colors{ ColorAttachment{
        .texture = multisample, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .resolve = resolve } };
    CommandList list = kit.list(QueueType::Graphics, "test.resolve");
    test::transition(list, multisample, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
    list.setPipeline(pipeline);
    list.setViewport(kViewport);
    list.setScissor(kArea);
    const Addr vertices = list.uploadFrameData(std::as_bytes(std::span(positions)));
    list.pushRoot(vertices);
    list.draw(3);
    list.endRenderPass();
    const std::vector<std::byte> pixels = readColor(kit, list, resolve);
    CHECK(pixelAt<uint16_t>(pixels, 1, 1) == kDrawnPixel);
    CHECK(pixelAt<uint16_t>(pixels, kEdge - 2, kEdge - 2) == kClearedPixel);
    // Two standard sample locations lie on each side of the diagonal. The half-float average is
    // ((0.25, 0.5, 0.75, 1) + (0, 1, 0, 1)) / 2 = (0.125, 0.75, 0.375, 1).
    constexpr std::array<uint16_t, 4> halfCoveredPixel{ 0x3000, 0x3A00, 0x3600, 0x3C00 };
    for (uint32_t x = 0; x < kEdge; ++x)
    {
        const uint32_t y = kEdge - 1 - x;
        CAPTURE(x, y);
        CHECK(pixelAt<uint16_t>(pixels, x, y) == halfCoveredPixel);
    }
}

TEST_CASE("a Vulkan device asks for a linear sRGB resolve only where its properties leave that to the pass", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    const DeviceImpl& impl = DeviceImpl::of(kit.device);
    const NativeSrgbResolve native = nativeSrgbResolve(impl);
    const bool asked = !native.applies && native.control;
    CHECK(impl.forceSrgbResolve == asked);
    CHECK(kit.device.capabilities().linearSrgbResolve == (native.applies || native.control));
    if (!impl.floor.properties.core.properties.limits.standardSampleLocations)
    {
        SKIP("the Vulkan device does not report standard sample locations");
    }
    for (const std::array<uint8_t, 4>& pixel : checkResolveChains(kit, asked))
    {
        CAPTURE(static_cast<int>(pixel[0]), static_cast<int>(pixel[1]), static_cast<int>(pixel[2]), static_cast<int>(pixel[3]));
        CHECK((storesLinearMean(pixel) || (!native.applies && !native.control && storesCodeMean(pixel))));
    }
}

TEST_CASE("a Vulkan device without maintenance10 promises no space for an sRGB resolve", "[vulkan]")
{
    test::requireGpu();
    const HideMaintenance10 hidden;
    test::GpuKit kit;
    const DeviceImpl& impl = DeviceImpl::of(kit.device);
    CHECK_FALSE(impl.floor.extensions.maintenance10);
    CHECK_FALSE(impl.forceSrgbResolve);
    CHECK_FALSE(kit.device.capabilities().linearSrgbResolve);
    if (!impl.floor.properties.core.properties.limits.standardSampleLocations)
    {
        SKIP("the Vulkan device does not report standard sample locations");
    }
    for (const std::array<uint8_t, 4>& pixel : checkResolveChains(kit, false))
    {
        CAPTURE(static_cast<int>(pixel[0]), static_cast<int>(pixel[1]), static_cast<int>(pixel[2]), static_cast<int>(pixel[3]));
        CHECK((storesLinearMean(pixel) || storesCodeMean(pixel)));
    }
}

TEST_CASE("an sRGB resolve asks for linear space where the device's property is taken as false", "[vulkan]")
{
    test::requireGpu();
    const IgnoreSrgbResolveTransfer ignored;
    test::GpuKit kit;
    const DeviceImpl& impl = DeviceImpl::of(kit.device);
    // Eligibility comes from the device, not from the decision under test.
    if (!nativeSrgbResolve(impl).control)
    {
        SKIP("the Vulkan device lets no pass ask for the conversion");
    }
    CHECK(impl.forceSrgbResolve);
    CHECK(kit.device.capabilities().linearSrgbResolve);
    if (!impl.floor.properties.core.properties.limits.standardSampleLocations)
    {
        SKIP("the Vulkan device does not report standard sample locations");
    }
    for (const std::array<uint8_t, 4>& pixel : checkResolveChains(kit, true))
    {
        CAPTURE(static_cast<int>(pixel[0]), static_cast<int>(pixel[1]), static_cast<int>(pixel[2]), static_cast<int>(pixel[3]));
        CHECK(storesLinearMean(pixel));
    }
}

TEST_CASE("a depth attachment clears and stores across two passes", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    constexpr Format depthFormat = Format::D32Float;
    const Texture depth = test::requireCreated(
        kit.device.createTexture(TextureDesc{ .format = depthFormat, .extent = kExtent, .usage = TextureUsage::DepthStencil, .label = "test.depth" }),
        "depth texture"
    );
    const Texture color = colorTarget(kit.device);
    const Pipeline pipeline = solidPipeline(kit.device, depthFormat);
    CommandList list = kit.list(QueueType::Graphics, "test.depthStore");
    test::transition(list, depth, Layout::Undefined, Layout::DepthStencilWrite);
    list.beginRenderPass(RenderPassDesc{ .depth = { .texture = depth, .load = LoadOp::Clear, .clearDepth = 0.25f }, .area = kArea });
    list.endRenderPass();
    test::transition(list, depth, Layout::DepthStencilWrite, Layout::DepthStencilWrite);
    test::transition(list, color, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = color, .load = LoadOp::Clear, .clear = kClear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .depth = { .texture = depth, .load = LoadOp::Load }, .area = kArea });
    list.setPipeline(pipeline);
    list.setViewport(kViewport);
    list.setScissor(kLeft);
    list.draw(3);
    // With the narrower depth range the same triangle passes against the stored 0.25.
    list.setViewport(Viewport{ .width = kEdge, .height = kEdge, .maxDepth = 0.25f });
    list.setScissor(kRight);
    list.draw(3);
    list.endRenderPass();
    const std::vector<std::byte> pixels = readColor(kit, list, color);
    CHECK(pixelAt<uint16_t>(pixels, 1, 1) == kClearedPixel);
    CHECK(pixelAt<uint16_t>(pixels, kEdge - 2, 1) == kDrawnPixel);
}

TEST_CASE("a depth bias applies its slope and its clamp in Vulkan order", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    constexpr Format depthFormat = Format::D32Float;
    const Texture depth = test::requireCreated(
        kit.device.createTexture(TextureDesc{ .format = depthFormat, .extent = kExtent, .usage = TextureUsage::DepthStencil, .label = "test.depthBias" }),
        "depth bias texture"
    );
    const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(test::shaderLibraryFile("PullOracle"), "PullOracle"), "PullOracle library");
    const Pipeline pipeline = test::requireCreated(
        kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "pullVertexMain" },
                                  .raster = { .depthBias = true },
                                  .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Always },
                                  .depthFormat = depthFormat,
                                  .label = "test.depthBias" }
        ),
        "pull pipeline"
    );
    constexpr std::array positions{
        std::array{ -1.0f, 1.0f, 0.25f, 1.0f },
        std::array{ 1.0f, 1.0f, 0.75f, 1.0f },
        std::array{ -1.0f, -1.0f, 0.25f, 1.0f },
    };
    constexpr float slope = 2.0f;
    constexpr float clamp = 1.0f / 32.0f;
    CommandList list = kit.list(QueueType::Graphics, "test.depthBias");
    test::transition(list, depth, Layout::Undefined, Layout::DepthStencilWrite);
    list.beginRenderPass(RenderPassDesc{ .depth = { .texture = depth, .load = LoadOp::Clear }, .area = kArea });
    list.setPipeline(pipeline);
    list.setViewport(kViewport);
    list.setScissor(kArea);
    list.setDepthBias(0.0f, slope, clamp);
    const Addr vertices = list.uploadFrameData(std::as_bytes(std::span(positions)));
    list.pushRoot(vertices);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, depth, Layout::DepthStencilWrite, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<std::byte> bytes = kit.readTexture(depth, TextureRegion{ .offset = { 1, 1, 0 }, .extent = { 1, 1, 1 } }, depthFormat);
    REQUIRE(bytes.size() == sizeof(float));
    float stored = 0.0f;
    std::memcpy(&stored, bytes.data(), sizeof(stored));
    // The slope is 0.5 / 8 = 1/16 per pixel and the centre of pixel (1, 1) has depth 0.25 + 1.5/16.
    // The scaled bias of 2/16 is clamped to 1/32. Swapping the arguments would add 1/512.
    constexpr float expected = 0.25f + 1.5f / 16.0f + clamp;
    // Allow 32 D32Float ULPs at the expected depth for rasterization arithmetic.
    constexpr float tolerance = 0x1p-20f;
    CHECK(std::abs(stored - expected) <= tolerance);
}

TEST_CASE("a render-target texture creates one attachment view per mip and layer at creation", "[vulkan]")
{
    test::requireGpu();
    constexpr uint32_t framesInFlight = 2;
    test::GpuKit kit(framesInFlight);
    const TextureDesc desc{ .type = TextureType::Tex2DArray,
                            .format = kColorFormat,
                            .extent = { 2 * kEdge, 2 * kEdge, 1 },
                            .mips = 2,
                            .layers = 2,
                            .usage = TextureUsage::RenderTarget,
                            .label = "test.attachmentViews" };
    const PlacementRequirements requirements = kit.device.placementRequirements(desc);
    const Heap heap =
        test::requireCreated(kit.device.createHeap({ .size = requirements.size, .memory = Memory::Gpu, .label = "test.attachmentHeap" }), "attachment heap");
    const uint64_t beforeCreation = kit.device.counters().nativeCreateCalls;
    const Texture target = test::requireCreated(kit.device.createTexture(desc, {}, { .heap = heap }), "target texture");
    // The texture pool counts one image, the heap already supplies its memory, and Vulkan counts four image views.
    CHECK(kit.device.counters().nativeCreateCalls == beforeCreation + 1 + 4);

    CommandList list = kit.list(QueueType::Graphics, "test.attachmentViews");
    const uint64_t beforeRecording = kit.device.counters().nativeCreateCalls;
    const auto pass = [&](uint32_t mip, uint32_t layer) {
        test::transition(list, target, Layout::Undefined, Layout::ColorAttachment, SubresourceRange{ mip, 1, layer, 1 });
        const std::array colors{ ColorAttachment{ .texture = target, .mip = mip, .layer = layer, .load = LoadOp::Clear } };
        list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
        list.endRenderPass();
    };
    pass(1, 1);
    pass(0, 0);
    pass(1, 0);
    CHECK(kit.device.counters().nativeCreateCalls == beforeRecording);
    kit.run(std::array{ list });

    const uint64_t beforeRetirement = kit.device.counters().nativeCreateCalls;
    kit.device.destroy(target);
    CHECK(kit.device.counters().nativeCreateCalls == beforeRetirement);
    for (uint32_t frame = 0; frame < framesInFlight; ++frame)
    {
        kit.nextFrame();
    }
    // The core counts one image release, and the Vulkan retire hook counts all four view releases.
    CHECK(kit.device.counters().nativeCreateCalls == beforeRetirement + 1 + 4);
    kit.device.destroy(heap);
}

TEST_CASE("a refused attachment view fails createTexture and releases what it made", "[vulkan]")
{
    test::requireGpu();
    test::GpuKit kit;
    const TextureDesc desc{ .type = TextureType::Tex2DArray,
                            .format = kColorFormat,
                            .extent = { 2 * kEdge, 2 * kEdge, 1 },
                            .mips = 2,
                            .layers = 2,
                            .usage = TextureUsage::RenderTarget,
                            .label = "test.refusedAttachmentView" };
    const PlacementRequirements requirements = kit.device.placementRequirements(desc);
    const Heap heap =
        test::requireCreated(kit.device.createHeap({ .size = requirements.size, .memory = Memory::Gpu, .label = "test.attachmentHeap" }), "attachment heap");
    const Placement placement{ .heap = heap, .offset = 0 };
    const uint64_t before = kit.device.counters().nativeCreateCalls;
    {
        const FailAttachmentViews fail(1, 2);
        const Result<Texture> failed = kit.device.createTexture(desc, {}, placement);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().category == ErrorCategory::OutOfMemory);
        CHECK(failed.error().message.contains("VK_ERROR_OUT_OF_DEVICE_MEMORY"));
        CHECK(failed.error().message.contains("at mip 1 layer 0"));
    }
    // Two view creations plus two view releases count. The seam suppresses the third call, and the failed image
    // never enters the texture pool that would count its creation and release.
    CHECK(kit.device.counters().nativeCreateCalls == before + 2 + 2);

    const Result<Texture> target = kit.device.createTexture(desc, {}, placement);
    REQUIRE(target.has_value());
    CommandList list = kit.list(QueueType::Graphics, "test.reusedAttachmentHeap");
    test::transition(list, *target, Layout::Undefined, Layout::ColorAttachment, SubresourceRange{ 1, 1, 0, 1 });
    const std::array colors{ ColorAttachment{ .texture = *target, .mip = 1, .layer = 0, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea });
    list.endRenderPass();
    kit.run(std::array{ list });
}

TEST_CASE(
    "every scope inside a render pass is timed within the pass on Vulkan, before, between and after its draws and around a later counted draw", "[vulkan]"
)
{
    test::requireGpu();
    test::requireScopeTimings();
    test::GpuKit kit(2, true);
    const Texture target = colorTarget(kit.device);
    const Pipeline pipeline = solidPipeline(kit.device);
    const std::array<DrawIndirectArgs, 1> record{ DrawIndirectArgs{ .vertexCount = 3, .instanceCount = 1 } };
    const Buffer records = kit.buffer(sizeof(record), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(record)));
    const uint32_t one = 1;
    const Buffer count = kit.buffer(sizeof(one), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&one, 1)));
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .clear = kClear } };
    CommandList list = kit.list(QueueType::Graphics, "test.scopes");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.pass" });
    list.setPipeline(pipeline);
    list.setViewport(kViewport);
    list.setScissor(kArea);
    // A scope before the first draw, one around a counted draw that follows a direct one, one between draws and one after the
    // last.
    list.beginScope("test.before");
    list.endScope();
    list.draw(3);
    list.beginScope("test.around");
    list.drawIndirect(kit.device.address(records), 1, test::countWhereSupported(kit.device, kit.device.address(count)));
    list.draw(3);
    list.endScope();
    list.beginScope("test.between");
    list.endScope();
    list.draw(3);
    list.beginScope("test.after");
    list.endScope();
    list.endRenderPass();
    kit.run(std::array{ list });
    kit.nextFrame();
    kit.nextFrame();
    // Chapter 14: Vulkan times a scope inside a pass, so each begins above zero and lies within the pass's interval, and none
    // is reported untimed, as a backend may report one.
    const std::span<const ScopeTiming> report = kit.device.scopeTimings();
    REQUIRE(report.size() == 5);
    CHECK(report[0].label == "test.pass");
    test::checkPassTimed(report[0]);
    const std::array<std::string_view, 4> labels{ "test.before", "test.around", "test.between", "test.after" };
    for (size_t i = 0; i < labels.size(); ++i)
    {
        const ScopeTiming& scope = report[1 + i];
        CAPTURE(i);
        CHECK(scope.label == labels[i]);
        CHECK(scope.depth == 1);
        CHECK(scope.gpuBeginMilliseconds > 0.0);
        CHECK(test::scopeWithin(test::spanOf(scope), test::spanOf(report[0])));
    }
}
