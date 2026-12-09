//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelineTests.cpp
/// @brief Tests Vulkan pipelines on the device: graphics creation, the mesh drawId refusal and the pipeline cache.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "VulkanDevice.h"
#include "VulkanPipelines.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    Device makeDevice()
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
        REQUIRE(created.has_value());
        return *created;
    }

    ShaderLibrary loadLibrary(Device device, std::string_view name)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        Result<ShaderLibrary> library = device.loadShaderLibrary(blob, name);
        REQUIRE(library.has_value());
        return *library;
    }
} // namespace

TEST_CASE("colorWriteMask always maps RGB9E5Float to all four bits and preserves other formats' masks", "[vulkan]")
{
    constexpr VkColorComponentFlags kAll = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    CHECK(vulkan::colorWriteMask(Format::RGBA8Unorm, ColorWriteMask::None) == 0);
    CHECK(vulkan::colorWriteMask(Format::RGBA8Unorm, ColorWriteMask::R) == VK_COLOR_COMPONENT_R_BIT);
    CHECK(vulkan::colorWriteMask(Format::RGBA8Unorm, ColorWriteMask::G | ColorWriteMask::B) == (VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT));
    CHECK(vulkan::colorWriteMask(Format::RGBA8Unorm, ColorWriteMask::R | ColorWriteMask::A) == (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_A_BIT));
    CHECK(vulkan::colorWriteMask(Format::RGBA8Unorm, ColorWriteMask::All) == kAll);

    CHECK(vulkan::colorWriteMask(Format::RGB9E5Float, ColorWriteMask::R | ColorWriteMask::G | ColorWriteMask::B) == kAll);
    CHECK(vulkan::colorWriteMask(Format::RGB9E5Float, ColorWriteMask::All) == kAll);
}

// The Khronos validation layer aborts on an error in a Debug build, so creation alone is the check.
TEST_CASE("Vulkan vertex pipelines with every state chapter 06 bakes are created under the validation layer", "[vulkan]")
{
    Device device = makeDevice();
    const ShaderLibrary oracle = loadLibrary(device, "DrawOracle");
    const ShaderLibrary fragment = loadLibrary(device, "AbiFragment");
    const std::array targets{
        ColorTarget{ .format = Format::RGBA16Float,
                     .blend = { .enable = true,
                                .srcColor = BlendFactor::SrcAlpha,
                                .dstColor = BlendFactor::OneMinusSrcAlpha,
                                .colorOp = BlendOp::Add,
                                .srcAlpha = BlendFactor::Constant,
                                .dstAlpha = BlendFactor::OneMinusConstant,
                                .alphaOp = BlendOp::Max } },
        ColorTarget{ .format = Format::RGBA8Unorm, .writeMask = ColorWriteMask::R | ColorWriteMask::A },
    };
    const GraphicsPipelineDesc filled{
        .vertex = { oracle, "oracleVertexMain" },
        .fragment = { fragment, "fragmentMain" },
        .raster = { .cull = CullMode::Back, .frontFace = FrontFace::Clockwise, .depthClip = false, .depthBias = true },
        .depthStencil = { .depthTest = true,
                          .depthWrite = true,
                          .stencilTest = true,
                          .front = { .fail = StencilOp::Zero, .depthFail = StencilOp::IncrementWrap, .pass = StencilOp::Replace, .compare = CompareOp::Equal },
                          .back = { .compare = CompareOp::NotEqual } },
        .colors = targets,
        .depthFormat = Format::D32FloatS8,
        .label = "test.filled",
    };
    const Counters before = device.counters();
    Result<Pipeline> pipeline = device.createPipeline(filled);
    REQUIRE(pipeline.has_value());
    CHECK(device.counters().pipelinesCreated == before.pipelinesCreated + 1);
    device.destroy(*pipeline);

    // Lines, drawn as edges, with no fragment entry and a depth format without a stencil plane.
    GraphicsPipelineDesc lines = filled;
    lines.fragment = {};
    lines.primitive = PrimitiveClass::Line;
    lines.raster = { .fill = FillMode::Wireframe };
    lines.depthStencil = { .depthTest = true };
    lines.colors = {};
    lines.depthFormat = Format::D32Float;
    lines.label = "test.lines";
    pipeline = device.createPipeline(lines);
    REQUIRE(pipeline.has_value());
    device.destroy(*pipeline);
    device.destroy(oracle);
    device.destroy(fragment);
    destroyDevice(device);
}

