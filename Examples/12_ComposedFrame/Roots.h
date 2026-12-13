//----------------------------------------------------------------------------------------------------------------------
/// @file Roots.h
/// @brief Declares the root structs the present and motion shaders of this example read through rojoRHI::root<T>().
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Common/Math.h"

#include <cstdint>

struct alignas(16) PresentRoot
{
    std::uint32_t image;   // Heap index of the scene color's view.
    std::uint32_t sampler; // The sampler's index.
    std::uint32_t pad0;
    std::uint32_t pad1;
};
static_assert(sizeof(PresentRoot) == 16);

struct alignas(16) MotionRoot
{
    // The shader declares each matrix as four float4 rows because root blocks are flat.
    example::Mat4 toCurrent;  // The jittered clip position to this frame's unjittered one.
    example::Mat4 toPrevious; // The jittered clip position to the last frame's unjittered one.
    std::uint32_t depth;      // Heap index of the depth's view.
    std::uint32_t pad0;
    float size[2]; // The render extent, in texels.
};
static_assert(sizeof(MotionRoot) == 144);
