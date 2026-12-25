#include "Common/Example.h"
#include "Shaders.h"

#include <array>
#include <optional>
#include <span>

using namespace rojoRHI;
using example::check;

struct Vertex
{
    float position[4];
    float color[4];
};

// Matches TriangleRoot in Triangle.slang. There is no vertex layout: the shader pulls vertices through
// `vertices`, an address into the frame's upload memory.
struct TriangleRoot
{
    Addr vertices;
    float angle;
    float aspect;
};

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"

int main()
{
    example::Window window("RojoRHI - Triangle", 1280, 720);

    Device device = check(createDevice({ .validation = example::kValidation, .label = "triangle" }), "createDevice");
    Queue graphics = device.queue(QueueType::Graphics);
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kTriangleLibrary, "triangle"), "loadShaderLibrary");
    const std::array colors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline pipeline = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "triangleVertex" }, .fragment = { library, "triangleFragment" }, .colors = colors, .label = "triangle" }
        ),
        "createPipeline"
    );

    const std::array vertices{
        Vertex{ { 0.0f, 0.7f, 0.0f, 1.0f }, { 1.0f, 0.3f, 0.2f, 1.0f } },
        Vertex{ { -0.6f, -0.45f, 0.0f, 1.0f }, { 0.2f, 1.0f, 0.4f, 1.0f } },
        Vertex{ { 0.6f, -0.45f, 0.0f, 1.0f }, { 0.3f, 0.4f, 1.0f, 1.0f } },
    };

    // A swapchain lasts no longer than the surface it presents to. A desktop window keeps one surface; Android takes it away
    // on every pause, and the swapchain goes before the system has the window back. The loop makes one on the next surface.
    const auto makeSwapchain = [&] {
        return check(device.createSwapchain({ .nativeSurface = window.surface(), .format = swapchainFormat, .label = "triangle" }), "createSwapchain");
    };
    std::optional<Swapchain> swapchain;
    window.onSurfaceGoing([&] {
        if (swapchain)
        {
            device.destroy(*swapchain);
            swapchain.reset();
        }
    });

    // A desktop's surface is there from the start; on Android the first one arrives in the loop.
    Extent2D extent = window.extent();
    if (window.surface() != nullptr)
    {
        swapchain = makeSwapchain();
    }
    while (window.poll())
    {
        const Extent2D size = window.extent();
        if (size.width == 0 || size.height == 0)
        {
            continue;
        }
        if (!swapchain)
        {
            // A new swapchain takes the surface's size.
            swapchain = makeSwapchain();
            extent = size;
        }
        else if (size.width != extent.width || size.height != extent.height)
        {
            // A resized window, and on Android a rotated one.
            swapchain->resize(size);
            extent = size;
        }

        // A slot's command lists and upload memory are reused, so this waits for the frame that last used them.
        device.beginFrame();
        const Texture image = swapchain->acquire();
        // No image freed in time; the open frame must still be closed.
        if (image == Texture{})
        {
            device.endFrame();
            continue;
        }

        CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
        // Barriers are invalid inside a render pass, so the image takes its attachment layout first. Undefined
        // discards the old contents, which the clear replaces anyway.
        const std::array toRender{ TextureBarrier{ .texture = image,
                                                   .dstStage = Stage::ColorAttachment,
                                                   .dstAccess = Access::ColorAttachmentWrite,
                                                   .oldLayout = Layout::Undefined,
                                                   .newLayout = Layout::ColorAttachment } };
        list.barrier({}, {}, toRender);

        const std::array attachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .clear = { 0.02f, 0.02f, 0.03f, 1.0f } } };
        list.beginRenderPass({ .colors = attachments, .area = { 0, 0, extent.width, extent.height }, .label = "triangle" });
        list.setPipeline(pipeline);
        list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
        list.setScissor({ 0, 0, extent.width, extent.height });
        // The vertices are uploaded every frame, because an uploadFrameData address is valid only in the frame that made it.
        list.pushRoot(
            TriangleRoot{ .vertices = list.uploadFrameData(std::as_bytes(std::span(vertices))),
                          .angle = float(window.time()),
                          .aspect = float(extent.width) / float(extent.height) }
        );
        list.draw(3);
        list.endRenderPass();

        // present takes the image in Layout::Present, ordered after the pass's color writes.
        const std::array toPresent{ TextureBarrier{ .texture = image,
                                                    .srcStage = Stage::ColorAttachment,
                                                    .srcAccess = Access::ColorAttachmentWrite,
                                                    .oldLayout = Layout::ColorAttachment,
                                                    .newLayout = Layout::Present } };
        list.barrier({}, {}, toPresent);
        list.end();

        graphics.submit(std::array{ list });
        graphics.present(*swapchain);
        device.endFrame();
    }

    device.destroy(pipeline);
    device.destroy(library);
    if (swapchain)
    {
        device.destroy(*swapchain);
    }
    destroyDevice(device);
    return 0;
}
