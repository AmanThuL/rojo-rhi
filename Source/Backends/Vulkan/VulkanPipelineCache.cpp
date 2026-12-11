//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelineCache.cpp
/// @brief Implements the Vulkan pipeline cache: its blob's header, the check of the driver's, and the cache's life; `VulkanPipelines.h` declares it.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanPipelines.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <vector>

namespace rojoRHI::vulkan {
    namespace {
        constexpr std::string_view kMagic = "rojorhi.vulkan.pipelinecache";
        // Bumped whenever the lines or what follows them change.
        constexpr std::string_view kFormatVersion = "version 1";
        constexpr std::string_view kCache = "cache ";

        std::optional<std::string_view> nextLine(std::string_view text, size_t& at)
        {
            const size_t end = text.find('\n', at);
            if (end == std::string_view::npos)
            {
                return std::nullopt;
            }
            const std::string_view line = text.substr(at, end - at);
            at = end + 1;
            return line;
        }

        template<typename T> uint64_t handleBits(T handle)
        {
            if constexpr (std::is_pointer_v<T>)
            {
                return reinterpret_cast<uint64_t>(handle);
            }
            else
            {
                return static_cast<uint64_t>(handle);
            }
        }
    } // namespace

    std::string cacheBlobHeader(size_t cacheBytes)
    {
        return std::format(
            "{}\n{}\nrojorhi {}.{}.{}\n{}{}\n", kMagic, kFormatVersion, ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH, kCache, cacheBytes
        );
    }

    std::expected<std::span<const std::byte>, std::string_view> cacheBytesOf(std::span<const std::byte> blob, const VkPhysicalDeviceProperties& properties)
    {
        const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
        size_t at = 0;
        if (nextLine(text, at) != kMagic)
        {
            return std::unexpected("was not written by the Vulkan backend");
        }
        if (nextLine(text, at) != kFormatVersion)
        {
            return std::unexpected("has another blob version");
        }
        const std::string version = std::format("rojorhi {}.{}.{}", ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH);
        if (nextLine(text, at) != version)
        {
            return std::unexpected("was written by another RojoRHI version");
        }
        constexpr std::string_view kMiscounted = "has a cache line that does not count the bytes after it";
        const std::optional<std::string_view> line = nextLine(text, at);
        if (!line || !line->starts_with(kCache))
        {
            return std::unexpected(kMiscounted);
        }
        const std::string_view count = line->substr(kCache.size());
        uint64_t size = 0;
        const auto [last, error] = std::from_chars(count.data(), count.data() + count.size(), size);
        if (count.empty() || error != std::errc() || last != count.data() + count.size() || size != blob.size() - at)
        {
            return std::unexpected(kMiscounted);
        }
        const std::span<const std::byte> cache = blob.subspan(at);
        // A device that could make no cache wrote none, which a later device takes as an empty cache.
        if (cache.empty())
        {
            return cache;
        }
        // `VkPipelineCacheHeaderVersionOne`, which every cache's data starts with.
        VkPipelineCacheHeaderVersionOne header{};
        if (cache.size() < sizeof(header))
        {
            return std::unexpected("holds cache bytes too short for Vulkan's cache header");
        }
        std::memcpy(&header, cache.data(), sizeof(header));
        // Version one's header is exactly 32 bytes (VUID-VkPipelineCacheHeaderVersionOne-headerSize-04967).
        if (header.headerSize != sizeof(header) || header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
        {
            return std::unexpected("holds cache bytes whose Vulkan cache header is not version one");
        }
        if (header.vendorID != properties.vendorID || header.deviceID != properties.deviceID)
        {
            return std::unexpected("was written on another device");
        }
        if (std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE) != 0)
        {
            return std::unexpected("was written by another driver");
        }
        return cache;
    }

