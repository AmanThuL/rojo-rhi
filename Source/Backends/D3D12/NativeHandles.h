//----------------------------------------------------------------------------------------------------------------------
/// @file NativeHandles.h
/// @brief Declares the D3D12 backend's read-only native lookups for the benchmark harness's correctness recorder.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

// Not part of RojoRHI's interface: no public header declares these, nothing under Include/, Examples/ or Adapters/ may
// include this file, and its only user is the benchmark harness's parity recorder, which runs in correctness mode
// only and never in a timed span. The header is self-contained, the interface and forward declarations of the
// native types, so the harness reaches nothing else of the backend through it.

#include <rojoRHI/RHI.h>

#include <cstdint>
#include <vector>

struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;
struct ID3D12Heap;
struct ID3D12Resource;

namespace rojoRHI::d3d12 {
    // Each lookup returns the object the backend made for the handle, borrowed: it retains nothing and changes nothing.
    // Null for a handle the device does not hold, a destroyed one included: the lookup checks the handle's generation
    // under the pool's mutex, which creation and destruction take, and recording takes only for a Debug check or, for
    // the buffer pool, when a frame-arena claim creates a page.
    ID3D12Resource* nativeBuffer(Device device, Buffer buffer);
    ID3D12Resource* nativeTexture(Device device, Texture texture);
    ID3D12Heap* nativeHeap(Device device, Heap heap);
    ID3D12CommandQueue* nativeQueue(Device device, QueueType type);

    // The buffers the backend makes for itself and keeps, which no handle the caller holds names. The stager's upload
    // buffers are not among them: each is released when its copy completes, before any frame.
    enum class OwnBufferRole : uint8_t
    {
        ArenaPage,         // Every frame-arena page of every frame slot.
        TimestampReadback, // The readback buffers that scope and submission timestamps resolve into.
    };

    // The buffers of `role` alive at the call, borrowed. ArenaPage takes the frame arena's mutex, which a list claiming a
    // page takes, and TimestampReadback each list pool's: call it only when no list of the device is being recorded.
    // TimestampReadback also walks each queue's submission timings with no lock, so the device must be idle: nothing
    // recorded, submitted or retired on another thread, and no setSubmitTiming during the call.
    std::vector<ID3D12Resource*> nativeOwnBuffers(Device device, OwnBufferRole role);

    // Every native command list the device's list pools have made so far, borrowed. Call it only when no list of the
    // device is being recorded: it takes each pool's mutex, which acquisition takes.
    std::vector<ID3D12GraphicsCommandList*> nativeCommandLists(Device device);
} // namespace rojoRHI::d3d12
