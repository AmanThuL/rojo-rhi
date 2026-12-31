//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4DrawIndirect.metal
/// @brief Defines the counted-draw kernels and vertex setup functions: three encode into an indirect command buffer, three write native records.
//----------------------------------------------------------------------------------------------------------------------
#include <metal_stdlib>

namespace rojoRHI {
    // Matches the layout `metal4::DrawParams` writes.
    struct DrawParams
    {
        ulong icb; // 0 for the writers.
        ulong records;
        ulong count;  // 0 means `maxCount`.
        ulong output; // The execution range, or the native record array the writers write.
        ulong indices;
        ulong root;
        ulong views;
        ulong samplers;
        uint maxCount;
        uint primitive;   // An `MTL::PrimitiveType` value.
        uint indexType;   // An `MTL::IndexType` value: 0 for 16-bit indices, 1 for 32-bit ones.
        uint reserved[5]; // Pads the struct to the size of its C++ counterpart.
    };
    static_assert(sizeof(DrawParams) == 96, "DrawParams must match metal4::DrawParams in Metal4Pipelines.h");

    // Matches the layout `metal4::MeshParams` writes.
    struct MeshParams
    {
        ulong icb; // 0 for the writer.
        ulong records;
        ulong count;  // 0 means `maxCount`.
        ulong output; // The execution range, or the native record array the writer writes.
        ulong root;
        ulong views;
        ulong samplers;
        uint maxCount;
        uint objectThreads[3]; // Zero without a task entry.
        uint meshThreads[3];
        uint reserved[3]; // Pads the struct to the size of its C++ counterpart.
    };
    static_assert(sizeof(MeshParams) == 96, "MeshParams must match metal4::MeshParams in Metal4Pipelines.h");

    // Chapter 08's `DrawMeshTasksIndirectArgs`.
    struct MeshArgs
    {
        uint drawId; // Read by the task and mesh entries from offset 0 of the record bound at `buffer(3)`.
        uint x;
        uint y;
        uint z;
    };

    // `MTL::DispatchThreadgroupsIndirectArguments`.
    struct NativeMesh
    {
        uint x;
        uint y;
        uint z;
    };

    // Chapter 08's `DrawIndirectArgs`.
    struct DrawArgs
    {
        uint drawId; // Read by the vertex entry from offset 0 of the record bound at `buffer(3)`.
        uint vertexCount;
        uint instanceCount;
        uint firstVertex;
        uint firstInstance; // Not visible to shaders, so not passed.
    };

    // Chapter 08's `DrawIndexedIndirectArgs`.
    struct IndexedArgs
    {
        uint drawId; // Read by the vertex entry from offset 0 of the record bound at `buffer(3)`.
        uint indexCount;
        uint instanceCount;
        uint firstIndex;
        int baseVertex;
        uint firstInstance; // Not visible to shaders, so not passed.
    };

    // `MTL::DrawPrimitivesIndirectArguments`.
    struct NativeDraw
    {
        uint vertexCount;
        uint instanceCount;
        uint vertexStart;
        uint baseInstance; // 0, since no shader sees it.
    };

    // `MTL::DrawIndexedPrimitivesIndirectArguments`.
    struct NativeIndexed
    {
        uint indexCount;
        uint instanceCount;
        uint indexStart;
        int baseVertex;
        uint baseInstance; // 0, since no shader sees it.
    };

    struct Icb
    {
        metal::command_buffer commands;
    };

    // `maxCount` when the draw has no count.
    template<typename Params> static uint drawCount(constant Params& p)
    {
        return p.count != 0 ? metal::min(*reinterpret_cast<const device uint*>(p.count), p.maxCount) : p.maxCount;
    }

    // For a writer, which reads its parameters from device memory.
    template<typename Params> static uint drawCount(const device Params& p)
    {
        return p.count != 0 ? metal::min(*reinterpret_cast<const device uint*>(p.count), p.maxCount) : p.maxCount;
    }

