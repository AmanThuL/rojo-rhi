//----------------------------------------------------------------------------------------------------------------------
/// @file MeshletPath.cpp
/// @brief Builds meshlets on the CPU and records a counted indirect mesh-task draw.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Occlusion/MeshletPath.h"

#include "Common/Example.h"
#include "Common/Occlusion/Roots.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;

namespace occlusion {
namespace {
    constexpr uint32_t kMaxMeshletVertices = 64;
    constexpr uint32_t kMaxMeshletTriangles = 124;
    constexpr uint32_t kTaskGroupSize = 32;
    constexpr uint8_t kInvalidLocal = 0xFFu;

    struct alignas(16) MeshMeshlets
    {
        uint32_t firstMeshlet;
        uint32_t meshletCount;
        uint32_t pad[2];
    };
    static_assert(sizeof(MeshMeshlets) == 16);

    struct alignas(16) Meshlet
    {
        float centerRadius[4];
        float coneAxisCutoff[4];
        uint32_t vertexOffset;
        uint32_t vertexCount;
        uint32_t triangleOffset;
        uint32_t triangleCount;
    };
    static_assert(sizeof(Meshlet) == 48);

    struct BuiltMeshlets
    {
        std::array<MeshMeshlets, scene::kMeshCount> meshMeshlets{};
        std::vector<Meshlet> meshlets;
        std::vector<uint32_t> vertices;
        std::vector<uint32_t> triangles;
        uint32_t maxTaskGroups = 0;
    };

