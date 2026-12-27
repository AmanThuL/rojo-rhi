//----------------------------------------------------------------------------------------------------------------------
/// @file WaveOpsOracle.slang
/// @brief Conformance compute entry for wave ballot and arithmetic operations across any wave size and partial waves.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

static const uint kGroupSize = 128;

struct WaveRoot
{
    rojoRHI::Addr input;
    rojoRHI::Addr output;
};

struct WaveInput
{
    uint u;
    int s;
    float f;
    uint u3x;
    uint u3y;
    uint u3z;
    int i3x;
    int i3y;
    int i3z;
    float f4x;
    float f4y;
    float f4z;
    float f4w;
    uint prefixCond;
    uint variedCond;
    uint sparseCond;
    uint allFalseCond;
    uint allTrueCond;
};

struct WaveRecord
{
    uint laneCount;
    uint laneIndex;
    uint isFirst;
    uint leader;

    uint firstU;
    int firstS;
    float firstF;
    uint firstU3x;
    uint firstU3y;
    uint firstU3z;
    int firstI3x;
    int firstI3y;
    int firstI3z;
    float firstF4x;
    float firstF4y;
    float firstF4z;
    float firstF4w;

    uint sumU;
    int sumS;
    float sumF;
    uint sumU3x;
    uint sumU3y;
    uint sumU3z;
    int sumI3x;
    int sumI3y;
    int sumI3z;
    float sumF4x;
    float sumF4y;
    float sumF4z;
    float sumF4w;

    uint prefixU;
    int prefixS;
    float prefixF;
    uint prefixU3x;
    uint prefixU3y;
    uint prefixU3z;
    int prefixI3x;
    int prefixI3y;
    int prefixI3z;
    float prefixF4x;
    float prefixF4y;
    float prefixF4z;
    float prefixF4w;
    uint prefixCount;

    uint variedCount;
    uint sparseCount;
    uint allFalseCount;
    uint allTrueCount;
};

[shader("compute")]
[numthreads(kGroupSize, 1, 1)]
void waveOpsMain(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    WaveRoot root = rojoRHI::root<WaveRoot>();
    uint local = gtid.x;
    uint global = gid.x * kGroupSize + local;
    WaveInput inp = rojoRHI::load<WaveInput>(root.input, global);

    uint3 u3 = uint3(inp.u3x, inp.u3y, inp.u3z);
    int3 i3 = int3(inp.i3x, inp.i3y, inp.i3z);
    float4 f4 = float4(inp.f4x, inp.f4y, inp.f4z, inp.f4w);

    uint laneCount = WaveGetLaneCount();
    uint laneIndex = WaveGetLaneIndex();
    uint isFirst = WaveIsFirstLane() ? 1u : 0u;
    uint leader = WaveReadLaneFirst(local);

    uint firstU = WaveReadLaneFirst(inp.u);
    int firstS = WaveReadLaneFirst(inp.s);
    float firstF = WaveReadLaneFirst(inp.f);
    uint3 firstU3 = WaveReadLaneFirst(u3);
    int3 firstI3 = WaveReadLaneFirst(i3);
    float4 firstF4 = WaveReadLaneFirst(f4);

    uint sumU = WaveActiveSum(inp.u);
    int sumS = WaveActiveSum(inp.s);
    float sumF = WaveActiveSum(inp.f);
    uint3 sumU3 = WaveActiveSum(u3);
    int3 sumI3 = WaveActiveSum(i3);
    float4 sumF4 = WaveActiveSum(f4);

    uint prefixU = WavePrefixSum(inp.u);
    int prefixS = WavePrefixSum(inp.s);
    float prefixF = WavePrefixSum(inp.f);
    uint3 prefixU3 = WavePrefixSum(u3);
    int3 prefixI3 = WavePrefixSum(i3);
    float4 prefixF4 = WavePrefixSum(f4);
    uint prefixCount = WavePrefixSum((inp.prefixCond != 0u) ? 1u : 0u);

    uint variedCount = WaveActiveCountBits(inp.variedCond != 0u);
    uint sparseCount = WaveActiveCountBits(inp.sparseCond != 0u);
    uint allFalseCount = WaveActiveCountBits(inp.allFalseCond != 0u);
    uint allTrueCount = WaveActiveCountBits(inp.allTrueCond != 0u);

    WaveRecord rec;
    rec.laneCount = laneCount;
    rec.laneIndex = laneIndex;
    rec.isFirst = isFirst;
    rec.leader = leader;

    rec.firstU = firstU;
    rec.firstS = firstS;
    rec.firstF = firstF;
    rec.firstU3x = firstU3.x;
    rec.firstU3y = firstU3.y;
    rec.firstU3z = firstU3.z;
    rec.firstI3x = firstI3.x;
    rec.firstI3y = firstI3.y;
    rec.firstI3z = firstI3.z;
    rec.firstF4x = firstF4.x;
    rec.firstF4y = firstF4.y;
    rec.firstF4z = firstF4.z;
    rec.firstF4w = firstF4.w;

    rec.sumU = sumU;
    rec.sumS = sumS;
    rec.sumF = sumF;
    rec.sumU3x = sumU3.x;
    rec.sumU3y = sumU3.y;
    rec.sumU3z = sumU3.z;
    rec.sumI3x = sumI3.x;
    rec.sumI3y = sumI3.y;
    rec.sumI3z = sumI3.z;
    rec.sumF4x = sumF4.x;
    rec.sumF4y = sumF4.y;
    rec.sumF4z = sumF4.z;
    rec.sumF4w = sumF4.w;

    rec.prefixU = prefixU;
    rec.prefixS = prefixS;
    rec.prefixF = prefixF;
    rec.prefixU3x = prefixU3.x;
    rec.prefixU3y = prefixU3.y;
    rec.prefixU3z = prefixU3.z;
    rec.prefixI3x = prefixI3.x;
    rec.prefixI3y = prefixI3.y;
    rec.prefixI3z = prefixI3.z;
    rec.prefixF4x = prefixF4.x;
    rec.prefixF4y = prefixF4.y;
    rec.prefixF4z = prefixF4.z;
    rec.prefixF4w = prefixF4.w;
    rec.prefixCount = prefixCount;

    rec.variedCount = variedCount;
    rec.sparseCount = sparseCount;
    rec.allFalseCount = allFalseCount;
    rec.allTrueCount = allTrueCount;
    rojoRHI::store<WaveRecord>(root.output, global, rec);
}
