//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelineTests.cpp
/// @brief Tests Vulkan pipelines on the device: graphics creation, mesh drawId refusal, libraries without float16 or wave operations and the pipeline cache.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "VulkanDevice.h"
#include "VulkanPipelines.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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
    lines.raster = { .fill = device.capabilities().wireframe ? FillMode::Wireframe : FillMode::Solid };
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

#if !defined(ROJORHI_VULKAN_SETS)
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
#endif

namespace {
    // A `sets` build on the floor's features has no float16; a device that has it makes every module.
    void requireNoFloat16(Device device)
    {
        if (device.capabilities().float16)
        {
            SKIP("the device reports float16");
        }
    }

    // A `sets` build on the floor's features has neither class of wave operation.
    void requireNoWaveClasses(Device device)
    {
        if (DeviceImpl::of(device).core.waveClasses() != 0)
        {
            SKIP("the device has a class of wave operation");
        }
    }

    // AbiFloat16Vertex's library without its last entry, `halfFragmentMain`, the one that runs without float16: a
    // library of which a device without the bit can run no entry.
    std::vector<std::byte> halfVertexAlone()
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile("AbiFloat16Vertex");
        std::string text(reinterpret_cast<const char*>(blob.data()), blob.size());
        const size_t line = text.find("entry halfFragmentMain ");
        REQUIRE(line != std::string::npos);
        const size_t lineEnd = text.find('\n', line);
        // An entry line ends with its module's byte count, and the `spirv` line holds their sum.
        const size_t removed = std::stoull(text.substr(text.rfind(' ', lineEnd) + 1));
        text.erase(line, lineEnd + 1 - line);
        const size_t total = text.find("\nspirv ") + 7;
        const size_t totalEnd = text.find('\n', total);
        const size_t all = std::stoull(text.substr(total, totalEnd - total));
        text.resize(text.size() - removed);
        text.replace(total, totalEnd - total, std::to_string(all - removed));
        const auto bytes = std::as_bytes(std::span(text));
        return { bytes.begin(), bytes.end() };
    }
} // namespace

TEST_CASE("a Vulkan library of which no entry runs without float16 makes no module and releases none", "[vulkan][float16]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireNoFloat16(kit.device);
    const std::vector<std::byte> blob = halfVertexAlone();
    const Counters before = kit.device.counters();
    const Result<ShaderLibrary> library = kit.device.loadShaderLibrary(blob, "test.halfVertexAlone");
    REQUIRE(library.has_value());
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls);
    kit.device.destroy(*library);
    kit.nextFrame();
    kit.nextFrame();
    CHECK(kit.device.counters().deferredDestructionsRetired == before.deferredDestructionsRetired + 1);
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls);
}

TEST_CASE("a Vulkan library counts only the modules it makes without float16, at load and at retirement", "[vulkan][float16]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireNoFloat16(kit.device);
    const Counters before = kit.device.counters();
    // `storedHalfMain` of the first and `halfFragmentMain` of the second are the entries that run.
    const ShaderLibrary compute = loadLibrary(kit.device, "AbiFloat16");
    const ShaderLibrary vertex = loadLibrary(kit.device, "AbiFloat16Vertex");
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls + 2);
    kit.device.destroy(compute);
    kit.device.destroy(vertex);
    kit.nextFrame();
    kit.nextFrame();
    CHECK(kit.device.counters().deferredDestructionsRetired == before.deferredDestructionsRetired + 2);
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls + 4);
}

TEST_CASE("a Vulkan pipeline of an entry with no module for want of float16 is DriverFailure in a Release build", "[vulkan][float16]")
{
#ifndef NDEBUG
    SKIP("a Debug build stops it at VU-rojo-pipeline-0033");
#else
    test::requireGpu();
    test::GpuKit kit;
    requireNoFloat16(kit.device);
    const ShaderLibrary library = loadLibrary(kit.device, "AbiFloat16");
    const Counters before = kit.device.counters();
    const Result<Pipeline> refused = kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "halfMain" }, .label = "test.float16" });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::DriverFailure);
    CHECK_THAT(refused.error().message, Catch::Matchers::ContainsSubstring("cannot run the compute entry \"halfMain\""));
    CHECK(kit.device.counters().pipelinesCreated == before.pipelinesCreated);
    kit.device.destroy(library);
#endif
}

