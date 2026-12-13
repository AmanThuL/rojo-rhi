import RojoRHI;

struct DrawRoot
{
    float4 viewProj0;
    float4 viewProj1;
    float4 viewProj2;
    float4 viewProj3;
    float4 cameraPos;
    float4 fogColorEnd;
    rojoRHI::Addr levels;
    rojoRHI::Addr residency;
    rojoRHI::Addr feedback;
    uint texture;
    uint floorLevel;
    uint mipCount;
    uint textureSize;
    uint tileWidth;
    uint tileHeight;
    uint feedbackMask;
    float planeSize;
    uint pad0;
    uint pad1;
};

// Matches LevelInfo of Streaming.h.
struct LevelInfo
{
    uint base;
    uint tilesX;
    uint tilesY;
    uint pad;
};

struct Varyings
{
    float4 position : SV_Position;
    float3 world : WORLDPOS;
    float2 uv : UV;
};

float4 transform(DrawRoot root, float4 p)
{
    return float4(dot(root.viewProj0, p), dot(root.viewProj1, p), dot(root.viewProj2, p), dot(root.viewProj3, p));
}

// The ground is a square of two triangles in the plane y = 0, centered on the origin, from the vertex index alone.
[shader("vertex")]
Varyings groundVertex(rojoRHI::VertexIds ids)
{
    DrawRoot root = rojoRHI::root<DrawRoot>();
    uint vertex = rojoRHI::vertexIndex(ids);
    // The corner of each of the six vertices, three bits apiece: 0, 1, 2, then 2, 1, 3. Bit 0 of a corner is x, bit 1 is z.
    uint corner = (103560u >> (vertex * 3u)) & 7u;
    float2 uv = float2(float(corner & 1u), float(corner >> 1u));

    Varyings output;
    output.world = float3((uv.x - 0.5) * root.planeSize, 0.0, (uv.y - 0.5) * root.planeSize);
    output.position = transform(root, float4(output.world, 1.0));
    output.uv = uv;
    return output;
}

// The index, in the residency and feedback tables, of the tile of `level` that holds `uv`.
uint tileIndex(DrawRoot root, uint level, float2 uv)
{
    LevelInfo info = rojoRHI::load<LevelInfo>(root.levels, level);
    float levelSize = float(max(1u, root.textureSize >> level));
    uint2 texel = min(uint2(uv * levelSize), uint2(uint(levelSize) - 1u));
    uint2 tile = texel / uint2(root.tileWidth, root.tileHeight);
    return info.base + tile.y * info.tilesX + tile.x;
}

float3 sampleGround(Varyings input, DrawRoot root)
{
    // The footprint of this pixel in texels of mip 0, from the derivatives of the texel position.
    float2 texel = input.uv * float(root.textureSize);
    float2 dx = ddx(texel);
    float2 dy = ddy(texel);
    float lengthX = length(dx);
    float lengthY = length(dy);
    // The ground is seen at a grazing angle, where one axis of the footprint is many times the other. Taking the longer one
    // would blur the whole ground; this takes the shorter, widened up to eight times, as an anisotropic filter's level does.
    float footprint = max(min(lengthX, lengthY), max(lengthX, lengthY) / 8.0);
    float lod = log2(max(footprint, 1.0));
    // Clamp in float before converting, and send a footprint that is not finite to the coarsest level.
    float coarsest = float(root.mipCount - 1u);
    uint wanted = (isnan(footprint) || isinf(footprint)) ? root.mipCount - 1u : uint(clamp(lod + 0.5, 0.0, coarsest));

    float2 uv = saturate(input.uv);
    uint level = wanted;
    if (wanted < root.floorLevel)
    {
        uint2 pixel = uint2(input.position.xy);
        if (((pixel.x & root.feedbackMask) | (pixel.y & root.feedbackMask)) == 0u)
        {
            // Ask for the tile that fits this pixel and every coarser one above it: they are what the pixel falls back to
            // while the finer ones stream in, and what keeps those resident. Several pixels add to the same entry; the CPU tests for nonzero.
            for (uint l = wanted; l < root.floorLevel; ++l)
            {
                uint previous = rojoRHI::atomicAdd(root.feedback, tileIndex(root, l, uv), 1u);
                // Whoever marked this tile first marked every coarser one too, so the rest of the walk is done.
                if (previous != 0u)
                {
                    break;
                }
            }
        }

        // Walk up to the first level whose tile is resident. The floor is always resident, so the walk ends.
        while (level < root.floorLevel && rojoRHI::load<uint>(root.residency, tileIndex(root, level, uv)) == 0u)
        {
            ++level;
        }
    }

    // Point sampling of the very texel the residency check looked at: the same clamped texel as tileIndex, fetched at the
    // chosen level. A filtered sample at a tile's edge would read the next tile's texels, which may be unmapped, and one
    // at a texel boundary could land in a tile the check did not test.
    float levelSize = float(max(1u, root.textureSize >> level));
    uint2 texelAtLevel = min(uint2(uv * levelSize), uint2(uint(levelSize) - 1u));
    return rojoRHI::texture2D(root.texture).Load(int3(int2(texelAtLevel), int(level))).rgb;
}

[shader("fragment")]
float4 groundFragment(Varyings input) : SV_Target
{
    DrawRoot root = rojoRHI::root<DrawRoot>();
    float3 color = sampleGround(input, root);

    float distance = length(input.world - root.cameraPos.xyz);
    float fog = saturate((distance - root.cameraPos.w) / (root.fogColorEnd.w - root.cameraPos.w));
    return float4(lerp(color, root.fogColorEnd.rgb, fog * fog), 1.0);
}
