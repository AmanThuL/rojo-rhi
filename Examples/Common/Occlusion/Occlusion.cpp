//----------------------------------------------------------------------------------------------------------------------
/// @file Occlusion.cpp
/// @brief Creates the depth pyramid, the cull outputs and the visibility history, and records the pyramid reduction.
//----------------------------------------------------------------------------------------------------------------------
#include "Common/Occlusion/Occlusion.h"

#include "Common/Example.h"
#include "Common/Occlusion/Roots.h"
#include "Common/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <format>
#include <span>
#include <vector>

using namespace rojoRHI;
using example::check;

namespace occlusion {
    namespace {
        uint32_t sampledMipView(uint32_t mip)
        {
            return 2 + 2 * mip;
        }

        uint32_t storageMipView(uint32_t mip)
        {
            return sampledMipView(mip) + 1;
        }
    } // namespace

    DepthPyramid createDepthPyramid(Device device, Extent2D size)
    {
        const uint32_t mipCount = std::bit_width(std::max(size.width, size.height));
        const Texture depth = check(
            device.createTexture(
                { .format = Format::D32Float,
                  .extent = { size.width, size.height, 1 },
                  .usage = TextureUsage::DepthStencil | TextureUsage::Sampled,
                  .label = "depth" }
            ),
            "createTexture"
        );
        const Texture pyramid = check(
            device.createTexture(
                { .format = Format::R32Float,
                  .extent = { size.width, size.height, 1 },
                  .mips = mipCount,
                  .usage = TextureUsage::Sampled | TextureUsage::Storage,
                  .label = "depth-pyramid" }
            ),
            "createTexture"
        );
        const IndexRange views = check(device.reserveViews(sampledMipView(mipCount)), "reserveViews");
        device.writeView(views, kDepthView, depth, { .aspect = TextureAspect::Depth });
        device.writeView(views, kWholePyramidView, pyramid, {});
        for (uint32_t mip = 0; mip < mipCount; ++mip)
        {
            const SubresourceRange range{ .baseMip = mip, .mipCount = 1 };
            device.writeView(views, sampledMipView(mip), pyramid, { .range = range });
            device.writeView(views, storageMipView(mip), pyramid, { .range = range, .usage = TextureUsage::Storage });
        }
        return { depth, pyramid, views, mipCount };
    }

    void destroyDepthPyramid(Device device, const DepthPyramid& depth)
    {
        // Release the views before their textures; both releases wait for the frames that used them.
        device.release(depth.views);
        device.destroy(depth.pyramid);
        device.destroy(depth.depth);
    }

    CullBuffers createCullBuffers(Device device, uint32_t phase, uint64_t recordSize)
    {
        // The draw consumes records and count as indirect arguments and visibleInstances as its compacted instance indices.
        // Records are sized for the selected path's record, so the draw's reads span every byte the cull writes and the
        // frame's reuse barrier, whose source is those reads, orders each write after the last frame's.
        const Buffer records = check(
            device.createBuffer(
                { .size = scene::kInstanceCount * recordSize,
                  .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs,
                  .label = std::format("records.{}", phase) }
            ),
            "createBuffer"
        );
        const Buffer visibleInstances = check(
            device.createBuffer(
                { .size = scene::kInstanceCount * sizeof(uint32_t), .usage = BufferUsage::ShaderWrite, .label = std::format("visible-instances.{}", phase) }
            ),
            "createBuffer"
        );
        const Buffer count = check(
            device.createBuffer(
                { .size = sizeof(uint32_t), .usage = BufferUsage::ShaderWrite | BufferUsage::IndirectArgs, .label = std::format("count.{}", phase) }
            ),
            "createBuffer"
        );
        return { records, visibleInstances, count };
    }

    Buffer createVisibilityBuffer(Device device)
    {
        // The visibility history starts all zero: nothing was visible last frame.
        const std::vector<uint32_t> initialVisibility(scene::kInstanceCount);
        return check(
            device.createBuffer(
                { .size = initialVisibility.size() * sizeof(uint32_t), .usage = BufferUsage::ShaderWrite, .label = "visibility" },
                std::as_bytes(std::span(initialVisibility))
            ),
            "createBuffer"
        );
    }

    std::array<BufferBarrier, 3> drawBarriers(const CullBuffers& cull, Stage visibleInstancesStage)
    {
        return {
            BufferBarrier{ .buffer = cull.records,
                           .srcStage = Stage::ComputeShader,
                           .srcAccess = Access::ShaderWrite,
                           .dstStage = Stage::IndirectArgs,
                           .dstAccess = Access::IndirectArgs },
            BufferBarrier{ .buffer = cull.visibleInstances,
                           .srcStage = Stage::ComputeShader,
                           .srcAccess = Access::ShaderWrite,
                           .dstStage = visibleInstancesStage,
                           .dstAccess = Access::ShaderRead },
            BufferBarrier{ .buffer = cull.count,
                           .srcStage = Stage::ComputeShader,
                           .srcAccess = Access::ShaderWrite,
                           .dstStage = Stage::IndirectArgs,
                           .dstAccess = Access::IndirectArgs },
        };
    }

    void buildPyramid(CommandList list, Pipeline reduce, const DepthPyramid& depth, Extent2D extent, Stage pyramidReadStages)
    {
        list.setPipeline(reduce);
        Extent2D sourceSize = extent;
        Extent2D destinationSize = extent;
        uint32_t sourceView = kDepthView;
        Texture source = depth.depth;
        SubresourceRange sourceRange{};
        for (uint32_t mip = 0; mip < depth.mipCount; ++mip)
        {
            const SubresourceRange destinationRange{ .baseMip = mip, .mipCount = 1 };
            list.pushRoot(
                PyramidRoot{ .sourceView = depth.views.base + sourceView,
                             .destinationView = depth.views.base + storageMipView(mip),
                             .sourceSize = { sourceSize.width, sourceSize.height },
                             .destinationSize = { destinationSize.width, destinationSize.height } }
            );
            const std::array accesses{
                ResourceAccess{ .texture = source, .range = sourceRange, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
                ResourceAccess{ .texture = depth.pyramid, .range = destinationRange, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
            };
            list.declareAccess(accesses);
            list.dispatch((destinationSize.width + 7) / 8, (destinationSize.height + 7) / 8, 1);

            // The next reduction, the second cull and the meshlet task stage sample this mip after the storage writes finish.
            const std::array toSample{ TextureBarrier{ .texture = depth.pyramid,
                                                       .range = destinationRange,
                                                       .srcStage = Stage::ComputeShader,
                                                       .srcAccess = Access::ShaderWrite,
                                                       .dstStage = pyramidReadStages,
                                                       .dstAccess = Access::ShaderRead,
                                                       .oldLayout = Layout::ShaderWrite,
                                                       .newLayout = Layout::ShaderRead } };
            list.barrier({}, {}, toSample);

            source = depth.pyramid;
            sourceRange = destinationRange;
            sourceView = sampledMipView(mip);
            sourceSize = destinationSize;
            destinationSize = { std::max(1u, sourceSize.width / 2), std::max(1u, sourceSize.height / 2) };
        }
    }
} // namespace occlusion
