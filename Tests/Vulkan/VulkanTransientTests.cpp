//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanTransientTests.cpp
/// @brief Tests Vulkan transient attachments on a device: capability, create info, fallback, pass ops and lazy allocation.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/MessageScope.h"
#include "Support/RequireCreated.h"
#include "TestSeams.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace rojoRHI;
using namespace rojoRHI::vulkan;

namespace {
    constexpr Extent3D kExtent{ 16, 16, 1 };
    constexpr Rect2D kArea{ 0, 0, 16, 16 };
    constexpr VkMemoryPropertyFlags kExcludedLazyFlags =
        VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;

    class Errors
    {
      public:
        Errors() : m_scope(&collect, this)
        {
        }

        Errors(const Errors&) = delete;
        Errors& operator=(const Errors&) = delete;

        std::vector<std::string> messages()
        {
            const std::lock_guard lock(m_mutex);
            return m_messages;
        }

      private:
        static void collect(MessageSeverity severity, std::string_view message, void* user)
        {
            if (severity != MessageSeverity::Error)
            {
                return;
            }
            Errors& self = *static_cast<Errors*>(user);
            const std::lock_guard lock(self.m_mutex);
            self.m_messages.emplace_back(message);
        }

        std::mutex m_mutex;
        std::vector<std::string> m_messages;
        // Declared last so the scope detaches and waits for in-flight calls before the state above is destroyed.
        test::MessageScope m_scope;
    };

    void checkNoErrors(Errors& errors)
    {
        for (const std::string& message : errors.messages())
        {
            FAIL_CHECK(message);
        }
    }

