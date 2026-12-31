//----------------------------------------------------------------------------------------------------------------------
/// @file TransientConformanceTests.cpp
/// @brief Observes Transient color, multisample resolve, depth, depth-stencil, reuse, in-pass read, later counted draws and in-pass scopes on a GPU.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/ScopeSpan.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kEdge = 16;
    constexpr Extent3D kExtent{ kEdge, kEdge, 1 };
    constexpr Viewport kViewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) };
    constexpr Rect2D kArea{ 0, 0, kEdge, kEdge };

    constexpr uint32_t kReadEdge = 8;
    constexpr uint32_t kReadPixels = kReadEdge * kReadEdge;
    constexpr uint64_t kReadOutputBytes = uint64_t{ kReadPixels } * 4u * sizeof(float);
    constexpr Extent3D kReadExtent{ kReadEdge, kReadEdge, 1 };
    constexpr Viewport kReadViewport{ .width = static_cast<float>(kReadEdge), .height = static_cast<float>(kReadEdge) };
    constexpr Rect2D kReadArea{ 0, 0, kReadEdge, kReadEdge };

    constexpr uint32_t kOracleEdge = 256;
    constexpr uint32_t kOraclePixels = kOracleEdge * kOracleEdge;
    constexpr uint64_t kOracleOutputBytes = uint64_t{ kOraclePixels } * 4u * sizeof(float);
    constexpr Extent3D kOracleExtent{ kOracleEdge, kOracleEdge, 1 };
    constexpr Viewport kOracleViewport{ .width = static_cast<float>(kOracleEdge), .height = static_cast<float>(kOracleEdge) };
    constexpr Rect2D kOracleArea{ 0, 0, kOracleEdge, kOracleEdge };

    // A 3x viewport expands each DrawOracle/MeshOracle pixel triangle (corners +0.1..+1.3, x+y <= 1.4 in oracle units)
    // to (+0.3..+3.9, x+y <= 4.2), so its centre pixel (3*d + 1, 1) covers all four samples of a 4x MSAA target.
    constexpr uint32_t kResolveScale = 3;
    constexpr uint32_t kResolveEdge = kOracleEdge * kResolveScale;
    constexpr Extent3D kResolveExtent{ kResolveEdge, kResolveEdge, 1 };
    constexpr Viewport kResolveViewport{ .width = static_cast<float>(kResolveEdge), .height = static_cast<float>(kResolveEdge) };
    constexpr Rect2D kResolveArea{ 0, 0, kResolveEdge, kResolveEdge };

    using Float4 = std::array<float, 4>;
    using Half4 = std::array<uint16_t, 4>;

    // Exact in binary16; kSolid matches solidFragmentMain in DrawOracle.slang and pullFragmentMain in PullOracle.slang.
    constexpr ClearColor kClear{ 1.0f, 0.0f, 0.25f, -2.0f };
    constexpr Float4 kClearValue{ 1.0f, 0.0f, 0.25f, -2.0f };
    constexpr ClearColor kClearSecond{ 0.0f, 0.5f, 1.0f, 1.0f };
    constexpr Float4 kClearSecondValue{ 0.0f, 0.5f, 1.0f, 1.0f };
    constexpr Float4 kSolid{ 0.25f, 0.5f, 0.75f, 1.0f };
    constexpr Float4 kColorA{ 0.5f, 0.25f, 0.125f, 1.0f };
    constexpr Float4 kAverage{ 0.625f, 0.25f, 0.5f, -0.5f };

    struct ColorRoot
    {
        Float4 color;
    };
    static_assert(sizeof(ColorRoot) == 16);
    static_assert(std::is_trivially_copyable_v<ColorRoot>);
    static_assert(std::is_standard_layout_v<ColorRoot>);

    // As PullOracle.slang declares it.
    struct PullRoot
    {
        Addr vertices;
    };
    static_assert(sizeof(PullRoot) == 8);
    static_assert(offsetof(PullRoot, vertices) == 0);
    static_assert(std::is_trivially_copyable_v<PullRoot>);
    static_assert(std::is_standard_layout_v<PullRoot>);

    struct PixelColorRoot
    {
        uint32_t edge;
        uint32_t seed;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };
    static_assert(sizeof(PixelColorRoot) == 16);
    static_assert(offsetof(PixelColorRoot, edge) == 0);
    static_assert(offsetof(PixelColorRoot, seed) == 4);
    static_assert(std::is_trivially_copyable_v<PixelColorRoot>);
    static_assert(std::is_standard_layout_v<PixelColorRoot>);

    struct ReadStoreRoot
    {
        Addr destination;
        uint32_t edge;
        uint32_t pad = 0;
    };
    static_assert(sizeof(ReadStoreRoot) == 16);
    static_assert(offsetof(ReadStoreRoot, destination) == 0);
    static_assert(offsetof(ReadStoreRoot, edge) == 8);
    static_assert(std::is_trivially_copyable_v<ReadStoreRoot>);
    static_assert(std::is_standard_layout_v<ReadStoreRoot>);

    // Destroys created objects in dependency order while the kit's frame is still open.
    struct TransientObjects
    {
        Device device;
        std::vector<ShaderLibrary> libraries;
        std::vector<Pipeline> pipelines;
        std::vector<Texture> textures;

        explicit TransientObjects(Device owner) : device(owner)
        {
        }

        TransientObjects(const TransientObjects&) = delete;
        TransientObjects& operator=(const TransientObjects&) = delete;

        ~TransientObjects()
        {
            for (const Pipeline pipeline : pipelines)
            {
                device.destroy(pipeline);
            }
            for (const ShaderLibrary library : libraries)
            {
                device.destroy(library);
            }
            for (const Texture texture : textures)
            {
                device.destroy(texture);
            }
        }

        ShaderLibrary loadLibrary(std::string_view name)
        {
            const ShaderLibrary loaded = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile(name), name), "shader library");
            libraries.push_back(loaded);
            return loaded;
        }

        Pipeline pipeline(const GraphicsPipelineDesc& desc)
        {
            const Pipeline created = test::requireCreated(device.createPipeline(desc), "graphics pipeline");
            pipelines.push_back(created);
            return created;
        }

        Texture texture(Format format, TextureUsage usage, std::string_view label, uint32_t samples = 1, Extent3D extent = kExtent)
        {
            const Texture created = test::requireCreated(
                device.createTexture(TextureDesc{ .format = format, .extent = extent, .samples = samples, .usage = usage, .label = label }), "texture"
            );
            textures.push_back(created);
            return created;
        }
    };

    void requireMsaa4Resolve(Device device)
    {
        const FormatCapabilities caps = device.formatCapabilities(Format::RGBA16Float);
        if (((caps.sampleCounts >> 2) & 1u) == 0 || !caps.resolve)
        {
            SKIP("the device does not support 4-sample RGBA16Float resolve");
        }
    }

    void requireMsaa4ResolveAndDepth(Device device)
    {
        requireMsaa4Resolve(device);
        const FormatCapabilities depthCaps = device.formatCapabilities(Format::D32Float);
        if (((depthCaps.sampleCounts >> 2) & 1u) == 0)
        {
            SKIP("the device does not support 4-sample D32Float depth");
        }
    }

    enum class IndirectForm : uint8_t
    {
        Draw,
        Indexed,
        Mesh,
    };

    std::string_view formName(IndirectForm form)
    {
        switch (form)
        {
        case IndirectForm::Draw: return "drawIndirect";
        case IndirectForm::Indexed: return "drawIndexedIndirect";
        case IndirectForm::Mesh: return "drawMeshTasksIndirect";
        }
        return "";
    }

    // Matches the scrambled permutation in IndirectConformanceTests.cpp and MeshConformanceTests.cpp.
    uint32_t drawIdOf(uint32_t i, uint32_t maxCount)
    {
        return static_cast<uint32_t>((uint64_t{ 7919 } * i + 13) % maxCount);
    }

    template<class T> std::vector<std::byte> bytesOf(std::span<T> values)
    {
        const std::span<const std::byte> bytes = std::as_bytes(values);
        return { bytes.begin(), bytes.end() };
    }

    std::vector<DrawIndirectArgs> drawRecords(uint32_t maxCount, uint32_t firstDrawId)
    {
        std::vector<DrawIndirectArgs> records;
        records.reserve(maxCount);
        for (uint32_t i = 0; i < maxCount; ++i)
        {
            records.push_back(
                DrawIndirectArgs{
                    .drawId = firstDrawId + drawIdOf(i, maxCount), .vertexCount = 3, .instanceCount = 1, .firstVertex = 0, .firstInstance = 1000 + i }
            );
        }
        return records;
    }

    std::vector<DrawIndexedIndirectArgs> indexedRecords(uint32_t maxCount, uint32_t firstDrawId)
    {
        std::vector<DrawIndexedIndirectArgs> records;
        records.reserve(maxCount);
        for (uint32_t i = 0; i < maxCount; ++i)
        {
            records.push_back(
                DrawIndexedIndirectArgs{ .drawId = firstDrawId + drawIdOf(i, maxCount),
                                         .indexCount = 3,
                                         .instanceCount = 1,
                                         .firstIndex = 0,
                                         .baseVertex = 0,
                                         .firstInstance = 1000 + i }
            );
        }
        return records;
    }

    std::vector<DrawMeshTasksIndirectArgs> meshRecords(uint32_t maxCount, uint32_t firstDrawId)
    {
        std::vector<DrawMeshTasksIndirectArgs> records;
        records.reserve(maxCount);
        for (uint32_t i = 0; i < maxCount; ++i)
        {
            records.push_back(DrawMeshTasksIndirectArgs{ .drawId = firstDrawId + drawIdOf(i, maxCount), .x = 1, .y = 1, .z = 1 });
        }
        return records;
    }

    Float4 oracleValueFor(IndirectForm form, uint32_t drawId)
    {
        return { static_cast<float>(drawId + 1), 1.0f, form == IndirectForm::Mesh ? 0.0f : 1.0f, 1.0f };
    }

    // Matches meshFragmentMain in MeshOracle.slang, which decodes a cell from the target pixel rather than the drawId.
    Float4 meshOracleValueAt(size_t x, size_t y)
    {
        constexpr size_t kPlaneCells = 4096;
        constexpr size_t kGroupCells = 16384;
        const size_t cell = x + kOracleEdge * y;
        return { static_cast<float>(cell % kPlaneCells + 1), static_cast<float>(cell / kGroupCells + 1), 0.0f, 1.0f };
    }

    struct PreparedCounted
    {
        Pipeline pipeline{};
        Buffer args{};
        Buffer countBuffer{};
        Buffer indices{};
        uint32_t maxCount = 0;
        std::vector<uint32_t> drawnIds;
    };

    PreparedCounted prepareCountedDraw(
        test::GpuKit& kit,
        TransientObjects& objects,
        ShaderLibrary drawLibrary,
        IndirectForm form,
        uint32_t maxCount,
        uint32_t count,
        uint32_t firstDrawId,
        uint32_t samples
    )
    {
        const uint32_t drawn = std::min(count, maxCount);
        const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
        const DepthStencilState depthState{ .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Less };
        PreparedCounted prepared;
        prepared.maxCount = maxCount;
        prepared.countBuffer = kit.buffer(sizeof(count), Memory::Gpu, BufferUsage::IndirectArgs, std::as_bytes(std::span(&count, 1)));
        prepared.drawnIds.reserve(drawn);
        if (form == IndirectForm::Mesh)
        {
            const ShaderLibrary meshLibrary = objects.loadLibrary("MeshOracle");
            prepared.pipeline = objects.pipeline(
                GraphicsPipelineDesc{ .task = { meshLibrary, "oracleTaskMain" },
                                      .mesh = { meshLibrary, "oracleMeshMain" },
                                      .fragment = { meshLibrary, "meshFragmentMain" },
                                      .depthStencil = depthState,
                                      .colors = targets,
                                      .depthFormat = Format::D32Float,
                                      .samples = samples,
                                      .label = "test.transient.countedMesh" }
            );
            const std::vector<DrawMeshTasksIndirectArgs> records = meshRecords(maxCount, firstDrawId);
            prepared.args = kit.buffer(records.size() * sizeof(DrawMeshTasksIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
            for (uint32_t i = 0; i < drawn; ++i)
            {
                prepared.drawnIds.push_back(records[i].drawId);
            }
            return prepared;
        }
        prepared.pipeline = objects.pipeline(
            GraphicsPipelineDesc{ .vertex = { drawLibrary, "oracleVertexMain" },
                                  .fragment = { drawLibrary, "oracleFragmentMain" },
                                  .depthStencil = depthState,
                                  .colors = targets,
                                  .depthFormat = Format::D32Float,
                                  .samples = samples,
                                  .label = "test.transient.countedDraw" }
        );
        if (form == IndirectForm::Indexed)
        {
            constexpr std::array<uint16_t, 3> kIndices{ 0, 1, 2 };
            prepared.indices = kit.buffer(sizeof(kIndices), Memory::Gpu, BufferUsage::Index, bytesOf(std::span<const uint16_t>(kIndices)));
            const std::vector<DrawIndexedIndirectArgs> records = indexedRecords(maxCount, firstDrawId);
            prepared.args = kit.buffer(records.size() * sizeof(DrawIndexedIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
            for (uint32_t i = 0; i < drawn; ++i)
            {
                prepared.drawnIds.push_back(records[i].drawId);
            }
            return prepared;
        }
        const std::vector<DrawIndirectArgs> records = drawRecords(maxCount, firstDrawId);
        prepared.args = kit.buffer(records.size() * sizeof(DrawIndirectArgs), Memory::Gpu, BufferUsage::IndirectArgs, bytesOf(std::span(records)));
        for (uint32_t i = 0; i < drawn; ++i)
        {
            prepared.drawnIds.push_back(records[i].drawId);
        }
        return prepared;
    }

    void recordCountedDraw(CommandList list, Device device, IndirectForm form, const PreparedCounted& prepared)
    {
        list.setPipeline(prepared.pipeline);
        const Addr args = device.address(prepared.args);
        const Addr count = device.address(prepared.countBuffer);
        switch (form)
        {
        case IndirectForm::Draw: list.drawIndirect(args, prepared.maxCount, count); break;
        case IndirectForm::Indexed: list.drawIndexedIndirect(prepared.indices, IndexType::UInt16, args, prepared.maxCount, count); break;
        case IndirectForm::Mesh: list.drawMeshTasksIndirect(args, prepared.maxCount, count); break;
        }
    }

    // `value` is zero or a normal half-precision value held exactly.
    uint16_t halfOf(float value)
    {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>(sign | (exponent << 10) | ((bits >> 13) & 0x3FFu));
    }

    float halfToFloat(uint16_t bits)
    {
        const uint32_t sign = (uint32_t{ bits } & 0x8000u) << 16;
        const uint32_t exponent = (uint32_t{ bits } >> 10) & 0x1Fu;
        const uint32_t mantissa = uint32_t{ bits } & 0x3FFu;
        if (exponent == 0)
        {
            const float value = std::ldexp(static_cast<float>(mantissa), -24);
            return sign != 0 ? -value : value;
        }
        if (exponent == 31)
        {
            return std::bit_cast<float>(sign | 0x7F800000u | (mantissa << 13));
        }
        return std::bit_cast<float>(sign | ((exponent + 112u) << 23) | (mantissa << 13));
    }

    bool matchesResolveBlend(const Float4& actual, const Float4& a, const Float4& b, float tolerance, float relativeTolerance = 0.0f)
    {
        for (uint32_t k = 0; k <= 4; ++k)
        {
            const float wa = static_cast<float>(k) * 0.25f;
            const float wb = static_cast<float>(4u - k) * 0.25f;
            bool ok = true;
            for (size_t c = 0; c < 4; ++c)
            {
                const float expected = wa * a[c] + wb * b[c];
                const float limit = std::max(tolerance, std::fabs(expected) * relativeTolerance);
                ok = ok && std::fabs(actual[c] - expected) <= limit;
            }
            if (ok)
            {
                return true;
            }
        }
        return false;
    }

    bool matchesResolveBlend3(const Float4& actual, const Float4& a, const Float4& b, const Float4& c, float tolerance)
    {
        for (uint32_t ka = 0; ka <= 4; ++ka)
        {
            for (uint32_t kb = 0; kb <= 4 - ka; ++kb)
            {
                const float wa = static_cast<float>(ka) * 0.25f;
                const float wb = static_cast<float>(kb) * 0.25f;
                const float wc = static_cast<float>(4u - ka - kb) * 0.25f;
                bool ok = true;
                for (size_t ch = 0; ch < 4; ++ch)
                {
                    ok = ok && std::fabs(actual[ch] - (wa * a[ch] + wb * b[ch] + wc * c[ch])) <= tolerance;
                }
                if (ok)
                {
                    return true;
                }
            }
        }
        return false;
    }

    void checkResolveCountedImage(std::span<const std::byte> bytes, std::span<const uint32_t> drawnIds, IndirectForm form)
    {
        constexpr size_t kTotal = size_t{ kResolveEdge } * kResolveEdge;
        REQUIRE(bytes.size() == kTotal * sizeof(Half4));
        std::vector<bool> isDrawn(kOracleEdge, false);
        for (const uint32_t id : drawnIds)
        {
            REQUIRE(id < kOracleEdge);
            isDrawn[id] = true;
        }
        constexpr float kTolerance = 1.0f / 256.0f;
        std::string diff;
        uint32_t found = 0;
        const auto exactMatches = [&](const Half4& actualHalf, const Float4& expected) {
            const Half4 expectedHalf{ halfOf(expected[0]), halfOf(expected[1]), halfOf(expected[2]), halfOf(expected[3]) };
            return std::memcmp(actualHalf.data(), expectedHalf.data(), sizeof(Half4)) == 0;
        };
        for (size_t i = 0; i < kTotal; ++i)
        {
            Half4 actualHalf{};
            std::memcpy(actualHalf.data(), bytes.data() + i * sizeof(Half4), sizeof(Half4));
            const size_t x = i % kResolveEdge;
            const size_t y = i / kResolveEdge;
            bool ok = false;
            if (y < kResolveScale)
            {
                const size_t d = x / kResolveScale;
                const size_t rx = x % kResolveScale;
                const bool hitSelf = d < kOracleEdge && isDrawn[d];
                const bool hitPrev = rx == 0 && d > 0 && d - 1 < kOracleEdge && isDrawn[d - 1];
                const bool isMesh = form == IndirectForm::Mesh;
                const Float4 expectedAtPixel = isMesh ? meshOracleValueAt(x, y) : oracleValueFor(form, static_cast<uint32_t>(d));
                if (hitSelf && rx == 1 && y == 1)
                {
                    ok = exactMatches(actualHalf, expectedAtPixel);
                }
                else if (!hitSelf && !hitPrev)
                {
                    ok = exactMatches(actualHalf, kSolid);
                }
                else
                {
                    const Float4 actual{ halfToFloat(actualHalf[0]), halfToFloat(actualHalf[1]), halfToFloat(actualHalf[2]), halfToFloat(actualHalf[3]) };
                    if (isMesh)
                    {
                        // meshFragmentMain writes the pixel's own cell (overlapping draws agree), and binary16 steps grow to
                        // 0.25-0.5 around ~555, so partly covered edge pixels allow a value-scaled tolerance (1/512, two ULPs).
                        ok = matchesResolveBlend(actual, expectedAtPixel, kSolid, kTolerance, 1.0f / 512.0f);
                    }
                    else if (hitSelf && hitPrev)
                    {
                        ok = matchesResolveBlend3(
                            actual, oracleValueFor(form, static_cast<uint32_t>(d)), oracleValueFor(form, static_cast<uint32_t>(d - 1)), kSolid, kTolerance
                        );
                    }
                    else
                    {
                        const uint32_t neighbor = static_cast<uint32_t>(hitSelf ? d : d - 1);
                        ok = matchesResolveBlend(actual, oracleValueFor(form, neighbor), kSolid, kTolerance);
                    }
                }
            }
            else if (y == kResolveScale)
            {
                ok = exactMatches(actualHalf, kSolid);
            }
            else if (y < kResolveScale * 2)
            {
                ok = exactMatches(actualHalf, kColorA);
            }
            else
            {
                ok = exactMatches(actualHalf, kClearValue);
            }
            if (!ok && ++found <= 8)
            {
                diff += std::format(
                    "({}, {}): ({}, {}, {}, {})\n",
                    x,
                    y,
                    halfToFloat(actualHalf[0]),
                    halfToFloat(actualHalf[1]),
                    halfToFloat(actualHalf[2]),
                    halfToFloat(actualHalf[3])
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    }

    void checkRgba16FloatNear(std::span<const std::byte> bytes, std::span<const Float4> expected, uint32_t edge, float tolerance)
    {
        REQUIRE(bytes.size() == expected.size() * sizeof(Half4));
        std::string diff;
        uint32_t found = 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            Half4 actualHalf{};
            std::memcpy(actualHalf.data(), bytes.data() + i * sizeof(Half4), sizeof(Half4));
            bool ok = true;
            Float4 actual{};
            for (size_t c = 0; c < 4; ++c)
            {
                actual[c] = halfToFloat(actualHalf[c]);
                ok = ok && std::fabs(actual[c] - expected[i][c]) <= tolerance;
            }
            if (ok)
            {
                continue;
            }
            if (++found <= 8)
            {
                diff += std::format(
                    "({}, {}): ({}, {}, {}, {}), expected ({}, {}, {}, {})\n",
                    i % edge,
                    i / edge,
                    actual[0],
                    actual[1],
                    actual[2],
                    actual[3],
                    expected[i][0],
                    expected[i][1],
                    expected[i][2],
                    expected[i][3]
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    }

    void checkRgba16FloatExact(std::span<const std::byte> bytes, std::span<const Float4> expected, uint32_t edge)
    {
        REQUIRE(bytes.size() == expected.size() * sizeof(Half4));
        std::string diff;
        uint32_t found = 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            Half4 actualHalf{};
            std::memcpy(actualHalf.data(), bytes.data() + i * sizeof(Half4), sizeof(Half4));
            const Half4 expectedHalf{ halfOf(expected[i][0]), halfOf(expected[i][1]), halfOf(expected[i][2]), halfOf(expected[i][3]) };
            if (std::memcmp(actualHalf.data(), expectedHalf.data(), sizeof(Half4)) == 0)
            {
                continue;
            }
            if (++found <= 8)
            {
                diff += std::format(
                    "({}, {}): {:04x} {:04x} {:04x} {:04x}, expected {:04x} {:04x} {:04x} {:04x}\n",
                    i % edge,
                    i / edge,
                    actualHalf[0],
                    actualHalf[1],
                    actualHalf[2],
                    actualHalf[3],
                    expectedHalf[0],
                    expectedHalf[1],
                    expectedHalf[2],
                    expectedHalf[3]
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    }

    void checkFloat4Exact(std::span<const Float4> actual, std::span<const Float4> expected, uint32_t edge)
    {
        REQUIRE(actual.size() == expected.size());
        std::string diff;
        uint32_t found = 0;
        for (size_t i = 0; i < expected.size(); ++i)
        {
            const auto actualBits = std::bit_cast<std::array<uint32_t, 4>>(actual[i]);
            const auto expectedBits = std::bit_cast<std::array<uint32_t, 4>>(expected[i]);
            if (actualBits == expectedBits)
            {
                continue;
            }
            if (++found <= 8)
            {
                diff += std::format(
                    "({}, {}): ({}, {}, {}, {}), expected ({}, {}, {}, {})\n",
                    i % edge,
                    i / edge,
                    actual[i][0],
                    actual[i][1],
                    actual[i][2],
                    actual[i][3],
                    expected[i][0],
                    expected[i][1],
                    expected[i][2],
                    expected[i][3]
                );
            }
        }
        if (found > 0)
        {
            diff += std::format("{} pixels differ", found);
        }
        INFO(diff);
        CHECK(diff.empty());
    }

    // Matches pixelColor in ColorReadOracle.slang: exact multiples of 1/256 in [1/256, 255/256].
    Float4 pixelColor(uint32_t x, uint32_t y, uint32_t edge, uint32_t seed)
    {
        const uint32_t base = y * edge + x + seed;
        const uint32_t r = ((base * 37u + 17u) % 255u) + 1u;
        const uint32_t g = ((base * 73u + 53u) % 255u) + 1u;
        const uint32_t b = ((base * 131u + 97u) % 255u) + 1u;
        const uint32_t a = ((base * 29u + 211u) % 255u) + 1u;
        constexpr float kScale = 1.0f / 256.0f;
        return { static_cast<float>(r) * kScale, static_cast<float>(g) * kScale, static_cast<float>(b) * kScale, static_cast<float>(a) * kScale };
    }

    std::vector<Float4> pixelGrid(uint32_t edge, uint32_t seed)
    {
        std::vector<Float4> grid;
        grid.reserve(size_t{ edge } * edge);
        for (uint32_t y = 0; y < edge; ++y)
        {
            for (uint32_t x = 0; x < edge; ++x)
            {
                grid.push_back(pixelColor(x, y, edge, seed));
            }
        }
        return grid;
    }

    std::vector<Float4> halfGrid(const Float4& left, const Float4& right)
    {
        std::vector<Float4> grid;
        grid.reserve(size_t{ kEdge } * kEdge);
        for (uint32_t y = 0; y < kEdge; ++y)
        {
            for (uint32_t x = 0; x < kEdge; ++x)
            {
                grid.push_back(x < kEdge / 2 ? left : right);
            }
        }
        return grid;
    }

    std::vector<std::byte> sentinelFloat4Bytes(size_t count)
    {
        const std::vector<Float4> sentinels(count, Float4{ -1.0f, -2.0f, -3.0f, -4.0f });
        std::vector<std::byte> bytes(sentinels.size() * sizeof(Float4));
        std::memcpy(bytes.data(), sentinels.data(), bytes.size());
        return bytes;
    }

    std::vector<Float4> readFloat4s(test::GpuKit& kit, Buffer buffer, size_t count)
    {
        const std::vector<std::byte> bytes = kit.readBuffer(buffer);
        REQUIRE(bytes.size() == count * sizeof(Float4));
        std::vector<Float4> values(count);
        std::memcpy(values.data(), bytes.data(), bytes.size());
        return values;
    }
} // namespace

TEST_CASE("a Transient 4-sample color target clears, draws and resolves exact pixels", "[conformance][transient]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireMsaa4Resolve(kit.device);
    TransientObjects objects{ kit.device };
    const ShaderLibrary library = objects.loadLibrary("DrawOracle");

    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline pipe = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                              .fragment = { library, "solidFragmentMain" },
                              .colors = targets,
                              .samples = 4,
                              .label = "test.transient.msaa" }
    );
    const Texture msaa = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::Transient, "test.transient.msaaTarget", 4);
    const Texture resolve = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.resolve");

    CommandList list = kit.list(QueueType::Graphics, "test.transient.resolve");
    test::transition(list, msaa, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = msaa, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .resolve = resolve } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.transient.resolve" });
    list.setViewport(kViewport);
    list.setScissor({ 0, 0, kEdge / 2, kEdge });
    list.setPipeline(pipe);
    list.draw(3);
    list.endRenderPass();
    test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    checkRgba16FloatExact(kit.readTexture(resolve, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), halfGrid(kSolid, kClearValue), kEdge);
}

TEST_CASE("a Transient 4-sample color target averages differing samples on resolve", "[conformance][transient]")
{
    test::requireGpu();
    test::GpuKit kit;
    requireMsaa4Resolve(kit.device);
    TransientObjects objects{ kit.device };
    const ShaderLibrary library = objects.loadLibrary("PullOracle");

    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline pipe = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "pullVertexMain" },
                              .fragment = { library, "pullFragmentMain" },
                              .colors = targets,
                              .samples = 4,
                              .label = "test.transient.resolveAverage" }
    );
    const Texture msaa = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::Transient, "test.transient.msaaAverage", 4);
    const Texture resolve = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.resolveAverage");

    // The vertical right edge lies at NDC x = 1 / 16 (pixel x = 8.5), splitting column 8 into two covered and two
    // uncovered samples under both standard 4x sample locations and a 2x2 quadrant grid; the other edges clear [-1, 1].
    constexpr std::array<Float4, 3> triangle{ Float4{ -4.0f, -2.0f, 0.5f, 1.0f }, Float4{ 0.0625f, -2.0f, 0.5f, 1.0f }, Float4{ 0.0625f, 6.0f, 0.5f, 1.0f } };

    CommandList list = kit.list(QueueType::Graphics, "test.transient.resolveAverage");
    const Addr vertices = list.uploadFrameData(std::as_bytes(std::span(triangle)));
    test::transition(list, msaa, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolve, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = msaa, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .resolve = resolve } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kArea, .label = "test.transient.resolveAverage" });
    list.setViewport(kViewport);
    list.setScissor(kArea);
    list.setPipeline(pipe);
    list.pushRoot(PullRoot{ .vertices = vertices });
    list.draw(3);
    list.endRenderPass();
    test::transition(list, resolve, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    std::vector<Float4> expected;
    expected.reserve(size_t{ kEdge } * kEdge);
    for (uint32_t y = 0; y < kEdge; ++y)
    {
        for (uint32_t x = 0; x < kEdge; ++x)
        {
            expected.push_back(x < kEdge / 2 ? kSolid : (x == kEdge / 2 ? kAverage : kClearValue));
        }
    }
    checkRgba16FloatNear(kit.readTexture(resolve, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), expected, kEdge, 1.0f / 256.0f);
}

TEST_CASE("a Transient D32Float depth buffer controls depth testing in its pass", "[conformance][transient]")
{
    test::requireGpu();
    test::GpuKit kit;
    TransientObjects objects{ kit.device };
    const ShaderLibrary library = objects.loadLibrary("DrawOracle");

    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline pipe = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                              .fragment = { library, "solidFragmentMain" },
                              .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Less },
                              .colors = targets,
                              .depthFormat = Format::D32Float,
                              .label = "test.transient.depth" }
    );
    const Texture depth = objects.texture(Format::D32Float, TextureUsage::DepthStencil | TextureUsage::Transient, "test.transient.depthTarget");
    const Texture colorPass = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.depthPass");
    const Texture colorFail = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.depthFail");

    CommandList list = kit.list(QueueType::Graphics, "test.transient.depth");
    test::transition(list, depth, Layout::Undefined, Layout::DepthStencilWrite);
    test::transition(list, colorPass, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, colorFail, Layout::Undefined, Layout::ColorAttachment);

    // fullscreenVertexMain outputs clip-space depth 0.5, so Less passes against 0.75 and rejects against 0.25.
    const std::array passColors{ ColorAttachment{ .texture = colorPass, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear } };
    list.beginRenderPass(
        RenderPassDesc{ .colors = passColors,
                        .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.75f },
                        .area = kArea,
                        .label = "test.transient.depth.pass" }
    );
    list.setViewport(kViewport);
    list.setScissor(kArea);
    list.setPipeline(pipe);
    list.draw(3);
    list.endRenderPass();

    test::transition(list, depth, Layout::DepthStencilWrite, Layout::DepthStencilWrite);

    const std::array failColors{ ColorAttachment{ .texture = colorFail, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear } };
    list.beginRenderPass(
        RenderPassDesc{ .colors = failColors,
                        .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.25f },
                        .area = kArea,
                        .label = "test.transient.depth.fail" }
    );
    list.setViewport(kViewport);
    list.setScissor(kArea);
    list.setPipeline(pipe);
    list.draw(3);
    list.endRenderPass();

    test::transition(list, colorPass, Layout::ColorAttachment, Layout::CopySrc);
    test::transition(list, colorFail, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    const std::vector<Float4> allSolid(size_t{ kEdge } * kEdge, kSolid);
    const std::vector<Float4> allClear(size_t{ kEdge } * kEdge, kClearValue);
    checkRgba16FloatExact(kit.readTexture(colorPass, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), allSolid, kEdge);
    checkRgba16FloatExact(kit.readTexture(colorFail, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), allClear, kEdge);
}

