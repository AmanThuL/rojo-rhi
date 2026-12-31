//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Barriers.cpp
/// @brief Implements the lowering of barrier batches to at most one D3D12 enhanced `Barrier` call per batch.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Recording.h"

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Recording.h"
#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace rojoRHI {
    namespace d3d12 {
        namespace {
            bool any(Stage stages, Stage mask)
            {
                return (stages & mask) != Stage::None;
            }

            bool any(Access access, Access mask)
            {
                return (access & mask) != Access::None;
            }

            struct SyncAccess
            {
                D3D12_BARRIER_SYNC sync;
                D3D12_BARRIER_ACCESS access;
            };

            // Every sync bit the lowering names besides SYNC_ALL, with the accesses enhanced barriers make compatible
            // with it.
            constexpr std::array<SyncAccess, 12> kSyncAccesses = { {
                { D3D12_BARRIER_SYNC_DRAW,
                  D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_INDEX_BUFFER |
                      D3D12_BARRIER_ACCESS_RENDER_TARGET | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE |
                      D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_STREAM_OUTPUT },
                { D3D12_BARRIER_SYNC_INDEX_INPUT, D3D12_BARRIER_ACCESS_INDEX_BUFFER },
                { D3D12_BARRIER_SYNC_VERTEX_SHADING,
                  D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS |
                      D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_STREAM_OUTPUT },
                { D3D12_BARRIER_SYNC_PIXEL_SHADING,
                  D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_SHADER_RESOURCE },
                { D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ },
                { D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET },
                { D3D12_BARRIER_SYNC_COMPUTE_SHADING,
                  D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_SHADER_RESOURCE },
                { D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_COPY_SOURCE },
                { D3D12_BARRIER_SYNC_RESOLVE, D3D12_BARRIER_ACCESS_RESOLVE_DEST | D3D12_BARRIER_ACCESS_RESOLVE_SOURCE },
                { D3D12_BARRIER_SYNC_EXECUTE_INDIRECT, D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT },
                { D3D12_BARRIER_SYNC_ALL_SHADING,
                  D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS |
                      D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_STREAM_OUTPUT },
                { D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS },
            } };

            // The source stages when the caller named some, else the destination's scope, else SYNC_ALL: GPU-based
            // validation rejects SYNC_NONE before a resource touched earlier in the same ExecuteCommandLists call,
            // which a submission's lists share, and RojoRHI does not track that.
            D3D12_BARRIER_SYNC resourceSyncBefore(D3D12_BARRIER_SYNC before, D3D12_BARRIER_SYNC after, D3D12_BARRIER_ACCESS access)
            {
                if (before != D3D12_BARRIER_SYNC_NONE)
                {
                    return before;
                }
                return narrowSync(after != D3D12_BARRIER_SYNC_NONE ? after : D3D12_BARRIER_SYNC_ALL, access);
            }

            // A Copy list performs copy accesses alone; a Compute list every access but the render-target,
            // depth-stencil, resolve and input-assembly ones.
            D3D12_BARRIER_ACCESS queueAccesses(QueueType type)
            {
                switch (type)
                {
                case QueueType::Compute:
                    return D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_SHADER_RESOURCE |
                           D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT | D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_COPY_SOURCE;
                case QueueType::Copy: return D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_COPY_SOURCE;
                default: return ~D3D12_BARRIER_ACCESS_NO_ACCESS;
                }
            }

            // `Stage::None` orders no work, so its side names no access. `Stage::All` may name an access the queue
            // never performs: it is dropped, and a side left with none names NO_ACCESS.
            D3D12_BARRIER_ACCESS sideAccess(Stage stage, Access access, AccessTarget target, Layout layout, QueueType type)
            {
                if (stage == Stage::None)
                {
                    return D3D12_BARRIER_ACCESS_NO_ACCESS;
                }
                const D3D12_BARRIER_ACCESS lowered = accessOf(access, target, layout);
                if (lowered == D3D12_BARRIER_ACCESS_NO_ACCESS)
                {
                    return lowered;
                }
                const D3D12_BARRIER_ACCESS performed = lowered & queueAccesses(type);
                return performed == D3D12_BARRIER_ACCESS_COMMON ? D3D12_BARRIER_ACCESS_NO_ACCESS : performed;
            }

            D3D12_BARRIER_ACCESS accessesOfSync(D3D12_BARRIER_SYNC sync)
            {
                if ((sync & D3D12_BARRIER_SYNC_ALL) != D3D12_BARRIER_SYNC_NONE)
                {
                    return ~D3D12_BARRIER_ACCESS_NO_ACCESS;
                }
                D3D12_BARRIER_ACCESS accesses = D3D12_BARRIER_ACCESS_COMMON;
                for (const SyncAccess& entry : kSyncAccesses)
                {
                    if ((sync & entry.sync) != D3D12_BARRIER_SYNC_NONE)
                    {
                        accesses |= entry.access;
                    }
                }
                return accesses;
            }

            SyncAccess layoutUse(Layout layout)
            {
                switch (layout)
                {
                case Layout::General:
                case Layout::Present:
                    return { D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_ALL_SHADING,
                             D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE | D3D12_BARRIER_ACCESS_COPY_DEST };
                case Layout::ShaderRead:
                case Layout::DepthStencilRead: return { D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE };
                case Layout::ShaderWrite: return { D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS };
                case Layout::ColorAttachment: return { D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET };
                case Layout::DepthStencilWrite:
                    return { D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE };
                case Layout::CopySrc: return { D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE };
                case Layout::CopyDst: return { D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST };
                // D3D12 has no local-read layout; Capabilities::colorAttachmentRead is false, so valid recording never passes it.
                case Layout::AttachmentRead:
                default: return { D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS };
                }
            }

            // For a texture side in a defined layout that names no access. The layer accepts no access there only with
            // SYNC_NONE, and GPU-based validation rejects SYNC_NONE before a subresource an earlier command of the same
            // ExecuteCommandLists call touched, so the side names the accesses the layout admits: those its scopes run,
            // else every scope; a side with no scope takes the layout's own. A layout the queue admits no access in
            // keeps the side as it is.
            SyncAccess layoutSide(D3D12_BARRIER_SYNC sync, Layout layout, QueueType type)
            {
                const SyncAccess use = layoutUse(layout);
                const D3D12_BARRIER_ACCESS admitted = use.access & queueAccesses(type);
                if (admitted == D3D12_BARRIER_ACCESS_COMMON)
                {
                    return { sync, D3D12_BARRIER_ACCESS_NO_ACCESS };
                }
                if (sync == D3D12_BARRIER_SYNC_NONE)
                {
                    return { use.sync, admitted };
                }
                const D3D12_BARRIER_ACCESS run = admitted & accessesOfSync(sync);
                if (run != D3D12_BARRIER_ACCESS_COMMON && narrowSync(sync, run) == sync)
                {
                    return { sync, run };
                }
                return { D3D12_BARRIER_SYNC_ALL, admitted };
            }

            // The accesses a texture performs only in its own layout. A global barrier changes no layout, and the layer
            // rejects one whose two sides no single layout admits, such as a depth-stencil write before a shader read.
            constexpr D3D12_BARRIER_ACCESS kLayoutBoundAccesses = D3D12_BARRIER_ACCESS_RENDER_TARGET | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE |
                                                                  D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_RESOLVE_DEST |
                                                                  D3D12_BARRIER_ACCESS_RESOLVE_SOURCE | D3D12_BARRIER_ACCESS_SHADING_RATE_SOURCE;

            // Grouped by the one layout that admits each group: LAYOUT_RENDER_TARGET and LAYOUT_DEPTH_STENCIL_WRITE.
            constexpr std::array<D3D12_BARRIER_ACCESS, 2> kLayoutFamilies = {
                D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE
            };

            D3D12_BARRIER_ACCESS namedBits(D3D12_BARRIER_ACCESS access)
            {
                return access == D3D12_BARRIER_ACCESS_NO_ACCESS ? D3D12_BARRIER_ACCESS_COMMON : access;
            }

            // Drops the layout-bound accesses but still waits in the scopes of every access the side named: a side left
            // with no access keeps its sync, and one whose remaining accesses do not run in every scope it names waits
            // in every scope, rather than name a scope its accesses never run in.
            SyncAccess withoutLayoutBound(D3D12_BARRIER_SYNC sync, D3D12_BARRIER_ACCESS access)
            {
                if ((namedBits(access) & kLayoutBoundAccesses) == D3D12_BARRIER_ACCESS_COMMON)
                {
                    return { sync, access };
                }
                const D3D12_BARRIER_ACCESS kept = access & ~kLayoutBoundAccesses;
                if (kept == D3D12_BARRIER_ACCESS_COMMON)
                {
                    return { sync, D3D12_BARRIER_ACCESS_NO_ACCESS };
                }
                return { narrowSync(sync, kept) == sync ? sync : D3D12_BARRIER_SYNC_ALL, kept };
            }

            Access stageWrites(Stage stages)
            {
                constexpr Stage kShaderStages = Stage::VertexShader | Stage::TaskShader | Stage::MeshShader | Stage::FragmentShader | Stage::ComputeShader;
                Access writes = Access::None;
                const auto has = [&](Stage stage) { return (stages & stage) != Stage::None; };
                writes = has(kShaderStages) ? writes | Access::ShaderWrite : writes;
                writes = has(Stage::ColorAttachment) ? writes | Access::ColorAttachmentWrite : writes;
                writes = has(Stage::DepthStencil) ? writes | Access::DepthStencilWrite : writes;
                writes = has(Stage::Copy) ? writes | Access::CopyWrite : writes;
                writes = has(Stage::Resolve) ? writes | Access::Resolve : writes;
                return writes;
            }

            // Discards that share their source stages and destination need their writes ordered once per call.
            void dropRepeatedGlobals(std::vector<D3D12_GLOBAL_BARRIER>& globals, size_t first)
            {
                size_t kept = first;
                for (size_t index = first; index < globals.size(); ++index)
                {
                    const D3D12_GLOBAL_BARRIER candidate = globals[index];
                    const auto same = [&](const D3D12_GLOBAL_BARRIER& held) {
                        return held.SyncBefore == candidate.SyncBefore && held.SyncAfter == candidate.SyncAfter &&
                               held.AccessBefore == candidate.AccessBefore && held.AccessAfter == candidate.AccessAfter;
                    };
                    if (std::none_of(globals.begin(), globals.begin() + static_cast<std::ptrdiff_t>(kept), same))
                    {
                        globals[kept++] = candidate;
                    }
                }
                globals.resize(kept);
            }

            // A barrier whose accesses one layout admits on both sides lowers to one global barrier. Otherwise a
            // layout-bound access touches only a texture in its own layout, which a texture barrier takes out of it:
            // the first global barrier names every stage and the other accesses, and each layout's accesses that both
            // sides name get a global barrier of their own.
            void lowerGlobal(const GlobalBarrier& global, QueueType type, std::vector<D3D12_GLOBAL_BARRIER>& lowered)
            {
                const D3D12_BARRIER_ACCESS before = sideAccess(global.srcStage, global.srcAccess, AccessTarget::Global, Layout::Undefined, type);
                const D3D12_BARRIER_ACCESS after = sideAccess(global.dstStage, global.dstAccess, AccessTarget::Global, Layout::Undefined, type);
                const D3D12_BARRIER_SYNC syncBefore = narrowSync(syncOf(global.srcStage, type), before);
                const D3D12_BARRIER_SYNC syncAfter = narrowSync(syncOf(global.dstStage, type), after);
                const D3D12_BARRIER_ACCESS named = namedBits(before) | namedBits(after);
                bool oneLayout = (named & kLayoutBoundAccesses) == D3D12_BARRIER_ACCESS_COMMON;
                for (const D3D12_BARRIER_ACCESS family : kLayoutFamilies)
                {
                    oneLayout = oneLayout || (named & ~family) == D3D12_BARRIER_ACCESS_COMMON;
                }
                if (oneLayout)
                {
                    lowered.push_back({ .SyncBefore = syncBefore, .SyncAfter = syncAfter, .AccessBefore = before, .AccessAfter = after });
                    return;
                }
                const SyncAccess source = withoutLayoutBound(syncBefore, before);
                const SyncAccess destination = withoutLayoutBound(syncAfter, after);
                lowered.push_back(
                    { .SyncBefore = source.sync, .SyncAfter = destination.sync, .AccessBefore = source.access, .AccessAfter = destination.access }
                );
                for (const D3D12_BARRIER_ACCESS family : kLayoutFamilies)
                {
                    const D3D12_BARRIER_ACCESS familyBefore = namedBits(before) & family;
                    const D3D12_BARRIER_ACCESS familyAfter = namedBits(after) & family;
                    if (familyBefore != D3D12_BARRIER_ACCESS_COMMON && familyAfter != D3D12_BARRIER_ACCESS_COMMON)
                    {
                        lowered.push_back(
                            { .SyncBefore = narrowSync(syncBefore, familyBefore),
                              .SyncAfter = narrowSync(syncAfter, familyAfter),
                              .AccessBefore = familyBefore,
                              .AccessAfter = familyAfter }
                        );
                    }
                }
            }
        } // namespace

        D3D12_BARRIER_SYNC copyStageSync(QueueType type)
        {
            switch (type)
            {
            case QueueType::Compute: return D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;
            case QueueType::Copy: return D3D12_BARRIER_SYNC_COPY;
            default:
                // A copy, the fill kernel, and a clear through a render-target, depth-stencil or unordered-access view.
                return D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RENDER_TARGET | D3D12_BARRIER_SYNC_DEPTH_STENCIL |
                       D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;
            }
        }

        D3D12_BARRIER_SYNC syncOf(Stage stages, QueueType type)
        {
            if (stages == Stage::None)
            {
                return D3D12_BARRIER_SYNC_NONE;
            }
            if (stages == Stage::All)
            {
                return D3D12_BARRIER_SYNC_ALL;
            }
            D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_NONE;
            if ((stages & Stage::AllGraphics) == Stage::AllGraphics)
            {
                sync |= D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_RESOLVE;
                stages = stages & ~Stage::AllGraphics;
            }
            if (any(stages, Stage::IndirectArgs))
            {
                sync |= D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;
            }
            if (any(stages, Stage::IndexInput))
            {
                sync |= D3D12_BARRIER_SYNC_INDEX_INPUT;
            }
            if (any(stages, Stage::VertexShader | Stage::TaskShader | Stage::MeshShader))
            {
                sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING;
            }
            if (any(stages, Stage::FragmentShader))
            {
                sync |= D3D12_BARRIER_SYNC_PIXEL_SHADING;
            }
            if (any(stages, Stage::ComputeShader))
            {
                sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
            }
            if (any(stages, Stage::ColorAttachment))
            {
                sync |= D3D12_BARRIER_SYNC_RENDER_TARGET;
            }
            if (any(stages, Stage::DepthStencil))
            {
                sync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL;
            }
            if (any(stages, Stage::Copy))
            {
                sync |= copyStageSync(type);
            }
            if (any(stages, Stage::Resolve))
            {
                // A resolve target is in LAYOUT_RENDER_TARGET outside the pass's own resolve transitions, whose render-target
                // scope a barrier naming the resolve must chain with.
                sync |= D3D12_BARRIER_SYNC_RENDER_TARGET | D3D12_BARRIER_SYNC_RESOLVE;
            }
            return sync;
        }

        D3D12_BARRIER_ACCESS accessOf(Access access, AccessTarget target, Layout layout)
        {
            // A subresource in Undefined holds nothing to make visible.
            if (access == Access::None || (target == AccessTarget::Texture && layout == Layout::Undefined))
            {
                return D3D12_BARRIER_ACCESS_NO_ACCESS;
            }
            D3D12_BARRIER_ACCESS lowered = D3D12_BARRIER_ACCESS_COMMON;
            if (any(access, Access::IndirectArgs))
            {
                lowered |= D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;
            }
            if (any(access, Access::IndexRead))
            {
                lowered |= D3D12_BARRIER_ACCESS_INDEX_BUFFER;
            }
            if (any(access, Access::ShaderRead))
            {
                // No shader read goes through a constant-buffer view: the root block is a root SRV, and an Addr or a
                // view goes through the descriptor heap. So no read names CONSTANT_BUFFER.
                if (target == AccessTarget::Texture && layout == Layout::ShaderWrite)
                {
                    // A texture in ShaderWrite is read through its Storage view.
                    lowered |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
                }
                else
                {
                    lowered |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
                }
            }
            if (any(access, Access::ShaderWrite))
            {
                lowered |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
            }
            if (any(access, Access::ColorAttachmentRead | Access::ColorAttachmentWrite))
            {
                lowered |= D3D12_BARRIER_ACCESS_RENDER_TARGET;
            }
            if (any(access, Access::DepthStencilRead))
            {
                lowered |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
            }
            if (any(access, Access::DepthStencilWrite))
            {
                lowered |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
            }
            if (any(access, Access::CopyRead))
            {
                lowered |= D3D12_BARRIER_ACCESS_COPY_SOURCE;
            }
            if (any(access, Access::CopyWrite))
            {
                lowered |= D3D12_BARRIER_ACCESS_COPY_DEST;
                if (target == AccessTarget::Global || target == AccessTarget::WritableBuffer)
                {
                    // fillBuffer writes through the buffer's raw unordered-access view from the backend's kernel.
                    lowered |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
                }
            }
            if (any(access, Access::Resolve))
            {
                // A resolve target is a ColorAttachment texture: only the pass's own transitions name RESOLVE_DEST.
                lowered |= D3D12_BARRIER_ACCESS_RENDER_TARGET;
            }
            return lowered;
        }

        D3D12_BARRIER_SYNC narrowSync(D3D12_BARRIER_SYNC sync, D3D12_BARRIER_ACCESS access)
        {
            if (access == D3D12_BARRIER_ACCESS_COMMON || sync == D3D12_BARRIER_SYNC_NONE || (sync & D3D12_BARRIER_SYNC_ALL) != D3D12_BARRIER_SYNC_NONE)
            {
                return sync;
            }
            if (access == D3D12_BARRIER_ACCESS_NO_ACCESS)
            {
                // A side with no access keeps every scope but the unordered-access clear's, which exists only for its
                // access: the layer rejects it without one.
                const D3D12_BARRIER_SYNC kept = sync & ~D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;
                return kept == D3D12_BARRIER_SYNC_NONE ? D3D12_BARRIER_SYNC_ALL : kept;
            }
            D3D12_BARRIER_SYNC kept = D3D12_BARRIER_SYNC_NONE;
            D3D12_BARRIER_SYNC known = D3D12_BARRIER_SYNC_NONE;
            for (const SyncAccess& entry : kSyncAccesses)
            {
                known |= entry.sync;
                if ((sync & entry.sync) != D3D12_BARRIER_SYNC_NONE && (access & entry.access) != D3D12_BARRIER_ACCESS_COMMON)
                {
                    kept |= entry.sync;
                }
            }
            // A bit the table does not name is kept as the caller gave it.
            kept |= sync & ~known;
            return kept == D3D12_BARRIER_SYNC_NONE ? D3D12_BARRIER_SYNC_ALL : kept;
        }

        D3D12_BARRIER_LAYOUT layoutOf(Layout layout)
        {
            switch (layout)
            {
            case Layout::General: return D3D12_BARRIER_LAYOUT_COMMON;
            // The generic form, which initial data leaves a texture in and both direct and compute queues accept.
            case Layout::ShaderRead: return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
            case Layout::ShaderWrite: return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
            case Layout::ColorAttachment: return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
            case Layout::DepthStencilWrite: return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
            // The layout permits shader reads alone, which LAYOUT_DEPTH_STENCIL_READ does not admit.
            case Layout::DepthStencilRead: return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
            case Layout::CopySrc: return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
            case Layout::CopyDst: return D3D12_BARRIER_LAYOUT_COPY_DEST;
            case Layout::Present: return D3D12_BARRIER_LAYOUT_PRESENT;
            // D3D12 has no local-read layout; Capabilities::colorAttachmentRead is false, so valid recording never passes it.
            case Layout::AttachmentRead:
            default: return D3D12_BARRIER_LAYOUT_UNDEFINED;
            }
        }

        D3D12_BARRIER_SUBRESOURCE_RANGE rangeOf(const TexturePayload& payload, const SubresourceRange& range)
        {
            D3D12_BARRIER_SUBRESOURCE_RANGE lowered = {};
            lowered.IndexOrFirstMipLevel = range.baseMip;
            lowered.NumMipLevels = range.mipCount == kAllMips ? payload.mips - range.baseMip : range.mipCount;
            if (payload.type == TextureType::Tex3D)
            {
                // The depth slices of a 3D texture are one subresource.
                lowered.FirstArraySlice = 0;
                lowered.NumArraySlices = 1;
            }
            else
            {
                lowered.FirstArraySlice = range.baseLayer;
                lowered.NumArraySlices = range.layerCount == kAllLayers ? payload.layers - range.baseLayer : range.layerCount;
            }
            // Depth and stencil share one layout, so a barrier moves both planes.
            lowered.FirstPlane = 0;
            lowered.NumPlanes = core::hasStencilPlane(payload.format) ? 2u : 1u;
            return lowered;
        }

        namespace {
            template<class Record> bool sameSides(const Record& a, const Record& b)
            {
                return a.srcStage == b.srcStage && a.srcAccess == b.srcAccess && a.dstStage == b.dstStage && a.dstAccess == b.dstAccess;
            }

            bool repeatsSingle(
                const BarrierScratch& scratch,
                std::span<const GlobalBarrier> globals,
                std::span<const BufferBarrier> buffers,
                std::span<const TextureBarrier> textures
            )
            {
                if (scratch.single == SingleBarrier::None || globals.size() + buffers.size() + textures.size() != 1)
                {
                    return false;
                }
                if (!globals.empty())
                {
                    return scratch.single == SingleBarrier::Global && sameSides(globals[0], scratch.lastGlobal);
                }
                if (!buffers.empty())
                {
                    const BufferBarrier& a = buffers[0];
                    const BufferBarrier& b = scratch.lastBuffer;
                    return scratch.single == SingleBarrier::Buffer && a.buffer == b.buffer && a.offset == b.offset && a.size == b.size && sameSides(a, b);
                }
                const TextureBarrier& a = textures[0];
                const TextureBarrier& b = scratch.lastTexture;
                return scratch.single == SingleBarrier::Texture && a.texture == b.texture && a.range.baseMip == b.range.baseMip &&
                       a.range.mipCount == b.range.mipCount && a.range.baseLayer == b.range.baseLayer && a.range.layerCount == b.range.layerCount &&
                       a.oldLayout == b.oldLayout && a.newLayout == b.newLayout && sameSides(a, b);
            }

            // Render-target access needs no flush between sequential writes, so a texture barrier that keeps
            // LAYOUT_RENDER_TARGET and names only that access and its scope on both sides changes no state and orders
            // nothing the queue does not already order.
            bool ordersNothing(const D3D12_TEXTURE_BARRIER& lowered)
            {
                return lowered.LayoutBefore == D3D12_BARRIER_LAYOUT_RENDER_TARGET && lowered.LayoutAfter == D3D12_BARRIER_LAYOUT_RENDER_TARGET &&
                       lowered.AccessBefore == D3D12_BARRIER_ACCESS_RENDER_TARGET && lowered.AccessAfter == D3D12_BARRIER_ACCESS_RENDER_TARGET &&
                       lowered.SyncBefore == D3D12_BARRIER_SYNC_RENDER_TARGET && lowered.SyncAfter == D3D12_BARRIER_SYNC_RENDER_TARGET &&
                       lowered.Flags == D3D12_TEXTURE_BARRIER_FLAG_NONE;
            }

            // One group per non-empty kind: the debug layer warns on an empty group. A batch whose every record lowered
            // to nothing sends no call.
            void sendScratch(ListState& state, core::CommandListCore& list)
            {
                const BarrierScratch& scratch = state.barriers;
                std::array<D3D12_BARRIER_GROUP, 3> groups = {};
                UINT32 count = 0;
                if (!scratch.globals.empty())
                {
                    groups[count].Type = D3D12_BARRIER_TYPE_GLOBAL;
                    groups[count].NumBarriers = static_cast<UINT32>(scratch.globals.size());
                    groups[count].pGlobalBarriers = scratch.globals.data();
                    ++count;
                }
                if (!scratch.buffers.empty())
                {
                    groups[count].Type = D3D12_BARRIER_TYPE_BUFFER;
                    groups[count].NumBarriers = static_cast<UINT32>(scratch.buffers.size());
                    groups[count].pBufferBarriers = scratch.buffers.data();
                    ++count;
                }
                if (!scratch.textures.empty())
                {
                    groups[count].Type = D3D12_BARRIER_TYPE_TEXTURE;
                    groups[count].NumBarriers = static_cast<UINT32>(scratch.textures.size());
                    groups[count].pTextureBarriers = scratch.textures.data();
                    ++count;
                }
                if (count == 0)
                {
                    return;
                }
                state.list->Barrier(count, groups.data());
                core::noteNativeCall(list);
                ++list.counts.nativeBarriers;
            }
        } // namespace

        void noteSwapchainImage(ListState& state, TexturePayload* payload, bool fromUndefined)
        {
            SwapchainBarrierNotes& notes = state.swapchainBarriers;
            for (uint32_t i = 0; i < state.swapchainInlineCount; ++i)
            {
                if (notes.inlineEntries[i].payload == payload)
                {
                    return;
                }
            }
            for (const SwapchainBarrierNote& entry : notes.overflow)
            {
                if (entry.payload == payload)
                {
                    return;
                }
            }
            if (state.swapchainInlineCount < SwapchainBarrierNotes::kInlineCapacity)
            {
                notes.inlineEntries[state.swapchainInlineCount++] = SwapchainBarrierNote{ payload, fromUndefined };
                return;
            }
            notes.overflow.push_back(SwapchainBarrierNote{ payload, fromUndefined });
        }
    } // namespace d3d12

    void CommandList::barrier(std::span<const GlobalBarrier> globals, std::span<const BufferBarrier> buffers, std::span<const TextureBarrier> textures) noexcept
    {
        CommandListImpl& impl = CommandListImpl::of(*this);
        core::CommandListCore& list = impl.core;
        core::barrier(list, globals, buffers, textures);
        if (globals.empty() && buffers.empty() && textures.empty())
        {
            return;
        }
        d3d12::ListState& state = impl.state;
        d3d12::BarrierScratch& scratch = state.barriers;
        if (d3d12::repeatsSingle(scratch, globals, buffers, textures))
        {
            if (list.type == QueueType::Compute && scratch.single == d3d12::SingleBarrier::Texture && scratch.lastSwapchainPayload != nullptr) [[unlikely]]
            {
                d3d12::noteSwapchainImage(state, scratch.lastSwapchainPayload, textures[0].oldLayout == Layout::Undefined);
            }
            // The arrays still hold this record's lowering.
            d3d12::sendScratch(state, list);
            return;
        }
        scratch.globals.clear();
        scratch.buffers.clear();
        scratch.textures.clear();
        const QueueType type = list.type;
        for (const GlobalBarrier& global : globals)
        {
            d3d12::lowerGlobal(global, type, scratch.globals);
        }
        // Payloads are fixed while their resources live, so each is read with acquire loads and no lock.
        const auto& bufferPool = list.device->pool<Buffer>();
        for (const BufferBarrier& buffer : buffers)
        {
            const auto* payload = static_cast<const d3d12::BufferPayload*>(bufferPool.native(buffer.buffer));
            const d3d12::AccessTarget target = payload->viewCount == 2 ? d3d12::AccessTarget::WritableBuffer : d3d12::AccessTarget::Buffer;
            D3D12_BUFFER_BARRIER& lowered = scratch.buffers.emplace_back();
            lowered.AccessBefore = d3d12::sideAccess(buffer.srcStage, buffer.srcAccess, target, Layout::Undefined, type);
            lowered.AccessAfter = d3d12::sideAccess(buffer.dstStage, buffer.dstAccess, target, Layout::Undefined, type);
            lowered.SyncAfter = d3d12::narrowSync(d3d12::syncOf(buffer.dstStage, type), lowered.AccessAfter);
            lowered.SyncBefore = d3d12::resourceSyncBefore(
                d3d12::narrowSync(d3d12::syncOf(buffer.srcStage, type), lowered.AccessBefore), lowered.SyncAfter, lowered.AccessBefore
            );
            lowered.pResource = payload->resource;
            // Enhanced buffer barriers take the whole buffer: the range is widened, ordering more than asked, never less.
            lowered.Offset = 0;
            lowered.Size = UINT64_MAX;
        }
        const auto& texturePool = list.device->pool<Texture>();
        d3d12::TexturePayload* singleSwapchain = nullptr;
        for (const TextureBarrier& texture : textures)
        {
            if (type == QueueType::Copy)
            {
                // A copy queue takes no layout barrier, and a Copy list's textures stay in General: the barrier orders
                // their memory as a global barrier does.
                D3D12_GLOBAL_BARRIER& global = scratch.globals.emplace_back();
                global.AccessBefore = d3d12::sideAccess(texture.srcStage, texture.srcAccess, d3d12::AccessTarget::Texture, texture.oldLayout, type);
                global.AccessAfter = d3d12::sideAccess(texture.dstStage, texture.dstAccess, d3d12::AccessTarget::Texture, texture.newLayout, type);
                global.SyncBefore = d3d12::narrowSync(d3d12::syncOf(texture.srcStage, type), global.AccessBefore);
                global.SyncAfter = d3d12::narrowSync(d3d12::syncOf(texture.dstStage, type), global.AccessAfter);
                continue;
            }
            auto* payload = static_cast<d3d12::TexturePayload*>(texturePool.native(texture.texture));
            D3D12_TEXTURE_BARRIER& lowered = scratch.textures.emplace_back();
            lowered.AccessAfter = d3d12::sideAccess(texture.dstStage, texture.dstAccess, d3d12::AccessTarget::Texture, texture.newLayout, type);
            lowered.SyncAfter = d3d12::narrowSync(d3d12::syncOf(texture.dstStage, type), lowered.AccessAfter);
            if (lowered.AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS && lowered.SyncAfter != D3D12_BARRIER_SYNC_NONE)
            {
                // An execution-only destination in a defined layout names the accesses the layout admits.
                const d3d12::SyncAccess after = d3d12::layoutSide(lowered.SyncAfter, texture.newLayout, type);
                lowered.SyncAfter = after.sync;
                lowered.AccessAfter = after.access;
            }
            lowered.AccessBefore = d3d12::sideAccess(texture.srcStage, texture.srcAccess, d3d12::AccessTarget::Texture, texture.oldLayout, type);
            const D3D12_BARRIER_SYNC before = d3d12::narrowSync(d3d12::syncOf(texture.srcStage, type), lowered.AccessBefore);
            if (lowered.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS && texture.oldLayout != Layout::Undefined)
            {
                // A source with no access out of a defined layout names the accesses the layout admits.
                const d3d12::SyncAccess source = d3d12::layoutSide(before, texture.oldLayout, type);
                lowered.SyncBefore = source.sync;
                lowered.AccessBefore = source.access;
            }
            else
            {
                lowered.SyncBefore = d3d12::resourceSyncBefore(before, lowered.SyncAfter, lowered.AccessBefore);
            }
            lowered.LayoutBefore = d3d12::layoutOf(texture.oldLayout);
            lowered.LayoutAfter = d3d12::layoutOf(texture.newLayout);
            lowered.pResource = payload->resource;
            lowered.Subresources = d3d12::rangeOf(*payload, texture.range);
            // A barrier from Undefined names LAYOUT_UNDEFINED and discards whatever layout the texture is in, which also
            // initializes the compression metadata of a render-target, depth-stencil or unordered-access texture.
            lowered.Flags = texture.oldLayout == Layout::Undefined ? D3D12_TEXTURE_BARRIER_FLAG_DISCARD : D3D12_TEXTURE_BARRIER_FLAG_NONE;
            if (d3d12::ordersNothing(lowered))
            {
                scratch.textures.pop_back();
                continue;
            }
            if (type == QueueType::Compute && payload->swapchainImage) [[unlikely]]
            {
                d3d12::noteSwapchainImage(state, payload, texture.oldLayout == Layout::Undefined);
                singleSwapchain = payload;
            }
            if (texture.oldLayout == Layout::Undefined && texture.srcStage != Stage::None)
            {
                // A discard alone does not wait for the writes of its SyncBefore stages on every driver: on NVIDIA 621.14 the
                // work after it overtakes them. A global barrier in the same call, from the writes those stages perform to the
                // barrier's destination, orders them, as the Vulkan lowering widens the source access. Discards with the same
                // stages and destination share it, as do the batch's own global barriers that equal it.
                const size_t first = scratch.globals.size();
                d3d12::lowerGlobal(
                    GlobalBarrier{ .srcStage = texture.srcStage,
                                   .srcAccess = d3d12::stageWrites(texture.srcStage),
                                   .dstStage = texture.dstStage,
                                   .dstAccess = texture.dstAccess },
                    type,
                    scratch.globals
                );
                d3d12::dropRepeatedGlobals(scratch.globals, first);
            }
        }
        // A batch of one record keeps it, so a repeat of it sends these arrays again.
        scratch.single = d3d12::SingleBarrier::None;
        if (globals.size() + buffers.size() + textures.size() == 1)
        {
            if (!globals.empty())
            {
                scratch.single = d3d12::SingleBarrier::Global;
                scratch.lastGlobal = globals[0];
            }
            else if (!buffers.empty())
            {
                scratch.single = d3d12::SingleBarrier::Buffer;
                scratch.lastBuffer = buffers[0];
            }
            else
            {
                scratch.single = d3d12::SingleBarrier::Texture;
                scratch.lastTexture = textures[0];
                if (type == QueueType::Compute)
                {
                    scratch.lastSwapchainPayload = singleSwapchain;
                }
            }
        }
        d3d12::sendScratch(state, list);
    }
} // namespace rojoRHI
