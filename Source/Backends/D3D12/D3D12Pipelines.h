//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Pipelines.h
/// @brief Declares D3D12 pipeline payloads and state streams, the pipeline cache and keys, root and command signatures, shader libraries and kernels.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Pipelines.h"
#include "Core/Records.h"
#include "D3D12Common.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI::d3d12 {
    enum class PipelineKind : uint8_t
    {
        Graphics,
        Mesh,
        Compute,
    };

    // Everything recording reads to bind the pipeline, so a bind reads this payload through `HandlePool::native` and
    // never the record. Fixed while the pipeline lives.
    struct PipelineState
    {
        ID3D12PipelineState* pso = nullptr; // One reference owned.
        PipelineKind kind = PipelineKind::Graphics;
        D3D_PRIMITIVE_TOPOLOGY listTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED; // Undefined for a mesh or compute pipeline.
        bool depthBias = false;                                                 // The list's recorded bias applies.
        bool readsStencilReference = false;
        bool readsBlendFactor = false;
    };

    D3D12_BLEND colorBlend(BlendFactor factor);

    // An alpha slot takes no colour factor: a colour factor becomes its alpha form, and a constant reads the blend
    // factor's alpha.
    D3D12_BLEND alphaBlend(BlendFactor factor);

    D3D12_BLEND_OP blendOp(BlendOp op);

    UINT8 writeMask(ColorWriteMask mask);

    D3D12_CULL_MODE cullMode(CullMode cull);

    D3D12_FILL_MODE fillMode(FillMode fill);

    D3D12_COMPARISON_FUNC comparisonFunc(CompareOp compare);

    D3D12_STENCIL_OP stencilOp(StencilOp op);

    D3D12_PRIMITIVE_TOPOLOGY_TYPE topologyType(PrimitiveClass primitive);

    D3D_PRIMITIVE_TOPOLOGY listTopology(PrimitiveClass primitive);

    // Independent blending on, alpha to coverage off; a render target past the last colour keeps the default state.
    D3D12_BLEND_DESC blendDesc(std::span<const ColorTarget> colors);

    // Its bias fields are zero: a pipeline with `depthBias` takes the bias from the command list. Lines are aliased and
    // the sample count is not forced.
    D3D12_RASTERIZER_DESC2 rasterizerDesc(const RasterState& raster);

    // Both faces share the masks; no depth bounds test.
    D3D12_DEPTH_STENCIL_DESC2 depthStencilDesc(const DepthStencilState& state);

    D3D12_RT_FORMAT_ARRAY renderTargetFormats(std::span<const ColorTarget> colors);

    struct PipelineShaders
    {
        D3D12_SHADER_BYTECODE vertex = {};
        D3D12_SHADER_BYTECODE task = {}; // Streamed as the amplification shader.
        D3D12_SHADER_BYTECODE mesh = {};
        D3D12_SHADER_BYTECODE fragment = {}; // Streamed as the pixel shader.
        D3D12_SHADER_BYTECODE compute = {};
    };

    // Laid out as the runtime reads it: each subobject starts at a multiple of the pointer size with its
    // `D3D12_PIPELINE_STATE_SUBOBJECT_TYPE`, and its value follows at the value's own alignment. The pointers it holds
    // (the root signature, each stage's bytecode) must outlive the creation that reads it.
    class PipelineStream
    {
      public:
        // More subobjects than a graphics pipeline streams is an internal error.
        template<class Value> void add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const Value& value)
        {
            std::memcpy(place(type, alignof(Value), sizeof(Value)), &value, sizeof(Value));
        }

        template<class Value> std::optional<Value> find(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type) const
        {
            const std::byte* bytes = locate(type);
            if (bytes == nullptr)
            {
                return std::nullopt;
            }
            Value value{};
            std::memcpy(&value, bytes, sizeof(Value));
            return value;
        }

        bool has(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type) const;

        // Points into this stream.
        D3D12_PIPELINE_STATE_STREAM_DESC desc() const;

      private:
        struct Placed
        {
            D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE;
            size_t offset = 0;
        };

        static constexpr size_t kWords = 128; // In 8-byte words.
        static constexpr size_t kMaxSubobjects = 16;

        std::byte* place(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, size_t alignment, size_t size);

        const std::byte* locate(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type) const;

        std::array<uint64_t, kWords> m_words = {}; // Zero where no subobject writes.
        size_t m_size = 0;                         // In bytes, a multiple of 8.
        std::array<Placed, kMaxSubobjects> m_placed = {};
        size_t m_count = 0;
    };

    // The root signature; VS and an empty input layout, or AS (with a task entry) and MS; PS with a fragment entry;
    // then the blend, sample mask, rasterizer, depth-stencil, topology type, render target formats, depth-stencil
    // format, sample description and flags, DYNAMIC_DEPTH_BIAS with `raster.depthBias`. A mesh pipeline's topology type
    // is the output topology its mesh entry's DXIL declares, and none when this backend reads none there.
    PipelineStream graphicsStream(ID3D12RootSignature* root, const GraphicsPipelineDesc& desc, const PipelineShaders& shaders);

    PipelineStream computeStream(ID3D12RootSignature* root, D3D12_SHADER_BYTECODE bytecode);

    // `context` is unused; a null payload is skipped.
    void retirePipeline(void* context, core::PipelineRecord& record);
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    struct StageDxil
    {
        std::span<const std::byte> vertex; // Empty for a mesh pipeline.
        std::span<const std::byte> task;
        std::span<const std::byte> mesh; // Empty for a vertex pipeline.
        std::span<const std::byte> fragment;
    };

    // 128-bit FNV-1a: offset basis 0x6c62272e07bb014262b821756295c58d, prime 2^88 + 0x13b; the high 64 bits first.
    std::array<uint64_t, 2> pipelineKey(std::span<const std::byte> canonical);

    // 32 lowercase hexadecimal digits, the high 64 bits first.
    std::wstring keyName(std::array<uint64_t, 2> key);

    // The kind, then each field of `desc` that reaches the pipeline state stream, in declaration order, as fixed-width
    // little-endian values. A present stage is its entry name and DXIL digest. The class is written for a vertex
    // pipeline only: a mesh pipeline's topology follows from its mesh entry, whose digest is in the key. The label is
    // not part of the key.
    std::vector<std::byte> canonicalKey(const GraphicsPipelineDesc& desc, const StageDxil& dxil);

    std::vector<std::byte> canonicalKey(const ComputePipelineDesc& desc, std::span<const std::byte> dxil);

    // The lines `rojorhi.d3d12.pipelinecache`, `version 1`, `rojorhi <major>.<minor>.<patch>` and `library
    // <libraryBytes>`, each ended by one line feed; the library's bytes follow it.
    std::string blobHeader(size_t libraryBytes);

    // The reason is a phrase that completes "the pipeline cache blob ...".
    std::expected<std::span<const std::byte>, std::string_view> libraryOf(std::span<const std::byte> blob);
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    class PipelineStream;

    // An `ID3D12PipelineLibrary1` made at device creation from the library bytes of the caller's blob, which the device
    // copies and keeps for its life because the library reads them in place, or an empty library. A device whose
    // runtime refuses even an empty library has none, and every creation is a miss. The mutex is a leaf: held only
    // around the library's calls, never while a pool lock is held, and never while recording.
    class PipelineCache
    {
      public:
        PipelineCache() = default;
        PipelineCache(const PipelineCache&) = delete;
        PipelineCache& operator=(const PipelineCache&) = delete;

        // An empty blob makes an empty library and reports nothing. A blob `libraryOf` refuses, or library bytes
        // `CreatePipelineLibrary` refuses (another adapter or driver, or bytes that are no library), is one warning and
        // leaves an empty library. A runtime that refuses an empty library leaves none; that is one warning too.
        void open(DeviceImpl& impl, std::span<const std::byte> blob);

        // The caller owns the returned reference; `hit` is set when the library served it. A name another creation
        // stored first stays as stored; any other refused store is one warning and an uncached pipeline. Free-threaded:
        // the creation runs outside the cache's lock, so creations compile side by side.
        Result<ID3D12PipelineState*> create(DeviceImpl& impl, const PipelineStream& stream, const std::wstring& name, std::string_view label, bool& hit);

        // Serialized under the cache's lock; without a library, the header alone with `library 0`.
        Result<std::vector<std::byte>> data(DeviceImpl& impl);

        // Only once every pipeline of the device has retired.
        void release();

      private:
        std::vector<std::byte> m_bytes; // `m_library` reads these bytes in place.
        Com<ID3D12PipelineLibrary1> m_library;
        std::mutex m_mutex;
    };
} // namespace rojoRHI::d3d12

