//----------------------------------------------------------------------------------------------------------------------
/// @file AbiFloat16.slang
/// @brief Conformance compute entries for 16-bit floats. `halfMain` computes in `half` on small integers and halves, so
/// every result is exact, and `halfMemoryMain` loads and stores `half` through an `Addr`. `storedHalfMain` packs two
/// into a `uint` with packHalf2x16, which needs no `Capabilities::float16`; `halfBitsMain` converts one with f16tof32,
/// which needs it on Vulkan and not on D3D12.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

static const uint kThreads = 8;

struct Float16Root
{
    rojoRHI::Addr input;
    rojoRHI::Addr output;
};

struct HalfPair
{
    half first;
    half second;
};

groupshared half sharedHalves[kThreads];

half twicePlus(half value, half addend)
{
    return value * half(2.0) + addend;
}

[shader("compute")]
[numthreads(kThreads, 1, 1)]
void halfMain(uint3 tid : SV_DispatchThreadID)
{
    Float16Root root = rojoRHI::root<Float16Root>();
    half value = half(rojoRHI::load<uint>(root.input, tid.x));
    sharedHalves[tid.x] = twicePlus(value, half(0.5));
    GroupMemoryBarrierWithGroupSync();
    half result = twicePlus(sharedHalves[(tid.x + 1) % kThreads], value) * half(0.25);
    rojoRHI::store<float>(root.output, tid.x, float(result));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void storedHalfMain()
{
    Float16Root root = rojoRHI::root<Float16Root>();
    float2 values = unpackHalf2x16ToFloat(rojoRHI::load<uint>(root.input, 0));
    rojoRHI::store<uint>(root.output, 0, packHalf2x16(values.yx));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void halfMemoryMain()
{
    Float16Root root = rojoRHI::root<Float16Root>();
    // In both buffers, two pairs at bytes 0 to 7 and then a half4 at bytes 8 to 15, element 1 of an array of them.
    HalfPair first = rojoRHI::load<HalfPair>(root.input, 0);
    HalfPair second = rojoRHI::load<HalfPair>(root.input, 1);
    half4 four = rojoRHI::load<half4>(root.input, 1);
    HalfPair doubled = { second.first * half(2.0), second.second * half(2.0) };
    HalfPair swapped = { first.second, first.first };
    rojoRHI::store<HalfPair>(root.output, 0, doubled);
    rojoRHI::store<HalfPair>(root.output, 1, swapped);
    rojoRHI::store<half4>(root.output, 1, four.wzyx * half(2.0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void halfBitsMain()
{
    Float16Root root = rojoRHI::root<Float16Root>();
    rojoRHI::store<float>(root.output, 0, f16tof32(rojoRHI::load<uint>(root.input, 0)));
}
