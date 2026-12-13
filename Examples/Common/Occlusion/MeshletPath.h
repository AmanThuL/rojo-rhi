//----------------------------------------------------------------------------------------------------------------------
/// @file MeshletPath.h
/// @brief Declares the meshlet pipeline, CPU meshlet builder and indirect task draw.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Common/Math.h"
#include "Common/Scene/Scene.h"
#include "Common/Occlusion/VertexPath.h"

#include <rojoRHI/RHI.h>

#include <cstdint>

namespace occlusion {
class MeshletPath
{
  public:
    struct SceneResources
    {
        rojoRHI::Buffer vertices;
        rojoRHI::Buffer instances;
        rojoRHI::Buffer materials;
        rojoRHI::IndexRange materialViews;
        rojoRHI::SamplerIndex sampler;
    };

    struct Pyramid
    {
        rojoRHI::Texture texture;
        uint32_t view = 0;
        rojoRHI::Extent2D size;
        uint32_t mipCount = 0;
    };

    MeshletPath(
        rojoRHI::Device device,
        rojoRHI::ShaderLibrary geometry,
        rojoRHI::ShaderLibrary shading,
        const SceneResources& scene,
        const scene::MeshSet& meshSet,
        rojoRHI::Format colorFormat = rojoRHI::Format::BGRA8Unorm
    );

    rojoRHI::Buffer meshMeshlets() const
    {
        return m_meshMeshlets;
    }

    uint32_t maxTaskGroups() const
    {
        return m_maxTaskGroups;
    }

    void draw(
        rojoRHI::CommandList list, rojoRHI::Extent2D extent, const example::Mat4& viewProj, example::Vec3 eye, rojoRHI::ClearColor sky, const CullBuffers& cull
    );
    void draw(
        rojoRHI::CommandList list,
        rojoRHI::Extent2D extent,
        const example::Mat4& viewProj,
        example::Vec3 eye,
        rojoRHI::ClearColor sky,
        const CullBuffers& cull,
        const Pyramid& pyramid
    );
    void destroy();

  private:
    rojoRHI::Device m_device;
    SceneResources m_scene;
    rojoRHI::Pipeline m_pipeline;
    rojoRHI::Buffer m_meshMeshlets;
    rojoRHI::Buffer m_meshlets;
    rojoRHI::Buffer m_meshletVertices;
    rojoRHI::Buffer m_meshletTriangles;
    uint32_t m_maxTaskGroups = 0;
};
} // namespace occlusion