    // `metal4::kDrawReservation`.
    constant ulong kDrawStride = 128;

    // `metal4::kMeshReservation`.
    constant ulong kMeshStride = 128;

    template<typename Params> static const device Params& runParams(const device uchar* params, uint index, ulong stride)
    {
        return *reinterpret_cast<const device Params*>(params + index * stride);
    }

    static metal::primitive_type primitiveOf(uint value)
    {
        switch (value)
        {
        case 0: return metal::primitive_type::point;
        case 1: return metal::primitive_type::line;
        case 2: return metal::primitive_type::line_strip;
        case 4: return metal::primitive_type::triangle_strip;
        default: return metal::primitive_type::triangle;
        }
    }

    // Index 0 writes the execution range.
    template<typename Params> static uint writeRange(constant Params& p, uint index)
    {
        const uint count = drawCount(p);
        if (index == 0)
        {
            *reinterpret_cast<device uint2*>(p.output) = uint2(0, count);
        }
        return count;
    }

    // `command` inherits no buffer, so it binds them on every stage where an entry of the pipeline may read them.
    static void bindDrawBuffers(thread metal::render_command& command, constant DrawParams& p, const device void* record)
    {
        const device uchar* root = reinterpret_cast<const device uchar*>(p.root);
        const device uchar* views = reinterpret_cast<const device uchar*>(p.views);
        const device uchar* samplers = reinterpret_cast<const device uchar*>(p.samplers);
        command.set_vertex_buffer(root, 0);
        command.set_vertex_buffer(views, 1);
        command.set_vertex_buffer(samplers, 2);
        command.set_vertex_buffer(record, 3);
        command.set_fragment_buffer(root, 0);
        command.set_fragment_buffer(views, 1);
        command.set_fragment_buffer(samplers, 2);
        command.set_fragment_buffer(record, 3);
    }

    // Each command binds its own record at `buffer(3)` for the vertex entry's drawId. Invocations at or past the count
    // encode nothing, since the range ends before them.
    static inline void encodeDraw(constant DrawParams& p, uint index)
    {
        if (index >= writeRange(p, index))
        {
            return;
        }
        const device DrawArgs* args = reinterpret_cast<const device DrawArgs*>(p.records) + index;
        metal::render_command command(reinterpret_cast<device Icb*>(p.icb)->commands, index);
        if (args->vertexCount == 0 || args->instanceCount == 0)
        {
            command.reset();
            return;
        }
        bindDrawBuffers(command, p, args);
        command.draw_primitives(primitiveOf(p.primitive), args->firstVertex, args->vertexCount, args->instanceCount, 0u);
    }

    // Metal takes the base vertex unsigned; the GPU adds it to each index modulo 2^32, which is the signed sum.
    static inline void encodeIndexed(constant DrawParams& p, uint index)
    {
        if (index >= writeRange(p, index))
        {
            return;
        }
        const device IndexedArgs* record = reinterpret_cast<const device IndexedArgs*>(p.records) + index;
        const IndexedArgs args = *record;
        metal::render_command command(reinterpret_cast<device Icb*>(p.icb)->commands, index);
        if (args.indexCount == 0 || args.instanceCount == 0)
        {
            command.reset();
            return;
        }
        bindDrawBuffers(command, p, record);
        const metal::primitive_type primitive = primitiveOf(p.primitive);
        const uint baseVertex = static_cast<uint>(args.baseVertex);
        if (p.indexType == 0)
        {
            const device ushort* indices = reinterpret_cast<const device ushort*>(p.indices) + args.firstIndex;
            command.draw_indexed_primitives(primitive, args.indexCount, indices, args.instanceCount, baseVertex, 0u);
        }
        else
        {
            const device uint* indices = reinterpret_cast<const device uint*>(p.indices) + args.firstIndex;
            command.draw_indexed_primitives(primitive, args.indexCount, indices, args.instanceCount, baseVertex, 0u);
        }
    }

