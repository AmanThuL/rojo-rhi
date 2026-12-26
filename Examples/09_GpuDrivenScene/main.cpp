#include "Common/Example.h"
#include "Common/Math.h"
#include "Common/Scene/Scene.h"
#include "Shaders.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <span>
#include <string>
#include <vector>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;

struct alignas(16) CullRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    Mat4 viewProj;
    Addr instances;
    Addr meshes;
    Addr records;
    Addr visibleInstances;
    Addr count;
    uint32_t instanceCount;
    uint32_t pad;
};
static_assert(sizeof(CullRoot) == 112);

struct alignas(16) DrawRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    Mat4 viewProj;
    float cameraPos[4];
    float fogColorEnd[4];
    Addr vertices;
    Addr meshes;
    Addr instances;
    Addr visibleInstances;
    Addr materials;
    uint32_t materialViewBase;
    uint32_t sampler;
};
static_assert(sizeof(DrawRoot) == 144);

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

int main()
{
    example::Window window("RojoRHI - GPU-Driven Scene", 1280, 720);

    Device device = check(createDevice({ .validation = example::kValidation, .scopeTimings = true, .label = "gpu-driven-scene" }), "createDevice");
    const bool counted = example::indirectCount(device, scene::kInstanceCount);
    Queue graphics = device.queue(QueueType::Graphics);
    // The baseline is the extent the swapchain was made at, so a resize during setup is caught on the first frame.
    const Extent2D initial = window.extent();
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    example::WindowSwapchain swapchain(window, device, { .format = swapchainFormat, .label = "gpu-driven-scene" });

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kGpuDrivenSceneLibrary, "gpu-driven-scene"), "loadShaderLibrary");
    Pipeline cull = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "cull" }, .label = "cull" }), "createPipeline");
    const std::array colors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline scenePipeline = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "sceneVertex" },
                                  .fragment = { library, "sceneFragment" },
                                  .raster = { .cull = CullMode::Back },
                                  .depthStencil = { .depthTest = true, .depthWrite = true },
                                  .colors = colors,
                                  .depthFormat = Format::D32Float,
                                  .label = "scene" }
        ),
        "createPipeline"
    );

    const scene::MeshSet meshSet = scene::buildMeshes();
    const std::vector<scene::Instance> field = scene::buildInstances(meshSet);

    Buffer vertices = check(
        device.createBuffer({ .size = meshSet.vertices.size() * sizeof(scene::MeshVertex), .label = "vertices" }, std::as_bytes(std::span(meshSet.vertices))),
        "createBuffer"
    );
    Buffer indices = check(
        device.createBuffer(
            { .size = meshSet.indices.size() * sizeof(uint16_t), .usage = BufferUsage::Index, .label = "indices" }, std::as_bytes(std::span(meshSet.indices))
        ),
        "createBuffer"
    );
    Buffer meshes = check(
        device.createBuffer({ .size = meshSet.meshes.size() * sizeof(scene::MeshInfo), .label = "meshes" }, std::as_bytes(std::span(meshSet.meshes))),
        "createBuffer"
    );
    Buffer instances =
        check(device.createBuffer({ .size = field.size() * sizeof(scene::Instance), .label = "instances" }, std::as_bytes(std::span(field))), "createBuffer");

    std::array<scene::Material, scene::kMaterialCount> materialTable{};
    std::array<Texture, scene::kMaterialCount> materialTextures{};
    // Reserve one contiguous range so the shader indexes material textures by base + materialIndex.
    const IndexRange materialViews = check(device.reserveViews(scene::kMaterialCount), "reserveViews");
    for (uint32_t i = 0; i < scene::kMaterialCount; ++i)
    {
        materialTable[i] = scene::buildMaterial(i);
        const scene::MaterialTexture cpuTexture = scene::buildMaterialTexture(i);
        std::array<TextureData, scene::kTextureMips> mipData{};
        uint32_t mipSize = scene::kTextureSize;
        for (uint32_t mip = 0; mip < scene::kTextureMips; ++mip)
        {
            mipData[mip] = TextureData{ .bytes = std::as_bytes(std::span(cpuTexture.mips[mip])), .bytesPerRow = uint64_t(mipSize) * 4u };
            mipSize = std::max(1u, mipSize / 2u);
        }
        const std::string label = std::format("material.{}", i);
        // Textures created with initial data start in Layout::ShaderRead, so the scene pass samples them without a barrier.
        materialTextures[i] = check(
            device.createTexture(
                { .format = Format::RGBA8Unorm,
                  .extent = { scene::kTextureSize, scene::kTextureSize, 1 },
                  .mips = scene::kTextureMips,
                  .usage = TextureUsage::Sampled,
                  .label = label },
                mipData
            ),
            "createTexture"
        );
        device.writeView(materialViews, i, materialTextures[i], {});
    }

    Buffer materials = check(
        device.createBuffer({ .size = materialTable.size() * sizeof(scene::Material), .label = "materials" }, std::as_bytes(std::span(materialTable))),
        "createBuffer"
    );
    const SamplerIndex sampler = check(
        device.createSampler(
            { .filter = SamplerFilter::Linear,
              .mipFilter = SamplerFilter::Linear,
              .address = SamplerAddress::Repeat,
              .maxAnisotropy = 8,
              .label = "material-sampler" }
        ),
        "createSampler"
    );

    // `records` and `count` are written by the cull pass and consumed as indirect arguments; `visibleInstances` maps
    // each compacted drawId back to its instance index in the vertex shader.
    Buffer records = check(
        device.createBuffer(
            { .size = scene::kInstanceCount * sizeof(DrawIndexedIndirectArgs),
              .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs,
              .label = "records" }
        ),
        "createBuffer"
    );
    Buffer visibleInstances = check(
        device.createBuffer({ .size = scene::kInstanceCount * sizeof(uint32_t), .usage = BufferUsage::ShaderWrite, .label = "visible-instances" }),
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

    Texture depth = createDepth(initial);
    uint64_t frame = 0;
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
            // The timings belong to the frame beginFrame just waited for, so reading them never stalls.
            if (++frame % 120 == 0)
            {
                for (const ScopeTiming& timing : device.scopeTimings())
                {
                    std::printf("%.*s %.3f ms   ", int(timing.label.size()), timing.label.data(), timing.gpuMilliseconds);
                }
                std::printf("\n");
            }

            const float t = float(window.time()) * 0.08f;
            const float eyeX = 220.0f * std::sin(t);
            const float eyeZ = 160.0f * std::sin(2.0f * t);
            const Vec3 eye{ eyeX, scene::terrainHeight(eyeX, eyeZ) + 26.0f + 8.0f * std::sin(t * 1.7f), eyeZ };
            const float aheadX = 220.0f * std::sin(t + 0.18f);
            const float aheadZ = 160.0f * std::sin(2.0f * (t + 0.18f));
            const Vec3 target{ aheadX, scene::terrainHeight(aheadX, aheadZ) + 6.0f, aheadZ };
            const Mat4 viewProj = example::Camera{ .eye = eye, .target = target, .fovY = 1.0f }.viewProjection(float(extent.width) / float(extent.height));

            CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");

            // Every frame in flight shares records, visibleInstances and count: the last frame's draw read them as
            // indirect arguments and vertex-shader inputs, and this frame's fill and cull overwrite them. A write
            // after a read needs execution order only, so no access. The draw consumes every record the cull emits,
            // since the instance count stays within the draw-count floor (Common/Scene/Scene.h).
            const std::array reuse{ GlobalBarrier{ .srcStage = Stage::IndirectArgs | Stage::VertexShader, .dstStage = Stage::Copy | Stage::ComputeShader } };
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
                list.fillBuffer(records, 0, scene::kInstanceCount * sizeof(DrawIndexedIndirectArgs), 0);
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
                          .meshes = device.address(meshes),
                          .records = device.address(records),
                          .visibleInstances = device.address(visibleInstances),
                          .count = device.address(count),
                          .instanceCount = scene::kInstanceCount }
            );
            // The shader writes through addresses the tracker cannot see; declaring the accesses lets it check the
            // barriers on either side.
            const std::array cullAccesses{
                ResourceAccess{ .buffer = records, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
                ResourceAccess{ .buffer = visibleInstances, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
                ResourceAccess{ .buffer = count, .stage = Stage::ComputeShader, .access = Access::ShaderRead | Access::ShaderWrite },
            };
            list.declareAccess(cullAccesses);
            list.dispatch((scene::kInstanceCount + 63) / 64, 1, 1);
            list.endScope();

            // The draw reads what the cull wrote as indirect arguments and visible-instance indices. No barrier may
            // sit inside a render pass, so this one goes before it, batched with the attachment transitions.
            const std::array toDraw{
                BufferBarrier{ .buffer = records,
                               .srcStage = Stage::ComputeShader,
                               .srcAccess = Access::ShaderWrite,
                               .dstStage = Stage::IndirectArgs,
                               .dstAccess = Access::IndirectArgs },
                BufferBarrier{ .buffer = visibleInstances,
                               .srcStage = Stage::ComputeShader,
                               .srcAccess = Access::ShaderWrite,
                               .dstStage = Stage::VertexShader,
                               .dstAccess = Access::ShaderRead },
                BufferBarrier{ .buffer = count,
                               .srcStage = Stage::ComputeShader,
                               .srcAccess = Access::ShaderWrite,
                               .dstStage = Stage::IndirectArgs,
                               .dstAccess = Access::IndirectArgs },
            };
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

            const ClearColor clearColor{ 0.58f, 0.72f, 0.88f, 1.0f };
            const std::array attachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .clear = clearColor } };
            // Reverse Z: the projection maps the near plane to 1 and infinity to 0, so depth clears to 0 and the
            // pipeline keeps its default GreaterOrEqual compare.
            list.beginRenderPass(
                { .colors = attachments,
                  .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.0f },
                  .area = { 0, 0, extent.width, extent.height },
                  .label = "scene" }
            );
            list.setPipeline(scenePipeline);
            list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
            list.setScissor({ 0, 0, extent.width, extent.height });
            list.pushRoot(
                DrawRoot{ .viewProj = viewProj,
                          .cameraPos = { eye.x, eye.y, eye.z, 120.0f },
                          .fogColorEnd = { clearColor.r, clearColor.g, clearColor.b, 380.0f },
                          .vertices = device.address(vertices),
                          .meshes = device.address(meshes),
                          .instances = device.address(instances),
                          .visibleInstances = device.address(visibleInstances),
                          .materials = device.address(materials),
                          .materialViewBase = materialViews.base,
                          .sampler = uint32_t(sampler) }
            );
            // Declaring the vertex shader's address-based read lets the tracker verify both the cull-to-draw barrier
            // and the next frame's reuse barrier.
            const std::array drawAccesses{ ResourceAccess{ .buffer = visibleInstances, .stage = Stage::VertexShader, .access = Access::ShaderRead } };
            list.declareAccess(drawAccesses);
            list.drawIndexedIndirect(indices, IndexType::UInt16, device.address(records), scene::kInstanceCount, counted ? device.address(count) : Addr{});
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
    device.destroy(count);
    device.destroy(visibleInstances);
    device.destroy(records);
    device.destroy(sampler);
    device.destroy(materials);
    // Release the reserved view range before destroying the textures whose views it holds.
    device.release(materialViews);
    for (const Texture texture : materialTextures)
    {
        device.destroy(texture);
    }
    device.destroy(instances);
    device.destroy(meshes);
    device.destroy(indices);
    device.destroy(vertices);
    device.destroy(scenePipeline);
    device.destroy(cull);
    device.destroy(library);
    swapchain.destroy();
    destroyDevice(device);
    return 0;
}
