//----------------------------------------------------------------------------------------------------------------------
/// @file RojoRHI.slang
/// @brief The RojoRHI shader module: the reserved bindings and the entries every shader imports.
//----------------------------------------------------------------------------------------------------------------------

// Lowerings, as emitted by the pinned Slang (v2026.14.1); SPIR-V is both SPIR-V lowerings, heap and sets, unless named:
//
//   root<T>()      Metal   a raw `const device` buffer at `[[buffer(0)]]`, read at offset 0 (Slang emits `device`;
//                          the build restores the `const`, Tools/metal_readonly_buffers.py); the push-constant
//                          declaration exists only under the SPIR-V target macros, so Metal takes no index for it
//                  SPIR-V  `PushConstant` block holding the root `Addr`, converted with `OpConvertUToPtr` to a
//                          `PhysicalStorageBuffer` pointer to T
//                  HLSL    `ByteAddressBuffer gRootBytes : register(t0)`, bound as a root SRV
//   load / store   Metal   `device` pointer from (hi << 32) | lo, plus `index * sizeof(T)`
//                  SPIR-V  the same address as a `PhysicalStorageBuffer` pointer
//                  HLSL    `ByteAddressBuffer` from `ResourceDescriptorHeap[base.x]` for load and `RWByteAddressBuffer`
//                          from `ResourceDescriptorHeap[NonUniformResourceIndex(base.x + 1)]` for store, at byte offset
//                          `base.y + index * sizeof(T)`: the D3D12 `Addr` is (heap index, byte offset). `LoadAligned`
//                          and `StoreAligned` make a 2- or 4-component vector `T`, or a struct member of that kind at
//                          an offset that is a multiple of its size, one `Load2`/`Load4` or `Store2`/`Store4`, where
//                          plain `Load<T>` splits it into 4-byte scalars; any other member stays 4-byte scalars. D3D12
//                          raw access needs only 4-byte alignment
//   atomicAdd      Metal   `atomic_fetch_add_explicit` on an `atomic_uint device*`, `memory_order_relaxed`
//                  SPIR-V  `OpAtomicIAdd` on a `PhysicalStorageBuffer` uint pointer, Device scope, relaxed semantics
//                  HLSL    `RWByteAddressBuffer.InterlockedAdd` at `base.y + index * 4`, the final raw-UAV
//                          index marked `NonUniformResourceIndex(base.x + 1)` as for store
//   nonUniform     Metal   returns its argument
//                  HLSL    `NonUniformResourceIndex` on the heap index
//                  SPIR-V  `NonUniformResourceIndex`, which Slang decorates `NonUniform` only where the index
//                          reaches a descriptor; an index used for a pointer carries no decoration, and the
//                          marker on the index does not survive `DescriptorHandle`, so every SPIR-V heap texture,
//                          storage-texture and sampler fetch wraps its handle in `nonuniform(...)` instead
//                          (`OpCapability ShaderNonUniform`, correct for a uniform index too)
//   (D3D12 note)   the emitted HLSL has `NonUniformResourceIndex(...)` in the return of the helper behind
//                  `nonUniform(uint)` and around every store's `base.x + 1`; the other heap indexing sites (`load`,
//                  texture and sampler) are a plain `ResourceDescriptorHeap[...]` or `SamplerDescriptorHeap[...]`. DXC
//                  keeps the qualifier through that function return and the `uint2` pack and unpack (load, texture,
//                  sampler) and drops it through the addition, which is why the store marks its index. The project's
//                  Windows build checks the DXIL handle flag of each fetch kind
//   texture*,      Metal   `((device T*)gViewIds)[view]`, T the MSL texture type, from the ID table at
//   rwTexture*,            `[[buffer(1)]]`; written as `__intrinsic_asm` because Slang's `Load<Texture>` emits an
//   wTexture*              `as_type` from `ulong` that the Metal compiler rejects
//                  HLSL    `ResourceDescriptorHeap[view]`
//                  SPIR-V  heap: the slot's `DescriptorHandle`, which `-capability spvDescriptorHeapEXT` lowers to the
//                          resource and sampler heaps, with no descriptor set or binding. Sets: the arrays of one
//                          descriptor set, declared at the end of this file
//                  write-only: `wTexture*` returns Slang's write-only `WTexture*`, which has `Store` and no
//                          read: an `access::write` texture on Metal, the `RWTexture*` of the same shape on HLSL,
//                          and on SPIR-V a storage image of `Unknown` format written with `OpImageWrite`, needing
//                          only `StorageImageWriteWithoutFormat` (Slang emits no `NonReadable` decoration)
//   sampler,       Metal   the same read from the sampler ID table at `[[buffer(2)]]`
//   comparisonSampler HLSL `SamplerDescriptorHeap[index]`; SPIR-V as for textures
//   VertexIds      the vertex entry point's parameter, its fields internal to the module (a consumer's entry
//                  point still compiles taking it). Metal: `SV_VertexID`, `SV_InstanceID`,
//                  `SV_StartVertexLocation` and `SV_StartInstanceLocation`, emitted as `[[vertex_id]]`,
//                  `[[instance_id]]`, `[[base_vertex]]` and `[[base_instance]]` entry parameters. SPIR-V:
//                  `SV_VulkanVertexID`, `SV_VulkanInstanceID`, `SV_StartVertexLocation` and
//                  `SV_StartInstanceLocation`, the raw `VertexIndex`, `InstanceIndex`, `BaseVertex` and
//                  `BaseInstance` (Slang's plain `SV_VertexID` and `SV_InstanceID` already subtract the bases
//                  there). HLSL: `SV_VertexID` and `SV_InstanceID` only, which exclude the bases, since
//                  `SV_StartVertexLocation` and `SV_StartInstanceLocation` need Shader Model 6.8, above the 6.6
//                  floor. A module-level `in` global for the base instance was rejected: with a user-semantic
//                  vertex output Slang moved it into `[[stage_in]]`
//   vertexIndex    Metal, SPIR-V   `vertexId - baseVertex`; HLSL   `vertexId`, which excludes the base. Metal's
//                  `[[base_vertex]]` holds vertexStart in a non-indexed draw, direct or through the indirect command
//                  buffer, which Apple does not document; the firstVertex conformance cases fail if it does not
//   instanceIndex  Metal, SPIR-V   `instanceId - baseInstance`; HLSL   `instanceId`, which excludes the base
//   drawId(ids),   Metal   offset 0 of the record at `[[buffer(3)]]`, which the backend binds for a draw whose
//   drawId()               pipeline reads drawId and in each command of an indirect command buffer: the caller's
//                          record for an indirect draw, a zero record for a direct one
//                  HLSL    the root constant `b1`
//                  SPIR-V  offset 0 of record `DrawIndex`, from the record base and stride in the push data;
//                          the push data is {root Addr, record Addr, record stride}
//   readSample,    Metal   `read(uint2, uint)` and `read(uint2, uint, uint)` on the `texture2d_ms` types, narrowed
//   multisampleSize        to T's width by `$z`; `get_width()`, `get_height()`, `get_num_samples()` and
//                          `get_array_size()`, written as `__intrinsic_asm` because the pinned Slang lowers `Load`
//                          with a signed coordinate and `GetDimensions` with a level argument, both of which the
//                          Metal compiler rejects
//                  HLSL    `Load(int2, int)` and `Load(int3, int)`; `GetDimensions` with its sample-count output
//                  SPIR-V  `OpImageFetch` with the `Sample` operand; `OpImageQuerySize` and `OpImageQuerySamples`
//   readColorAttachment
//                  Metal   `[[color(Index)]]` input of the fragment function, from `SubpassInput<float4>` with
//                          `[[vk::input_attachment_index(Index)]]`
//                  SPIR-V  `OpImageRead` of the `SubpassInput<float4>` at set 1, binding `Index`, with input
//                          attachment index `Index`; one global per index keeps unused indices out of the module
//                  HLSL    stub returning zero (no global is declared); D3D12 has no in-pass color read
//   target macro   the build passes exactly one of ROJORHI_TARGET_METAL, ROJORHI_TARGET_SPIRV (heap),
//                  ROJORHI_TARGET_SPIRV_SETS and ROJORHI_TARGET_HLSL (HLSL also for DXIL); the `#error` below fails a
//                  compile with none or several. Each target's declarations are under an `#if` of its own, the two
//                  SPIR-V lowerings sharing theirs, so no target sees another's bindings, and the bodies do likewise
// The HLSL and DXIL invocations compile with `-profile sm_6_6` for `ResourceDescriptorHeap`.