    bool deviceHasChosenLazyType(const VkPhysicalDeviceMemoryProperties& properties)
    {
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
        {
            const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
            if ((flags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0 && (flags & kExcludedLazyFlags) == 0)
            {
                return true;
            }
        }
        return false;
    }

    struct CapturedFormatQuery
    {
        VkImageUsageFlags usage = 0;
        VkImageCreateFlags flags = 0;
        bool hasNext = false;
    };

    struct CapturedImageCreate
    {
        VkImageUsageFlags usage = 0;
        VkImageCreateFlags flags = 0;
        bool hasNext = false;
        VkImage image = VK_NULL_HANDLE;
    };

    class TextureCreateCapture
    {
      public:
        explicit TextureCreateCapture(Device device)
            : m_impl(DeviceImpl::of(device)), m_nativeQuery(m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2), m_nativeCreate(m_impl.vkd.vkCreateImage),
              m_nativeSubmit(m_impl.vkd.vkQueueSubmit2)
        {
            s_active = this;
            m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2 = &query;
            m_impl.vkd.vkCreateImage = &create;
            m_impl.vkd.vkQueueSubmit2 = &submit;
        }

        ~TextureCreateCapture()
        {
            m_impl.vki.vkGetPhysicalDeviceImageFormatProperties2 = m_nativeQuery;
            m_impl.vkd.vkCreateImage = m_nativeCreate;
            m_impl.vkd.vkQueueSubmit2 = m_nativeSubmit;
            s_active = nullptr;
        }

        TextureCreateCapture(const TextureCreateCapture&) = delete;
        TextureCreateCapture& operator=(const TextureCreateCapture&) = delete;

        void reset()
        {
            queries.clear();
            creates.clear();
            submits = 0;
        }

        std::vector<CapturedFormatQuery> queries;
        std::vector<CapturedImageCreate> creates;
        uint32_t submits = 0;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        query(VkPhysicalDevice physical, const VkPhysicalDeviceImageFormatInfo2* info, VkImageFormatProperties2* properties) noexcept
        {
            s_active->queries.push_back(CapturedFormatQuery{ info->usage, info->flags, info->pNext != nullptr });
            return s_active->m_nativeQuery(physical, info, properties);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        create(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* allocator, VkImage* image) noexcept
        {
            const VkResult result = s_active->m_nativeCreate(device, info, allocator, image);
            s_active->creates.push_back(
                CapturedImageCreate{ info->usage, info->flags, info->pNext != nullptr, result == VK_SUCCESS ? *image : VK_NULL_HANDLE }
            );
            return result;
        }

        static VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) noexcept
        {
            ++s_active->submits;
            return s_active->m_nativeSubmit(queue, count, submits, fence);
        }

        static inline thread_local TextureCreateCapture* s_active = nullptr;
        DeviceImpl& m_impl;
        PFN_vkGetPhysicalDeviceImageFormatProperties2 m_nativeQuery;
        PFN_vkCreateImage m_nativeCreate;
        PFN_vkQueueSubmit2 m_nativeSubmit;
    };

    struct CapturedAllocation
    {
        uint32_t type = 0;
        VkDeviceSize size = 0;
        VkMemoryAllocateFlags flags = 0;
        VkImage dedicatedImage = VK_NULL_HANDLE;
        VkBuffer dedicatedBuffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkResult result = VK_SUCCESS;
    };

    class AllocationCapture
    {
      public:
        explicit AllocationCapture(Device device)
            : m_impl(DeviceImpl::of(device)), m_nativeAllocate(m_impl.vkd.vkAllocateMemory), m_nativeFree(m_impl.vkd.vkFreeMemory)
        {
            s_active = this;
            m_impl.vkd.vkAllocateMemory = &allocate;
            m_impl.vkd.vkFreeMemory = &free;
        }

        ~AllocationCapture()
        {
            m_impl.vkd.vkAllocateMemory = m_nativeAllocate;
            m_impl.vkd.vkFreeMemory = m_nativeFree;
            s_active = nullptr;
        }

        AllocationCapture(const AllocationCapture&) = delete;
        AllocationCapture& operator=(const AllocationCapture&) = delete;

        void reset()
        {
            allocations.clear();
            freed.clear();
        }

        std::vector<uint32_t> failTypes;
        std::vector<CapturedAllocation> allocations;
        std::vector<VkDeviceMemory> freed;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL
        allocate(VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory) noexcept
        {
            CapturedAllocation entry;
            entry.type = info->memoryTypeIndex;
            entry.size = info->allocationSize;
            for (const auto* next = static_cast<const VkBaseInStructure*>(info->pNext); next != nullptr; next = next->pNext)
            {
                if (next->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO)
                {
                    entry.flags = reinterpret_cast<const VkMemoryAllocateFlagsInfo*>(next)->flags;
                }
                else if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
                {
                    const auto* dedicated = reinterpret_cast<const VkMemoryDedicatedAllocateInfo*>(next);
                    entry.dedicatedImage = dedicated->image;
                    entry.dedicatedBuffer = dedicated->buffer;
                }
            }
            if (std::ranges::find(s_active->failTypes, entry.type) != s_active->failTypes.end())
            {
                entry.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                s_active->allocations.push_back(entry);
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            entry.result = s_active->m_nativeAllocate(device, info, callbacks, memory);
            entry.memory = entry.result == VK_SUCCESS ? *memory : VK_NULL_HANDLE;
            s_active->allocations.push_back(entry);
            return entry.result;
        }

        static VKAPI_ATTR void VKAPI_CALL free(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* callbacks) noexcept
        {
            s_active->freed.push_back(memory);
            s_active->m_nativeFree(device, memory, callbacks);
        }

        static inline thread_local AllocationCapture* s_active = nullptr;
        DeviceImpl& m_impl;
        PFN_vkAllocateMemory m_nativeAllocate;
        PFN_vkFreeMemory m_nativeFree;
    };

    struct CapturedRendering
    {
        std::vector<std::pair<VkAttachmentLoadOp, VkAttachmentStoreOp>> colors;
        std::optional<std::pair<VkAttachmentLoadOp, VkAttachmentStoreOp>> depth;
        std::optional<std::pair<VkAttachmentLoadOp, VkAttachmentStoreOp>> stencil;
    };

    class PassAndBarrierCapture
    {
      public:
        explicit PassAndBarrierCapture(Device device)
            : m_impl(DeviceImpl::of(device)), m_nativeBegin(m_impl.vkd.vkCmdBeginRendering), m_nativeBarrier(m_impl.vkd.vkCmdPipelineBarrier2)
        {
            s_active = this;
            m_impl.vkd.vkCmdBeginRendering = &begin;
            m_impl.vkd.vkCmdPipelineBarrier2 = &barrier;
        }

        ~PassAndBarrierCapture()
        {
            m_impl.vkd.vkCmdBeginRendering = m_nativeBegin;
            m_impl.vkd.vkCmdPipelineBarrier2 = m_nativeBarrier;
            s_active = nullptr;
        }

        PassAndBarrierCapture(const PassAndBarrierCapture&) = delete;
        PassAndBarrierCapture& operator=(const PassAndBarrierCapture&) = delete;

        std::vector<CapturedRendering> passes;
        std::vector<VkImageMemoryBarrier2> imageBarriers;

      private:
        static VKAPI_ATTR void VKAPI_CALL begin(VkCommandBuffer commands, const VkRenderingInfo* info) noexcept
        {
            CapturedRendering pass;
            for (uint32_t i = 0; i < info->colorAttachmentCount; ++i)
            {
                pass.colors.emplace_back(info->pColorAttachments[i].loadOp, info->pColorAttachments[i].storeOp);
            }
            if (info->pDepthAttachment != nullptr)
            {
                pass.depth = { info->pDepthAttachment->loadOp, info->pDepthAttachment->storeOp };
            }
            if (info->pStencilAttachment != nullptr)
            {
                pass.stencil = { info->pStencilAttachment->loadOp, info->pStencilAttachment->storeOp };
            }
            s_active->passes.push_back(std::move(pass));
            s_active->m_nativeBegin(commands, info);
        }

        static VKAPI_ATTR void VKAPI_CALL barrier(VkCommandBuffer commands, const VkDependencyInfo* info) noexcept
        {
            for (uint32_t i = 0; i < info->imageMemoryBarrierCount; ++i)
            {
                s_active->imageBarriers.push_back(info->pImageMemoryBarriers[i]);
            }
            s_active->m_nativeBarrier(commands, info);
        }

        static inline thread_local PassAndBarrierCapture* s_active = nullptr;
        DeviceImpl& m_impl;
        PFN_vkCmdBeginRendering m_nativeBegin;
        PFN_vkCmdPipelineBarrier2 m_nativeBarrier;
    };

    VkMemoryRequirements transientImageRequirements(const DeviceImpl& impl, const TextureDesc& desc)
    {
        ImageCreateDesc createDesc = imageCreateDesc(desc);
        createDesc.link();
        VkDeviceImageMemoryRequirements query{ VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS };
        query.pCreateInfo = &createDesc.info;
        VkMemoryRequirements2 requirements{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
        impl.vkd.vkGetDeviceImageMemoryRequirements(impl.device, &query, &requirements);
        return requirements.memoryRequirements;
    }

    // Finds a non-host-visible DEVICE_LOCAL type accepted by the transient color image whose heap fits it and still leaves a non-lazy Gpu type.
    std::optional<uint32_t> findPretendLazyType(const DeviceImpl& impl, const TextureDesc& desc)
    {
        const VkPhysicalDeviceMemoryProperties& props = impl.memory.properties();
        const VkMemoryRequirements req = transientImageRequirements(impl, desc);
        for (uint32_t type = props.memoryTypeCount; type-- > 0;)
        {
            const VkMemoryPropertyFlags flags = props.memoryTypes[type].propertyFlags;
            if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0 || (flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | kExcludedLazyFlags)) != 0 ||
                (req.memoryTypeBits & (1u << type)) == 0 || props.memoryHeaps[props.memoryTypes[type].heapIndex].size < req.size)
            {
                continue;
            }
            if (!chooseMemoryTypes(props, MemoryUse::Gpu, req.memoryTypeBits & ~(1u << type), false).empty())
            {
                return type;
            }
        }
        return std::nullopt;
    }
} // namespace

TEST_CASE("memorylessAttachments agrees with the physical device's non-excluded lazily allocated memory types", "[vulkan]")
{
    Errors errors;
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        const DeviceImpl& impl = DeviceImpl::of(*created);
        VkPhysicalDeviceMemoryProperties nativeProps = {};
        impl.vki.vkGetPhysicalDeviceMemoryProperties(impl.physical, &nativeProps);
        CHECK(created->capabilities().memorylessAttachments == deviceHasChosenLazyType(nativeProps));
        CHECK(created->capabilities().memorylessAttachments == hasMemorylessAttachments(impl.memory.properties()));
        destroyDevice(*created);
    }
    checkNoErrors(errors);
}