TEST_CASE("a Vulkan mesh entry that calls drawId under a task stage is Unsupported, naming the portable form", "[vulkan]")
{
    Device device = makeDevice();
    const ShaderLibrary library = loadLibrary(device, "AbiMesh");
    const std::array targets{ ColorTarget{ .format = Format::RGBA8Unorm } };
    const Counters before = device.counters();
    const Result<Pipeline> refused = device.createPipeline(
        GraphicsPipelineDesc{ .task = { library, "taskMain" }, .mesh = { library, "meshMain" }, .colors = targets, .label = "test.abiMesh" }
    );
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::Unsupported);
    using Catch::Matchers::ContainsSubstring;
    CHECK_THAT(refused.error().message, ContainsSubstring("\"meshMain\"") && ContainsSubstring("\"taskMain\"") && ContainsSubstring("payload"));
    CHECK(device.counters().pipelinesCreated == before.pipelinesCreated);

    // The portable form, the task entry's call passed on in its payload, is created.
    Result<Pipeline> portable = device.createPipeline(
        GraphicsPipelineDesc{ .task = { library, "taskMain" },
                              .mesh = { library, "meshPortableMain" },
                              .fragment = { library, "fragmentMain" },
                              .colors = targets,
                              .label = "test.abiMeshPortable" }
    );
    REQUIRE(portable.has_value());
    device.destroy(*portable);
    device.destroy(library);
    destroyDevice(device);
}

namespace {
    std::vector<std::string> gWarnings;