namespace rojoRHI {
    struct DeviceImpl;
}

namespace rojoRHI::d3d12 {
    // Created once with the device and fixed for its life.
    class RootSignatures
    {
      public:
        Result<void> create(DeviceImpl& impl);

        // Graphics and compute pipelines share it: the root SRV and the draw-record constant.
        ID3D12RootSignature* global() const;

        ID3D12RootSignature* kernel() const;

        ID3D12CommandSignature* draw() const;

        ID3D12CommandSignature* drawIndexed() const;

        ID3D12CommandSignature* mesh() const;

        ID3D12CommandSignature* dispatch() const;

        // Kept for the device's life.
        std::span<const std::byte> serializedGlobal() const;

      private:
        Com<ID3D12RootSignature> m_global;
        Com<ID3D12RootSignature> m_kernel;
        Com<ID3D12CommandSignature> m_draw;
        Com<ID3D12CommandSignature> m_drawIndexed;
        Com<ID3D12CommandSignature> m_mesh;
        Com<ID3D12CommandSignature> m_dispatch;
        std::vector<std::byte> m_serializedGlobal;
    };
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    inline constexpr std::string_view kLibraryMagic = "rojorhi.d3d12.shaderlibrary";

    // An entry's `code` is its DXIL container.
    using LibraryEntry = core::LibraryEntry;
    using LibraryHeader = core::LibraryHeader;

