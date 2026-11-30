//----------------------------------------------------------------------------------------------------------------------
/// @file AbiUintTextures.slang
/// @brief ABI kernels, one per texture shape of the module, each reading or writing it through an unsigned element type,
/// as an unsigned-integer format is accessed: by `Load` or a subscript, never through a sampler. A cube has no `Load`
/// on HLSL, so the cube kernels query their view's size. Each stores what it read as one `uint4` at `output`.
//----------------------------------------------------------------------------------------------------------------------

import RojoRHI;

struct FetchRoot
{
    uint view;
    uint pad0;
    uint pad1;
    uint pad2;
    rojoRHI::Addr output;
};

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture1DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint value = rojoRHI::texture1D<uint>(root.view)[1];
    rojoRHI::store<uint4>(root.output, 0, uint4(value, 0, 0, 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture1DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint2 value = rojoRHI::texture1DArray<uint2>(root.view)[uint2(1, 1)];
    rojoRHI::store<uint4>(root.output, 0, uint4(value, 0, 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture2DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint4 value = rojoRHI::texture2D<uint4>(root.view)[uint2(1, 1)];
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture2DLoadMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint4 value = rojoRHI::texture2D<uint4>(root.view).Load(int3(1, 1, 0));
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture2DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint4 value = rojoRHI::texture2DArray<uint4>(root.view)[uint3(1, 1, 1)];
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture3DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint2 value = rojoRHI::texture3D<uint2>(root.view)[uint3(1, 1, 1)];
    rojoRHI::store<uint4>(root.output, 0, uint4(value, 0, 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTextureCubeMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint width;
    uint height;
    rojoRHI::textureCube<uint4>(root.view).GetDimensions(width, height);
    rojoRHI::store<uint4>(root.output, 0, uint4(width, height, 0, 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTextureCubeArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint width;
    uint height;
    uint elements;
    rojoRHI::textureCubeArray<uint4>(root.view).GetDimensions(width, height, elements);
    rojoRHI::store<uint4>(root.output, 0, uint4(width, height, elements, 0));
}

// The pinned Slang lowers a multisample `Load` on Metal with signed coordinates, which MSL rejects, so Metal reads
// through the texture's own `read`. It is `[ForceInline]` because a helper that takes a texture parameter loses the
// NonUniform decoration in SPIR-V with the pinned Slang.
[ForceInline]
uint4 readMultisample(Texture2DMS<uint4> view)
{
    __target_switch
    {
    case metal:
        __intrinsic_asm "$0.read(uint2(1, 1), 0u)";
    default:
        return view.Load(int2(1, 1), 0);
    }
}

[ForceInline]
uint4 readMultisample(Texture2DMSArray<uint4> view)
{
    __target_switch
    {
    case metal:
        __intrinsic_asm "$0.read(uint2(1, 1), 1u, 0u)";
    default:
        return view.Load(int3(1, 1, 1), 0);
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture2DMSMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint4 value = readMultisample(rojoRHI::texture2DMS<uint4>(root.view));
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintTexture2DMSArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    uint4 value = readMultisample(rojoRHI::texture2DMSArray<uint4>(root.view));
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintRwTexture1DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    RWTexture1D<uint> image = rojoRHI::rwTexture1D<uint>(root.view);
    uint value = image[1];
    image[0] = value + 1;
    rojoRHI::store<uint4>(root.output, 0, uint4(value, 0, 0, 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintRwTexture1DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    RWTexture1DArray<uint4> image = rojoRHI::rwTexture1DArray<uint4>(root.view);
    uint4 value = image[uint2(1, 1)];
    image[uint2(0, 1)] = value;
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintRwTexture2DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    RWTexture2D<uint4> image = rojoRHI::rwTexture2D<uint4>(root.view);
    uint4 value = image[uint2(1, 1)];
    image[uint2(0, 0)] = value;
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintRwTexture2DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    RWTexture2DArray<uint> image = rojoRHI::rwTexture2DArray<uint>(root.view);
    uint value = image[uint3(1, 1, 1)];
    image[uint3(0, 0, 1)] = value;
    rojoRHI::store<uint4>(root.output, 0, uint4(value, 0, 0, 0));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintRwTexture3DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    RWTexture3D<uint4> image = rojoRHI::rwTexture3D<uint4>(root.view);
    uint4 value = image[uint3(1, 1, 1)];
    image[uint3(0, 0, 0)] = value;
    rojoRHI::store<uint4>(root.output, 0, value);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintWTexture1DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    rojoRHI::wTexture1D<uint>(root.view).Store(1, 7);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintWTexture1DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    rojoRHI::wTexture1DArray<uint4>(root.view).Store(uint2(1, 1), uint4(1, 2, 3, 4));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintWTexture2DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    rojoRHI::wTexture2D<uint4>(root.view).Store(uint2(1, 1), uint4(0xFFFFFFFF, 0, 1, 2));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintWTexture2DArrayMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    rojoRHI::wTexture2DArray<uint2>(root.view).Store(uint3(1, 1, 1), uint2(5, 6));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void uintWTexture3DMain()
{
    FetchRoot root = rojoRHI::root<FetchRoot>();
    rojoRHI::wTexture3D<uint>(root.view).Store(uint3(1, 1, 1), 9);
}
