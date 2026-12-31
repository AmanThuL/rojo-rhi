//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Resources.h
/// @brief Declares the Metal 4 buffer payload and resource retire hooks, memory, the address map, formats, sparse tiles, residency and the stager.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/HandlePool.h"
#include "Core/Memory.h"
#include "Core/Records.h"

#include <Metal/Metal.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::metal4 {
    // One set per device, attached to every queue. Allocations join and leave it from any thread under its mutex and
    // count a change; a submission commits the set when it has changes. The caller counts `nativeHostCalls` when
    // `commitIfDirty` returns true.
    //
    // A frame-arena page joins through `addDeferred` instead, which takes no lock and makes no Metal call, because a
    // page is claimed while a list records and `commitIfDirty` holds the mutex across `commit`. The page
    // waits on a lock-free pending list that every commit drains first, so it is resident before the submission that
    // first uses it commits its command buffers.
    class Residency
    {
      public:
        // The link of one deferred add. It belongs to the allocation's owner and must outlive the allocation's `remove`,
        // which is when the list is guaranteed not to hold it any more.
        struct Pending
        {
            const MTL::Allocation* allocation = nullptr;
            Pending* next = nullptr;
        };

        // The caller holds an autorelease pool.
        Result<void> create(MTL::Device* device);

        void attach(MTL4::CommandQueue* queue);

        void detach(MTL4::CommandQueue* queue);

        void add(const MTL::Allocation* allocation);

        // Lock-free, and no Metal call: pushes `node` on the pending list and marks the set changed. The allocation joins the
        // set at the next commit of any queue or of the stager, on whatever thread commits. `remove` of the same allocation
        // before then still joins it first, so the node is never read after `remove` returns. At most once per allocation,
        // and `contains` does not see the allocation until it has joined.
        void addDeferred(const MTL::Allocation* allocation, Pending& node);

        // Joins the pending allocations first, so none outlives the owner's node.
        void remove(const MTL::Allocation* allocation);

        bool contains(const MTL::Allocation* allocation);

        // Opens its own autorelease pool. A clean set is seen with two atomic loads and no lock. A set with changes, or
        // whose commit another thread is making, is committed or waited for under the mutex, and the pending list is
        // joined to it before `commit`.
        bool commitIfDirty();

        // At teardown, after every queue is detached; the caller holds an autorelease pool.
        void release();

      private:
        // Under `m_mutex`: moves the pending list into the set.
        void joinPending();

        std::mutex m_mutex;
        MTL::ResidencySet* m_set = nullptr;
        // Every change bumps `m_changes`, after its allocation is in the set or on the pending list. A commit reads it first,
        // joins the pending list, commits, and then publishes what it read as `m_committed`. The set is clean when the two
        // are equal, so a change racing a commit leaves them apart and no change is lost, and a commit still in flight
        // leaves them apart too: a submission never skips one that has not finished.
        std::atomic<uint64_t> m_changes = 0;
        std::atomic<uint64_t> m_committed = 0; // Written under `m_mutex`.
        std::atomic<Pending*> m_pending = nullptr;
    };
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Read once at creation, so recording reads the address and length with no message to the buffer. Fixed until the
    // retire hook frees it.
    struct BufferPayload
    {
        MTL::Buffer* buffer = nullptr; // One retained reference.
        uint64_t address = 0;
        uint64_t length = 0; // The bytes Metal allocated, at least the requested size.
        // A frame-arena page's deferred join of the device residency set (`Residency::addDeferred`); unused by other buffers.
        // `retireBuffer` removes the buffer from the set before it frees the payload, which takes the node off the list.
        Residency::Pending residencyJoin;
    };

    // A lock-free lookup (`HandlePool::native`); null for the null handle.
    inline const BufferPayload* bufferPayload(core::DeviceCore& core, Buffer buffer)
    {
        return static_cast<const BufferPayload*>(core.pool<Buffer>().native(buffer));
    }

    // The caller stores it in the record's `native` and releases ownership once the pool holds the record.
    std::unique_ptr<BufferPayload> makeBufferPayload(core::DeviceCore& core, MTL::Buffer* buffer);

    // Runs under the buffer pool's lock. The buffer leaves the address map and, unless placed, the device residency set
    // first.
    void retireBuffer(void* context, core::BufferRecord& record);

    // Runs under the heap pool's lock.
    void retireHeap(void* context, core::HeapRecord& record);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    MTL::ResourceOptions resourceOptions(Memory memory);

    MTL::ResourceOptions placedOptions(Memory memory);

    MTL::StorageMode storageMode(Memory memory);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Placed buffers may alias, so several buffers can share a base address or overlap. Every member takes only the
    // map's own mutex and calls nothing else, so a retire hook may call it under a pool's lock. Maintained in Debug
    // builds only.
    class AddressMap
    {
      public:
        void insert(uint64_t base, uint64_t size, uint32_t slot, const MTL::Buffer* buffer);

        // It still decodes until it leaves, but only where no live buffer holds the same address.
        void markDestroyed(uint64_t base, const MTL::Buffer* buffer);

        // A buffer not in the map is ignored.
        void erase(uint64_t base, const MTL::Buffer* buffer);

        // Prefers a buffer that is not destroyed; `{ 0, 0 }` when no buffer holds `address`.
        core::DecodedAddr find(uint64_t address) const;

      private:
        struct Entry
        {
            uint64_t size = 0;
            uint32_t slot = 0;
            const MTL::Buffer* buffer = nullptr; // Tells aliased entries apart.
            bool destroyed = false;              // Until its slot retires.
        };

        mutable std::mutex m_mutex;
        std::multimap<uint64_t, Entry> m_entries; // Equal keys keep their order of insertion.
        // The largest bounds the search below an address.
        std::multiset<uint64_t> m_sizes;
    };

    // `Limits::maxAddrOffset` of the system default device, which every device of the process wraps; zero until a
    // device is created.
    uint64_t maxAddrOffset();

    void setMaxAddrOffset(uint64_t value);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Runs under the texture pool's lock. A texture that is neither placed, a swapchain image nor `Transient` leaves the
    // device residency set before its release.
    void retireTexture(void* context, core::TextureRecord& record);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    MTL::TextureType textureType(TextureType type, uint32_t samples);
    bool createsTexture(const TextureDesc& desc);

    // Returns +1; the caller releases it.
    MTL::TextureDescriptor* textureDescriptor(const TextureDesc& desc, bool placed);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    MTL::PixelFormat pixelFormat(Format format);

    Format formatOf(MTL::PixelFormat pixelFormat);

    core::FormatTable metalFormatTable(MTL::Device* device);

    // `table` with every BC format (BC1 to BC7, linear and sRGB) set to no capability when `supportsBC` is false; with true,
    // `table` unchanged. No other format changes.
    core::FormatTable withBCSupport(core::FormatTable table, bool supportsBC);

    // The clear a texture of an unsigned-integer format (`unsignedInteger`) or of another takes: `clearUint` for the first,
    // whose values a double holds exactly, `clear` for the second. The held attachment state compares this value, so a
    // pass that changes only the member its format uses sets the clear again. Any load but `Clear` ignores the value.
    MTL::ClearColor clearColorOf(bool unsignedInteger, LoadOp load, const ClearColor& clear, const ClearColorUint& clearUint);

    // The same for `texture`, whose format only a `Clear` load reads.
    MTL::ClearColor clearColorOf(const MTL::Texture* texture, LoadOp load, const ClearColor& clear, const ClearColorUint& clearUint);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Returns +1; the caller releases it and holds an autorelease pool.
    MTL::SamplerDescriptor* samplerDescriptor(const SamplerDesc& desc, std::string_view label);

    // Runs under the view heap's lock.
    void retireView(void* context, void* native);

    // Runs under the sampler heap's lock.
    void retireSampler(void* context, void* native);
} // namespace rojoRHI::metal4

