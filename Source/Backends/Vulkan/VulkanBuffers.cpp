//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanBuffers.cpp
/// @brief Implements the Vulkan buffer and heap entries, their memory through the suballocator, and their retire hooks; `VulkanResources.h` declares them.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanResources.h"

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Memory.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#if defined(ROJORHI_VULKAN_SETS)
#include "VulkanBlocks.h"
#endif
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI {
    namespace {
        constexpr VkBufferUsageFlags kBufferUsage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

        constexpr std::string_view kArenaLabel = "rojorhi.frame-arena";

        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }

        uint64_t alignUp(uint64_t value, uint64_t alignment)
        {
            return (value + alignment - 1) / alignment * alignment;
        }

        Result<vulkan::NativeAllocation> allocateMemory(void* context, const vulkan::NativeRequest& request)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            VkMemoryAllocateInfo info{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            info.allocationSize = request.size;
            info.memoryTypeIndex = request.type;
            VkMemoryAllocateFlagsInfo flags{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
            flags.flags = request.deviceAddress ? VkMemoryAllocateFlags{ VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT } : 0u;
            VkMemoryDedicatedAllocateInfo dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
            dedicated.buffer = request.dedicatedBuffer;
            dedicated.image = request.dedicatedImage;
            info.pNext = &flags;
            if (request.dedicatedBuffer != VK_NULL_HANDLE || request.dedicatedImage != VK_NULL_HANDLE)
            {
                flags.pNext = &dedicated;
            }
            VkDeviceMemory memory = VK_NULL_HANDLE;
            if (const VkResult result = impl.vkd.vkAllocateMemory(impl.device, &info, nullptr, &memory); result != VK_SUCCESS)
            {
                const std::string what = std::format("vkAllocateMemory of {} bytes of memory type {} for \"{}\"", request.size, request.type, request.label);
                return std::unexpected(vulkan::failure(result, what));
            }
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            core::DeviceCounts::add(impl.core.counts().gpuAllocations);
            vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_DEVICE_MEMORY, handleBits(memory), request.label);
            void* host = nullptr;
            if (request.map)
            {
                const VkResult mapped = impl.vkd.vkMapMemory(impl.device, memory, 0, VK_WHOLE_SIZE, 0, &host);
                core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                if (mapped != VK_SUCCESS)
                {
                    impl.vkd.vkFreeMemory(impl.device, memory, nullptr);
                    return std::unexpected(vulkan::failure(mapped, std::format("vkMapMemory of the memory for \"{}\"", request.label)));
                }
            }
            return vulkan::NativeAllocation{ memory, static_cast<std::byte*>(host) };
        }

        // Freeing mapped memory unmaps it.
        void freeMemory(void* context, VkDeviceMemory memory)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            impl.vkd.vkFreeMemory(impl.device, memory, nullptr);
        }

        uint64_t headroom(void* context, uint32_t heap)
        {
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            if (!impl.floor.extensions.memoryBudget)
            {
                return UINT64_MAX;
            }
            VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
            VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
            properties.pNext = &budget;
            impl.vki.vkGetPhysicalDeviceMemoryProperties2(impl.physical, &properties);
            core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
            return budget.heapBudget[heap] > budget.heapUsage[heap] ? budget.heapBudget[heap] - budget.heapUsage[heap] : 0;
        }

        // A placed buffer's requirements; in a `Gpu` heap, which also holds textures, rounded up to
        // `bufferImageGranularity` so a buffer and a texture never share a page of it.
        PlacementRequirements placedRequirements(const DeviceImpl& impl, const BufferDesc& desc)
        {
            const VkBufferCreateInfo info = vulkan::bufferCreateInfo(desc.size);
            VkDeviceBufferMemoryRequirements query{ VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS };
            query.pCreateInfo = &info;
            VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
            impl.vkd.vkGetDeviceBufferMemoryRequirements(impl.device, &query, &requirements);
            uint64_t size = requirements.memoryRequirements.size;
            uint64_t alignment = requirements.memoryRequirements.alignment;
            if (desc.memory == Memory::Gpu)
            {
                const uint64_t granularity = impl.floor.properties.core.properties.limits.bufferImageGranularity;
                alignment = std::max(alignment, granularity);
                size = alignUp(size, granularity);
            }
#if defined(ROJORHI_VULKAN_SETS)
            alignment = std::max(alignment, vulkan::kBlockRangeAlignment);
#endif
            return PlacementRequirements{ size, alignment };
        }

#ifndef NDEBUG
        // What tells the address map's buffers apart.
        uint64_t identityOf(const vulkan::NativeBuffer& buffer)
        {
#if defined(ROJORHI_VULKAN_SETS)
            return buffer.identity;
#else
            return handleBits(buffer.buffer);
#endif
        }
