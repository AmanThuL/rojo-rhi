//----------------------------------------------------------------------------------------------------------------------
/// @file VertexPath.cpp
/// @brief Builds the scene pipeline and records a counted indirect vertex draw.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Occlusion/VertexPath.h"

#include "Common/Example.h"
#include "Common/Scene/Scene.h"
#include "Common/Occlusion/Roots.h"

#include <array>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;

namespace occlusion {
VertexPath::VertexPath(Device device, ShaderLibrary library, const SceneResources& scene, Format colorFormat) : m_device(device), m_scene(scene)
{
    const std::array colors{ ColorTarget{ .format = colorFormat } };
    m_pipeline = check(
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
}

void VertexPath::draw(CommandList list, Extent2D extent, const Mat4& viewProj, Vec3 eye, ClearColor sky, const CullBuffers& cull)
{
    list.setPipeline(m_pipeline);
    list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
    list.setScissor({ 0, 0, extent.width, extent.height });
    list.pushRoot(
        DrawRoot{ .viewProj = viewProj,
                  .cameraPos = { eye.x, eye.y, eye.z, 120.0f },
                  .fogColorEnd = { sky.r, sky.g, sky.b, 380.0f },
                  .vertices = m_device.address(m_scene.vertices),
                  .meshes = m_device.address(m_scene.meshes),
                  .instances = m_device.address(m_scene.instances),
                  .visibleInstances = m_device.address(cull.visibleInstances),
                  .materials = m_device.address(m_scene.materials),
                  .materialViewBase = m_scene.materialViews.base,
                  .sampler = uint32_t(m_scene.sampler) }
    );
    // The tracker cannot see the vertex shader's address-based read of the compacted instance indices.
    const std::array drawAccesses{ ResourceAccess{ .buffer = cull.visibleInstances, .stage = Stage::VertexShader, .access = Access::ShaderRead } };
    list.declareAccess(drawAccesses);
    // Without the indirect count every record is drawn (Common/Example.h); the caller zeroed those the cull did not write.
    const Addr count = m_device.capabilities().indirectDrawCount ? m_device.address(cull.count) : Addr{};
    list.drawIndexedIndirect(m_scene.indices, IndexType::UInt16, m_device.address(cull.records), scene::kInstanceCount, count);
}

void VertexPath::destroy()
{
    m_device.destroy(m_pipeline);
}
} // namespace occlusion
