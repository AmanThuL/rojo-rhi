#include "Common/Example.h"
#include "Common/Math.h"
#include "Common/Overlay.h"
#include "Shaders.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace rojoRHI;
using example::check;
using example::Mat4;

struct SceneRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    Mat4 viewProj;
    // The shader declares previousViewProj as four float4 rows because root blocks are flat.
    Mat4 previousViewProj;
    float jitter[2];
    float time;
    float previousTime;
    float inputSize[2];
    // C++ rounds the struct to 160 bytes through Mat4's 16-byte alignment; Slang's natural layout ends it at 152
    // without the pads, so the pads make both 160.
    uint32_t pad0;
    uint32_t pad1;
};

struct alignas(16) PresentRoot
{
    uint32_t image;
    uint32_t sampler;
    uint32_t pad0;
    uint32_t pad1;
};

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

struct Targets
{
    Extent2D input;
    Extent2D output;
    Texture color;
    Texture motion;
    Texture depth;
    Texture upscaled;
    ViewIndex upscaledView;
    Upscaler upscaler;
};

constexpr uint32_t kCubeCount = 24 * 24;

float halton(uint32_t index, uint32_t base)
{
    float fraction = 1.0f;
    float result = 0.0f;
    for (; index > 0; index /= base)
    {
        fraction /= float(base);
        result += fraction * float(index % base);
    }
    return result;
}

Targets createTargets(Device device, Extent2D output, float scale)
{
    // Rounded up, so an odd output does not fall below the upscaler's smallest scale, and kept within [1, output].
    const auto axis = [&](uint32_t size) { return std::clamp(uint32_t(std::ceil(double(size) * double(scale))), 1u, size); };
    const Extent2D input{ axis(output.width), axis(output.height) };
    const auto texture = [&](Format format, Extent2D extent, TextureUsage usage, const char* label) {
        return check(device.createTexture({ .format = format, .extent = { extent.width, extent.height, 1 }, .usage = usage, .label = label }), "createTexture");
    };

    Targets targets{ .input = input, .output = output };
    targets.color = texture(Format::RGBA16Float, input, TextureUsage::RenderTarget | TextureUsage::Sampled, "color");
    targets.motion = texture(Format::RG16Float, input, TextureUsage::RenderTarget | TextureUsage::Sampled, "motion");
    targets.depth = texture(Format::D32Float, input, TextureUsage::DepthStencil | TextureUsage::Sampled, "depth");
    // MetalFX can require render-target usage of its output, so it takes RenderTarget beside Storage.
    targets.upscaled = texture(Format::RGBA16Float, output, TextureUsage::Storage | TextureUsage::RenderTarget | TextureUsage::Sampled, "upscaled");
    targets.upscaledView = check(device.createView(targets.upscaled, {}), "createView");
    // ReversedDepth matches the reverse-Z projection and its 0 depth clear; HDR, because the color input is scene-linear.
    targets.upscaler = check(
        device.createUpscaler({ .input = input, .output = output, .flags = UpscalerFlags::HDR | UpscalerFlags::ReversedDepth, .label = "upscaler" }),
        "createUpscaler"
    );
    return targets;
}

void destroyTargets(Device device, const Targets& targets)
{
    device.destroy(targets.upscaler);
    device.destroy(targets.upscaledView);
    device.destroy(targets.upscaled);
    device.destroy(targets.depth);
    device.destroy(targets.motion);
    device.destroy(targets.color);
}