TEST_CASE("a Vulkan library of which no entry runs without wave operations makes no module and releases none", "[vulkan][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireNoWaveClasses(kit.device);
    const Counters before = kit.device.counters();
    const ShaderLibrary library = loadLibrary(kit.device, "WaveOpsOracle");
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls);
    kit.device.destroy(library);
    kit.nextFrame();
    kit.nextFrame();
    CHECK(kit.device.counters().deferredDestructionsRetired == before.deferredDestructionsRetired + 1);
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls);
}

TEST_CASE("a Vulkan library counts only the modules it makes without wave operations, at load and at retirement", "[vulkan][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireNoWaveClasses(kit.device);
    const Counters before = kit.device.counters();
    // `waveBasicMain` of the first runs without ballot or arithmetic operations; `waveOpsMain` of the second does not.
    const ShaderLibrary basic = loadLibrary(kit.device, "WaveBasicOracle");
    const ShaderLibrary ops = loadLibrary(kit.device, "WaveOpsOracle");
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls + 1);
    kit.device.destroy(basic);
    kit.device.destroy(ops);
    kit.nextFrame();
    kit.nextFrame();
    CHECK(kit.device.counters().deferredDestructionsRetired == before.deferredDestructionsRetired + 2);
    CHECK(kit.device.counters().nativeCreateCalls == before.nativeCreateCalls + 2);
}

TEST_CASE("a Vulkan pipeline of an entry with no module for want of wave operations is DriverFailure in a Release build", "[vulkan][wave]")
{
#ifndef NDEBUG
    SKIP("a Debug build stops it at VU-rojo-pipeline-0034");
#else
    test::requireGpu();
    test::GpuKit kit;
    requireNoWaveClasses(kit.device);
    const ShaderLibrary library = loadLibrary(kit.device, "WaveOpsOracle");
    const Counters before = kit.device.counters();
    const Result<Pipeline> refused = kit.device.createPipeline(ComputePipelineDesc{ .compute = { library, "waveOpsMain" }, .label = "test.wave" });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::DriverFailure);
    CHECK_THAT(refused.error().message, Catch::Matchers::ContainsSubstring("cannot run the compute entry \"waveOpsMain\""));
    CHECK(kit.device.counters().pipelinesCreated == before.pipelinesCreated);
    kit.device.destroy(library);
#endif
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
#if !defined(ROJORHI_VULKAN_SETS)
            bool descriptorHeap;