TEST_CASE("a Transient color target is reused across two passes with a barrier from Undefined or ColorAttachment", "[conformance][transient]")
{
    test::requireGpu();
    const Layout between = GENERATE(Layout::Undefined, Layout::ColorAttachment);
    CAPTURE(static_cast<uint32_t>(between));
    test::GpuKit kit;
    requireMsaa4Resolve(kit.device);
    TransientObjects objects{ kit.device };
    const ShaderLibrary library = objects.loadLibrary("DrawOracle");

    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline pipe = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                              .fragment = { library, "solidFragmentMain" },
                              .colors = targets,
                              .samples = 4,
                              .label = "test.transient.reuse" }
    );
    const Texture target = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::Transient, "test.transient.reuseTarget", 4);
    const Texture resolveFirst = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.resolveFirst");
    const Texture resolveSecond = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.resolveSecond");

    CommandList list = kit.list(QueueType::Graphics, "test.transient.reuse");
    test::transition(list, target, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolveFirst, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, resolveSecond, Layout::Undefined, Layout::ColorAttachment);

    const std::array firstColors{ ColorAttachment{
        .texture = target, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .resolve = resolveFirst } };
    list.beginRenderPass(RenderPassDesc{ .colors = firstColors, .area = kArea, .label = "test.transient.first" });
    list.setViewport(kViewport);
    list.setScissor({ 0, 0, kEdge / 2, kEdge });
    list.setPipeline(pipe);
    list.draw(3);
    list.endRenderPass();

    test::transition(list, target, between, Layout::ColorAttachment);

    const std::array secondColors{ ColorAttachment{
        .texture = target, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClearSecond, .resolve = resolveSecond } };
    list.beginRenderPass(RenderPassDesc{ .colors = secondColors, .area = kArea, .label = "test.transient.second" });
    list.setViewport(kViewport);
    list.setScissor({ kEdge / 2, 0, kEdge / 2, kEdge });
    list.setPipeline(pipe);
    list.draw(3);
    list.endRenderPass();

    test::transition(list, resolveFirst, Layout::ColorAttachment, Layout::CopySrc);
    test::transition(list, resolveSecond, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    checkRgba16FloatExact(kit.readTexture(resolveFirst, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), halfGrid(kSolid, kClearValue), kEdge);
    checkRgba16FloatExact(kit.readTexture(resolveSecond, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), halfGrid(kClearSecondValue, kSolid), kEdge);
}

