//----------------------------------------------------------------------------------------------------------------------
/// @file AbiFloat16Vertex.slang
/// @brief Conformance vertex entry that computes in `half` and passes `float` outputs, which the fragment entry writes
/// to the target. It is its own file because the compute entries of `AbiFloat16.slang` write buffers.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct HalfVertexRoot
{
    uint value;
    uint pad0;
    uint pad1;
    uint pad2;
};

struct HalfVaryings
{
    float4 position : SV_Position;
    nointerpolation float4 computed : COMPUTED;
};

[shader("vertex")]
HalfVaryings halfVertexMain(rojoRHI::VertexIds ids)
{
    HalfVertexRoot root = rojoRHI::root<HalfVertexRoot>();
    // One triangle over the whole viewport.
    uint corner = rojoRHI::vertexIndex(ids) % 3;
    float2 uv = float2(float((corner << 1) & 2), float(corner & 2));
    half2 pair = half2(half(root.value), half(root.value + 1));
    half4 computed = half4(pair * half(0.5), pair + half(0.25));

    HalfVaryings output;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    output.computed = float4(computed);
    return output;
}

[shader("fragment")]
float4 halfFragmentMain(HalfVaryings input) : SV_Target
{
    return input.computed;
}
