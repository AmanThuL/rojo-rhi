//----------------------------------------------------------------------------------------------------------------------
/// @file AbiMesh.slang
/// @brief Conformance entries: `drawId` from a task entry, passed in its payload to a mesh entry whose three threads
/// each write their own vertex, so a packaged size other than 1 1 1 is exercised. `meshPortableMain` reads the
/// identifier from the payload alone, the portable form (ADR 0051), and places a triangle over pixel `drawId` of a 16
/// by 16 target, which `fragmentMain` fills; a thread that wrote nothing leaves its pixel uncovered. `meshMain` also
/// calls `rojoRHI::drawId` under a task stage, the deprecated form, which Metal 4 and D3D12 run and Vulkan refuses.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct TaskPayload
{
    uint drawId;
};

struct MeshVertex
{
    float4 position : SV_Position;
};

// The portable entry's target edge in pixels.
static const uint kTargetEdge = 16;

[shader("amplification")]
[numthreads(1, 1, 1)]
void taskMain()
{
    TaskPayload payload;
    payload.drawId = rojoRHI::drawId();
    DispatchMesh(1, 1, 1, payload);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void meshMain(
    uint thread : SV_GroupThreadID,
    in payload TaskPayload payload,
    out vertices MeshVertex vertices[3],
    out indices uint3 triangles[1])
{
    SetMeshOutputCounts(3, 1);
    MeshVertex vertex;
    vertex.position = float4(float(rojoRHI::drawId() + payload.drawId), float(thread), 0, 1);
    vertices[thread] = vertex;
    if (thread == 0)
    {
        triangles[0] = uint3(0, 1, 2);
    }
}

// The clip-space position of `corner` of a triangle over pixel `cell` of the target: it covers that pixel's centre and
// no other, winding clockwise in clip space, as in `MeshOracle.slang`.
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

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void meshPortableMain(
    uint thread : SV_GroupThreadID,
    in payload TaskPayload payload,
    out vertices MeshVertex vertices[3],
    out indices uint3 triangles[1])
{
    SetMeshOutputCounts(3, 1);
    MeshVertex vertex;
    vertex.position = cellCorner(payload.drawId, thread);
    vertices[thread] = vertex;
    if (thread == 0)
    {
        triangles[0] = uint3(0, 1, 2);
    }
}

[shader("fragment")]
float4 fragmentMain() : SV_Target
{
    return float4(1.0, 1.0, 1.0, 1.0);
}