#if defined(ROJORHI_TARGET_METAL) + defined(ROJORHI_TARGET_SPIRV) + defined(ROJORHI_TARGET_SPIRV_SETS) + \
    defined(ROJORHI_TARGET_HLSL) != 1
#error "RojoRHI: compile with exactly one -D ROJORHI_TARGET_<METAL, SPIRV, SPIRV_SETS or HLSL>"
#endif
#if !defined(ROJORHI_TARGET_SPIRV_SETS) // The sets lowering's accessors are at the end, so that no line here moves.
#define sampledAt viewAt
#define multisampledAt viewAt
#define storageAt viewAt
#define samplerAt heapAt
#define ROJORHI_SETS_FORCE_INLINE
#else
#define ROJORHI_SETS_FORCE_INLINE [ForceInline]
#endif
module RojoRHI;

namespace rojoRHI
{
    /// A 64-bit device address, the same two-word pair the C++ `Addr` carries.
    public typealias Addr = uint2;

    // The SPIR-V push data: the root, the draw records' base, and the byte stride between records.
    struct PushData
    {
        Addr root;
        Addr record;
        uint recordStride;
    };

    // The D3D12 root constant at b1: the draw's record, whose leading uint is the draw identifier.
    struct DrawRecord
    {
        uint drawId;
    };

#if defined(ROJORHI_TARGET_SPIRV) || defined(ROJORHI_TARGET_SPIRV_SETS)
    [[vk::push_constant]] ConstantBuffer<PushData> gPush;