TEST_CASE("a Transient color target written and read in its pass returns exact pixels", "[conformance][transient]")
{
    test::requireGpu();
    test::GpuKit kit;
    if (!kit.device.capabilities().colorAttachmentRead)
    {
        SKIP("the device reports no colorAttachmentRead");
    }
    TransientObjects objects{ kit.device };
    const ShaderLibrary library = objects.loadLibrary("ColorReadOracle");

    const std::array writeTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                              .fragment = { library, "writePixelColorFragmentMain" },
                              .colors = writeTargets,
                              .label = "test.transient.colorRead.writer" }
    );
    const Pipeline reader = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                              .fragment = { library, "readStoreFragmentMain" },
                              .colors = readTargets,
                              .label = "test.transient.colorRead.reader" }
    );
    const Texture target = objects.texture(
        Format::RGBA16Float,
        TextureUsage::RenderTarget | TextureUsage::AttachmentRead | TextureUsage::Transient,
        "test.transient.colorRead.target",
        1,
        kReadExtent
    );
    const Buffer output = kit.buffer(kReadOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kReadPixels));

    CommandList list = kit.list(QueueType::Graphics, "test.transient.colorRead");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::DontCare, .readInPass = true } };
    list.beginRenderPass(RenderPassDesc{ .colors = colors, .area = kReadArea, .label = "test.transient.colorRead" });
    list.setViewport(kReadViewport);
    list.setScissor(kReadArea);
    list.setPipeline(writer);
    list.pushRoot(PixelColorRoot{ .edge = kReadEdge, .seed = 13 });
    list.draw(3);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kReadEdge });
    const std::array accesses{ ResourceAccess{ .buffer = output, .size = kReadOutputBytes, .stage = Stage::FragmentShader, .access = Access::ShaderWrite } };
    list.declareAccess(accesses);
    list.draw(3);
    list.endRenderPass();

    const std::array toCopy{ BufferBarrier{ .buffer = output,
                                            .size = kReadOutputBytes,
                                            .srcStage = Stage::FragmentShader,
                                            .srcAccess = Access::ShaderWrite,
                                            .dstStage = Stage::Copy,
                                            .dstAccess = Access::CopyRead } };
    list.barrier({}, toCopy);
    kit.run(std::array{ list });

    checkFloat4Exact(readFloat4s(kit, output, kReadPixels), pixelGrid(kReadEdge, 13), kReadEdge);
}