    void PipelineCache::open(DeviceImpl& impl, std::span<const std::byte> blob)
    {
        // A device that records nothing and was given nothing has no cache to consult.
        if (blob.empty() && !impl.core.recordsPipelines())
        {
            return;
        }
        // Why the caller's blob is discarded, when it is; reported once, with the empty cache's outcome.
        std::string refused;
        VkPipelineCacheCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
        if (!blob.empty())
        {
            const auto cache = cacheBytesOf(blob, impl.floor.properties.core.properties);
            // An empty cache section serves nothing, so a device that records nothing has no use for a cache.
            if (cache && cache->empty() && !impl.core.recordsPipelines())
            {
                return;
            }
            if (cache)
            {
                // The driver copies the bytes, which live only until createDevice returns.
                info.initialDataSize = cache->size();
                info.pInitialData = cache->data();
                if (const VkResult created = impl.vkd.vkCreatePipelineCache(impl.device, &info, nullptr, &m_cache); created == VK_SUCCESS)
                {
                    core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
                    setName(impl.vki, impl.device, VK_OBJECT_TYPE_PIPELINE_CACHE, handleBits(m_cache), std::format("{}.pipelinecache", impl.core.label()));
                    return;
                }
                else
                {
                    m_cache = VK_NULL_HANDLE;
                    refused = std::format("holds cache bytes that vkCreatePipelineCache refused with {}", resultName(created));
                }
            }
            else
            {
                refused = cache.error();
            }
        }
        // A device that records nothing has no use for an empty cache: it would only keep its own misses.
        if (!impl.core.recordsPipelines())
        {
            ROJORHI_LOG_WARN("the pipeline cache blob {} and is discarded; every pipeline is compiled", refused);
            return;
        }
        info.initialDataSize = 0;
        info.pInitialData = nullptr;
        if (const VkResult created = impl.vkd.vkCreatePipelineCache(impl.device, &info, nullptr, &m_cache); created != VK_SUCCESS)
        {
            m_cache = VK_NULL_HANDLE;
            const std::string discarded = refused.empty() ? std::string() : std::format("the pipeline cache blob {} and is discarded; ", refused);
            ROJORHI_LOG_WARN(
                "{}vkCreatePipelineCache refused an empty cache with {}; every pipeline is compiled and none is cached", discarded, resultName(created)
            );
            m_refused = created;
            return;
        }
        core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
        setName(impl.vki, impl.device, VK_OBJECT_TYPE_PIPELINE_CACHE, handleBits(m_cache), std::format("{}.pipelinecache", impl.core.label()));
        if (!refused.empty())
        {
            ROJORHI_LOG_WARN("the pipeline cache blob {} and is discarded; every pipeline is compiled", refused);
        }
    }

    Result<std::vector<std::byte>> PipelineCache::data(DeviceImpl& impl) const
    {
        if (!impl.core.recordsPipelines())
        {
            return std::vector<std::byte>{};
        }
        // A recording device whose cache could not be made recorded nothing, which an empty blob would hide.
        if (m_cache == VK_NULL_HANDLE && m_refused != VK_SUCCESS)
        {
            return std::unexpected(failure(m_refused, "vkCreatePipelineCache at createDevice, so the device recorded no pipeline,"));
        }
        std::vector<std::byte> cache;
        if (m_cache != VK_NULL_HANDLE)
        {
            // Creations on other threads may grow the cache between the two calls. `VK_INCOMPLETE` writes the entries
            // that fit, which need not be the older ones chapter 06 promises, so it is retried with room to spare, and a
            // cache that outgrows every try is an error.
            VkResult written = VK_INCOMPLETE;
            for (int attempt = 0; attempt < 4 && written == VK_INCOMPLETE; ++attempt)
            {
                size_t size = 0;
                const VkResult sized = impl.vkd.vkGetPipelineCacheData(impl.device, m_cache, &size, nullptr);
                core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                if (sized != VK_SUCCESS)
                {
                    return std::unexpected(failure(sized, "vkGetPipelineCacheData"));
                }
                size += attempt == 0 ? 0 : size / 2;
                cache.resize(size);
                written = impl.vkd.vkGetPipelineCacheData(impl.device, m_cache, &size, cache.data());
                core::DeviceCounts::add(impl.core.counts().nativeHostCalls);
                if (written != VK_SUCCESS && written != VK_INCOMPLETE)
                {
                    return std::unexpected(failure(written, "vkGetPipelineCacheData"));
                }
                cache.resize(size);
            }
            if (written != VK_SUCCESS)
            {
                return std::unexpected(failure(written, "vkGetPipelineCacheData, as creations kept growing the cache,"));
            }
        }
        const std::string header = cacheBlobHeader(cache.size());
        const auto* text = reinterpret_cast<const std::byte*>(header.data());
        std::vector<std::byte> blob(text, text + header.size());
        blob.insert(blob.end(), cache.begin(), cache.end());
        return blob;
    }

    void PipelineCache::destroy(DeviceImpl& impl)
    {
        if (m_cache != VK_NULL_HANDLE)
        {
            impl.vkd.vkDestroyPipelineCache(impl.device, m_cache, nullptr);
            m_cache = VK_NULL_HANDLE;
        }
    }
} // namespace rojoRHI::vulkan
