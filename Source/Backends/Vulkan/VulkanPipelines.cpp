//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPipelines.cpp
/// @brief Implements the Vulkan shader library container, module retirement and compute and graphics pipeline entries.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanPipelines.h"

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Pipelines.h"
#include "Core/Records.h"
#include "VulkanCommon.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        template<typename T> uint64_t handleBits(T handle)
        {
            return reinterpret_cast<uint64_t>(handle);
        }

        // Destroys the modules made so far when a later one fails, so a refused library leaves nothing behind.
        void destroyModules(DeviceImpl& impl, const vulkan::LibraryPayload& payload)
        {
            for (const VkShaderModule module : payload.modules)
            {
                if (module != VK_NULL_HANDLE)
                {
                    impl.vkd.vkDestroyShaderModule(impl.device, module, nullptr);
                }
            }
        }

        struct ResolvedEntry
        {
            VkShaderModule module = VK_NULL_HANDLE;
            uint32_t colorReads = 0;
        };

        // The library's entries are searched under the pool's lock, since creation is not recording. A library that
        // holds no such entry, and an entry with no module because the device cannot run it, which only a Release build
        // lets through, are `DriverFailure`.
        Result<ResolvedEntry> moduleOf(core::DeviceCore& core, const ShaderEntry& entry, core::ShaderStage stage)
        {
            const auto* payload = static_cast<const vulkan::LibraryPayload*>(core.pool<ShaderLibrary>().native(entry.library));
            bool found = false;
            size_t index = 0;
            uint32_t colorReads = 0;
            core.pool<ShaderLibrary>().update(entry.library, [&](const core::ShaderLibraryRecord& record) {
                for (size_t i = 0; i < record.entries.size(); ++i)
                {
                    if (record.entries[i].stage == stage && record.entries[i].name == entry.name)
                    {
                        found = true;
                        index = i;
                        colorReads = record.entries[i].colorReads;
                        return;
                    }
                }
            });
            if (payload == nullptr || !found)
            {
                return std::unexpected(
                    Error{ ErrorCategory::DriverFailure, std::format("the shader library holds no {} entry named \"{}\"", core::stageName(stage), entry.name) }
                );
            }
            if (payload->modules[index] == VK_NULL_HANDLE)
            {
                return std::unexpected(
                    Error{ ErrorCategory::DriverFailure, std::format("the device cannot run the {} entry \"{}\"", core::stageName(stage), entry.name) }
                );
            }
            return ResolvedEntry{ payload->modules[index], colorReads };
        }

        // `ShaderEntry::name` is a view, so `pName` is a copy of it with its NUL.
        struct StageInfo
        {
            std::string name;
            VkPipelineShaderStageCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
            uint32_t colorReads = 0;
        };

        Result<void> stageOf(core::DeviceCore& core, const ShaderEntry& entry, core::ShaderStage stage, VkShaderStageFlagBits bit, StageInfo& out)
        {
            Result<ResolvedEntry> resolved = moduleOf(core, entry, stage);
            if (!resolved)
            {
                return std::unexpected(std::move(resolved.error()));
            }
            out.name = std::string(entry.name);
            out.info.stage = bit;
            out.info.module = resolved->module;
            out.info.pName = out.name.c_str();
            out.colorReads = resolved->colorReads;
            return {};
        }

        // Chapter 06's Vulkan cells, in the order of each enumeration.
        constexpr VkBlendFactor kBlendFactors[] = {
            VK_BLEND_FACTOR_ZERO,
            VK_BLEND_FACTOR_ONE,
            VK_BLEND_FACTOR_SRC_COLOR,
            VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
            VK_BLEND_FACTOR_SRC_ALPHA,
            VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            VK_BLEND_FACTOR_DST_COLOR,
            VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
            VK_BLEND_FACTOR_DST_ALPHA,
            VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
            VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
            VK_BLEND_FACTOR_CONSTANT_COLOR,
            VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        };
        constexpr VkBlendOp kBlendOps[] = { VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX };
        constexpr VkStencilOp kStencilOps[] = {
            VK_STENCIL_OP_KEEP,
            VK_STENCIL_OP_ZERO,
            VK_STENCIL_OP_REPLACE,
            VK_STENCIL_OP_INCREMENT_AND_CLAMP,
            VK_STENCIL_OP_DECREMENT_AND_CLAMP,
            VK_STENCIL_OP_INVERT,
            VK_STENCIL_OP_INCREMENT_AND_WRAP,
            VK_STENCIL_OP_DECREMENT_AND_WRAP,
        };
        // The list form of each class; the command list sets the exact topology, of the same class.
        constexpr VkPrimitiveTopology kTopologies[] = { VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                                                        VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };

        template<typename T, size_t N, typename E> T lookup(const T (&table)[N], E value)
        {
            return table[static_cast<size_t>(value)];
        }

        // The reference is dynamic state.
        VkStencilOpState stencilOf(const StencilFaceState& face, const DepthStencilState& state)
        {
            VkStencilOpState native{};
            native.failOp = lookup(kStencilOps, face.fail);
            native.passOp = lookup(kStencilOps, face.pass);
            native.depthFailOp = lookup(kStencilOps, face.depthFail);
            native.compareOp = vulkan::nativeCompareOp(face.compare);
            native.compareMask = state.stencilReadMask;
            native.writeMask = state.stencilWriteMask;
            return native;
        }

        VkPipelineColorBlendAttachmentState blendOf(const ColorTarget& color)
        {
            VkPipelineColorBlendAttachmentState native{};
            native.blendEnable = color.blend.enable ? VK_TRUE : VK_FALSE;
            native.srcColorBlendFactor = lookup(kBlendFactors, color.blend.srcColor);
            native.dstColorBlendFactor = lookup(kBlendFactors, color.blend.dstColor);
            native.colorBlendOp = lookup(kBlendOps, color.blend.colorOp);
            native.srcAlphaBlendFactor = lookup(kBlendFactors, color.blend.srcAlpha);
            native.dstAlphaBlendFactor = lookup(kBlendFactors, color.blend.dstAlpha);
            native.alphaBlendOp = lookup(kBlendOps, color.blend.alphaOp);
            native.colorWriteMask = vulkan::colorWriteMask(color.format, color.writeMask);
            return native;
        }

        // Creation feedback says whether the device's cache served the pipeline, the one hit chapter 14 counts.
        struct Feedback
        {
            VkPipelineCreationFeedback pipeline{};
            VkPipelineCreationFeedbackCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO };
            VkPipelineCache cacheUsed;

            Feedback(const void* next, VkPipelineCache cache) : cacheUsed(cache)
            {
                info.pNext = next;
                info.pPipelineCreationFeedback = &pipeline;
            }

            void count(DeviceImpl& impl) const
            {
                constexpr VkPipelineCreationFeedbackFlags kHit =
                    VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT | VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT;
                if ((pipeline.flags & kHit) == kHit && cacheUsed != VK_NULL_HANDLE)
                {
                    core::DeviceCounts::add(impl.core.counts().pipelineCacheHits);
                }
            }
        };

