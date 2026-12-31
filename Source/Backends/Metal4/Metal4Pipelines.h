//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Pipelines.h
/// @brief Declares the Metal 4 pipeline payload and conversions, the depth-stencil cache, the pipeline cache, the shader library container and the kernels.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Counters.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Metal4Recording.h"

#include <Metal/Metal.hpp>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rojoRHI::metal4 {
    // Everything recording reads to bind it, so a bind reads the payload through `HandlePool::native` and never the
    // record.
    struct PipelineState
    {
        core::PipelineKind kind = core::PipelineKind::Graphics;
        bool mesh = false;
        // As `core::PipelineRecord::readsDrawId`: a draw under a pipeline that reads none writes no record to the table.
        bool readsDrawId = true;
        // An entry uses one of `buffer(0)` to `buffer(3)`: a draw under a pipeline that uses none binds no table.
        bool usesTable = true;
        MTL::RenderPipelineState* render = nullptr;          // +1; null for compute.
        MTL::ComputePipelineState* compute = nullptr;        // +1; null for graphics.
        MTL::DepthStencilState* depthStencil = nullptr;      // Shared through the device cache, not owned; null when nothing is tested.
        MTL::DepthStencilState* boundDepthStencil = nullptr; // Or, when `depthStencil` is null, the device's untested state.
        MTL::CullMode cull = MTL::CullModeNone;
        MTL::Winding winding = MTL::WindingCounterClockwise;
        bool setsWinding = false; // The pipeline draws no points, and it culls, tests stencil or has a fragment entry.
        MTL::TriangleFillMode fill = MTL::TriangleFillModeFill;
        MTL::DepthClipMode depthClip = MTL::DepthClipModeClip;    // False clamps.
        bool depthBias = false;                                   // The recorded bias applies.
        MTL::PrimitiveType listType = MTL::PrimitiveTypeTriangle; // The topology a bind resets to.
        MTL::Size objectThreads = MTL::Size(0, 0, 0);
        MTL::Size meshThreads = MTL::Size(0, 0, 0);
        MTL::Size computeThreads = MTL::Size(0, 0, 0);

        // The depth-stencil state belongs to the cache.
        void release();
    };

    MTL::BlendFactor blendFactor(BlendFactor factor);

    MTL::BlendOperation blendOperation(BlendOp op);

    MTL::ColorWriteMask colorWriteMask(ColorWriteMask mask);

    MTL::CompareFunction compareFunction(CompareOp compare);

    MTL::StencilOperation stencilOperation(StencilOp op);

    MTL::CullMode cullMode(CullMode cull);

    MTL::Winding winding(FrontFace face);

    MTL::TriangleFillMode triangleFillMode(FillMode fill);

    MTL::PrimitiveTopologyClass topologyClass(PrimitiveClass primitive);

    MTL::PrimitiveType listType(PrimitiveClass primitive);

    MTL::PrimitiveType primitiveType(PrimitiveTopology topology);

    MTL::IndexType indexType(IndexType type);

    void describeColors(MTL4::RenderPipelineColorAttachmentDescriptorArray* attachments, std::span<const ColorTarget> colors);

    bool testsDepthOrStencil(const DepthStencilState& state);

    // Returns the warning message when `width` lies outside `[minWaveSize, maxWaveSize]`, or an empty string inside.
    std::string waveSizeWarning(uint64_t width, uint32_t minWaveSize, uint32_t maxWaveSize, std::string_view label);

    // One object per distinct state, so a bind can compare pointers. Free-threaded: creation takes its own mutex.
    class DepthStencilCache
    {
      public:
        DepthStencilCache() = default;
        DepthStencilCache(const DepthStencilCache&) = delete;
        DepthStencilCache& operator=(const DepthStencilCache&) = delete;

        // The untested state equals Metal's default. The caller holds an autorelease pool.
        Result<void> create(MTL::Device* device, core::DeviceCounts& counts);

        MTL::DepthStencilState* untested() const
        {
            return m_untested;
        }

        // Null for a state that tests neither depth nor stencil (Metal's default); null for one that tests something
        // means Metal made no object. The caller holds an autorelease pool.
        MTL::DepthStencilState* get(MTL::Device* device, const DepthStencilState& state, core::DeviceCounts& counts);

        size_t size();

        // Device teardown calls it inside a pool, after every pipeline retired.
        void release(core::DeviceCounts& counts);

      private:
        std::mutex m_mutex;                                             // Guards `m_states`.
        std::unordered_map<uint64_t, MTL::DepthStencilState*> m_states; // By the packed fields Metal receives; each +1.
        MTL::DepthStencilState* m_untested = nullptr;                   // +1; null before `create`.
    };

    // Runs under the pipeline pool's lock.
    void retirePipeline(void* context, core::PipelineRecord& record);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    // Each line ends with one line feed. The caller holds an autorelease pool.
    std::vector<std::byte> writeBlob(MTL::Device* device, std::span<const std::vector<std::byte>> archives);

    // The reason completes the phrase "the blob ...". The caller holds an autorelease pool.
    std::expected<std::vector<std::span<const std::byte>>, std::string_view> archivesOf(std::span<const std::byte> blob, MTL::Device* device);

    // Read with `confstr(_CS_DARWIN_USER_TEMP_DIR)` rather than from the environment; empty when the system reports
    // none.
    std::filesystem::path temporaryDirectory();

    // Removes only unlocked files at least a minute old, since a younger one's maker may not have locked it yet. A
    // failure is one warning and never more.
    void removeAbandonedFiles();

    // Held open with `flock(LOCK_SH)` for the object's lifetime so that `removeAbandonedFiles` in any process keeps it;
    // removed, then closed, on destruction or `remove`.
    class TemporaryFile
    {
      public:
        static Result<TemporaryFile> create();

        TemporaryFile(TemporaryFile&& other) noexcept;
        TemporaryFile& operator=(TemporaryFile&& other) = delete;
        TemporaryFile(const TemporaryFile&) = delete;
        TemporaryFile& operator=(const TemporaryFile&) = delete;

        ~TemporaryFile();

        const std::filesystem::path& path() const;

        // Autoreleased; the caller holds a pool.
        NS::URL* url() const;

        Result<void> write(std::span<const std::byte> bytes) const;

        Result<std::vector<std::byte>> read() const;

        void remove();

      private:
        TemporaryFile(std::filesystem::path path, int descriptor);

        std::filesystem::path m_path; // Empty once removed or moved from.
        int m_descriptor = -1;        // Holds the file's shared lock; -1 once removed or moved from.
    };

    // The serializer is set on the compiler descriptor before the compiler is made; the archives are loaded after. The
    // blob only grows: flushing empties the serializer, so a pipeline created again after a harvest is serialized
    // again, into a later archive. Each loaded archive costs one `access` and up to one look-up for each native creation tried.
    class PipelineCache
    {
      public:
        PipelineCache() = default;
        PipelineCache(const PipelineCache&) = delete;
        PipelineCache& operator=(const PipelineCache&) = delete;

        // Without `record` (`DeviceDesc::pipelineCacheData` cleared) there is no serializer: `serializer` returns null
        // and `data` an empty blob, while `load` and the look-ups work as with one.
        Result<void> create(MTL::Device* device, bool record);

        MTL4::PipelineDataSetSerializer* serializer() const;

        // A blob written for another device, OS or RojoRHI version, or with an archive Metal refuses, is one warning
        // and leaves the cache without an archive. The caller holds an autorelease pool; nothing compiles on the device
        // yet.
        void load(MTL::Device* device, std::span<const std::byte> blob);

        // The compiler reopens an archive's file at each look-up and aborts when it is gone, so each call first checks
        // that every file is still readable; once one is not, it warns once and returns null from then on.
        const MTL4::CompilerTaskOptions* options();

        // Called only after `options` returned task options for the same creation. Returns +1, or null on a miss. The
        // caller holds an autorelease pool.
        MTL::RenderPipelineState* find(const MTL4::PipelineDescriptor* descriptor) const;

        MTL::ComputePipelineState* find(const MTL4::ComputePipelineDescriptor* descriptor) const;

        // Held shared while the compiler makes a pipeline: Metal's serializer crashes when it is flushed while a
        // compilation records into it.
        [[nodiscard]] std::shared_lock<std::shared_mutex> compiling();

        // Serializing empties the serializer, so the cache keeps each archive it wrote and the blob holds them all, the
        // new one last. Waits for the compilations in flight, which the blob then covers; one that starts meanwhile
        // waits for it.
        Result<std::vector<std::byte>> data(MTL::Device* device);

        // The caller holds an autorelease pool.
        void release();

      private:
        // The caller holds an autorelease pool.
        static Result<MTL4::Archive*> open(MTL::Device* device, std::span<const std::byte> archive, std::vector<TemporaryFile>& files);

        MTL4::PipelineDataSetSerializer* m_serializer = nullptr; // +1.
        std::vector<MTL4::Archive*> m_archives;                  // +1 each.
        std::atomic<bool> m_lost = false;                        // Once set, `options` returns null.
        std::vector<TemporaryFile> m_files;                      // Removed after the archives.
        MTL4::CompilerTaskOptions* m_options = nullptr;          // +1, or null without an archive.
        std::vector<std::vector<std::byte>> m_written;
        // A flushed archive whose read failed: the serializer no longer holds it, so the next `data` reads it again first.
        std::optional<TemporaryFile> m_unread;
        // Held by `data` exclusively, guarding `m_written` and `m_unread`, and shared by `compiling`'s holders.
        std::shared_mutex m_mutex;
    };
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    inline constexpr std::string_view kLibraryMagic = "rojorhi.metal4.shaderlibrary";

    struct LibraryEntry
    {
        std::string name;
        core::ShaderStage stage;
        std::array<uint32_t, 3> size = {}; // Zero for vertex and fragment.
        bool noPosition = false;           // As `core::ShaderEntryRecord::noPosition`, from the `noposition` lines.
        uint32_t colorReads = 0;           // As `core::ShaderEntryRecord::colorReads`, from the `colorreads` lines.
    };

    struct LibraryHeader
    {
        uint32_t abi = 0;
        std::vector<LibraryEntry> entries;
        std::span<const std::byte> metallib; // A view into the parsed blob.
    };

    // Another ABI stamp is `ShaderAbiMismatch`, reported before any entry line is read; any other bad blob is
    // `DriverFailure`. No Metal object is touched, and the bytes after the `metallib` line are never read as text.
    Result<LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob);

    struct LibraryPayload
    {
        MTL::Library* library = nullptr;            // +1.
        std::vector<std::array<uint32_t, 3>> sizes; // `sizes[i]` is the threadgroup size of `record.entries[i]`.
        std::vector<uint8_t> reserved;              // `reserved[i]` is the reserved buffers `record.entries[i]` uses.

        void release();
    };

    // The reserved buffers `buffer(0)` to `buffer(3)`, one bit each; a vertex, task or mesh entry reads the
    // draw's record through the last.
    inline constexpr NS::UInteger kReservedBuffers = 4;
    inline constexpr uint8_t kAllReserved = (1u << kReservedBuffers) - 1;
    inline constexpr uint8_t kDrawRecordBit = 1u << 3;

    // The reserved buffers an entry's function uses, from its reflection (chapter 05 part 4, chapter 07 part 2): bit `i` is
    // the `isUsed` of the buffer binding at index `i`, found by type and index, and clear where the reflection holds no
    // such binding. A library with no reflection gives null, and every bit is set.
    uint8_t reservedBuffers(MTL::FunctionReflection* reflection);

    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record);
} // namespace rojoRHI::metal4