TEST_CASE("a Transient D32FloatS8 depth-stencil buffer controls depth and stencil testing in its pass", "[conformance][transient]")
{
    test::requireGpu();
    test::GpuKit kit;
    TransientObjects objects{ kit.device };
    const ShaderLibrary library = objects.loadLibrary("DrawOracle");

    constexpr StencilFaceState kReplace{ .pass = StencilOp::Replace, .compare = CompareOp::Always };
    constexpr StencilFaceState kEqual{ .pass = StencilOp::Keep, .compare = CompareOp::Equal };
    const std::array maskNone{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const std::array maskAll{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const Pipeline writer = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { library, "fullscreenVertexMain" },
                              .fragment = { library, "solidFragmentMain" },
                              .depthStencil = { .depthTest = true,
                                                .depthWrite = true,
                                                .depthCompare = CompareOp::Less,
                                                .stencilTest = true,
                                                .front = kReplace,
                                                .back = kReplace },
                              .colors = maskNone,
                              .depthFormat = Format::D32FloatS8,
                              .label = "test.transient.depthStencil.writer" }
    );
    const Pipeline checker = objects.pipeline(
        GraphicsPipelineDesc{
            .vertex = { library, "fullscreenVertexMain" },
            .fragment = { library, "solidFragmentMain" },
            .depthStencil = { .depthTest = true, .depthWrite = false, .depthCompare = CompareOp::Equal, .stencilTest = true, .front = kEqual, .back = kEqual },
            .colors = maskAll,
            .depthFormat = Format::D32FloatS8,
            .label = "test.transient.depthStencil.checker" }
    );
    const Texture color = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.depthStencil.color");
    const Texture depthStencil = objects.texture(Format::D32FloatS8, TextureUsage::DepthStencil | TextureUsage::Transient, "test.transient.depthStencil.ds");

    CommandList list = kit.list(QueueType::Graphics, "test.transient.depthStencil");
    test::transition(list, color, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, depthStencil, Layout::Undefined, Layout::DepthStencilWrite);
    // fullscreenVertexMain outputs depth 0.5: only the left half receives depth 0.5 and stencil 7, so Equal selects it alone.
    const std::array colors{ ColorAttachment{ .texture = color, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = kClear } };
    list.beginRenderPass(
        RenderPassDesc{ .colors = colors,
                        .depth = { .texture = depthStencil,
                                   .load = LoadOp::Clear,
                                   .store = StoreOp::DontCare,
                                   .clearDepth = 0.75f,
                                   .stencilLoad = LoadOp::Clear,
                                   .stencilStore = StoreOp::DontCare,
                                   .clearStencil = 0 },
                        .area = kArea,
                        .label = "test.transient.depthStencil" }
    );
    list.setViewport(kViewport);
    list.setScissor({ 0, 0, kEdge / 2, kEdge });
    list.setPipeline(writer);
    list.setStencilReference(7);
    list.draw(3);
    list.setScissor(kArea);
    list.setPipeline(checker);
    list.setStencilReference(7);
    list.draw(3);
    list.endRenderPass();

    test::transition(list, color, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    checkRgba16FloatExact(kit.readTexture(color, TextureRegion{ .extent = kExtent }, Format::RGBA16Float), halfGrid(kSolid, kClearValue), kEdge);
}

TEST_CASE("counted draws after a direct draw keep Transient resolved color and depth attachments", "[conformance][transient]")
{
    test::requireGpu();
    const IndirectForm form = GENERATE(IndirectForm::Draw, IndirectForm::Indexed, IndirectForm::Mesh);
    const uint32_t wanted = GENERATE(1u, 16u);
    const bool timed = GENERATE(false, true);
    test::GpuKit kit{ 2, timed };
    if (timed && !kit.device.capabilities().scopeTimings)
    {
        SKIP("the device reports no scopeTimings");
    }
    test::requireIndirectDrawCount(kit.device);
    if (form == IndirectForm::Mesh)
    {
        test::requireMeshTasksIndirect(kit.device);
    }
    requireMsaa4ResolveAndDepth(kit.device);
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    const uint32_t count = maxCount == 1 ? 1u : std::max(1u, maxCount / 2u);
    const uint32_t firstDrawId = maxCount == 1 ? 5u : 0u;
    CAPTURE(formName(form), maxCount, count, firstDrawId, timed);

    TransientObjects objects{ kit.device };
    const ShaderLibrary drawLibrary = objects.loadLibrary("DrawOracle");
    const ShaderLibrary colorReadLibrary = objects.loadLibrary("ColorReadOracle");
    const std::array targets{ ColorTarget{ .format = Format::RGBA16Float } };
    const Pipeline writer = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { colorReadLibrary, "fullscreenVertexMain" },
                              .fragment = { colorReadLibrary, "writeColorFragmentMain" },
                              .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Less },
                              .colors = targets,
                              .depthFormat = Format::D32Float,
                              .samples = 4,
                              .label = "test.transient.countedResolve.writer" }
    );
    const Pipeline solidDepth = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                              .fragment = { drawLibrary, "solidFragmentMain" },
                              .depthStencil = { .depthTest = true, .depthWrite = false, .depthCompare = CompareOp::Less },
                              .colors = targets,
                              .depthFormat = Format::D32Float,
                              .samples = 4,
                              .label = "test.transient.countedResolve.solidDepth" }
    );
    const PreparedCounted prepared = prepareCountedDraw(kit, objects, drawLibrary, form, maxCount, count, firstDrawId, 4);
    const Texture msaa =
        objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget | TextureUsage::Transient, "test.transient.countedResolve.msaa", 4, kResolveExtent);
    const Texture depth =
        objects.texture(Format::D32Float, TextureUsage::DepthStencil | TextureUsage::Transient, "test.transient.countedResolve.depth", 4, kResolveExtent);
    const Texture resolved = objects.texture(Format::RGBA16Float, TextureUsage::RenderTarget, "test.transient.countedResolve.out", 1, kResolveExtent);

    CommandList list = kit.list(QueueType::Graphics, "test.transient.countedResolve");
    test::transition(list, msaa, Layout::Undefined, Layout::ColorAttachment);
    test::transition(list, depth, Layout::Undefined, Layout::DepthStencilWrite);
    test::transition(list, resolved, Layout::Undefined, Layout::ColorAttachment);
    const std::array colors{ ColorAttachment{ .texture = msaa, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .resolve = resolved } };
    list.beginRenderPass(
        RenderPassDesc{ .colors = colors,
                        .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.75f },
                        .area = kResolveArea,
                        .label = "test.transient.countedResolve" }
    );
    list.setViewport(kResolveViewport);
    if (timed)
    {
        list.beginScope("test.transient.countedResolve.directFirst");
    }
    // Direct draw 1 writes kColorA and depth 0.0 on rows 4..5; a lost color or depth lets row 4..5 lose kColorA.
    list.setScissor(Rect2D{ 0, kResolveScale + 1, kResolveEdge, kResolveScale - 1 });
    list.setPipeline(writer);
    list.pushRoot(ColorRoot{ .color = kColorA });
    list.draw(3);
    if (timed)
    {
        list.endScope();
        list.beginScope("test.transient.countedResolve.counted");
    }
    // Counted draw writes its scrambled drawIds at depth 0.0 inside rows 0..2.
    list.setScissor(Rect2D{ 0, 0, kResolveEdge, kResolveScale });
    recordCountedDraw(list, kit.device, form, prepared);
    if (timed)
    {
        list.endScope();
    }
    // Direct draw 2 at depth 0.5 fills only pixels whose depth stayed 0.75; losing depth overwrites rows 4..5 and the drawn centres.
    list.setScissor(Rect2D{ 0, 0, kResolveEdge, kResolveScale * 2 });
    list.setPipeline(solidDepth);
    list.draw(3);
    list.endRenderPass();

    test::transition(list, resolved, Layout::ColorAttachment, Layout::CopySrc);
    kit.run(std::array{ list });

    checkResolveCountedImage(kit.readTexture(resolved, TextureRegion{ .extent = kResolveExtent }, Format::RGBA16Float), prepared.drawnIds, form);
    if (timed)
    {
        kit.nextFrame();
        kit.nextFrame();
        const std::span<const ScopeTiming> timings = kit.device.scopeTimings();
        // The pass reports a time above zero; each scope inside it, one before and one around the counted draw, reports a time
        // within the pass's or, left untimed, zero in both fields.
        REQUIRE(timings.size() == 3u);
        CHECK(timings[0].label == "test.transient.countedResolve");
        test::checkPassTimed(timings[0]);
        for (size_t i = 1; i < timings.size(); ++i)
        {
            CAPTURE(timings[i].label);
            test::checkScopeInPass(timings[i], timings[0]);
        }
    }
}