#if defined(ROJORHI_VULKAN_SETS)
        // As below, through the create info's own flags: maintenance 5's structure is not to be had.
        template<typename Create> VkResult createNativePipeline(const DeviceImpl& impl, VkPipelineCreateFlags& flags, Feedback& feedback, Create create)
        {
            const bool probeImportedCache = feedback.cacheUsed != VK_NULL_HANDLE && !impl.core.recordsPipelines();
            if (probeImportedCache)
            {
                flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            }
            VkResult result = create(feedback.cacheUsed);
            if (probeImportedCache && result == VK_PIPELINE_COMPILE_REQUIRED)
            {
                flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
                feedback.cacheUsed = VK_NULL_HANDLE;
                feedback.pipeline = {};
                result = create(VK_NULL_HANDLE);
            }
            return result;
        }
#else
        template<typename Create>
        VkResult createNativePipeline(const DeviceImpl& impl, VkPipelineCreateFlags2CreateInfo& flags, Feedback& feedback, Create create)
        {
            const bool probeImportedCache = feedback.cacheUsed != VK_NULL_HANDLE && !impl.core.recordsPipelines();
            if (probeImportedCache)
            {
                // The floor enables pipelineCreationCacheControl (VUID-VkComputePipelineCreateInfo-pipelineCreationCacheControl-02878
                // and VUID-VkGraphicsPipelineCreateInfo-pipelineCreationCacheControl-02878).
                flags.flags |= VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            }
            VkResult result = create(feedback.cacheUsed);
            if (probeImportedCache && result == VK_PIPELINE_COMPILE_REQUIRED)
            {
                flags.flags &= ~VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
                feedback.cacheUsed = VK_NULL_HANDLE;
                feedback.pipeline = {};
                result = create(VK_NULL_HANDLE);
            }
            return result;
        }