namespace rojoRHI::metal4 {
    constexpr uint32_t kFillGroupThreads = 64;

    // A longer fill takes several dispatches.
    constexpr uint64_t kFillDispatchWords = uint64_t{ 1 } << 31;

    // Matches the layout the fill kernel reads from `buffer(0)`.
    struct FillParams
    {
        uint32_t pattern; // Its bytes in little-endian order.
        uint32_t words;
    };
    // The fill kernel declares the same struct in Metal4Fill.metal; the two must keep this size and member order.
    static_assert(sizeof(FillParams) == 8);

    // Multisample textures have no storage usage (VU-rojo-texture-0008).
    enum class ClearKernel : uint8_t
    {
        Tex1D,
        Tex1DArray,
        Tex2D,
        Tex2DArray,
        Tex3D,
        Cube,
        CubeArray,
    };

    constexpr size_t kClearKernelCount = 7;

    // Threadgroups are `kClearGroupEdge` by `kClearGroupEdge` by 1 threads.
    constexpr uint32_t kClearGroupEdge = 8;

    // One dispatch covers one mip of the range.
    struct ClearParams
    {
        // Red to alpha, as the bits of four floats, which a storage format converts as a shader write does, or of four
        // unsigned integers, which the unsigned kernels write unchanged.
        uint32_t color[4];
        uint32_t baseLayer; // Counting faces for cube types; 0 for a 3D texture.
        uint32_t mip;
        uint32_t width;
        uint32_t height;      // 1 for 1D types.
        uint32_t layers;      // Or the mip's depth for a 3D texture.
        uint32_t reserved[3]; // Pads to the size of the Metal counterpart, whose `uint4` aligns it to 16 bytes.
    };
    // The clear kernels declare the same struct in Metal4Clear.metal; the two must keep this size and member order.
    static_assert(sizeof(ClearParams) == 48);

