// Two transient 512x512 render targets ("first" and "second") share one placement heap at offset 0. Their GPU use of
// the shared memory never overlaps within a frame: "first" is rendered and sampled into the left half of the swapchain
// image, a discard barrier hands the heap memory to "second", and "second" is rendered and sampled into the right half.
//
// Plain run: the handoff barrier waits for the fragment stage that sampled "first", so Debug validation passes and
// both halves render cleanly.
//
// Run with --miss-barrier: the handoff barrier omits its source stage (Stage::None), so it no longer orders the
// memory after "first" was sampled. A Debug build runs under the validation tracker and stops at the first frame
// with VU-rojo-sync-0017; a Release build checks nothing and runs on, but "second" may then overwrite memory the left
// half is still sampling, so what it draws is undefined.

#include "Common/Example.h"
#include "Shaders.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string_view>

using namespace rojoRHI;
using example::check;

// Both root blocks satisfy the flat root layout rules: natural alignment per field and a 16-byte size.
struct alignas(16) PatternRoot
{
    float targetSize[2];
    float time;
    uint32_t pad;
};
static_assert(sizeof(PatternRoot) == 16);

struct alignas(16) CompositeRoot
{
    uint32_t image;
    uint32_t sampler;
    uint32_t pad0;
    uint32_t pad1;
};
static_assert(sizeof(CompositeRoot) == 16);

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

constexpr uint32_t kTargetSize = 512;

