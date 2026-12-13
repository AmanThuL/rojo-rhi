import RojoRHI;

struct PresentRoot
{
    uint image;
    uint sampler;
    uint pad0;
    uint pad1;
};

struct Mat4
{
    float4 r0;
    float4 r1;
    float4 r2;
    float4 r3;
};

struct MotionRoot
{
    float4 toCurrent0;
    float4 toCurrent1;
    float4 toCurrent2;
    float4 toCurrent3;
    float4 toPrevious0;
    float4 toPrevious1;
    float4 toPrevious2;
    float4 toPrevious3;
    uint depth;
    uint pad0;
    float2 size;
};

struct PresentVaryings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
PresentVaryings presentVertex(rojoRHI::VertexIds ids)
{
    uint vertex = rojoRHI::vertexIndex(ids);
    // A full-screen triangle from the vertex index alone: uv (0, 0), (2, 0) and (0, 2) cover the screen.
    float2 uv = float2(float((vertex << 1) & 2), float(vertex & 2));

    PresentVaryings output;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    return output;
}

[shader("fragment")]
float4 presentFragment(PresentVaryings input) : SV_Target
{
    PresentRoot root = rojoRHI::root<PresentRoot>();
    float3 color = rojoRHI::texture2D(root.image).Sample(rojoRHI::sampler(root.sampler), input.uv).rgb;
    // The scene's values are already what the swapchain's BGRA8Unorm images take, as in 10: copied unchanged.
    return float4(color, 1.0);
}

float4 transform(Mat4 m, float4 p)
{
    return float4(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p), dot(m.r3, p));
}

// Each pixel's motion from the depth alone: the pixel's clip position (the jittered one the depth was rasterized at) is carried
// to this frame's and to the last frame's unjittered clip space by two matrices the CPU builds, then the difference of the two
// NDC positions is taken. The scene is static, so the camera is all that moves.
[shader("fragment")]
float2 motionFragment(PresentVaryings input) : SV_Target
{
    MotionRoot root = rojoRHI::root<MotionRoot>();
    float depth = rojoRHI::texture2D<float>(root.depth).Load(int3(int2(input.position.xy), 0));
    // Texel centres count down and NDC y up.
    float2 ndc = float2(2.0 * input.position.x / root.size.x - 1.0, 1.0 - 2.0 * input.position.y / root.size.y);
    float4 clip = float4(ndc, depth, 1.0);
    Mat4 toCurrent = { root.toCurrent0, root.toCurrent1, root.toCurrent2, root.toCurrent3 };
    Mat4 toPrevious = { root.toPrevious0, root.toPrevious1, root.toPrevious2, root.toPrevious3 };
    float4 current = transform(toCurrent, clip);
    float4 previous = transform(toPrevious, clip);
    // A point on or behind last frame's camera plane (after a long pause, say) has no position there: dividing by its w would give
    // Inf, NaN or a sign-flipped vector. It gets zero motion, a finite value the upscaler's depth and color checks reject history for,
    // and the divide is skipped. A w just above the guard can still be huge, so the result is clamped to a finite range RG16Float holds.
    if (previous.w <= 1.0e-4 || current.w <= 1.0e-4)
    {
        return float2(0.0, 0.0);
    }
    // From the current position to the previous one, NDC to input pixels with y down, as the upscaler reads it.
    float2 motion = (previous.xy / previous.w - current.xy / current.w) * float2(0.5, -0.5) * root.size;
    return clamp(motion, -4096.0, 4096.0);
}
