//----------------------------------------------------------------------------------------------------------------------
/// @file main.cpp
/// @brief Draws the procedural scene with two-phase occlusion culling.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Example.h"
#include "Common/Math.h"
#include "Common/Scene/Scene.h"
#include "MeshletPath.h"
#include "Roots.h"
#include "Shaders.h"
#include "VertexPath.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;

namespace {
    struct DepthPyramid
    {
        Texture depth;
        Texture pyramid;
        IndexRange views;
        uint32_t mipCount;
    };

    constexpr uint32_t kDepthView = 0;
    constexpr uint32_t kWholePyramidView = 1;

    uint32_t sampledMipView(uint32_t mip)
    {
        return 2 + 2 * mip;
    }

    uint32_t storageMipView(uint32_t mip)
    {
        return sampledMipView(mip) + 1;
    }

    DepthPyramid createDepthPyramid(Device device, Extent2D size)
    {
        const uint32_t mipCount = std::bit_width(std::max(size.width, size.height));
        const Texture depth = check(
            device.createTexture(
                { .format = Format::D32Float,
                  .extent = { size.width, size.height, 1 },
                  .usage = TextureUsage::DepthStencil | TextureUsage::Sampled,
                  .label = "depth" }
            ),
            "createTexture"
        );
        const Texture pyramid = check(
            device.createTexture(
                { .format = Format::R32Float,
                  .extent = { size.width, size.height, 1 },
                  .mips = mipCount,
                  .usage = TextureUsage::Sampled | TextureUsage::Storage,
                  .label = "depth-pyramid" }
            ),
            "createTexture"
        );
        const IndexRange views = check(device.reserveViews(sampledMipView(mipCount)), "reserveViews");
        device.writeView(views, kDepthView, depth, { .aspect = TextureAspect::Depth });
        device.writeView(views, kWholePyramidView, pyramid, {});
        for (uint32_t mip = 0; mip < mipCount; ++mip)
        {
            const SubresourceRange range{ .baseMip = mip, .mipCount = 1 };
            device.writeView(views, sampledMipView(mip), pyramid, { .range = range });
            device.writeView(views, storageMipView(mip), pyramid, { .range = range, .usage = TextureUsage::Storage });
        }
        return { depth, pyramid, views, mipCount };
    }

    void destroyDepthPyramid(Device device, const DepthPyramid& depth)
    {
        // Release the views before their textures; both releases wait for the frames that used them.
        device.release(depth.views);
        device.destroy(depth.pyramid);
        device.destroy(depth.depth);
    }

    CullBuffers createCullBuffers(Device device, uint32_t phase, uint64_t recordSize)
    {
        // The draw consumes records and count as indirect arguments and visibleInstances as its compacted instance indices.
        // Records are sized for the selected path's record, so the draw's reads span every byte the cull writes and the
        // frame's reuse barrier, whose source is those reads, orders each write after the last frame's.
        const Buffer records = check(
            device.createBuffer(
                { .size = scene::kInstanceCount * recordSize,
                  .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs,
                  .label = std::format("records.{}", phase) }
            ),
            "createBuffer"
        );
        const Buffer visibleInstances = check(
            device.createBuffer(
                { .size = scene::kInstanceCount * sizeof(uint32_t), .usage = BufferUsage::ShaderWrite, .label = std::format("visible-instances.{}", phase) }
            ),
            "createBuffer"
        );
        const Buffer count = check(
            device.createBuffer(
                { .size = sizeof(uint32_t), .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs, .label = std::format("count.{}", phase) }
            ),
            "createBuffer"
        );
        return { records, visibleInstances, count };
    }