    constexpr uint32_t kDrawGroupThreads = 64;

    // Every address is a GPU address, read by the compute kernels and in-pass vertex setup functions. A command binds
    // its own record, so it binds its buffers itself, and the parameters carry each reserved binding's address.
    struct DrawParams
    {
        // The address of the indirect command buffer's `MTL::ResourceID`, read as a `device` struct holding a
        // `command_buffer`; 0 for the writer paths.
        uint64_t icb;
        uint64_t records; // The first `DrawIndirectArgs` or `DrawIndexedIndirectArgs` record.
        uint64_t count;   // 0 means `maxCount`.
        uint64_t output;  // The execution range the encode paths write, or the native record(s) the writer paths write.
        uint64_t indices; // 0 unless indexed.
        uint64_t root;    // The root recorded with the draw; 0 for none.
        uint64_t views;
        uint64_t samplers;
        uint32_t maxCount;
        uint32_t primitive;   // An `MTL::PrimitiveType` value.
        uint32_t indexType;   // An `MTL::IndexType` value.
        uint32_t reserved[5]; // Pads the struct to 96 bytes, where the indirect command buffer's resource ID follows.
    };
    // The draw kernels and setup functions declare the same struct in Metal4DrawIndirect.metal; keep size and offsets.
    static_assert(sizeof(DrawParams) == 96);
    static_assert(offsetof(DrawParams, records) == 8);
    static_assert(offsetof(DrawParams, count) == 16);
    static_assert(offsetof(DrawParams, output) == 24);
    static_assert(offsetof(DrawParams, indices) == 32);
    static_assert(offsetof(DrawParams, root) == 40);
    static_assert(offsetof(DrawParams, views) == 48);
    static_assert(offsetof(DrawParams, samplers) == 56);
    static_assert(offsetof(DrawParams, maxCount) == 64);
    static_assert(offsetof(DrawParams, primitive) == 68);
    static_assert(offsetof(DrawParams, indexType) == 72);
    // The writer paths write the native records Metal's indirect draws read.
    static_assert(sizeof(MTL::DrawPrimitivesIndirectArguments) == 16);
    static_assert(sizeof(MTL::DrawIndexedPrimitivesIndirectArguments) == 20);
    static_assert(sizeof(MTL::DispatchThreadgroupsIndirectArguments) == 12);