    // The draw binds the record itself at `buffer(3)` when the pipeline reads drawId. Entries past the count write zero
    // instances without reading `p.records`.
    static inline void writeDrawAt(const device DrawParams& p, uint rec, bool drawn)
    {
        device NativeDraw* dst = reinterpret_cast<device NativeDraw*>(p.output) + rec;
        if (!drawn)
        {
            *dst = NativeDraw{ 0u, 0u, 0u, 0u };
            return;
        }
        const DrawArgs args = *(reinterpret_cast<const device DrawArgs*>(p.records) + rec);
        *dst = NativeDraw{ args.vertexCount, args.instanceCount, args.firstVertex, 0u };
    }

    static inline void writeIndexedAt(const device DrawParams& p, uint rec, bool drawn)
    {
        device NativeIndexed* dst = reinterpret_cast<device NativeIndexed*>(p.output) + rec;
        if (!drawn)
        {
            *dst = NativeIndexed{ 0u, 0u, 0u, 0, 0u };
            return;
        }
        const IndexedArgs args = *(reinterpret_cast<const device IndexedArgs*>(p.records) + rec);
        *dst = NativeIndexed{ args.indexCount, args.instanceCount, args.firstIndex, args.baseVertex, 0u };
    }

    // Index 0 writes the execution range. The command inherits no buffer, so it binds the reserved buffers on the object,
    // mesh and fragment stages.
    static inline void encodeMesh(constant MeshParams& p, uint index)
    {
        if (index >= writeRange(p, index))
        {
            return;
        }
        const device MeshArgs* args = reinterpret_cast<const device MeshArgs*>(p.records) + index;
        metal::render_command command(reinterpret_cast<device Icb*>(p.icb)->commands, index);
        if (args->x == 0 || args->y == 0 || args->z == 0)
        {
            command.reset();
            return;
        }
        const device uchar* root = reinterpret_cast<const device uchar*>(p.root);
        const device uchar* views = reinterpret_cast<const device uchar*>(p.views);
        const device uchar* samplers = reinterpret_cast<const device uchar*>(p.samplers);
        command.set_object_buffer(root, 0);
        command.set_object_buffer(views, 1);
        command.set_object_buffer(samplers, 2);
        command.set_object_buffer(args, 3);
        command.set_mesh_buffer(root, 0);
        command.set_mesh_buffer(views, 1);
        command.set_mesh_buffer(samplers, 2);
        command.set_mesh_buffer(args, 3);
        command.set_fragment_buffer(root, 0);
        command.set_fragment_buffer(views, 1);
        command.set_fragment_buffer(samplers, 2);
        command.set_fragment_buffer(args, 3);
        command.draw_mesh_threadgroups(
            uint3(args->x, args->y, args->z),
            uint3(p.objectThreads[0], p.objectThreads[1], p.objectThreads[2]),
            uint3(p.meshThreads[0], p.meshThreads[1], p.meshThreads[2]));
    }

    // The draw binds the record itself at `buffer(3)` when the pipeline reads drawId. Entries past the count write zero
    // groups without reading `p.records`.
    static inline void writeMeshAt(const device MeshParams& p, uint rec, bool drawn)
    {
        device NativeMesh* dst = reinterpret_cast<device NativeMesh*>(p.output) + rec;
        if (!drawn)
        {
            *dst = NativeMesh{ 0u, 0u, 0u };
            return;
        }
        const MeshArgs args = *(reinterpret_cast<const device MeshArgs*>(p.records) + rec);
        *dst = NativeMesh{ args.x, args.y, args.z };
    }
} // namespace rojoRHI