    // The warnings about the pipeline cache; the loader's own, such as a driver it skipped, are about the machine.
    void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning && !message.starts_with("Vulkan Loader Message"))
        {
            gWarnings.emplace_back(message);
        }
    }

    struct WarningCollection
    {
        WarningCollection()
        {
            gWarnings.clear();
            setMessageCallback(collectWarning, nullptr);
        }

        ~WarningCollection()
        {
            setMessageCallback(nullptr, nullptr);
        }
    };

    Device deviceFrom(std::span<const std::byte> blob, bool record)
    {
        Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCache = blob, .pipelineCacheData = record });
        REQUIRE(created.has_value());
        return *created;
    }

    struct PipelineTestDevice
    {
        PipelineTestDevice(std::span<const std::byte> blob, bool record) : device(deviceFrom(blob, record))
        {
        }

        ~PipelineTestDevice()
        {
            destroyDevice(device);
        }

        PipelineTestDevice(const PipelineTestDevice&) = delete;
        PipelineTestDevice& operator=(const PipelineTestDevice&) = delete;

        Device device;
    };

    struct PipelineTestResources
    {
        explicit PipelineTestResources(Device owner) : device(owner)
        {
        }

        ~PipelineTestResources()
        {
            if (pipeline.bits != 0)
            {
                device.destroy(pipeline);
            }
            if (library.bits != 0)
            {
                device.destroy(library);
            }
        }

        PipelineTestResources(const PipelineTestResources&) = delete;
        PipelineTestResources& operator=(const PipelineTestResources&) = delete;

        Device device;
        ShaderLibrary library = {};
        Pipeline pipeline = {};
    };

    class ComputeCreateProbe
    {
      public:
        struct Call
        {
            VkPipelineCache cache;
            bool failOnCompileRequired;
            bool descriptorHeap;
            VkResult result;
        };

        ComputeCreateProbe(Device device, bool refuseFirst)
            : m_entry(DeviceImpl::of(device).vkd.vkCreateComputePipelines), m_native(m_entry), m_refuseFirst(refuseFirst)
        {
            calls.reserve(2);
            s_probe = this;
            m_entry = observe;
        }

        ~ComputeCreateProbe()
        {
            m_entry = m_native;
            s_probe = nullptr;
        }

        ComputeCreateProbe(const ComputeCreateProbe&) = delete;
        ComputeCreateProbe& operator=(const ComputeCreateProbe&) = delete;

        std::vector<Call> calls;

      private:
        static VKAPI_ATTR VkResult VKAPI_CALL observe(
            VkDevice device,
            VkPipelineCache cache,
            uint32_t count,
            const VkComputePipelineCreateInfo* infos,
            const VkAllocationCallbacks* allocator,
            VkPipeline* pipelines
        ) noexcept
        {
            VkPipelineCreateFlags2 flags = 0;
            for (const auto* next = static_cast<const VkBaseInStructure*>(infos->pNext); next != nullptr; next = next->pNext)
            {
                if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)
                {
                    flags = reinterpret_cast<const VkPipelineCreateFlags2CreateInfo*>(next)->flags;
                    break;
                }
            }

            ComputeCreateProbe& probe = *s_probe;
            const bool refuse = probe.m_refuseFirst && probe.calls.empty();
            const VkResult result = refuse ? VK_PIPELINE_COMPILE_REQUIRED : probe.m_native(device, cache, count, infos, allocator, pipelines);
            const Call call{ .cache = cache,
                             .failOnCompileRequired = (flags & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0,
                             .descriptorHeap = (flags & VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT) != 0,
                             .result = result };
            probe.calls.push_back(call);
            return result;
        }

        static inline thread_local ComputeCreateProbe* s_probe = nullptr;
        PFN_vkCreateComputePipelines& m_entry;
        PFN_vkCreateComputePipelines m_native;
        bool m_refuseFirst;
    };

    // The hits counted by creating the Standard library's compute pipeline once more.
    uint64_t hitsOfCompute(Device device)
    {
        PipelineTestResources resources(device);
        const std::vector<std::byte> bytes = test::standardLibrary();
        const Result<ShaderLibrary> library = device.loadShaderLibrary(bytes, "test.library");
        REQUIRE(library.has_value());
        resources.library = *library;
        const uint64_t before = device.counters().pipelineCacheHits;
        const Result<Pipeline> pipeline = device.createPipeline(ComputePipelineDesc{ .compute = { resources.library, "csMain" }, .label = "test.cached" });
        REQUIRE(pipeline.has_value());
        resources.pipeline = *pipeline;
        return device.counters().pipelineCacheHits - before;
    }
} // namespace

TEST_CASE("a Vulkan pipeline cache blob serves a later device's creation as a hit, recording or not", "[vulkan]")
{
    const WarningCollection warnings;
    Device first = deviceFrom({}, true);
    CHECK(hitsOfCompute(first) == 0);
    const Result<std::vector<std::byte>> blob = first.pipelineCacheData();
    REQUIRE(blob.has_value());
    destroyDevice(first);

    gWarnings.clear();
    Device second = deviceFrom(*blob, true);
    CHECK(gWarnings.empty());
    CHECK(hitsOfCompute(second) == 1);
    destroyDevice(second);

    // A device that records nothing still reads the blob and is served from it, and returns an empty blob.
    gWarnings.clear();
    Device reader = deviceFrom(*blob, false);
    CHECK(gWarnings.empty());
    CHECK(hitsOfCompute(reader) == 1);
    const Result<std::vector<std::byte>> none = reader.pipelineCacheData();
    REQUIRE(none.has_value());
    CHECK(none->empty());
    destroyDevice(reader);
}

