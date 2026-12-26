//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Shaders.cpp
/// @brief Implements the D3D12 root and command signatures, internal kernel pipelines and shader library container.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Pipelines.h"

#include <rojoRHI/RHI.h>

#include "D3D12Common.h"
#include "D3D12Device.h"
#include "D3D12KernelLibrary.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace rojoRHI::d3d12 {
    namespace {
        constexpr UINT kDrawIdParameter = 1;

        // With the device's configuration interface, so the Agility runtime owns the format.
        Result<Com<ID3DBlob>> serialize(DeviceImpl& impl, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc, std::string_view what)
        {
            Com<ID3D12DeviceConfiguration> configuration;
            if (HRESULT hr = impl.device()->QueryInterface(IID_PPV_ARGS(configuration.put())); FAILED(hr))
            {
                return std::unexpected(failure(impl, hr, "ID3D12Device::QueryInterface(ID3D12DeviceConfiguration)"));
            }
            Com<ID3DBlob> blob;
            Com<ID3DBlob> errors;
            if (HRESULT hr = configuration->SerializeVersionedRootSignature(&desc, blob.put(), errors.put()); FAILED(hr))
            {
                Error error = failure(impl, hr, std::format("serializing the {} root signature", what));
                if (errors)
                {
                    error.message += std::format(": {}", std::string_view(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()));
                }
                return std::unexpected(std::move(error));
            }
            return blob;
        }

        Result<Com<ID3D12RootSignature>> createRoot(DeviceImpl& impl, ID3DBlob& blob, std::string_view label)
        {
            Com<ID3D12RootSignature> root;
            if (HRESULT hr = impl.device()->CreateRootSignature(0, blob.GetBufferPointer(), blob.GetBufferSize(), IID_PPV_ARGS(root.put())); FAILED(hr))
            {
                return std::unexpected(failure(impl, hr, std::format("ID3D12Device::CreateRootSignature for {}", label)));
            }
            setName(root.get(), label);
            return root;
        }

        // `root` is null when no argument changes the root.
        Result<Com<ID3D12CommandSignature>> createCommand(
            DeviceImpl& impl, ID3D12RootSignature* root, const D3D12_INDIRECT_ARGUMENT_DESC* arguments, UINT argumentCount, UINT stride, std::string_view label
        )
        {
            D3D12_COMMAND_SIGNATURE_DESC desc = {};
            desc.ByteStride = stride;
            desc.NumArgumentDescs = argumentCount;
            desc.pArgumentDescs = arguments;
            Com<ID3D12CommandSignature> signature;
            if (HRESULT hr = impl.device()->CreateCommandSignature(&desc, root, IID_PPV_ARGS(signature.put())); FAILED(hr))
            {
                return std::unexpected(failure(impl, hr, std::format("ID3D12Device::CreateCommandSignature for {}", label)));
            }
            setName(signature.get(), label);
            return signature;
        }

        // The record's first value goes to the draw-id root constant; `command` reads the rest.
        Result<Com<ID3D12CommandSignature>> createDrawCommand(DeviceImpl& impl, D3D12_INDIRECT_ARGUMENT_TYPE command, size_t stride, std::string_view label)
        {
            D3D12_INDIRECT_ARGUMENT_DESC arguments[2] = {};
            arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
            arguments[0].Constant.RootParameterIndex = kDrawIdParameter;
            arguments[0].Constant.DestOffsetIn32BitValues = 0;
            arguments[0].Constant.Num32BitValuesToSet = 1;
            arguments[1].Type = command;
            return createCommand(impl, impl.roots.global(), arguments, 2, static_cast<UINT>(stride), label);
        }
    } // namespace

    Result<void> RootSignatures::create(DeviceImpl& impl)
    {
        // The global root signature: the root SRV at t0 and the draw id at b1, both visible to every stage. Both heaps are
        // indexed directly and nothing is bound to the input assembler, because every vertex is pulled.
        D3D12_ROOT_PARAMETER1 global[2] = {};
        global[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        global[0].Descriptor.ShaderRegister = 0;
        global[0].Descriptor.RegisterSpace = 0;
        global[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
        global[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        global[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        global[1].Constants.ShaderRegister = 1;
        global[1].Constants.RegisterSpace = 0;
        global[1].Constants.Num32BitValues = 1;
        global[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC globalDesc = {};
        globalDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        globalDesc.Desc_1_1.NumParameters = 2;
        globalDesc.Desc_1_1.pParameters = global;
        globalDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;

        // The kernel root signature: two constants at b0 and a root unordered-access view at u0, a GPU virtual address with
        // no descriptor, which the fill kernel writes through.
        std::array<D3D12_ROOT_PARAMETER1, 2> kernel = {};
        kernel[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        kernel[0].Constants.ShaderRegister = 0;
        kernel[0].Constants.RegisterSpace = 0;
        kernel[0].Constants.Num32BitValues = sizeof(FillConstants) / sizeof(uint32_t);
        kernel[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        kernel[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        kernel[1].Descriptor.ShaderRegister = 0;
        kernel[1].Descriptor.RegisterSpace = 0;
        kernel[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
        kernel[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC kernelDesc = {};
        kernelDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        kernelDesc.Desc_1_1.NumParameters = static_cast<UINT>(kernel.size());
        kernelDesc.Desc_1_1.pParameters = kernel.data();
        kernelDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        Result<Com<ID3DBlob>> globalBlob = serialize(impl, globalDesc, "global");
        if (!globalBlob)
        {
            return std::unexpected(std::move(globalBlob.error()));
        }
        const auto* bytes = static_cast<const std::byte*>((*globalBlob)->GetBufferPointer());
        m_serializedGlobal.assign(bytes, bytes + (*globalBlob)->GetBufferSize());
        Result<Com<ID3D12RootSignature>> globalRoot = createRoot(impl, **globalBlob, "rojorhi.root");
        if (!globalRoot)
        {
            return std::unexpected(std::move(globalRoot.error()));
        }
        m_global = std::move(*globalRoot);

        Result<Com<ID3DBlob>> kernelBlob = serialize(impl, kernelDesc, "kernel");
        if (!kernelBlob)
        {
            return std::unexpected(std::move(kernelBlob.error()));
        }
        Result<Com<ID3D12RootSignature>> kernelRoot = createRoot(impl, **kernelBlob, "rojorhi.root.kernel");
        if (!kernelRoot)
        {
            return std::unexpected(std::move(kernelRoot.error()));
        }
        m_kernel = std::move(*kernelRoot);

        // The command signatures. The record of each draw starts with its draw id; a dispatch has no draw id and changes no
        // root argument, so it needs no root signature.
        Result<Com<ID3D12CommandSignature>> draw =
            createDrawCommand(impl, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(DrawIndirectArgs), "rojorhi.signature.draw");
        if (!draw)
        {
            return std::unexpected(std::move(draw.error()));
        }
        m_draw = std::move(*draw);
        Result<Com<ID3D12CommandSignature>> indexed =
            createDrawCommand(impl, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, sizeof(DrawIndexedIndirectArgs), "rojorhi.signature.indexed");
        if (!indexed)
        {
            return std::unexpected(std::move(indexed.error()));
        }
        m_drawIndexed = std::move(*indexed);
        Result<Com<ID3D12CommandSignature>> mesh =
            createDrawCommand(impl, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, sizeof(DrawMeshTasksIndirectArgs), "rojorhi.signature.mesh");
        if (!mesh)
        {
            return std::unexpected(std::move(mesh.error()));
        }
        m_mesh = std::move(*mesh);
        D3D12_INDIRECT_ARGUMENT_DESC dispatchArgument = {};
        dispatchArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        Result<Com<ID3D12CommandSignature>> dispatch =
            createCommand(impl, nullptr, &dispatchArgument, 1, static_cast<UINT>(sizeof(DispatchIndirectArgs)), "rojorhi.signature.dispatch");
        if (!dispatch)
        {
            return std::unexpected(std::move(dispatch.error()));
        }
        m_dispatch = std::move(*dispatch);
        return {};
    }

    ID3D12RootSignature* RootSignatures::global() const
    {
        return m_global.get();
    }

    ID3D12RootSignature* RootSignatures::kernel() const
    {
        return m_kernel.get();
    }

    ID3D12CommandSignature* RootSignatures::draw() const
    {
        return m_draw.get();
    }

    ID3D12CommandSignature* RootSignatures::drawIndexed() const
    {
        return m_drawIndexed.get();
    }

    ID3D12CommandSignature* RootSignatures::mesh() const
    {
        return m_mesh.get();
    }

    ID3D12CommandSignature* RootSignatures::dispatch() const
    {
        return m_dispatch.get();
    }

    std::span<const std::byte> RootSignatures::serializedGlobal() const
    {
        return m_serializedGlobal;
    }
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    uint32_t fillGroups(uint64_t words)
    {
        const uint64_t groups = (words + kFillGroupThreads - 1) / kFillGroupThreads;
        return static_cast<uint32_t>(std::min<uint64_t>(groups, D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION));
    }

    Result<void> Kernels::create(ID3D12Device12& device, ID3D12RootSignature& kernelRoot)
    {
        // The shader carries no root signature: the pipeline names the kernel root signature.
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
        desc.pRootSignature = &kernelRoot;
        desc.CS.pShaderBytecode = kFillKernel;
        desc.CS.BytecodeLength = sizeof(kFillKernel);
        desc.NodeMask = 0;
        desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
        const HRESULT result = device.CreateComputePipelineState(&desc, IID_PPV_ARGS(m_fill.put()));
        if (FAILED(result))
        {
            return std::unexpected(hresultError(result, "ID3D12Device::CreateComputePipelineState for the fill kernel"));
        }
        setName(m_fill.get(), "rojorhi.kernel.fill");
        return {};
    }

    void Kernels::release()
    {
        m_fill.reset();
    }

    ID3D12PipelineState* Kernels::fill() const
    {
        return m_fill.get();
    }
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    namespace {
        // The writer refuses an unsigned container, so a reader checks the start of each slice and nothing more.
        std::optional<std::string> checkDxil(const LibraryEntry& entry)
        {
            if (entry.code.size() >= 4 && std::memcmp(entry.code.data(), "DXBC", 4) == 0)
            {
                return std::nullopt;
            }
            return std::format("gives \"{}\" bytes that do not start with DXBC", entry.name);
        }

        constexpr core::LibraryFormat kLibraryFormat{
            .magic = kLibraryMagic, .backend = "D3D12", .payload = "dxil", .takesFloat16 = true, .checkEntry = checkDxil
        };
    } // namespace

    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob)
    {
        return core::parseShaderLibrary(blob, kLibraryFormat);
    }

    MeshTopology meshOutputTopology(std::span<const std::byte> dxil)
    {
        // The container: "DXBC", a 16-byte digest, a 4-byte version, the container size, the part count and one offset per
        // part; each part is a four-character code, its size and its data.
        constexpr size_t kPartCountOffset = 28;
        constexpr size_t kPartOffsets = 32;
        constexpr size_t kPartHeader = 8;
        // The runtime information of the PSV0 part: the shader kind and the mesh output topology of its version 1 fields.
        constexpr size_t kShaderKind = 24;
        constexpr size_t kMeshTopology = 27;
        constexpr uint8_t kMeshKind = 13;
        const auto read32 = [&dxil](size_t at) {
            uint32_t value = 0;
            std::memcpy(&value, dxil.data() + at, sizeof(value));
            return static_cast<size_t>(value);
        };
        if (dxil.size() < kPartOffsets || std::memcmp(dxil.data(), "DXBC", 4) != 0)
        {
            return MeshTopology::Unknown;
        }
        const size_t parts = read32(kPartCountOffset);
        if (parts > (dxil.size() - kPartOffsets) / 4)
        {
            return MeshTopology::Unknown;
        }
        for (size_t part = 0; part < parts; ++part)
        {
            const size_t at = read32(kPartOffsets + 4 * part);
            if (at > dxil.size() || dxil.size() - at < kPartHeader || std::memcmp(dxil.data() + at, "PSV0", 4) != 0)
            {
                continue;
            }
            const size_t size = read32(at + 4);
            if (size > dxil.size() - at - kPartHeader || size < 4)
            {
                return MeshTopology::Unknown;
            }
            const std::span<const std::byte> psv = dxil.subspan(at + kPartHeader, size);
            uint32_t infoSize = 0;
            std::memcpy(&infoSize, psv.data(), sizeof(infoSize));
            if (infoSize <= kMeshTopology || infoSize > psv.size() - 4)
            {
                return MeshTopology::Unknown;
            }
            const std::span<const std::byte> info = psv.subspan(4, infoSize);
            if (std::to_integer<uint8_t>(info[kShaderKind]) != kMeshKind)
            {
                return MeshTopology::Unknown;
            }
            switch (std::to_integer<uint8_t>(info[kMeshTopology]))
            {
            case 1: return MeshTopology::Line;
            case 2: return MeshTopology::Triangle;
            default: return MeshTopology::Unknown;
            }
        }
        return MeshTopology::Unknown;
    }

    std::span<const std::byte> LibraryPayload::bytecode(size_t entry) const
    {
        const auto [offset, size] = ranges[entry];
        return std::span<const std::byte>(dxil).subspan(offset, size);
    }

    void retireShaderLibrary([[maybe_unused]] void* context, core::ShaderLibraryRecord& record)
    {
        delete static_cast<LibraryPayload*>(record.native);
        record.native = nullptr;
    }
} // namespace rojoRHI::d3d12