    // The draw index, an entry-point input of the task, mesh and vertex shaders that read a record.
    in uint gDrawIndex : SV_DrawIndex;
#elif defined(ROJORHI_TARGET_METAL)
    // The binding attributes are not read by the Metal lowering; they stop Slang warning E39029 for a register.
    [[vk::binding(0, 0)]] ByteAddressBuffer gRootBytes : register(t0);
    [[vk::binding(1, 0)]] ByteAddressBuffer gViewIds : register(t1);
    [[vk::binding(2, 0)]] ByteAddressBuffer gSamplerIds : register(t2);
    [[vk::binding(3, 0)]] ByteAddressBuffer gDrawRecordBytes : register(t3);
#else
    ByteAddressBuffer gRootBytes : register(t0);
    ConstantBuffer<DrawRecord> gDrawRecord : register(b1);
#endif

#if !defined(ROJORHI_TARGET_HLSL)
    // Color attachment inputs for `readColorAttachment`, one per index so an entry's module holds only the indices it
    // reads.
    [[vk::input_attachment_index(0)]] [[vk::binding(0, 1)]] SubpassInput<float4> gColorRead0;
    [[vk::input_attachment_index(1)]] [[vk::binding(1, 1)]] SubpassInput<float4> gColorRead1;
    [[vk::input_attachment_index(2)]] [[vk::binding(2, 1)]] SubpassInput<float4> gColorRead2;
    [[vk::input_attachment_index(3)]] [[vk::binding(3, 1)]] SubpassInput<float4> gColorRead3;
#endif

    /// The vertex-stage system values the built-ins read; a vertex entry point takes it as a parameter.
    public struct VertexIds
    {
#if defined(ROJORHI_TARGET_SPIRV) || defined(ROJORHI_TARGET_SPIRV_SETS)
        // The raw Vulkan indices: Slang's SV_VertexID and SV_InstanceID on SPIR-V subtract the base.
        uint vertexId : SV_VulkanVertexID;
        uint instanceId : SV_VulkanInstanceID;
        uint baseVertex : SV_StartVertexLocation;
        uint baseInstance : SV_StartInstanceLocation;
#elif defined(ROJORHI_TARGET_METAL)
        uint vertexId : SV_VertexID;
        uint instanceId : SV_InstanceID;
        uint baseVertex : SV_StartVertexLocation;
        uint baseInstance : SV_StartInstanceLocation;
#else
        // No base values on D3D12: SV_VertexID and SV_InstanceID exclude them, and SV_StartVertexLocation and
        // SV_StartInstanceLocation need Shader Model 6.8, above the 6.6 floor.
        uint vertexId : SV_VertexID;
        uint instanceId : SV_InstanceID;
#endif
    };

    // The pointer `index` elements of T past `base`, the address read as (hi << 32) | lo.
    T* pointerAt<T>(Addr base, uint index)
    {
        uint64_t address = (uint64_t(base.y) << 32) | uint64_t(base.x);
        return (T*)(address + uint64_t(index) * uint64_t(sizeof(T)));
    }

    public T root<T>()
    {
#if defined(ROJORHI_TARGET_SPIRV) || defined(ROJORHI_TARGET_SPIRV_SETS)
        return *pointerAt<T>(gPush.root, 0);
#else
        return gRootBytes.Load<T>(0);
#endif
    }