#endif
    } // namespace

    namespace vulkan {
        MemoryUse memoryUse(Memory memory)
        {
            switch (memory)
            {
            case Memory::Gpu: return MemoryUse::Gpu;
            case Memory::Upload: return MemoryUse::Upload;
            case Memory::Readback: return MemoryUse::Readback;
            }
            return MemoryUse::Gpu;
        }

        VkBufferCreateInfo bufferCreateInfo(uint64_t size)
        {
            VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            info.size = size;
            info.usage = kBufferUsage;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            return info;
        }

        Result<NativeBuffer> createNativeBuffer(
            DeviceImpl& impl,
            uint64_t size,
            MemoryUse use,
            std::string_view label,
            const HeapPayload* heap,
            uint64_t offset,
            VkDeviceSize alignment,
            VkBufferUsageFlags2 usage
        )
        {
#if defined(ROJORHI_VULKAN_SETS)
            if (usage == 0)
            {
                return createBufferRange(impl, size, use, label, heap, offset, alignment);
            }
#endif
            VkBufferCreateInfo info = bufferCreateInfo(size);
            // Only the descriptor heaps pass a usage, and a `sets` build has neither them nor maintenance 5's structure.
#if !defined(ROJORHI_VULKAN_SETS)
            // With the structure chained, its usages replace `info.usage`.
            VkBufferUsageFlags2CreateInfo usage2{ VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO };
            usage2.usage = VkBufferUsageFlags2{ info.usage } | usage;
            if (usage != 0)
            {
                info.pNext = &usage2;
            }
#endif
            NativeBuffer native;
            native.size = size;
            if (const VkResult result = impl.vkd.vkCreateBuffer(impl.device, &info, nullptr, &native.buffer); result != VK_SUCCESS)
            {
                return std::unexpected(failure(result, std::format("vkCreateBuffer of buffer \"{}\" ({} bytes)", label, size)));
            }
            setName(impl.vki, impl.device, VK_OBJECT_TYPE_BUFFER, handleBits(native.buffer), label);
            if (heap != nullptr)
            {
                native.memory = heap->memory;
                native.memory.offset = offset;
                native.memory.size = size;
                native.memory.host = heap->memory.host != nullptr ? heap->memory.host + offset : nullptr;
            }
            else
            {
                VkMemoryDedicatedRequirements dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
                VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
                requirements.pNext = &dedicated;
                VkBufferMemoryRequirementsInfo2 query{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 };
                query.buffer = native.buffer;
                impl.vkd.vkGetBufferMemoryRequirements2(impl.device, &query, &requirements);
                // A frame-arena page shares its blocks with other buffers. Raise its binding offset's alignment to put
                // the page's GPU address on the core's alignment.
                if (use == MemoryUse::ArenaPage)
                {
                    requirements.memoryRequirements.alignment = std::max<VkDeviceSize>(requirements.memoryRequirements.alignment, core::kArenaPageAlignment);
                }
                requirements.memoryRequirements.alignment = std::max(requirements.memoryRequirements.alignment, alignment);
                const MemoryRequest request{
                    .use = use,
                    .kind = BlockKind::Buffer,
                    .requirements = requirements.memoryRequirements,
                    .dedicated = dedicated.prefersDedicatedAllocation == VK_TRUE || dedicated.requiresDedicatedAllocation == VK_TRUE,
                    .dedicatedBuffer = native.buffer,
                    .label = label,
                };
                Result<MemoryRange> range = impl.memory.allocate(request);
                if (!range)
                {
                    impl.vkd.vkDestroyBuffer(impl.device, native.buffer, nullptr);
                    return std::unexpected(std::move(range.error()));
                }
                native.memory = *range;
                native.ownsMemory = true;
            }
            VkBindBufferMemoryInfo bind{ VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO };
            bind.buffer = native.buffer;
            bind.memory = native.memory.memory;
            bind.memoryOffset = native.memory.offset;
            if (const VkResult result = impl.vkd.vkBindBufferMemory2(impl.device, 1, &bind); result != VK_SUCCESS)
            {
                destroyNativeBuffer(impl, native);
                return std::unexpected(failure(result, std::format("vkBindBufferMemory2 of buffer \"{}\"", label)));
            }
            VkBufferDeviceAddressInfo address{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
            address.buffer = native.buffer;
            native.address = impl.vkd.vkGetBufferDeviceAddress(impl.device, &address);
            return native;
        }

        void destroyNativeBuffer(DeviceImpl& impl, const NativeBuffer& buffer)
        {
#if defined(ROJORHI_VULKAN_SETS)
            if (buffer.ownsBuffer)
#endif
                impl.vkd.vkDestroyBuffer(impl.device, buffer.buffer, nullptr);
            if (buffer.ownsMemory)
            {
                impl.memory.free(buffer.memory);
            }
        }

        NativeMemory nativeMemory(DeviceImpl& impl)
        {
#if defined(ROJORHI_VULKAN_SETS)
            return blockMemory(impl, NativeMemory{ .context = &impl, .allocate = allocateMemory, .free = freeMemory, .headroom = headroom });
#else
            return NativeMemory{ .context = &impl, .allocate = allocateMemory, .free = freeMemory, .headroom = headroom };
#endif
        }

        Result<uint32_t> gpuHeapTypes(const VkPhysicalDeviceMemoryProperties& properties, uint32_t bufferTypes, std::span<const ImageMemoryTypes> imageTypes)
        {
            uint32_t common = bufferTypes;
            const ImageMemoryTypes* firstEmpty = nullptr;
            for (const ImageMemoryTypes& image : imageTypes)
            {
                common &= image.types;
                if (common == 0)
                {
                    firstEmpty = &image;
                    break;
                }
            }
            if (common != 0)
            {
                if (chooseMemoryTypes(properties, MemoryUse::Gpu, common, false).empty())
                {
                    return std::unexpected(
                        Error{ ErrorCategory::Unsupported,
                               std::format(
                                   "the Vulkan floor is not met: none of the memory types that serve buffers and every floor image format ({:#x}) is one the "
                                   "allocator takes for Memory::Gpu",
                                   common
                               ) }
                    );
                }
                return common;
            }

            std::string message = std::format("the Vulkan floor is not met: no memory type serves buffers ({:#x}) and every floor image format", bufferTypes);
            bool hasDisjointFormat = false;
            for (const ImageMemoryTypes& image : imageTypes)
            {
                if ((bufferTypes & image.types) == 0)
                {
                    message += std::format("{}{} ({:#x})", hasDisjointFormat ? ", " : ": ", image.name, image.types);
                    hasDisjointFormat = true;
                }
            }
            if (!hasDisjointFormat && firstEmpty != nullptr)
            {
                message += std::format(": {} ({:#x}) made the intersection empty", firstEmpty->name, firstEmpty->types);
            }
            return std::unexpected(Error{ ErrorCategory::Unsupported, std::move(message) });
        }

        Result<void> readHeapTypes(DeviceImpl& impl, const VkPhysicalDeviceMemoryProperties& properties)
        {
            const VkBufferCreateInfo buffer = bufferCreateInfo(65'536);
            VkDeviceBufferMemoryRequirements bufferQuery{ VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS };
            bufferQuery.pCreateInfo = &buffer;
            VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
            impl.vkd.vkGetDeviceBufferMemoryRequirements(impl.device, &bufferQuery, &requirements);
            const uint32_t bufferTypes = requirements.memoryRequirements.memoryTypeBits;
#if defined(ROJORHI_VULKAN_SETS)
            // Every buffer of one usage takes this alignment, and `Limits::maxBufferSize` is a multiple of it.
            impl.bufferAlignment = requirements.memoryRequirements.alignment;
#endif

            struct ImageProbe
            {
                std::string_view name;
                VkFormat format;
                VkImageUsageFlags usage;
            };
            constexpr VkImageUsageFlags kDepthUsage =
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            constexpr ImageProbe images[] = {
                { "RGBA8Unorm",
                  VK_FORMAT_R8G8B8A8_UNORM,
                  VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      VK_IMAGE_USAGE_TRANSFER_DST_BIT },
                { "D32Float", VK_FORMAT_D32_SFLOAT, kDepthUsage },
                // Depth and depth-stencil formats share no memory-type guarantee with each other, so probe the floor's other two too.
                { "D32FloatS8", VK_FORMAT_D32_SFLOAT_S8_UINT, kDepthUsage },
                { "D16Unorm", VK_FORMAT_D16_UNORM, kDepthUsage },
            };
            ImageMemoryTypes imageTypes[std::size(images)];
            for (size_t i = 0; i < std::size(images); ++i)
            {
                const auto& [name, format, usage] = images[i];
                VkImageCreateInfo image{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
                image.imageType = VK_IMAGE_TYPE_2D;
                image.format = format;
                image.extent = { 64, 64, 1 };
                image.mipLevels = 1;
                image.arrayLayers = 1;
                image.samples = VK_SAMPLE_COUNT_1_BIT;
                image.tiling = VK_IMAGE_TILING_OPTIMAL;
                image.usage = usage;
                image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                VkDeviceImageMemoryRequirements imageQuery{ VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS };
                imageQuery.pCreateInfo = &image;
                VkMemoryRequirements2 imageRequirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
                impl.vkd.vkGetDeviceImageMemoryRequirements(impl.device, &imageQuery, &imageRequirements);
                imageTypes[i] = { name, imageRequirements.memoryRequirements.memoryTypeBits };
            }
            Result<uint32_t> gpuTypes = gpuHeapTypes(properties, bufferTypes, imageTypes);
            if (!gpuTypes)
            {
                return std::unexpected(std::move(gpuTypes.error()));
            }
            impl.heapTypes[static_cast<size_t>(Memory::Gpu)] = *gpuTypes;
            impl.heapTypes[static_cast<size_t>(Memory::Upload)] = bufferTypes;
            impl.heapTypes[static_cast<size_t>(Memory::Readback)] = bufferTypes;
            return {};
        }

        void retireBuffer(void* context, core::BufferRecord& record)
        {
            auto* payload = static_cast<NativeBuffer*>(record.native);
            if (payload == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
#ifndef NDEBUG
            impl.addresses.erase(payload->address, identityOf(*payload));
#endif
#if defined(ROJORHI_VULKAN_SETS)
            // A memory object of the buffer's own goes with it, and so does that memory's buffer, the one native object a
            // range releases.
            if (payload->ownsMemory && payload->memory.block == nullptr)
            {
                core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            }
#endif
            destroyNativeBuffer(impl, *payload);
            delete payload;
            record.native = nullptr;
        }

        Result<core::ArenaPage> createArenaPage(void* context, uint64_t size)
        {
            core::DeviceCore& core = *static_cast<core::DeviceCore*>(context);
            DeviceImpl& impl = *static_cast<DeviceImpl*>(core.retireHooks().context);
            const BufferDesc desc{ .size = size, .memory = Memory::Upload, .usage = BufferUsage::IndirectArgs, .label = kArenaLabel };
            core::BufferRecord record = core::prepareBuffer(core, desc, {}, {}, {});
            // Created inside the arena's claim, the only point where the core locks in Release recording; only a
            // claim that makes a page reaches here.
            // The page prefers the BAR type even on a small BAR.
            Result<NativeBuffer> native = createNativeBuffer(impl, size, MemoryUse::ArenaPage, record.label, nullptr, 0);
            if (!native)
            {
                return std::unexpected(std::move(native.error()));
            }
            // The memory's GPU base address can have a weaker alignment than the binding offset. A page whose GPU
            // address misses the core's boundary would misalign frame data.
            if (native->address % core::kArenaPageAlignment != 0)
            {
                const std::string reason = std::format(
                    "frame-arena page \"{}\" has a GPU address off a {}-byte boundary ({:#x})", record.label, core::kArenaPageAlignment, native->address
                );
                destroyNativeBuffer(impl, *native);
                return std::unexpected(Error{ ErrorCategory::DriverFailure, reason });
            }
            auto* payload = new NativeBuffer(*native);
            core::DeviceCounts::add(impl.core.counts().cpuAllocations);
            record.native = payload;
            Result<Buffer> page = core::addFrameArenaPage(core, std::move(record));
            if (!page)
            {
                destroyNativeBuffer(impl, *payload);
                delete payload;
                return std::unexpected(std::move(page.error()));
            }
#ifndef NDEBUG
            impl.addresses.insert(payload->address, size, core::HandlePool<Buffer, core::BufferRecord>::slotIndex(*page), identityOf(*payload));
#endif
            // An address of frame data is the page's GPU address plus the offset, as every Vulkan address is.
            return core::ArenaPage{ .buffer = *page, .host = payload->memory.host, .size = size, .address = payload->address };
        }

        void retireHeap(void* context, core::HeapRecord& record)
        {
            auto* payload = static_cast<HeapPayload*>(record.native);
            if (payload == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
#if defined(ROJORHI_VULKAN_SETS)
            // The heap's block buffer goes with its memory; the core counts the memory's release.
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
#endif
            if (!impl.stager.deferHeapRelease(payload->memory))
            {
                impl.memory.free(payload->memory);
            }
            delete payload;
            record.native = nullptr;
        }
    } // namespace vulkan

    Result<Buffer> Device::createBuffer(const BufferDesc& desc, std::span<const std::byte> initial, Placement placement) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const bool placed = placement.heap.bits != 0;
        PlacementRequirements requirements;
        if (placed)
        {
            // The driver never sees a description the core rejects.
            core::checkBufferDesc(impl.core, desc);
            requirements = placedRequirements(impl, desc);
        }
        core::BufferRecord record = core::prepareBuffer(impl.core, desc, initial, placement, requirements);
        const auto* heap = placed ? static_cast<const vulkan::HeapPayload*>(core::checkedHeap(impl.core, placement.heap).native) : nullptr;
        Result<vulkan::NativeBuffer> native =
            vulkan::createNativeBuffer(impl, desc.size, vulkan::memoryUse(desc.memory), record.label, heap, placed ? placement.offset : 0);
        if (!native)
        {
            return std::unexpected(std::move(native.error()));
        }
        if (!initial.empty())
        {
            // Readback and sparse buffers take no initial data, so it is Upload memory, written through the mapping, or Gpu
            // memory, staged.
            if (desc.memory == Memory::Upload)
            {
                std::memcpy(native->memory.host, initial.data(), initial.size());
            }
            else if (vulkan::StagerWaitOutcome uploaded = impl.stager.uploadBuffer(impl, *native, initial); !uploaded.result)
            {
                if (uploaded.safeToFree)
                {
                    vulkan::destroyNativeBuffer(impl, *native);
                }
                return std::unexpected(std::move(uploaded.result.error()));
            }
        }
        auto* payload = new vulkan::NativeBuffer(*native);
        core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        record.native = payload;
        Result<Buffer> handle = core::addBuffer(impl.core, std::move(record));
        if (!handle)
        {
            vulkan::destroyNativeBuffer(impl, *payload);
            delete payload;
            return handle;
        }
        // The pool's record owns the payload now; the retire hook frees it.
#ifndef NDEBUG
        // Only Debug checks decode addresses, so only Debug builds keep the address map.
        impl.addresses.insert(payload->address, desc.size, core::HandlePool<Buffer, core::BufferRecord>::slotIndex(*handle), identityOf(*payload));
#endif
        return handle;
    }

    Result<Heap> Device::createHeap(const HeapDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::HeapRecord record = core::prepareHeap(desc);
        const uint32_t types = impl.heapTypes[static_cast<size_t>(desc.memory)];
        Result<vulkan::MemoryRange> memory = impl.memory.allocateHeap(vulkan::memoryUse(desc.memory), types, desc.size, record.label);
        if (!memory)
        {
            return std::unexpected(std::move(memory.error()));
        }
        auto* payload = new vulkan::HeapPayload{ *memory };
        core::DeviceCounts::add(impl.core.counts().cpuAllocations);
        record.size = desc.size;
        record.native = payload;
        const Heap handle = impl.core.pool<Heap>().allocate(std::move(record));
        if (handle.bits == 0)
        {
            impl.memory.free(payload->memory);
            delete payload;
            return std::unexpected(core::tableFull("heap", impl.core.pool<Heap>().capacity()));
        }
        return handle;
    }

    PlacementRequirements Device::placementRequirements(const BufferDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::checkBufferRequirementsQuery(impl.core, desc);
        return placedRequirements(impl, desc);
    }

    Addr Device::address(Buffer buffer, uint64_t offset) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const std::optional<uint64_t> base =
            core::readBufferAddress(impl.core, buffer, offset, impl.core.capabilities().limits.maxAddrOffset, [](const core::BufferRecord& record) {
                return static_cast<const vulkan::NativeBuffer*>(record.native)->address;
            });
        return base ? vulkan::encodeAddr(*base + offset) : Addr{};
    }

    std::byte* Device::cpuPointer(Buffer buffer) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        return core::readBufferCpuPointer(impl.core, buffer, [](const core::BufferRecord& record) {
            return static_cast<const vulkan::NativeBuffer*>(record.native)->memory.host;
        });
    }

    void Device::destroy(Buffer buffer) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
#ifndef NDEBUG
        // Only Debug checks decode addresses. The payload is read while the handle still holds its slot: once destroyed, a
        // frame may retire the slot and destroy the buffer. A bad handle is reported by the destroy before anything is
        // marked.
        const vulkan::NativeBuffer* payload = vulkan::bufferPayload(impl.core, buffer);
        const uint64_t identity = payload != nullptr ? identityOf(*payload) : 0;
        const uint64_t base = payload != nullptr ? payload->address : 0;
#endif
        core::destroyBuffer(impl.core, buffer);
#ifndef NDEBUG
        if (identity != 0)
        {
            impl.addresses.markDestroyed(base, identity);
        }
#endif
    }

    void Device::destroy(Heap heap) noexcept
    {
        core::destroyHeap(DeviceImpl::of(*this).core, heap);
    }
} // namespace rojoRHI
