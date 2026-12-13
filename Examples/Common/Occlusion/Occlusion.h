//----------------------------------------------------------------------------------------------------------------------
/// @file Occlusion.h
/// @brief Declares the shared parts of two-phase occlusion culling: the depth pyramid, cull outputs and visibility.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <array>
#include <cstdint>

namespace occlusion {
    // The depth buffer and the pyramid reduced from it, with the view slots of both reserved in one range.
    struct DepthPyramid
    {
        rojoRHI::Texture depth;
        rojoRHI::Texture pyramid;
        rojoRHI::IndexRange views;
        uint32_t mipCount;
    };

    // The offsets in DepthPyramid::views of the depth view and of the whole pyramid, which the cull shader samples.
    constexpr uint32_t kDepthView = 0;
    constexpr uint32_t kWholePyramidView = 1;

    // One cull phase's outputs: the draw records, the compacted visible instance indices and the record count.
    struct CullBuffers
    {
        rojoRHI::Buffer records;
        rojoRHI::Buffer visibleInstances;
        rojoRHI::Buffer count;
    };

    DepthPyramid createDepthPyramid(rojoRHI::Device device, rojoRHI::Extent2D size);
    void destroyDepthPyramid(rojoRHI::Device device, const DepthPyramid& depth);

    // The records are sized for the selected path's draw record, recordSize bytes each.
    CullBuffers createCullBuffers(rojoRHI::Device device, uint32_t phase, uint64_t recordSize);

    // The per-instance visibility history, zeroed: nothing was visible before the first frame.
    rojoRHI::Buffer createVisibilityBuffer(rojoRHI::Device device);

    // Orders a phase's cull writes before the draw that consumes them.
    std::array<rojoRHI::BufferBarrier, 3> drawBarriers(const CullBuffers& cull, rojoRHI::Stage visibleInstancesStage);

    // Records the reduction of the depth into every pyramid mip with the reduce pipeline, one dispatch and one barrier a mip.
    void buildPyramid(
        rojoRHI::CommandList list, rojoRHI::Pipeline reduce, const DepthPyramid& depth, rojoRHI::Extent2D extent, rojoRHI::Stage pyramidReadStages
    );
} // namespace occlusion