TEST_CASE("counted draws after a direct draw keep Transient in-pass color read and depth attachments", "[conformance][transient]")
{
    test::requireGpu();
    const IndirectForm form = GENERATE(IndirectForm::Draw, IndirectForm::Indexed, IndirectForm::Mesh);
    const uint32_t wanted = GENERATE(1u, 16u);
    const bool timed = GENERATE(false, true);
    test::GpuKit kit{ 2, timed };
    if (timed && !kit.device.capabilities().scopeTimings)
    {
        SKIP("the device reports no scopeTimings");
    }
    if (!kit.device.capabilities().colorAttachmentRead)
    {
        SKIP("the device reports no colorAttachmentRead");
    }
    test::requireIndirectDrawCount(kit.device);
    if (form == IndirectForm::Mesh)
    {
        test::requireMeshTasksIndirect(kit.device);
    }
    const uint32_t maxCount = test::withinIndirectLimit(kit.device, wanted);
    const uint32_t count = maxCount == 1 ? 1u : std::max(1u, maxCount / 2u);
    const uint32_t firstDrawId = maxCount == 1 ? 5u : 0u;
    CAPTURE(formName(form), maxCount, count, firstDrawId, timed);

    TransientObjects objects{ kit.device };
    const ShaderLibrary drawLibrary = objects.loadLibrary("DrawOracle");
    const ShaderLibrary colorReadLibrary = objects.loadLibrary("ColorReadOracle");
    const std::array writeTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::All } };
    const std::array readTargets{ ColorTarget{ .format = Format::RGBA16Float, .writeMask = ColorWriteMask::None } };
    const Pipeline writer = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { colorReadLibrary, "fullscreenVertexMain" },
                              .fragment = { colorReadLibrary, "writeColorFragmentMain" },
                              .depthStencil = { .depthTest = true, .depthWrite = true, .depthCompare = CompareOp::Less },
                              .colors = writeTargets,
                              .depthFormat = Format::D32Float,
                              .label = "test.transient.countedRead.writer" }
    );
    const Pipeline solidDepth = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { drawLibrary, "fullscreenVertexMain" },
                              .fragment = { drawLibrary, "solidFragmentMain" },
                              .depthStencil = { .depthTest = true, .depthWrite = false, .depthCompare = CompareOp::Less },
                              .colors = writeTargets,
                              .depthFormat = Format::D32Float,
                              .label = "test.transient.countedRead.solidDepth" }
    );
    const Pipeline reader = objects.pipeline(
        GraphicsPipelineDesc{ .vertex = { colorReadLibrary, "fullscreenVertexMain" },
                              .fragment = { colorReadLibrary, "readStoreFragmentMain" },
                              .colors = readTargets,
                              .depthFormat = Format::D32Float,
                              .label = "test.transient.countedRead.reader" }
    );
    const PreparedCounted prepared = prepareCountedDraw(kit, objects, drawLibrary, form, maxCount, count, firstDrawId, 1);
    const Texture target = objects.texture(
        Format::RGBA16Float,
        TextureUsage::RenderTarget | TextureUsage::AttachmentRead | TextureUsage::Transient,
        "test.transient.countedRead.target",
        1,
        kOracleExtent
    );
    const Texture depth =
        objects.texture(Format::D32Float, TextureUsage::DepthStencil | TextureUsage::Transient, "test.transient.countedRead.depth", 1, kOracleExtent);
    const Buffer output = kit.buffer(kOracleOutputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelFloat4Bytes(kOraclePixels));

    CommandList list = kit.list(QueueType::Graphics, "test.transient.countedRead");
    test::transition(list, target, Layout::Undefined, Layout::AttachmentRead);
    test::transition(list, depth, Layout::Undefined, Layout::DepthStencilWrite);
    const std::array colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clear = kClear, .readInPass = true } };
    list.beginRenderPass(
        RenderPassDesc{ .colors = colors,
                        .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .clearDepth = 0.75f },
                        .area = kOracleArea,
                        .label = "test.transient.countedRead" }
    );
    list.setViewport(kOracleViewport);
    if (timed)
    {
        list.beginScope("test.transient.countedRead.directFirst");
    }
    // Direct draw 1 writes kColorA and depth 0.0 on row 2; a lost color or depth lets row 2 lose kColorA.
    list.setScissor(Rect2D{ 0, 2, kOracleEdge, 1 });
    list.setPipeline(writer);
    list.pushRoot(ColorRoot{ .color = kColorA });
    list.draw(3);
    if (timed)
    {
        list.endScope();
        list.beginScope("test.transient.countedRead.counted");
    }
    // Counted draw writes its scrambled drawIds at depth 0.0 inside row 0.
    list.setScissor(Rect2D{ 0, 0, kOracleEdge, 1 });
    recordCountedDraw(list, kit.device, form, prepared);
    if (timed)
    {
        list.endScope();
    }
    // Direct draw 2 at depth 0.5 fills only pixels whose depth stayed 0.75; losing depth overwrites row 2 and the drawn pixels.
    list.setScissor(Rect2D{ 0, 0, kOracleEdge, 3 });
    list.setPipeline(solidDepth);
    list.draw(3);
    list.setScissor(kOracleArea);
    list.colorReadBarrier();
    list.setPipeline(reader);
    list.pushRoot(ReadStoreRoot{ .destination = kit.device.address(output), .edge = kOracleEdge });
    const std::array accesses{ ResourceAccess{ .buffer = output, .size = kOracleOutputBytes, .stage = Stage::FragmentShader, .access = Access::ShaderWrite } };
    list.declareAccess(accesses);
    list.draw(3);
    list.endRenderPass();

    const std::array toCopy{ BufferBarrier{ .buffer = output,
                                            .size = kOracleOutputBytes,
                                            .srcStage = Stage::FragmentShader,
                                            .srcAccess = Access::ShaderWrite,
                                            .dstStage = Stage::Copy,
                                            .dstAccess = Access::CopyRead } };
    list.barrier({}, toCopy);
    kit.run(std::array{ list });

    std::vector<Float4> expected(kOraclePixels, kClearValue);
    for (uint32_t x = 0; x < kOracleEdge; ++x)
    {
        expected[x] = kSolid;
        expected[kOracleEdge + x] = kSolid;
        expected[2 * kOracleEdge + x] = kColorA;
    }
    for (const uint32_t id : prepared.drawnIds)
    {
        REQUIRE(id < kOracleEdge);
        expected[id] = oracleValueFor(form, id);
    }
    checkFloat4Exact(readFloat4s(kit, output, kOraclePixels), expected, kOracleEdge);
    if (timed)
    {
        kit.nextFrame();
        kit.nextFrame();
        const std::span<const ScopeTiming> timings = kit.device.scopeTimings();
        // The pass reports a time above zero; each scope inside it, one before and one around the counted draw, reports a time
        // within the pass's or, left untimed, zero in both fields.
        REQUIRE(timings.size() == 3u);
        CHECK(timings[0].label == "test.transient.countedRead");
        test::checkPassTimed(timings[0]);
        for (size_t i = 1; i < timings.size(); ++i)
        {
            CAPTURE(timings[i].label);
            test::checkScopeInPass(timings[i], timings[0]);
        }
    }
}