namespace rojoRHI {
    struct QueueImpl;
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    // One sample per texel; a zero width means the device has no sparse tile for that type and format.
    MTL::Size sparseTileExtent(MTL::Device* device, MTL::TextureType type, MTL::PixelFormat format);

    // The probe behind `FormatCapabilities::sparse`.
    bool sparseFormat(MTL::Device* device, MTL::PixelFormat format);

    // A `firstMipmapInTail` at or past `mips` means no tail: `mipTailFirst` is then `mips` and `mipTailBytes` zero,
    // whatever `tailSizeInBytes` reports.
    TileShape measureTiles(MTL::Device* device, const MTL::Texture* texture, uint32_t mips);

    // Both resources are null when the element's handle names no live resource, which only an unchecked misuse in
    // Release reaches; such an element is skipped.
    struct MappingTarget
    {
        const MTL::Texture* texture = nullptr;
        const MTL::Buffer* buffer = nullptr;
        const MTL::Heap* heap = nullptr; // Null for an unmap.
        TileShape shape = {};
    };

    // Every element of a mapping call that names the same resource, heap and mode.
    struct MappingGroup
    {
        const MTL::Texture* texture = nullptr;
        const MTL::Buffer* buffer = nullptr;
        const MTL::Heap* heap = nullptr; // Null for an unmap.
        bool unmap = false;
        std::vector<MTL4::UpdateSparseTextureMappingOperation> textureOperations;
        std::vector<MTL4::UpdateSparseBufferMappingOperation> bufferOperations;
    };

