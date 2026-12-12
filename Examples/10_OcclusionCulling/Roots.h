//----------------------------------------------------------------------------------------------------------------------
/// @file Roots.h
/// @brief Declares the root structs the shaders of this example read through rojoRHI::root<T>().
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Common/Math.h"

#include <rojoRHI/RHI.h>

#include <cstdint>

struct alignas(16) CullRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    example::Mat4 viewProj;
    rojoRHI::Addr instances;
    rojoRHI::Addr meshes;
    rojoRHI::Addr meshMeshlets;
    rojoRHI::Addr visibility;
    rojoRHI::Addr records;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr count;
    std::uint32_t instanceCount;
    std::uint32_t pyramidView;
    alignas(8) std::uint32_t pyramidSize[2];
    std::uint32_t mipCount;
    std::uint32_t recordKind;
};
static_assert(sizeof(CullRoot) == 144);

struct alignas(16) PyramidRoot
{
    std::uint32_t sourceView;
    std::uint32_t destinationView;
    alignas(8) std::uint32_t sourceSize[2];
    alignas(8) std::uint32_t destinationSize[2];
    alignas(8) std::uint32_t pad[2];
};
static_assert(sizeof(PyramidRoot) == 32);

struct alignas(16) DrawRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    example::Mat4 viewProj;
    float cameraPos[4];
    float fogColorEnd[4];
    rojoRHI::Addr vertices;
    rojoRHI::Addr meshes;
    rojoRHI::Addr instances;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr materials;
    std::uint32_t materialViewBase;
    std::uint32_t sampler;
};
static_assert(sizeof(DrawRoot) == 144);

struct alignas(16) MeshletRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    example::Mat4 viewProj;
    float cameraPos[4];
    float fogColorEnd[4];
    rojoRHI::Addr instances;
    rojoRHI::Addr meshMeshlets;
    rojoRHI::Addr meshlets;
    rojoRHI::Addr meshletVertices;
    rojoRHI::Addr meshletTriangles;
    rojoRHI::Addr vertices;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr materials;
    std::uint32_t materialViewBase;
    std::uint32_t sampler;
    std::uint32_t testPyramid;
    std::uint32_t pyramidView;
    alignas(8) std::uint32_t pyramidSize[2];
    std::uint32_t mipCount;
    std::uint32_t pad;
};
static_assert(sizeof(MeshletRoot) == 192);

// The build checks these roots against the shaders' layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"
