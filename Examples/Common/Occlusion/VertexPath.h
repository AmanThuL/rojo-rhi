//----------------------------------------------------------------------------------------------------------------------
/// @file VertexPath.h
/// @brief Declares the vertex pipeline and counted draw for both occlusion passes.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Common/Math.h"
#include "Common/Occlusion/Occlusion.h"

#include <rojoRHI/RHI.h>

namespace occlusion {
class VertexPath
{
  public:
    struct SceneResources
    {
        rojoRHI::Buffer vertices;
        rojoRHI::Buffer indices;
        rojoRHI::Buffer meshes;
        rojoRHI::Buffer instances;
        rojoRHI::Buffer materials;
        rojoRHI::IndexRange materialViews;
        rojoRHI::SamplerIndex sampler;
    };

    VertexPath(
        rojoRHI::Device device,
        rojoRHI::ShaderLibrary library,
        const SceneResources& scene,
        rojoRHI::Format colorFormat = rojoRHI::Format::BGRA8Unorm
    );
    void draw(
        rojoRHI::CommandList list, rojoRHI::Extent2D extent, const example::Mat4& viewProj, example::Vec3 eye, rojoRHI::ClearColor sky, const CullBuffers& cull
    );
    void destroy();

  private:
    rojoRHI::Device m_device;
    SceneResources m_scene;
    rojoRHI::Pipeline m_pipeline;
};
} // namespace occlusion
