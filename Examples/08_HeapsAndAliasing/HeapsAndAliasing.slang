import RojoRHI;

struct PatternRoot
{
    float2 targetSize;
    float time;
    uint pad;
};

struct CompositeRoot
{
    uint image;
    uint sampler;
    uint pad0;
    uint pad1;
};

struct FullscreenVaryings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenVaryings fullscreenVertex(rojoRHI::VertexIds ids)
{
    uint vertex = rojoRHI::vertexIndex(ids);
    // A full-screen triangle from the vertex index alone: uv (0, 0), (2, 0) and (0, 2) cover the screen.
    float2 uv = float2(float((vertex << 1) & 2), float(vertex & 2));

    FullscreenVaryings output;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    return output;
}

[shader("fragment")]
float4 ringsFragment(FullscreenVaryings input) : SV_Target
{
    PatternRoot root = rojoRHI::root<PatternRoot>();
    float2 centered = (input.uv - 0.5) * root.targetSize;
    float radius = length(centered) / min(root.targetSize.x, root.targetSize.y);
    float wave = 0.5 + 0.5 * sin(radius * 44.0 - root.time * 4.0);
    float3 warm = float3(0.95, 0.42, 0.12);
    float3 cool = float3(0.08, 0.16, 0.34);
    return float4(lerp(cool, warm, wave), 1.0);
}

[shader("fragment")]
float4 checkerFragment(FullscreenVaryings input) : SV_Target
{
    PatternRoot root = rojoRHI::root<PatternRoot>();
    float2 pixels = input.uv * root.targetSize + float2(root.time * 48.0, root.time * 28.0);
    int2 cell = int2(floor(pixels / 32.0));
    float checker = float((cell.x + cell.y) & 1);
    float3 light = float3(0.20, 0.82, 0.62);
    float3 dark = float3(0.06, 0.18, 0.20);
    return float4(lerp(dark, light, checker), 1.0);
}

float3 encodeSrgb(float3 linear)
{
    return select(linear <= 0.0031308, linear * 12.92, 1.055 * pow(linear, 1.0 / 2.4) - 0.055);
}

[shader("fragment")]
float4 compositeFragment(FullscreenVaryings input) : SV_Target
{
    CompositeRoot root = rojoRHI::root<CompositeRoot>();
    float3 color = rojoRHI::texture2D(root.image).Sample(rojoRHI::sampler(root.sampler), input.uv).rgb;
    // The swapchain's BGRA8Unorm images expect sRGB-encoded values, while the transient targets hold linear color.
    return float4(encodeSrgb(saturate(color)), 1.0);
}
