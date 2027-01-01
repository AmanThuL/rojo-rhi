//----------------------------------------------------------------------------------------------------------------------
/// @file FormatOracle.slang
/// @brief Conformance format oracle: kernels that sample, load, store and read the samples of a 4 by 4 texture of
/// any format through the module's accessors and store what they read as `float4` values, or as `uint4` values through
/// the `Uint` entries for an unsigned-integer format, and fragment entries that write the color the root holds. The vertex stage comes from `DrawOracle.slang`, whose entries touch no reserved
/// binding: a vertex entry in this file would be given the root's buffer, which Metal warns about in a vertex
/// function that returns a value.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

// The edge of every texture the oracle reads or writes, in texels: one BC1 block.
static const uint kEdge = 4;

// The most samples `readSamplesMain` stores per texel.
static const uint kMaxSamples = 8;

struct ReadRoot
{
    uint view;
    uint sampler;
    uint samples;
    uint layer; // The array layer readLayerSamplesMain reads.
    rojoRHI::Addr output;
    float2 at;
};

struct WriteRoot
{
    uint view;
    uint pad0;
    uint pad1;
    uint pad2;
    float4 left;
    float4 right;
};

struct ColorRoot
{
    float4 color;
};

// The layout of `WriteRoot`, with the values of an unsigned-integer format.
struct WriteUintRoot
{
    uint view;
    uint pad0;
    uint pad1;
    uint pad2;
    uint4 left;
    uint4 right;
};

struct ColorUintRoot
{
    uint4 color;
};

// Texel `id` of a 4 by 4 texture, as the index of its `float4` in the output.
uint texelIndex(uint2 id)
{
    return id.y * kEdge + id.x;
}

[shader("compute")]
[numthreads(4, 4, 1)]
void sampleTexelsMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    float2 uv = (float2(id.xy) + 0.5) / float(kEdge);
    float4 value = rojoRHI::texture2D(root.view).SampleLevel(rojoRHI::sampler(root.sampler), uv, 0);
    rojoRHI::store<float4>(root.output, texelIndex(id.xy), value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void sampleAtMain()
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    float4 value = rojoRHI::texture2D(root.view).SampleLevel(rojoRHI::sampler(root.sampler), root.at, 0);
    rojoRHI::store<float4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(4, 4, 1)]
void loadTexelsMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    float4 value = rojoRHI::rwTexture2D(root.view)[id.xy];
    rojoRHI::store<float4>(root.output, texelIndex(id.xy), value);
}

[shader("compute")]
[numthreads(4, 4, 1)]
void storeTexelsMain(uint3 id : SV_DispatchThreadID)
{
    WriteRoot root = rojoRHI::root<WriteRoot>();
    rojoRHI::rwTexture2D(root.view)[id.xy] = id.x < kEdge / 2 ? root.left : root.right;
}

[shader("compute")]
[numthreads(4, 4, 1)]
void writeTexelsMain(uint3 id : SV_DispatchThreadID)
{
    WriteRoot root = rojoRHI::root<WriteRoot>();
    rojoRHI::wTexture2D(root.view).Store(id.xy, id.x < kEdge / 2 ? root.left : root.right);
}

// An unsigned-integer format is read by `Load`, never through a sampler (chapter 15); the sampled view is read here.
[shader("compute")]
[numthreads(4, 4, 1)]
void loadSampledTexelsUintMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    uint4 value = rojoRHI::texture2D<uint4>(root.view)[id.xy];
    rojoRHI::store<uint4>(root.output, texelIndex(id.xy), value);
}

[shader("compute")]
[numthreads(4, 4, 1)]
void loadTexelsUintMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    uint4 value = rojoRHI::rwTexture2D<uint4>(root.view)[id.xy];
    rojoRHI::store<uint4>(root.output, texelIndex(id.xy), value);
}

