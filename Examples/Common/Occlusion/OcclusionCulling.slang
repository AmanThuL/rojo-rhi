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

struct MeshMeshlets
{
    uint firstMeshlet;
    uint meshletCount;
    uint pad0;
    uint pad1;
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

// Matches rojoRHI::DrawMeshTasksIndirectArgs; the leading drawId is what rojoRHI::drawId returns.
struct DrawMeshTasksIndirectArgs
{
    uint drawId;
    uint x;
    uint y;
    uint z;
};

struct CullRoot
{
    float4 viewProj0;
    float4 viewProj1;
    float4 viewProj2;
    float4 viewProj3;
    rojoRHI::Addr instances;
    rojoRHI::Addr meshes;
    rojoRHI::Addr meshMeshlets;
    rojoRHI::Addr visibility;
    rojoRHI::Addr records;
    rojoRHI::Addr visibleInstances;
    rojoRHI::Addr count;
    uint instanceCount;
    uint pyramidView;
    uint2 pyramidSize;
    uint mipCount;
    uint recordKind;
};

struct PyramidRoot
{
    uint sourceView;
    uint destinationView;
    uint2 sourceSize;
    uint2 destinationSize;
    uint2 pad;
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

bool outsideFrustum(Mat4 m, float3 center, float radius)
{
    // The side and near planes, from the rows of viewProj; the infinite projection has no far plane.
    return outside(m.r3 + m.r0, center, radius) || outside(m.r3 - m.r0, center, radius) ||
           outside(m.r3 + m.r1, center, radius) || outside(m.r3 - m.r1, center, radius) ||
           outside(m.r3 - m.r2, center, radius);
}

void appendRecord(CullRoot root, MeshInfo mesh, uint instanceIndex, uint meshIndex)
{
    // The old count claims a unique output slot; the order of visible records is unspecified.
    uint slot = rojoRHI::atomicAdd(root.count, 0, 1);

    if (root.recordKind == 1)
    {
        MeshMeshlets range = rojoRHI::load<MeshMeshlets>(root.meshMeshlets, meshIndex);
        DrawMeshTasksIndirectArgs record;
        record.drawId = slot;
        record.x = (range.meshletCount + 31) / 32;
        record.y = 1;
        record.z = 1;
        rojoRHI::store<DrawMeshTasksIndirectArgs>(root.records, slot, record);
    }
    else
    {
        DrawIndexedIndirectArgs record;
        record.drawId = slot;
        record.indexCount = mesh.indexCount;
        record.instanceCount = 1;
        record.firstIndex = mesh.indexOffset;
        // The vertex shader adds the mesh's vertex offset itself, because vertexIndex excludes the base.
        record.baseVertex = 0;
        record.firstInstance = 0;
        rojoRHI::store<DrawIndexedIndirectArgs>(root.records, slot, record);
    }
    rojoRHI::store<uint>(root.visibleInstances, slot, instanceIndex);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cullPhase1(uint3 thread : SV_DispatchThreadID)
{
    CullRoot root = rojoRHI::root<CullRoot>();
    if (thread.x >= root.instanceCount)
    {
        return;
    }
    if (rojoRHI::load<uint>(root.visibility, thread.x) == 0)
    {
        return;
    }

    Instance instance = rojoRHI::load<Instance>(root.instances, thread.x);
    MeshInfo mesh = rojoRHI::load<MeshInfo>(root.meshes, instance.meshIndex);
    Mat4 m = { root.viewProj0, root.viewProj1, root.viewProj2, root.viewProj3 };
    if (!outsideFrustum(m, instance.positionScale.xyz, mesh.boundingRadius * instance.positionScale.w))
    {
        appendRecord(root, mesh, thread.x, instance.meshIndex);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void reducePyramid(uint3 thread : SV_DispatchThreadID)
{
    PyramidRoot root = rojoRHI::root<PyramidRoot>();
    if (any(thread.xy >= root.destinationSize))
    {
        return;
    }

    Texture2D<float> source = rojoRHI::texture2D<float>(root.sourceView);
    float farthest = 1.0;
    if (all(root.sourceSize == root.destinationSize))
    {
        farthest = source.Load(int3(thread.xy, 0));
    }
    else
    {
        uint2 first = 2 * thread.xy;
        // The last column or row also covers the extra source texel on an odd axis and handles an axis of size one.
        uint2 end = uint2(thread.x + 1 == root.destinationSize.x ? root.sourceSize.x : first.x + 2,
                          thread.y + 1 == root.destinationSize.y ? root.sourceSize.y : first.y + 2);
        // Reverse Z: the minimum retains the farthest depth of every texel the destination covers.
        for (uint y = first.y; y < end.y; ++y)
        {
            for (uint x = first.x; x < end.x; ++x)
            {
                farthest = min(farthest, source.Load(int3(x, y, 0)));
            }
        }
    }
    rojoRHI::rwTexture2D<float>(root.destinationView)[thread.xy] = farthest;
}

// Must agree with MeshletPath.slang's occluded() so instance and meshlet culling use the same pyramid test.
bool occluded(CullRoot root, Mat4 m, float3 center, float radius)
{
    float2 ndcMin = float2(1.0);
    float2 ndcMax = float2(-1.0);
    float nearest = 0.0;
    for (uint corner = 0; corner < 8; ++corner)
    {
        float3 signs = 2.0 * float3(corner & 1, (corner >> 1) & 1, corner >> 2) - 1.0;
        float4 clip = transform(m, float4(center + radius * signs, 1.0));
        // A corner too close to the eye makes the projected bounds unsuitable for an occlusion test.
        if (clip.w <= 0.05)
        {
            return false;
        }
        float3 ndc = clip.xyz / clip.w;
        ndcMin = min(ndcMin, ndc.xy);
        ndcMax = max(ndcMax, ndc.xy);
        nearest = max(nearest, ndc.z);
    }

    // Framebuffer y grows down; clip the projected rectangle to the viewport before choosing a mip.
    float2 rectMin = saturate(0.5 + 0.5 * float2(ndcMin.x, -ndcMax.y)) * float2(root.pyramidSize);
    float2 rectMax = saturate(0.5 + 0.5 * float2(ndcMax.x, -ndcMin.y)) * float2(root.pyramidSize);
    float2 rectSize = rectMax - rectMin;
    uint level = min(uint(ceil(log2(max(1.0, max(rectSize.x, rectSize.y))))), root.mipCount - 1);

    uint2 last = max(uint2(1), root.pyramidSize >> level) - 1;
    uint2 first = min(uint2(floor(rectMin / float(1u << level))), last);
    uint2 second = min(first + 1, last);
    Texture2D<float> pyramid = rojoRHI::texture2D<float>(root.pyramidView);
    float top = min(pyramid.Load(int3(first, level)), pyramid.Load(int3(second.x, first.y, level)));
    float bottom = min(pyramid.Load(int3(first.x, second.y, level)), pyramid.Load(int3(second, level)));
    return nearest < min(top, bottom);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cullPhase2(uint3 thread : SV_DispatchThreadID)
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
    if (outsideFrustum(m, center, radius))
    {
        rojoRHI::store<uint>(root.visibility, thread.x, 0);
        return;
    }

    bool visible = !occluded(root, m, center, radius);
    uint previous = rojoRHI::load<uint>(root.visibility, thread.x);
    rojoRHI::store<uint>(root.visibility, thread.x, uint(visible));
    if (visible && previous == 0)
    {
        appendRecord(root, mesh, thread.x, instance.meshIndex);
    }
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