    // `core::parseShaderLibrary` with the D3D12 form: the magic `kLibraryMagic`, an optional `drawid` line, an optional
    // `float16` line after it, optional `colorreads` lines after every other header line, the `dxil` payload line, and
    // each entry's slice checked to start `DXBC` and nothing more.
    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob);

    enum class MeshTopology : uint8_t
    {
        Unknown, // The container declares none this reader recognises.
        Line,
        Triangle,
    };

    // Read from the runtime information of the `PSV0` part: the shader kind at byte 24 must be mesh (13) and the
    // topology at byte 27 line (1) or triangle (2). A container without that part, too short, out of bounds, or of
    // another stage is `Unknown`.
    MeshTopology meshOutputTopology(std::span<const std::byte> dxil);

    // One copy of the DXIL region.
    struct LibraryPayload
    {
        std::vector<std::byte> dxil;                   // In entry order.
        std::vector<std::pair<size_t, size_t>> ranges; // `ranges[i]` is the offset and size of `record.entries[i]` in `dxil`.

        std::span<const std::byte> bytecode(size_t entry) const;
    };

    // `context` is unused.
    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record);
} // namespace rojoRHI::d3d12

namespace rojoRHI::d3d12 {
    // The fill kernel's `numthreads`.
    inline constexpr uint32_t kFillGroupThreads = 64;

    // 2 GiB: the kernel addresses its words by 32-bit byte offsets from the root UAV at the window's start.
    inline constexpr uint64_t kFillWindowBytes = uint64_t{ 1 } << 31;

    // Laid out as `Kernels/Fill.hlsl` reads them at b0.
    struct FillConstants
    {
        uint32_t pattern = 0;   // Its bytes in little-endian order.
        uint32_t wordCount = 0; // At most 2^29.
    };
    static_assert(sizeof(FillConstants) == 8, "FillConstants must be the two root constants of the kernel root signature");

    // At most D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION. The kernel computes the same count, and its threads
    // stride over the words past the grid.
    uint32_t fillGroups(uint64_t words);

    // Created once with the device on the kernel root signature and fixed for its life.
    class Kernels
    {
      public:
        Result<void> create(ID3D12Device12& device, ID3D12RootSignature& kernelRoot);

        void release();

        ID3D12PipelineState* fill() const;

      private:
        Com<ID3D12PipelineState> m_fill;
    };
} // namespace rojoRHI::d3d12
