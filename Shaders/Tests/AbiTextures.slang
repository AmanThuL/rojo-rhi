//----------------------------------------------------------------------------------------------------------------------
/// @file AbiTextures.slang
/// @brief Conformance kernels, one per texture type, and one more per multisample type for its size: each fetches one
/// view slot of the module at a fixed coordinate and stores a single `float4` at `output`, so a readback checks one
/// type at a time.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct FetchRoot
{
    uint view;
    uint sampler;
    uint comparison;
    uint pad;
    rojoRHI::Addr output;
};

[shader("compute")]
[numthreads(1, 1, 1)]
void texture1DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(root.sampler);
    float4 value = rojoRHI::texture1D(root.view).SampleLevel(linearClamp, 0.5, 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void texture1DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(root.sampler);
    float4 value = rojoRHI::texture1DArray<float4>(root.view).SampleLevel(linearClamp, float2(0.5, 1), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void texture2DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(rojoRHI::nonUniform(root.sampler));
    float4 value = rojoRHI::texture2D(root.view).SampleLevel(linearClamp, float2(0.5, 0.5), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void texture2DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(root.sampler);
    float4 value = rojoRHI::texture2DArray(root.view).SampleLevel(linearClamp, float3(0.5, 0.5, 1), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void texture3DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(root.sampler);
    float4 value = rojoRHI::texture3D(root.view).SampleLevel(linearClamp, float3(0.5, 0.5, 0.5), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void textureCubeMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(root.sampler);
    float4 value = rojoRHI::textureCube(root.view).SampleLevel(linearClamp, float3(0, 0, 1), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void textureCubeArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerState linearClamp = rojoRHI::sampler(root.sampler);
    float4 value = rojoRHI::textureCubeArray(root.view).SampleLevel(linearClamp, float4(0, 0, 1, 1), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void compareMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    SamplerComparisonState shadow = rojoRHI::comparisonSampler(root.comparison);
    Texture2D<float> depth = rojoRHI::texture2D<float>(root.view);
    float4 value = float4(depth.SampleCmpLevelZero(shadow, float2(0.5, 0.5), 0.5), 0, 0, 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

// Sample 0 of texel (1, 1), of layer 1 for the array, through the module's per-sample read.
[shader("compute")]
[numthreads(1, 1, 1)]
void texture2DMSMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = rojoRHI::readSample(rojoRHI::texture2DMS(root.view), uint2(1, 1), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void texture2DMSArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = rojoRHI::readSample(rojoRHI::texture2DMSArray(root.view), uint2(1, 1), 1, 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

// The view's size through the module's size query: (width, height, samples, 0) and (width, height, layers, samples).
[shader("compute")]
[numthreads(1, 1, 1)]
void texture2DMSSizeMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = float4(float3(rojoRHI::multisampleSize(rojoRHI::texture2DMS(root.view))), 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void texture2DMSArraySizeMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = float4(rojoRHI::multisampleSize(rojoRHI::texture2DMSArray(root.view)));
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void rwTexture1DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = rojoRHI::rwTexture1D(root.view)[1];
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void rwTexture1DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = rojoRHI::rwTexture1DArray<float4>(root.view)[uint2(1, 1)];
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void rwTexture2DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    RWTexture2D<float4> image = rojoRHI::rwTexture2D(root.view);
    float4 value = image[uint2(1, 1)];
    image[uint2(0, 0)] = value;
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void rwTexture2DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = rojoRHI::rwTexture2DArray(root.view)[uint3(1, 1, 1)];
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void rwTexture3DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    float4 value = rojoRHI::rwTexture3D(root.view)[uint3(1, 1, 1)];
    rojoRHI::store<float4>(root.output, 0, value);
}