    // Every address is a GPU address, read by the compute kernels and in-pass vertex setup functions. Nothing reaches
    // a mesh command from the render encoder's table, so it binds its buffers itself, and the parameters carry each
    // reserved binding's address.
    struct MeshParams
    {
        // The address of the indirect command buffer's `MTL::ResourceID`; 0 for the writer paths.
        uint64_t icb;
        uint64_t records; // The first `DrawMeshTasksIndirectArgs` record.
        uint64_t count;   // 0 means `maxCount`.
        uint64_t output;  // The execution range the encode paths write, or the native record(s) the writer paths write.
        uint64_t root;    // The root recorded with the draw; 0 for none.
        uint64_t views;
        uint64_t samplers;
        uint32_t maxCount;
        uint32_t objectThreads[3]; // Zero without a task entry.
        uint32_t meshThreads[3];
        uint32_t reserved[3]; // Pads the struct to 96 bytes, where the indirect command buffer's ID or the native record follows.
    };
    // The mesh kernels and setup functions declare the same struct in Metal4DrawIndirect.metal; keep size and offsets.
    static_assert(sizeof(MeshParams) == 96);
    static_assert(offsetof(MeshParams, root) == 32);
    static_assert(offsetof(MeshParams, views) == 40);
    static_assert(offsetof(MeshParams, samplers) == 48);
    static_assert(offsetof(MeshParams, maxCount) == 56);
    static_assert(offsetof(MeshParams, objectThreads) == 60);
    static_assert(offsetof(MeshParams, meshThreads) == 72);