    public T load<T>(Addr base, uint index)
    {
#if defined(ROJORHI_TARGET_HLSL)
        ByteAddressBuffer heap = ResourceDescriptorHeap[base.x];
        return heap.LoadAligned<T>(base.y + index * uint(sizeof(T)));
#else
        return *pointerAt<T>(base, index);
#endif
    }

    public void store<T>(Addr base, uint index, T value)
    {
#if defined(ROJORHI_TARGET_HLSL)
        // DXC drops the qualifier of `base.x` through the addition, so the store marks its own index, uniform or not
        RWByteAddressBuffer heap = ResourceDescriptorHeap[NonUniformResourceIndex(base.x + 1)];
        heap.StoreAligned<T>(base.y + index * uint(sizeof(T)), value);
#else
        *pointerAt<T>(base, index) = value;
#endif
    }

    /// Adds modulo 2^32, returning the original word; atomicity is per location, without a memory fence.
    public uint atomicAdd(Addr base, uint index, uint value)
    {
        uint old;
#if defined(ROJORHI_TARGET_HLSL)
        // Mark the final raw-UAV index, as for store: DXC drops a marker through the addition.
        RWByteAddressBuffer heap = ResourceDescriptorHeap[NonUniformResourceIndex(base.x + 1)];
        heap.InterlockedAdd(base.y + index * 4, value, old);
#else
        InterlockedAdd(*pointerAt<uint>(base, index), value, old);
#endif
        return old;
    }

    ROJORHI_SETS_FORCE_INLINE public uint nonUniform(uint index)
    {
#if defined(ROJORHI_TARGET_METAL)
        return index;
#else
        return NonUniformResourceIndex(index);
#endif
    }

    public Addr nonUniform(Addr base)
    {
        return Addr(nonUniform(base.x), base.y);
    }

#if defined(ROJORHI_TARGET_METAL)
    // Entry `index` of an 8-byte resource ID table, as the MSL type V. Slang's own `Load<V>` of a texture
    // emits an `as_type` from `ulong`, which the Metal compiler rejects; a `device V*` indexed by the entry
    // is the form MSL defines for argument-buffer textures and samplers.
    V metalTableAt<V>(ByteAddressBuffer table, uint index)
    {
        __intrinsic_asm "(((device $TR*)($0))[$1])";
    }
#endif

    // The descriptor at `slot` of the global view or sampler heap, as the opaque type V. On SPIR-V the handle
    // is always marked non-uniform, which is correct for a uniform index too and which the marker on the index
    // alone does not carry through `DescriptorHandle`.
    V heapAt<V : IOpaqueDescriptor>(uint slot)
    {
#if defined(ROJORHI_TARGET_SPIRV)
        return getDescriptorFromHandle(nonuniform(DescriptorHandle<V>(uint2(slot, 0))));
#else
        return getDescriptorFromHandle(DescriptorHandle<V>(uint2(slot, 0)));
#endif
    }

    // The descriptor at `view` of the global view heap, as the texture type V.
    V viewAt<V : IOpaqueDescriptor>(uint view)
    {
#if defined(ROJORHI_TARGET_METAL)
        return metalTableAt<V>(gViewIds, view);
#else
        return heapAt<V>(view);
#endif
    }

