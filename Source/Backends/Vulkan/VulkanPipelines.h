//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelines.h
/// @brief Declares Vulkan pipeline payloads, the pipeline cache and the `.vklib` shader library container.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Pipelines.h"
#include "Core/Records.h"
#include "VulkanApi.h"

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::vulkan {
    // The lines `rojorhi.vulkan.pipelinecache`, `version 1`, `rojorhi <major>.<minor>.<patch>` and `cache <cacheBytes>`,
    // each ended by one line feed; the bytes of `vkGetPipelineCacheData` follow it.
    std::string cacheBlobHeader(size_t cacheBytes);

    // The cache bytes of `blob`, none for `cache 0`, when its header is this version's and the Vulkan header that starts
    // them names `properties`' vendor, device and `pipelineCacheUUID`, which a driver changes whenever its cache would not
    // serve. The reason is a phrase that completes "the pipeline cache blob ...".
    std::expected<std::span<const std::byte>, std::string_view> cacheBytesOf(std::span<const std::byte> blob, const VkPhysicalDeviceProperties& properties);

    // A `VkPipelineCache`, internally synchronized, so creations and `data` run side by side with no lock of RojoRHI's.
    // A device created with `DeviceDesc::pipelineCacheData` cleared and no blob has none; with a blob it has one made
    // from it, which serves hits while misses compile outside it, and `data` returns an empty blob (chapter 06).
    class PipelineCache
    {
      public:
        // An empty blob reports nothing. A blob `cacheBytesOf` refuses is one warning and an empty cache, as is one
        // `vkCreatePipelineCache` refuses; a cache that cannot be made even empty is one warning and none.
        void open(DeviceImpl& impl, std::span<const std::byte> blob);

        // `VK_NULL_HANDLE` when the device has none, so every creation compiles.
        VkPipelineCache handle() const
        {
            return m_cache;
        }

        // The header and the cache's bytes, or an empty blob on a device that records no pipelines.
        Result<std::vector<std::byte>> data(DeviceImpl& impl) const;

        // Only once every pipeline of the device has retired.
        void destroy(DeviceImpl& impl);

      private:
        VkPipelineCache m_cache = VK_NULL_HANDLE;
        VkResult m_refused = VK_SUCCESS; // What vkCreatePipelineCache returned when a recording device has no cache.
    };

#if defined(ROJORHI_VULKAN_SETS)
    // A `sets` build's libraries hold the sets modules under a magic line of their own, so that neither form's library
    // loads on the other.
    inline constexpr std::string_view kLibraryMagic = "rojorhi.vulkan.sets.shaderlibrary";
    inline constexpr std::string_view kHeapLibraryMagic = "rojorhi.vulkan.shaderlibrary";
    // The `sets` library always carries the `vertexwrites` line, so that one without it is not read as naming no entry.
    inline constexpr bool kLibraryRequiresVertexWrites = true;
    // It always carries the `pointsize` line too, which no heap library does.
    inline constexpr bool kLibraryRequiresPointSize = true;
#else
    inline constexpr std::string_view kLibraryMagic = "rojorhi.vulkan.shaderlibrary";
    inline constexpr bool kLibraryRequiresVertexWrites = false;
    inline constexpr bool kLibraryRequiresPointSize = false;
#endif

    // `core::parseShaderLibrary` with the Vulkan form: the magic `kLibraryMagic`, the required `drawid` line, a
    // `vertexwrites` line, optional unless `kLibraryRequiresVertexWrites`, a `pointsize` line where
    // `kLibraryRequiresPointSize`, optional `float16` and `waves` lines, optional `colorreads` lines after every other
    // header line, the `spirv` payload line, and each entry's slice
    // checked to be a SPIR-V module of whole words, starting with SPIR-V's magic number, that holds one `OpEntryPoint`, of
    // the entry's name and its stage's execution model, is below SPIR-V 1.6 where the `waves` line names the entry, and,
    // for a compute, task or mesh entry, has a `LocalSize` execution mode matching the entry line's size (chapter 05 part
    // 4).
    Result<core::LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob);

    // One `VkShaderModule` per entry, in the order of `ShaderLibraryRecord::entries`; null for an entry the device cannot
    // run: one that needs float16 without `Capabilities::float16`, a compute entry that needs a class of wave operation
    // the device lacks in compute, or a task or mesh entry of a `sets` build.
    struct LibraryPayload
    {
        std::vector<VkShaderModule> modules;
    };

    // `context` is the DeviceImpl: destroys each module made. Runs under the shader library pool's lock.
    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record);

    // Fixed from creation to retirement, so recording reads it with no lock.
    struct PipelinePayload
    {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineBindPoint point = VK_PIPELINE_BIND_POINT_GRAPHICS;
        VkPrimitiveTopology defaultTopology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM; // Only vertex pipelines have a topology.
#if defined(ROJORHI_VULKAN_SETS)
        bool readsColorAttachment = false; // Created with GlobalSet::colorReadPipelineLayout; needs set 1 bound.
#endif
    };

    // For `RGB9E5Float` the core guarantees R, G and B. `VUID-VkGraphicsPipelineCreateInfo-None-09043` allows all
    // four component bits or none, so pass all four.
    VkColorComponentFlags colorWriteMask(Format format, ColorWriteMask mask);

    // `context` is the DeviceImpl; a null payload is skipped. Runs under the pipeline pool's lock.
    void retirePipeline(void* context, core::PipelineRecord& record);
} // namespace rojoRHI::vulkan