#endif
            VkResult result;
            std::optional<bool> feedbackValid; // Empty when the caller chained no creation feedback.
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
#if defined(ROJORHI_VULKAN_SETS)
            const bool failOnCompileRequired = (infos->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
#else
            VkPipelineCreateFlags2 flags = 0;
            for (const auto* next = static_cast<const VkBaseInStructure*>(infos->pNext); next != nullptr; next = next->pNext)
            {
                if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)
                {
                    flags = reinterpret_cast<const VkPipelineCreateFlags2CreateInfo*>(next)->flags;
                    break;
                }
            }
            const bool failOnCompileRequired = (flags & VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
#endif

            ComputeCreateProbe& probe = *s_probe;
            const bool refuse = probe.m_refuseFirst && probe.calls.empty();
            const VkResult result = refuse ? VK_PIPELINE_COMPILE_REQUIRED : probe.m_native(device, cache, count, infos, allocator, pipelines);
            std::optional<bool> feedbackValid;
            for (const auto* next = static_cast<const VkBaseInStructure*>(infos->pNext); next != nullptr; next = next->pNext)
            {
                if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO)
                {
                    const auto* feedback = reinterpret_cast<const VkPipelineCreationFeedbackCreateInfo*>(next);
                    feedbackValid = (feedback->pPipelineCreationFeedback->flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0;
                }
            }
#if defined(ROJORHI_VULKAN_SETS)
            const Call call{ .cache = cache, .failOnCompileRequired = failOnCompileRequired, .result = result, .feedbackValid = feedbackValid };
#else
            const Call call{ .cache = cache,
                             .failOnCompileRequired = failOnCompileRequired,
                             .descriptorHeap = (flags & VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT) != 0,
                             .result = result,
                             .feedbackValid = feedbackValid };
#endif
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

    size_t cacheDataSize(Device device)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        REQUIRE(impl.pipelineCache.handle() != VK_NULL_HANDLE);
        size_t size = 0;
        REQUIRE(impl.vkd.vkGetPipelineCacheData(impl.device, impl.pipelineCache.handle(), &size, nullptr) == VK_SUCCESS);
        return size;
    }

    struct SavedCache
    {
        std::vector<std::byte> blob;
        size_t dataSize; // What `vkGetPipelineCacheData` reports for the cache the blob was saved from.
    };

    // The cache of a recording device that created the Standard library's compute pipeline. It must have grown, so that a
    // later import of nothing differs from it.
    SavedCache saveComputeCache()
    {
        PipelineTestDevice recording({}, true);
        const size_t emptySize = cacheDataSize(recording.device);
        CHECK(hitsOfCompute(recording.device) == 0);
        const size_t savedSize = cacheDataSize(recording.device);
        REQUIRE(savedSize > emptySize);
        Result<std::vector<std::byte>> blob = recording.device.pipelineCacheData();
        REQUIRE(blob.has_value());
        REQUIRE_FALSE(blob->empty());
        return { std::move(*blob), savedSize };
    }

    // Creates the saved pipeline on a device that imported `saved`, in one successful native call with the imported
    // handle, and returns whether it was flagged; a flagged success shows no compile, not which cache the driver used.
    // A hit counts only if this creation's feedback is valid; without it that cache must at least hold the saved data.
    bool createFromImport(Device device, const SavedCache& saved)
    {
        const size_t heldSize = cacheDataSize(device);
        ComputeCreateProbe probe(device, false);
        const uint64_t hits = hitsOfCompute(device);
        REQUIRE(probe.calls.size() == 1);
        const ComputeCreateProbe::Call& call = probe.calls[0];
        CHECK(call.cache == DeviceImpl::of(device).pipelineCache.handle());
        CHECK(call.result == VK_SUCCESS);
        REQUIRE(call.feedbackValid.has_value());
        CHECK(hits == (*call.feedbackValid ? 1u : 0u));
        if (!*call.feedbackValid)
        {
            CHECK(heldSize >= saved.dataSize);
        }
        return call.failOnCompileRequired;
    }
} // namespace

TEST_CASE("a Vulkan pipeline cache blob is imported by a later device, which creates with it, recording or not", "[vulkan]")
{
    const WarningCollection warnings;
    const SavedCache saved = saveComputeCache();

    gWarnings.clear();
    {
        PipelineTestDevice second(saved.blob, true);
        CHECK(gWarnings.empty());
        const bool flagged = createFromImport(second.device, saved);
        CHECK_FALSE(flagged);
    }

    // A device that records nothing still imports the blob, creates with it under the flag and returns an empty blob.
    gWarnings.clear();
    PipelineTestDevice reader(saved.blob, false);
    CHECK(gWarnings.empty());
    const bool flagged = createFromImport(reader.device, saved);
    CHECK(flagged);
    const Result<std::vector<std::byte>> none = reader.device.pipelineCacheData();
    REQUIRE(none.has_value());
    CHECK(none->empty());
}

TEST_CASE("Vulkan creates with a saved blob's cache on a device that records nothing, and counts its first miss", "[vulkan]")
{
    const WarningCollection warnings;
    const SavedCache saved = saveComputeCache();

    {
        const PipelineTestDevice readerDevice(saved.blob, false);
        Device reader = readerDevice.device;
        const VkPipelineCache imported = DeviceImpl::of(reader).pipelineCache.handle();
        REQUIRE(imported != VK_NULL_HANDLE);
        {
            INFO(
                "Saved pipeline A (Standard::csMain) must be created with the imported cache handle under "
                "VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, with no compile and no retry, so a VK_PIPELINE_COMPILE_REQUIRED "
                "refusal fails this check. Success does not show which cache the driver used."
            );
            const bool flagged = createFromImport(reader, saved);
            CHECK(flagged);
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
#if !defined(ROJORHI_VULKAN_SETS)
                CHECK(probe.calls[0].descriptorHeap);
#endif
                CHECK(probe.calls[0].result == VK_PIPELINE_COMPILE_REQUIRED);
                CHECK(probe.calls[1].cache == VK_NULL_HANDLE);
                CHECK_FALSE(probe.calls[1].failOnCompileRequired);
#if !defined(ROJORHI_VULKAN_SETS)
                CHECK(probe.calls[1].descriptorHeap);
#endif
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
