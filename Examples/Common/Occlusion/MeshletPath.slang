import RojoRHI;

static const uint kTaskThreads = 32;
static const uint kMeshThreads = 64;
static const uint kMaxMeshletVertices = 64;
static const uint kMaxMeshletTriangles = 124;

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

struct Meshlet
{
    float4 centerRadius;
    float4 coneAxisCutoff;
    uint vertexOffset;
    uint vertexCount;
    uint triangleOffset;
    uint triangleCount;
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

struct TaskPayload
{
    uint instanceIndex;
    uint meshlets[kTaskThreads];
};

// User semantics have no trailing digits so Metal 4 matches MeshletShading.slang's FragmentVaryings.
struct MeshVaryings
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    float3 normal : NORMAL;
    float2 uv : UV;
    nointerpolation uint materialIndex : MATERIAL;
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

// Must agree with OcclusionCulling.slang's occluded() so instance and meshlet culling use the same pyramid test.
bool occluded(uint pyramidView, uint2 pyramidSize, uint mipCount, Mat4 m, float3 center, float radius)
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
    float2 rectMin = saturate(0.5 + 0.5 * float2(ndcMin.x, -ndcMax.y)) * float2(pyramidSize);
    float2 rectMax = saturate(0.5 + 0.5 * float2(ndcMax.x, -ndcMin.y)) * float2(pyramidSize);
    float2 rectSize = rectMax - rectMin;
    uint level = min(uint(ceil(log2(max(1.0, max(rectSize.x, rectSize.y))))), mipCount - 1);

    uint2 last = max(uint2(1), pyramidSize >> level) - 1;
    uint2 first = min(uint2(floor(rectMin / float(1u << level))), last);
    uint2 second = min(first + 1, last);
    Texture2D<float> pyramid = rojoRHI::texture2D<float>(pyramidView);
    float top = min(pyramid.Load(int3(first, level)), pyramid.Load(int3(second.x, first.y, level)));
    float bottom = min(pyramid.Load(int3(first.x, second.y, level)), pyramid.Load(int3(second, level)));
    return nearest < min(top, bottom);
}

groupshared TaskPayload gPayload;
groupshared uint gCount;

[shader("amplification")]
[numthreads(kTaskThreads, 1, 1)]
void meshletTask(uint thread : SV_GroupThreadID, uint group : SV_GroupID)
{
    MeshletRoot root = rojoRHI::root<MeshletRoot>();
    // Call drawId in the task stage only and forward the instance index in the payload.
    uint instanceIndex = rojoRHI::load<uint>(root.visibleInstances, rojoRHI::drawId());
    if (thread == 0)
    {
        gCount = 0;
        gPayload.instanceIndex = instanceIndex;
    }
    GroupMemoryBarrierWithGroupSync();

    Instance instance = rojoRHI::load<Instance>(root.instances, instanceIndex);
    MeshMeshlets range = rojoRHI::load<MeshMeshlets>(root.meshMeshlets, instance.meshIndex);

    uint localMeshlet = group * kTaskThreads + thread;
    if (localMeshlet < range.meshletCount)
    {
        uint meshletIndex = range.firstMeshlet + localMeshlet;
        Meshlet meshlet = rojoRHI::load<Meshlet>(root.meshlets, meshletIndex);

        float c = cos(instance.rotationY);
        float s = sin(instance.rotationY);
        float scale = instance.positionScale.w;

        float3 scaledCenter = meshlet.centerRadius.xyz * scale;
        float3 rotatedCenter = float3(
            c * scaledCenter.x + s * scaledCenter.z,
            scaledCenter.y,
            -s * scaledCenter.x + c * scaledCenter.z
        );
        float3 worldCenter = rotatedCenter + instance.positionScale.xyz;
        float worldRadius = meshlet.centerRadius.w * scale;

        float3 axis = meshlet.coneAxisCutoff.xyz;
        float3 worldAxis = float3(c * axis.x + s * axis.z, axis.y, -s * axis.x + c * axis.z);
        float cutoff = meshlet.coneAxisCutoff.w;

        Mat4 viewProj = { root.viewProj0, root.viewProj1, root.viewProj2, root.viewProj3 };
        bool visible = !outsideFrustum(viewProj, worldCenter, worldRadius);
        if (visible)
        {
            float3 toCenter = worldCenter - root.cameraPos.xyz;
            if (dot(toCenter, worldAxis) >= cutoff * length(toCenter) + worldRadius)
            {
                visible = false;
            }
        }
        if (visible && root.testPyramid != 0)
        {
            if (occluded(root.pyramidView, root.pyramidSize, root.mipCount, viewProj, worldCenter, worldRadius))
            {
                visible = false;
            }
        }
        if (visible)
        {
            uint slot;
            InterlockedAdd(gCount, 1, slot);
            gPayload.meshlets[slot] = meshletIndex;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    DispatchMesh(gCount, 1, 1, gPayload);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(kMeshThreads, 1, 1)]
void meshletMesh(
    uint thread : SV_GroupThreadID,
    uint group : SV_GroupID,
    in payload TaskPayload payload,
    out vertices MeshVaryings vertices[kMaxMeshletVertices],
    out indices uint3 triangles[kMaxMeshletTriangles])
{
    MeshletRoot root = rojoRHI::root<MeshletRoot>();
    Meshlet meshlet = rojoRHI::load<Meshlet>(root.meshlets, payload.meshlets[group]);
    SetMeshOutputCounts(meshlet.vertexCount, meshlet.triangleCount);

    Instance instance = rojoRHI::load<Instance>(root.instances, payload.instanceIndex);

    if (thread < meshlet.vertexCount)
    {
        uint vertexIndex = rojoRHI::load<uint>(root.meshletVertices, meshlet.vertexOffset + thread);
        MeshVertex vertex = rojoRHI::load<MeshVertex>(root.vertices, vertexIndex);

        float c = cos(instance.rotationY);
        float s = sin(instance.rotationY);
        float3 localPos = vertex.positionU.xyz * instance.positionScale.w;
        float3 rotatedPos = float3(c * localPos.x + s * localPos.z, localPos.y, -s * localPos.x + c * localPos.z);
        float3 worldPos = rotatedPos + instance.positionScale.xyz;

        float3 n = vertex.normalV.xyz;
        float3 worldNormal = float3(c * n.x + s * n.z, n.y, -s * n.x + c * n.z);

        Mat4 viewProj = { root.viewProj0, root.viewProj1, root.viewProj2, root.viewProj3 };
        MeshVaryings output;
        output.position = transform(viewProj, float4(worldPos, 1.0));
        output.worldPos = worldPos;
        output.normal = worldNormal;
        output.uv = float2(vertex.positionU.w, vertex.normalV.w);
        output.materialIndex = instance.materialIndex;
        vertices[thread] = output;
    }

    if (thread < meshlet.triangleCount)
    {
        uint packed = rojoRHI::load<uint>(root.meshletTriangles, meshlet.triangleOffset + thread);
        triangles[thread] = uint3(packed & 0xFFu, (packed >> 8) & 0xFFu, (packed >> 16) & 0xFFu);
    }

    // Through a local, because Slang lowers `triangles[thread + 64]` to MSL as `thread + 64U*3`.
    uint second = thread + kMeshThreads;
    if (second < meshlet.triangleCount)
    {
        uint packed = rojoRHI::load<uint>(root.meshletTriangles, meshlet.triangleOffset + second);
        triangles[second] = uint3(packed & 0xFFu, (packed >> 8) & 0xFFu, (packed >> 16) & 0xFFu);
    }
}
