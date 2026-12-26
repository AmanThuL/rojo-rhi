//----------------------------------------------------------------------------------------------------------------------
/// @file main.cpp
/// @brief Composes a frame on the graphics and compute queues: two-phase culling, present and overlay.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Example.h"
#include "Common/Math.h"
#include "Common/Occlusion/MeshletPath.h"
#include "Common/Occlusion/Occlusion.h"
#include "Common/Occlusion/Roots.h"
#include "Common/Occlusion/VertexPath.h"
#include "Common/Overlay.h"
#include "Common/Scene/Scene.h"
#include "Reproject.h"
#include "Roots.h"
#include "Shaders.h"
// Checks every root above against the shaders' layout, once per example (the build generates it).
#include "ShaderLayout.h"

#include <algorithm>
#include <array>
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
#include <utility>
#include <vector>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;
using occlusion::CullBuffers;
using occlusion::DepthPyramid;

namespace {
// The upscaler the device offers, chosen from Capabilities::upscalers: the kind `Auto` creates, at the scale 07 uses.
struct UpscalePlan
{
    UpscalerKind kind;
    float scale;
};

const char* upscalerName(UpscalerKind kind)
{
    switch (kind)
    {
    case UpscalerKind::MetalFX:
        return "MetalFX";
    case UpscalerKind::DLSS:
        return "DLSS";
    case UpscalerKind::FSR:
        return "FSR";
    case UpscalerKind::XeSS:
        return "XeSS";
    case UpscalerKind::Auto:
        break;
    }
    return "upscaler";
}

// What the frame draws the scene into, created at the window's size (`output`). With an upscaler the scene passes run at `render`, a
// fraction of it: the depth and its pyramid, the color and the motion; the upscaler writes `upscaled` at `output`. Without one every
// texture is at `output` and there is no motion or upscaled target.
struct Targets
{
    Extent2D output;
    Extent2D render;
    DepthPyramid depth;
    Texture color;
    Texture motion;
    Texture upscaled;
    Upscaler upscaler;
    bool upscales = false;
    std::string upscalerError; // Why a planned upscaler was not created, for the overlay.
    Texture presented;         // What the present pass samples: `upscaled`, or `color` with no upscaler.
    ViewIndex presentedView;
};

Targets createTargets(Device device, Extent2D output, const std::optional<UpscalePlan>& plan)
{
    Targets targets{ .output = output, .render = output };
    if (plan)
    {
        // Rounded up and kept within [1, output], as the core sizes an input, so an odd output stays inside the device's scale range.
        const auto axis = [&](uint32_t size) { return std::clamp(uint32_t(std::ceil(double(size) * double(plan->scale))), 1u, size); };
        const Extent2D input{ axis(output.width), axis(output.height) };
        // ReversedDepth matches the reverse-Z projection and its 0 depth clear. No HDR: the scene is display-referred, so the color
        // input holds what the swapchain takes. A refusal leaves the frame at output resolution rather than ending it.
        Result<Upscaler> created =
            device.createUpscaler({ .kind = UpscalerKind::Auto, .input = input, .output = output, .flags = UpscalerFlags::ReversedDepth, .label = "upscaler" });
        if (created)
        {
            targets.upscaler = *std::move(created);
            targets.render = input;
            targets.upscales = true;
        }
        else
        {
            targets.upscalerError = created.error().message;
        }
    }
    const auto texture = [&](Format format, Extent2D extent, TextureUsage usage, const char* label) {
        return check(device.createTexture({ .format = format, .extent = { extent.width, extent.height, 1 }, .usage = usage, .label = label }), "createTexture");
    };
    targets.depth = occlusion::createDepthPyramid(device, targets.render);
    targets.color = texture(Format::RGBA16Float, targets.render, TextureUsage::RenderTarget | TextureUsage::Sampled, "scene-color");
    targets.presented = targets.color;
    if (targets.upscales)
    {
        targets.motion = texture(Format::RG16Float, targets.render, TextureUsage::RenderTarget | TextureUsage::Sampled, "motion");
        // MetalFX can require render-target usage of its output, so it takes RenderTarget beside Storage.
        targets.upscaled = texture(Format::RGBA16Float, output, TextureUsage::Storage | TextureUsage::RenderTarget | TextureUsage::Sampled, "upscaled");
        targets.presented = targets.upscaled;
    }
    targets.presentedView = check(device.createView(targets.presented, {}), "createView");
    return targets;
}

void destroyTargets(Device device, const Targets& targets)
{
    device.destroy(targets.presentedView);
    if (targets.upscales)
    {
        device.destroy(targets.upscaled);
        device.destroy(targets.motion);
        device.destroy(targets.upscaler);
    }
    device.destroy(targets.color);
    occlusion::destroyDepthPyramid(device, targets.depth);
}

// Sums the top-level scopes of one queue, in microseconds.
uint64_t scopeSumMicroseconds(std::span<const ScopeTiming> timings, QueueType queue)
{
    double milliseconds = 0.0;
    for (const ScopeTiming& timing : timings)
    {
        if (timing.queue == queue && timing.depth == 0)
        {
            milliseconds += timing.gpuMilliseconds;
        }
    }
    return uint64_t(milliseconds * 1000.0 + 0.5);
}
} // namespace

