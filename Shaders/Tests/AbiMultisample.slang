//----------------------------------------------------------------------------------------------------------------------
/// @file AbiMultisample.slang
/// @brief ABI kernels that compile `rojoRHI::readSample` and `rojoRHI::multisampleSize` for both multisample texture
/// types at every element width a format of chapter 15 reads through: `float`, `float2`, `float3`, `float4`, `uint`,
/// `uint2` and `uint4`. Each reads sample 1 of texel (1, 1), of layer 1 for the array, and the view's size, and stores
/// both widened to `uint4`: the read's bits at `output` and the size after it. They are compile coverage: no case
/// dispatches them, the `[conformance]` cases run the oracles' entries, and these exist so every overload and width is
/// compiled for every target and its Metal swizzle is checked.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct FetchRoot
{
    uint view;
    uint pad0;
    uint pad1;
    uint pad2;
    rojoRHI::Addr output;
};

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DFloatMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<float> view = rojoRHI::texture2DMS<float>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(asuint(rojoRHI::readSample(view, uint2(1, 1), 1)), 0, 0, 0));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DFloat2Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<float2> view = rojoRHI::texture2DMS<float2>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(asuint(rojoRHI::readSample(view, uint2(1, 1), 1)), 0, 0));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DFloat3Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<float3> view = rojoRHI::texture2DMS<float3>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(asuint(rojoRHI::readSample(view, uint2(1, 1), 1)), 0));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DFloat4Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<float4> view = rojoRHI::texture2DMS<float4>(root.view);
    rojoRHI::store<uint4>(root.output, 0, asuint(rojoRHI::readSample(view, uint2(1, 1), 1)));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DUintMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<uint> view = rojoRHI::texture2DMS<uint>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(rojoRHI::readSample(view, uint2(1, 1), 1), 0, 0, 0));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DUint2Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<uint2> view = rojoRHI::texture2DMS<uint2>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(rojoRHI::readSample(view, uint2(1, 1), 1), 0, 0));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DUint4Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMS<uint4> view = rojoRHI::texture2DMS<uint4>(root.view);
    rojoRHI::store<uint4>(root.output, 0, rojoRHI::readSample(view, uint2(1, 1), 1));
    rojoRHI::store<uint4>(root.output, 1, uint4(rojoRHI::multisampleSize(view), 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayFloatMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<float> view = rojoRHI::texture2DMSArray<float>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(asuint(rojoRHI::readSample(view, uint2(1, 1), 1, 1)), 0, 0, 0));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayFloat2Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<float2> view = rojoRHI::texture2DMSArray<float2>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(asuint(rojoRHI::readSample(view, uint2(1, 1), 1, 1)), 0, 0));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayFloat3Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<float3> view = rojoRHI::texture2DMSArray<float3>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(asuint(rojoRHI::readSample(view, uint2(1, 1), 1, 1)), 0));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayFloat4Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<float4> view = rojoRHI::texture2DMSArray<float4>(root.view);
    rojoRHI::store<uint4>(root.output, 0, asuint(rojoRHI::readSample(view, uint2(1, 1), 1, 1)));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayUintMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<uint> view = rojoRHI::texture2DMSArray<uint>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(rojoRHI::readSample(view, uint2(1, 1), 1, 1), 0, 0, 0));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayUint2Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<uint2> view = rojoRHI::texture2DMSArray<uint2>(root.view);
    rojoRHI::store<uint4>(root.output, 0, uint4(rojoRHI::readSample(view, uint2(1, 1), 1, 1), 0, 0));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void ms2DArrayUint4Main()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    Texture2DMSArray<uint4> view = rojoRHI::texture2DMSArray<uint4>(root.view);
    rojoRHI::store<uint4>(root.output, 0, rojoRHI::readSample(view, uint2(1, 1), 1, 1));
    rojoRHI::store<uint4>(root.output, 1, rojoRHI::multisampleSize(view));
}
