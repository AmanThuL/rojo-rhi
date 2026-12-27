//----------------------------------------------------------------------------------------------------------------------
/// @file WaveArrivalOracle.slang
/// @brief Conformance compute entry for wave participation at entry start, after divergent branches and after a barrier.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

static const uint kGroupSize = 128;

struct ArrivalRoot
{
    rojoRHI::Addr input;
    rojoRHI::Addr totals;
    rojoRHI::Addr branchOut;
    rojoRHI::Addr records;
};

struct ArrivalRecord
{
    uint countStart;
    uint leaderStart;
    uint isFirstStart;

    uint countAfterFlagBranch;
    uint leaderAfterFlagBranch;
    uint isFirstAfterFlagBranch;
    uint tookFlagBranch;
    uint flagBranchSum;

    uint countAfterLaneBranch;
    uint leaderAfterLaneBranch;
    uint isFirstAfterLaneBranch;
    uint tookLaneBranch;
    uint laneBranchSum;

    uint countAfterBarrier;
    uint leaderAfterBarrier;
    uint isFirstAfterBarrier;

    uint laneIndex;
    uint neighbour;
};

groupshared uint gArrivalScratch[kGroupSize];

[shader("compute")]
[numthreads(kGroupSize, 1, 1)]
void arrivalMain(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    ArrivalRoot root = rojoRHI::root<ArrivalRoot>();
    uint group = gid.x;
    uint local = gtid.x;
    uint global = group * kGroupSize + local;

    // Entry start, before any branch or barrier.
    uint laneIndex = WaveGetLaneIndex();
    uint countStart = WaveActiveSum(1u);
    uint leaderStart = WaveReadLaneFirst(local);
    uint isFirstStart = WaveIsFirstLane() ? 1u : 0u;
    if (isFirstStart != 0u)
    {
        rojoRHI::atomicAdd(root.totals, group * 4u + 0u, countStart);
    }

    // Half-group branch driven by per-thread input data, followed by reconvergence outside it.
    uint flag = rojoRHI::load<uint>(root.input, global);
    uint value = flag;
    uint tookFlagBranch = 0u;
    if ((flag & 1u) != 0u)
    {
        tookFlagBranch = 1u;
        value = flag * 3u + 1u;
        rojoRHI::store<uint>(root.branchOut, global, value);
    }
    gArrivalScratch[local] = value;

    // After the half-group branch, outside it, with no barrier.
    uint countAfterFlagBranch = WaveActiveSum(1u);
    uint leaderAfterFlagBranch = WaveReadLaneFirst(local);
    uint isFirstAfterFlagBranch = WaveIsFirstLane() ? 1u : 0u;
    uint flagBranchSum = WaveActiveSum(tookFlagBranch);
    if (isFirstAfterFlagBranch != 0u)
    {
        rojoRHI::atomicAdd(root.totals, group * 4u + 1u, countAfterFlagBranch);
    }

    // Wave-relative branch so every wave with more than one active lane has mixed participation.
    uint tookLaneBranch = 0u;
    if ((WaveGetLaneIndex() & 1u) == 0u)
    {
        tookLaneBranch = 1u;
        gArrivalScratch[local] = value * 5u + 3u;
    }

    // After the wave-relative branch, outside it, with no barrier.
    uint countAfterLaneBranch = WaveActiveSum(1u);
    uint leaderAfterLaneBranch = WaveReadLaneFirst(local);
    uint isFirstAfterLaneBranch = WaveIsFirstLane() ? 1u : 0u;
    uint laneBranchSum = WaveActiveSum(tookLaneBranch);
    if (isFirstAfterLaneBranch != 0u)
    {
        rojoRHI::atomicAdd(root.totals, group * 4u + 2u, countAfterLaneBranch);
    }

    GroupMemoryBarrierWithGroupSync();

    // After GroupMemoryBarrierWithGroupSync().
    uint countAfterBarrier = WaveActiveSum(1u);
    uint leaderAfterBarrier = WaveReadLaneFirst(local);
    uint isFirstAfterBarrier = WaveIsFirstLane() ? 1u : 0u;
    if (isFirstAfterBarrier != 0u)
    {
        rojoRHI::atomicAdd(root.totals, group * 4u + 3u, countAfterBarrier);
    }

    // Read a neighbour's shared slot after the barrier so the compiler keeps both branches and the barrier.
    uint neighbour = gArrivalScratch[(local + 1u) % kGroupSize];
    ArrivalRecord rec;
    rec.countStart = countStart;
    rec.leaderStart = leaderStart;
    rec.isFirstStart = isFirstStart;

    rec.countAfterFlagBranch = countAfterFlagBranch;
    rec.leaderAfterFlagBranch = leaderAfterFlagBranch;
    rec.isFirstAfterFlagBranch = isFirstAfterFlagBranch;
    rec.tookFlagBranch = tookFlagBranch;
    rec.flagBranchSum = flagBranchSum;

    rec.countAfterLaneBranch = countAfterLaneBranch;
    rec.leaderAfterLaneBranch = leaderAfterLaneBranch;
    rec.isFirstAfterLaneBranch = isFirstAfterLaneBranch;
    rec.tookLaneBranch = tookLaneBranch;
    rec.laneBranchSum = laneBranchSum;

    rec.countAfterBarrier = countAfterBarrier;
    rec.leaderAfterBarrier = leaderAfterBarrier;
    rec.isFirstAfterBarrier = isFirstAfterBarrier;

    rec.laneIndex = laneIndex;
    rec.neighbour = neighbour;
    rojoRHI::store<ArrivalRecord>(root.records, global, rec);
}
