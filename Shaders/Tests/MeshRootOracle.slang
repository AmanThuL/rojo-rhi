//----------------------------------------------------------------------------------------------------------------------
/// @file MeshRootOracle.slang
/// @brief Conformance mesh oracle that reads the root in each stage: the task entry samples a view through a sampler
/// at the texel the draw identifier chooses and adds a bias from the root, the mesh entry shifts its pixel by a root
/// value, and the fragment entry adds a third. So an entry sees what the backend binds at `buffer(0)` to `buffer(3)` of
/// its own stage. Each task group places one small triangle over a pixel of a 256 by 256 target, as `MeshOracle` does.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

// The target's edge in pixels, the cells one task group advances, and the texels of the sampled row.
static const uint kTargetEdge = 256;
static const uint kGroupCells = 16384;
static const uint kRowTexels = 16;

struct MeshRoot
{
    uint view;         // A 16 by 1 `R32Float` view whose texel `i` holds a whole number.
    uint sampler;      // A nearest sampler.
    uint taskBias;     // Added by the task entry to the sampled value.
    uint meshShift;    // Added by the mesh entry to the pixel's cell.
    uint fragmentBias; // Added by the fragment entry to the group.
    uint pad0;
    uint pad1;
    uint pad2;
};

struct RootPayload
{
    uint drawId;
    uint group;
    uint value;
};

struct RootMeshVertex
{
    float4 position : SV_Position;
};

// The largest task value plus one: the value rides in the triangle's depth as `value / kValueScale`, which is exact
// in float and stays in [0, 1) below it.
static const uint kValueScale = 1024;

// The fragment entry decodes what the position carries, as in `MeshOracle.slang`. A user-defined per-primitive output
// read by a fragment stage is not part of the ABI (ADR 0051), and a per-vertex one loses its user semantic in MSL under
// the pinned Slang (#61). The identifier and group come from the pixel, `floor(SV_Position.xy)` less the root's
// `meshShift`; the task's value from the depth, `round(SV_Position.z * kValueScale)`, which holds only while the pass
// maps clip-space z to [0, 1] unchanged: a full-range viewport and no depth target.
struct RootFragmentInput
{
    float4 position : SV_Position;
};

// The clip-space position of `corner` of the triangle over pixel `cell`, as in `MeshOracle.slang`.
float4 cellCorner(uint cell, uint corner)
{
    float2 pixel = float2(float(cell % kTargetEdge) + 0.5, float(cell / kTargetEdge) + 0.5);
    if (corner == 0)
    {
        pixel += float2(-0.4, -0.4);
    }
    else if (corner == 1)
    {
        pixel += float2(0.8, -0.4);
    }
    else
    {
        pixel += float2(-0.4, 0.8);
    }
    float scale = 2.0 / float(kTargetEdge);
    return float4(pixel.x * scale - 1.0, 1.0 - pixel.y * scale, 0.0, 1.0);
}

[shader("amplification")]
[numthreads(1, 1, 1)]
void rootTaskMain(uint3 group : SV_GroupID)
{
    MeshRoot root = rojoRHI::root<MeshRoot>();
    uint drawId = rojoRHI::drawId();
    float2 uv = float2((float(drawId % kRowTexels) + 0.5) / float(kRowTexels), 0.5);
    float texel = rojoRHI::texture2D(root.view).SampleLevel(rojoRHI::sampler(root.sampler), uv, 0.0).x;
    RootPayload payload;
    payload.drawId = drawId;
    payload.group = group.x;
    payload.value = root.taskBias + uint(texel);
    DispatchMesh(1, 1, 1, payload);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(1, 1, 1)]
void rootMeshMain(
    in payload RootPayload payload,
    out vertices RootMeshVertex vertices[3],
    out indices uint3 triangles[1])
{
    SetMeshOutputCounts(3, 1);
    MeshRoot root = rojoRHI::root<MeshRoot>();
    uint cell = payload.drawId + root.meshShift + kGroupCells * payload.group;
    for (uint corner = 0; corner < 3; ++corner)
    {
        RootMeshVertex vertex;
        vertex.position = cellCorner(cell, corner);
        vertex.position.z = float(payload.value) / float(kValueScale);
        vertices[corner] = vertex;
    }
    triangles[0] = uint3(0, 1, 2);
}

[shader("fragment")]
float4 rootFragmentMain(RootFragmentInput input) : SV_Target
{
    MeshRoot root = rojoRHI::root<MeshRoot>();
    // Rounded, never truncated: interpolation may land a constant a rounding error below the whole number.
    uint2 pixel = uint2(floor(input.position.xy));
    uint placed = pixel.x + kTargetEdge * pixel.y - root.meshShift;
    uint drawId = placed % kGroupCells;
    uint group = placed / kGroupCells;
    uint value = uint(round(input.position.z * float(kValueScale)));
    return float4(float(drawId + 1), float(value), float(group + 1 + root.fragmentBias), 1.0);
}
