//----------------------------------------------------------------------------------------------------------------------
/// @file BarrierOracle.slang
/// @brief Barrier oracles delayedFillMain and delayedBufferFillMain spin before writing a storage texel or a buffer word.
/// The delayed writes can outlast later work if a barrier fails to wait for them.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct DelayRoot
{
    uint view;
    uint spins;
    uint mask;
    uint pad;
    uint width;
    uint height;
    uint pad0;
    uint pad1;
    float4 value;
};

[shader("compute")]
[numthreads(8, 8, 1)]
void delayedFillMain(uint3 id : SV_DispatchThreadID)
{
    DelayRoot root = rojoRHI::root<DelayRoot>();
    if (id.x >= root.width || id.y >= root.height)
    {
        return;
    }
    // A linear congruential step per spin. The mask is zero, which the compiler cannot know, so the loop stays and the
    // stored value does not change.
    uint state = id.x * 7919u + id.y;
    for (uint step = 0; step < root.spins; ++step)
    {
        state = state * 1664525u + 1013904223u;
    }
    float4 value = root.value;
    value.x = asfloat(asuint(value.x) | (state & root.mask));
    rojoRHI::wTexture2D(root.view).Store(id.xy, value);
}

struct DelayBufferRoot
{
    rojoRHI::Addr target;
    uint spins;
    uint mask;
    uint words;
    uint value;
    uint pad0;
    uint pad1;
};

[shader("compute")]
[numthreads(64, 1, 1)]
void delayedBufferFillMain(uint3 id : SV_DispatchThreadID)
{
    DelayBufferRoot root = rojoRHI::root<DelayBufferRoot>();
    if (id.x >= root.words)
    {
        return;
    }
    uint state = id.x * 7919u + id.y;
    for (uint step = 0; step < root.spins; ++step)
    {
        state = state * 1664525u + 1013904223u;
    }
    rojoRHI::store<uint>(root.target, id.x, root.value | (state & root.mask));
}
