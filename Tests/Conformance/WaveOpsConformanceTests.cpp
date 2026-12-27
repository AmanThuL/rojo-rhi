//----------------------------------------------------------------------------------------------------------------------
/// @file WaveOpsConformanceTests.cpp
/// @brief Observes compute wave operations and wave arrival guarantees on a GPU across any wave size and partial waves.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kGroupSize = 128;
    constexpr uint32_t kGroups = 2;
    constexpr uint32_t kTotalThreads = kGroupSize * kGroups;
    constexpr uint32_t kSentinel = 0xDEADBEEFu;
    constexpr uint32_t kBranchSentinel = 0x55555555u;
    constexpr uint32_t kInvalidLocal = 0xFFFFFFFFu;

    struct alignas(16) WaveBasicRoot
    {
        Addr threads;
        Addr firstCounts;
        Addr firstLocals;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };
    static_assert(alignof(WaveBasicRoot) == 16);
    static_assert(sizeof(WaveBasicRoot) == 32);
    static_assert(offsetof(WaveBasicRoot, threads) == 0);
    static_assert(offsetof(WaveBasicRoot, firstCounts) == 8);
    static_assert(offsetof(WaveBasicRoot, firstLocals) == 16);
    static_assert(offsetof(WaveBasicRoot, pad0) == 24);
    static_assert(offsetof(WaveBasicRoot, pad1) == 28);
    static_assert(std::is_trivially_copyable_v<WaveBasicRoot>);
    static_assert(std::is_standard_layout_v<WaveBasicRoot>);

    struct WaveBasicRecord
    {
        uint32_t laneCount;
        uint32_t laneIndex;
        uint32_t isFirst;
    };
    static_assert(alignof(WaveBasicRecord) == 4);
    static_assert(sizeof(WaveBasicRecord) == 12);
    static_assert(offsetof(WaveBasicRecord, laneCount) == 0);
    static_assert(offsetof(WaveBasicRecord, laneIndex) == 4);
    static_assert(offsetof(WaveBasicRecord, isFirst) == 8);
    static_assert(std::is_trivially_copyable_v<WaveBasicRecord>);
    static_assert(std::is_standard_layout_v<WaveBasicRecord>);

    struct alignas(16) WaveRoot
    {
        Addr input;
        Addr output;
    };
    static_assert(alignof(WaveRoot) == 16);
    static_assert(sizeof(WaveRoot) == 16);
    static_assert(offsetof(WaveRoot, input) == 0);
    static_assert(offsetof(WaveRoot, output) == 8);
    static_assert(std::is_trivially_copyable_v<WaveRoot>);
    static_assert(std::is_standard_layout_v<WaveRoot>);

    struct alignas(16) ArrivalRoot
    {
        Addr input;
        Addr totals;
        Addr branchOut;
        Addr records;
    };
    static_assert(alignof(ArrivalRoot) == 16);
    static_assert(sizeof(ArrivalRoot) == 32);
    static_assert(offsetof(ArrivalRoot, input) == 0);
    static_assert(offsetof(ArrivalRoot, totals) == 8);
    static_assert(offsetof(ArrivalRoot, branchOut) == 16);
    static_assert(offsetof(ArrivalRoot, records) == 24);
    static_assert(std::is_trivially_copyable_v<ArrivalRoot>);
    static_assert(std::is_standard_layout_v<ArrivalRoot>);

    struct WaveInput
    {
        uint32_t u = 0;
        int32_t s = 0;
        float f = 0.0f;
        uint32_t u3x = 0;
        uint32_t u3y = 0;
        uint32_t u3z = 0;
        int32_t i3x = 0;
        int32_t i3y = 0;
        int32_t i3z = 0;
        float f4x = 0.0f;
        float f4y = 0.0f;
        float f4z = 0.0f;
        float f4w = 0.0f;
        uint32_t prefixCond = 0;
        uint32_t variedCond = 0;
        uint32_t sparseCond = 0;
        uint32_t allFalseCond = 0;
        uint32_t allTrueCond = 0;
    };
    static_assert(alignof(WaveInput) == 4);
    static_assert(sizeof(WaveInput) == 72);
    static_assert(offsetof(WaveInput, u) == 0);
    static_assert(offsetof(WaveInput, s) == 4);
    static_assert(offsetof(WaveInput, f) == 8);
    static_assert(offsetof(WaveInput, u3x) == 12);
    static_assert(offsetof(WaveInput, u3y) == 16);
    static_assert(offsetof(WaveInput, u3z) == 20);
    static_assert(offsetof(WaveInput, i3x) == 24);
    static_assert(offsetof(WaveInput, i3y) == 28);
    static_assert(offsetof(WaveInput, i3z) == 32);
    static_assert(offsetof(WaveInput, f4x) == 36);
    static_assert(offsetof(WaveInput, f4y) == 40);
    static_assert(offsetof(WaveInput, f4z) == 44);
    static_assert(offsetof(WaveInput, f4w) == 48);
    static_assert(offsetof(WaveInput, prefixCond) == 52);
    static_assert(offsetof(WaveInput, variedCond) == 56);
    static_assert(offsetof(WaveInput, sparseCond) == 60);
    static_assert(offsetof(WaveInput, allFalseCond) == 64);
    static_assert(offsetof(WaveInput, allTrueCond) == 68);
    static_assert(std::is_trivially_copyable_v<WaveInput>);
    static_assert(std::is_standard_layout_v<WaveInput>);

    struct WaveRecord
    {
        uint32_t laneCount;
        uint32_t laneIndex;
        uint32_t isFirst;
        uint32_t leader;

        uint32_t firstU;
        int32_t firstS;
        float firstF;
        uint32_t firstU3x;
        uint32_t firstU3y;
        uint32_t firstU3z;
        int32_t firstI3x;
        int32_t firstI3y;
        int32_t firstI3z;
        float firstF4x;
        float firstF4y;
        float firstF4z;
        float firstF4w;

        uint32_t sumU;
        int32_t sumS;
        float sumF;
        uint32_t sumU3x;
        uint32_t sumU3y;
        uint32_t sumU3z;
        int32_t sumI3x;
        int32_t sumI3y;
        int32_t sumI3z;
        float sumF4x;
        float sumF4y;
        float sumF4z;
        float sumF4w;

        uint32_t prefixU;
        int32_t prefixS;
        float prefixF;
        uint32_t prefixU3x;
        uint32_t prefixU3y;
        uint32_t prefixU3z;
        int32_t prefixI3x;
        int32_t prefixI3y;
        int32_t prefixI3z;
        float prefixF4x;
        float prefixF4y;
        float prefixF4z;
        float prefixF4w;
        uint32_t prefixCount;

        uint32_t variedCount;
        uint32_t sparseCount;
        uint32_t allFalseCount;
        uint32_t allTrueCount;
    };
    static_assert(alignof(WaveRecord) == 4);
    static_assert(sizeof(WaveRecord) == 192);
    static_assert(offsetof(WaveRecord, laneCount) == 0);
    static_assert(offsetof(WaveRecord, laneIndex) == 4);
    static_assert(offsetof(WaveRecord, isFirst) == 8);
    static_assert(offsetof(WaveRecord, leader) == 12);
    static_assert(offsetof(WaveRecord, firstU) == 16);
    static_assert(offsetof(WaveRecord, firstS) == 20);
    static_assert(offsetof(WaveRecord, firstF) == 24);
    static_assert(offsetof(WaveRecord, firstU3x) == 28);
    static_assert(offsetof(WaveRecord, firstU3y) == 32);
    static_assert(offsetof(WaveRecord, firstU3z) == 36);
    static_assert(offsetof(WaveRecord, firstI3x) == 40);
    static_assert(offsetof(WaveRecord, firstI3y) == 44);
    static_assert(offsetof(WaveRecord, firstI3z) == 48);
    static_assert(offsetof(WaveRecord, firstF4x) == 52);
    static_assert(offsetof(WaveRecord, firstF4y) == 56);
    static_assert(offsetof(WaveRecord, firstF4z) == 60);
    static_assert(offsetof(WaveRecord, firstF4w) == 64);
    static_assert(offsetof(WaveRecord, sumU) == 68);
    static_assert(offsetof(WaveRecord, sumS) == 72);
    static_assert(offsetof(WaveRecord, sumF) == 76);
    static_assert(offsetof(WaveRecord, sumU3x) == 80);
    static_assert(offsetof(WaveRecord, sumU3y) == 84);
    static_assert(offsetof(WaveRecord, sumU3z) == 88);
    static_assert(offsetof(WaveRecord, sumI3x) == 92);
    static_assert(offsetof(WaveRecord, sumI3y) == 96);
    static_assert(offsetof(WaveRecord, sumI3z) == 100);
    static_assert(offsetof(WaveRecord, sumF4x) == 104);
    static_assert(offsetof(WaveRecord, sumF4y) == 108);
    static_assert(offsetof(WaveRecord, sumF4z) == 112);
    static_assert(offsetof(WaveRecord, sumF4w) == 116);
    static_assert(offsetof(WaveRecord, prefixU) == 120);
    static_assert(offsetof(WaveRecord, prefixS) == 124);
    static_assert(offsetof(WaveRecord, prefixF) == 128);
    static_assert(offsetof(WaveRecord, prefixU3x) == 132);
    static_assert(offsetof(WaveRecord, prefixU3y) == 136);
    static_assert(offsetof(WaveRecord, prefixU3z) == 140);
    static_assert(offsetof(WaveRecord, prefixI3x) == 144);
    static_assert(offsetof(WaveRecord, prefixI3y) == 148);
    static_assert(offsetof(WaveRecord, prefixI3z) == 152);
    static_assert(offsetof(WaveRecord, prefixF4x) == 156);
    static_assert(offsetof(WaveRecord, prefixF4y) == 160);
    static_assert(offsetof(WaveRecord, prefixF4z) == 164);
    static_assert(offsetof(WaveRecord, prefixF4w) == 168);
    static_assert(offsetof(WaveRecord, prefixCount) == 172);
    static_assert(offsetof(WaveRecord, variedCount) == 176);
    static_assert(offsetof(WaveRecord, sparseCount) == 180);
    static_assert(offsetof(WaveRecord, allFalseCount) == 184);
    static_assert(offsetof(WaveRecord, allTrueCount) == 188);
    static_assert(std::is_trivially_copyable_v<WaveRecord>);
    static_assert(std::is_standard_layout_v<WaveRecord>);

    struct ArrivalRecord
    {
        uint32_t countStart;
        uint32_t leaderStart;
        uint32_t isFirstStart;

        uint32_t countAfterFlagBranch;
        uint32_t leaderAfterFlagBranch;
        uint32_t isFirstAfterFlagBranch;
        uint32_t tookFlagBranch;
        uint32_t flagBranchSum;

        uint32_t countAfterLaneBranch;
        uint32_t leaderAfterLaneBranch;
        uint32_t isFirstAfterLaneBranch;
        uint32_t tookLaneBranch;
        uint32_t laneBranchSum;

        uint32_t countAfterBarrier;
        uint32_t leaderAfterBarrier;
        uint32_t isFirstAfterBarrier;

        uint32_t laneIndex;
        uint32_t neighbour;
    };
    static_assert(alignof(ArrivalRecord) == 4);
    static_assert(sizeof(ArrivalRecord) == 72);
    static_assert(offsetof(ArrivalRecord, countStart) == 0);
    static_assert(offsetof(ArrivalRecord, leaderStart) == 4);
    static_assert(offsetof(ArrivalRecord, isFirstStart) == 8);
    static_assert(offsetof(ArrivalRecord, countAfterFlagBranch) == 12);
    static_assert(offsetof(ArrivalRecord, leaderAfterFlagBranch) == 16);
    static_assert(offsetof(ArrivalRecord, isFirstAfterFlagBranch) == 20);
    static_assert(offsetof(ArrivalRecord, tookFlagBranch) == 24);
    static_assert(offsetof(ArrivalRecord, flagBranchSum) == 28);
    static_assert(offsetof(ArrivalRecord, countAfterLaneBranch) == 32);
    static_assert(offsetof(ArrivalRecord, leaderAfterLaneBranch) == 36);
    static_assert(offsetof(ArrivalRecord, isFirstAfterLaneBranch) == 40);
    static_assert(offsetof(ArrivalRecord, tookLaneBranch) == 44);
    static_assert(offsetof(ArrivalRecord, laneBranchSum) == 48);
    static_assert(offsetof(ArrivalRecord, countAfterBarrier) == 52);
    static_assert(offsetof(ArrivalRecord, leaderAfterBarrier) == 56);
    static_assert(offsetof(ArrivalRecord, isFirstAfterBarrier) == 60);
    static_assert(offsetof(ArrivalRecord, laneIndex) == 64);
    static_assert(offsetof(ArrivalRecord, neighbour) == 68);
    static_assert(std::is_trivially_copyable_v<ArrivalRecord>);
    static_assert(std::is_standard_layout_v<ArrivalRecord>);

    // Destroys the pipeline before its shader library while the kit's frame is still open.
    struct WaveObjects
    {
        Device device;
        ShaderLibrary library{};
        Pipeline pipeline{};

        ~WaveObjects()
        {
            if (pipeline.bits != 0)
            {
                device.destroy(pipeline);
            }
            if (library.bits != 0)
            {
                device.destroy(library);
            }
        }
    };

    template<class T> std::vector<T> readTyped(test::GpuKit& kit, Buffer buffer, size_t expectedCount)
    {
        const std::vector<std::byte> bytes = kit.readBuffer(buffer);
        REQUIRE(bytes.size() == expectedCount * sizeof(T));
        std::vector<T> values(expectedCount);
        std::memcpy(values.data(), bytes.data(), bytes.size());
        return values;
    }

    std::vector<std::byte> sentinelBytes(size_t totalBytes, uint32_t pattern)
    {
        std::vector<uint32_t> words(totalBytes / sizeof(uint32_t), pattern);
        std::vector<std::byte> bytes(totalBytes);
        std::memcpy(bytes.data(), words.data(), totalBytes);
        return bytes;
    }

    std::vector<WaveRecord> runWaveOps(test::GpuKit& kit, std::span<const WaveInput> inputs)
    {
        REQUIRE(inputs.size() == kTotalThreads);
        const std::vector<std::byte> blob = test::shaderLibraryFile("WaveOpsOracle");
        WaveObjects objects{ .device = kit.device };
        objects.library = test::requireCreated(kit.device.loadShaderLibrary(blob, "WaveOpsOracle"), "shader library");
        objects.pipeline = test::requireCreated(
            kit.device.createPipeline(ComputePipelineDesc{ .compute = { objects.library, "waveOpsMain" }, .label = "test.waveOps" }), "pipeline"
        );

        const uint64_t inputBytes = inputs.size_bytes();
        const uint64_t outputBytes = uint64_t{ kTotalThreads } * sizeof(WaveRecord);
        const Buffer input = kit.buffer(inputBytes, Memory::Gpu, BufferUsage::None, std::as_bytes(inputs));
        const Buffer output = kit.buffer(outputBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes(outputBytes, kSentinel));

        CommandList list = kit.list(QueueType::Graphics, "test.waveOps");
        list.setPipeline(objects.pipeline);
        list.pushRoot(WaveRoot{ .input = kit.device.address(input), .output = kit.device.address(output) });
        const std::array accesses{
            ResourceAccess{ .buffer = input, .size = inputBytes, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
            ResourceAccess{ .buffer = output, .size = outputBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
        };
        list.declareAccess(accesses);
        list.dispatch(kGroups, 1, 1);
        const std::array barriers{ BufferBarrier{ .buffer = output,
                                                  .size = outputBytes,
                                                  .srcStage = Stage::ComputeShader,
                                                  .srcAccess = Access::ShaderWrite,
                                                  .dstStage = Stage::Copy,
                                                  .dstAccess = Access::CopyRead } };
        list.barrier({}, barriers);
        kit.run(std::array{ list });

        return readTyped<WaveRecord>(kit, output, kTotalThreads);
    }

    struct WaveMember
    {
        uint32_t local = 0;
        uint32_t global = 0;
        uint32_t laneIndex = 0;
    };

    struct Wave
    {
        uint32_t group = 0;
        uint32_t leader = 0;
        uint32_t laneCount = 0;
        std::vector<WaveMember> members; // Sorted by ascending laneIndex.
    };

    // Derives wave membership purely from the recorded (group, leader) pairs, without assuming wave size, full waves,
    // one wave size across the dispatch, or any mapping from thread index to lane index.
    std::vector<Wave> groupWaves(const Limits& limits, std::span<const WaveRecord> records)
    {
        REQUIRE(records.size() == kTotalThreads);
        CHECK(limits.minWaveSize > 0);
        CHECK(limits.minWaveSize <= limits.maxWaveSize);

        std::vector<Wave> waves;
        for (uint32_t group = 0; group < kGroups; ++group)
        {
            std::map<uint32_t, std::vector<uint32_t>> byLeader;
            for (uint32_t local = 0; local < kGroupSize; ++local)
            {
                const uint32_t global = group * kGroupSize + local;
                const WaveRecord& rec = records[global];
                CAPTURE(group, local, rec.laneCount, rec.laneIndex, rec.isFirst, rec.leader, limits.minWaveSize, limits.maxWaveSize);
                CHECK(rec.laneCount >= limits.minWaveSize);
                CHECK(rec.laneCount <= limits.maxWaveSize);
                CHECK((rec.isFirst == 0u || rec.isFirst == 1u));
                REQUIRE(rec.leader < kGroupSize);
                byLeader[rec.leader].push_back(local);
            }

            uint32_t covered = 0;
            for (const auto& [leader, locals] : byLeader)
            {
                REQUIRE(!locals.empty());
                const uint32_t waveLaneCount = records[group * kGroupSize + locals.front()].laneCount;
                CAPTURE(group, leader, waveLaneCount, locals.size());
                CHECK(locals.size() <= waveLaneCount);

                std::set<uint32_t> seenLanes;
                std::vector<WaveMember> members;
                members.reserve(locals.size());
                uint32_t firstCount = 0;
                uint32_t firstLaneIndex = UINT32_MAX;
                uint32_t firstLocal = UINT32_MAX;
                uint32_t minLaneIndex = UINT32_MAX;

                for (const uint32_t local : locals)
                {
                    const uint32_t global = group * kGroupSize + local;
                    const WaveRecord& rec = records[global];
                    CAPTURE(local, rec.laneCount, rec.laneIndex, rec.isFirst);
                    CHECK(rec.laneCount == waveLaneCount);
                    CHECK(rec.laneIndex < waveLaneCount);
                    CHECK(seenLanes.insert(rec.laneIndex).second);
                    minLaneIndex = std::min(minLaneIndex, rec.laneIndex);
                    if (rec.isFirst == 1u)
                    {
                        ++firstCount;
                        firstLaneIndex = rec.laneIndex;
                        firstLocal = local;
                    }
                    members.push_back(WaveMember{ .local = local, .global = global, .laneIndex = rec.laneIndex });
                }

                CHECK(firstCount == 1u);
                CHECK(firstLaneIndex == minLaneIndex);
                CHECK(firstLocal == leader);

                std::ranges::sort(members, {}, &WaveMember::laneIndex);
                covered += static_cast<uint32_t>(members.size());
                waves.push_back(Wave{ .group = group, .leader = leader, .laneCount = waveLaneCount, .members = std::move(members) });
            }
            CHECK(covered == kGroupSize);
        }
        return waves;
    }

    // Small exact binary floats (multiples of 1/8 in [-8, +8]): every sum of up to 128 terms in any order is exact.
    float exactSmallFloat(int32_t numerator)
    {
        return static_cast<float>(numerator) * 0.125f;
    }

    std::vector<WaveInput> makeValueInputs()
    {
        std::vector<WaveInput> inputs(kTotalThreads);
        for (uint32_t group = 0; group < kGroups; ++group)
        {
            for (uint32_t local = 0; local < kGroupSize; ++local)
            {
                const uint32_t global = group * kGroupSize + local;
                const uint32_t mixed = global * 2654435761u + 0x9E3779B9u;
                const int32_t signedBase = static_cast<int32_t>((global % 29u) * 7u) - 98;
                const int32_t signedVal =
                    ((global & 1u) != 0u) ? -signedBase - static_cast<int32_t>(group * 5u + 1u) : signedBase + static_cast<int32_t>(group * 3u + 2u);
                const int32_t i3x = static_cast<int32_t>((global * 9u + group * 7u) % 41u) - 20;
                const int32_t i3y = static_cast<int32_t>((global * 13u + 5u) % 53u) - 26;
                const int32_t i3z = (((global ^ group) & 1u) != 0u ? -1 : 1) * static_cast<int32_t>((global % 19u) + 1u);
                const int32_t fNum = static_cast<int32_t>((global * 11u + group * 5u) % 65u) - 32;
                const int32_t fxNum = static_cast<int32_t>((global * 7u + 3u) % 49u) - 24;
                const int32_t fyNum = static_cast<int32_t>((global * 13u + 1u) % 41u) - 20;
                const int32_t fzNum = static_cast<int32_t>((global * 17u + 9u) % 33u) - 16;
                const int32_t fwNum = static_cast<int32_t>((global * 19u + 7u) % 57u) - 28;

                inputs[global] = WaveInput{
                    .u = 100u + (mixed & 0xFFFFu),
                    .s = signedVal,
                    .f = exactSmallFloat(fNum),
                    .u3x = 0x80000000u + global * 37u + 11u,
                    .u3y = (mixed >> 8) & 0x7FFFu,
                    .u3z = 0x7F000001u + global * 13u,
                    .i3x = i3x,
                    .i3y = i3y,
                    .i3z = i3z,
                    .f4x = exactSmallFloat(fxNum),
                    .f4y = exactSmallFloat(fyNum),
                    .f4z = exactSmallFloat(fzNum),
                    .f4w = exactSmallFloat(fwNum),
                    .prefixCond = (((mixed >> 24) % 3u) == 0u) ? 1u : 0u,
                    .variedCond = (((mixed >> 21) % 3u) == 0u) ? 1u : 0u,
                    .sparseCond = ((((global * 1103515245u + 12345u) >> 20) % 7u) == 0u) ? 1u : 0u,
                    .allFalseCond = 0u,
                    .allTrueCond = 1u,
                };
            }
        }
        return inputs;
    }

    struct ArrivalSample
    {
        uint32_t count = 0;
        uint32_t leader = 0;
        uint32_t isFirst = 0;
        uint32_t tookBranch = 0;
        uint32_t branchSum = 0;
    };

    // Reconstructs the 128 threads of one group by their reported leader at one arrival point, checking bucket
    // self-consistency (every member reports the bucket's population, exactly one reports first lane, and that member
    // is the leader) and optionally verifying a post-branch reduction against the bucket's recorded branch flags.
    std::set<std::vector<uint32_t>> checkArrivalPoint(
        uint32_t group, std::string_view pointName, const Limits& limits, std::span<const ArrivalSample, kGroupSize> samples, bool checkBranchSum
    )
    {
        std::map<uint32_t, std::vector<uint32_t>> byLeader;
        for (uint32_t local = 0; local < kGroupSize; ++local)
        {
            const ArrivalSample& sample = samples[local];
            CAPTURE(group, pointName, local, sample.count, sample.leader, sample.isFirst);
            CHECK((sample.isFirst == 0u || sample.isFirst == 1u));
            REQUIRE(sample.leader < kGroupSize);
            byLeader[sample.leader].push_back(local);
        }

        std::set<std::vector<uint32_t>> partition;
        uint32_t covered = 0;
        for (auto& [leader, locals] : byLeader)
        {
            std::ranges::sort(locals);
            const uint32_t population = static_cast<uint32_t>(locals.size());
            CAPTURE(group, pointName, leader, population, limits.maxWaveSize);
            CHECK(population >= 1u);
            CHECK(population <= limits.maxWaveSize);

            uint32_t firstCount = 0;
            uint32_t firstLocal = kInvalidLocal;
            uint32_t expectedBranchSum = 0;
            for (const uint32_t local : locals)
            {
                const ArrivalSample& sample = samples[local];
                CAPTURE(local, sample.count, sample.isFirst, sample.tookBranch, sample.branchSum);
                CHECK(sample.count == population);
                if (sample.isFirst == 1u)
                {
                    ++firstCount;
                    firstLocal = local;
                }
                if (checkBranchSum)
                {
                    CHECK((sample.tookBranch == 0u || sample.tookBranch == 1u));
                    expectedBranchSum += sample.tookBranch;
                }
            }

            CHECK(firstCount == 1u);
            CHECK(firstLocal == leader);
            if (checkBranchSum)
            {
                for (const uint32_t local : locals)
                {
                    CAPTURE(local, samples[local].branchSum, expectedBranchSum);
                    CHECK(samples[local].branchSum == expectedBranchSum);
                }
            }

            covered += population;
            partition.insert(std::move(locals));
        }
        CHECK(covered == kGroupSize);
        return partition;
    }
} // namespace

TEST_CASE("basic wave queries are consistent within Limits wave size bounds", "[conformance][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    const Limits& limits = kit.device.capabilities().limits;
    REQUIRE(limits.minWaveSize > 0);
    REQUIRE(limits.minWaveSize <= limits.maxWaveSize);

    const std::vector<std::byte> blob = test::shaderLibraryFile("WaveBasicOracle");
    WaveObjects objects{ .device = kit.device };
    objects.library = test::requireCreated(kit.device.loadShaderLibrary(blob, "WaveBasicOracle"), "shader library");
    objects.pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { objects.library, "waveBasicMain" }, .label = "test.waveBasic" }), "pipeline"
    );

    const uint64_t threadsBytes = uint64_t{ kTotalThreads } * sizeof(WaveBasicRecord);
    const uint64_t countsBytes = uint64_t{ kGroups } * sizeof(uint32_t);
    const uint64_t localsBytes = uint64_t{ kTotalThreads } * sizeof(uint32_t);
    const Buffer threads = kit.buffer(threadsBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes(threadsBytes, kSentinel));
    const Buffer firstCounts = kit.buffer(countsBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes(countsBytes, kSentinel));
    const Buffer firstLocals = kit.buffer(localsBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes(localsBytes, kSentinel));

    CommandList list = kit.list(QueueType::Graphics, "test.waveBasic");
    list.setPipeline(objects.pipeline);
    list.pushRoot(
        WaveBasicRoot{ .threads = kit.device.address(threads), .firstCounts = kit.device.address(firstCounts), .firstLocals = kit.device.address(firstLocals) }
    );
    const std::array accesses{
        ResourceAccess{ .buffer = threads, .size = threadsBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
        ResourceAccess{ .buffer = firstCounts, .size = countsBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
        ResourceAccess{ .buffer = firstLocals, .size = localsBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
    };
    list.declareAccess(accesses);
    list.dispatch(kGroups, 1, 1);
    const std::array barriers{
        BufferBarrier{ .buffer = threads,
                       .size = threadsBytes,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
        BufferBarrier{ .buffer = firstCounts,
                       .size = countsBytes,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
        BufferBarrier{ .buffer = firstLocals,
                       .size = localsBytes,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
    };
    list.barrier({}, barriers);
    kit.run(std::array{ list });

    const std::vector<WaveBasicRecord> observedThreads = readTyped<WaveBasicRecord>(kit, threads, kTotalThreads);
    const std::vector<uint32_t> observedCounts = readTyped<uint32_t>(kit, firstCounts, kGroups);
    const std::vector<uint32_t> observedLocals = readTyped<uint32_t>(kit, firstLocals, kTotalThreads);

    const uint32_t minWaves = (kGroupSize + limits.maxWaveSize - 1u) / limits.maxWaveSize;
    const uint32_t maxWaves = (kGroupSize + limits.minWaveSize - 1u) / limits.minWaveSize;

    for (uint32_t group = 0; group < kGroups; ++group)
    {
        std::set<uint32_t> expectedFirstLocals;
        std::map<uint32_t, std::vector<uint32_t>> lanesByCount;
        std::map<uint32_t, std::vector<uint32_t>> firstLanesByCount;

        for (uint32_t local = 0; local < kGroupSize; ++local)
        {
            const WaveBasicRecord& rec = observedThreads[group * kGroupSize + local];
            CAPTURE(group, local, rec.laneCount, rec.laneIndex, rec.isFirst, limits.minWaveSize, limits.maxWaveSize);
            CHECK(rec.laneCount >= limits.minWaveSize);
            CHECK(rec.laneCount <= limits.maxWaveSize);
            CHECK(rec.laneIndex < rec.laneCount);
            CHECK((rec.isFirst == 0u || rec.isFirst == 1u));

            lanesByCount[rec.laneCount].push_back(rec.laneIndex);
            if (rec.isFirst == 1u)
            {
                expectedFirstLocals.insert(local);
                firstLanesByCount[rec.laneCount].push_back(rec.laneIndex);
            }
        }

        const uint32_t firstCount = observedCounts[group];
        CAPTURE(group, firstCount, expectedFirstLocals.size(), minWaves, maxWaves);
        CHECK(firstCount == expectedFirstLocals.size());
        CHECK(firstCount >= minWaves);
        CHECK(firstCount <= maxWaves);

        const uint32_t recordedSlots = std::min(firstCount, kGroupSize);
        std::set<uint32_t> tableFirstLocals;
        for (uint32_t slot = 0; slot < recordedSlots; ++slot)
        {
            const uint32_t claimed = observedLocals[group * kGroupSize + slot];
            CAPTURE(group, slot, claimed);
            CHECK(claimed < kGroupSize);
            CHECK(tableFirstLocals.insert(claimed).second);
        }
        CHECK(tableFirstLocals == expectedFirstLocals);
        for (uint32_t slot = recordedSlots; slot < kGroupSize; ++slot)
        {
            CAPTURE(group, slot, observedLocals[group * kGroupSize + slot]);
            CHECK(observedLocals[group * kGroupSize + slot] == kInvalidLocal);
        }

        // Without a broadcast, wave membership is unknown, but per observed laneCount L:
        // - every wave of width L has one first lane with the same L, holding at most L - firstLaneIndex threads;
        // - lane indices within a wave are distinct and >= that wave's first lane, so the number of threads with
        //   (L, k) cannot exceed the number of first lanes with (L, laneIndex <= k).
        for (const auto& [laneCount, lanes] : lanesByCount)
        {
            const auto firstIt = firstLanesByCount.find(laneCount);
            REQUIRE(firstIt != firstLanesByCount.end());
            const std::vector<uint32_t>& firstLanes = firstIt->second;
            const uint64_t threadCount = lanes.size();
            const uint64_t waveCount = firstLanes.size();
            CAPTURE(group, laneCount, threadCount, waveCount);
            CHECK(waveCount >= 1u);
            CHECK(waveCount <= threadCount);
            CHECK(threadCount <= waveCount * uint64_t{ laneCount });

            uint64_t remainingCapacity = 0;
            std::map<uint32_t, uint32_t> firstAtLane;
            for (const uint32_t firstLane : firstLanes)
            {
                if (firstLane < laneCount)
                {
                    remainingCapacity += uint64_t{ laneCount - firstLane };
                }
                ++firstAtLane[firstLane];
            }
            CHECK(remainingCapacity >= threadCount);

            std::map<uint32_t, uint32_t> threadsAtLane;
            for (const uint32_t lane : lanes)
            {
                ++threadsAtLane[lane];
            }
            uint32_t cumulativeFirst = 0;
            auto firstCursor = firstAtLane.begin();
            for (const auto& [lane, count] : threadsAtLane)
            {
                while (firstCursor != firstAtLane.end() && firstCursor->first <= lane)
                {
                    cumulativeFirst += firstCursor->second;
                    ++firstCursor;
                }
                CAPTURE(group, laneCount, lane, count, cumulativeFirst);
                CHECK(count <= cumulativeFirst);
            }
        }
    }
}

TEST_CASE("WaveReadLaneFirst broadcasts the first active lane's scalar and vector values", "[conformance][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireWaveOps(kit.device);

    const std::vector<WaveInput> inputs = makeValueInputs();
    const std::vector<WaveRecord> records = runWaveOps(kit, inputs);
    const std::vector<Wave> waves = groupWaves(kit.device.capabilities().limits, records);

    for (const Wave& wave : waves)
    {
        REQUIRE(!wave.members.empty());
        const WaveInput& first = inputs[wave.members.front().global];
        for (const WaveMember& member : wave.members)
        {
            const WaveRecord& rec = records[member.global];
            CAPTURE(wave.group, wave.leader, member.local, member.laneIndex);
            CHECK(rec.firstU == first.u);
            CHECK(rec.firstS == first.s);
            CHECK(std::bit_cast<uint32_t>(rec.firstF) == std::bit_cast<uint32_t>(first.f));
            CHECK(rec.firstU3x == first.u3x);
            CHECK(rec.firstU3y == first.u3y);
            CHECK(rec.firstU3z == first.u3z);
            CHECK(rec.firstI3x == first.i3x);
            CHECK(rec.firstI3y == first.i3y);
            CHECK(rec.firstI3z == first.i3z);
            CHECK(std::bit_cast<uint32_t>(rec.firstF4x) == std::bit_cast<uint32_t>(first.f4x));
            CHECK(std::bit_cast<uint32_t>(rec.firstF4y) == std::bit_cast<uint32_t>(first.f4y));
            CHECK(std::bit_cast<uint32_t>(rec.firstF4z) == std::bit_cast<uint32_t>(first.f4z));
            CHECK(std::bit_cast<uint32_t>(rec.firstF4w) == std::bit_cast<uint32_t>(first.f4w));
        }
    }
}

TEST_CASE("WaveActiveSum sums scalar and vector inputs across each wave", "[conformance][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireWaveOps(kit.device);

    const std::vector<WaveInput> inputs = makeValueInputs();
    const std::vector<WaveRecord> records = runWaveOps(kit, inputs);
    const std::vector<Wave> waves = groupWaves(kit.device.capabilities().limits, records);

    for (const Wave& wave : waves)
    {
        uint32_t expectedU = 0;
        int32_t expectedS = 0;
        float expectedF = 0.0f;
        uint32_t expectedU3x = 0;
        uint32_t expectedU3y = 0;
        uint32_t expectedU3z = 0;
        int32_t expectedI3x = 0;
        int32_t expectedI3y = 0;
        int32_t expectedI3z = 0;
        float expectedF4x = 0.0f;
        float expectedF4y = 0.0f;
        float expectedF4z = 0.0f;
        float expectedF4w = 0.0f;

        for (const WaveMember& member : wave.members)
        {
            const WaveInput& inp = inputs[member.global];
            expectedU += inp.u;
            expectedS += inp.s;
            expectedF += inp.f;
            expectedU3x += inp.u3x;
            expectedU3y += inp.u3y;
            expectedU3z += inp.u3z;
            expectedI3x += inp.i3x;
            expectedI3y += inp.i3y;
            expectedI3z += inp.i3z;
            expectedF4x += inp.f4x;
            expectedF4y += inp.f4y;
            expectedF4z += inp.f4z;
            expectedF4w += inp.f4w;
        }

        for (const WaveMember& member : wave.members)
        {
            const WaveRecord& rec = records[member.global];
            CAPTURE(wave.group, wave.leader, member.local, member.laneIndex);
            CHECK(rec.sumU == expectedU);
            CHECK(rec.sumS == expectedS);
            CHECK_FALSE(std::isnan(rec.sumF));
            CHECK(rec.sumF == expectedF);
            CHECK(rec.sumU3x == expectedU3x);
            CHECK(rec.sumU3y == expectedU3y);
            CHECK(rec.sumU3z == expectedU3z);
            CHECK(rec.sumI3x == expectedI3x);
            CHECK(rec.sumI3y == expectedI3y);
            CHECK(rec.sumI3z == expectedI3z);
            CHECK_FALSE(std::isnan(rec.sumF4x));
            CHECK_FALSE(std::isnan(rec.sumF4y));
            CHECK_FALSE(std::isnan(rec.sumF4z));
            CHECK_FALSE(std::isnan(rec.sumF4w));
            CHECK(rec.sumF4x == expectedF4x);
            CHECK(rec.sumF4y == expectedF4y);
            CHECK(rec.sumF4z == expectedF4z);
            CHECK(rec.sumF4w == expectedF4w);
        }
    }
}

TEST_CASE("WavePrefixSum computes exclusive prefix sums for scalars, vectors and predicate counts", "[conformance][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireWaveOps(kit.device);

    const std::vector<WaveInput> inputs = makeValueInputs();
    const std::vector<WaveRecord> records = runWaveOps(kit, inputs);
    const std::vector<Wave> waves = groupWaves(kit.device.capabilities().limits, records);

    for (const Wave& wave : waves)
    {
        uint32_t runningU = 0;
        int32_t runningS = 0;
        float runningF = 0.0f;
        uint32_t runningU3x = 0;
        uint32_t runningU3y = 0;
        uint32_t runningU3z = 0;
        int32_t runningI3x = 0;
        int32_t runningI3y = 0;
        int32_t runningI3z = 0;
        float runningF4x = 0.0f;
        float runningF4y = 0.0f;
        float runningF4z = 0.0f;
        float runningF4w = 0.0f;
        uint32_t runningCount = 0;

        for (const WaveMember& member : wave.members)
        {
            const WaveRecord& rec = records[member.global];
            CAPTURE(wave.group, wave.leader, member.local, member.laneIndex);
            CHECK(rec.prefixU == runningU);
            CHECK(rec.prefixS == runningS);
            CHECK_FALSE(std::isnan(rec.prefixF));
            CHECK(rec.prefixF == runningF);
            CHECK(rec.prefixU3x == runningU3x);
            CHECK(rec.prefixU3y == runningU3y);
            CHECK(rec.prefixU3z == runningU3z);
            CHECK(rec.prefixI3x == runningI3x);
            CHECK(rec.prefixI3y == runningI3y);
            CHECK(rec.prefixI3z == runningI3z);
            CHECK_FALSE(std::isnan(rec.prefixF4x));
            CHECK_FALSE(std::isnan(rec.prefixF4y));
            CHECK_FALSE(std::isnan(rec.prefixF4z));
            CHECK_FALSE(std::isnan(rec.prefixF4w));
            CHECK(rec.prefixF4x == runningF4x);
            CHECK(rec.prefixF4y == runningF4y);
            CHECK(rec.prefixF4z == runningF4z);
            CHECK(rec.prefixF4w == runningF4w);
            CHECK(rec.prefixCount == runningCount);

            const WaveInput& inp = inputs[member.global];
            runningU += inp.u;
            runningS += inp.s;
            runningF += inp.f;
            runningU3x += inp.u3x;
            runningU3y += inp.u3y;
            runningU3z += inp.u3z;
            runningI3x += inp.i3x;
            runningI3y += inp.i3y;
            runningI3z += inp.i3z;
            runningF4x += inp.f4x;
            runningF4y += inp.f4y;
            runningF4z += inp.f4z;
            runningF4w += inp.f4w;
            runningCount += inp.prefixCond != 0u ? 1u : 0u;
        }
    }
}

TEST_CASE("WaveActiveCountBits counts active lanes whose predicate holds", "[conformance][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireWaveOps(kit.device);

    const std::vector<WaveInput> inputs = makeValueInputs();
    const std::vector<WaveRecord> records = runWaveOps(kit, inputs);
    const std::vector<Wave> waves = groupWaves(kit.device.capabilities().limits, records);

    for (const Wave& wave : waves)
    {
        uint32_t expectedVaried = 0;
        uint32_t expectedSparse = 0;
        for (const WaveMember& member : wave.members)
        {
            const WaveInput& inp = inputs[member.global];
            expectedVaried += inp.variedCond != 0u ? 1u : 0u;
            expectedSparse += inp.sparseCond != 0u ? 1u : 0u;
        }
        const uint32_t expectedAllTrue = static_cast<uint32_t>(wave.members.size());

        for (const WaveMember& member : wave.members)
        {
            const WaveRecord& rec = records[member.global];
            CAPTURE(wave.group, wave.leader, member.local, member.laneIndex);
            CHECK(rec.variedCount == expectedVaried);
            CHECK(rec.sparseCount == expectedSparse);
            CHECK(rec.allFalseCount == 0u);
            CHECK(rec.allTrueCount == expectedAllTrue);
        }
    }
}

TEST_CASE("every thread of a wave takes part at entry start, after divergent branches and after a group barrier", "[conformance][wave]")
{
    test::requireGpu();
    test::GpuKit kit;
    test::requireWaveOps(kit.device);

    const Limits& limits = kit.device.capabilities().limits;
    const std::vector<std::byte> blob = test::shaderLibraryFile("WaveArrivalOracle");
    WaveObjects objects{ .device = kit.device };
    objects.library = test::requireCreated(kit.device.loadShaderLibrary(blob, "WaveArrivalOracle"), "shader library");
    objects.pipeline = test::requireCreated(
        kit.device.createPipeline(ComputePipelineDesc{ .compute = { objects.library, "arrivalMain" }, .label = "test.waveArrival" }), "pipeline"
    );

    // Distinct non-zero per-thread values whose low bit selects exactly half the threads in each group.
    std::vector<uint32_t> flags(kTotalThreads);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        for (uint32_t local = 0; local < kGroupSize; ++local)
        {
            const uint32_t global = group * kGroupSize + local;
            flags[global] = ((global + 1u) << 1) | ((local ^ group) & 1u);
        }
    }

    constexpr uint32_t kPointsPerGroup = 4u;
    constexpr uint32_t kTotalWords = kGroups * kPointsPerGroup;
    const std::array<uint32_t, kTotalWords> zeroTotals{};
    const uint64_t inputBytes = uint64_t{ kTotalThreads } * sizeof(uint32_t);
    const uint64_t totalsBytes = uint64_t{ kTotalWords } * sizeof(uint32_t);
    const uint64_t branchBytes = uint64_t{ kTotalThreads } * sizeof(uint32_t);
    const uint64_t recordsBytes = uint64_t{ kTotalThreads } * sizeof(ArrivalRecord);

    const Buffer input = kit.buffer(inputBytes, Memory::Gpu, BufferUsage::None, std::as_bytes(std::span(flags)));
    const Buffer totals = kit.buffer(totalsBytes, Memory::Gpu, BufferUsage::ShaderWrite, std::as_bytes(std::span(zeroTotals)));
    const Buffer branchOut = kit.buffer(branchBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes(branchBytes, kBranchSentinel));
    const Buffer records = kit.buffer(recordsBytes, Memory::Gpu, BufferUsage::ShaderWrite, sentinelBytes(recordsBytes, kSentinel));

    CommandList list = kit.list(QueueType::Graphics, "test.waveArrival");
    list.setPipeline(objects.pipeline);
    list.pushRoot(
        ArrivalRoot{ .input = kit.device.address(input),
                     .totals = kit.device.address(totals),
                     .branchOut = kit.device.address(branchOut),
                     .records = kit.device.address(records) }
    );
    const std::array accesses{
        ResourceAccess{ .buffer = input, .size = inputBytes, .stage = Stage::ComputeShader, .access = Access::ShaderRead },
        ResourceAccess{ .buffer = totals, .size = totalsBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
        ResourceAccess{ .buffer = branchOut, .size = branchBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
        ResourceAccess{ .buffer = records, .size = recordsBytes, .stage = Stage::ComputeShader, .access = Access::ShaderWrite },
    };
    list.declareAccess(accesses);
    list.dispatch(kGroups, 1, 1);
    const std::array barriers{
        BufferBarrier{ .buffer = totals,
                       .size = totalsBytes,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
        BufferBarrier{ .buffer = branchOut,
                       .size = branchBytes,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
        BufferBarrier{ .buffer = records,
                       .size = recordsBytes,
                       .srcStage = Stage::ComputeShader,
                       .srcAccess = Access::ShaderWrite,
                       .dstStage = Stage::Copy,
                       .dstAccess = Access::CopyRead },
    };
    list.barrier({}, barriers);
    kit.run(std::array{ list });

    const std::vector<uint32_t> observedTotals = readTyped<uint32_t>(kit, totals, kTotalWords);
    const std::vector<uint32_t> observedBranch = readTyped<uint32_t>(kit, branchOut, kTotalThreads);
    const std::vector<ArrivalRecord> observedRecords = readTyped<ArrivalRecord>(kit, records, kTotalThreads);

    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t start = observedTotals[group * kPointsPerGroup + 0u];
        const uint32_t afterFlagBranch = observedTotals[group * kPointsPerGroup + 1u];
        const uint32_t afterLaneBranch = observedTotals[group * kPointsPerGroup + 2u];
        const uint32_t afterBarrier = observedTotals[group * kPointsPerGroup + 3u];
        CAPTURE(group, start, afterFlagBranch, afterLaneBranch, afterBarrier);
        CHECK(start == kGroupSize);
        CHECK(afterFlagBranch == kGroupSize);
        CHECK(afterLaneBranch == kGroupSize);
        CHECK(afterBarrier == kGroupSize);

        std::array<ArrivalSample, kGroupSize> startSamples{};
        std::array<ArrivalSample, kGroupSize> flagBranchSamples{};
        std::array<ArrivalSample, kGroupSize> laneBranchSamples{};
        std::array<ArrivalSample, kGroupSize> barrierSamples{};
        for (uint32_t local = 0; local < kGroupSize; ++local)
        {
            const uint32_t global = group * kGroupSize + local;
            const ArrivalRecord& rec = observedRecords[global];
            const uint32_t flag = flags[global];
            const uint32_t expectedTookFlag = (flag & 1u) != 0u ? 1u : 0u;
            const uint32_t expectedTookLane = (rec.laneIndex & 1u) == 0u ? 1u : 0u;
            const uint32_t expectedBranch = expectedTookFlag != 0u ? flag * 3u + 1u : kBranchSentinel;

            const uint32_t nextLocal = (local + 1u) % kGroupSize;
            const uint32_t nextGlobal = group * kGroupSize + nextLocal;
            const uint32_t nextFlag = flags[nextGlobal];
            const uint32_t nextBase = (nextFlag & 1u) != 0u ? nextFlag * 3u + 1u : nextFlag;
            const uint32_t expectedNeighbour = observedRecords[nextGlobal].tookLaneBranch != 0u ? nextBase * 5u + 3u : nextBase;

            CAPTURE(group, local, rec.laneIndex, rec.tookFlagBranch, rec.tookLaneBranch);
            CHECK(rec.laneIndex < limits.maxWaveSize);
            CHECK(rec.tookFlagBranch == expectedTookFlag);
            CHECK(rec.tookLaneBranch == expectedTookLane);
            CHECK(observedBranch[global] == expectedBranch);
            CHECK(rec.neighbour == expectedNeighbour);

            startSamples[local] = ArrivalSample{ .count = rec.countStart, .leader = rec.leaderStart, .isFirst = rec.isFirstStart };
            flagBranchSamples[local] = ArrivalSample{ .count = rec.countAfterFlagBranch,
                                                      .leader = rec.leaderAfterFlagBranch,
                                                      .isFirst = rec.isFirstAfterFlagBranch,
                                                      .tookBranch = rec.tookFlagBranch,
                                                      .branchSum = rec.flagBranchSum };
            laneBranchSamples[local] = ArrivalSample{ .count = rec.countAfterLaneBranch,
                                                      .leader = rec.leaderAfterLaneBranch,
                                                      .isFirst = rec.isFirstAfterLaneBranch,
                                                      .tookBranch = rec.tookLaneBranch,
                                                      .branchSum = rec.laneBranchSum };
            barrierSamples[local] = ArrivalSample{ .count = rec.countAfterBarrier, .leader = rec.leaderAfterBarrier, .isFirst = rec.isFirstAfterBarrier };
        }

        const std::set<std::vector<uint32_t>> startWaves = checkArrivalPoint(group, "start", limits, startSamples, false);
        CHECK(checkArrivalPoint(group, "afterFlagBranch", limits, flagBranchSamples, true) == startWaves);
        CHECK(checkArrivalPoint(group, "afterLaneBranch", limits, laneBranchSamples, true) == startWaves);
        CHECK(checkArrivalPoint(group, "afterBarrier", limits, barrierSamples, false) == startWaves);
    }
}
