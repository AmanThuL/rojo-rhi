//----------------------------------------------------------------------------------------------------------------------
/// @file SetsOracle.slang
/// @brief Kernels that read one view slot through both image arrays, and one slot through the sampled array while
/// another is written through the storage array.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct SetsRoot
{
    uint view;
    uint storage;
    uint pad0;
    uint pad1;
    rojoRHI::Addr output;
};

// Texel (1, 1) of `view` as a sampled image, then of the same slot as a storage image; the sampled value is also
// stored to texel (0, 0) through the storage form.
[shader("compute")]
[numthreads(1, 1, 1)]
void bothMain()
{
    SetsRoot root = rojoRHI::root<SetsRoot>();
    RWTexture2D<float4> image = rojoRHI::rwTexture2D(root.view);
    float4 sampled = rojoRHI::texture2D(root.view).Load(int3(1, 1, 0));
    rojoRHI::store<float4>(root.output, 0, sampled);
    rojoRHI::store<float4>(root.output, 1, image[uint2(1, 1)]);
    image[uint2(0, 0)] = sampled;
}

// Texel (1, 1) of `view`, a slot that holds only a sampled image, written to texel (0, 0) of `storage`.
[shader("compute")]
[numthreads(1, 1, 1)]
void crossMain()
{
    SetsRoot root = rojoRHI::root<SetsRoot>();
    float4 sampled = rojoRHI::texture2D(root.view).Load(int3(1, 1, 0));
    rojoRHI::store<float4>(root.output, 0, sampled);
    RWTexture2D<float4> image = rojoRHI::rwTexture2D(root.storage);
    image[uint2(0, 0)] = sampled;
}