TEST_CASE("Vulkan serves a saved blob on a device that records nothing, and counts its first miss", "[vulkan]")
{
    const WarningCollection warnings;
    const Result<std::vector<std::byte>> blob = [] {
        PipelineTestDevice first({}, true);
        (void)hitsOfCompute(first.device);
        return first.device.pipelineCacheData();
    }();
    REQUIRE(blob.has_value());
    REQUIRE_FALSE(blob->empty());

    {
        const PipelineTestDevice readerDevice(*blob, false);
        Device reader = readerDevice.device;
        const VkPipelineCache imported = DeviceImpl::of(reader).pipelineCache.handle();
        REQUIRE(imported != VK_NULL_HANDLE);
        {
            INFO(
                "The driver must serve saved pipeline A (Standard::csMain) as a hit under VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT. "
                "A VK_PIPELINE_COMPILE_REQUIRED refusal fails this check."
            );
            ComputeCreateProbe probe(reader, false);
            CHECK(hitsOfCompute(reader) == 1);
            REQUIRE(probe.calls.size() == 1);
            CHECK(probe.calls[0].cache == imported);
            CHECK(probe.calls[0].failOnCompileRequired);
        }

        {
            PipelineTestResources resources(reader);
            resources.library = loadLibrary(reader, "DispatchOracle");
            const ComputePipelineDesc desc{ .compute = { resources.library, "gridMain" }, .label = "test.uncached" };
            const Counters before = reader.counters();
            {
                // Forcing the first refusal makes the retry deterministic. The real driver may instead serve B from its
                // own shader cache and insert it into the imported cache, which the case accepts as the driver's.
                ComputeCreateProbe probe(reader, true);
                const Result<Pipeline> pipeline = reader.createPipeline(desc);
                REQUIRE(pipeline.has_value());
                resources.pipeline = *pipeline;
                REQUIRE(probe.calls.size() == 2);
                CHECK(probe.calls[0].cache == imported);
                CHECK(probe.calls[0].failOnCompileRequired);
                CHECK(probe.calls[0].descriptorHeap);
                CHECK(probe.calls[0].result == VK_PIPELINE_COMPILE_REQUIRED);
                CHECK(probe.calls[1].cache == VK_NULL_HANDLE);
                CHECK_FALSE(probe.calls[1].failOnCompileRequired);
                CHECK(probe.calls[1].descriptorHeap);
                CHECK(probe.calls[1].result == VK_SUCCESS);
            }
            const Counters after = reader.counters();
            CHECK(after.pipelineCacheHits == before.pipelineCacheHits);
            CHECK(after.pipelineCacheMisses == before.pipelineCacheMisses + 1);
        }

        const Result<std::vector<std::byte>> none = reader.pipelineCacheData();
        REQUIRE(none.has_value());
        CHECK(none->empty());
    }
    CHECK(gWarnings.empty());
}

TEST_CASE("a Vulkan pipeline cache blob of another driver is one warning, and every creation compiles", "[vulkan]")
{
    const WarningCollection warnings;
    Device first = deviceFrom({}, true);
    (void)hitsOfCompute(first);
    Result<std::vector<std::byte>> blob = first.pipelineCacheData();
    REQUIRE(blob.has_value());
    destroyDevice(first);
    // The driver's header follows the RojoRHI header's four lines; its `pipelineCacheUUID` is at byte 16 of it.
    size_t lines = 0;
    size_t at = 0;
    while (lines < 4 && at < blob->size())
    {
        lines += (*blob)[at++] == std::byte{ '\n' } ? 1 : 0;
    }
    // `VkPipelineCacheHeaderVersionOne` is 32 bytes; a device that could make no cache wrote none.
    REQUIRE(lines == 4);
    REQUIRE(blob->size() >= at + 32);
    (*blob)[at + 16 + 15] ^= std::byte{ 0xff };

    gWarnings.clear();
    Device second = deviceFrom(*blob, true);
    REQUIRE(gWarnings.size() == 1);
    CHECK(gWarnings[0].find("was written by another driver") != std::string::npos);
    CHECK(hitsOfCompute(second) == 0);
    destroyDevice(second);
}