    public Texture1D<T> texture1D<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<Texture1D<T>>(view);
    }

    public Texture1DArray<T> texture1DArray<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<Texture1DArray<T>>(view);
    }

    public Texture2D<T> texture2D<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<Texture2D<T>>(view);
    }

    public Texture2DArray<T> texture2DArray<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<Texture2DArray<T>>(view);
    }

    public Texture2DMS<T> texture2DMS<T : ITexelElement = float4>(uint view)
    {
        return multisampledAt<Texture2DMS<T>>(view);
    }

    public Texture2DMSArray<T> texture2DMSArray<T : ITexelElement = float4>(uint view)
    {
        return multisampledAt<Texture2DMSArray<T>>(view);
    }

    // Sample `sample` of the texel at `coord`. Metal reads through the texture's own `read`, which takes unsigned
    // arguments and returns four components; `$z` appends the swizzle that narrows them to T's width.
    [ForceInline]
    public T readSample<T : ITexelElement>(Texture2DMS<T> texture, uint2 coord, uint sample)
    {
        __target_switch
        {
        case metal:
            __intrinsic_asm "$0.read($1, $2)$z";
        default:
            return texture.Load(int2(coord), int(sample));
        }
    }

    // Sample `sample` of the texel at `coord` in layer `layer`.
    [ForceInline]
    public T readSample<T : ITexelElement>(Texture2DMSArray<T> texture, uint2 coord, uint layer, uint sample)
    {
        __target_switch
        {
        case metal:
            __intrinsic_asm "$0.read($1, $2, $3)$z";
        default:
            return texture.Load(int3(int2(coord), int(layer)), int(sample));
        }
    }

    // Width, height and sample count. Metal calls the multisample getters, which take no level.
    [ForceInline]
    public uint3 multisampleSize<T : ITexelElement>(Texture2DMS<T> texture)
    {
        __target_switch
        {
        case metal:
            __intrinsic_asm "uint3($0.get_width(), $0.get_height(), $0.get_num_samples())";
        default:
            uint width, height, samples;
            texture.GetDimensions(width, height, samples);
            return uint3(width, height, samples);
        }
    }

    // Width, height, layer count and sample count, in the order of HLSL's `GetDimensions`.
    [ForceInline]
    public uint4 multisampleSize<T : ITexelElement>(Texture2DMSArray<T> texture)
    {
        __target_switch
        {
        case metal:
            __intrinsic_asm "uint4($0.get_width(), $0.get_height(), $0.get_array_size(), $0.get_num_samples())";
        default:
            uint width, height, layers, samples;
            texture.GetDimensions(width, height, layers, samples);
            return uint4(width, height, layers, samples);
        }
    }

    public Texture3D<T> texture3D<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<Texture3D<T>>(view);
    }

    public TextureCube<T> textureCube<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<TextureCube<T>>(view);
    }

    public TextureCubeArray<T> textureCubeArray<T : ITexelElement = float4>(uint view)
    {
        return sampledAt<TextureCubeArray<T>>(view);
    }

    public RWTexture1D<T> rwTexture1D<T : ITexelElement = float4>(uint view)
    {
        return storageAt<RWTexture1D<T>>(view);
    }

    public RWTexture1DArray<T> rwTexture1DArray<T : ITexelElement = float4>(uint view)
    {
        return storageAt<RWTexture1DArray<T>>(view);
    }

    public RWTexture2D<T> rwTexture2D<T : ITexelElement = float4>(uint view)
    {
        return storageAt<RWTexture2D<T>>(view);
    }

    public RWTexture2DArray<T> rwTexture2DArray<T : ITexelElement = float4>(uint view)
    {
        return storageAt<RWTexture2DArray<T>>(view);
    }

    public RWTexture3D<T> rwTexture3D<T : ITexelElement = float4>(uint view)
    {
        return storageAt<RWTexture3D<T>>(view);
    }

    public WTexture1D<T> wTexture1D<T : ITexelElement = float4>(uint view)
    {
        return storageAt<WTexture1D<T>>(view);
    }

    public WTexture1DArray<T> wTexture1DArray<T : ITexelElement = float4>(uint view)
    {
        return storageAt<WTexture1DArray<T>>(view);
    }

    public WTexture2D<T> wTexture2D<T : ITexelElement = float4>(uint view)
    {
        return storageAt<WTexture2D<T>>(view);
    }

    public WTexture2DArray<T> wTexture2DArray<T : ITexelElement = float4>(uint view)
    {
        return storageAt<WTexture2DArray<T>>(view);
    }

    public WTexture3D<T> wTexture3D<T : ITexelElement = float4>(uint view)
    {
        return storageAt<WTexture3D<T>>(view);
    }

    public SamplerState sampler(uint index)
    {
#if defined(ROJORHI_TARGET_METAL)
        return metalTableAt<SamplerState>(gSamplerIds, index);
#else
        return samplerAt<SamplerState>(index);
#endif
    }

    public SamplerComparisonState comparisonSampler(uint index)
    {
#if defined(ROJORHI_TARGET_METAL)
        return metalTableAt<SamplerComparisonState>(gSamplerIds, index);
#else
        return samplerAt<SamplerComparisonState>(index);
#endif
    }

    public uint vertexIndex(VertexIds ids)
    {
#if defined(ROJORHI_TARGET_HLSL)
        return ids.vertexId;
#else
        return ids.vertexId - ids.baseVertex;
#endif
    }

    public uint instanceIndex(VertexIds ids)
    {
#if defined(ROJORHI_TARGET_HLSL)
        return ids.instanceId;
#else
        return ids.instanceId - ids.baseInstance;
#endif
    }

    // The leading uint of the draw's record, read where the record is bound rather than carried as a base instance.
    uint recordDrawId()
    {
#if defined(ROJORHI_TARGET_METAL)
        return gDrawRecordBytes.Load<uint>(0);
#elif defined(ROJORHI_TARGET_SPIRV) || defined(ROJORHI_TARGET_SPIRV_SETS)
        uint64_t record = (uint64_t(gPush.record.y) << 32) | uint64_t(gPush.record.x);
        return *(uint*)(record + uint64_t(gDrawIndex) * uint64_t(gPush.recordStride));
#else
        return gDrawRecord.drawId;
#endif
    }

    /// The draw identifier from a vertex entry point.
    public uint drawId(VertexIds ids)
    {
        return recordDrawId();
    }

    /// The draw identifier from a task or mesh entry point.
    public uint drawId()
    {
        return recordDrawId();
    }

    /// Color attachment `Index` of the open render pass at the fragment's own pixel; fragment stage only. Since 1.4.3.
    [ForceInline]
    public float4 readColorAttachment<let Index : uint>()
    {
        static_assert(Index < 4, "rojoRHI::readColorAttachment index must be below 4");
#if defined(ROJORHI_TARGET_HLSL)
        return float4(0.0, 0.0, 0.0, 0.0);
#else
        if (Index == 0)
        {
            return gColorRead0.SubpassLoad();
        }
        else if (Index == 1)
        {
            return gColorRead1.SubpassLoad();
        }
        else if (Index == 2)
        {
            return gColorRead2.SubpassLoad();
        }
        else
        {
            return gColorRead3.SubpassLoad();
        }
#endif
    }
}