kernel void rojorhi_encode_draw(constant rojoRHI::DrawParams& p [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    rojoRHI::encodeDraw(p, index);
}

kernel void rojorhi_encode_indexed(constant rojoRHI::DrawParams& p [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    rojoRHI::encodeIndexed(p, index);
}

// One thread per draw of a run of consecutive single-record draws.
kernel void rojorhi_write_draw(const device uchar* params [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    const device rojoRHI::DrawParams& p = rojoRHI::runParams<rojoRHI::DrawParams>(params, index, rojoRHI::kDrawStride);
    rojoRHI::writeDrawAt(p, 0u, rojoRHI::drawCount(p) != 0);
}

kernel void rojorhi_write_indexed(const device uchar* params [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    const device rojoRHI::DrawParams& p = rojoRHI::runParams<rojoRHI::DrawParams>(params, index, rojoRHI::kDrawStride);
    rojoRHI::writeIndexedAt(p, 0u, rojoRHI::drawCount(p) != 0);
}

kernel void rojorhi_encode_mesh(constant rojoRHI::MeshParams& p [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    rojoRHI::encodeMesh(p, index);
}

kernel void rojorhi_write_mesh(const device uchar* params [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    const device rojoRHI::MeshParams& p = rojoRHI::runParams<rojoRHI::MeshParams>(params, index, rojoRHI::kMeshStride);
    rojoRHI::writeMeshAt(p, 0u, rojoRHI::drawCount(p) != 0);
}

vertex void rojorhi_setup_encode_draw(uint index [[vertex_id]], constant rojoRHI::DrawParams& p [[buffer(0)]])
{
    rojoRHI::encodeDraw(p, index);
}

vertex void rojorhi_setup_encode_indexed(uint index [[vertex_id]], constant rojoRHI::DrawParams& p [[buffer(0)]])
{
    rojoRHI::encodeIndexed(p, index);
}

// When the first entry's maxCount exceeds 1, this invocation writes record `index` of one multi-record draw; otherwise
// vertex `index` handles draw `index` of a run of consecutive single-record draws.
vertex void rojorhi_setup_write_draw(uint index [[vertex_id]], const device uchar* params [[buffer(0)]])
{
    const device rojoRHI::DrawParams& first = *reinterpret_cast<const device rojoRHI::DrawParams*>(params);
    if (first.maxCount > 1)
    {
        rojoRHI::writeDrawAt(first, index, index < rojoRHI::drawCount(first));
        return;
    }
    const device rojoRHI::DrawParams& p = rojoRHI::runParams<rojoRHI::DrawParams>(params, index, rojoRHI::kDrawStride);
    rojoRHI::writeDrawAt(p, 0u, rojoRHI::drawCount(p) != 0);
}

vertex void rojorhi_setup_write_indexed(uint index [[vertex_id]], const device uchar* params [[buffer(0)]])
{
    const device rojoRHI::DrawParams& first = *reinterpret_cast<const device rojoRHI::DrawParams*>(params);
    if (first.maxCount > 1)
    {
        rojoRHI::writeIndexedAt(first, index, index < rojoRHI::drawCount(first));
        return;
    }
    const device rojoRHI::DrawParams& p = rojoRHI::runParams<rojoRHI::DrawParams>(params, index, rojoRHI::kDrawStride);
    rojoRHI::writeIndexedAt(p, 0u, rojoRHI::drawCount(p) != 0);
}

vertex void rojorhi_setup_encode_mesh(uint index [[vertex_id]], constant rojoRHI::MeshParams& p [[buffer(0)]])
{
    rojoRHI::encodeMesh(p, index);
}

vertex void rojorhi_setup_write_mesh(uint index [[vertex_id]], const device uchar* params [[buffer(0)]])
{
    const device rojoRHI::MeshParams& first = *reinterpret_cast<const device rojoRHI::MeshParams*>(params);
    if (first.maxCount > 1)
    {
        rojoRHI::writeMeshAt(first, index, index < rojoRHI::drawCount(first));
        return;
    }
    const device rojoRHI::MeshParams& p = rojoRHI::runParams<rojoRHI::MeshParams>(params, index, rojoRHI::kMeshStride);
    rojoRHI::writeMeshAt(p, 0u, rojoRHI::drawCount(p) != 0);
}
