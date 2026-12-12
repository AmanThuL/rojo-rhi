#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace scene {
    constexpr uint32_t kShapeCount = 8;
    constexpr uint32_t kGroundMesh = kShapeCount;
    constexpr uint32_t kMeshCount = kShapeCount + 1;
    constexpr uint32_t kShapeMaterials = 64;
    constexpr uint32_t kGroundMaterial = kShapeMaterials;
    constexpr uint32_t kMaterialCount = kShapeMaterials + 1;
    constexpr uint32_t kTextureSize = 256;
    constexpr uint32_t kTextureMips = 9;
    constexpr uint32_t kGrid = 255;
    constexpr uint32_t kFieldCount = kGrid * kGrid;
    constexpr uint32_t kInstanceCount = kFieldCount + 1;
    // The portable floor of Limits::maxDrawIndirectCount. Within it, one counted draw can consume every record the
    // cull emits, so no visible instance is dropped and the frame's reuse barrier, whose source is the draw's reads,
    // covers every record written.
    constexpr uint32_t kDrawCountFloor = 65'535;
    static_assert(kInstanceCount <= kDrawCountFloor);

    // Packed as two float4s so natural layout matches across Metal, HLSL and SPIR-V with vector loads.
    struct MeshVertex
    {
        float positionU[4];
        float normalV[4];
    };
    static_assert(sizeof(MeshVertex) == 32);

    struct MeshInfo
    {
        uint32_t indexOffset;
        uint32_t indexCount;
        uint32_t vertexOffset;
        float boundingRadius;
    };
    static_assert(sizeof(MeshInfo) == 16);

    struct Material
    {
        float tint[4];
    };
    static_assert(sizeof(Material) == 16);

    struct Instance
    {
        float positionScale[4];
        float rotationY;
        uint32_t meshIndex;
        uint32_t materialIndex;
        uint32_t pad;
    };
    static_assert(sizeof(Instance) == 32);

    struct MeshSet
    {
        std::vector<MeshVertex> vertices;
        std::vector<uint16_t> indices;
        std::array<MeshInfo, kMeshCount> meshes{};
        std::array<float, kMeshCount> minY{};
    };

    struct MaterialTexture
    {
        std::array<std::vector<uint32_t>, kTextureMips> mips;
    };

    MeshSet buildMeshes();
    Material buildMaterial(uint32_t index);
    MaterialTexture buildMaterialTexture(uint32_t index);
    float terrainHeight(float x, float z);
    std::vector<Instance> buildInstances(const MeshSet& meshSet);
} // namespace scene