/// The shader ABI version; changing a reserved binding or the value a built-in returns bumps it.
public static const uint ROJORHI_SHADER_ABI_VERSION = 4; // Mirrored by core::kShaderAbiVersion in Source/Core/Pipelines.h.

// The sets lowering, ROJORHI_TARGET_SPIRV_SETS: SPIR-V that binds through one descriptor set, holds no descriptor heap
// and is compiled with no `spvDescriptorHeapEXT`. It stands here, after everything else, so that it moves no line of
// the other lowerings, whose MSL and HLSL name this file's lines; a declaration may follow its use.
//
//   texture*       set 0, binding 0: the sampled images, one runtime array
//   rwTexture*,    set 0, binding 1: the storage images, one runtime array
//   wTexture*
//   sampler,       set 0, binding 2: the samplers, one runtime array
//   comparisonSampler
//
// Every index into the three is marked `NonUniformResourceIndex`, which is correct for a uniform index too, but that of
// `texture2DMS` and `texture2DMSArray`, whose view index is dynamically uniform here (chapter 05 part 2). Everything
// else is the SPIR-V lowering above: the push data, the draw index, the vertex indices and the pointers.
//
// `nonUniform(uint)` is inlined under this lowering: Slang drops its mark at the return otherwise, and the build check,
// which refuses a mark on a multisample access, would never see the caller's.
namespace rojoRHI
{
#if defined(ROJORHI_TARGET_SPIRV_SETS)
    [[vk::binding(0, 0)]] __DynamicResource gSampledImages[];
    [[vk::binding(1, 0)]] __DynamicResource gStorageImages[];
    [[vk::binding(2, 0)]] __DynamicResource<__DynamicResourceKind.Sampler> gSamplers[];

    // Entry `view` of the sampled or storage images, or `index` of the samplers, as the opaque type V.
    V sampledAt<V : IOpaqueDescriptor & __IDynamicResourceCastable<__DynamicResourceKind.General>>(uint view)
    {
        return gSampledImages[NonUniformResourceIndex(view)].as<V>();
    }

    // As `sampledAt`, unmarked: a driver's shader compiler ends the process on a marked multisample fetch.
    V multisampledAt<V : IOpaqueDescriptor & __IDynamicResourceCastable<__DynamicResourceKind.General>>(uint view)
    {
        return gSampledImages[view].as<V>();
    }

    V storageAt<V : IOpaqueDescriptor & __IDynamicResourceCastable<__DynamicResourceKind.General>>(uint view)
    {
        return gStorageImages[NonUniformResourceIndex(view)].as<V>();
    }

    V samplerAt<V : IOpaqueDescriptor & __IDynamicResourceCastable<__DynamicResourceKind.Sampler>>(uint index)
    {
        return gSamplers[NonUniformResourceIndex(index)].as<V>();
    }
#endif
}
