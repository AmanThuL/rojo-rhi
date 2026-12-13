//----------------------------------------------------------------------------------------------------------------------
/// @file Roots.h
/// @brief Declares the root struct the shaders of this example read through rojoRHI::root<T>().
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Common/Math.h"

#include <rojoRHI/RHI.h>

#include <cstdint>

struct alignas(16) DrawRoot
{
    // The shader declares viewProj as four float4 rows because root blocks are flat.
    example::Mat4 viewProj;
    float cameraPos[4];       // xyz the eye; w the distance fog starts.
    float fogColorEnd[4];     // rgb the fog color; w the distance fog is complete.
    rojoRHI::Addr levels;     // LevelInfo for each level above the resident floor.
    rojoRHI::Addr residency;  // One uint per tile of those levels: nonzero when the tile holds data.
    rojoRHI::Addr feedback;   // One uint per tile: the shader writes 1 to one it wanted.
    std::uint32_t texture;    // Heap index of the sparse texture's view.
    std::uint32_t floorLevel; // First level of the resident floor (the mip tail, or tiles mapped at start), always resident.
    std::uint32_t mipCount;
    std::uint32_t textureSize; // Texels along mip 0.
    std::uint32_t tileWidth;
    std::uint32_t tileHeight;
    std::uint32_t feedbackMask; // A pixel reports its wants when (x & mask) and (y & mask) are both zero.
    float planeSize;            // Meters along each side of the ground plane, which the texture covers once.
    std::uint32_t pad0;
    std::uint32_t pad1;
};
static_assert(sizeof(DrawRoot) == 160);

// The build checks this root against the shader's layout on every target (ShaderLayout.h is generated).
#include "ShaderLayout.h"