int main()
{
    example::Window window("RojoRHI - Temporal Upscaling", 1280, 720);

    Device device = check(createDevice({ .validation = example::kValidation, .scopeTimings = true, .label = "upscaling" }), "createDevice");
    // createTargets leaves the kind at `Auto`, which picks the first kind listed other than XeSS.
    const auto upscalers = device.capabilities().upscalers;
    const auto support = std::ranges::find_if(upscalers, [](const UpscalerSupport& entry) { return entry.kind != UpscalerKind::XeSS; });
    if (support == upscalers.end())
    {
        std::fprintf(stderr, "this device has no temporal upscaler that Auto picks\n");
        destroyDevice(device);
        return 1;
    }
    const float scale = std::clamp(0.5f, support->minInputScale, support->maxInputScale);

    Queue graphics = device.queue(QueueType::Graphics);
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    example::WindowSwapchain swapchain(window, device, { .format = swapchainFormat, .label = "upscaling" });
    example::Overlay overlay(window, device, swapchainFormat);

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kUpscalingLibrary, "upscaling"), "loadShaderLibrary");
    const std::array sceneColors{ ColorTarget{ .format = Format::RGBA16Float }, ColorTarget{ .format = Format::RG16Float } };
    Pipeline scene = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "sceneVertex" },
                                  .fragment = { library, "sceneFragment" },
                                  .depthStencil = { .depthTest = true, .depthWrite = true },
                                  .colors = sceneColors,
                                  .depthFormat = Format::D32Float,
                                  .label = "scene" }
        ),
        "createPipeline"
    );
    const std::array presentColors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline present = check(
        device.createPipeline(
            GraphicsPipelineDesc{
                .vertex = { library, "presentVertex" }, .fragment = { library, "presentFragment" }, .colors = presentColors, .label = "present" }
        ),
        "createPipeline"
    );
    const SamplerIndex sampler = check(device.createSampler({ .address = SamplerAddress::ClampToEdge }), "createSampler");

    Targets targets = createTargets(device, window.extent(), scale);
    std::printf("rendering %ux%u, upscaling to %ux%u\n", targets.input.width, targets.input.height, targets.output.width, targets.output.height);

    Mat4 previousViewProj{};
    float previousTime = 0.0f;
    bool reset = true;
    uint64_t frame = 0;
    example::runFrames(
        window,
        device,
        swapchain,
        targets.output,
        [&](Extent2D size) {
            // Deferred like every destroy. The new upscaler has no history, hence the reset.
            destroyTargets(device, targets);
            targets = createTargets(device, size, scale);
            reset = true;
        },
        [&](Texture image, Extent2D extent) {
            overlay.capture();
            ++frame;

            const float time = float(window.time());
            const example::Camera camera{ .eye = { 16.0f * std::cos(0.1f * time), 7.0f, 16.0f * std::sin(0.1f * time) },
                                          .target = { 0.0f, 0.0f, 0.0f },
                                          .fovY = 0.9f };
            const Mat4 viewProj = camera.viewProjection(float(extent.width) / float(extent.height));
            // An 8-frame Halton(2, 3) sequence in input texels, within (-0.5, 0.5) and positive down, as UpscaleParams takes it.
            const float jitterX = halton(uint32_t(frame % 8) + 1, 2) - 0.5f;
            const float jitterY = halton(uint32_t(frame % 8) + 1, 3) - 0.5f;
            // With no history, the previous matrix and time are this frame's, so the first motion is zero.
            if (reset)
            {
                previousViewProj = viewProj;
                previousTime = time;
            }

            CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
            overlay.prepare(list);
            // The last frame's upscale read these in the compute stage; the pass must not overwrite them before it has.
            const std::array toScene{ TextureBarrier{ .texture = targets.color,
                                                      .srcStage = Stage::ComputeShader,
                                                      .dstStage = Stage::ColorAttachment,
                                                      .dstAccess = Access::ColorAttachmentWrite,
                                                      .oldLayout = Layout::Undefined,
                                                      .newLayout = Layout::ColorAttachment },
                                      TextureBarrier{ .texture = targets.motion,
                                                      .srcStage = Stage::ComputeShader,
                                                      .dstStage = Stage::ColorAttachment,
                                                      .dstAccess = Access::ColorAttachmentWrite,
                                                      .oldLayout = Layout::Undefined,
                                                      .newLayout = Layout::ColorAttachment },
                                      TextureBarrier{ .texture = targets.depth,
                                                      .srcStage = Stage::ComputeShader,
                                                      .dstStage = Stage::DepthStencil,
                                                      .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                                      .oldLayout = Layout::Undefined,
                                                      .newLayout = Layout::DepthStencilWrite } };
            list.barrier({}, {}, toScene);

            const std::array sceneAttachments{ ColorAttachment{ .texture = targets.color, .load = LoadOp::Clear, .clear = { 0.02f, 0.025f, 0.04f, 1.0f } },
                                               ColorAttachment{ .texture = targets.motion, .load = LoadOp::Clear } };
            list.beginRenderPass(
                { .colors = sceneAttachments,
                  .depth = { .texture = targets.depth, .load = LoadOp::Clear, .clearDepth = 0.0f },
                  .area = { 0, 0, targets.input.width, targets.input.height },
                  .label = "scene" }
            );
            list.setPipeline(scene);
            list.setViewport({ .width = float(targets.input.width), .height = float(targets.input.height) });
            list.setScissor({ 0, 0, targets.input.width, targets.input.height });
            // The jitter again as an NDC offset: 2/size per texel, y negated because texels count down and NDC up.
            list.pushRoot(
                SceneRoot{ .viewProj = viewProj,
                           .previousViewProj = previousViewProj,
                           .jitter = { 2.0f * jitterX / float(targets.input.width), -2.0f * jitterY / float(targets.input.height) },
                           .time = time,
                           .previousTime = previousTime,
                           .inputSize = { float(targets.input.width), float(targets.input.height) } }
            );
            list.draw(36, kCubeCount);
            list.endRenderPass();

            // The upscaler runs as compute work, reading its inputs in ShaderRead and writing its output in ShaderWrite;
            // the output's srcStage orders it after the last frame's tonemap pass read it.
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
                                        TextureBarrier{ .texture = targets.depth,
                                                        .srcStage = Stage::DepthStencil,
                                                        .srcAccess = Access::DepthStencilWrite,
                                                        .dstStage = Stage::ComputeShader,
                                                        .dstAccess = Access::ShaderRead,
                                                        .oldLayout = Layout::DepthStencilWrite,
                                                        .newLayout = Layout::ShaderRead },
                                        TextureBarrier{ .texture = targets.upscaled,
                                                        .srcStage = Stage::FragmentShader,
                                                        .dstStage = Stage::ComputeShader,
                                                        .dstAccess = Access::ShaderWrite,
                                                        .oldLayout = Layout::Undefined,
                                                        .newLayout = Layout::ShaderWrite } };
            list.barrier({}, {}, toUpscale);

            list.upscale(
                targets.upscaler,
                UpscaleParams{ .color = targets.color,
                               .depth = targets.depth,
                               .motion = targets.motion,
                               .output = targets.upscaled,
                               .jitterX = jitterX,
                               .jitterY = jitterY,
                               .reset = reset,
                               .label = "upscale" }
            );

            const std::array toPresentPass{ TextureBarrier{ .texture = targets.upscaled,
                                                            .srcStage = Stage::ComputeShader,
                                                            .srcAccess = Access::ShaderWrite,
                                                            .dstStage = Stage::FragmentShader,
                                                            .dstAccess = Access::ShaderRead,
                                                            .oldLayout = Layout::ShaderWrite,
                                                            .newLayout = Layout::ShaderRead },
                                            TextureBarrier{ .texture = image,
                                                            .dstStage = Stage::ColorAttachment,
                                                            .dstAccess = Access::ColorAttachmentWrite,
                                                            .oldLayout = Layout::Undefined,
                                                            .newLayout = Layout::ColorAttachment } };
            list.barrier({}, {}, toPresentPass);

            // DontCare: the full-screen triangle writes every pixel.
            const std::array presentAttachments{ ColorAttachment{ .texture = image, .load = LoadOp::DontCare } };
            list.beginRenderPass({ .colors = presentAttachments, .area = { 0, 0, extent.width, extent.height }, .label = "tonemap" });
            list.setPipeline(present);
            list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
            list.setScissor({ 0, 0, extent.width, extent.height });
            list.pushRoot(PresentRoot{ .image = uint32_t(targets.upscaledView), .sampler = uint32_t(sampler) });
            // The pass samples `upscaled` by heap index, which the tracker sees only as a declared access.
            const std::array presentAccesses{ ResourceAccess{ .texture = targets.upscaled, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
            list.declareAccess(presentAccesses);
            list.draw(3);
            list.endRenderPass();

            overlay.draw(list, image, targets.output);

            const std::array toPresent{ TextureBarrier{ .texture = image,
                                                        .srcStage = Stage::ColorAttachment,
                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::ColorAttachment,
                                                        .newLayout = Layout::Present } };
            list.barrier({}, {}, toPresent);
            list.end();

            graphics.submit(std::array{ list });
            graphics.present(swapchain.get());

            previousViewProj = viewProj;
            previousTime = time;
            reset = false;
        },
        [&](Extent2D) { overlay.newFrame(targets.output); }
    );

    overlay.shutdown();
    destroyTargets(device, targets);
    device.destroy(sampler);
    device.destroy(present);
    device.destroy(scene);
    device.destroy(library);
    swapchain.destroy();
    destroyDevice(device);
    return 0;
}
