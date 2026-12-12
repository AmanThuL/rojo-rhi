import RojoRHI;

struct Mat4
{
    float4 r0;
    float4 r1;
    float4 r2;
    float4 r3;
};

struct MeshVertex
{
    float4 positionU;
    float4 normalV;
};

struct MeshInfo
{
    uint indexOffset;
    uint indexCount;
    uint vertexOffset;
    float boundingRadius;
};

struct Material
{
    float4 tint;
};

struct Instance
{
    float4 positionScale;
    float rotationY;
    uint meshIndex;
    uint materialIndex;
    uint pad;
};

// Matches rojoRHI::DrawIndexedIndirectArgs; the leading drawId is what rojoRHI::drawId returns.
struct DrawIndexedIndirectArgs
{
    uint drawId;
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int baseVertex;
    uint firstInstance;
};

struct CullRoot
{
    float4 viewProj0;
    float4 viewProj1;
    float4 viewProj2;
    float4 viewProj3;
    rojoRHI::Addr instances;
    rojoRHI::Addr meshes;
    rojoRHI::Addr records;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr count;
    uint instanceCount;
    uint pad;
};

struct DrawRoot
{
    float4 viewProj0;
    float4 viewProj1;
    float4 viewProj2;
    float4 viewProj3;
    float4 cameraPos;
    float4 fogColorEnd;
    rojoRHI::Addr vertices;
    rojoRHI::Addr meshes;
    rojoRHI::Addr instances;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr materials;
    uint materialViewBase;
    uint sampler;
};

struct Varyings
{
    float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD1;
    nointerpolation uint materialIndex : TEXCOORD2;
};

float4 transform(Mat4 m, float4 p)
{
    return float4(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p), dot(m.r3, p));
}

bool outside(float4 plane, float3 center, float radius)
{
    return dot(plane.xyz, center) + plane.w < -radius * length(plane.xyz);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cull(uint3 thread : SV_DispatchThreadID)
{
    CullRoot root = rojoRHI::root<CullRoot>();
    if (thread.x >= root.instanceCount)
    {
        return;
    }

    Instance instance = rojoRHI::load<Instance>(root.instances, thread.x);
    MeshInfo mesh = rojoRHI::load<MeshInfo>(root.meshes, instance.meshIndex);
    float3 center = instance.positionScale.xyz;
    float radius = mesh.boundingRadius * instance.positionScale.w;

    Mat4 m = { root.viewProj0, root.viewProj1, root.viewProj2, root.viewProj3 };
    // The side and near planes, from the rows of viewProj; the infinite projection has no far plane.
    if (outside(m.r3 + m.r0, center, radius) || outside(m.r3 - m.r0, center, radius) ||
        outside(m.r3 + m.r1, center, radius) || outside(m.r3 - m.r1, center, radius) ||
        outside(m.r3 - m.r2, center, radius))
    {
        return;
    }

    // The old count claims a unique output slot; the order of visible records is unspecified.
    uint slot = rojoRHI::atomicAdd(root.count, 0, 1);

    DrawIndexedIndirectArgs record;
    record.drawId = slot;
    record.indexCount = mesh.indexCount;
    record.instanceCount = 1;
    record.firstIndex = mesh.indexOffset;
    // The vertex shader adds the mesh's vertex offset itself, because vertexIndex excludes the base.
    record.baseVertex = 0;
    record.firstInstance = 0;

    rojoRHI::store<DrawIndexedIndirectArgs>(root.records, slot, record);
    rojoRHI::store<uint>(root.visibleInstances, slot, thread.x);
}

[shader("vertex")]
Varyings sceneVertex(rojoRHI::VertexIds ids)
{
    DrawRoot root = rojoRHI::root<DrawRoot>();
    // drawId indexes the compacted visible-instance list written by the cull pass.
    uint instanceIndex = rojoRHI::load<uint>(root.visibleInstances, rojoRHI::drawId(ids));
    Instance instance = rojoRHI::load<Instance>(root.instances, instanceIndex);
    MeshInfo mesh = rojoRHI::load<MeshInfo>(root.meshes, instance.meshIndex);
    // vertexIndex excludes baseVertex, so add the mesh's vertex offset explicitly.
    MeshVertex vertex = rojoRHI::load<MeshVertex>(root.vertices, mesh.vertexOffset + rojoRHI::vertexIndex(ids));

    float c = cos(instance.rotationY);
    float s = sin(instance.rotationY);
    float3 localPos = vertex.positionU.xyz * instance.positionScale.w;
    float3 rotatedPos = float3(c * localPos.x + s * localPos.z, localPos.y, -s * localPos.x + c * localPos.z);
    float3 worldPos = rotatedPos + instance.positionScale.xyz;

    float3 n = vertex.normalV.xyz;
    float3 worldNormal = float3(c * n.x + s * n.z, n.y, -s * n.x + c * n.z);

    Mat4 viewProj = { root.viewProj0, root.viewProj1, root.viewProj2, root.viewProj3 };
    Varyings output;
    output.position = transform(viewProj, float4(worldPos, 1.0));
    output.worldPos = worldPos;
    output.normal = worldNormal;
    output.uv = float2(vertex.positionU.w, vertex.normalV.w);
    output.materialIndex = instance.materialIndex;
    return output;
}

[shader("fragment")]
float4 sceneFragment(Varyings input) : SV_Target
{
    DrawRoot root = rojoRHI::root<DrawRoot>();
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