TEST_CASE("Transient images drop transfer and mutable-format flags and skip the initial layout transition", "[vulkan]")
{
    Errors errors;
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        Device device = *created;
        {
            TextureCreateCapture capture(device);

            const auto checkTransient = [&](const TextureDesc& desc, VkImageUsageFlags expectedUsage) {
                capture.reset();
                const uint64_t submitsBefore = device.counters().nativeSubmitCalls;
                const Texture texture = test::requireCreated(device.createTexture(desc), "transient texture");
                REQUIRE(capture.queries.size() == 1);
                CHECK(capture.queries[0].usage == expectedUsage);
                CHECK(capture.queries[0].flags == 0u);
                CHECK_FALSE(capture.queries[0].hasNext);
                REQUIRE(capture.creates.size() == 1);
                CHECK(capture.creates[0].usage == expectedUsage);
                CHECK(capture.creates[0].flags == 0u);
                CHECK_FALSE(capture.creates[0].hasNext);
                CHECK(capture.submits == 0u);
                CHECK(device.counters().nativeSubmitCalls == submitsBefore);
                device.destroy(texture);
            };

            checkTransient(
                TextureDesc{ .format = Format::RGBA8Unorm,
                             .extent = kExtent,
                             .usage = TextureUsage::RenderTarget | TextureUsage::Transient,
                             .label = "test.transient.color" },
                VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
            );
            checkTransient(
                TextureDesc{ .format = Format::D32FloatS8,
                             .extent = kExtent,
                             .usage = TextureUsage::DepthStencil | TextureUsage::Transient,
                             .label = "test.transient.depth" },
                VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
            );
            if (device.capabilities().colorAttachmentRead)
            {
                checkTransient(
                    TextureDesc{ .format = Format::RGBA16Float,
                                 .extent = kExtent,
                                 .usage = TextureUsage::RenderTarget | TextureUsage::AttachmentRead | TextureUsage::Transient,
                                 .label = "test.transient.colorRead" },
                    VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT
                );
            }

            // Contrast with a non-transient RenderTarget texture, which keeps transfers, drops mutable sRGB flags and submits its GENERAL transition.
            capture.reset();
            const Texture ordinary = test::requireCreated(
                device.createTexture(
                    TextureDesc{ .format = Format::RGBA8Unorm, .extent = kExtent, .usage = TextureUsage::RenderTarget, .label = "test.ordinary.color" }
                ),
                "ordinary texture"
            );
            REQUIRE(capture.creates.size() == 1);
            CHECK((capture.creates[0].usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0);
            CHECK((capture.creates[0].usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0);
            CHECK((capture.creates[0].flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0);
            CHECK_FALSE(capture.creates[0].hasNext);
            CHECK(capture.submits == 1u);
            device.destroy(ordinary);
        }
        destroyDevice(device);
    }
    checkNoErrors(errors);
}

TEST_CASE("a Transient texture falls back on this device and passes load, store and discard barriers unchanged", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const Texture color = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = Format::RGBA8Unorm,
                             .extent = kExtent,
                             .usage = TextureUsage::RenderTarget | TextureUsage::Transient,
                             .label = "test.transient.passColor" }
            ),
            "transient color"
        );
        const Texture depth = test::requireCreated(
            kit.device.createTexture(
                TextureDesc{ .format = Format::D32FloatS8,
                             .extent = kExtent,
                             .usage = TextureUsage::DepthStencil | TextureUsage::Transient,
                             .label = "test.transient.passDepth" }
            ),
            "transient depth"
        );

        const NativeTexture* colorNative = texturePayload(DeviceImpl::of(kit.device).core, color);
        REQUIRE(colorNative != nullptr);
        CHECK(colorNative->ownsMemory);
        if (!kit.device.capabilities().memorylessAttachments)
        {
            const VkMemoryPropertyFlags flags = DeviceImpl::of(kit.device).memory.properties().memoryTypes[colorNative->memory.type].propertyFlags;
            CHECK((flags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) == 0);
        }

        CommandList list = kit.list(QueueType::Graphics, "test.transient.pass");
        {
            PassAndBarrierCapture capture(kit.device);
            const std::array firstBarriers{
                TextureBarrier{ .texture = color,
                                .srcStage = Stage::None,
                                .srcAccess = Access::None,
                                .dstStage = Stage::ColorAttachment,
                                .dstAccess = Access::ColorAttachmentWrite,
                                .oldLayout = Layout::Undefined,
                                .newLayout = Layout::ColorAttachment },
                TextureBarrier{ .texture = depth,
                                .srcStage = Stage::None,
                                .srcAccess = Access::None,
                                .dstStage = Stage::DepthStencil,
                                .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                .oldLayout = Layout::Undefined,
                                .newLayout = Layout::DepthStencilWrite },
            };
            list.barrier({}, {}, firstBarriers);
            const std::array firstColors{ ColorAttachment{ .texture = color, .load = LoadOp::Clear, .store = StoreOp::DontCare } };
            list.beginRenderPass(
                RenderPassDesc{ .colors = firstColors,
                                .depth = { .texture = depth,
                                           .load = LoadOp::Clear,
                                           .store = StoreOp::DontCare,
                                           .stencilLoad = LoadOp::Clear,
                                           .stencilStore = StoreOp::DontCare },
                                .area = kArea,
                                .label = "transient.first" }
            );
            list.endRenderPass();

            const std::array reuseBarriers{
                TextureBarrier{ .texture = color,
                                .srcStage = Stage::ColorAttachment,
                                .srcAccess = Access::None,
                                .dstStage = Stage::ColorAttachment,
                                .dstAccess = Access::ColorAttachmentWrite,
                                .oldLayout = Layout::Undefined,
                                .newLayout = Layout::ColorAttachment },
                TextureBarrier{ .texture = depth,
                                .srcStage = Stage::DepthStencil,
                                .srcAccess = Access::None,
                                .dstStage = Stage::DepthStencil,
                                .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                .oldLayout = Layout::Undefined,
                                .newLayout = Layout::DepthStencilWrite },
            };
            list.barrier({}, {}, reuseBarriers);
            const std::array secondColors{ ColorAttachment{ .texture = color, .load = LoadOp::DontCare, .store = StoreOp::DontCare } };
            list.beginRenderPass(
                RenderPassDesc{ .colors = secondColors,
                                .depth = { .texture = depth,
                                           .load = LoadOp::DontCare,
                                           .store = StoreOp::DontCare,
                                           .stencilLoad = LoadOp::DontCare,
                                           .stencilStore = StoreOp::DontCare },
                                .area = kArea,
                                .label = "transient.second" }
            );
            list.endRenderPass();

            const std::array depthReuseBarrier{
                TextureBarrier{ .texture = depth,
                                .srcStage = Stage::DepthStencil,
                                .srcAccess = Access::None,
                                .dstStage = Stage::DepthStencil,
                                .dstAccess = Access::DepthStencilRead | Access::DepthStencilWrite,
                                .oldLayout = Layout::Undefined,
                                .newLayout = Layout::DepthStencilWrite },
            };
            list.barrier({}, {}, depthReuseBarrier);
            list.beginRenderPass(
                RenderPassDesc{ .depth = { .texture = depth,
                                           .load = LoadOp::Clear,
                                           .store = StoreOp::DontCare,
                                           .stencilLoad = LoadOp::DontCare,
                                           .stencilStore = StoreOp::DontCare },
                                .area = kArea,
                                .label = "transient.depthClearStencilDontCare" }
            );
            list.endRenderPass();

            list.barrier({}, {}, depthReuseBarrier);
            list.beginRenderPass(
                RenderPassDesc{ .depth = { .texture = depth,
                                           .load = LoadOp::DontCare,
                                           .store = StoreOp::DontCare,
                                           .stencilLoad = LoadOp::Clear,
                                           .stencilStore = StoreOp::DontCare },
                                .area = kArea,
                                .label = "transient.depthDontCareStencilClear" }
            );
            list.endRenderPass();

            REQUIRE(capture.passes.size() == 4);
            REQUIRE(capture.passes[0].colors.size() == 1);
            CHECK(capture.passes[0].colors[0] == std::pair{ VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[0].depth.has_value());
            CHECK(*capture.passes[0].depth == std::pair{ VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[0].stencil.has_value());
            CHECK(*capture.passes[0].stencil == std::pair{ VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[1].colors.size() == 1);
            CHECK(capture.passes[1].colors[0] == std::pair{ VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[1].depth.has_value());
            CHECK(*capture.passes[1].depth == std::pair{ VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[1].stencil.has_value());
            CHECK(*capture.passes[1].stencil == std::pair{ VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            CHECK(capture.passes[2].colors.empty());
            REQUIRE(capture.passes[2].depth.has_value());
            CHECK(*capture.passes[2].depth == std::pair{ VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[2].stencil.has_value());
            CHECK(*capture.passes[2].stencil == std::pair{ VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            CHECK(capture.passes[3].colors.empty());
            REQUIRE(capture.passes[3].depth.has_value());
            CHECK(*capture.passes[3].depth == std::pair{ VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE });
            REQUIRE(capture.passes[3].stencil.has_value());
            CHECK(*capture.passes[3].stencil == std::pair{ VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE });

            constexpr VkAccessFlags2 kDepthReadWrite = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            REQUIRE(capture.imageBarriers.size() == 6);
            CHECK(capture.imageBarriers[0].dstAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            CHECK(capture.imageBarriers[1].dstAccessMask == kDepthReadWrite);
            CHECK(capture.imageBarriers[2].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
            CHECK(capture.imageBarriers[2].newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            CHECK(capture.imageBarriers[2].srcStageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
            CHECK(capture.imageBarriers[2].srcAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            CHECK(capture.imageBarriers[2].dstAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            CHECK(capture.imageBarriers[3].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
            CHECK(capture.imageBarriers[3].newLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            CHECK(capture.imageBarriers[3].srcStageMask == (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT));
            CHECK(capture.imageBarriers[3].srcAccessMask == VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
            CHECK(capture.imageBarriers[3].dstAccessMask == kDepthReadWrite);
            CHECK(capture.imageBarriers[4].dstAccessMask == kDepthReadWrite);
            CHECK(capture.imageBarriers[5].dstAccessMask == kDepthReadWrite);
        }
        kit.run(std::array{ list });
        kit.device.destroy(depth);
        kit.device.destroy(color);
    }
    checkNoErrors(errors);
}

TEST_CASE("a Transient texture takes dedicated memory of a lazy type and falls back on OutOfMemory", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    const TextureDesc colorDesc{
        .format = Format::RGBA8Unorm, .extent = kExtent, .usage = TextureUsage::RenderTarget | TextureUsage::Transient, .label = "test.transient.lazy"
    };
    std::optional<uint32_t> pretendType;
    bool realLazy = false;
    {
        Result<Device> probe = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(probe.has_value());
        const DeviceImpl& impl = DeviceImpl::of(*probe);
        realLazy = probe->capabilities().memorylessAttachments;
        if (!realLazy)
        {
            pretendType = findPretendLazyType(impl, colorDesc);
        }
        destroyDevice(*probe);
    }
    if (!realLazy && !pretendType.has_value())
    {
        SKIP("the Vulkan device has no spare non-host-visible DEVICE_LOCAL memory type for ForceLazyMemoryType");
    }

    // Without a real lazy type, ForceLazyMemoryType marks a spare DEVICE_LOCAL type lazy so the backend's dedicated
    // path runs with valid API arguments; it does not test unbacked memory savings on the GPU.
    std::optional<ForceLazyMemoryType> seam;
    if (!realLazy)
    {
        seam.emplace(*pretendType);
    }

    {
        constexpr uint32_t framesInFlight = 2;
        test::GpuKit kit(framesInFlight);
        DeviceImpl& impl = DeviceImpl::of(kit.device);
        REQUIRE(kit.device.capabilities().memorylessAttachments);
        const VkPhysicalDeviceMemoryProperties& props = impl.memory.properties();
        const VkMemoryRequirements req = transientImageRequirements(impl, colorDesc);
        const std::vector<uint32_t> eligibleLazy = chooseMemoryTypes(props, MemoryUse::Transient, req.memoryTypeBits, false);
        std::vector<uint32_t> usableLazy;
        for (const uint32_t type : eligibleLazy)
        {
            if (props.memoryHeaps[props.memoryTypes[type].heapIndex].size >= req.size)
            {
                usableLazy.push_back(type);
            }
        }
        const std::vector<uint32_t> ordinaryTypes = chooseMemoryTypes(props, MemoryUse::Gpu, req.memoryTypeBits, false);
        if (!realLazy)
        {
            REQUIRE_FALSE(usableLazy.empty());
            REQUIRE_FALSE(ordinaryTypes.empty());
        }

        const auto countSucceeded = [](const std::vector<CapturedAllocation>& entries) {
            uint64_t count = 0;
            for (const CapturedAllocation& entry : entries)
            {
                count += entry.result == VK_SUCCESS ? 1u : 0u;
            }
            return count;
        };

        {
            AllocationCapture capture(kit.device);
            const auto checkDeferredFree = [&](VkDeviceMemory memory) {
                CHECK(std::ranges::count(capture.freed, memory) == 0);
                for (uint32_t frame = 0; frame < framesInFlight; ++frame)
                {
                    kit.nextFrame();
                    CHECK(std::ranges::count(capture.freed, memory) == (frame + 1 == framesInFlight ? 1 : 0));
                }
            };

            const uint64_t gpuBefore = kit.device.counters().gpuAllocations;
            const Texture texture = test::requireCreated(kit.device.createTexture(colorDesc), "transient texture");
            const NativeTexture* native = texturePayload(impl.core, texture);
            REQUIRE(native != nullptr);
            CHECK(native->ownsMemory);
            const uint64_t succeeded = countSucceeded(capture.allocations);
            CHECK(kit.device.counters().gpuAllocations == gpuBefore + succeeded);
            const VkDeviceMemory textureMemory = native->memory.memory;
            const bool textureDedicated = native->memory.block == nullptr;

            if (usableLazy.empty())
            {
                // The device reports lazy memory elsewhere, but no lazy type is both accepted by this image and large enough.
                CHECK(std::ranges::find(eligibleLazy, native->memory.type) == eligibleLazy.end());
                CHECK(std::ranges::find(ordinaryTypes, native->memory.type) != ordinaryTypes.end());
                for (const CapturedAllocation& entry : capture.allocations)
                {
                    CHECK(std::ranges::find(eligibleLazy, entry.type) == eligibleLazy.end());
                }
                kit.device.destroy(texture);
                if (textureDedicated)
                {
                    checkDeferredFree(textureMemory);
                }
            }
            else
            {
                for (const CapturedAllocation& entry : capture.allocations)
                {
                    if (entry.result != VK_SUCCESS)
                    {
                        CHECK(std::ranges::find(usableLazy, entry.type) != usableLazy.end());
                        CHECK(entry.result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
                    }
                }
                if (std::ranges::find(usableLazy, native->memory.type) != usableLazy.end())
                {
                    CHECK(textureDedicated);
                    if (!realLazy)
                    {
                        CHECK(native->memory.type == *pretendType);
                    }
                    CHECK(succeeded == 1u);
                    const auto it = std::ranges::find_if(capture.allocations, [](const CapturedAllocation& entry) { return entry.result == VK_SUCCESS; });
                    REQUIRE(it != capture.allocations.end());
                    CHECK(it->type == native->memory.type);
                    CHECK(it->size == req.size);
                    CHECK(it->flags == 0u);
                    CHECK(it->dedicatedImage == native->image);
                    CHECK(it->dedicatedBuffer == VK_NULL_HANDLE);
                }
                else
                {
                    CHECK_FALSE(capture.allocations.empty());
                    CHECK(std::ranges::find(eligibleLazy, native->memory.type) == eligibleLazy.end());
                    CHECK(std::ranges::find(ordinaryTypes, native->memory.type) != ordinaryTypes.end());
                }

                CommandList list = kit.list(QueueType::Graphics, "test.transient.lazyPass");
                const std::array barrier{ TextureBarrier{ .texture = texture,
                                                          .srcStage = Stage::None,
                                                          .srcAccess = Access::None,
                                                          .dstStage = Stage::ColorAttachment,
                                                          .dstAccess = Access::ColorAttachmentWrite,
                                                          .oldLayout = Layout::Undefined,
                                                          .newLayout = Layout::ColorAttachment } };
                list.barrier({}, {}, barrier);
                const std::array colors{ ColorAttachment{ .texture = texture, .load = LoadOp::Clear, .store = StoreOp::DontCare } };
                list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "lazy" });
                list.endRenderPass();
                kit.run(std::array{ list });

                kit.device.destroy(texture);
                if (textureDedicated)
                {
                    checkDeferredFree(textureMemory);
                }

                // Injecting OutOfMemory on every eligible lazy type falls back to Gpu when an ordinary fallback exists.
                if (!ordinaryTypes.empty())
                {
                    capture.reset();
                    capture.failTypes = eligibleLazy;
                    const uint64_t fallbackBefore = kit.device.counters().gpuAllocations;
                    const Texture fallback = test::requireCreated(kit.device.createTexture(colorDesc), "fallback transient texture");
                    capture.failTypes.clear();
                    const NativeTexture* fallbackNative = texturePayload(impl.core, fallback);
                    REQUIRE(fallbackNative != nullptr);
                    CHECK(fallbackNative->ownsMemory);
                    CHECK(std::ranges::find(eligibleLazy, fallbackNative->memory.type) == eligibleLazy.end());
                    CHECK(std::ranges::find(ordinaryTypes, fallbackNative->memory.type) != ordinaryTypes.end());
                    REQUIRE_FALSE(capture.allocations.empty());
                    CHECK(std::ranges::find(usableLazy, capture.allocations[0].type) != usableLazy.end());
                    CHECK(capture.allocations[0].result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
                    for (const CapturedAllocation& entry : capture.allocations)
                    {
                        if (std::ranges::find(eligibleLazy, entry.type) != eligibleLazy.end())
                        {
                            CHECK(entry.result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
                        }
                    }
                    CHECK(kit.device.counters().gpuAllocations == fallbackBefore + countSucceeded(capture.allocations));
                    const VkDeviceMemory fallbackMemory = fallbackNative->memory.memory;
                    const bool fallbackDedicated = fallbackNative->memory.block == nullptr;
                    kit.device.destroy(fallback);
                    if (fallbackDedicated)
                    {
                        checkDeferredFree(fallbackMemory);
                    }
                }
            }
        }
    }
    checkNoErrors(errors);
}