#endif

        // The pool counts the creation and the core times it; a refused one leaves nothing behind.
        Result<Pipeline> publish(DeviceImpl& impl, core::PipelineRecord&& record, const vulkan::PipelinePayload& native)
        {
            vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_PIPELINE, handleBits(native.pipeline), record.label);
            auto payload = std::make_unique<vulkan::PipelinePayload>(native);
            record.native = payload.get();
            const Pipeline pipeline = impl.core.pool<Pipeline>().allocate(std::move(record));
            if (pipeline.bits == 0)
            {
                impl.vkd.vkDestroyPipeline(impl.device, native.pipeline, nullptr);
                return std::unexpected(core::tableFull("pipeline", impl.core.pool<Pipeline>().capacity()));
            }
            (void)payload.release();
            return pipeline;
        }
    } // namespace

    namespace vulkan {
        VkColorComponentFlags colorWriteMask(Format format, ColorWriteMask mask)
        {
            if (format == Format::RGB9E5Float)
            {
                return VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            }
            // `ColorWriteMask` has the values of `VkColorComponentFlagBits`.
            return static_cast<VkColorComponentFlags>(mask);
        }

        void retirePipeline(void* context, core::PipelineRecord& record)
        {
            auto* payload = static_cast<PipelinePayload*>(record.native);
            if (payload == nullptr)
            {
                return;
            }
            DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
            impl.vkd.vkDestroyPipeline(impl.device, payload->pipeline, nullptr);
            delete payload;
            record.native = nullptr;
        }
    } // namespace vulkan

    // Each entry's module is copied to whole words first: an entry's slice starts wherever the text header before it
    // ended, and `pCode` must be aligned to 4 bytes.
    Result<ShaderLibrary> Device::loadShaderLibrary(std::span<const std::byte> blob, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::ShaderLibraryRecord record = core::prepareShaderLibrary(blob, label);
        const Result<core::LibraryHeader> header = vulkan::parseShaderLibrary(blob);
        if (!header)
        {
            return std::unexpected(header.error());
        }
        auto payload = std::make_unique<vulkan::LibraryPayload>();
        std::vector<uint32_t> words;
        for (const core::LibraryEntry& entry : header->entries)
        {
            record.entries.push_back(
                { entry.name,
                  entry.stage,
                  entry.readsDrawId,
                  entry.vertexWrites,
                  entry.size,
                  entry.writesPointSize,
                  entry.usesFloat16,
                  entry.waveClasses,
                  entry.colorReads }
            );
            // A module that declares Float16 needs shaderFloat16, and a compute module that declares a class of wave
            // operation needs that class in compute, so none is made without it: the library's other entries stay usable,
            // and the core refuses a pipeline that names this one.
            bool runs = (!entry.usesFloat16 || impl.core.capabilities().float16) && (entry.waveClasses & ~impl.core.waveClasses()) == 0;
#if defined(ROJORHI_VULKAN_SETS)
            // A task or mesh module needs the mesh shading feature, so none is made; with `meshTasks` false the core
            // refuses a mesh pipeline before any looks for one.
            runs = runs && entry.stage != core::ShaderStage::Task && entry.stage != core::ShaderStage::Mesh;
#endif
            if (!runs)
            {
                payload->modules.push_back(VK_NULL_HANDLE);
                continue;
            }
            words.resize(entry.code.size() / 4);
            std::memcpy(words.data(), entry.code.data(), entry.code.size());
            VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            info.codeSize = entry.code.size();
            info.pCode = words.data();
            VkShaderModule module = VK_NULL_HANDLE;
            if (const VkResult result = impl.vkd.vkCreateShaderModule(impl.device, &info, nullptr, &module); result != VK_SUCCESS)
            {
                destroyModules(impl, *payload);
                return std::unexpected(
                    vulkan::failure(result, std::format("vkCreateShaderModule of entry \"{}\" of shader library \"{}\"", entry.name, record.label))
                );
            }
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls);
            vulkan::setName(impl.vki, impl.device, VK_OBJECT_TYPE_SHADER_MODULE, handleBits(module), std::format("{}.{}", record.label, entry.name));
            payload->modules.push_back(module);
        }
        record.nativeless = std::ranges::all_of(payload->modules, [](VkShaderModule module) { return module == VK_NULL_HANDLE; });
        record.native = payload.get();
        const ShaderLibrary library = impl.core.pool<ShaderLibrary>().allocate(std::move(record));
        if (library.bits == 0)
        {
            destroyModules(impl, *payload);
            return std::unexpected(core::tableFull("shader library", impl.core.pool<ShaderLibrary>().capacity()));
        }
        payload.release();
        return library;
    }

    void Device::destroy(ShaderLibrary library) noexcept
    {
        DeviceImpl::of(*this).core.destroy(library);
    }

    // With `VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT` and no layout: the shader reads its root through push data and
    // its views through the heaps. A `sets` build: the global set's pipeline layout, and push constants.
    Result<Pipeline> Device::createPipeline(const ComputePipelineDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::PipelineRecord record = core::prepareComputePipeline(impl.core, desc);
        StageInfo stage;
        if (Result<void> found = stageOf(impl.core, desc.compute, core::ShaderStage::Compute, VK_SHADER_STAGE_COMPUTE_BIT, stage); !found)
        {
            return std::unexpected(std::move(found.error()));
        }
#if defined(ROJORHI_VULKAN_SETS)
        Feedback feedback(nullptr, impl.pipelineCache.handle());
        VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        info.pNext = &feedback.info;
        info.stage = stage.info;
        info.layout = impl.globalSet.pipelineLayout;
        VkPipelineCreateFlags& flags = info.flags;
#else
        VkPipelineCreateFlags2CreateInfo flags{ VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO };
        flags.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
        Feedback feedback(&flags, impl.pipelineCache.handle());
        VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        info.pNext = &feedback.info;
        info.stage = stage.info;
#endif
        VkPipeline native = VK_NULL_HANDLE;
        {
            const core::ScopedNanoseconds timer(impl.core.counts().pipelineCompileNanoseconds);
            const VkResult result = createNativePipeline(impl, flags, feedback, [&](VkPipelineCache cache) {
                return impl.vkd.vkCreateComputePipelines(impl.device, cache, 1, &info, nullptr, &native);
            });
            if (result != VK_SUCCESS)
            {
                return std::unexpected(vulkan::failure(result, std::format("vkCreateComputePipelines of pipeline \"{}\"", record.label)));
            }
        }
        Result<Pipeline> pipeline = publish(impl, std::move(record), { native, VK_PIPELINE_BIND_POINT_COMPUTE });
        if (pipeline)
        {
            feedback.count(impl);
        }
        return pipeline;
    }

    // Chapter 06: no vertex input, the dynamic state of its dynamic-state table, `VkPipelineRenderingCreateInfo` for the
    // attachments, the descriptor-heap flag and no layout. A mesh pipeline has no input assembly and no dynamic topology,
    // which its mesh entry declares (VUID-VkGraphicsPipelineCreateInfo-pDynamicStates-07065). A `sets` build takes the
    // global set's pipeline layout.
    Result<Pipeline> Device::createPipeline(const GraphicsPipelineDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::PipelineRecord record = core::prepareGraphicsPipeline(impl.core, desc);
        // Vulkan forbids a mesh entry under a task stage to read `DrawIndex` (VUID-VkGraphicsPipelineCreateInfo-pStages-09631),
        // so chapter 05 names the portable form: the task entry's call, passed on in its payload.
        if (desc.task.library.bits != 0 && record.meshReadsDrawId)
        {
            return std::unexpected(
                Error{ ErrorCategory::Unsupported,
                       std::format(
                           "pipeline \"{}\": the mesh entry \"{}\" calls rojoRHI::drawId() under a task stage, which Vulkan forbids; call it in the task "
                           "entry \"{}\" and pass the value in its payload",
                           record.label,
                           desc.mesh.name,
                           desc.task.name
                       ) }
            );
        }
        const bool mesh = desc.mesh.library.bits != 0;

        struct Stage
        {
            const ShaderEntry* entry;
            core::ShaderStage stage;
            VkShaderStageFlagBits bit;
        };
        const std::array<Stage, 4> named = { {
            { &desc.vertex, core::ShaderStage::Vertex, VK_SHADER_STAGE_VERTEX_BIT },
            { &desc.task, core::ShaderStage::Task, VK_SHADER_STAGE_TASK_BIT_EXT },
            { &desc.mesh, core::ShaderStage::Mesh, VK_SHADER_STAGE_MESH_BIT_EXT },
            { &desc.fragment, core::ShaderStage::Fragment, VK_SHADER_STAGE_FRAGMENT_BIT },
        } };
        std::array<StageInfo, 4> stages;
        std::array<VkPipelineShaderStageCreateInfo, 4> stageInfos{};
        uint32_t stageCount = 0;
        uint32_t fragmentColorReads = 0;
#if !defined(ROJORHI_VULKAN_SETS)
        uint32_t fragmentStageIndex = UINT32_MAX;
#endif
        for (const Stage& stage : named)
        {
            if (stage.entry->library.bits == 0)
            {
                continue;
            }
            if (Result<void> found = stageOf(impl.core, *stage.entry, stage.stage, stage.bit, stages[stageCount]); !found)
            {
                return std::unexpected(std::move(found.error()));
            }
            stageInfos[stageCount] = stages[stageCount].info;
            if (stage.stage == core::ShaderStage::Fragment)
            {
                fragmentColorReads = stages[stageCount].colorReads;
#if !defined(ROJORHI_VULKAN_SETS)
                fragmentStageIndex = stageCount;
#endif
            }
            ++stageCount;
        }
#if !defined(ROJORHI_VULKAN_SETS)
        // A reading fragment stage maps each read attachment's set 1 binding into the resource heap's color-read range
        // through its push-data slot at bytes 20 to 35.
        std::array<VkDescriptorSetAndBindingMappingEXT, vulkan::kMaxColorReadAttachments> colorReadMappings{};
        VkShaderDescriptorSetAndBindingMappingInfoEXT colorReadMappingInfo{ VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT };
        if (fragmentColorReads != 0 && fragmentStageIndex < stageCount)
        {
            const vulkan::HeapLayout& resourceLayout = impl.heaps.resourceLayout;
            uint32_t mappingCount = 0;
            for (uint32_t i = 0; i < vulkan::kMaxColorReadAttachments; ++i)
            {
                if ((fragmentColorReads & (uint32_t{ 1 } << i)) == 0)
                {
                    continue;
                }
                VkDescriptorSetAndBindingMappingEXT& mapping = colorReadMappings[mappingCount++];
                mapping.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT;
                mapping.descriptorSet = vulkan::kColorReadSet;
                mapping.firstBinding = i;
                mapping.bindingCount = 1;
                mapping.resourceMask = VK_SPIRV_RESOURCE_TYPE_ALL_EXT;
                mapping.source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT;
                mapping.sourceData.pushIndex.heapOffset = static_cast<uint32_t>(resourceLayout.colorReadOffset);
                mapping.sourceData.pushIndex.pushOffset = vulkan::kPushColorReadOffset + i * static_cast<uint32_t>(sizeof(uint32_t));
                mapping.sourceData.pushIndex.heapIndexStride = static_cast<uint32_t>(resourceLayout.stride);
                mapping.sourceData.pushIndex.heapArrayStride = static_cast<uint32_t>(resourceLayout.stride);
            }
            if (mappingCount != 0)
            {
                colorReadMappingInfo.mappingCount = mappingCount;
                colorReadMappingInfo.pMappings = colorReadMappings.data();
                stageInfos[fragmentStageIndex].pNext = &colorReadMappingInfo;
            }
        }
#endif

        const VkPipelineVertexInputStateCreateInfo vertexInput{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        inputAssembly.topology = lookup(kTopologies, desc.primitive);
        VkPipelineViewportStateCreateInfo viewport{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo raster{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        raster.depthClampEnable = desc.raster.depthClip ? VK_FALSE : VK_TRUE;
        raster.polygonMode = desc.raster.fill == FillMode::Wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        raster.cullMode = desc.raster.cull == CullMode::Front  ? VK_CULL_MODE_FRONT_BIT
                          : desc.raster.cull == CullMode::Back ? VK_CULL_MODE_BACK_BIT
                                                               : VK_CULL_MODE_NONE;
        // Chapter 06 winds faces in clip space, which `setViewport`'s negative height keeps `+y` up.
        raster.frontFace = desc.raster.frontFace == FrontFace::Clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.depthBiasEnable = desc.raster.depthBias ? VK_TRUE : VK_FALSE;
        raster.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        multisample.rasterizationSamples = static_cast<VkSampleCountFlagBits>(desc.samples);

        const DepthStencilState& ds = desc.depthStencil;
        VkPipelineDepthStencilStateCreateInfo depthStencil{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        depthStencil.depthTestEnable = ds.depthTest ? VK_TRUE : VK_FALSE;
        depthStencil.depthWriteEnable = ds.depthWrite ? VK_TRUE : VK_FALSE;
        depthStencil.depthCompareOp = vulkan::nativeCompareOp(ds.depthCompare);
        depthStencil.stencilTestEnable = ds.stencilTest ? VK_TRUE : VK_FALSE;
        depthStencil.front = stencilOf(ds.front, ds);
        depthStencil.back = stencilOf(ds.back, ds);

        std::array<VkPipelineColorBlendAttachmentState, vulkan::kMaxColorAttachments> blends{};
        std::array<VkFormat, vulkan::kMaxColorAttachments> colorFormats{};
        for (size_t i = 0; i < desc.colors.size(); ++i)
        {
            blends[i] = blendOf(desc.colors[i]);
            colorFormats[i] = vulkan::nativeFormat(desc.colors[i].format);
        }
        VkPipelineColorBlendStateCreateInfo blend{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        blend.attachmentCount = static_cast<uint32_t>(desc.colors.size());
        blend.pAttachments = blends.data();

        std::array<VkDynamicState, 6> dynamics = {
            VK_DYNAMIC_STATE_VIEWPORT,        VK_DYNAMIC_STATE_SCISSOR,    VK_DYNAMIC_STATE_STENCIL_REFERENCE,
            VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
        };
        VkPipelineDynamicStateCreateInfo dynamic{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dynamic.dynamicStateCount = mesh ? 5 : 6;
        dynamic.pDynamicStates = dynamics.data();

#if !defined(ROJORHI_VULKAN_SETS)
        VkPipelineCreateFlags2CreateInfo flags{ VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO };
        flags.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
#endif
        VkPipelineRenderingCreateInfo rendering{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
#if !defined(ROJORHI_VULKAN_SETS)
        rendering.pNext = &flags;
#endif
        rendering.colorAttachmentCount = static_cast<uint32_t>(desc.colors.size());
        rendering.pColorAttachmentFormats = colorFormats.data();
        if (desc.depthFormat != Format::Undefined)
        {
            rendering.depthAttachmentFormat = vulkan::nativeFormat(desc.depthFormat);
            if (core::hasStencilPlane(desc.depthFormat))
            {
                rendering.stencilAttachmentFormat = rendering.depthAttachmentFormat;
            }
        }

        Feedback feedback(&rendering, impl.pipelineCache.handle());
        VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        info.pNext = &feedback.info;
        info.stageCount = stageCount;
        info.pStages = stageInfos.data();
        info.pVertexInputState = mesh ? nullptr : &vertexInput;
        info.pInputAssemblyState = mesh ? nullptr : &inputAssembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depthStencil;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
#if defined(ROJORHI_VULKAN_SETS)
        const bool readsColor = fragmentColorReads != 0;
        info.layout = readsColor ? impl.globalSet.colorReadPipelineLayout : impl.globalSet.pipelineLayout;
        VkPipelineCreateFlags& flags = info.flags;
#endif
        VkPipeline native = VK_NULL_HANDLE;
        {
            const core::ScopedNanoseconds timer(impl.core.counts().pipelineCompileNanoseconds);
            const VkResult result = createNativePipeline(impl, flags, feedback, [&](VkPipelineCache cache) {
                return impl.vkd.vkCreateGraphicsPipelines(impl.device, cache, 1, &info, nullptr, &native);
            });
            if (result != VK_SUCCESS)
            {
                return std::unexpected(vulkan::failure(result, std::format("vkCreateGraphicsPipelines of pipeline \"{}\"", record.label)));
            }
        }
        const VkPrimitiveTopology topology = mesh ? VK_PRIMITIVE_TOPOLOGY_MAX_ENUM : inputAssembly.topology;
#if defined(ROJORHI_VULKAN_SETS)
        Result<Pipeline> pipeline = publish(impl, std::move(record), { native, VK_PIPELINE_BIND_POINT_GRAPHICS, topology, readsColor });
#else
        Result<Pipeline> pipeline = publish(impl, std::move(record), { native, VK_PIPELINE_BIND_POINT_GRAPHICS, topology });
#endif
        if (pipeline)
        {
            feedback.count(impl);
        }
        return pipeline;
    }

    void Device::destroy(Pipeline pipeline) noexcept
    {
        DeviceImpl::of(*this).core.destroy(pipeline);
    }
} // namespace rojoRHI

namespace rojoRHI::vulkan {
    namespace {
        constexpr uint32_t kSpirvMagic = 0x07230203;
        constexpr uint32_t kSpirvVersion16 = 0x00010600;
        constexpr size_t kHeaderWords = 5; // The magic, the version, the generator, the bound and the schema.
        constexpr uint32_t kOpEntryPoint = 15;
        constexpr uint32_t kOpExecutionMode = 16;
        constexpr uint32_t kOpDecorate = 71;
        constexpr uint32_t kOpMemberDecorate = 72;
        constexpr uint32_t kModeLocalSize = 17;
        constexpr uint32_t kDecorationInputAttachmentIndex = 43;

        // The execution model of each stage word (SPIR-V 1.6, `ExecutionModel`).
        uint32_t executionModel(core::ShaderStage stage)
        {
            switch (stage)
            {
            case core::ShaderStage::Vertex: return 0;
            case core::ShaderStage::Fragment: return 4;
            case core::ShaderStage::Compute: return 5;
            case core::ShaderStage::Task: return 5364;
            case core::ShaderStage::Mesh: return 5365;
            }
            return UINT32_MAX;
        }

        std::string modelName(uint32_t model)
        {
            switch (model)
            {
            case 0: return "Vertex";
            case 4: return "Fragment";
            case 5: return "GLCompute";
            case 5364: return "TaskEXT";
            case 5365: return "MeshEXT";
            default: return std::format("execution model {}", model);
            }
        }

        uint32_t wordAt(std::span<const std::byte> code, size_t word)
        {
            uint32_t value = 0;
            std::memcpy(&value, code.data() + word * 4, sizeof(value));
            return value;
        }

        // A literal string is the bytes of its words up to the first NUL, which ends it within them.
        std::optional<std::string_view> literalAt(std::span<const std::byte> code, size_t first, size_t end)
        {
            const auto* text = reinterpret_cast<const char*>(code.data() + first * 4);
            const size_t bytes = (end - first) * 4;
            const size_t length = std::string_view(text, bytes).find('\0');
            if (length == std::string_view::npos)
            {
                return std::nullopt;
            }
            return std::string_view(text, length);
        }

        // Each instruction's first word holds its word count above its opcode; the walk reads no word past the module.
        std::optional<std::string> checkSpirv(const core::LibraryEntry& entry)
        {
            const std::span<const std::byte> code = entry.code;
            if (code.size() % 4 != 0)
            {
                return std::format("gives \"{}\" {} bytes, which is not a whole number of SPIR-V words", entry.name, code.size());
            }
            const size_t words = code.size() / 4;
            if (words < kHeaderWords || wordAt(code, 0) != kSpirvMagic)
            {
                return std::format("gives \"{}\" bytes that do not start with SPIR-V's magic number, 03 02 23 07", entry.name);
            }
            // From 1.6 on a module's subgroup size may vary with no flag set, and `Limits::minWaveSize` and `maxWaveSize`
            // both state the device's one size.
            if (entry.waveClasses != 0)
            {
                const uint32_t version = wordAt(code, 1);
                if (version >= kSpirvVersion16)
                {
                    return std::format(
                        "gives \"{}\" a SPIR-V {}.{} module, but an entry with wave operations needs a version below 1.6",
                        entry.name,
                        (version >> 16) & 0xFF,
                        (version >> 8) & 0xFF
                    );
                }
            }
            const uint32_t colorReadMask = entry.stage == core::ShaderStage::Fragment ? entry.colorReads : 0;
            uint32_t entryPoints = 0;
            uint32_t model = 0;
            uint32_t entryId = 0;
            std::string name;
            std::vector<std::pair<uint32_t, std::array<uint32_t, 3>>> localSizes;
            for (size_t at = kHeaderWords; at < words;)
            {
                const uint32_t first = wordAt(code, at);
                const size_t count = first >> 16;
                if (count == 0 || count > words - at)
                {
                    return std::format("gives \"{}\" a SPIR-V module whose instruction at word {} runs past its end", entry.name, at);
                }
                const uint32_t opcode = first & 0xFFFF;
                if (opcode == kOpEntryPoint)
                {
                    // The execution model, the entry point's id, then its name.
                    const std::optional<std::string_view> literal = count > 3 ? literalAt(code, at + 3, at + count) : std::nullopt;
                    if (!literal)
                    {
                        return std::format("gives \"{}\" a SPIR-V module whose OpEntryPoint at word {} has no name", entry.name, at);
                    }
                    ++entryPoints;
                    model = wordAt(code, at + 1);
                    entryId = wordAt(code, at + 2);
                    name = *literal;
                }
                else if (opcode == kOpExecutionMode && count >= 6 && wordAt(code, at + 2) == kModeLocalSize)
                {
                    // The entry point's id, the mode, then x, y and z.
                    localSizes.emplace_back(wordAt(code, at + 1), std::array<uint32_t, 3>{ wordAt(code, at + 3), wordAt(code, at + 4), wordAt(code, at + 5) });
                }
                else if (
                    (opcode == kOpDecorate && count >= 3 && wordAt(code, at + 2) == kDecorationInputAttachmentIndex) ||
                    (opcode == kOpMemberDecorate && count >= 4 && wordAt(code, at + 3) == kDecorationInputAttachmentIndex)
                )
                {
                    const size_t indexWord = opcode == kOpDecorate ? 3 : 4;
                    if (count <= indexWord)
                    {
                        return std::format("gives \"{}\" a SPIR-V module whose InputAttachmentIndex decoration at word {} has no index", entry.name, at);
                    }
                    const uint32_t index = wordAt(code, at + indexWord);
                    // Reject any index missing from the mask, on every stage; extra bits remain permitted for reads the compiler dropped.
                    if (index >= kMaxColorReadAttachments || (colorReadMask & (uint32_t{ 1 } << index)) == 0)
                    {
                        return std::format(
                            "gives \"{}\" a SPIR-V module that declares InputAttachmentIndex {}, which is not in its colorreads mask {}",
                            entry.name,
                            index,
                            colorReadMask
                        );
                    }
                }
                at += count;
            }
            if (entryPoints != 1)
            {
                return std::format("gives \"{}\" a SPIR-V module of {} entry points, not one", entry.name, entryPoints);
            }
            if (name != entry.name || model != executionModel(entry.stage))
            {
                return std::format(
                    "gives \"{}\" a SPIR-V module whose entry point is \"{}\" of {}, not \"{}\" of {}",
                    entry.name,
                    name,
                    modelName(model),
                    entry.name,
                    modelName(executionModel(entry.stage))
                );
            }
            if (entry.stage == core::ShaderStage::Compute || entry.stage == core::ShaderStage::Task || entry.stage == core::ShaderStage::Mesh)
            {
                bool found = false;
                for (const auto& [id, size] : localSizes)
                {
                    if (id != entryId)
                    {
                        continue;
                    }
                    found = true;
                    if (size != entry.size)
                    {
                        return std::format(
                            "gives \"{}\" a SPIR-V module whose LocalSize is {} {} {}, not {} {} {}",
                            entry.name,
                            size[0],
                            size[1],
                            size[2],
                            entry.size[0],
                            entry.size[1],
                            entry.size[2]
                        );
                    }
                }
                if (!found)
                {
                    return std::format("gives \"{}\" a SPIR-V module with no LocalSize, not {} {} {}", entry.name, entry.size[0], entry.size[1], entry.size[2]);
                }
            }
            return std::nullopt;
        }

        constexpr core::LibraryFormat kLibraryFormat{ .magic = kLibraryMagic,
                                                      .backend = "Vulkan",
                                                      .payload = "spirv",
                                                      .requiresDrawId = true,
                                                      .takesVertexWrites = true,
                                                      .requiresVertexWrites = kLibraryRequiresVertexWrites,
                                                      .requiresPointSize = kLibraryRequiresPointSize,
                                                      .takesFloat16 = true,
                                                      .takesWaves = true,
                                                      .checkEntry = checkSpirv };
    } // namespace

    Result<core::LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob)
    {
#if defined(ROJORHI_VULKAN_SETS)
        // The heap form's library is refused by name rather than as another backend's.
        const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
        if (text.substr(0, text.find('\n')) == kHeapLibraryMagic)
        {
            return std::unexpected(
                Error{ ErrorCategory::DriverFailure,
                       "the shader library was packaged for the Vulkan backend's heap binding, and this build has the sets binding" }
            );
        }
#endif
        return core::parseShaderLibrary(blob, kLibraryFormat);
    }

    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record)
    {
        auto* payload = static_cast<LibraryPayload*>(record.native);
        if (payload == nullptr)
        {
            return;
        }
        DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
        size_t made = 0; // An entry the device cannot run has no module.
        for (const VkShaderModule module : payload->modules)
        {
            if (module != VK_NULL_HANDLE)
            {
                impl.vkd.vkDestroyShaderModule(impl.device, module, nullptr);
                ++made;
            }
        }
        // The core counts the library's release once, unless no module was made; each module past the first is one
        // more native call.
        if (made > 1)
        {
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls, made - 1);
        }
        delete payload;
        record.native = nullptr;
    }
} // namespace rojoRHI::vulkan
