//----------------------------------------------------------------------------------------------------------------------
/// @file ColorReadOracle.slang
/// @brief Conformance color-read oracle: a fullscreen triangle and fragment entries that write a root or per-pixel
/// color, read one or two color attachments of the open pass directly or through an inlined helper, store a read color
/// by address at the fragment's pixel, read and discard attachment 0, or sample a texture.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct ColorRoot
{
    float4 color;
};

struct ReadStoreRoot
{
    rojoRHI::Addr destination;
    uint edge;
    uint pad;
};

// A fragment writing an attachment other than 0 returns a struct carrying both `vk::location(n)` and `SV_Target<n>` so
// SPIR-V, Metal and D3D12 all target that attachment.
struct Target1Out
{
    [[vk::location(1)]] float4 color : SV_Target1;
};

struct Target2Out
{
    [[vk::location(2)]] float4 color : SV_Target2;
};

// Inlined into its calling fragment entry: Metal turns a color read into a fragment input parameter.
[ForceInline]
float4 readAttachment0()
{
    return rojoRHI::readColorAttachment<0>();
}

[shader("vertex")]
float4 fullscreenVertexMain(rojoRHI::VertexIds ids) : SV_Position
{
    // One triangle over the whole target.
    uint corner = rojoRHI::vertexIndex(ids) % 3;
    float2 uv = float2(float((corner << 1) & 2), float(corner & 2));
    return float4(uv * 2.0 - 1.0, 0.0, 1.0);
}

// Writes the root's constant color to target 0 and reads no color attachment.
[shader("fragment")]
float4 writeColorFragmentMain() : SV_Target
{
    return rojoRHI::root<ColorRoot>().color;
}

// Reads attachment 0 at this pixel and stores the value into the root's buffer, writing no color target.
[shader("fragment")]
void readStoreFragmentMain(float4 position : SV_Position)
{
    ReadStoreRoot root = rojoRHI::root<ReadStoreRoot>();
    uint cell = uint(position.y) * root.edge + uint(position.x);
    float4 value = rojoRHI::readColorAttachment<0>();
    rojoRHI::store<float4>(root.destination, cell, value);
}

// Reads attachments 0 and 1 and writes their sum to target 2.
[shader("fragment")]
Target2Out readTwoWriteTarget2FragmentMain()
{
    Target2Out output;
    output.color = rojoRHI::readColorAttachment<0>() + rojoRHI::readColorAttachment<1>();
    return output;
}

// Reads attachment 0 through a [ForceInline] helper and writes target 1.
[shader("fragment")]
Target1Out readHelperFragmentMain()
{
    Target1Out output;
    output.color = readAttachment0();
    return output;
}

// Calls readColorAttachment<0>() and ignores its result.
[shader("fragment")]
Target1Out readIgnoreFragmentMain()
{
    rojoRHI::readColorAttachment<0>();
    Target1Out output;
    output.color = float4(0.25, 0.5, 0.75, 1.0);
    return output;
}

struct PixelColorRoot
{
    uint edge;
    uint seed;
    uint pad0;
    uint pad1;
};

struct SampleRoot
{
    uint view;
    uint sampler;
    uint edge;
    uint pad;
};

// Exact multiples of 1/256 in [1/256, 255/256], distinct per pixel for edge * edge <= 255.
[ForceInline]
float4 pixelColor(uint2 pixel, uint edge, uint seed)
{
    uint base = pixel.y * edge + pixel.x + seed;
    uint r = ((base * 37u + 17u) % 255u) + 1u;
    uint g = ((base * 73u + 53u) % 255u) + 1u;
    uint b = ((base * 131u + 97u) % 255u) + 1u;
    uint a = ((base * 29u + 211u) % 255u) + 1u;
    return float4(float(r), float(g), float(b), float(a)) * (1.0 / 256.0);
}

// Writes a per-pixel color computed from the root's edge and seed to target 0.
[shader("fragment")]
float4 writePixelColorFragmentMain(float4 position : SV_Position) : SV_Target
{
    PixelColorRoot root = rojoRHI::root<PixelColorRoot>();
    return pixelColor(uint2(position.xy), root.edge, root.seed);
}

// Writes a per-pixel color computed from the root's edge and seed to target 1.
[shader("fragment")]
Target1Out writePixelColorTarget1FragmentMain(float4 position : SV_Position)
{
    PixelColorRoot root = rojoRHI::root<PixelColorRoot>();
    Target1Out output;
    output.color = pixelColor(uint2(position.xy), root.edge, root.seed);
    return output;
}

// Samples the texture at this fragment's pixel center and writes target 0.
[shader("fragment")]
float4 sampleColorFragmentMain(float4 position : SV_Position) : SV_Target
{
    SampleRoot root = rojoRHI::root<SampleRoot>();
    float2 uv = position.xy / float(root.edge);
    return rojoRHI::texture2D(root.view).SampleLevel(rojoRHI::sampler(root.sampler), uv, 0);
}

// Reads attachments 1 and 3 at this pixel and stores a1 + 2 * a3 into the root's buffer, writing no color target.
[shader("fragment")]
void readOneAndThreeStoreFragmentMain(float4 position : SV_Position)
{
    ReadStoreRoot root = rojoRHI::root<ReadStoreRoot>();
    uint cell = uint(position.y) * root.edge + uint(position.x);
    float4 value = rojoRHI::readColorAttachment<1>() + 2.0 * rojoRHI::readColorAttachment<3>();
    rojoRHI::store<float4>(root.destination, cell, value);
}

// Reads attachment 2 at this pixel and stores it into the root's buffer, writing no color target.
[shader("fragment")]
void readTwoStoreFragmentMain(float4 position : SV_Position)
{
    ReadStoreRoot root = rojoRHI::root<ReadStoreRoot>();
    uint cell = uint(position.y) * root.edge + uint(position.x);
    float4 value = rojoRHI::readColorAttachment<2>();
    rojoRHI::store<float4>(root.destination, cell, value);
}
