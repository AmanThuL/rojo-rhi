//----------------------------------------------------------------------------------------------------------------------
/// @file AbiVertex.slang
/// @brief Conformance vertex entry that stores what it was given: it writes `(vertexIndex, instanceIndex, drawId)`
/// at `(drawId - lowestDraw) * verticesPerDraw + instance * verticesPerInstance + vertexIndex - lowestVertex`, so a
/// rasterization-disabled draw can be read back, and several draws of one root can each store to a region of their own,
/// a draw outside those regions storing nothing.
/// The function is void, which Metal accepts with writable resources; the fragment entry lives in `AbiFragment.slang`.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct VertexRoot
{
    rojoRHI::Addr output;
    uint lowestVertex; // The smallest vertexIndex the draw yields.
    uint verticesPerInstance;
    uint lowestDraw;      // The smallest drawId drawn.
    uint verticesPerDraw; // The cells between two draws' regions; 0 puts every draw in one region.
    uint drawCount;       // The regions `output` holds; unused when verticesPerDraw is 0.
    uint pad;
};

[shader("vertex")]
void vertexMain(rojoRHI::VertexIds ids)
{
    VertexRoot root = rojoRHI::root<VertexRoot>();
    uint vertex = rojoRHI::vertexIndex(ids);
    uint instance = rojoRHI::instanceIndex(ids);
    uint draw = rojoRHI::drawId(ids);
    // Unsigned, so a drawId below lowestDraw is caught too; either would store outside the regions.
    if (root.verticesPerDraw != 0 && draw - root.lowestDraw >= root.drawCount)
    {
        return;
    }
    uint index = (draw - root.lowestDraw) * root.verticesPerDraw + instance * root.verticesPerInstance + vertex - root.lowestVertex;
    rojoRHI::store<uint4>(root.output, index, uint4(vertex, instance, draw, 0));
}