    std::vector<MappingTarget> resolveMappings(core::DeviceCore& core, std::span<const TileMapping> mappings);

    // Texture groups come before buffer groups, each in order of first appearance. Grouping and reordering keep the
    // call's effect because no two elements name the same tile (VU-rojo-sparse-0012).
    std::vector<MappingGroup> groupMappings(std::span<const TileMapping> mappings, std::span<const MappingTarget> targets);

    // Each group is one native update between two signal-and-wait pairs on the queue's progress event: the first holds
    // the updates until earlier work completes, the second holds later work until they complete. The caller serialises
    // the call with the queue's submissions.
    void mapTiles(QueueImpl& queue, std::span<const TileMapping> mappings);
} // namespace rojoRHI::metal4

namespace rojoRHI {
    struct DeviceImpl;
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    // Blocks until Metal ran the feedback handler and then released it, the last reference of the commit's completion
    // path, so a release by the caller never leaves the final one to Metal's notification thread, which holds no
    // autorelease pool. Counts nothing; the caller holds an autorelease pool.
    std::string commitAndWait(MTL4::CommandQueue* queue, std::span<const MTL4::CommandBuffer* const> buffers, std::string_view label);

    // A fourth queue, `rojorhi.upload`, that no `QueueType` names. A copy waits until Metal reports it complete and has
    // dropped every reference the commit took, so the data is visible to work any queue submits afterwards and every
    // object may be released between copies. Copies run one at a time under the mutex; the caller attaches the device
    // set to `queue()`.
    class Stager
    {
      public:
        // The caller holds an autorelease pool and calls `release` when this fails.
        Result<void> create(MTL::Device* device);

        // `bytes` is not empty. The device residency set is committed first when it is dirty; each residency commit
        // counts one `nativeHostCalls`.
        Result<void> uploadBuffer(DeviceImpl& device, std::span<const std::byte> bytes, MTL::Buffer* destination);

        // A dedicated buffer joins the stager's set for the copy; a placed one is resident through its heap. Tests read
        // Private memory through it.
        Result<void> copy(DeviceImpl& device, MTL::Buffer* source, MTL::Buffer* destination, uint64_t size);

        // One staging buffer holds every entry (index `mip + layer * mips`) at 256-byte aligned offsets; nothing
        // happens when every entry is empty.
        Result<void> uploadTexture(DeviceImpl& device, const core::TextureRecord& shape, std::span<const TextureData> initial, MTL::Texture* destination);

        // `destination` is a dedicated Shared buffer. Tests read Private textures through it.
        Result<void> copyTexture(
            DeviceImpl& device,
            const MTL::Texture* source,
            uint32_t slice,
            uint32_t level,
            MTL::Size size,
            MTL::Buffer* destination,
            uint64_t bytesPerRow,
            uint64_t bytesPerImage
        );

        // Null before `create` and after `release`.
        MTL4::CommandQueue* queue() const;

        // Tolerates what `create` did not make. The caller holds an autorelease pool, has detached the device residency
        // set from the queue, and no copy is running.
        void release();

      private:
        // The caller holds `m_mutex` and an autorelease pool.
        Result<void> submitCopy(DeviceImpl& device, MTL::Buffer* source, MTL::Buffer* destination, uint64_t size);

        // The caller holds `m_mutex` and an autorelease pool.
        void commitSet(DeviceImpl& device);

        // The caller holds `m_mutex` and an autorelease pool.
        MTL4::ComputeCommandEncoder* begin(DeviceImpl& device);

        // A null `encoder` commits nothing and is a `DriverFailure`. The caller holds `m_mutex` and an autorelease
        // pool.
        Result<void> finish(DeviceImpl& device, MTL4::ComputeCommandEncoder* encoder);

        std::mutex m_mutex;
        MTL4::CommandQueue* m_queue = nullptr;
        MTL4::CommandAllocator* m_allocator = nullptr;
        MTL4::CommandBuffer* m_commands = nullptr;
        MTL::ResidencySet* m_set = nullptr;
    };
} // namespace rojoRHI::metal4