    std::array<BufferBarrier, 3> drawBarriers(const CullBuffers& cull, Stage visibleInstancesStage)
    {
        return {
            BufferBarrier{ .buffer = cull.records,
                           .srcStage = Stage::ComputeShader,
                           .srcAccess = Access::ShaderWrite,
                           .dstStage = Stage::IndirectArgs,
                           .dstAccess = Access::IndirectArgs },
            BufferBarrier{ .buffer = cull.visibleInstances,
                           .srcStage = Stage::ComputeShader,
                           .srcAccess = Access::ShaderWrite,
                           .dstStage = visibleInstancesStage,
                           .dstAccess = Access::ShaderRead },
            BufferBarrier{ .buffer = cull.count,
                           .srcStage = Stage::ComputeShader,
                           .srcAccess = Access::ShaderWrite,
                           .dstStage = Stage::IndirectArgs,
                           .dstAccess = Access::IndirectArgs },
        };
    }

    void buildPyramid(CommandList list, Pipeline reduce, const DepthPyramid& depth, Extent2D extent, Stage pyramidReadStages)
    {
        list.setPipeline(reduce);
        Extent2D sourceSize = extent;
        Extent2D destinationSize = extent;
        uint32_t sourceView = kDepthView;
        Texture source = depth.depth;
        SubresourceRange sourceRange{};
        for (uint32_t mip = 0; mip < depth.mipCount; ++mip)
        {
            const SubresourceRange destinationRange{ .baseMip = mip, .mipCount = 1 };
            list.pushRoot(
                PyramidRoot{ .sourceView = depth.views.base + sourceView,
                             .destinationView = depth.views.base + storageMipView(mip),
                             .sourceSize = { sourceSize.width, sourceSize.height },
                             .destinationSize = { destinationSize.width, destinationSize.height } }
            );
            const std::array accesses{
                ResourceAccess{ .texture = source, .range = sourceRange, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
                ResourceAccess{ .texture = depth.pyramid, .range = destinationRange, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
            };
            list.declareAccess(accesses);
            list.dispatch((destinationSize.width + 7) / 8, (destinationSize.height + 7) / 8, 1);

            // The next reduction, the second cull and the meshlet task stage sample this mip after the storage writes finish.
            const std::array toSample{ TextureBarrier{ .texture = depth.pyramid,
                                                       .range = destinationRange,
                                                       .srcStage = Stage::ComputeShader,
                                                       .srcAccess = Access::ShaderWrite,
                                                       .dstStage = pyramidReadStages,
                                                       .dstAccess = Access::ShaderRead,
                                                       .oldLayout = Layout::ShaderWrite,
                                                       .newLayout = Layout::ShaderRead } };
            list.barrier({}, {}, toSample);

            source = depth.pyramid;
            sourceRange = destinationRange;
            sourceView = sampledMipView(mip);
            sourceSize = destinationSize;
            destinationSize = { std::max(1u, sourceSize.width / 2), std::max(1u, sourceSize.height / 2) };
        }
    }
} // namespace

int main(int argc, char** argv)
{
    bool forceVertex = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::string_view(argv[i]) == "--vertex")
        {
            forceVertex = true;
        }
    }

    example::Window window("RojoRHI - Occlusion Culling", 1280, 720);

    const DeviceDesc deviceDesc{ .validation = example::kValidation, .scopeTimings = true, .label = "occlusion-culling" };
    Device device = check(createDevice(deviceDesc), "createDevice");
    const Capabilities& caps = device.capabilities();
    const bool useMeshlets = caps.meshTasksIndirect && !forceVertex;
    std::printf("path: %s\n", useMeshlets ? "meshlets" : "vertex");

