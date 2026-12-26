#include "Common/Example.h"
#include "Common/Math.h"
#include "Shaders.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace rojoRHI;
using example::check;
using example::Mat4;

struct TerrainRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    Mat4 viewProj;
    float time;
    float patchSize;
    uint32_t patchesPerSide;
    // C++ rounds the struct to 80 bytes through Mat4's 16-byte alignment; Slang's natural layout ends it at 76
    // without the pad, so the pad makes both 80.
    uint32_t pad;
};

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

constexpr uint32_t kPatchesPerSide = 64;
constexpr uint32_t kTaskThreads = 32;
constexpr float kPatchSize = 7.0f;

int main()
{
    example::Window window("RojoRHI - Mesh Shaders", 1280, 720);

    Device device = check(createDevice({ .validation = example::kValidation, .label = "mesh-shaders" }), "createDevice");
    // Every desktop floor has mesh shaders; Vulkan on the Android floor may not.
    if (!device.capabilities().meshTasks)
    {
        std::fprintf(stderr, "this device has no mesh shaders\n");
        destroyDevice(device);
        return 1;
    }
    Queue graphics = device.queue(QueueType::Graphics);
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    example::WindowSwapchain swapchain(window, device, { .format = swapchainFormat, .label = "mesh-shaders" });

    ShaderLibrary geometry = check(device.loadShaderLibrary(embedded::kMeshShadersLibrary, "geometry"), "loadShaderLibrary");
    // The fragment entry has a library of its own: Metal rejects MeshShaders.slang's file-wide groupshared
    // declarations in a fragment function.
    ShaderLibrary shading = check(device.loadShaderLibrary(embedded::kShadingLibrary, "shading"), "loadShaderLibrary");
    const std::array colors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline terrain = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .task = { geometry, "terrainTask" },
                                  .mesh = { geometry, "terrainMesh" },
                                  .fragment = { shading, "terrainFragment" },
                                  .depthStencil = { .depthTest = true, .depthWrite = true },
                                  .colors = colors,
                                  .depthFormat = Format::D32Float,
                                  .label = "terrain" }
        ),
        "createPipeline"
    );

    const auto createDepth = [&](Extent2D size) {
        return check(
            device.createTexture(
                { .format = Format::D32Float, .extent = { size.width, size.height, 1 }, .usage = TextureUsage::DepthStencil, .label = "depth" }
            ),
            "createTexture"
        );
    };

    const Extent2D initial = window.extent();
    Texture depth = createDepth(initial);
    example::runFrames(
        window,
        device,
        swapchain,
        initial,
        [&](Extent2D size) {
            // Deferred: the old texture is released once the frames that used it retire.
            device.destroy(depth);
            depth = createDepth(size);
        },
        [&](Texture image, Extent2D extent) {
            const float time = float(window.time());
            const example::Camera camera{ .eye = { 60.0f * std::cos(0.15f * time), 22.0f, 60.0f * std::sin(0.15f * time) },
                                          .target = { 0.0f, 0.0f, 0.0f },
                                          .fovY = 1.05f };

            CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
            // The depth barrier's srcStage orders this frame's clear after the last frame's depth test.
            const std::array toRender{ TextureBarrier{ .texture = image,
                                                       .dstStage = Stage::ColorAttachment,
                                                       .dstAccess = Access::ColorAttachmentWrite,
                                                       .oldLayout = Layout::Undefined,
                                                       .newLayout = Layout::ColorAttachment },
                                       TextureBarrier{ .texture = depth,
                                                       .srcStage = Stage::DepthStencil,
                                                       .dstStage = Stage::DepthStencil,
                                                       .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                                       .oldLayout = Layout::Undefined,
                                                       .newLayout = Layout::DepthStencilWrite } };
            list.barrier({}, {}, toRender);

            const std::array attachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .clear = { 0.6f, 0.75f, 0.95f, 1.0f } } };
            // Reverse Z: depth clears to 0, the far end, and the pipeline keeps its default GreaterOrEqual compare.
            list.beginRenderPass(
                { .colors = attachments,
                  .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.0f },
                  .area = { 0, 0, extent.width, extent.height },
                  .label = "terrain" }
            );
            list.setPipeline(terrain);
            list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
            list.setScissor({ 0, 0, extent.width, extent.height });
            // The root is the only input: the task and mesh shaders generate the terrain from it, with no vertex or index buffer.
            list.pushRoot(
                TerrainRoot{ .viewProj = camera.viewProjection(float(extent.width) / float(extent.height)),
                             .time = time,
                             .patchSize = kPatchSize,
                             .patchesPerSide = kPatchesPerSide }
            );
            // One task group per kTaskThreads patches, which must match the shader; each launches a mesh group per patch it keeps.
            list.drawMeshTasks(kPatchesPerSide * kPatchesPerSide / kTaskThreads, 1, 1);
            list.endRenderPass();

            const std::array toPresent{ TextureBarrier{ .texture = image,
                                                        .srcStage = Stage::ColorAttachment,
                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::ColorAttachment,
                                                        .newLayout = Layout::Present } };
            list.barrier({}, {}, toPresent);
            list.end();

            graphics.submit(std::array{ list });
            graphics.present(swapchain.get());
        }
    );

    device.destroy(depth);
    device.destroy(terrain);
    device.destroy(shading);
    device.destroy(geometry);
    swapchain.destroy();
    destroyDevice(device);
    return 0;
}