int main(int argc, char** argv)
{
    bool missBarrier = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::string_view(argv[i]) == "--miss-barrier")
        {
            missBarrier = true;
        }
    }

    example::Window window("RojoRHI - Heaps and Aliasing", 1280, 720);

    Device device = check(createDevice({ .validation = example::kValidation, .label = "heaps-and-aliasing" }), "createDevice");
    Queue graphics = device.queue(QueueType::Graphics);
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    Swapchain swapchain =
        check(device.createSwapchain({ .nativeSurface = window.surface(), .format = swapchainFormat, .label = "heaps-and-aliasing" }), "createSwapchain");

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kHeapsAndAliasingLibrary, "heaps-and-aliasing"), "loadShaderLibrary");
    const std::array transientColors{ ColorTarget{ .format = Format::RGBA16Float } };
    Pipeline rings = check(
        device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "fullscreenVertex" }, .fragment = { library, "ringsFragment" }, .colors = transientColors, .label = "rings" }
        ),
        "createPipeline"
    );
    Pipeline checker = check(
        device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "fullscreenVertex" }, .fragment = { library, "checkerFragment" }, .colors = transientColors, .label = "checker" }
        ),
        "createPipeline"
    );
    const std::array swapchainColors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline composite = check(
        device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "fullscreenVertex" }, .fragment = { library, "compositeFragment" }, .colors = swapchainColors, .label = "composite" }
        ),
        "createPipeline"
    );
    const SamplerIndex sampler = check(device.createSampler({ .address = SamplerAddress::ClampToEdge, .label = "linear-clamp" }), "createSampler");

    const TextureDesc firstDesc{
        .format = Format::RGBA16Float, .extent = { kTargetSize, kTargetSize, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Sampled, .label = "first"
    };
    const TextureDesc secondDesc{
        .format = Format::RGBA16Float, .extent = { kTargetSize, kTargetSize, 1 }, .usage = TextureUsage::RenderTarget | TextureUsage::Sampled, .label = "second"
    };

    const PlacementRequirements firstReq = device.placementRequirements(firstDesc);
    const PlacementRequirements secondReq = device.placementRequirements(secondDesc);
    if (firstReq.size == 0 || secondReq.size == 0)
    {
        std::fprintf(stderr, "placementRequirements returned 0 for RGBA16Float transient targets\n");
        device.destroy(sampler);
        device.destroy(composite);
        device.destroy(checker);
        device.destroy(rings);
        device.destroy(library);
        device.destroy(swapchain);
        destroyDevice(device);
        return 1;
    }

    // Both targets sit at offset 0 (which satisfies the larger alignment), so one heap of the larger size holds both.
    const uint64_t heapSize = std::max(firstReq.size, secondReq.size);
    const uint64_t combinedSize = firstReq.size + secondReq.size;
    Heap heap = check(device.createHeap({ .size = heapSize, .memory = Memory::Gpu, .label = "transient" }), "createHeap");
    Texture first = check(device.createTexture(firstDesc, {}, Placement{ .heap = heap, .offset = 0 }), "createTexture");
    Texture second = check(device.createTexture(secondDesc, {}, Placement{ .heap = heap, .offset = 0 }), "createTexture");
    const ViewIndex firstView = check(device.createView(first, {}), "createView");
    const ViewIndex secondView = check(device.createView(second, {}), "createView");

    std::printf(
        "first needs %llu bytes and second %llu; aliased at offset 0 they fit one heap of %llu bytes instead of %llu\n",
        static_cast<unsigned long long>(firstReq.size),
        static_cast<unsigned long long>(secondReq.size),
        static_cast<unsigned long long>(heapSize),
        static_cast<unsigned long long>(combinedSize)
    );
    if (missBarrier)
    {
        std::printf(
            "--miss-barrier: omitting srcStage on the handoff to \"second\"; a Debug build stops at the first frame with VU-rojo-sync-0017; "
            "a Release build checks nothing and runs on, but \"second\" may then overwrite memory the left half is still sampling, "
            "so what it draws is undefined\n"
        );
    }

    // Start at zero so the first frame resizes the swapchain, applying any window resize that happened during setup.
    Extent2D extent{};
    while (window.poll())
    {
        const Extent2D size = window.extent();
        if (size.width < 2 || size.height == 0)
        {
            continue;
        }
        if (size.width != extent.width || size.height != extent.height)
        {
            swapchain.resize(size);
            extent = size;
        }

        device.beginFrame();
        const Texture image = swapchain.acquire();
        if (image == Texture{})
        {
            device.endFrame();
            continue;
        }

        const float time = float(window.time());
        const uint32_t leftWidth = extent.width / 2;
        const uint32_t rightWidth = extent.width - leftWidth;

        CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");

        // First use of "first" this frame: discards the aliased heap memory after the previous frame's "right" pass
        // finished sampling "second" in the fragment stage.
        const std::array toFirst{ TextureBarrier{ .texture = first,
                                                  .srcStage = Stage::FragmentShader,
                                                  .dstStage = Stage::ColorAttachment,
                                                  .dstAccess = Access::ColorAttachmentWrite,
                                                  .oldLayout = Layout::Undefined,
                                                  .newLayout = Layout::ColorAttachment } };
        list.barrier({}, {}, toFirst);

        // DontCare: the full-screen triangle writes every texel of "first".
        const std::array firstAttachments{ ColorAttachment{ .texture = first, .load = LoadOp::DontCare } };
        list.beginRenderPass({ .colors = firstAttachments, .area = { 0, 0, kTargetSize, kTargetSize }, .label = "first" });
        list.setPipeline(rings);
        list.setViewport({ .width = float(kTargetSize), .height = float(kTargetSize) });
        list.setScissor({ 0, 0, kTargetSize, kTargetSize });
        list.pushRoot(PatternRoot{ .targetSize = { float(kTargetSize), float(kTargetSize) }, .time = time });
        list.draw(3);
        list.endRenderPass();

        const std::array toLeftPass{
            // Makes the "first" pass's color writes visible to the "left" pass's fragment sampling.
            TextureBarrier{ .texture = first,
                            .srcStage = Stage::ColorAttachment,
                            .srcAccess = Access::ColorAttachmentWrite,
                            .dstStage = Stage::FragmentShader,
                            .dstAccess = Access::ShaderRead,
                            .oldLayout = Layout::ColorAttachment,
                            .newLayout = Layout::ShaderRead },
            // Moves the freshly acquired swapchain image from Undefined into ColorAttachment for the "left" pass's clear.
            TextureBarrier{ .texture = image,
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentWrite,
                            .oldLayout = Layout::Undefined,
                            .newLayout = Layout::ColorAttachment },
        };
        list.barrier({}, {}, toLeftPass);

        const std::array leftAttachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .clear = { 0.02f, 0.02f, 0.03f, 1.0f } } };
        list.beginRenderPass({ .colors = leftAttachments, .area = { 0, 0, extent.width, extent.height }, .label = "left" });
        list.setPipeline(composite);
        list.setViewport({ .x = 0.0f, .y = 0.0f, .width = float(leftWidth), .height = float(extent.height) });
        list.setScissor({ 0, 0, leftWidth, extent.height });
        list.pushRoot(CompositeRoot{ .image = uint32_t(firstView), .sampler = uint32_t(sampler) });
        // The pass samples "first" by heap index, which the tracker sees only through a declared access.
        const std::array leftAccesses{ ResourceAccess{ .texture = first, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
        list.declareAccess(leftAccesses);
        list.draw(3);
        list.endRenderPass();

        // Handoff barrier required by VU-rojo-sync-0017: the first use of "second" after "first" used the same heap
        // memory must discard from Undefined with a source stage covering "first"'s last use (the "left" pass's
        // fragment sampling). With --miss-barrier, Stage::None leaves that dependency out.
        const std::array handoff{ TextureBarrier{ .texture = second,
                                                  .srcStage = missBarrier ? Stage::None : Stage::FragmentShader,
                                                  .dstStage = Stage::ColorAttachment,
                                                  .dstAccess = Access::ColorAttachmentWrite,
                                                  .oldLayout = Layout::Undefined,
                                                  .newLayout = Layout::ColorAttachment } };
        list.barrier({}, {}, handoff);

        // DontCare: the full-screen triangle writes every texel of "second".
        const std::array secondAttachments{ ColorAttachment{ .texture = second, .load = LoadOp::DontCare } };
        list.beginRenderPass({ .colors = secondAttachments, .area = { 0, 0, kTargetSize, kTargetSize }, .label = "second" });
        list.setPipeline(checker);
        list.setViewport({ .width = float(kTargetSize), .height = float(kTargetSize) });
        list.setScissor({ 0, 0, kTargetSize, kTargetSize });
        list.pushRoot(PatternRoot{ .targetSize = { float(kTargetSize), float(kTargetSize) }, .time = time });
        list.draw(3);
        list.endRenderPass();

        const std::array toRightPass{
            // Makes the "second" pass's color writes visible to the "right" pass's fragment sampling.
            TextureBarrier{ .texture = second,
                            .srcStage = Stage::ColorAttachment,
                            .srcAccess = Access::ColorAttachmentWrite,
                            .dstStage = Stage::FragmentShader,
                            .dstAccess = Access::ShaderRead,
                            .oldLayout = Layout::ColorAttachment,
                            .newLayout = Layout::ShaderRead },
            // Orders the "right" pass's load and write of the swapchain image after the "left" pass's color writes.
            TextureBarrier{ .texture = image,
                            .srcStage = Stage::ColorAttachment,
                            .srcAccess = Access::ColorAttachmentWrite,
                            .dstStage = Stage::ColorAttachment,
                            .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                            .oldLayout = Layout::ColorAttachment,
                            .newLayout = Layout::ColorAttachment },
        };
        list.barrier({}, {}, toRightPass);

        // Load preserves the left half drawn by the "left" pass while the viewport and scissor write only the right half.
        const std::array rightAttachments{ ColorAttachment{ .texture = image, .load = LoadOp::Load } };
        list.beginRenderPass({ .colors = rightAttachments, .area = { 0, 0, extent.width, extent.height }, .label = "right" });
        list.setPipeline(composite);
        list.setViewport({ .x = float(leftWidth), .y = 0.0f, .width = float(rightWidth), .height = float(extent.height) });
        list.setScissor({ leftWidth, 0, rightWidth, extent.height });
        list.pushRoot(CompositeRoot{ .image = uint32_t(secondView), .sampler = uint32_t(sampler) });
        // Declaring the sampled read of "second" lets the tracker verify next frame's handoff back to "first".
        const std::array rightAccesses{ ResourceAccess{ .texture = second, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
        list.declareAccess(rightAccesses);
        list.draw(3);
        list.endRenderPass();

        // Present takes the swapchain image in Layout::Present, ordered after the "right" pass's color writes.
        const std::array toPresent{ TextureBarrier{ .texture = image,
                                                    .srcStage = Stage::ColorAttachment,
                                                    .srcAccess = Access::ColorAttachmentWrite,
                                                    .oldLayout = Layout::ColorAttachment,
                                                    .newLayout = Layout::Present } };
        list.barrier({}, {}, toPresent);
        list.end();

        graphics.submit(std::array{ list });
        graphics.present(swapchain);
        device.endFrame();
    }

    // Reverse creation order: views before their textures, placed textures before the heap that backs them.
    device.destroy(secondView);
    device.destroy(firstView);
    device.destroy(second);
    device.destroy(first);
    device.destroy(heap);
    device.destroy(sampler);
    device.destroy(composite);
    device.destroy(checker);
    device.destroy(rings);
    device.destroy(library);
    device.destroy(swapchain);
    destroyDevice(device);
    return 0;
}