    Queue graphics = device.queue(QueueType::Graphics);
    // The baseline is the extent the swapchain was made at, so a resize during setup is caught on the first frame.
    const Extent2D initial = window.extent();
    Swapchain swapchain = check(device.createSwapchain({ .nativeSurface = window.surface(), .label = "occlusion-culling" }), "createSwapchain");

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kOcclusionCullingLibrary, "occlusion-culling"), "loadShaderLibrary");
    Pipeline cull1 = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "cullPhase1" }, .label = "cull1" }), "createPipeline");
    Pipeline cull2 = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "cullPhase2" }, .label = "cull2" }), "createPipeline");
    Pipeline reduce = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "reducePyramid" }, .label = "pyramid" }), "createPipeline");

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

    ShaderLibrary meshletLibrary{};
    ShaderLibrary meshletShadingLibrary{};
    std::optional<MeshletPath> meshletPath;
    std::optional<VertexPath> vertexPath;
    if (useMeshlets)
    {
        meshletLibrary = check(device.loadShaderLibrary(embedded::kMeshletPathLibrary, "meshlet-path"), "loadShaderLibrary");
        // The fragment entry has a library of its own: Metal rejects MeshletPath.slang's file-wide groupshared
        // declarations in a fragment function.
        meshletShadingLibrary = check(device.loadShaderLibrary(embedded::kMeshletShadingLibrary, "meshlet-shading"), "loadShaderLibrary");
        meshletPath.emplace(
            device, meshletLibrary, meshletShadingLibrary, MeshletPath::SceneResources{ vertices, instances, materials, materialViews, sampler }, meshSet
        );
        // A record launches x task groups with y = z = 1, so both the per-dimension and the total limit bound x.
        const uint32_t taskGroupLimit = std::min(caps.limits.maxMeshTaskGroups, caps.limits.maxMeshTaskGroupsTotal);
        if (meshletPath->maxTaskGroups() > taskGroupLimit)
        {
            std::fprintf(stderr, "meshlet task-group count %u exceeds device limit %u\n", meshletPath->maxTaskGroups(), taskGroupLimit);
            std::exit(EXIT_FAILURE);
        }
    }
    else
    {
        vertexPath.emplace(device, library, VertexPath::SceneResources{ vertices, indices, meshes, instances, materials, materialViews, sampler });
    }
    const Stage visibleInstancesStage = useMeshlets ? Stage::TaskShader : Stage::VertexShader;
    const Stage pyramidReadStages = useMeshlets ? (Stage::ComputeShader | Stage::TaskShader) : Stage::ComputeShader;
    const uint64_t recordSize = useMeshlets ? sizeof(DrawMeshTasksIndirectArgs) : sizeof(DrawIndexedIndirectArgs);
    const CullBuffers phase1 = createCullBuffers(device, 1, recordSize);
    const CullBuffers phase2 = createCullBuffers(device, 2, recordSize);
    const std::vector<uint32_t> initialVisibility(scene::kInstanceCount);
    const Buffer visibility = check(
        device.createBuffer(
            { .size = initialVisibility.size() * sizeof(uint32_t), .usage = BufferUsage::ShaderWrite, .label = "visibility" },
            std::as_bytes(std::span(initialVisibility))
        ),
        "createBuffer"
    );

    using PhaseCounts = std::array<uint32_t, 2>;
    const uint32_t framesInFlight = deviceDesc.framesInFlight;
    const Buffer readback =
        check(device.createBuffer({ .size = framesInFlight * sizeof(PhaseCounts), .memory = Memory::Readback, .label = "readback" }), "createBuffer");
    std::vector<uint64_t> copiedFrames(framesInFlight);
    DepthPyramid depth = createDepthPyramid(device, initial);
    uint64_t frame = 0;
    double lastReportTime = window.time();
    example::runFrames(
        window,
        device,
        swapchain,
        initial,
        [&](Extent2D size) {
            // The old range is deferred, so the new size gets fresh slots even if a frame still holds the old indices.
            destroyDepthPyramid(device, depth);
            depth = createDepthPyramid(device, size);
        },
        [&](Texture image, Extent2D extent) {
            const uint32_t slot = uint32_t(frame % framesInFlight);
            const uint64_t readbackOffset = slot * sizeof(PhaseCounts);
            const double now = window.time();
            // beginFrame retired this slot. A frame that acquired no image wrote neither counts nor scene timings.
            if (now - lastReportTime >= 1.0 && frame > framesInFlight && copiedFrames[slot] == frame - framesInFlight)
            {
                for (const ScopeTiming& timing : device.scopeTimings())
                {
                    std::printf("%.*s %.3f ms   ", int(timing.label.size()), timing.label.data(), timing.gpuMilliseconds);
                }
                PhaseCounts counts{};
                std::memcpy(counts.data(), device.cpuPointer(readback) + readbackOffset, sizeof(counts));
                std::printf("phase1 %u phase2 %u\n", counts[0], counts[1]);
                lastReportTime = now;
            }

            const float t = float(now) * 0.08f;
            const float eyeX = 220.0f * std::sin(t);
            const float eyeZ = 160.0f * std::sin(2.0f * t);
            const Vec3 eye{ eyeX, scene::terrainHeight(eyeX, eyeZ) + 5.0f, eyeZ };
            // Look 30 m along the horizontal tangent of the camera path.
            const Vec3 ahead = eye + 30.0f * example::normalize(Vec3{ 220.0f * std::cos(t), 0.0f, 320.0f * std::cos(2.0f * t) });
            const Vec3 target{ ahead.x, scene::terrainHeight(ahead.x, ahead.z) + 3.0f, ahead.z };
            const Mat4 viewProj = example::Camera{ .eye = eye, .target = target, .fovY = 1.0f }.viewProjection(float(extent.width) / float(extent.height));

            CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
            const auto dispatchCull = [&](Pipeline cull, const CullBuffers& output, Access visibilityAccess) {
                list.setPipeline(cull);
                list.pushRoot(
                    CullRoot{ .viewProj = viewProj,
                              .instances = device.address(instances),
                              .meshes = device.address(meshes),
                              .meshMeshlets = useMeshlets ? device.address(meshletPath->meshMeshlets()) : Addr{},
                              .visibility = device.address(visibility),
                              .records = device.address(output.records),
                              .visibleInstances = device.address(output.visibleInstances),
                              .count = device.address(output.count),
                              .instanceCount = scene::kInstanceCount,
                              .pyramidView = depth.views.base + kWholePyramidView,
                              .pyramidSize = { extent.width, extent.height },
                              .mipCount = depth.mipCount,
                              .recordKind = useMeshlets ? 1u : 0u }
                );
                // Address-based accesses are invisible to the tracker, including the atomic count, which is a shader write.
                const std::array accesses{
                    ResourceAccess{ .buffer = instances, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
                    ResourceAccess{ .buffer = meshes, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
                    ResourceAccess{ .buffer = visibility, .stage = Stage::ComputeShader, .access = visibilityAccess },
                    ResourceAccess{ .buffer = output.records, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
                    ResourceAccess{ .buffer = output.visibleInstances, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
                    ResourceAccess{ .buffer = output.count, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
                };
                list.declareAccess(accesses);
                if (useMeshlets)
                {
                    const std::array meshletAccess{
                        ResourceAccess{ .buffer = meshletPath->meshMeshlets(), .stage = Stage::ComputeShader, .access = Access::ShaderRead },
                    };
                    list.declareAccess(meshletAccess);
                }
                list.dispatch((scene::kInstanceCount + 63) / 64, 1, 1);
            };

            // The last frame's draws and count copies precede the reuse of the records, visible instances and counts;
            // its cull writes reached those uses through drawBarriers and toCopy. The visibility history, depth and
            // pyramid have barriers of their own. Every emitted record fits within the draw-count floor
            // (Common/Scene/Scene.h).
            const std::array reuse{ GlobalBarrier{ .srcStage = Stage::IndirectArgs | visibleInstancesStage | Stage::Copy,
                                                   .dstStage = Stage::Copy | Stage::ComputeShader } };
            // Phase 2 of the last frame wrote the history that both culls use this frame.
            const std::array reuseVisibility{ BufferBarrier{ .buffer = visibility,
                                                             .srcStage = Stage::ComputeShader,
                                                             .srcAccess = Access::ShaderWrite,
                                                             .dstStage = Stage::ComputeShader,
                                                             .dstAccess = Access::ShaderRead | Access::ShaderWrite } };
            list.barrier(reuse, reuseVisibility);

            list.beginScope("cull1");
            list.fillBuffer(phase1.count, 0, sizeof(uint32_t), 0);
            list.fillBuffer(phase2.count, 0, sizeof(uint32_t), 0);
            // Both zero fills finish before the culls increment their counts.
            const std::array toCull{
                BufferBarrier{ .buffer = phase1.count,
                               .srcStage = Stage::Copy,
                               .srcAccess = Access::CopyWrite,
                               .dstStage = Stage::ComputeShader,
                               .dstAccess = Access::ShaderWrite },
                BufferBarrier{ .buffer = phase2.count,
                               .srcStage = Stage::Copy,
                               .srcAccess = Access::CopyWrite,
                               .dstStage = Stage::ComputeShader,
                               .dstAccess = Access::ShaderWrite },
            };
            list.barrier({}, toCull);
            dispatchCull(cull1, phase1, Access::ShaderRead);
            list.endScope();

            // The first draw reads the cull outputs. The depth clear waits for last frame's second pass, whose depth
            // tests followed the pyramid's reads of the depth.
            const std::array toRender1{ TextureBarrier{ .texture = image,
                                                        .dstStage = Stage::ColorAttachment,
                                                        .dstAccess = Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::Undefined,
                                                        .newLayout = Layout::ColorAttachment },
                                        TextureBarrier{ .texture = depth.depth,
                                                        .srcStage = Stage::DepthStencil,
                                                        .dstStage = Stage::DepthStencil,
                                                        .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                                        .oldLayout = Layout::Undefined,
                                                        .newLayout = Layout::DepthStencilWrite } };
            list.barrier({}, drawBarriers(phase1, visibleInstancesStage), toRender1);

            const ClearColor clearColor{ 0.58f, 0.72f, 0.88f, 1.0f };
            const std::array clearAttachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = clearColor } };
            // Reverse Z maps the near plane to 1 and infinity to 0, so depth clears to 0 for GreaterOrEqual.
            list.beginRenderPass(
                { .colors = clearAttachments,
                  .depth = { .texture = depth.depth, .load = LoadOp::Clear, .store = StoreOp::Store, .clearDepth = 0.0f },
                  .area = { 0, 0, extent.width, extent.height },
                  .label = "scene1" }
            );
            if (useMeshlets)
            {
                meshletPath->draw(list, extent, viewProj, eye, clearColor, phase1);
            }
            else
            {
                vertexPath->draw(list, extent, viewProj, eye, clearColor, phase1);
            }
            list.endRenderPass();

            list.beginScope("pyramid");
            // The reduction reads scene1 depth and overwrites the pyramid after the last frame's reads finished sampling it.
            const std::array toPyramid{ TextureBarrier{ .texture = depth.depth,
                                                        .srcStage = Stage::DepthStencil,
                                                        .srcAccess = Access::DepthStencilWrite,
                                                        .dstStage = Stage::ComputeShader,
                                                        .dstAccess = Access::ShaderRead,
                                                        .oldLayout = Layout::DepthStencilWrite,
                                                        .newLayout = Layout::DepthStencilRead },
                                        TextureBarrier{ .texture = depth.pyramid,
                                                        .srcStage = pyramidReadStages,
                                                        .dstStage = Stage::ComputeShader,
                                                        .dstAccess = Access::ShaderWrite,
                                                        .oldLayout = Layout::Undefined,
                                                        .newLayout = Layout::ShaderWrite } };
            // Phase 1 finishes reading the old visibility before phase 2 overwrites it.
            const std::array toVisibilityWrite{ BufferBarrier{ .buffer = visibility, .srcStage = Stage::ComputeShader, .dstStage = Stage::ComputeShader } };
            list.barrier({}, toVisibilityWrite, toPyramid);
            buildPyramid(list, reduce, depth, extent, pyramidReadStages);
            list.endScope();

            list.beginScope("cull2");
            const std::array pyramidRead{ ResourceAccess{ .texture = depth.pyramid, .stage = Stage::ComputeShader, .access = Access::ShaderRead } };
            list.declareAccess(pyramidRead);
            dispatchCull(cull2, phase2, Access::ShaderRead | Access::ShaderWrite);
            list.endScope();

            // The second draw consumes phase 2's outputs and loads scene1 color and depth after the pyramid reads depth.
            const std::array toRender2{ TextureBarrier{ .texture = image,
                                                        .srcStage = Stage::ColorAttachment,
                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                        .dstStage = Stage::ColorAttachment,
                                                        .dstAccess = Access::ColorAttachmentRead | Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::ColorAttachment,
                                                        .newLayout = Layout::ColorAttachment },
                                        TextureBarrier{ .texture = depth.depth,
                                                        .srcStage = Stage::ComputeShader,
                                                        .srcAccess = Access::ShaderRead,
                                                        .dstStage = Stage::DepthStencil,
                                                        .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                                        .oldLayout = Layout::DepthStencilRead,
                                                        .newLayout = Layout::DepthStencilWrite } };
            list.barrier({}, drawBarriers(phase2, visibleInstancesStage), toRender2);

            const std::array loadAttachments{ ColorAttachment{ .texture = image, .load = LoadOp::Load, .store = StoreOp::Store } };
            list.beginRenderPass(
                { .colors = loadAttachments,
                  .depth = { .texture = depth.depth, .load = LoadOp::Load, .store = StoreOp::DontCare },
                  .area = { 0, 0, extent.width, extent.height },
                  .label = "scene2" }
            );
            if (useMeshlets)
            {
                meshletPath->draw(
                    list, extent, viewProj, eye, clearColor, phase2, { depth.pyramid, depth.views.base + kWholePyramidView, extent, depth.mipCount }
                );
            }
            else
            {
                vertexPath->draw(list, extent, viewProj, eye, clearColor, phase2);
            }
            list.endRenderPass();

            // Carry each cull's count writes through its indirect reads to the readback copies.
            const std::array toCopy{
                BufferBarrier{ .buffer = phase1.count,
                               .srcStage = Stage::IndirectArgs,
                               .srcAccess = Access::IndirectArgs,
                               .dstStage = Stage::Copy,
                               .dstAccess = Access::CopyRead },
                BufferBarrier{ .buffer = phase2.count,
                               .srcStage = Stage::IndirectArgs,
                               .srcAccess = Access::IndirectArgs,
                               .dstStage = Stage::Copy,
                               .dstAccess = Access::CopyRead },
            };
            // Presentation sees the color stored by scene2.
            const std::array toPresent{ TextureBarrier{ .texture = image,
                                                        .srcStage = Stage::ColorAttachment,
                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::ColorAttachment,
                                                        .newLayout = Layout::Present } };
            list.barrier({}, toCopy, toPresent);
            list.copyBuffer(phase1.count, 0, readback, readbackOffset, sizeof(uint32_t));
            list.copyBuffer(phase2.count, 0, readback, readbackOffset + sizeof(uint32_t), sizeof(uint32_t));
            list.end();

            graphics.submit(std::array{ list });
            graphics.present(swapchain);
            copiedFrames[slot] = frame;
        },
        // Match the device's frame rotation even when acquiring an image times out.
        [&](Extent2D) { ++frame; }
    );

    destroyDepthPyramid(device, depth);
    device.destroy(readback);
    device.destroy(visibility);
    for (const CullBuffers& phase : { phase1, phase2 })
    {
        device.destroy(phase.count);
        device.destroy(phase.visibleInstances);
        device.destroy(phase.records);
    }
    if (useMeshlets)
    {
        meshletPath->destroy();
        device.destroy(meshletShadingLibrary);
        device.destroy(meshletLibrary);
    }
    else
    {
        vertexPath->destroy();
    }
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
    device.destroy(reduce);
    device.destroy(cull2);
    device.destroy(cull1);
    device.destroy(library);
    device.destroy(swapchain);
    destroyDevice(device);
    return 0;
}
