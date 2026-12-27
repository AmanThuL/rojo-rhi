//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Pipelines.cpp
/// @brief Implements the public shader library and pipeline entries for the Metal 4 backend.
//----------------------------------------------------------------------------------------------------------------------

#include "Metal4Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/Counters.h"
#include "Core/DeviceCore.h"
#include "Core/HandlePool.h"
#include "Core/Pipelines.h"
#include "Core/Records.h"
#include "Metal4Pipelines.h"
#include "Metal4Resources.h"

#include <Metal/Metal.hpp>
#include <dispatch/dispatch.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        // Returns +1, or null for an absent stage. The entries are read under the pool's lock, because a record
        // outlives no lookup in a Release build.
        MTL4::LibraryFunctionDescriptor* newFunction(core::DeviceCore& core, const ShaderEntry& entry, core::ShaderStage stage, MTL::Size* size)
        {
            if (entry.library.bits == 0)
            {
                return nullptr;
            }
            const auto* payload = static_cast<const metal4::LibraryPayload*>(core.pool<ShaderLibrary>().native(entry.library));
            if (size != nullptr)
            {
                std::array<uint32_t, 3> threads = {};
                core.pool<ShaderLibrary>().update(entry.library, [&](const core::ShaderLibraryRecord& record) {
                    for (size_t i = 0; i < record.entries.size(); ++i)
                    {
                        if (record.entries[i].stage == stage && record.entries[i].name == entry.name)
                        {
                            threads = payload->sizes[i];
                            break;
                        }
                    }
                });
                *size = MTL::Size(threads[0], threads[1], threads[2]);
            }
            MTL4::LibraryFunctionDescriptor* function = MTL4::LibraryFunctionDescriptor::alloc()->init();
            function->setLibrary(payload->library);
            function->setName(metal4::makeString(entry.name));
            return function;
        }

        // The reserved buffers `entry` uses, read under the pool's lock as `newFunction` reads the size; none for an absent
        // stage.
        uint8_t reservedOf(core::DeviceCore& core, const ShaderEntry& entry, core::ShaderStage stage)
        {
            if (entry.library.bits == 0)
            {
                return 0;
            }
            const auto* payload = static_cast<const metal4::LibraryPayload*>(core.pool<ShaderLibrary>().native(entry.library));
            uint8_t used = metal4::kAllReserved;
            core.pool<ShaderLibrary>().update(entry.library, [&](const core::ShaderLibraryRecord& record) {
                for (size_t i = 0; i < record.entries.size(); ++i)
                {
                    if (record.entries[i].stage == stage && record.entries[i].name == entry.name)
                    {
                        used = payload->reserved[i];
                        break;
                    }
                }
            });
            return used;
        }

        void releaseFunctions(std::initializer_list<MTL4::LibraryFunctionDescriptor*> functions)
        {
            for (MTL4::LibraryFunctionDescriptor* function : functions)
            {
                if (function != nullptr)
                {
                    function->release();
                }
            }
        }

        // Nothing rasterized is observable without a fragment entry or a depth attachment, and a vertex entry that
        // returns nothing needs rasterization off.
        bool rasterizes(const GraphicsPipelineDesc& desc)
        {
            return desc.fragment.library.bits != 0 || desc.depthFormat != Format::Undefined;
        }

        // On a recording device every pipeline is made by `compiler`, hit or miss, so the serializer records each; alone, it
        // is observed to stay out of Metal's shader cache and recompile at every start (Apple M4 Pro, macOS 27.3.1;
        // undocumented). On a recording device a miss is first made by `kernelCompiler` (no serializer, no cache lock) with
        // the same descriptor and released before the return, so it is not a variant in chapter 14's sense; only the time
        // counter covers it. On a device that does not record, a hit returns the archive's state directly.
        template<typename Descriptor, typename Make> auto compile(DeviceImpl& impl, const Descriptor* descriptor, NS::Error** error, bool& hit, Make&& make)
        {
            const core::ScopedNanoseconds timer(impl.core.counts().pipelineCompileNanoseconds);
            const MTL4::CompilerTaskOptions* options = impl.pipelineCache.options();
            auto* found = options != nullptr ? impl.pipelineCache.find(descriptor) : nullptr;
            hit = found != nullptr;
            *error = nullptr;
            const bool recording = impl.pipelineCache.serializer() != nullptr;
            if (found != nullptr)
            {
                if (!recording)
                {
                    return found;
                }
                found->release();
            }
            else if (recording)
            {
                impl.unrecordedPipelineCreations.fetch_add(1, std::memory_order_relaxed);
                auto* unrecorded = make(impl.kernelCompiler, descriptor, options, error);
                if (unrecorded == nullptr)
                {
                    return unrecorded;
                }
                unrecorded->release();
                *error = nullptr;
            }
            const std::shared_lock compiling = impl.pipelineCache.compiling();
            impl.compilerPipelineCreations.fetch_add(1, std::memory_order_relaxed);
            return make(impl.compiler, descriptor, options, error);
        }

        MTL::RenderPipelineState* compileRender(DeviceImpl& impl, const MTL4::RenderPipelineDescriptor* descriptor, NS::Error** error, bool& hit)
        {
            return compile(
                impl,
                descriptor,
                error,
                hit,
                [](MTL4::Compiler* compiler, const MTL4::RenderPipelineDescriptor* desc, const MTL4::CompilerTaskOptions* options, NS::Error** out) {
                    return compiler->newRenderPipelineState(desc, options, out);
                }
            );
        }

        MTL::RenderPipelineState* compileMesh(DeviceImpl& impl, const MTL4::MeshRenderPipelineDescriptor* descriptor, NS::Error** error, bool& hit)
        {
            return compile(
                impl,
                descriptor,
                error,
                hit,
                [](MTL4::Compiler* compiler, const MTL4::MeshRenderPipelineDescriptor* desc, const MTL4::CompilerTaskOptions* options, NS::Error** out) {
                    return compiler->newRenderPipelineState(desc, options, out);
                }
            );
        }

        MTL::ComputePipelineState* compileCompute(DeviceImpl& impl, const MTL4::ComputePipelineDescriptor* descriptor, NS::Error** error, bool& hit)
        {
            return compile(
                impl,
                descriptor,
                error,
                hit,
                [](MTL4::Compiler* compiler, const MTL4::ComputePipelineDescriptor* desc, const MTL4::CompilerTaskOptions* options, NS::Error** out) {
                    return compiler->newComputePipelineState(desc, options, out);
                }
            );
        }

        // Returns why Metal refused it, or an empty string. The caller holds an autorelease pool.
        std::string buildVertex(DeviceImpl& impl, const GraphicsPipelineDesc& desc, const std::string& label, metal4::PipelineState& state, bool& hit)
        {
            MTL4::LibraryFunctionDescriptor* vertex = newFunction(impl.core, desc.vertex, core::ShaderStage::Vertex, nullptr);
            MTL4::LibraryFunctionDescriptor* fragment = newFunction(impl.core, desc.fragment, core::ShaderStage::Fragment, nullptr);
            MTL4::RenderPipelineDescriptor* descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
            descriptor->setVertexFunctionDescriptor(vertex);
            descriptor->setFragmentFunctionDescriptor(fragment);
            metal4::describeColors(descriptor->colorAttachments(), desc.colors);
            descriptor->setRasterSampleCount(desc.samples);
            descriptor->setInputPrimitiveTopology(metal4::topologyClass(desc.primitive));
            descriptor->setSupportIndirectCommandBuffers(MTL4::IndirectCommandBufferSupportStateEnabled);
            const bool rasterize = rasterizes(desc);
            descriptor->setRasterizationEnabled(rasterize);
            descriptor->setLabel(metal4::makeString(label));
            NS::Error* error = nullptr;
            state.render = compileRender(impl, descriptor, &error, hit);
            std::string failure = state.render == nullptr ? metal4::describe(error) : std::string();
            if (state.render == nullptr && fragment == nullptr)
            {
                // Metal runs a vertex entry without rasterization only when it returns nothing, and with it only when it
                // returns a position; the library does not say which, so a refused pipeline without a fragment entry is
                // compiled once more with the other setting, and both refusals are reported when it fails again.
                NS::Error* retryError = nullptr;
                descriptor->setRasterizationEnabled(!rasterize);
                state.render = compileRender(impl, descriptor, &retryError, hit);
                failure = state.render != nullptr ? std::string()
                                                  : std::format(
                                                        "with rasterization {}: {}; with rasterization {}: {}",
                                                        rasterize ? "on" : "off",
                                                        failure,
                                                        rasterize ? "off" : "on",
                                                        metal4::describe(retryError)
                                                    );
            }
            descriptor->release();
            releaseFunctions({ vertex, fragment });
            return failure;
        }

        // The caller holds an autorelease pool.
        std::string buildMesh(DeviceImpl& impl, const GraphicsPipelineDesc& desc, const std::string& label, metal4::PipelineState& state, bool& hit)
        {
            MTL4::LibraryFunctionDescriptor* object = newFunction(impl.core, desc.task, core::ShaderStage::Task, &state.objectThreads);
            MTL4::LibraryFunctionDescriptor* mesh = newFunction(impl.core, desc.mesh, core::ShaderStage::Mesh, &state.meshThreads);
            MTL4::LibraryFunctionDescriptor* fragment = newFunction(impl.core, desc.fragment, core::ShaderStage::Fragment, nullptr);
            MTL4::MeshRenderPipelineDescriptor* descriptor = MTL4::MeshRenderPipelineDescriptor::alloc()->init();
            descriptor->setObjectFunctionDescriptor(object);
            descriptor->setMeshFunctionDescriptor(mesh);
            descriptor->setFragmentFunctionDescriptor(fragment);
            if (object != nullptr)
            {
                descriptor->setRequiredThreadsPerObjectThreadgroup(state.objectThreads);
            }
            descriptor->setRequiredThreadsPerMeshThreadgroup(state.meshThreads);
            metal4::describeColors(descriptor->colorAttachments(), desc.colors);
            descriptor->setRasterSampleCount(desc.samples);
            descriptor->setSupportIndirectCommandBuffers(MTL4::IndirectCommandBufferSupportStateEnabled);
            descriptor->setRasterizationEnabled(rasterizes(desc));
            descriptor->setLabel(metal4::makeString(label));
            NS::Error* error = nullptr;
            state.render = compileMesh(impl, descriptor, &error, hit);
            const std::string failure = state.render == nullptr ? metal4::describe(error) : std::string();
            descriptor->release();
            releaseFunctions({ object, mesh, fragment });
            return failure;
        }
    } // namespace

    Result<ShaderLibrary> Device::loadShaderLibrary(std::span<const std::byte> blob, std::string_view label) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::ShaderLibraryRecord record = core::prepareShaderLibrary(blob, label);
        Result<metal4::LibraryHeader> header = metal4::parseShaderLibrary(blob);
        if (!header)
        {
            return std::unexpected(std::move(header.error()));
        }
        const metal4::AutoreleasePool pool;
        // The data object copies the bytes, which are consumed before return.
        const dispatch_data_t data = dispatch_data_create(header->metallib.data(), header->metallib.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        NS::Error* error = nullptr;
        MTL::Library* native = impl.device->newLibrary(data, &error);
        dispatch_release(data);
        if (native == nullptr)
        {
            return std::unexpected(
                Error{ ErrorCategory::DriverFailure, std::format("Metal refused shader library \"{}\": {}", record.label, metal4::describe(error)) }
            );
        }
        auto payload = std::make_unique<metal4::LibraryPayload>();
        payload->library = native;
        for (const metal4::LibraryEntry& entry : header->entries)
        {
            MTL::FunctionType expected = MTL::FunctionTypeKernel;
            switch (entry.stage)
            {
            case core::ShaderStage::Vertex: expected = MTL::FunctionTypeVertex; break;
            case core::ShaderStage::Fragment: expected = MTL::FunctionTypeFragment; break;
            case core::ShaderStage::Task: expected = MTL::FunctionTypeObject; break;
            case core::ShaderStage::Mesh: expected = MTL::FunctionTypeMesh; break;
            case core::ShaderStage::Compute: expected = MTL::FunctionTypeKernel; break;
            }
            MTL::Function* function = native->newFunction(metal4::makeString(entry.name));
            if (function == nullptr)
            {
                payload->release();
                return std::unexpected(
                    Error{ ErrorCategory::DriverFailure, std::format("shader library \"{}\" does not hold the entry \"{}\"", record.label, entry.name) }
                );
            }
            const MTL::FunctionType actual = function->functionType();
            function->release();
            if (actual != expected)
            {
                payload->release();
                return std::unexpected(
                    Error{ ErrorCategory::DriverFailure,
                           std::format(
                               "entry \"{}\" of shader library \"{}\" is declared {} (Metal function type {}), but the function has Metal function type {}",
                               entry.name,
                               record.label,
                               core::stageName(entry.stage),
                               static_cast<int>(expected),
                               static_cast<int>(actual)
                           ) }
                );
            }
            // The reflection autoreleases, under the call's pool. Only a vertex, task or mesh entry can read the identifier.
            const uint8_t reserved = metal4::reservedBuffers(native->reflectionForFunction(metal4::makeString(entry.name)));
            const bool drawStage = entry.stage == core::ShaderStage::Vertex || entry.stage == core::ShaderStage::Task || entry.stage == core::ShaderStage::Mesh;
            record.entries.push_back({ entry.name, entry.stage, drawStage && (reserved & metal4::kDrawRecordBit) != 0, false, entry.size });
            payload->sizes.push_back(entry.size);
            payload->reserved.push_back(reserved);
        }
        native->setLabel(metal4::makeString(record.label));
        record.native = payload.get();
        const ShaderLibrary library = impl.core.pool<ShaderLibrary>().allocate(std::move(record));
        if (library.bits == 0)
        {
            payload->release();
            return std::unexpected(core::tableFull("shader library", impl.core.pool<ShaderLibrary>().capacity()));
        }
        payload.release();
        return library;
    }

    Result<Pipeline> Device::createPipeline(const GraphicsPipelineDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::PipelineRecord record = core::prepareGraphicsPipeline(impl.core, desc);
        const metal4::AutoreleasePool pool;
        auto state = std::make_unique<metal4::PipelineState>();
        state->kind = core::PipelineKind::Graphics;
        state->mesh = desc.mesh.library.bits != 0;
        state->readsDrawId = record.readsDrawId;
        // Any entry, the fragment one included, that uses a reserved buffer reads it through the list's table (chapter 07
        // part 2).
        state->usesTable = (reservedOf(impl.core, desc.vertex, core::ShaderStage::Vertex) | reservedOf(impl.core, desc.task, core::ShaderStage::Task) |
                            reservedOf(impl.core, desc.mesh, core::ShaderStage::Mesh) | reservedOf(impl.core, desc.fragment, core::ShaderStage::Fragment)) != 0;
        if (state->mesh && desc.fragment.library.bits == 0 && !desc.colors.empty() && rasterizes(desc))
        {
            // Metal's validation aborts on a rasterizing mesh pipeline with color targets and no fragment function.
            return std::unexpected(
                Error{ ErrorCategory::DriverFailure,
                       std::format(
                           "the pipeline \"{}\" was not created: a Metal 4 mesh pipeline with color targets and a depth format needs a fragment entry",
                           record.label
                       ) }
            );
        }
        bool hit = false;
        const std::string failure = state->mesh ? buildMesh(impl, desc, record.label, *state, hit) : buildVertex(impl, desc, record.label, *state, hit);
        if (state->render == nullptr)
        {
            return std::unexpected(Error{ ErrorCategory::DriverFailure, std::format("the pipeline \"{}\" was not created: {}", record.label, failure) });
        }
        if (metal4::testsDepthOrStencil(desc.depthStencil))
        {
            state->depthStencil = impl.depthStencils.get(impl.device, desc.depthStencil, impl.core.counts());
            if (state->depthStencil == nullptr)
            {
                state->release();
                return std::unexpected(
                    Error{ ErrorCategory::OutOfMemory, std::format("the depth-stencil state of pipeline \"{}\" was not created", record.label) }
                );
            }
        }
        state->boundDepthStencil = state->depthStencil != nullptr ? state->depthStencil : impl.depthStencils.untested();
        state->cull = metal4::cullMode(desc.raster.cull);
        state->winding = metal4::winding(desc.raster.frontFace);
        // Metal decides a primitive's face from the order of its vertices; a point has one, so a point pipeline sends none.
        state->setsWinding =
            desc.primitive != PrimitiveClass::Point && (desc.raster.cull != CullMode::None || desc.depthStencil.stencilTest || desc.fragment.library.bits != 0);
        state->fill = metal4::triangleFillMode(desc.raster.fill);
        state->depthClip = desc.raster.depthClip ? MTL::DepthClipModeClip : MTL::DepthClipModeClamp;
        state->depthBias = desc.raster.depthBias;
        state->listType = metal4::listType(desc.primitive);
        record.native = state.get();
        const Pipeline pipeline = impl.core.pool<Pipeline>().allocate(std::move(record));
        if (pipeline.bits == 0)
        {
            state->release();
            return std::unexpected(core::tableFull("pipeline", impl.core.pool<Pipeline>().capacity()));
        }
        state.release();
        if (hit)
        {
            // Counted once the pipeline exists, so a refused creation counts no hit.
            core::DeviceCounts::add(impl.core.counts().pipelineCacheHits);
        }
        return pipeline;
    }

    Result<Pipeline> Device::createPipeline(const ComputePipelineDesc& desc) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        core::PipelineRecord record = core::prepareComputePipeline(impl.core, desc);
        const metal4::AutoreleasePool pool;
        auto state = std::make_unique<metal4::PipelineState>();
        state->kind = core::PipelineKind::Compute;
        MTL4::LibraryFunctionDescriptor* function = newFunction(impl.core, desc.compute, core::ShaderStage::Compute, &state->computeThreads);
        MTL4::ComputePipelineDescriptor* descriptor = MTL4::ComputePipelineDescriptor::alloc()->init();
        descriptor->setComputeFunctionDescriptor(function);
        descriptor->setRequiredThreadsPerThreadgroup(state->computeThreads);
        descriptor->setLabel(metal4::makeString(record.label));
        NS::Error* error = nullptr;
        bool hit = false;
        state->compute = compileCompute(impl, descriptor, &error, hit);
        descriptor->release();
        releaseFunctions({ function });
        if (state->compute == nullptr)
        {
            return std::unexpected(
                Error{ ErrorCategory::DriverFailure, std::format("the pipeline \"{}\" was not created: {}", record.label, metal4::describe(error)) }
            );
        }
        const Limits& limits = impl.core.capabilities().limits;
        const std::string waveWarning = metal4::waveSizeWarning(state->compute->threadExecutionWidth(), limits.minWaveSize, limits.maxWaveSize, record.label);
        record.native = state.get();
        const Pipeline pipeline = impl.core.pool<Pipeline>().allocate(std::move(record));
        if (pipeline.bits == 0)
        {
            state->release();
            return std::unexpected(core::tableFull("pipeline", impl.core.pool<Pipeline>().capacity()));
        }
        state.release();
        if (hit)
        {
            // Counted once the pipeline exists, so a refused creation counts no hit.
            core::DeviceCounts::add(impl.core.counts().pipelineCacheHits);
        }
        if (!waveWarning.empty())
        {
            ROJORHI_LOG_WARN("{}", waveWarning);
        }
        return pipeline;
    }

    Result<std::vector<std::byte>> Device::pipelineCacheData() noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        return impl.pipelineCache.data(impl.device);
    }

    void Device::destroy(Pipeline pipeline) noexcept
    {
        DeviceImpl::of(*this).core.destroy(pipeline);
    }

    void Device::destroy(ShaderLibrary library) noexcept
    {
        DeviceImpl::of(*this).core.destroy(library);
    }
} // namespace rojoRHI

namespace rojoRHI::metal4 {
    std::string waveSizeWarning(uint64_t width, uint32_t minWaveSize, uint32_t maxWaveSize, std::string_view label)
    {
        if (width >= minWaveSize && width <= maxWaveSize)
        {
            return {};
        }
        return std::format(
            "the compute pipeline \"{}\" has threadExecutionWidth {}, outside the reported wave size range {} to {}", label, width, minWaveSize, maxWaveSize
        );
    }
} // namespace rojoRHI::metal4
