//----------------------------------------------------------------------------------------------------------------------
/// @file WaveOracle.slang
/// @brief Conformance wave oracle: two compute entries of one file that read their lane count and lane index through one
/// helper, so that each entry after the first must get inputs of its own. Each thread stores, at its global index, its
/// wave's lane count, its lane index, the global index of its wave's first lane and whether it is that lane, all at the
/// entry's start, where every thread of a wave takes part. The root names the output address.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct WaveRoot
{
    rojoRHI::Addr output;
};

uint4 waveRecord(uint thread)
{
    return uint4(WaveGetLaneCount(), WaveGetLaneIndex(), WaveReadLaneFirst(thread), WaveIsFirstLane() ? 1 : 0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void firstWaveMain(uint3 id : SV_DispatchThreadID)
{
    WaveRoot root = rojoRHI::root<WaveRoot>();
    rojoRHI::store<uint4>(root.output, id.x, waveRecord(id.x));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void secondWaveMain(uint3 id : SV_DispatchThreadID)
{
    WaveRoot root = rojoRHI::root<WaveRoot>();
    rojoRHI::store<uint4>(root.output, id.x, waveRecord(id.x));
}