    // `DrawParams`, then either the indirect command buffer's resource ID and the execution range, or the native
    // record(s). A run of writers reads its draws' parameters this far apart (`kDrawStride` in Metal4DrawIndirect.metal).
    constexpr uint64_t kDrawReservation = 128;

    // Laid out as `kDrawReservation` is, with `MeshParams` first (`kMeshStride` in Metal4DrawIndirect.metal).
    constexpr uint64_t kMeshReservation = 128;
    static_assert(kDrawReservation == 128 && kMeshReservation == 128, "must match kDrawStride/kMeshStride in Metal4DrawIndirect.metal");

    // The indirect command buffer's resource ID or the writer's native record.
    constexpr uint64_t kMeshOutputOffset = sizeof(MeshParams);

    constexpr uint64_t kMeshRangeOffset = kMeshOutputOffset + 16;

    ClearKernel clearKernelOf(MTL::TextureType type);

    // Loaded once per device, with a pipeline per kernel made at device creation. Each pointer is one retained
    // reference. Neither the objects nor the calls that make them are counted: they are the device's own.
    struct Kernels
    {
        MTL::Library* library = nullptr; // Labelled `rojorhi.kernels`.
        MTL::ComputePipelineState* fill = nullptr;
        // One pipeline per `ClearKernel`, writing `float` texels.
        std::array<MTL::ComputePipelineState*, kClearKernelCount> clear = {};
        // One pipeline per `ClearKernel`, writing `uint` texels, for the unsigned-integer formats.
        std::array<MTL::ComputePipelineState*, kClearKernelCount> clearUint = {};
        // Each command binds the reserved buffers on the vertex and fragment stages.
        MTL::ComputePipelineState* encodeDraw = nullptr;
        MTL::ComputePipelineState* encodeIndexed = nullptr;
        MTL::ComputePipelineState* writeDraw = nullptr;
        MTL::ComputePipelineState* writeIndexed = nullptr;
        // Each command binds the reserved buffers on the object, mesh and fragment stages.
        MTL::ComputePipelineState* encodeMesh = nullptr;
        MTL::ComputePipelineState* writeMesh = nullptr;
        // Rasterization-off vertex pipelines that encode or write a pass's later counted draws inside the pass.
        MTL::RenderPipelineState* setupEncodeDraw = nullptr;
        MTL::RenderPipelineState* setupEncodeIndexed = nullptr;
        MTL::RenderPipelineState* setupWriteDraw = nullptr;
        MTL::RenderPipelineState* setupWriteIndexed = nullptr;
        MTL::RenderPipelineState* setupEncodeMesh = nullptr;
        MTL::RenderPipelineState* setupWriteMesh = nullptr;

        // The caller holds an autorelease pool and releases what exists on failure.
        Result<void> create(MTL::Device* device, MTL4::Compiler* compiler);

        // Pipelines before the library. The caller holds an autorelease pool and no queue holds work that uses them.
        void release();
    };

    uint32_t fillDispatchCount(uint64_t words);

    // The caller then binds the kernel's arguments in `state.kernelTable` and calls `dispatchKernel`.
    void bindKernel(core::CommandListCore& list, const ListState& state, Encoders& encoders, const MTL::ComputePipelineState* pipeline);

    // Then sets the list's own table again. The encoder takes the kernel table's bindings as they stand at the
    // dispatch, so the next kernel may rebind them.
    void dispatchKernel(core::CommandListCore& list, const ListState& state, MTL4::ComputeCommandEncoder* encoder, MTL::Size groups, MTL::Size threads);

    // For an encoder that runs only kernels, such as the one a render pass opens ahead of its render encoder for its
    // counted draws. It never takes the list's table, so the kernel table stays bound from its first kernel to its end.
    void bindKernelBatch(core::CommandListCore& list, const ListState& state, Encoders& encoders, const MTL::ComputePipelineState* pipeline);

    // The kernel table stays bound for the next kernel of the batch.
    void dispatchKernelBatch(core::CommandListCore& list, const ListState& state, MTL4::ComputeCommandEncoder* encoder, MTL::Size groups, MTL::Size threads);

    // Thread `i` reads the parameters at `run.params` plus `i` times `run.stride`.
    void dispatchKernelRun(core::CommandListCore& list, Encoders& encoders, const KernelRun& run);
} // namespace rojoRHI::metal4
