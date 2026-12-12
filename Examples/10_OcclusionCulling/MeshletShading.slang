import RojoRHI;

struct Material
{
    float4 tint;
};

struct MeshletRoot
{
    float4 viewProj0;
    float4 viewProj1;
    float4 viewProj2;
    float4 viewProj3;
    float4 cameraPos;
    float4 fogColorEnd;
    rojoRHI::Addr instances;
    rojoRHI::Addr meshMeshlets;
    rojoRHI::Addr meshlets;
    rojoRHI::Addr meshletVertices;
    rojoRHI::Addr meshletTriangles;
    rojoRHI::Addr vertices;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr materials;
    uint materialViewBase;
    uint sampler;
    uint testPyramid;
    uint pyramidView;
    uint2 pyramidSize;
    uint mipCount;
    uint pad;
};

// Matches MeshletPath.slang's MeshVaryings semantics, with no trailing digits.
struct FragmentVaryings
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    float3 normal : NORMAL;
    float2 uv : UV;
    nointerpolation uint materialIndex : MATERIAL;
};

// Apart from MeshletPath.slang: Metal rejects that file's groupshared declarations in a fragment function.
[shader("fragment")]
float4 meshletFragment(FragmentVaryings input) : SV_Target
{
    MeshletRoot root = rojoRHI::root<MeshletRoot>();
    Material material = rojoRHI::load<Material>(root.materials, input.materialIndex);
    // The material index differs across instances in one wave, so mark the heap index nonUniform.
    uint viewIndex = root.materialViewBase + input.materialIndex;
    float3 albedo = rojoRHI::texture2D(rojoRHI::nonUniform(viewIndex)).Sample(rojoRHI::sampler(root.sampler), input.uv).rgb * material.tint.rgb;

    float3 normal = normalize(input.normal);
    float3 lightDir = normalize(float3(0.45, 0.85, 0.30));
    float lambert = saturate(dot(normal, lightDir));
    float3 lit = albedo * (0.22 + 0.78 * lambert);

    float distance = length(input.worldPos - root.cameraPos.xyz);
    float fogFactor = saturate((distance - root.cameraPos.w) / (root.fogColorEnd.w - root.cameraPos.w));
    fogFactor = fogFactor * fogFactor;
    return float4(lerp(lit, root.fogColorEnd.rgb, fogFactor), 1.0);
}
