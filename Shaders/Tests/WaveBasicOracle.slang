//----------------------------------------------------------------------------------------------------------------------
/// @file WaveBasicOracle.slang
/// @brief Conformance compute entry for basic wave queries without ballot or arithmetic operations.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

static const uint kGroupSize = 128;
static const uint kInvalidLocal = 0xFFFFFFFFu;

struct WaveBasicRoot
{
    rojoRHI::Addr threads;
    rojoRHI::Addr firstCounts;
    rojoRHI::Addr firstLocals;
    uint pad0;
    uint pad1;
};

struct WaveBasicRecord
{
    uint laneCount;
    uint laneIndex;
    uint isFirst;
};

groupshared Atomic<uint> gFirstCount;
groupshared uint gFirstLocals[kGroupSize];

[shader("compute")]
[numthreads(kGroupSize, 1, 1)]
void waveBasicMain(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    WaveBasicRoot root = rojoRHI::root<WaveBasicRoot>();
    uint group = gid.x;
    uint local = gtid.x;
    uint global = group * kGroupSize + local;

    if (local == 0u)
    {
        gFirstCount.store(0u);
    }
    gFirstLocals[local] = kInvalidLocal;
    GroupMemoryBarrierWithGroupSync();

    uint laneCount = WaveGetLaneCount();
    uint laneIndex = WaveGetLaneIndex();
    bool isFirst = WaveIsFirstLane();
    if (isFirst)
    {
        uint slot = gFirstCount.add(1u);
        if (slot < kGroupSize)
        {
            gFirstLocals[slot] = local;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    WaveBasicRecord rec;
    rec.laneCount = laneCount;
    rec.laneIndex = laneIndex;
    rec.isFirst = isFirst ? 1u : 0u;
    rojoRHI::store<WaveBasicRecord>(root.threads, global, rec);
    rojoRHI::store<uint>(root.firstLocals, global, gFirstLocals[local]);
    if (local == 0u)
    {
        rojoRHI::store<uint>(root.firstCounts, group, gFirstCount.load());
    }
}