[shader("compute")]
[numthreads(4, 4, 1)]
void storeTexelsUintMain(uint3 id : SV_DispatchThreadID)
{
    WriteUintRoot root = rojoRHI::root<WriteUintRoot>();
    rojoRHI::rwTexture2D<uint4>(root.view)[id.xy] = id.x < kEdge / 2 ? root.left : root.right;
}

[shader("compute")]
[numthreads(4, 4, 1)]
void writeTexelsUintMain(uint3 id : SV_DispatchThreadID)
{
    WriteUintRoot root = rojoRHI::root<WriteUintRoot>();
    rojoRHI::wTexture2D<uint4>(root.view).Store(id.xy, id.x < kEdge / 2 ? root.left : root.right);
}

// Every sample of each texel, read through `rojoRHI::readSample` at the element width of the format's channels: the
// `1` and `2` entries read one and two components and fill the missing ones with 0 for green and blue and 1 for alpha,
// matching the defaults `readSamplesMain` and `readSamplesUintMain` return.
[shader("compute")]
[numthreads(4, 4, 1)]
void readSamples1Main(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMS<float> view = rojoRHI::texture2DMS<float>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        float value = rojoRHI::readSample(view, id.xy, sample);
        rojoRHI::store<float4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, float4(value, 0, 0, 1));
    }
}

[shader("compute")]
[numthreads(4, 4, 1)]
void readSamples2Main(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMS<float2> view = rojoRHI::texture2DMS<float2>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        float2 value = rojoRHI::readSample(view, id.xy, sample);
        rojoRHI::store<float4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, float4(value, 0, 1));
    }
}

[shader("compute")]
[numthreads(4, 4, 1)]
void readSamplesMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMS<float4> view = rojoRHI::texture2DMS<float4>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        float4 value = rojoRHI::readSample(view, id.xy, sample);
        rojoRHI::store<float4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, value);
    }
}

// Every sample of each texel of layer `root.layer`, through the array overload of `rojoRHI::readSample`.
[shader("compute")]
[numthreads(4, 4, 1)]
void readLayerSamplesMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMSArray<float4> view = rojoRHI::texture2DMSArray<float4>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        float4 value = rojoRHI::readSample(view, id.xy, root.layer, sample);
        rojoRHI::store<float4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, value);
    }
}

[shader("compute")]
[numthreads(4, 4, 1)]
void readSamples1UintMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMS<uint> view = rojoRHI::texture2DMS<uint>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        uint value = rojoRHI::readSample(view, id.xy, sample);
        rojoRHI::store<uint4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, uint4(value, 0, 0, 1));
    }
}

[shader("compute")]
[numthreads(4, 4, 1)]
void readSamples2UintMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMS<uint2> view = rojoRHI::texture2DMS<uint2>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        uint2 value = rojoRHI::readSample(view, id.xy, sample);
        rojoRHI::store<uint4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, uint4(value, 0, 1));
    }
}

[shader("compute")]
[numthreads(4, 4, 1)]
void readSamplesUintMain(uint3 id : SV_DispatchThreadID)
{
    ReadRoot root = rojoRHI::root<ReadRoot>();
    Texture2DMS<uint4> view = rojoRHI::texture2DMS<uint4>(root.view);
    for (uint sample = 0; sample < root.samples; ++sample)
    {
        uint4 value = rojoRHI::readSample(view, id.xy, sample);
        rojoRHI::store<uint4>(root.output, texelIndex(id.xy) * kMaxSamples + sample, value);
    }
}

[shader("fragment")]
float4 colorFragmentMain() : SV_Target
{
    return rojoRHI::root<ColorRoot>().color;
}

[shader("fragment")]
uint4 colorFragmentUintMain() : SV_Target
{
    return rojoRHI::root<ColorUintRoot>().color;
}

// An identity per pixel, as a visibility target holds one: the root's first value plus the pixel's index.
[shader("fragment")]
uint4 identityFragmentMain(float4 position : SV_Position) : SV_Target
{
    uint2 pixel = uint2(position.xy);
    return uint4(rojoRHI::root<ColorUintRoot>().color.x + texelIndex(pixel), 0, 0, 0);
}
