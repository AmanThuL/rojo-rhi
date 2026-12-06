//----------------------------------------------------------------------------------------------------------------------
/// @file SamplerOracle.slang
/// @brief Samples 2D and 3D views at explicit levels and a 2D view with derivatives from the fragment position.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct SampleRoot
{
    uint view;
    uint sampler;
    rojoRHI::Addr output;
    float u;
    float v;
    float w;
    float level;
    float targetEdge;
    uint pad0;
    uint pad1;
    uint pad2;
};

[shader("compute")]
[numthreads(1, 1, 1)]
void sample2DMain()
{
    SampleRoot root = rojoRHI::root<SampleRoot>();
    float4 value = rojoRHI::texture2D(root.view).SampleLevel(rojoRHI::sampler(root.sampler), float2(root.u, root.v), root.level);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void sample3DMain()
{
    SampleRoot root = rojoRHI::root<SampleRoot>();
    float4 value = rojoRHI::texture3D(root.view).SampleLevel(rojoRHI::sampler(root.sampler), float3(root.u, root.v, root.w), root.level);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("fragment")]
float4 sampleFragmentMain(float4 position : SV_Position) : SV_Target
{
    SampleRoot root = rojoRHI::root<SampleRoot>();
    float2 uv = position.xy / root.targetEdge;
    return rojoRHI::texture2D(root.view).Sample(rojoRHI::sampler(root.sampler), uv);
}
