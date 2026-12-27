//----------------------------------------------------------------------------------------------------------------------
/// @file WaveRuleProbe.slang
/// @brief Compile-only probe kernels for the D3D12 wave -O0 rule: one entry using only WaveIsFirstLane, and one
/// whose wave operation sits under ROJORHI_TARGET_HLSL alone.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct WaveRuleProbeRoot
{
    rojoRHI::Addr input;
    rojoRHI::Addr output;
};

[shader("compute")]
[numthreads(64, 1, 1)]
void firstLaneOnlyMain(uint3 tid : SV_DispatchThreadID)
{
    WaveRuleProbeRoot root = rojoRHI::root<WaveRuleProbeRoot>();
    uint value = WaveIsFirstLane() ? 1u : 0u;
    rojoRHI::store<uint>(root.output, tid.x, value);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void hlslOnlyWaveMain(uint3 tid : SV_DispatchThreadID)
{
    WaveRuleProbeRoot root = rojoRHI::root<WaveRuleProbeRoot>();
    uint value = rojoRHI::load<uint>(root.input, tid.x);
#if defined(ROJORHI_TARGET_HLSL)
    uint result = WaveActiveSum(value);
#else
    uint result = value;
#endif
    rojoRHI::store<uint>(root.output, tid.x, result);
}