    BuiltMeshlets buildMeshlets(const scene::MeshSet& meshSet)
    {
        BuiltMeshlets built;
        std::vector<uint8_t> localIndex(meshSet.vertices.size(), kInvalidLocal);
        std::vector<uint32_t> currentVertices;
        std::vector<uint32_t> currentTriangles;
        std::vector<Vec3> triNormals;
        currentVertices.reserve(kMaxMeshletVertices);
        currentTriangles.reserve(kMaxMeshletTriangles);
        triNormals.reserve(kMaxMeshletTriangles);

        const auto posOf = [&](uint32_t absVertex) -> Vec3 {
            const auto& p = meshSet.vertices[absVertex].positionU;
            return { p[0], p[1], p[2] };
        };

        const auto flush = [&]() {
            Vec3 minP = posOf(currentVertices.front());
            Vec3 maxP = minP;
            for (const uint32_t absVertex : currentVertices)
            {
                const Vec3 p = posOf(absVertex);
                minP.x = std::min(minP.x, p.x);
                minP.y = std::min(minP.y, p.y);
                minP.z = std::min(minP.z, p.z);
                maxP.x = std::max(maxP.x, p.x);
                maxP.y = std::max(maxP.y, p.y);
                maxP.z = std::max(maxP.z, p.z);
            }
            const Vec3 center = 0.5f * (minP + maxP);
            float maxRadiusSq = 0.0f;
            for (const uint32_t absVertex : currentVertices)
            {
                const Vec3 d = posOf(absVertex) - center;
                maxRadiusSq = std::max(maxRadiusSq, example::dot(d, d));
            }
            const float radius = std::sqrt(maxRadiusSq);

            triNormals.clear();
            Vec3 axisSum{};
            for (const uint32_t packed : currentTriangles)
            {
                const Vec3 p0 = posOf(currentVertices[packed & 0xFFu]);
                const Vec3 p1 = posOf(currentVertices[(packed >> 8) & 0xFFu]);
                const Vec3 p2 = posOf(currentVertices[(packed >> 16) & 0xFFu]);
                const Vec3 n = example::cross(p1 - p0, p2 - p0);
                const float lenSq = example::dot(n, n);
                // Degenerate triangles (such as UV-sphere pole caps) contribute no normal.
                if (lenSq <= 1e-12f)
                {
                    continue;
                }
                const Vec3 unitN = n * (1.0f / std::sqrt(lenSq));
                triNormals.push_back(unitN);
                axisSum = axisSum + unitN;
            }

            Vec3 axis{ 0.0f, 1.0f, 0.0f };
            // Cutoff 1 disables the cone test when normals span a wide spread or sum to zero.
            float cutoff = 1.0f;
            const float axisLenSq = example::dot(axisSum, axisSum);
            if (!triNormals.empty() && axisLenSq > 1e-12f)
            {
                axis = axisSum * (1.0f / std::sqrt(axisLenSq));
                float minDp = 1.0f;
                for (const Vec3& triN : triNormals)
                {
                    minDp = std::min(minDp, example::dot(triN, axis));
                }
                if (minDp > 0.1f)
                {
                    cutoff = std::sqrt(std::max(0.0f, 1.0f - minDp * minDp));
                }
            }

            const auto vertexOffset = uint32_t(built.vertices.size());
            const auto triangleOffset = uint32_t(built.triangles.size());
            built.vertices.insert(built.vertices.end(), currentVertices.begin(), currentVertices.end());
            built.triangles.insert(built.triangles.end(), currentTriangles.begin(), currentTriangles.end());
            built.meshlets.push_back(
                Meshlet{ .centerRadius = { center.x, center.y, center.z, radius },
                         .coneAxisCutoff = { axis.x, axis.y, axis.z, cutoff },
                         .vertexOffset = vertexOffset,
                         .vertexCount = uint32_t(currentVertices.size()),
                         .triangleOffset = triangleOffset,
                         .triangleCount = uint32_t(currentTriangles.size()) }
            );

            for (const uint32_t absVertex : currentVertices)
            {
                localIndex[absVertex] = kInvalidLocal;
            }
            currentVertices.clear();
            currentTriangles.clear();
        };

        for (uint32_t m = 0; m < scene::kMeshCount; ++m)
        {
            const scene::MeshInfo& info = meshSet.meshes[m];
            const auto firstMeshlet = uint32_t(built.meshlets.size());
            const uint32_t triangleCount = info.indexCount / 3u;
            for (uint32_t t = 0; t < triangleCount; ++t)
            {
                const uint32_t v0 = info.vertexOffset + meshSet.indices[info.indexOffset + 3u * t];
                const uint32_t v1 = info.vertexOffset + meshSet.indices[info.indexOffset + 3u * t + 1u];
                const uint32_t v2 = info.vertexOffset + meshSet.indices[info.indexOffset + 3u * t + 2u];

                uint32_t added = 0;
                if (localIndex[v0] == kInvalidLocal)
                {
                    ++added;
                }
                if (v1 != v0 && localIndex[v1] == kInvalidLocal)
                {
                    ++added;
                }
                if (v2 != v0 && v2 != v1 && localIndex[v2] == kInvalidLocal)
                {
                    ++added;
                }

                if (!currentTriangles.empty() && (currentVertices.size() + added > kMaxMeshletVertices || currentTriangles.size() + 1 > kMaxMeshletTriangles))
                {
                    flush();
                }

                const auto addLocal = [&](uint32_t absVertex) -> uint8_t {
                    uint8_t& slot = localIndex[absVertex];
                    if (slot == kInvalidLocal)
                    {
                        slot = uint8_t(currentVertices.size());
                        currentVertices.push_back(absVertex);
                    }
                    return slot;
                };
                const uint8_t l0 = addLocal(v0);
                const uint8_t l1 = addLocal(v1);
                const uint8_t l2 = addLocal(v2);
                currentTriangles.push_back(uint32_t(l0) | (uint32_t(l1) << 8) | (uint32_t(l2) << 16));
            }
            if (!currentTriangles.empty())
            {
                flush();
            }

            const uint32_t meshletCount = uint32_t(built.meshlets.size()) - firstMeshlet;
            built.meshMeshlets[m] = MeshMeshlets{ .firstMeshlet = firstMeshlet, .meshletCount = meshletCount };
            built.maxTaskGroups = std::max(built.maxTaskGroups, (meshletCount + kTaskGroupSize - 1u) / kTaskGroupSize);
        }

        return built;
    }
} // namespace

MeshletPath::MeshletPath(
    Device device, ShaderLibrary geometry, ShaderLibrary shading, const SceneResources& scene, const scene::MeshSet& meshSet, Format colorFormat
)
    : m_device(device), m_scene(scene)
{
    const BuiltMeshlets built = buildMeshlets(meshSet);
    m_maxTaskGroups = built.maxTaskGroups;

    m_meshMeshlets = check(
        device.createBuffer(
            { .size = built.meshMeshlets.size() * sizeof(MeshMeshlets), .label = "mesh-meshlets" }, std::as_bytes(std::span(built.meshMeshlets))
        ),
        "createBuffer"
    );
    m_meshlets = check(
        device.createBuffer({ .size = built.meshlets.size() * sizeof(Meshlet), .label = "meshlets" }, std::as_bytes(std::span(built.meshlets))), "createBuffer"
    );
    m_meshletVertices = check(
        device.createBuffer({ .size = built.vertices.size() * sizeof(uint32_t), .label = "meshlet-vertices" }, std::as_bytes(std::span(built.vertices))),
        "createBuffer"
    );
    m_meshletTriangles = check(
        device.createBuffer({ .size = built.triangles.size() * sizeof(uint32_t), .label = "meshlet-triangles" }, std::as_bytes(std::span(built.triangles))),
        "createBuffer"
    );

    const std::array colors{ ColorTarget{ .format = colorFormat } };
    m_pipeline = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .task = { geometry, "meshletTask" },
                                  .mesh = { geometry, "meshletMesh" },
                                  .fragment = { shading, "meshletFragment" },
                                  .raster = { .cull = CullMode::Back },
                                  .depthStencil = { .depthTest = true, .depthWrite = true },
                                  .colors = colors,
                                  .depthFormat = Format::D32Float,
                                  .label = "scene-meshlets" }
        ),
        "createPipeline"
    );
}

