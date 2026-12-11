//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12PipelineCache.cpp
/// @brief Implements the D3D12 pipeline cache (pipeline library, look-ups, stores and serialized blob) and its key and blob header.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Pipelines.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "D3D12Common.h"
#include "D3D12Device.h"

#include <dxgi1_6.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace rojoRHI::d3d12 {
    namespace {
        void discard(std::string_view reason)
        {
            ROJORHI_LOG_WARN("the pipeline cache blob {} and is discarded; every pipeline is compiled", reason);
        }

        void nameLibrary(DeviceImpl& impl, ID3D12PipelineLibrary1* library)
        {
            setName(library, std::format("{}.pipelinecache", impl.core.label()));
        }
    } // namespace

    void PipelineCache::open(DeviceImpl& impl, std::span<const std::byte> blob)
    {
        ID3D12Device12* device = impl.device();
        // Why the caller's blob is discarded, when it is; reported once, with the empty library's outcome.
        std::string refused;
        if (!blob.empty())
        {
            const std::expected<std::span<const std::byte>, std::string_view> library = libraryOf(blob);
            if (!library)
            {
                refused = library.error();
            }
            else if (!library->empty())
            {
                // The library reads the bytes in place for its whole life, and the caller's blob lives only until
                // createDevice returns.
                m_bytes.assign(library->begin(), library->end());
                const HRESULT created = device->CreatePipelineLibrary(m_bytes.data(), m_bytes.size(), IID_PPV_ARGS(m_library.put()));
                if (SUCCEEDED(created))
                {
                    nameLibrary(impl, m_library.get());
                    return;
                }
                m_bytes = {};
                if (created == DXGI_ERROR_UNSUPPORTED)
                {
                    ROJORHI_LOG_WARN("the D3D12 runtime supports no pipeline library; the pipeline cache blob is discarded and every pipeline is compiled");
                    return;
                }
                // D3D12_ERROR_DRIVER_VERSION_MISMATCH, D3D12_ERROR_ADAPTER_NOT_FOUND or E_INVALIDARG: another driver, another
                // adapter, or bytes that are no library.
                refused = std::format("holds a pipeline library that CreatePipelineLibrary refused with HRESULT 0x{:08x}", hresultBits(created));
            }
        }
        if (const HRESULT created = device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(m_library.put())); FAILED(created))
        {
            m_library.reset();
            const std::string discarded = refused.empty() ? std::string() : std::format("the pipeline cache blob {} and is discarded; ", refused);
            ROJORHI_LOG_WARN(
                "{}ID3D12Device1::CreatePipelineLibrary refused an empty pipeline library with HRESULT 0x{:08x}; every pipeline is compiled and none is cached",
                discarded,
                hresultBits(created)
            );
            return;
        }
        nameLibrary(impl, m_library.get());
        if (!refused.empty())
        {
            discard(refused);
        }
    }

    Result<ID3D12PipelineState*> PipelineCache::create(
        DeviceImpl& impl, const PipelineStream& stream, const std::wstring& name, std::string_view label, bool& hit
    )
    {
        hit = false;
        const D3D12_PIPELINE_STATE_STREAM_DESC desc = stream.desc();
        Com<ID3D12PipelineState> pso;
        // Without a library every creation is a miss, as a name the library does not hold is.
        HRESULT loaded = E_INVALIDARG;
        if (m_library)
        {
            const std::lock_guard lock(m_mutex);
            loaded = m_library->LoadPipeline(name.c_str(), &desc, IID_PPV_ARGS(pso.put()));
        }
        if (SUCCEEDED(loaded))
        {
            hit = true;
            return pso.detach();
        }
        // E_INVALIDARG is a miss: no pipeline is stored under the name, or the one stored has another description.
        if (loaded != E_INVALIDARG)
        {
            return std::unexpected(failure(impl, loaded, std::format("ID3D12PipelineLibrary1::LoadPipeline for pipeline \"{}\"", label)));
        }
        if (const HRESULT created = impl.device()->CreatePipelineState(&desc, IID_PPV_ARGS(pso.put())); FAILED(created))
        {
            return std::unexpected(failure(impl, created, std::format("ID3D12Device2::CreatePipelineState for pipeline \"{}\"", label)));
        }
        HRESULT stored = S_OK;
        // A device created with `DeviceDesc::pipelineCacheData` cleared stores nothing it compiles; a library made from
        // `DeviceDesc::pipelineCache` still serves the loads above (chapter 02).
        if (m_library && impl.core.recordsPipelines())
        {
            const std::lock_guard lock(m_mutex);
            stored = m_library->StorePipeline(name.c_str(), pso.get());
        }
        // E_INVALIDARG means another creation stored the name first. Any other failure leaves the pipeline uncached, which a
        // later creation of it pays for, but the pipeline itself is sound.
        if (FAILED(stored) && stored != E_INVALIDARG)
        {
            ROJORHI_LOG_WARN(
                "ID3D12PipelineLibrary::StorePipeline for pipeline \"{}\" failed with HRESULT 0x{:08x}; the pipeline is not cached", label, hresultBits(stored)
            );
        }
        return pso.detach();
    }

    Result<std::vector<std::byte>> PipelineCache::data(DeviceImpl& impl)
    {
        std::vector<std::byte> blob;
        HRESULT serialized = S_OK;
        {
            const std::lock_guard lock(m_mutex);
            const size_t size = m_library ? m_library->GetSerializedSize() : 0;
            const std::string header = blobHeader(size);
            const auto* text = reinterpret_cast<const std::byte*>(header.data());
            blob.assign(text, text + header.size());
            blob.resize(header.size() + size);
            if (size != 0)
            {
                serialized = m_library->Serialize(blob.data() + header.size(), size);
            }
        }
        if (FAILED(serialized))
        {
            return std::unexpected(failure(impl, serialized, "ID3D12PipelineLibrary::Serialize"));
        }
        return blob;
    }

    void PipelineCache::release()
    {
        const std::lock_guard lock(m_mutex);
        m_library.reset();
        m_bytes = {};
    }
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    namespace {
        constexpr std::string_view kMagic = "rojorhi.d3d12.pipelinecache";

        constexpr std::string_view kFormatVersion = "version 1";

        constexpr std::string_view kLibrary = "library ";

        enum class KeyKind : uint8_t
        {
            Vertex,
            Mesh,
            Compute,
        };

        // A DXIL container's digest: bytes 4 to 19.
        constexpr size_t kDigestOffset = 4;
        constexpr size_t kDigestSize = 16;

        // Least significant byte first.
        void put(std::vector<std::byte>& bytes, uint64_t value, size_t width)
        {
            for (size_t i = 0; i < width; ++i)
            {
                bytes.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFF));
            }
        }

        void put8(std::vector<std::byte>& bytes, uint64_t value)
        {
            put(bytes, value, 1);
        }

        void put32(std::vector<std::byte>& bytes, uint64_t value)
        {
            put(bytes, value, 4);
        }

        void putCounted(std::vector<std::byte>& bytes, std::span<const std::byte> data)
        {
            put32(bytes, data.size());
            bytes.insert(bytes.end(), data.begin(), data.end());
        }

        // A container too short to hold a digest, which the shader library's reader refuses, keeps whatever bytes it
        // has past the magic.
        void putStage(std::vector<std::byte>& bytes, std::string_view name, std::span<const std::byte> dxil)
        {
            put8(bytes, dxil.empty() ? 0 : 1);
            if (dxil.empty())
            {
                return;
            }
            putCounted(bytes, std::as_bytes(std::span(name.data(), name.size())));
            const size_t start = std::min(kDigestOffset, dxil.size());
            putCounted(bytes, dxil.subspan(start, std::min(kDigestSize, dxil.size() - start)));
        }

        void putFace(std::vector<std::byte>& bytes, const StencilFaceState& face)
        {
            put8(bytes, static_cast<uint8_t>(face.fail));
            put8(bytes, static_cast<uint8_t>(face.depthFail));
            put8(bytes, static_cast<uint8_t>(face.pass));
            put8(bytes, static_cast<uint8_t>(face.compare));
        }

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
    } // namespace

    std::array<uint64_t, 2> pipelineKey(std::span<const std::byte> canonical)
    {
        // The prime is 2^88 + 0x13b: multiplying by it adds the low limb shifted up 88 bits to the product with 0x13b.
        constexpr uint64_t kPrimeLow = 0x13b;
        uint64_t high = 0x6c62272e07bb0142;
        uint64_t low = 0x62b821756295c58d;
        for (const std::byte byte : canonical)
        {
            low ^= static_cast<uint64_t>(byte);
            // The 128-bit product of the low limb and 0x13b, from its two 32-bit halves.
            const uint64_t lowHalf = (low & 0xFFFFFFFF) * kPrimeLow;
            const uint64_t highHalf = (low >> 32) * kPrimeLow + (lowHalf >> 32);
            const uint64_t productLow = (highHalf << 32) | (lowHalf & 0xFFFFFFFF);
            const uint64_t productHigh = highHalf >> 32;
            high = productHigh + high * kPrimeLow + (low << 24);
            low = productLow;
        }
        return { high, low };
    }

    std::wstring keyName(std::array<uint64_t, 2> key)
    {
        return std::format(L"{:016x}{:016x}", key[0], key[1]);
    }

    std::vector<std::byte> canonicalKey(const GraphicsPipelineDesc& desc, const StageDxil& dxil)
    {
        const bool mesh = !dxil.mesh.empty();
        std::vector<std::byte> bytes;
        bytes.reserve(128 + 16 * desc.colors.size());
        put8(bytes, static_cast<uint8_t>(mesh ? KeyKind::Mesh : KeyKind::Vertex));
        putStage(bytes, desc.vertex.name, dxil.vertex);
        putStage(bytes, desc.task.name, dxil.task);
        putStage(bytes, desc.mesh.name, dxil.mesh);
        putStage(bytes, desc.fragment.name, dxil.fragment);
        if (!mesh)
        {
            put8(bytes, static_cast<uint8_t>(desc.primitive));
        }
        const RasterState& raster = desc.raster;
        put8(bytes, static_cast<uint8_t>(raster.cull));
        put8(bytes, static_cast<uint8_t>(raster.frontFace));
        put8(bytes, static_cast<uint8_t>(raster.fill));
        put8(bytes, raster.depthClip ? 1 : 0);
        put8(bytes, raster.depthBias ? 1 : 0);
        put8(bytes, raster.conservative ? 1 : 0);
        const DepthStencilState& stencil = desc.depthStencil;
        put8(bytes, stencil.depthTest ? 1 : 0);
        put8(bytes, stencil.depthWrite ? 1 : 0);
        put8(bytes, static_cast<uint8_t>(stencil.depthCompare));
        put8(bytes, stencil.stencilTest ? 1 : 0);
        put8(bytes, stencil.stencilReadMask);
        put8(bytes, stencil.stencilWriteMask);
        putFace(bytes, stencil.front);
        putFace(bytes, stencil.back);
        put32(bytes, desc.colors.size());
        for (const ColorTarget& target : desc.colors)
        {
            put32(bytes, static_cast<uint32_t>(target.format));
            const BlendState& blend = target.blend;
            put8(bytes, blend.enable ? 1 : 0);
            put8(bytes, static_cast<uint8_t>(blend.srcColor));
            put8(bytes, static_cast<uint8_t>(blend.dstColor));
            put8(bytes, static_cast<uint8_t>(blend.colorOp));
            put8(bytes, static_cast<uint8_t>(blend.srcAlpha));
            put8(bytes, static_cast<uint8_t>(blend.dstAlpha));
            put8(bytes, static_cast<uint8_t>(blend.alphaOp));
            put8(bytes, static_cast<uint8_t>(target.writeMask));
        }
        put32(bytes, static_cast<uint32_t>(desc.depthFormat));
        put32(bytes, desc.samples);
        return bytes;
    }

    std::vector<std::byte> canonicalKey(const ComputePipelineDesc& desc, std::span<const std::byte> dxil)
    {
        std::vector<std::byte> bytes;
        put8(bytes, static_cast<uint8_t>(KeyKind::Compute));
        putStage(bytes, desc.compute.name, dxil);
        return bytes;
    }

    std::string blobHeader(size_t libraryBytes)
    {
        return std::format(
            "{}\n{}\nrojorhi {}.{}.{}\n{}{}\n",
            kMagic,
            kFormatVersion,
            ROJORHI_VERSION_MAJOR,
            ROJORHI_VERSION_MINOR,
            ROJORHI_VERSION_PATCH,
            kLibrary,
            libraryBytes
        );
    }

    std::expected<std::span<const std::byte>, std::string_view> libraryOf(std::span<const std::byte> blob)
    {
        const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
        size_t at = 0;
        if (nextLine(text, at) != kMagic)
        {
            return std::unexpected("was not written by the D3D12 backend");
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
        constexpr std::string_view kMiscounted = "has a library line that does not count the bytes after it";
        const std::optional<std::string_view> line = nextLine(text, at);
        if (!line || !line->starts_with(kLibrary))
        {
            return std::unexpected(kMiscounted);
        }
        const std::string_view count = line->substr(kLibrary.size());
        uint64_t size = 0;
        const auto [last, error] = std::from_chars(count.data(), count.data() + count.size(), size);
        if (count.empty() || error != std::errc() || last != count.data() + count.size() || size != blob.size() - at)
        {
            return std::unexpected(kMiscounted);
        }
        return blob.subspan(at);
    }
} // namespace rojoRHI::d3d12
