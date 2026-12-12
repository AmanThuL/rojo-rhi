//----------------------------------------------------------------------------------------------------------------------
/// @file NativeHandles.h
/// @brief Declares the Metal 4 backend's read-only native lookups for the benchmark harness's correctness recorder.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

// Not part of RojoRHI's interface: no public header declares these, nothing under Include/, Examples/ or Adapters/ may
// include this file, and its only user is the benchmark harness's parity recorder, which runs in correctness mode
// only and never in a timed span. The header is self-contained, the interface and forward declarations of the
// native types, so the harness reaches nothing else of the backend through it.

#include <rojoRHI/RHI.h>

#include <vector>

namespace MTL {
    class Buffer;
    class Heap;
    class IndirectCommandBuffer;
    class Texture;
} // namespace MTL

namespace MTL4 {
    class CommandBuffer;
    class CommandQueue;
    class CounterHeap;
} // namespace MTL4

namespace rojoRHI::metal4 {
    // Each lookup returns the object the backend made for the handle, borrowed: it retains nothing and changes nothing.
    // Null for a handle the device does not hold, a destroyed one included: the lookup checks the handle's generation
    // under the pool's mutex, which creation and destruction take, and recording takes only for a Debug check or, for
    // the buffer pool, when a frame-arena claim creates a page.
    MTL::Buffer* nativeBuffer(Device device, Buffer buffer);
    MTL::Texture* nativeTexture(Device device, Texture texture);
    MTL::Heap* nativeHeap(Device device, Heap heap);
    MTL4::CommandQueue* nativeQueue(Device device, QueueType type);

    // Every frame-arena page of every frame slot, alive at the call, borrowed. It takes the frame arena's mutex, which a
    // list claiming a page takes: call it only when no list of the device is being recorded.
    std::vector<MTL::Buffer*> nativeArenaPages(Device device);

    // The timestamp counter heaps the backend has created for scope timings, in every frame slot, borrowed. Each is
    // published with a release store and read with an acquire load; call it only when no list of the device is being
    // recorded, so no heap is being created.
    std::vector<MTL4::CounterHeap*> nativeTimestampHeaps(Device device);

    // Every indirect command buffer the device's pooled lists hold for counted draws and indirect mesh tasks, borrowed.
    // Recording grows a list's pool without a lock, so call it only when no list of the device is being recorded.
    std::vector<const MTL::IndirectCommandBuffer*> nativeIndirectCommandBuffers(Device device);

    // Every native command buffer the device's list pools have made so far, borrowed. Call it only when no list of the
    // device is being recorded: it takes each pool's mutex, which acquisition takes.
    std::vector<MTL4::CommandBuffer*> nativeCommandLists(Device device);
} // namespace rojoRHI::metal4