void MeshletPath::draw(CommandList list, Extent2D extent, const Mat4& viewProj, Vec3 eye, ClearColor sky, const CullBuffers& cull)
{
    draw(list, extent, viewProj, eye, sky, cull, {});
}

void MeshletPath::draw(CommandList list, Extent2D extent, const Mat4& viewProj, Vec3 eye, ClearColor sky, const CullBuffers& cull, const Pyramid& pyramid)
{
    // The first pass passes no pyramid: a default Pyramid has no mips.
    const bool testPyramid = pyramid.mipCount != 0;
    list.setPipeline(m_pipeline);
    list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
    list.setScissor({ 0, 0, extent.width, extent.height });
    list.pushRoot(
        MeshletRoot{ .viewProj = viewProj,
                     .cameraPos = { eye.x, eye.y, eye.z, 120.0f },
                     .fogColorEnd = { sky.r, sky.g, sky.b, 380.0f },
                     .instances = m_device.address(m_scene.instances),
                     .meshMeshlets = m_device.address(m_meshMeshlets),
                     .meshlets = m_device.address(m_meshlets),
                     .meshletVertices = m_device.address(m_meshletVertices),
                     .meshletTriangles = m_device.address(m_meshletTriangles),
                     .vertices = m_device.address(m_scene.vertices),
                     .visibleInstances = m_device.address(cull.visibleInstances),
                     .materials = m_device.address(m_scene.materials),
                     .materialViewBase = m_scene.materialViews.base,
                     .sampler = uint32_t(m_scene.sampler),
                     .testPyramid = testPyramid ? 1u : 0u,
                     .pyramidView = testPyramid ? pyramid.view : 0u,
                     .pyramidSize = { testPyramid ? pyramid.size.width : 0u, testPyramid ? pyramid.size.height : 0u },
                     .mipCount = testPyramid ? pyramid.mipCount : 0u }
    );
    // Address-based reads in the task and mesh stages are invisible to the tracker.
    const std::array drawAccesses{
        ResourceAccess{ .buffer = cull.visibleInstances, .stage = Stage::TaskShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_scene.instances, .stage = Stage::TaskShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_meshMeshlets, .stage = Stage::TaskShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_meshlets, .stage = Stage::TaskShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_scene.instances, .stage = Stage::MeshShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_meshlets, .stage = Stage::MeshShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_meshletVertices, .stage = Stage::MeshShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_meshletTriangles, .stage = Stage::MeshShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = m_scene.vertices, .stage = Stage::MeshShader, .access = Access::ShaderRead },
    };
    list.declareAccess(drawAccesses);
    if (testPyramid)
    {
        const std::array pyramidAccess{
            ResourceAccess{ .texture = pyramid.texture, .stage = Stage::TaskShader, .access = Access::ShaderRead },
        };
        list.declareAccess(pyramidAccess);
    }
    list.drawMeshTasksIndirect(m_device.address(cull.records), scene::kInstanceCount, m_device.address(cull.count));
}

void MeshletPath::destroy()
{
    m_device.destroy(m_pipeline);
    m_device.destroy(m_meshletTriangles);
    m_device.destroy(m_meshletVertices);
    m_device.destroy(m_meshlets);
    m_device.destroy(m_meshMeshlets);
}
} // namespace occlusion