int main(int argc, char** argv)
{
    bool forceVertex = false;
    bool oneQueue = false;
    bool unpaced = false;
    bool noUpscale = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view argument(argv[i]);
        forceVertex = forceVertex || argument == "--vertex";
        oneQueue = oneQueue || argument == "--one-queue";
        unpaced = unpaced || argument == "--unpaced";
        noUpscale = noUpscale || argument == "--no-upscale";
    }

    example::Window window("RojoRHI - Composed Frame", 1280, 720);

    const DeviceDesc deviceDesc{ .validation = example::kValidation, .scopeTimings = true, .label = "composed-frame" };
    Device device = check(createDevice(deviceDesc), "createDevice");
    const Capabilities& caps = device.capabilities();
    const bool counted = example::indirectCount(device, scene::kInstanceCount);
    // The meshlet path reads only the counted records, so it needs the indirect count.
    const bool useMeshlets = caps.meshTasksIndirect && counted && !forceVertex;
    const bool twoQueues = !oneQueue;

    Queue graphics = device.queue(QueueType::Graphics);
    Queue compute = device.queue(QueueType::Compute);
    // The baseline is the extent the swapchain was made at, so a resize during setup is caught on the first frame.
    const Extent2D initial = window.extent();
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    // --unpaced tries each present mode in turn, since a surface need not provide the first two. Fifo is always available.
    const std::array<PresentMode, 3> unpacedModes{ PresentMode::Immediate, PresentMode::Mailbox, PresentMode::Fifo };
    example::WindowSwapchain swapchain(
        window,
        device,
        { .format = swapchainFormat, .label = "composed-frame" },
        unpaced ? std::span<const PresentMode>(unpacedModes) : std::span<const PresentMode>(unpacedModes).last(1)
    );
    const PresentMode presentMode = swapchain.mode();
    const bool paced = presentMode == PresentMode::Fifo;
    const char* const modeName = presentMode == PresentMode::Immediate ? "Immediate" : presentMode == PresentMode::Mailbox ? "Mailbox" : "Fifo";
    std::printf("path: %s, %s, present mode: %s", useMeshlets ? "meshlets" : "vertex", twoQueues ? "two queues" : "one queue", modeName);
    if (unpaced && paced)
    {
        std::printf(" (--unpaced: the swapchain offers neither Immediate nor Mailbox, so frame time is not shown)");
    }
    std::printf("\n");

    example::Overlay overlay(window, device, swapchainFormat);

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kOcclusionCullingLibrary, "occlusion-culling"), "loadShaderLibrary");
    ShaderLibrary composedLibrary = check(device.loadShaderLibrary(embedded::kComposedFrameLibrary, "composed-frame"), "loadShaderLibrary");
    Pipeline cull1 = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "cullPhase1" }, .label = "cull1" }), "createPipeline");
    Pipeline cull2 = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "cullPhase2" }, .label = "cull2" }), "createPipeline");
    Pipeline reduce = check(device.createPipeline(ComputePipelineDesc{ .compute = { library, "reducePyramid" }, .label = "pyramid" }), "createPipeline");
    const std::array presentColors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline present = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { composedLibrary, "presentVertex" },
                                  .fragment = { composedLibrary, "presentFragment" },
                                  .colors = presentColors,
                                  .label = "present" }
        ),
        "createPipeline"
    );
    // The upscaler comes from what the device lists, never from the backend's name; with none, or a refusal, the frame runs at output resolution.
    std::optional<UpscalePlan> plan;
    std::string noPlanReason = noUpscale ? "--no-upscale" : "the device lists none";
    for (const UpscalerSupport& support : noUpscale ? std::span<const UpscalerSupport>() : caps.upscalers)
    {
        // `Auto` takes the first kind listed other than XeSS, which is created only by name.
        if (support.kind != UpscalerKind::XeSS)
        {
            plan = UpscalePlan{ support.kind, std::clamp(0.5f, support.minInputScale, support.maxInputScale) };
            break;
        }
        noPlanReason = "the device lists only XeSS, which Auto does not create";
    }
    // The motion pass: a full-screen triangle that writes each pixel's motion from the depth, at the render resolution.
    Pipeline motionPipeline{};
    if (plan)
    {
        const std::array motionColors{ ColorTarget{ .format = Format::RG16Float } };
        motionPipeline = check(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { composedLibrary, "presentVertex" },
                                      .fragment = { composedLibrary, "motionFragment" },
                                      .colors = motionColors,
                                      .label = "motion" }
            ),
            "createPipeline"
        );
    }
    const SamplerIndex presentSampler = check(device.createSampler({ .address = SamplerAddress::ClampToEdge }), "createSampler");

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
    std::optional<occlusion::MeshletPath> meshletPath;
    std::optional<occlusion::VertexPath> vertexPath;
    // The scene passes draw into this color target, which the upscaler or the present pass reads. The scene is display-referred, not linear HDR:
    // the shaders write the values 10 stores in the swapchain, so the target holds them unchanged and the upscaler is created without the HDR flag.
    constexpr Format kSceneFormat = Format::RGBA16Float;
    if (useMeshlets)
    {
        meshletLibrary = check(device.loadShaderLibrary(embedded::kMeshletPathLibrary, "meshlet-path"), "loadShaderLibrary");
        // The fragment entry has a library of its own: Metal rejects MeshletPath.slang's file-wide groupshared
        // declarations in a fragment function.
        meshletShadingLibrary = check(device.loadShaderLibrary(embedded::kMeshletShadingLibrary, "meshlet-shading"), "loadShaderLibrary");
        meshletPath.emplace(
            device,
            meshletLibrary,
            meshletShadingLibrary,
            occlusion::MeshletPath::SceneResources{ vertices, instances, materials, materialViews, sampler },
            meshSet,
            kSceneFormat
        );
        // A record launches x task groups with y = z = 1, so both the per-dimension and the total limit bound x.
        const uint32_t taskGroupLimit = std::min(caps.limits.maxMeshTaskGroups, caps.limits.maxMeshTaskGroupsTotal);
        if (meshletPath->maxTaskGroups() > taskGroupLimit)
        {
            std::fprintf(stderr, "meshlet task-group count %u exceeds device limit %u\n", meshletPath->maxTaskGroups(), taskGroupLimit);
            example::exitFailure();
        }
    }
    else
    {
        vertexPath.emplace(
            device, library, occlusion::VertexPath::SceneResources{ vertices, indices, meshes, instances, materials, materialViews, sampler }, kSceneFormat
        );
    }
    const Stage visibleInstancesStage = useMeshlets ? Stage::TaskShader : Stage::VertexShader;
    // Both queues cover the pyramid's reads by a fence, so the compute list names the compute stage alone: the task stage is not one the compute queue runs.
    const Stage pyramidReadStages = useMeshlets ? (Stage::ComputeShader | Stage::TaskShader) : Stage::ComputeShader;
    const Stage pyramidBuildStages = twoQueues ? Stage::ComputeShader : pyramidReadStages;
    // The depth waits for the pyramid in a layout both queues accept; on one queue it is the depth's own read-only layout.
    const Layout depthReadLayout = twoQueues ? Layout::ShaderRead : Layout::DepthStencilRead;
    const uint64_t recordSize = useMeshlets ? sizeof(DrawMeshTasksIndirectArgs) : sizeof(DrawIndexedIndirectArgs);
    // One copy of each, as at one frame in flight: a phase's records, visible instances and count, and the visibility history.
    // The two phases keep their own: phase 1's are written on the compute queue while the last frame's second draw still reads phase 2's.
    const CullBuffers phase1 = occlusion::createCullBuffers(device, 1, recordSize);
    const CullBuffers phase2 = occlusion::createCullBuffers(device, 2, recordSize);
    const Buffer visibility = occlusion::createVisibilityBuffer(device);

    // The one thing kept for each frame in flight: the CPU reads the counts of a retired frame while the next ones record.
    using PhaseCounts = std::array<uint32_t, 2>;
    const uint32_t framesInFlight = deviceDesc.framesInFlight;
    const Buffer readback =
        check(device.createBuffer({ .size = framesInFlight * sizeof(PhaseCounts), .memory = Memory::Readback, .label = "readback" }), "createBuffer");
    std::vector<uint64_t> copiedFrames(framesInFlight);
    Targets targets = createTargets(device, initial, plan);
    const auto describeUpscaler = [&](const Targets& current) {
        if (current.upscales)
        {
            return std::format(
                "{} {}x{} -> {}x{}",
                upscalerName(plan->kind),
                current.render.width,
                current.render.height,
                current.output.width,
                current.output.height
            );
        }
        return std::format("upscaler: none ({})", plan ? current.upscalerError : noPlanReason);
    };
    std::printf("%s\n", describeUpscaler(targets).c_str());
    // Last frame's unjittered view-projection, for the motion; this frame's on the first frame and after a resize, which discards the history.
    Mat4 previousViewProj{};
    bool reset = true;
    double lastRecordTime = window.time();

    // `culled` is signalled by the compute queue only and `drawn` by the graphics queue only. In each frame F (from 1) `culled`
    // reaches 2F-1 after cull1 and 2F after cull2, and `drawn` reaches F after scene1, the only graphics work the compute queue
    // waits for.
    Fence culled = check(device.createFence(0, "culled"), "createFence");
    Fence drawn = check(device.createFence(0, "drawn"), "createFence");

    uint64_t frame = 0;          // Counts the loop's frames, as the device's frame slots rotate, even when acquiring an image times out.
    uint64_t submittedFrames = 0; // F: counts the frames that recorded, which the fences' values follow.
    PhaseCounts lastCounts{};
    double lastRateTime = window.time();
    uint32_t framesSinceRate = 0;
    uint64_t frameMicroseconds = 0;
    const char* const pathName = useMeshlets ? "meshlet path" : "vertex path";
    const char* const queueName = twoQueues ? "two queues" : "one queue";
    example::runFrames(
        window,
        device,
        swapchain,
        initial,
        [&](Extent2D size) {
            // Each frame's compute work is joined into its graphics submission, so the frame slot that retires after the last
            // frame to use the old targets covers both queues. The old textures and the view range are destroyed deferred
            // and the new size gets fresh slots, as in 10.
            // The new upscaler has no history, hence the reset.
            destroyTargets(device, targets);
            targets = createTargets(device, size, plan);
            reset = true;
            std::printf("resized to %ux%u: %s\n", size.width, size.height, describeUpscaler(targets).c_str());
        },
        [&](Texture image, Extent2D extent) {
            overlay.capture();
            const uint32_t slot = uint32_t(frame % framesInFlight);
            const uint64_t readbackOffset = slot * sizeof(PhaseCounts);
            const double now = window.time();
            // beginFrame retired this slot. A frame that acquired no image wrote no counts.
            if (frame > framesInFlight && copiedFrames[slot] == frame - framesInFlight)
            {
                std::memcpy(lastCounts.data(), device.cpuPointer(readback) + readbackOffset, sizeof(lastCounts));
            }

            // The rows are for the next overlay frame. Under Fifo both modes read the display's interval, so the frame time is
            // shown only when presenting unpaced; the scope sums are not frame time.
            ++framesSinceRate;
            if (now - lastRateTime >= 0.5)
            {
                frameMicroseconds = uint64_t((now - lastRateTime) / double(framesSinceRate) * 1.0e6 + 0.5);
                lastRateTime = now;
                framesSinceRate = 0;
            }
            const uint64_t culledCount = scene::kInstanceCount - std::min<uint64_t>(scene::kInstanceCount, uint64_t(lastCounts[0]) + lastCounts[1]);
            std::vector<example::Overlay::Row> rows{ { "phase 1 drawn", lastCounts[0] }, { "phase 2 drawn", lastCounts[1] }, { "culled", culledCount } };
            if (paced)
            {
                const std::span<const ScopeTiming> timings = device.scopeTimings();
                if (twoQueues)
                {
                    rows.push_back({ "compute scopes, sum, not frame time (us)", scopeSumMicroseconds(timings, QueueType::Compute) });
                }
                rows.push_back({ "graphics scopes, sum, not frame time (us)", scopeSumMicroseconds(timings, QueueType::Graphics) });
            }
            else
            {
                rows.push_back({ "frame time (us)", frameMicroseconds });
            }
            overlay.setRows(
                std::format("Frame: {}, {}, {}\n{}", pathName, queueName, paced ? "display-paced (Fifo)" : modeName, describeUpscaler(targets)), std::move(rows)
            );

            const uint64_t f = ++submittedFrames;

            const float t = float(now) * 0.08f;
            const float eyeX = 220.0f * std::sin(t);
            const float eyeZ = 160.0f * std::sin(2.0f * t);
            const Vec3 eye{ eyeX, scene::terrainHeight(eyeX, eyeZ) + 5.0f, eyeZ };
            // Look 30 m along the horizontal tangent of the camera path.
            const Vec3 ahead = eye + 30.0f * example::normalize(Vec3{ 220.0f * std::cos(t), 0.0f, 320.0f * std::cos(2.0f * t) });
            const Vec3 target{ ahead.x, scene::terrainHeight(ahead.x, ahead.z) + 3.0f, ahead.z };
            // The scene passes run at the render extent, the present pass and the overlay at the output's.
            const Extent2D renderExtent = targets.render;
            const bool upscaled = targets.upscales;
            const Mat4 viewProj = example::Camera{ .eye = eye, .target = target, .fovY = 1.0f }.viewProjection(float(extent.width) / float(extent.height));
            // The cull and the motion use `viewProj`; the passes that rasterize use `rasterViewProj`, which carries the jitter. The meshlet draw
            // takes one matrix for its task-stage tests and its positions, so it gets the jittered one: the pyramid it tests against
            // was rasterized under the same jitter.
            const reproject::Jitter jitter = upscaled ? reproject::jitterFor(f) : reproject::Jitter{};
            const Mat4 rasterViewProj = reproject::jittered(viewProj, jitter, float(renderExtent.width), float(renderExtent.height));
            // With no history the previous matrix is this frame's, so the first motion is zero.
            // A gap of more than a quarter second (a stall, a modal drag, resume from sleep) leaves the history too old to reproject.
            reset = reset || now - lastRecordTime > 0.25;
            lastRecordTime = now;
            if (reset)
            {
                previousViewProj = viewProj;
            }

            const DepthPyramid& depth = targets.depth;
            const ClearColor clearColor{ 0.58f, 0.72f, 0.88f, 1.0f };

            const auto dispatchCull = [&](CommandList list, Pipeline cull, const CullBuffers& output, Access visibilityAccess) {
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
                              .pyramidView = depth.views.base + occlusion::kWholePyramidView,
                              .pyramidSize = { renderExtent.width, renderExtent.height },
                              .mipCount = depth.mipCount,
                              .recordKind = useMeshlets ? 1u : 0u }
                );
                // Address-based accesses are invisible to the tracker, including the atomic count, which is a shader write.
                // Declared, they let it check the cross-queue ordering of each.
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

            // Zeroes a phase's count and orders the fill before the cull that increments it.
            const auto clearCount = [&](CommandList list, const CullBuffers& cull) {
                list.fillBuffer(cull.count, 0, sizeof(uint32_t), 0);
                const std::array toCull{ BufferBarrier{ .buffer = cull.count,
                                                        .srcStage = Stage::Copy,
                                                        .srcAccess = Access::CopyWrite,
                                                        .dstStage = Stage::ComputeShader,
                                                        .dstAccess = Access::ShaderWrite } };
                list.barrier({}, toCull);
                if (!counted)
                {
                    list.fillBuffer(cull.records, 0, scene::kInstanceCount * recordSize, 0);
                    const std::array recordsToCull{ BufferBarrier{ .buffer = cull.records,
                                                                   .srcStage = Stage::Copy,
                                                                   .srcAccess = Access::CopyWrite,
                                                                   .dstStage = Stage::ComputeShader,
                                                                   .dstAccess = Access::ShaderWrite } };
                    list.barrier({}, recordsToCull);
                }
            };

            // Orders a phase's count writes through its indirect read to the copy that reads it for the CPU.
            const auto copyCount = [&](CommandList list, const CullBuffers& cull, uint64_t offset) {
                const std::array toCopy{ BufferBarrier{ .buffer = cull.count,
                                                        .srcStage = Stage::IndirectArgs,
                                                        .srcAccess = Access::IndirectArgs,
                                                        .dstStage = Stage::Copy,
                                                        .dstAccess = Access::CopyRead } };
                list.barrier({}, toCopy);
                list.copyBuffer(cull.count, 0, readback, readbackOffset + offset, sizeof(uint32_t));
            };

            // Phase 1: the visibility history seeds the first cull.
            const auto recordCull1 = [&](CommandList list) {
                if (twoQueues)
                {
                    // Submission order on a queue is not memory order: the last frame's cull2 wrote the visibility history
                    // this frame's cull1 reads and cull2 reads and writes. Every other buffer cull1 writes was last read by a
                    // draw that the last frame's cull2 submission waited on, and the queue's own order carries that wait.
                    const std::array afterLastFrame{ GlobalBarrier{ .srcStage = Stage::ComputeShader,
                                                                    .srcAccess = Access::ShaderWrite,
                                                                    .dstStage = Stage::ComputeShader,
                                                                    .dstAccess = Access::ShaderRead | Access::ShaderWrite } };
                    list.barrier(afterLastFrame);
                }
                else
                {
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
                }
                list.beginScope("cull1");
                clearCount(list, phase1);
                dispatchCull(list, cull1, phase1, Access::ShaderRead);
                list.endScope();
            };

            // The first draw, then the depth in the layout the pyramid reads it in.
            // The upscaler reads the color and the depth in the compute stage, the present pass samples the color in the fragment stage.
            const Stage lastColorRead = upscaled ? Stage::ComputeShader : Stage::FragmentShader;
            const Stage lastDepthRead = upscaled ? (Stage::DepthStencil | Stage::FragmentShader | Stage::ComputeShader) : Stage::DepthStencil;
            const auto recordScene1 = [&](CommandList list) {
                // The first draw reads the cull outputs; on two queues the fence orders them. The depth clear waits for last
                // frame's second pass, and the color clear for its last reader: the upscaler, or the present pass with no upscaler.
                const std::array toRender1{ TextureBarrier{ .texture = targets.color,
                                                            .srcStage = lastColorRead,
                                                            .dstStage = Stage::ColorAttachment,
                                                            .dstAccess = Access::ColorAttachmentWrite,
                                                            .oldLayout = Layout::Undefined,
                                                            .newLayout = Layout::ColorAttachment },
                                            TextureBarrier{ .texture = depth.depth,
                                                            .srcStage = lastDepthRead,
                                                            .dstStage = Stage::DepthStencil,
                                                            .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                                            .oldLayout = Layout::Undefined,
                                                            .newLayout = Layout::DepthStencilWrite } };
                if (twoQueues)
                {
                    list.barrier({}, {}, toRender1);
                }
                else
                {
                    list.barrier({}, occlusion::drawBarriers(phase1, visibleInstancesStage), toRender1);
                }

                const std::array clearAttachments{ ColorAttachment{ .texture = targets.color, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = clearColor } };
                // Reverse Z maps the near plane to 1 and infinity to 0, so depth clears to 0 for GreaterOrEqual.
                list.beginRenderPass(
                    { .colors = clearAttachments,
                      .depth = { .texture = depth.depth, .load = LoadOp::Clear, .store = StoreOp::Store, .clearDepth = 0.0f },
                      .area = { 0, 0, renderExtent.width, renderExtent.height },
                      .label = "scene1" }
                );
                if (useMeshlets)
                {
                    meshletPath->draw(list, renderExtent, rasterViewProj, eye, clearColor, phase1);
                }
                else
                {
                    vertexPath->draw(list, renderExtent, rasterViewProj, eye, clearColor, phase1);
                }
                list.endRenderPass();

                // Phase 1's count is read here, not after the second draw: the next frame's cull1 clears it with no wait on that draw.
                copyCount(list, phase1, 0);

                if (twoQueues)
                {
                    // The compute queue reads the depth in a layout both queues accept, after the fence the submission signals.
                    const std::array toCompute{ TextureBarrier{ .texture = depth.depth,
                                                                .srcStage = Stage::DepthStencil,
                                                                .srcAccess = Access::DepthStencilWrite,
                                                                .dstStage = Stage::ComputeShader,
                                                                .dstAccess = Access::ShaderRead,
                                                                .oldLayout = Layout::DepthStencilWrite,
                                                                .newLayout = Layout::ShaderRead } };
                    list.barrier({}, {}, toCompute);
                }
            };

            // The pyramid from the first draw's depth, then phase 2.
            const auto recordPyramidAndCull2 = [&](CommandList list) {
                list.beginScope("pyramid");
                // The reduction overwrites the pyramid after the last frame's reads finished sampling it: on two queues the
                // fence orders them and the barrier moves the layout; the depth arrived in ShaderRead.
                const std::array toPyramid{ TextureBarrier{ .texture = depth.depth,
                                                            .srcStage = Stage::DepthStencil,
                                                            .srcAccess = Access::DepthStencilWrite,
                                                            .dstStage = Stage::ComputeShader,
                                                            .dstAccess = Access::ShaderRead,
                                                            .oldLayout = Layout::DepthStencilWrite,
                                                            .newLayout = Layout::DepthStencilRead },
                                            TextureBarrier{ .texture = depth.pyramid,
                                                            .srcStage = pyramidBuildStages,
                                                            .dstStage = Stage::ComputeShader,
                                                            .dstAccess = Access::ShaderWrite,
                                                            .oldLayout = Layout::Undefined,
                                                            .newLayout = Layout::ShaderWrite } };
                // Phase 1 finishes reading the old visibility before phase 2 overwrites it.
                const std::array toVisibilityWrite{ BufferBarrier{ .buffer = visibility, .srcStage = Stage::ComputeShader, .dstStage = Stage::ComputeShader } };
                if (twoQueues)
                {
                    list.barrier({}, toVisibilityWrite, std::span(toPyramid).subspan(1));
                }
                else
                {
                    list.barrier({}, toVisibilityWrite, toPyramid);
                }
                occlusion::buildPyramid(list, reduce, depth, renderExtent, pyramidBuildStages);
                list.endScope();

                list.beginScope("cull2");
                // Phase 2's count is cleared here, not in cull1: the last frame's second draw still reads it, and this
                // submission is ordered after that draw by its wait.
                clearCount(list, phase2);
                const std::array pyramidRead{ ResourceAccess{ .texture = depth.pyramid, .stage = Stage::ComputeShader, .access = Access::ShaderRead } };
                list.declareAccess(pyramidRead);
                dispatchCull(list, cull2, phase2, Access::ShaderRead | Access::ShaderWrite);
                list.endScope();
            };

            // The second draw, the present pass onto the swapchain image and the overlay on it.
            const auto recordScene2ToPresent = [&](CommandList list) {
                overlay.prepare(list);
                // The second draw consumes phase 2's outputs and loads scene1 color and depth after the pyramid reads depth.
                const std::array toRender2{ TextureBarrier{ .texture = targets.color,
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
                                                            .oldLayout = depthReadLayout,
                                                            .newLayout = Layout::DepthStencilWrite } };
                if (twoQueues)
                {
                    list.barrier({}, {}, toRender2);
                }
                else
                {
                    list.barrier({}, occlusion::drawBarriers(phase2, visibleInstancesStage), toRender2);
                }

                const std::array loadAttachments{ ColorAttachment{ .texture = targets.color, .load = LoadOp::Load, .store = StoreOp::Store } };
                list.beginRenderPass(
                    { .colors = loadAttachments,
                      .depth = { .texture = depth.depth, .load = LoadOp::Load, .store = upscaled ? StoreOp::Store : StoreOp::DontCare },
                      .area = { 0, 0, renderExtent.width, renderExtent.height },
                      .label = "scene2" }
                );
                if (useMeshlets)
                {
                    meshletPath->draw(
                        list,
                        renderExtent,
                        rasterViewProj,
                        eye,
                        clearColor,
                        phase2,
                        { depth.pyramid, depth.views.base + occlusion::kWholePyramidView, renderExtent, depth.mipCount }
                    );
                }
                else
                {
                    vertexPath->draw(list, renderExtent, rasterViewProj, eye, clearColor, phase2);
                }
                list.endRenderPass();

                copyCount(list, phase2, sizeof(uint32_t));

                if (upscaled)
                {
                    // The motion pass reads the depth in the fragment stage, then the upscaler reads it in the compute stage: ShaderRead serves both.
                    // The motion target's last reader was the last frame's upscale.
                    const std::array toMotion{ TextureBarrier{ .texture = depth.depth,
                                                               .srcStage = Stage::DepthStencil,
                                                               .srcAccess = Access::DepthStencilWrite,
                                                               .dstStage = Stage::FragmentShader | Stage::ComputeShader,
                                                               .dstAccess = Access::ShaderRead,
                                                               .oldLayout = Layout::DepthStencilWrite,
                                                               .newLayout = Layout::ShaderRead },
                                               TextureBarrier{ .texture = targets.motion,
                                                               .srcStage = Stage::ComputeShader,
                                                               .dstStage = Stage::ColorAttachment,
                                                               .dstAccess = Access::ColorAttachmentWrite,
                                                               .oldLayout = Layout::Undefined,
                                                               .newLayout = Layout::ColorAttachment } };
                    list.barrier({}, {}, toMotion);

                    // The scene is static and only the camera moves, so the depth alone gives each pixel's motion (ComposedFrame.slang).
                    const std::array motionAttachments{ ColorAttachment{ .texture = targets.motion, .load = LoadOp::DontCare, .store = StoreOp::Store } };
                    list.beginRenderPass({ .colors = motionAttachments, .area = { 0, 0, renderExtent.width, renderExtent.height }, .label = "motion" });
                    list.setPipeline(motionPipeline);
                    list.setViewport({ .width = float(renderExtent.width), .height = float(renderExtent.height) });
                    list.setScissor({ 0, 0, renderExtent.width, renderExtent.height });
                    const reproject::Reprojection reprojection = reproject::reprojection(rasterViewProj, viewProj, previousViewProj);
                    list.pushRoot(
                        MotionRoot{ .toCurrent = reprojection.toCurrent,
                                    .toPrevious = reprojection.toPrevious,
                                    .depth = uint32_t(depth.views.base + occlusion::kDepthView),
                                    .size = { float(renderExtent.width), float(renderExtent.height) } }
                    );
                    const std::array motionAccesses{ ResourceAccess{ .texture = depth.depth, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
                    list.declareAccess(motionAccesses);
                    list.draw(3);
                    list.endRenderPass();

                    // The upscaler runs as compute work, reading its inputs in ShaderRead and writing its output in ShaderWrite; the output's
                    // srcStage orders it after the last frame's present pass read it.
                    const std::array toUpscale{ TextureBarrier{ .texture = targets.color,
                                                                .srcStage = Stage::ColorAttachment,
                                                                .srcAccess = Access::ColorAttachmentWrite,
                                                                .dstStage = Stage::ComputeShader,
                                                                .dstAccess = Access::ShaderRead,
                                                                .oldLayout = Layout::ColorAttachment,
                                                                .newLayout = Layout::ShaderRead },
                                                TextureBarrier{ .texture = targets.motion,
                                                                .srcStage = Stage::ColorAttachment,
                                                                .srcAccess = Access::ColorAttachmentWrite,
                                                                .dstStage = Stage::ComputeShader,
                                                                .dstAccess = Access::ShaderRead,
                                                                .oldLayout = Layout::ColorAttachment,
                                                                .newLayout = Layout::ShaderRead },
                                                TextureBarrier{ .texture = targets.upscaled,
                                                                .srcStage = Stage::FragmentShader,
                                                                .dstStage = Stage::ComputeShader,
                                                                .dstAccess = Access::ShaderWrite,
                                                                .oldLayout = Layout::Undefined,
                                                                .newLayout = Layout::ShaderWrite } };
                    list.barrier({}, {}, toUpscale);

                    // The motion is already in input pixels, so its scale is 1. The upscale forms its own timed scope.
                    list.upscale(
                        targets.upscaler,
                        UpscaleParams{ .color = targets.color,
                                       .depth = depth.depth,
                                       .motion = targets.motion,
                                       .output = targets.upscaled,
                                       .jitterX = jitter.x,
                                       .jitterY = jitter.y,
                                       .motionScaleX = 1.0f,
                                       .motionScaleY = 1.0f,
                                       .reset = reset,
                                       .label = "upscale" }
                    );
                }

                // The present pass copies what the frame produced to every pixel of the swapchain image: the upscaled color, or the scene
                // color the passes stored.
                const std::array toPresentPass{ upscaled ? TextureBarrier{ .texture = targets.upscaled,
                                                                           .srcStage = Stage::ComputeShader,
                                                                           .srcAccess = Access::ShaderWrite,
                                                                           .dstStage = Stage::FragmentShader,
                                                                           .dstAccess = Access::ShaderRead,
                                                                           .oldLayout = Layout::ShaderWrite,
                                                                           .newLayout = Layout::ShaderRead }
                                                                : TextureBarrier{ .texture = targets.color,
                                                                                  .srcStage = Stage::ColorAttachment,
                                                                                  .srcAccess = Access::ColorAttachmentWrite,
                                                                                  .dstStage = Stage::FragmentShader,
                                                                                  .dstAccess = Access::ShaderRead,
                                                                                  .oldLayout = Layout::ColorAttachment,
                                                                                  .newLayout = Layout::ShaderRead },
                                                TextureBarrier{ .texture = image,
                                                                .dstStage = Stage::ColorAttachment,
                                                                .dstAccess = Access::ColorAttachmentWrite,
                                                                .oldLayout = Layout::Undefined,
                                                                .newLayout = Layout::ColorAttachment } };
                list.barrier({}, {}, toPresentPass);

                // DontCare: the full-screen triangle writes every pixel.
                const std::array presentAttachments{ ColorAttachment{ .texture = image, .load = LoadOp::DontCare } };
                list.beginRenderPass({ .colors = presentAttachments, .area = { 0, 0, extent.width, extent.height }, .label = "present" });
                list.setPipeline(present);
                list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
                list.setScissor({ 0, 0, extent.width, extent.height });
                list.pushRoot(PresentRoot{ .image = uint32_t(targets.presentedView), .sampler = uint32_t(presentSampler) });
                // The pass samples the texture by heap index, which the tracker sees only as a declared access.
                const std::array presentAccesses{ ResourceAccess{ .texture = targets.presented, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
                list.declareAccess(presentAccesses);
                list.draw(3);
                list.endRenderPass();

                overlay.draw(list, image, extent);

                const std::array toPresent{ TextureBarrier{ .texture = image,
                                                            .srcStage = Stage::ColorAttachment,
                                                            .srcAccess = Access::ColorAttachmentWrite,
                                                            .oldLayout = Layout::ColorAttachment,
                                                            .newLayout = Layout::Present } };
                list.barrier({}, {}, toPresent);
            };

            if (twoQueues)
            {
                CommandList c1 = device.acquireCommandList(QueueType::Compute, "cull1");
                recordCull1(c1);
                c1.end();
                CommandList g1 = device.acquireCommandList(QueueType::Graphics, "scene1");
                recordScene1(g1);
                g1.end();
                CommandList c2 = device.acquireCommandList(QueueType::Compute, "pyramid-cull2");
                recordPyramidAndCull2(c2);
                c2.end();
                CommandList g2 = device.acquireCommandList(QueueType::Graphics, "scene2-present");
                recordScene2ToPresent(g2);
                g2.end();

                // A fence wait on a value is also a wait on every value below it that its queue signalled in order, and each fence
                // is signalled by one queue only. The frame's chain, cull1 -> scene1 -> pyramid and cull2 -> scene2, is serial by data;
                // what the queues overlap is this frame's cull1 with the last frame's scene2, present pass and overlay.
                compute.submit(std::array{ c1 }, {}, std::array{ FenceValue{ culled, 2 * f - 1 } });
                graphics.submit(std::array{ g1 }, std::array{ FenceValue{ culled, 2 * f - 1 } }, std::array{ FenceValue{ drawn, f } });
                compute.submit(std::array{ c2 }, std::array{ FenceValue{ drawn, f } }, std::array{ FenceValue{ culled, 2 * f } });
                // This wait joins the compute work into the graphics work before endFrame retires the frame.
                graphics.submit(std::array{ g2 }, std::array{ FenceValue{ culled, 2 * f } });
            }
            else
            {
                CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
                recordCull1(list);
                recordScene1(list);
                recordPyramidAndCull2(list);
                recordScene2ToPresent(list);
                list.end();
                graphics.submit(std::array{ list });
            }
            graphics.present(swapchain.get());
            copiedFrames[slot] = frame;
            previousViewProj = viewProj;
            reset = false;
        },
        // Match the device's frame rotation even when acquiring an image times out; the overlay's window is built here.
        [&](Extent2D extent) {
            ++frame;
            overlay.newFrame(extent);
        }
    );

    overlay.shutdown();
    destroyTargets(device, targets);
    device.destroy(drawn);
    device.destroy(culled);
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
    device.destroy(presentSampler);
    if (plan)
    {
        device.destroy(motionPipeline);
    }
    device.destroy(present);
    device.destroy(reduce);
    device.destroy(cull2);
    device.destroy(cull1);
    device.destroy(composedLibrary);
    device.destroy(library);
    swapchain.destroy();
    destroyDevice(device);
    return 0;
}
