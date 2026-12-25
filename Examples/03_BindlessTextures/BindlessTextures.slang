import RojoRHI;

struct Instance
{
    float2 offset;
    float scale;
    uint texture;
};

struct BindlessRoot
{
    rojoRHI::Addr instances;
    uint sampler;
    float time;
    float aspect;
    uint pad;
    uint pad1;
    uint pad2;
};

struct Varyings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation uint texture : TEXCOORD1;
};

[shader("vertex")]
Varyings bindlessVertex(rojoRHI::VertexIds ids)
{
    BindlessRoot root = rojoRHI::root<BindlessRoot>();
    Instance instance = rojoRHI::load<Instance>(root.instances, rojoRHI::instanceIndex(ids));
    // Local, not program scope: Metal shader validation reads a program-scope array as zero here.
    const float2 corners[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };
    float2 corner = corners[rojoRHI::vertexIndex(ids)];

    float wobble = 1.0 + 0.2 * sin(2.0 * root.time + 3.0 * instance.offset.x + 5.0 * instance.offset.y);
    float2 position = instance.offset + corner * instance.scale * wobble;

    Varyings output;
    output.position = float4(position.x / root.aspect, position.y, 0.0, 1.0);
    output.uv = corner * float2(0.5, -0.5) + 0.5;
    output.texture = instance.texture;
    return output;
}

[shader("fragment")]
float4 bindlessFragment(Varyings input) : SV_Target
{
    BindlessRoot root = rojoRHI::root<BindlessRoot>();
    // The index differs between instances one wave may shade together, so it is marked nonUniform; an unmarked
    // index is assumed uniform across the wave.
    return rojoRHI::texture2D(rojoRHI::nonUniform(input.texture)).Sample(rojoRHI::sampler(root.sampler), input.uv);
}
