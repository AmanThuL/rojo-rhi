#include "Common/Scene/Scene.h"

#include "Common/Math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace scene {
    namespace {
        using example::Vec3;

        constexpr float kPi = 3.14159265358979323846f;
        constexpr float kTwoPi = 2.0f * kPi;
        constexpr float kPlotSpacing = 3.2f;

        uint32_t hashU32(uint32_t x)
        {
            x ^= x >> 16;
            x *= 0x7FEB352Du;
            x ^= x >> 15;
            x *= 0x846CA68Bu;
            x ^= x >> 16;
            return x;
        }

        uint32_t hash2D(uint32_t x, uint32_t y, uint32_t seed)
        {
            return hashU32(x * 0x9E3779B1u ^ y * 0x85EBCA77u ^ seed * 0xC2B2AE3Du);
        }

        float hashFloat01(uint32_t x)
        {
            return float(hashU32(x) >> 8) * (1.0f / 16777216.0f);
        }

        uint32_t packRgba8(float r, float g, float b)
        {
            const auto toByte = [](float c) { return uint32_t(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f); };
            return toByte(r) | (toByte(g) << 8) | (toByte(b) << 16) | 0xFF000000u;
        }

        Vec3 hsvToRgb(float h, float s, float v)
        {
            const float wrapped = h - std::floor(h);
            const float sector = wrapped * 6.0f;
            const int i = int(sector);
            const float f = sector - float(i);
            const float p = v * (1.0f - s);
            const float q = v * (1.0f - s * f);
            const float t = v * (1.0f - s * (1.0f - f));
            switch (i % 6)
            {
            case 0: return { v, t, p };
            case 1: return { q, v, p };
            case 2: return { p, v, t };
            case 3: return { p, q, v };
            case 4: return { t, p, v };
            default: return { v, p, q };
            }
        }

        struct LocalMesh
        {
            std::vector<MeshVertex> vertices;
            std::vector<uint16_t> indices;

            uint16_t addVertex(Vec3 p, Vec3 n, float u, float v)
            {
                const auto index = uint16_t(vertices.size());
                vertices.push_back({ { p.x, p.y, p.z, u }, { n.x, n.y, n.z, v } });
                return index;
            }

            void addQuad(uint16_t a, uint16_t b, uint16_t c, uint16_t d)
            {
                indices.push_back(a);
                indices.push_back(b);
                indices.push_back(c);
                indices.push_back(a);
                indices.push_back(c);
                indices.push_back(d);
            }
        };

        void appendBox(LocalMesh& mesh, Vec3 minCorner, Vec3 maxCorner, float uvScale)
        {
            const Vec3 center = 0.5f * (minCorner + maxCorner);
            const Vec3 half = 0.5f * (maxCorner - minCorner);
            const std::array<Vec3, 6> normals{ Vec3{ 1, 0, 0 }, Vec3{ -1, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, -1, 0 }, Vec3{ 0, 0, 1 }, Vec3{ 0, 0, -1 } };
            const float corners[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
            const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };

            for (const Vec3 n : normals)
            {
                const Vec3 uAxis{ n.y, n.z, n.x };
                const Vec3 vAxis = example::cross(n, uAxis);
                const float uExtent = std::fabs(example::dot(uAxis, half)) * 2.0f * uvScale;
                const float vExtent = std::fabs(example::dot(vAxis, half)) * 2.0f * uvScale;
                const auto base = uint16_t(mesh.vertices.size());
                for (int i = 0; i < 4; ++i)
                {
                    const Vec3 local = n + corners[i][0] * uAxis + corners[i][1] * vAxis;
                    const Vec3 p{ center.x + local.x * half.x, center.y + local.y * half.y, center.z + local.z * half.z };
                    mesh.addVertex(p, n, uvs[i][0] * uExtent, uvs[i][1] * vExtent);
                }
                mesh.addQuad(base, uint16_t(base + 1), uint16_t(base + 2), uint16_t(base + 3));
            }
        }

        LocalMesh buildCube()
        {
            LocalMesh mesh;
            appendBox(mesh, { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }, 1.0f);
            return mesh;
        }

        LocalMesh buildUvSphere()
        {
            constexpr uint32_t kStacks = 12;
            constexpr uint32_t kSlices = 20;
            constexpr float kRadius = 0.5f;

            LocalMesh mesh;
            for (uint32_t s = 0; s <= kStacks; ++s)
            {
                const float v = float(s) / float(kStacks);
                const float theta = v * kPi;
                const float sinTheta = std::sin(theta);
                const float cosTheta = std::cos(theta);
                for (uint32_t t = 0; t <= kSlices; ++t)
                {
                    const float u = float(t) / float(kSlices);
                    const float phi = u * kTwoPi;
                    const Vec3 n{ sinTheta * std::cos(phi), cosTheta, -sinTheta * std::sin(phi) };
                    mesh.addVertex(n * kRadius, n, u * 2.0f, v);
                }
            }

            const uint32_t stride = kSlices + 1;
            for (uint32_t s = 0; s < kStacks; ++s)
            {
                for (uint32_t t = 0; t < kSlices; ++t)
                {
                    const auto a = uint16_t(s * stride + t);
                    const auto b = uint16_t((s + 1) * stride + t);
                    const auto c = uint16_t((s + 1) * stride + t + 1);
                    const auto d = uint16_t(s * stride + t + 1);
                    mesh.addQuad(a, b, c, d);
                }
            }
            return mesh;
        }

        LocalMesh buildCylinder()
        {
            constexpr uint32_t kSegments = 20;
            constexpr float kRadius = 0.45f;
            constexpr float kHalfHeight = 0.5f;

            LocalMesh mesh;
            const auto sideBase = uint16_t(mesh.vertices.size());
            for (uint32_t i = 0; i <= kSegments; ++i)
            {
                const float u = float(i) / float(kSegments);
                const float phi = u * kTwoPi;
                const float cx = std::cos(phi);
                const float cz = -std::sin(phi);
                const Vec3 n{ cx, 0.0f, cz };
                mesh.addVertex({ kRadius * cx, kHalfHeight, kRadius * cz }, n, u * 2.0f, 0.0f);
                mesh.addVertex({ kRadius * cx, -kHalfHeight, kRadius * cz }, n, u * 2.0f, 1.0f);
            }
            for (uint32_t i = 0; i < kSegments; ++i)
            {
                const auto a = uint16_t(sideBase + i * 2);
                const auto b = uint16_t(a + 1);
                const auto c = uint16_t(a + 3);
                const auto d = uint16_t(a + 2);
                mesh.addQuad(a, b, c, d);
            }

            const auto addCap = [&](float y, float ny, bool reverseWinding) {
                const uint16_t center = mesh.addVertex({ 0.0f, y, 0.0f }, { 0.0f, ny, 0.0f }, 0.5f, 0.5f);
                const auto rimBase = uint16_t(mesh.vertices.size());
                for (uint32_t i = 0; i <= kSegments; ++i)
                {
                    const float phi = float(i) / float(kSegments) * kTwoPi;
                    const float cx = std::cos(phi);
                    const float cz = -std::sin(phi);
                    mesh.addVertex({ kRadius * cx, y, kRadius * cz }, { 0.0f, ny, 0.0f }, 0.5f + 0.5f * cx, 0.5f + 0.5f * cz);
                }
                for (uint32_t i = 0; i < kSegments; ++i)
                {
                    mesh.indices.push_back(center);
                    mesh.indices.push_back(uint16_t(rimBase + (reverseWinding ? i + 1 : i)));
                    mesh.indices.push_back(uint16_t(rimBase + (reverseWinding ? i : i + 1)));
                }
            };

            addCap(kHalfHeight, 1.0f, false);
            addCap(-kHalfHeight, -1.0f, true);
            return mesh;
        }

        LocalMesh buildCone()
        {
            constexpr uint32_t kSegments = 20;
            constexpr float kRadius = 0.5f;
            constexpr float kHalfHeight = 0.55f;
            const float slopeLen = std::sqrt(kRadius * kRadius + 4.0f * kHalfHeight * kHalfHeight);
            const float radialNormal = (2.0f * kHalfHeight) / slopeLen;
            const float upNormal = kRadius / slopeLen;

            LocalMesh mesh;
            for (uint32_t i = 0; i < kSegments; ++i)
            {
                const float u0 = float(i) / float(kSegments);
                const float u1 = float(i + 1) / float(kSegments);
                const float phi0 = u0 * kTwoPi;
                const float phi1 = u1 * kTwoPi;
                const float phiMid = 0.5f * (phi0 + phi1);

                const Vec3 nApex{ radialNormal * std::cos(phiMid), upNormal, -radialNormal * std::sin(phiMid) };
                const Vec3 n0{ radialNormal * std::cos(phi0), upNormal, -radialNormal * std::sin(phi0) };
                const Vec3 n1{ radialNormal * std::cos(phi1), upNormal, -radialNormal * std::sin(phi1) };

                const uint16_t apex = mesh.addVertex({ 0.0f, kHalfHeight, 0.0f }, nApex, (u0 + u1), 0.0f);
                const uint16_t b0 = mesh.addVertex({ kRadius * std::cos(phi0), -kHalfHeight, -kRadius * std::sin(phi0) }, n0, u0 * 2.0f, 1.0f);
                const uint16_t b1 = mesh.addVertex({ kRadius * std::cos(phi1), -kHalfHeight, -kRadius * std::sin(phi1) }, n1, u1 * 2.0f, 1.0f);
                mesh.indices.push_back(apex);
                mesh.indices.push_back(b0);
                mesh.indices.push_back(b1);
            }

            const uint16_t center = mesh.addVertex({ 0.0f, -kHalfHeight, 0.0f }, { 0.0f, -1.0f, 0.0f }, 0.5f, 0.5f);
            const auto rimBase = uint16_t(mesh.vertices.size());
            for (uint32_t i = 0; i <= kSegments; ++i)
            {
                const float phi = float(i) / float(kSegments) * kTwoPi;
                const float cx = std::cos(phi);
                const float cz = -std::sin(phi);
                mesh.addVertex({ kRadius * cx, -kHalfHeight, kRadius * cz }, { 0.0f, -1.0f, 0.0f }, 0.5f + 0.5f * cx, 0.5f + 0.5f * cz);
            }
            for (uint32_t i = 0; i < kSegments; ++i)
            {
                mesh.indices.push_back(center);
                mesh.indices.push_back(uint16_t(rimBase + i + 1));
                mesh.indices.push_back(uint16_t(rimBase + i));
            }
            return mesh;
        }

        LocalMesh buildTorus()
        {
            constexpr uint32_t kMajor = 24;
            constexpr uint32_t kMinor = 12;
            constexpr float kMajorRadius = 0.38f;
            constexpr float kMinorRadius = 0.16f;

            LocalMesh mesh;
            for (uint32_t i = 0; i <= kMajor; ++i)
            {
                const float u = float(i) / float(kMajor);
                const float theta = u * kTwoPi;
                const float cosT = std::cos(theta);
                const float sinT = std::sin(theta);
                for (uint32_t j = 0; j <= kMinor; ++j)
                {
                    const float v = float(j) / float(kMinor);
                    const float phi = v * kTwoPi;
                    const float cosP = std::cos(phi);
                    const float sinP = std::sin(phi);
                    const float ring = kMajorRadius + kMinorRadius * cosP;
                    const Vec3 p{ ring * cosT, kMinorRadius * sinP, -ring * sinT };
                    const Vec3 n{ cosP * cosT, sinP, -cosP * sinT };
                    mesh.addVertex(p, n, u * 3.0f, v);
                }
            }

            const uint32_t stride = kMinor + 1;
            for (uint32_t i = 0; i < kMajor; ++i)
            {
                for (uint32_t j = 0; j < kMinor; ++j)
                {
                    const auto a = uint16_t(i * stride + j);
                    const auto b = uint16_t((i + 1) * stride + j);
                    const auto c = uint16_t((i + 1) * stride + j + 1);
                    const auto d = uint16_t(i * stride + j + 1);
                    mesh.addQuad(a, b, c, d);
                }
            }
            return mesh;
        }

        struct Tri3
        {
            Vec3 a;
            Vec3 b;
            Vec3 c;
        };

        std::vector<Tri3> subdividedIcosahedron(uint32_t subdivisions)
        {
            const float phi = 0.5f * (1.0f + std::sqrt(5.0f));
            const std::array<Vec3, 12> base{
                example::normalize({ -1.0f, phi, 0.0f }),  example::normalize({ 1.0f, phi, 0.0f }),   example::normalize({ -1.0f, -phi, 0.0f }),
                example::normalize({ 1.0f, -phi, 0.0f }),  example::normalize({ 0.0f, -1.0f, phi }),  example::normalize({ 0.0f, 1.0f, phi }),
                example::normalize({ 0.0f, -1.0f, -phi }), example::normalize({ 0.0f, 1.0f, -phi }),  example::normalize({ phi, 0.0f, -1.0f }),
                example::normalize({ phi, 0.0f, 1.0f }),   example::normalize({ -phi, 0.0f, -1.0f }), example::normalize({ -phi, 0.0f, 1.0f }),
            };
            const std::array<std::array<int, 3>, 20> faces{ {
                { 0, 11, 5 }, { 0, 5, 1 }, { 0, 1, 7 }, { 0, 7, 10 }, { 0, 10, 11 }, { 1, 5, 9 }, { 5, 11, 4 }, { 11, 10, 2 }, { 10, 7, 6 }, { 7, 1, 8 },
                { 3, 9, 4 },  { 3, 4, 2 }, { 3, 2, 6 }, { 3, 6, 8 },  { 3, 8, 9 },   { 4, 9, 5 }, { 2, 4, 11 }, { 6, 2, 10 },  { 8, 6, 7 },  { 9, 8, 1 },
            } };

            std::vector<Tri3> triangles;
            triangles.reserve(faces.size());
            for (const auto& f : faces)
            {
                Tri3 tri{ base[f[0]], base[f[1]], base[f[2]] };
                if (example::dot(example::cross(tri.b - tri.a, tri.c - tri.a), tri.a + tri.b + tri.c) < 0.0f)
                {
                    std::swap(tri.b, tri.c);
                }
                triangles.push_back(tri);
            }

            for (uint32_t step = 0; step < subdivisions; ++step)
            {
                std::vector<Tri3> next;
                next.reserve(triangles.size() * 4);
                for (const Tri3& t : triangles)
                {
                    const Vec3 ab = example::normalize(t.a + t.b);
                    const Vec3 bc = example::normalize(t.b + t.c);
                    const Vec3 ca = example::normalize(t.c + t.a);
                    next.push_back({ t.a, ab, ca });
                    next.push_back({ t.b, bc, ab });
                    next.push_back({ t.c, ca, bc });
                    next.push_back({ ab, bc, ca });
                }
                triangles = std::move(next);
            }
            return triangles;
        }

        void sphericalUv(Vec3 dir, float& u, float& v)
        {
            u = std::atan2(-dir.z, dir.x) / kTwoPi + 0.5f;
            v = std::acos(std::clamp(dir.y, -1.0f, 1.0f)) / kPi;
        }

        void computeTriangleUvs(const std::array<Vec3, 3>& dirs, float (&u)[3], float (&v)[3])
        {
            for (int i = 0; i < 3; ++i)
            {
                sphericalUv(dirs[i], u[i], v[i]);
            }
            // Unwrap triangles crossing the longitude seam so UVs stay continuous across the meridian.
            const float maxU = std::max({ u[0], u[1], u[2] });
            const float minU = std::min({ u[0], u[1], u[2] });
            if (maxU - minU > 0.5f)
            {
                for (float& ui : u)
                {
                    if (ui < 0.5f)
                    {
                        ui += 1.0f;
                    }
                }
            }
        }

        LocalMesh buildIcosphere()
        {
            constexpr float kRadius = 0.5f;
            const std::vector<Tri3> triangles = subdividedIcosahedron(2);

            LocalMesh mesh;
            for (const Tri3& tri : triangles)
            {
                const std::array<Vec3, 3> dirs{ tri.a, tri.b, tri.c };
                float u[3]{};
                float v[3]{};
                computeTriangleUvs(dirs, u, v);
                for (int i = 0; i < 3; ++i)
                {
                    mesh.indices.push_back(mesh.addVertex(dirs[i] * kRadius, dirs[i], u[i] * 2.0f, v[i]));
                }
            }
            return mesh;
        }

        LocalMesh buildSteppedTower()
        {
            LocalMesh mesh;
            struct Tier
            {
                float halfWidth;
                float yMin;
                float yMax;
            };
            const std::array<Tier, 4> tiers{ {
                { 0.46f, -0.60f, -0.24f },
                { 0.35f, -0.24f, 0.08f },
                { 0.24f, 0.08f, 0.36f },
                { 0.13f, 0.36f, 0.60f },
            } };
            for (const Tier& tier : tiers)
            {
                appendBox(mesh, { -tier.halfWidth, tier.yMin, -tier.halfWidth }, { tier.halfWidth, tier.yMax, tier.halfWidth }, 1.2f);
            }
            return mesh;
        }

        float rockRadius(Vec3 dir)
        {
            // Evaluated strictly on unit direction so shared triangle corners displace identically with no cracks.
            const float n1 = std::sin(dir.x * 5.3f + 0.7f) * std::cos(dir.y * 4.7f - 0.4f) * std::sin(dir.z * 5.9f + 1.1f);
            const float n2 = std::cos(dir.x * 11.1f - dir.z * 9.7f + 0.5f) * std::sin(dir.y * 10.3f + dir.x * 8.9f);
            const float ridge = 1.0f - std::fabs(std::sin(dir.x * 3.7f + dir.y * 4.1f - dir.z * 3.3f));
            return 0.5f * (0.86f + 0.16f * n1 + 0.07f * n2 + 0.10f * ridge);
        }

        LocalMesh buildRock()
        {
            const std::vector<Tri3> triangles = subdividedIcosahedron(2);
            LocalMesh mesh;
            for (const Tri3& tri : triangles)
            {
                const Vec3 p0 = tri.a * rockRadius(tri.a);
                const Vec3 p1 = tri.b * rockRadius(tri.b);
                const Vec3 p2 = tri.c * rockRadius(tri.c);
                const Vec3 faceNormal = example::normalize(example::cross(p1 - p0, p2 - p0));
                const std::array<Vec3, 3> pts{ p0, p1, p2 };
                const std::array<Vec3, 3> dirs{ tri.a, tri.b, tri.c };
                float u[3]{};
                float v[3]{};
                computeTriangleUvs(dirs, u, v);
                for (int i = 0; i < 3; ++i)
                {
                    mesh.indices.push_back(mesh.addVertex(pts[i], faceNormal, u[i] * 2.0f, v[i]));
                }
            }
            return mesh;
        }

        LocalMesh buildGround()
        {
            constexpr uint32_t kGroundCells = 128;
            constexpr uint32_t kStride = kGroundCells + 1;
            static_assert(kStride * kStride <= 0xFFFFu);

            constexpr float kExtent = float(kGrid) * kPlotSpacing;
            constexpr float kHalfExtent = 0.5f * kExtent;
            constexpr float kCellSize = kExtent / float(kGroundCells);
            constexpr float kNormalStep = 0.5f;

            LocalMesh mesh;
            mesh.vertices.reserve(size_t(kStride) * kStride);
            mesh.indices.reserve(size_t(kGroundCells) * kGroundCells * 6u);

            for (uint32_t iz = 0; iz <= kGroundCells; ++iz)
            {
                const float z = -kHalfExtent + float(iz) * kCellSize;
                for (uint32_t ix = 0; ix <= kGroundCells; ++ix)
                {
                    const float x = -kHalfExtent + float(ix) * kCellSize;
                    const float y = terrainHeight(x, z);
                    const float dhdx = (terrainHeight(x + kNormalStep, z) - terrainHeight(x - kNormalStep, z)) / (2.0f * kNormalStep);
                    const float dhdz = (terrainHeight(x, z + kNormalStep) - terrainHeight(x, z - kNormalStep)) / (2.0f * kNormalStep);
                    const Vec3 normal = example::normalize({ -dhdx, 1.0f, -dhdz });
                    mesh.addVertex({ x, y, z }, normal, x / 8.0f, z / 8.0f);
                }
            }

            for (uint32_t iz = 0; iz < kGroundCells; ++iz)
            {
                for (uint32_t ix = 0; ix < kGroundCells; ++ix)
                {
                    const auto a = uint16_t(iz * kStride + ix);
                    const auto b = uint16_t((iz + 1) * kStride + ix);
                    const auto c = uint16_t((iz + 1) * kStride + ix + 1);
                    const auto d = uint16_t(iz * kStride + ix + 1);
                    mesh.addQuad(a, b, c, d);
                }
            }
            return mesh;
        }

        float valueNoise2D(float x, float y, uint32_t period, uint32_t seed)
        {
            const float fx = x * float(period);
            const float fy = y * float(period);
            const uint32_t x0 = uint32_t(std::floor(fx)) % period;
            const uint32_t y0 = uint32_t(std::floor(fy)) % period;
            const uint32_t x1 = (x0 + 1) % period;
            const uint32_t y1 = (y0 + 1) % period;
            const float tx = fx - std::floor(fx);
            const float ty = fy - std::floor(fy);
            const float sx = tx * tx * (3.0f - 2.0f * tx);
            const float sy = ty * ty * (3.0f - 2.0f * ty);

            const auto sample = [&](uint32_t gx, uint32_t gy) { return float(hash2D(gx, gy, seed) >> 8) * (1.0f / 16777216.0f); };
            const float a = sample(x0, y0);
            const float b = sample(x1, y0);
            const float c = sample(x0, y1);
            const float d = sample(x1, y1);
            const float top = a + (b - a) * sx;
            const float bot = c + (d - c) * sx;
            return top + (bot - top) * sy;
        }

        std::vector<uint32_t> downsampleMip(const std::vector<uint32_t>& src, uint32_t srcSize)
        {
            const uint32_t dstSize = std::max(1u, srcSize / 2u);
            std::vector<uint32_t> dst(size_t(dstSize) * dstSize);
            for (uint32_t y = 0; y < dstSize; ++y)
            {
                for (uint32_t x = 0; x < dstSize; ++x)
                {
                    const uint32_t sx = x * 2;
                    const uint32_t sy = y * 2;
                    const std::array<uint32_t, 4> p{
                        src[size_t(sy) * srcSize + sx],
                        src[size_t(sy) * srcSize + sx + 1],
                        src[size_t(sy + 1) * srcSize + sx],
                        src[size_t(sy + 1) * srcSize + sx + 1],
                    };
                    uint32_t packed = 0;
                    for (uint32_t shift = 0; shift < 32; shift += 8)
                    {
                        uint32_t sum = 0;
                        for (const uint32_t texel : p)
                        {
                            sum += (texel >> shift) & 0xFFu;
                        }
                        packed |= ((sum + 2u) >> 2) << shift;
                    }
                    dst[size_t(y) * dstSize + x] = packed;
                }
            }
            return dst;
        }
    } // namespace

    MeshSet buildMeshes()
    {
        const std::array<LocalMesh, kMeshCount> built{
            buildCube(), buildUvSphere(), buildCylinder(), buildCone(), buildTorus(), buildIcosphere(), buildSteppedTower(), buildRock(), buildGround(),
        };

        MeshSet set;
        for (uint32_t m = 0; m < kMeshCount; ++m)
        {
            const LocalMesh& local = built[m];
            const auto vertexOffset = uint32_t(set.vertices.size());
            const auto indexOffset = uint32_t(set.indices.size());
            float maxRadiusSq = 0.0f;
            float minY = local.vertices.empty() ? 0.0f : local.vertices.front().positionU[1];
            for (const MeshVertex& v : local.vertices)
            {
                const float rSq = v.positionU[0] * v.positionU[0] + v.positionU[1] * v.positionU[1] + v.positionU[2] * v.positionU[2];
                maxRadiusSq = std::max(maxRadiusSq, rSq);
                minY = std::min(minY, v.positionU[1]);
            }
            set.vertices.insert(set.vertices.end(), local.vertices.begin(), local.vertices.end());
            set.indices.insert(set.indices.end(), local.indices.begin(), local.indices.end());
            set.meshes[m] = MeshInfo{
                .indexOffset = indexOffset,
                .indexCount = uint32_t(local.indices.size()),
                .vertexOffset = vertexOffset,
                .boundingRadius = std::sqrt(maxRadiusSq),
            };
            set.minY[m] = minY;
        }
        return set;
    }

    Material buildMaterial(uint32_t index)
    {
        if (index == kGroundMaterial)
        {
            return Material{ .tint = { 0.96f, 0.97f, 0.94f, 1.0f } };
        }
        const float hue = float(index) * 0.61803398875f + 0.13f;
        const Vec3 tint = hsvToRgb(hue, 0.18f + 0.12f * hashFloat01(index * 17u + 3u), 0.92f + 0.08f * hashFloat01(index * 31u + 7u));
        return Material{ .tint = { tint.x, tint.y, tint.z, 1.0f } };
    }

    MaterialTexture buildMaterialTexture(uint32_t index)
    {
        MaterialTexture result;
        result.mips[0].resize(size_t(kTextureSize) * kTextureSize);

        if (index == kGroundMaterial)
        {
            // Tileable multi-octave value noise blending muted grass and earth patches.
            constexpr Vec3 kEarth{ 0.36f, 0.30f, 0.22f };
            constexpr Vec3 kGrassDark{ 0.28f, 0.38f, 0.22f };
            constexpr Vec3 kGrassLight{ 0.42f, 0.49f, 0.30f };
            constexpr uint32_t kSeed = 0x67A5u;

            for (uint32_t y = 0; y < kTextureSize; ++y)
            {
                const float fy = float(y) / float(kTextureSize);
                for (uint32_t x = 0; x < kTextureSize; ++x)
                {
                    const float fx = float(x) / float(kTextureSize);
                    const float patch = 0.60f * valueNoise2D(fx, fy, 4u, kSeed) + 0.40f * valueNoise2D(fx, fy, 8u, kSeed + 19u);
                    const float detail = 0.55f * valueNoise2D(fx, fy, 16u, kSeed + 47u) + 0.30f * valueNoise2D(fx, fy, 32u, kSeed + 83u) +
                                         0.15f * valueNoise2D(fx, fy, 64u, kSeed + 131u);
                    const float grassWeight = std::clamp((patch - 0.28f) * 2.2f, 0.0f, 1.0f);
                    const Vec3 grass = kGrassDark + (kGrassLight - kGrassDark) * detail;
                    const Vec3 soil = kEarth * (0.82f + 0.36f * detail);
                    const Vec3 rgb = soil + (grass - soil) * grassWeight;
                    result.mips[0][size_t(y) * kTextureSize + x] = packRgba8(rgb.x, rgb.y, rgb.z);
                }
            }
        }
        else
        {
            const float baseHue = float(index) * 0.61803398875f;
            const float sat = 0.35f + 0.45f * hashFloat01(index * 13u + 5u);
            const float val = 0.65f + 0.30f * hashFloat01(index * 29u + 11u);
            const Vec3 colorA = hsvToRgb(baseHue, sat, val);
            const Vec3 colorB = hsvToRgb(baseHue + 0.14f + 0.25f * hashFloat01(index * 41u + 19u), sat * 0.75f, val * 0.45f);
            const Vec3 mortar = colorB * 0.55f;

            const uint32_t kind = index % 4u;
            const uint32_t variant = index / 4u;

            for (uint32_t y = 0; y < kTextureSize; ++y)
            {
                const float fy = float(y) / float(kTextureSize);
                for (uint32_t x = 0; x < kTextureSize; ++x)
                {
                    const float fx = float(x) / float(kTextureSize);
                    Vec3 rgb = colorA;

                    if (kind == 0)
                    {
                        // Stripes: horizontal, vertical or diagonal bands with varied frequency.
                        const float freq = float(4u + (variant % 4u) * 4u);
                        const uint32_t orient = variant % 3u;
                        const float coord = orient == 0 ? fx : (orient == 1 ? fy : fx + fy);
                        const float wave = 0.5f + 0.5f * std::sin(coord * freq * kTwoPi);
                        const float mix = wave > 0.5f ? 1.0f : 0.0f;
                        const float accent = 0.85f + 0.15f * std::cos(coord * freq * kTwoPi);
                        rgb = (colorA * mix + colorB * (1.0f - mix)) * accent;
                    }
                    else if (kind == 1)
                    {
                        // Checks: checkerboard with subtle cell bevel.
                        const uint32_t cells = 4u << (variant % 3u);
                        const uint32_t cx = (x * cells) / kTextureSize;
                        const uint32_t cy = (y * cells) / kTextureSize;
                        const bool even = ((cx + cy) & 1u) == 0u;
                        const uint32_t cellSize = kTextureSize / cells;
                        const bool border = (x % cellSize) == 0u || (y % cellSize) == 0u;
                        rgb = border ? mortar : (even ? colorA : colorB);
                    }
                    else if (kind == 2)
                    {
                        // Tileable multi-octave value noise.
                        const uint32_t seed = 0x51A7u + index * 97u;
                        const float n0 = valueNoise2D(fx, fy, 8u, seed);
                        const float n1 = valueNoise2D(fx, fy, 16u, seed + 17u);
                        const float n2 = valueNoise2D(fx, fy, 32u, seed + 53u);
                        const float fbm = 0.55f * n0 + 0.30f * n1 + 0.15f * n2;
                        rgb = colorB + (colorA - colorB) * fbm;
                    }
                    else
                    {
                        // Running-bond bricks with staggered rows and per-brick shade variation.
                        const uint32_t rows = 8u + (variant % 2u) * 8u;
                        const uint32_t cols = rows / 2u;
                        const uint32_t rowHeight = kTextureSize / rows;
                        const uint32_t colWidth = kTextureSize / cols;
                        const uint32_t row = y / rowHeight;
                        const uint32_t shiftedX = (x + (row & 1u) * (colWidth / 2u)) % kTextureSize;
                        const uint32_t col = shiftedX / colWidth;
                        const uint32_t localX = shiftedX % colWidth;
                        const uint32_t localY = y % rowHeight;
                        const bool isMortar = localX < 2u || localY < 2u;
                        if (isMortar)
                        {
                            rgb = mortar;
                        }
                        else
                        {
                            const float jitter = 0.78f + 0.35f * hashFloat01(hash2D(col, row, 0xB12Cu + index));
                            rgb = colorA * jitter;
                        }
                    }

                    result.mips[0][size_t(y) * kTextureSize + x] = packRgba8(rgb.x, rgb.y, rgb.z);
                }
            }
        }

        uint32_t size = kTextureSize;
        for (uint32_t mip = 1; mip < kTextureMips; ++mip)
        {
            result.mips[mip] = downsampleMip(result.mips[mip - 1], size);
            size = std::max(1u, size / 2u);
        }
        return result;
    }

    float terrainHeight(float x, float z)
    {
        return 7.0f * std::sin(x * 0.018f) * std::cos(z * 0.016f) + 3.5f * std::sin(x * 0.043f + z * 0.031f) + 1.5f * std::cos(x * 0.09f - z * 0.07f);
    }

    std::vector<Instance> buildInstances(const MeshSet& meshSet)
    {
        constexpr float kJitter = 0.35f * kPlotSpacing;

        std::vector<Instance> instances;
        instances.reserve(kInstanceCount);

        for (uint32_t gz = 0; gz < kGrid; ++gz)
        {
            for (uint32_t gx = 0; gx < kGrid; ++gx)
            {
                const uint32_t plot = gz * kGrid + gx;
                const float jx = (hashFloat01(plot * 7u + 1u) * 2.0f - 1.0f) * kJitter;
                const float jz = (hashFloat01(plot * 7u + 2u) * 2.0f - 1.0f) * kJitter;
                const float px = (float(gx) - 0.5f * float(kGrid) + 0.5f) * kPlotSpacing + jx;
                const float pz = (float(gz) - 0.5f * float(kGrid) + 0.5f) * kPlotSpacing + jz;

                // Skew scales so small ground clutter is common and tall landmarks are sparse.
                const float tierRoll = hashFloat01(plot * 7u + 3u);
                const float sizeRoll = hashFloat01(plot * 7u + 4u);
                float scale = 0.6f + 1.4f * sizeRoll * sizeRoll;
                uint32_t meshIndex = hashU32(plot * 7u + 5u) % kShapeCount;
                if (tierRoll > 0.99f)
                {
                    scale = 4.5f + 4.5f * sizeRoll;
                    // Landmarks favour towers, rocks, cones and cylinders.
                    const std::array<uint32_t, 4> landmarks{ 6u, 7u, 3u, 2u };
                    meshIndex = landmarks[hashU32(plot * 7u + 5u) & 3u];
                }
                else if (tierRoll > 0.92f)
                {
                    scale = 2.2f + 2.0f * sizeRoll;
                }

                // Rotation is about Y, so the lowest local vertex determines where the mesh rests on the terrain.
                const float py = terrainHeight(px, pz) - meshSet.minY[meshIndex] * scale;
                const float rotationY = hashFloat01(plot * 7u + 6u) * kTwoPi;
                const uint32_t regionBand = uint32_t((gx / 32u) * 8u + (gz / 32u)) % kShapeMaterials;
                const uint32_t materialIndex = (regionBand + (hashU32(plot * 7u + 7u) % 12u)) % kShapeMaterials;

                instances.push_back(
                    Instance{ .positionScale = { px, py, pz, scale }, .rotationY = rotationY, .meshIndex = meshIndex, .materialIndex = materialIndex, .pad = 0 }
                );
            }
        }

        // The terrain surface sits at the origin with identity transform so its world-space vertices align with terrainHeight.
        instances.push_back(
            Instance{ .positionScale = { 0.0f, 0.0f, 0.0f, 1.0f }, .rotationY = 0.0f, .meshIndex = kGroundMesh, .materialIndex = kGroundMaterial, .pad = 0 }
        );
        return instances;
    }
} // namespace scene
