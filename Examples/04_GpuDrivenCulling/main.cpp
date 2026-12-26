#include "Common/Example.h"
#include "Common/Math.h"
#include "Common/Overlay.h"
#include "Shaders.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;

struct Instance
{
    float positionScale[4];
    float color[4];
};

struct MeshVertex
{
    float position[4];
    float normal[4];
};

struct CullRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    Mat4 viewProj;
    Addr instances;
    Addr records;
    Addr count;
    uint32_t instanceCount;
    uint32_t indexCount;
};

struct DrawRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    Mat4 viewProj;
    Addr instances;
    Addr vertices;
};

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

constexpr uint32_t kGrid = 128;
constexpr uint32_t kInstanceCount = kGrid * kGrid;

void buildCube(std::vector<MeshVertex>& vertices, std::vector<uint16_t>& indices)
{
    const std::array<Vec3, 6> normals{ Vec3{ 1, 0, 0 }, Vec3{ -1, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, -1, 0 }, Vec3{ 0, 0, 1 }, Vec3{ 0, 0, -1 } };
    const float corners[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
    for (const Vec3 n : normals)
    {
        const Vec3 u{ n.y, n.z, n.x };
        const Vec3 v = example::cross(n, u);
        const auto base = uint16_t(vertices.size());
        for (const auto& c : corners)
        {
            const Vec3 p = 0.5f * (n + c[0] * u + c[1] * v);
            vertices.push_back({ { p.x, p.y, p.z, 1.0f }, { n.x, n.y, n.z, 0.0f } });
        }
        for (const int i : { 0, 1, 2, 0, 2, 3 })
        {
            indices.push_back(uint16_t(base + i));
        }
    }
}

std::vector<Instance> buildField()
{
    std::vector<Instance> instances;
    for (uint32_t z = 0; z < kGrid; ++z)
    {
        for (uint32_t x = 0; x < kGrid; ++x)
        {
            const float px = (float(x) - 0.5f * float(kGrid)) * 1.5f;
            const float pz = (float(z) - 0.5f * float(kGrid)) * 1.5f;
            const float py = 1.5f * std::sin(px * 0.15f) * std::cos(pz * 0.15f);
            const float hue = std::atan2(pz, px);
            instances.push_back(
                { { px, py, pz, 0.5f + 0.4f * std::fabs(std::sin(px * pz)) },
                  { 0.55f + 0.45f * std::cos(hue), 0.55f + 0.45f * std::cos(hue - 2.1f), 0.55f + 0.45f * std::cos(hue + 2.1f), 1.0f } }
            );
        }
    }
    return instances;
}

int main()
{
    example::Window window("RojoRHI - GPU-Driven Culling", 1280, 720);

    Device device = check(createDevice({ .validation = example::kValidation, .scopeTimings = true, .label = "culling" }), "createDevice");
    const bool counted = example::indirectCount(device, kInstanceCount);
    Queue graphics = device.queue(QueueType::Graphics);
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    example::WindowSwapchain swapchain(window, device, { .format = swapchainFormat, .label = "culling" });
    example::Overlay overlay(window, device, swapchainFormat);

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kGpuDrivenCullingLibrary, "culling"), "loadShaderLibrary");
    Pipeline cull = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "cull" }, .label = "cull" }), "createPipeline");
    const std::array colors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline scene = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "sceneVertex" },
                                  .fragment = { library, "sceneFragment" },
                                  .depthStencil = { .depthTest = true, .depthWrite = true },
                                  .colors = colors,
                                  .depthFormat = Format::D32Float,
                                  .label = "scene" }
        ),
        "createPipeline"
    );

    std::vector<MeshVertex> cubeVertices;
    std::vector<uint16_t> cubeIndices;
    buildCube(cubeVertices, cubeIndices);
    const std::vector<Instance> field = buildField();

    Buffer vertices = check(
        device.createBuffer({ .size = cubeVertices.size() * sizeof(MeshVertex), .label = "vertices" }, std::as_bytes(std::span(cubeVertices))), "createBuffer"
    );
    Buffer indices = check(
        device.createBuffer(
            { .size = cubeIndices.size() * sizeof(uint16_t), .usage = BufferUsage::Index, .label = "indices" }, std::as_bytes(std::span(cubeIndices))
        ),
        "createBuffer"
    );
    Buffer instances =
        check(device.createBuffer({ .size = field.size() * sizeof(Instance), .label = "instances" }, std::as_bytes(std::span(field))), "createBuffer");
    // Both this buffer and `count` are written by the cull shader and read as indirect arguments, hence both usages;
    // `count` holds how many records the draw consumes.
    Buffer records = check(
        device.createBuffer(
            { .size = kInstanceCount * sizeof(DrawIndexedIndirectArgs), .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs, .label = "records" }
        ),
        "createBuffer"
    );
    Buffer count = check(
        device.createBuffer({ .size = sizeof(uint32_t), .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs, .label = "count" }), "createBuffer"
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
            overlay.capture();

            const float time = float(window.time()) * 0.3f;
            const Vec3 eye{ 0.0f, 6.0f, 0.0f };
            const Vec3 forward{ std::cos(time) * 0.97f, -0.25f, std::sin(time) * 0.97f };
            const Mat4 viewProj =
                example::Camera{ .eye = eye, .target = eye + forward, .fovY = 1.05f }.viewProjection(float(extent.width) / float(extent.height));

            CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
            overlay.prepare(list);

            // Every frame in flight shares records and count: the last frame's draw read them as indirect arguments, and
            // this frame's fill and cull overwrite them. A write after a read needs execution order only, so no access.
            const std::array reuse{ GlobalBarrier{ .srcStage = Stage::IndirectArgs, .dstStage = Stage::Copy | Stage::ComputeShader } };
            list.barrier(reuse);

            list.beginScope("cull");
            if (!counted)
            {
                // No draw reads the count, so only this barrier orders the fill after the last frame's cull wrote it.
                const std::array countReuse{ BufferBarrier{ .buffer = count,
                                                            .srcStage = Stage::ComputeShader,
                                                            .srcAccess = Access::ShaderWrite,
                                                            .dstStage = Stage::Copy,
                                                            .dstAccess = Access::CopyWrite } };
                list.barrier({}, countReuse);
                // Every record is drawn, so each starts as zero.
                list.fillBuffer(records, 0, kInstanceCount * sizeof(DrawIndexedIndirectArgs), 0);
                const std::array recordsToCull{ BufferBarrier{ .buffer = records,
                                                               .srcStage = Stage::Copy,
                                                               .srcAccess = Access::CopyWrite,
                                                               .dstStage = Stage::ComputeShader,
                                                               .dstAccess = Access::ShaderWrite } };
                list.barrier({}, recordsToCull);
            }
            list.fillBuffer(count, 0, sizeof(uint32_t), 0);
            const std::array toCull{ BufferBarrier{ .buffer = count,
                                                    .srcStage = Stage::Copy,
                                                    .srcAccess = Access::CopyWrite,
                                                    .dstStage = Stage::ComputeShader,
                                                    .dstAccess = Access::ShaderRead | Access::ShaderWrite } };
            list.barrier({}, toCull);

            list.setPipeline(cull);
            list.pushRoot(
                CullRoot{ .viewProj = viewProj,
                          .instances = device.address(instances),
                          .records = device.address(records),
                          .count = device.address(count),
                          .instanceCount = kInstanceCount,
                          .indexCount = uint32_t(cubeIndices.size()) }
            );
            // The shader writes through addresses the tracker cannot see; declaring the accesses lets it check the
            // barriers on either side.
            const std::array cullAccesses{ ResourceAccess{ .buffer = records, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
                                           ResourceAccess{
                                               .buffer = count, .stage = Stage::ComputeShader, .access = Access::ShaderRead | Access::ShaderWrite } };
            list.declareAccess(cullAccesses);
            list.dispatch((kInstanceCount + 63) / 64, 1, 1);
            list.endScope();

            // The draw reads what the cull wrote as indirect arguments. No barrier may sit inside a render pass, so
            // this one goes before it, batched with the attachment transitions.
            const std::array toDraw{ BufferBarrier{ .buffer = records,
                                                    .srcStage = Stage::ComputeShader,
                                                    .srcAccess = Access::ShaderWrite,
                                                    .dstStage = Stage::IndirectArgs,
                                                    .dstAccess = Access::IndirectArgs },
                                     BufferBarrier{ .buffer = count,
                                                    .srcStage = Stage::ComputeShader,
                                                    .srcAccess = Access::ShaderWrite,
                                                    .dstStage = Stage::IndirectArgs,
                                                    .dstAccess = Access::IndirectArgs } };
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
            list.barrier({}, toDraw, toRender);

            const std::array attachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .clear = { 0.55f, 0.7f, 0.9f, 1.0f } } };
            // Reverse Z: the projection maps the near plane to 1 and infinity to 0, so depth clears to 0 and the
            // pipeline keeps its default GreaterOrEqual compare.
            list.beginRenderPass(
                { .colors = attachments,
                  .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.0f },
                  .area = { 0, 0, extent.width, extent.height },
                  .label = "scene" }
            );
            list.setPipeline(scene);
            list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
            list.setScissor({ 0, 0, extent.width, extent.height });
            list.pushRoot(DrawRoot{ .viewProj = viewProj, .instances = device.address(instances), .vertices = device.address(vertices) });
            // The cull pass decides on the GPU how many records draw, and kInstanceCount only bounds them. Without the
            // count all kInstanceCount records draw, those the pass did not write being zero.
            list.drawIndexedIndirect(indices, IndexType::UInt16, device.address(records), kInstanceCount, counted ? device.address(count) : Addr{});
            list.endRenderPass();

            overlay.draw(list, image, extent);

            const std::array toPresent{ TextureBarrier{ .texture = image,
                                                        .srcStage = Stage::ColorAttachment,
                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::ColorAttachment,
                                                        .newLayout = Layout::Present } };
            list.barrier({}, {}, toPresent);
            list.end();

            graphics.submit(std::array{ list });
            graphics.present(swapchain.get());
        },
        [&](Extent2D extent) { overlay.newFrame(extent); }
    );

    overlay.shutdown();
    device.destroy(depth);
    device.destroy(count);
    device.destroy(records);
    device.destroy(instances);
    device.destroy(indices);
    device.destroy(vertices);
    device.destroy(scene);
    device.destroy(cull);
    device.destroy(library);
    swapchain.destroy();
    destroyDevice(device);
    return 0;
}
