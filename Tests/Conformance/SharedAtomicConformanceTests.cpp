//----------------------------------------------------------------------------------------------------------------------
/// @file SharedAtomicConformanceTests.cpp
/// @brief Checks 32-bit integer atomics on group-shared memory on a GPU against results computed on the host.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "AbiExamples.h"
#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kGuard = 0xDEADBEEFu;
    constexpr uint32_t kGroups = 2;
    constexpr uint32_t kThreads = 128; // Every oracle entry runs groups of 128 threads.
    constexpr uint32_t kCounters = 8;
    constexpr uint32_t kWords = 4;
    constexpr uint32_t kScalar = kCounters + kWords;
    constexpr uint32_t kSignedScalar = kScalar + 1;
    constexpr uint32_t kReturned = 16; // Per-thread values for primary array operations, in thread order.
    constexpr uint32_t kScalarReturned = kReturned + kThreads;
    constexpr uint32_t kOrReturned = kScalarReturned + kThreads;
    constexpr uint32_t kSignedScalarReturned = kOrReturned + kThreads;
    constexpr uint32_t kGroupOutputWords = kSignedScalarReturned + kThreads;
    constexpr uint32_t kOutputWords = kGroups * kGroupOutputWords;
    constexpr uint32_t kOrInitial = 0x01010100u;

#ifndef NDEBUG
    constexpr bool kValidation = true;
#else
    constexpr bool kValidation = false;
#endif

    // Retires the case's own pipeline before its library, on assertion-unwind paths too.
    struct OracleObjects
    {
        Device device;
        ShaderLibrary library;
        Pipeline pipeline;

        ~OracleObjects();
    };

    OracleObjects::~OracleObjects()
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

    constexpr uint32_t groupBase(uint32_t group)
    {
        return group * kGroupOutputWords;
    }

    // Runs `kGroups` groups of `kThreads` threads of `entry` over a buffer of guard words and returns the buffer's words.
    std::vector<uint32_t> groupOutputs(std::string_view entry)
    {
        test::GpuKit kit(2, false, kValidation);
        const std::vector<std::byte> blob = test::shaderLibraryFile("SharedAtomicOracle");
        OracleObjects objects{ .device = kit.device };
        objects.library = test::requireCreated(kit.device.loadShaderLibrary(blob, "test.sharedAtomic"), "shader library");
        objects.pipeline = test::requireCreated(
            kit.device.createPipeline(ComputePipelineDesc{ .compute = { objects.library, entry }, .label = "test.sharedAtomic" }), "pipeline"
        );
        std::array<uint32_t, kOutputWords> guard;
        guard.fill(kGuard);
        const Buffer output = kit.buffer(sizeof(guard), Memory::Gpu, BufferUsage::ShaderWrite, std::as_bytes(std::span(guard)));
        CommandList list = kit.list(QueueType::Graphics, "test.sharedAtomic");
        list.setPipeline(objects.pipeline);
        list.pushRoot(test::SharedAtomicRoot{ .output = kit.device.address(output), .pad0 = 0, .pad1 = 0 });
        list.declareAccess(
            std::array{ ResourceAccess{ .buffer = output, .size = sizeof(guard), .stage = Stage::ComputeShader, .access = Access::ShaderWrite } }
        );
        list.dispatch(kGroups, 1, 1);
        list.barrier(
            std::array{
                GlobalBarrier{ .srcStage = Stage::ComputeShader, .srcAccess = Access::ShaderWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead } }
        );
        kit.run(std::array{ list });
        const std::vector<std::byte> bytes = kit.readBuffer(output);
        REQUIRE(bytes.size() == sizeof(guard));
        std::vector<uint32_t> words(kOutputWords);
        std::memcpy(words.data(), bytes.data(), bytes.size());
        return words;
    }

    // The bits each word takes from its owners in `group`, thread i owning bit i / 4 of word i % 4.
    std::array<uint32_t, kWords> ownedBits(uint32_t group)
    {
        std::array<uint32_t, kWords> bits{};
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t bit = thread / kWords;
            const uint32_t word = thread % kWords;
            if (bit >= word + group * 4u && ((bit + word + group) % 5u) != 0u)
            {
                bits[word] |= 1u << bit;
            }
        }
        return bits;
    }

    // Each word starts at `kOrInitial` (bits 8, 16, 24 set), every owner sets its own bit, and two threads per word set
    // bit 0 (clear in `kOrInitial` and never owned), so xor and add produce a different final word.
    std::array<uint32_t, kWords> orWords(uint32_t group)
    {
        std::array<uint32_t, kWords> words;
        words.fill(kOrInitial);
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t bit = thread / kWords;
            const uint32_t word = thread % kWords;
            uint32_t mask = (bit >= word + group * 4u && ((bit + word + group) % 5u) != 0u) ? (1u << bit) : 0u;
            if (bit == 28u || bit == 29u)
            {
                mask |= 1u;
            }
            words[word] |= mask;
        }
        return words;
    }

    struct AtomicOp
    {
        uint32_t oldValue;
        uint32_t operand;
    };

    enum class AtomicOpKind
    {
        Add,
        Or,
        And,
        Xor,
        Min,
        Max,
        SignedMin,
        SignedMax,
    };

    uint32_t applyAtomicOp(AtomicOpKind kind, uint32_t oldValue, uint32_t operand)
    {
        switch (kind)
        {
        case AtomicOpKind::Add: return oldValue + operand;
        case AtomicOpKind::Or: return oldValue | operand;
        case AtomicOpKind::And: return oldValue & operand;
        case AtomicOpKind::Xor: return oldValue ^ operand;
        case AtomicOpKind::Min: return std::min(oldValue, operand);
        case AtomicOpKind::Max: return std::max(oldValue, operand);
        case AtomicOpKind::SignedMin: return std::bit_cast<uint32_t>(std::min(std::bit_cast<int32_t>(oldValue), std::bit_cast<int32_t>(operand)));
        case AtomicOpKind::SignedMax: return std::bit_cast<uint32_t>(std::max(std::bit_cast<int32_t>(oldValue), std::bit_cast<int32_t>(operand)));
        }
        return oldValue;
    }

    // Checks that {oldValue, operand} admits one serialization from `initial` to `finalValue`: each op is an edge
    // oldValue -> applyAtomicOp(kind, oldValue, operand), and an Eulerian trail exists iff every vertex's out-in
    // degree delta matches `initial`/`finalValue` and every active vertex is reachable from `initial` (allowing
    // self-loops for unchanged min, max and overlapping masks).
    void checkAtomicHistory(AtomicOpKind kind, uint32_t initial, uint32_t finalValue, std::span<const AtomicOp> ops)
    {
        if (ops.empty())
        {
            CHECK(initial == finalValue);
            return;
        }
        std::unordered_map<uint32_t, int32_t> balance;
        std::unordered_map<uint32_t, std::vector<uint32_t>> adjacency;
        balance.reserve(ops.size() + 2);
        adjacency.reserve(ops.size() + 1);
        for (const AtomicOp op : ops)
        {
            const uint32_t next = applyAtomicOp(kind, op.oldValue, op.operand);
            ++balance[op.oldValue];
            --balance[next];
            adjacency[op.oldValue].push_back(next);
        }
        bool balanced = true;
        for (const auto& [vertex, delta] : balance)
        {
            const int32_t expected = (vertex == initial ? 1 : 0) - (vertex == finalValue ? 1 : 0);
            if (delta != expected)
            {
                CAPTURE(vertex, delta, expected, initial, finalValue);
                CHECK(delta == expected);
                balanced = false;
            }
        }
        if (initial != finalValue)
        {
            if (!balance.contains(initial))
            {
                CAPTURE(initial, finalValue);
                CHECK(balance.contains(initial));
                balanced = false;
            }
            if (!balance.contains(finalValue))
            {
                CAPTURE(initial, finalValue);
                CHECK(balance.contains(finalValue));
                balanced = false;
            }
        }
        if (!balanced)
        {
            return;
        }
        std::unordered_set<uint32_t> visited;
        visited.reserve(balance.size() + 1);
        std::vector<uint32_t> stack{ initial };
        visited.insert(initial);
        while (!stack.empty())
        {
            const uint32_t current = stack.back();
            stack.pop_back();
            if (const auto it = adjacency.find(current); it != adjacency.end())
            {
                for (const uint32_t next : it->second)
                {
                    if (visited.insert(next).second)
                    {
                        stack.push_back(next);
                    }
                }
            }
        }
        for (const auto& [vertex, _] : balance)
        {
            if (!visited.contains(vertex))
            {
                CAPTURE(vertex, initial, finalValue);
                CHECK(visited.contains(vertex));
            }
        }
    }

    // Reconstructs the exchange sequence from each contender's {returned, written} pair: starting from `initial`, the
    // chain must visit every contender once with no self-exchange, duplicate predecessor or cycle, and end at
    // `finalValue`.
    void checkExchangeChain(uint32_t initial, uint32_t finalValue, std::span<const std::pair<uint32_t, uint32_t>> exchanges)
    {
        std::unordered_map<uint32_t, uint32_t> successor;
        successor.reserve(exchanges.size());
        bool unique = true;
        for (const auto& [returned, written] : exchanges)
        {
            if (returned == written)
            {
                CAPTURE(returned, written);
                CHECK(returned != written);
                unique = false;
            }
            if (!successor.emplace(returned, written).second)
            {
                CAPTURE(returned, written);
                CHECK_FALSE(successor.contains(returned));
                unique = false;
            }
        }
        if (!unique)
        {
            return;
        }
        std::unordered_set<uint32_t> visited;
        visited.reserve(exchanges.size() + 1);
        visited.insert(initial);
        uint32_t current = initial;
        for (size_t step = 0; step < exchanges.size(); ++step)
        {
            const auto it = successor.find(current);
            if (it == successor.end())
            {
                CAPTURE(step, current);
                CHECK(it != successor.end());
                return;
            }
            const uint32_t next = it->second;
            if (!visited.insert(next).second)
            {
                CAPTURE(step, current, next);
                CHECK_FALSE(visited.contains(next));
                return;
            }
            current = next;
        }
        CHECK(visited.size() == exchanges.size() + 1);
        CHECK(current == finalValue);
    }

    // Expected {oldValue, newValue} bit patterns for op 0..7 (add, or, and, xor, min updating, min keeping, max
    // updating, max keeping) at `tag` (0..1 for array, 2..3 for scalar).
    std::pair<uint32_t, uint32_t> returnOpExpected(bool isSigned, uint32_t op, uint32_t tag)
    {
        if (isSigned)
        {
            switch (op)
            {
            case 0: {
                // Even tags cross INT_MAX -> INT_MIN; odd tags cross INT_MIN -> INT_MAX, computed in unsigned arithmetic.
                if ((tag & 1u) == 0u)
                {
                    const uint32_t initial = 0x7FFFFFF0u - (tag / 2u) * 5u;
                    const uint32_t arg = 0x20u + (tag / 2u) * 7u;
                    return { initial, initial + arg };
                }
                const uint32_t initial = 0x80000010u + (tag / 2u) * 5u;
                const uint32_t arg = 0u - (0x20u + (tag / 2u) * 7u);
                return { initial, initial + arg };
            }
            case 1: {
                const uint32_t initial = 0x85000F0Fu ^ (tag * 0x00100000u);
                return { initial, initial | 0x8F0F00F5u };
            }
            case 2: {
                const uint32_t initial = 0xF0CA3519u ^ (tag * 0x00100000u);
                return { initial, initial & 0x3CF05A3Cu };
            }
            case 3: {
                const uint32_t initial = 0x92345678u + tag * 0x00010000u;
                return { initial, initial ^ 0xA5A5A5A5u };
            }
            case 4: {
                const uint32_t initial = 0x00000200u + tag * 2u;
                const uint32_t arg = 0x80000100u + tag;
                return { initial, arg };
            }
            case 5: {
                const uint32_t initial = 0x80000100u + tag;
                return { initial, initial };
            }
            case 6: {
                const uint32_t initial = 0x80000400u + tag;
                const uint32_t arg = 0x00000300u + tag * 2u;
                return { initial, arg };
            }
            default: {
                const uint32_t initial = 0x00000300u + tag * 2u;
                return { initial, initial };
            }
            }
        }
        switch (op)
        {
        case 0: {
            const uint32_t initial = 0xFFFFFFE0u + tag * 5u;
            const uint32_t arg = 0x25u + tag * 3u;
            return { initial, initial + arg };
        }
        case 1: {
            const uint32_t initial = 0xA5000F0Fu ^ (tag * 0x00100000u);
            return { initial, initial | 0x0F0F00F5u };
        }
        case 2: {
            const uint32_t initial = 0xF0CA3519u ^ (tag * 0x00100000u);
            return { initial, initial & 0x3CF05A3Cu };
        }
        case 3: {
            const uint32_t initial = 0x12345678u + tag * 0x00010000u;
            return { initial, initial ^ 0xA5A5A5A5u };
        }
        case 4: {
            const uint32_t initial = 0x80000100u + tag;
            const uint32_t arg = 0x00000200u + tag * 2u;
            return { initial, arg };
        }
        case 5: {
            const uint32_t initial = 0x00000200u + tag * 2u;
            return { initial, initial };
        }
        case 6: {
            const uint32_t initial = 0x00000300u + tag * 2u;
            const uint32_t arg = 0x80000400u + tag;
            return { initial, arg };
        }
        default: {
            const uint32_t initial = 0x80000400u + tag;
            return { initial, initial };
        }
        }
    }

    // Each thread's OR mask, matching `orMask` in SharedAtomicOracle.slang.
    uint32_t orMask(uint32_t thread, uint32_t group)
    {
        const uint32_t bit = thread / kWords;
        const uint32_t word = thread % kWords;
        uint32_t mask = (bit >= word + group * 4u && ((bit + word + group) % 5u) != 0u) ? (1u << bit) : 0u;
        if (bit == 28u || bit == 29u)
        {
            mask |= 1u;
        }
        return mask;
    }

    // Counter b in 0..7 takes 2b + 9 threads (9..23, summing to 128).
    uint32_t histogramCounter(uint32_t thread)
    {
        uint32_t bin = 0;
        uint32_t limit = 9;
        while (thread >= limit)
        {
            ++bin;
            limit += 2u * bin + 9u;
        }
        return bin;
    }

    // The top byte crosses the sign bit among the contenders of each counter in both groups.
    uint32_t comparedValue(uint32_t thread, uint32_t group)
    {
        return ((((thread + group * 37u) * 167u) & 0xFFu) << 24) | (group << 8) | thread;
    }
} // namespace

TEST_CASE("group-shared atomic add and or keep every thread's operation", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    CAPTURE(isSigned);
    const std::vector<uint32_t> output = groupOutputs(isSigned ? "signedHistogramMain" : "histogramMain");
    std::vector<uint32_t> expected(kOutputWords, kGuard);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        const uint32_t step = 1u + group;
        const uint32_t signedCounterInitial = (group == 0u) ? 0x80000004u : 0x7FFFFFF8u;
        const uint32_t signedCounterStep = (group == 0u) ? (0u - 1u) : 2u;
        const uint32_t counterInitial = isSigned ? signedCounterInitial : 0u;
        const uint32_t counterStep = isSigned ? signedCounterStep : step;
        const std::array<uint32_t, kWords> words = orWords(group);
        std::array<uint32_t, kCounters> counts{};
        std::array<std::vector<AtomicOp>, kCounters> counterOps;
        std::array<std::vector<AtomicOp>, kWords> orOps;
        std::vector<AtomicOp> scalarOps;
        std::vector<AtomicOp> signedScalarOps;
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t counter = histogramCounter(thread);
            ++counts[counter];
            counterOps[counter].push_back(AtomicOp{ .oldValue = output[base + kReturned + thread], .operand = counterStep });
            expected[base + kReturned + thread] = output[base + kReturned + thread];
            const uint32_t mask = orMask(thread, group);
            if (mask != 0u)
            {
                const uint32_t word = thread % kWords;
                orOps[word].push_back(AtomicOp{ .oldValue = output[base + kOrReturned + thread], .operand = mask });
                expected[base + kOrReturned + thread] = output[base + kOrReturned + thread];
                if (isSigned && word == 0u)
                {
                    scalarOps.push_back(AtomicOp{ .oldValue = output[base + kScalarReturned + thread], .operand = mask });
                    signedScalarOps.push_back(AtomicOp{ .oldValue = output[base + kSignedScalarReturned + thread], .operand = mask });
                    expected[base + kScalarReturned + thread] = output[base + kScalarReturned + thread];
                    expected[base + kSignedScalarReturned + thread] = output[base + kSignedScalarReturned + thread];
                }
            }
            if (!isSigned)
            {
                const uint32_t signedScalarStep = (group == 0u) ? 1u : (0u - 2u);
                scalarOps.push_back(AtomicOp{ .oldValue = output[base + kScalarReturned + thread], .operand = step });
                signedScalarOps.push_back(AtomicOp{ .oldValue = output[base + kSignedScalarReturned + thread], .operand = signedScalarStep });
                expected[base + kScalarReturned + thread] = output[base + kScalarReturned + thread];
                expected[base + kSignedScalarReturned + thread] = output[base + kSignedScalarReturned + thread];
            }
        }
        for (uint32_t counter = 0; counter < kCounters; ++counter)
        {
            const uint32_t count = counts[counter];
            expected[base + counter] = counterInitial + count * counterStep;
            CAPTURE(group, counter);
            checkAtomicHistory(AtomicOpKind::Add, counterInitial, output[base + counter], counterOps[counter]);
        }
        for (uint32_t word = 0; word < kWords; ++word)
        {
            CAPTURE(group, word);
            checkAtomicHistory(AtomicOpKind::Or, kOrInitial, output[base + kCounters + word], orOps[word]);
        }
        std::ranges::copy(words, expected.begin() + static_cast<std::ptrdiff_t>(base + kCounters));
        if (isSigned)
        {
            expected[base + kScalar] = words[0];
            expected[base + kSignedScalar] = words[0];
            CAPTURE(group);
            checkAtomicHistory(AtomicOpKind::Or, kOrInitial, output[base + kScalar], scalarOps);
            checkAtomicHistory(AtomicOpKind::Or, kOrInitial, output[base + kSignedScalar], signedScalarOps);
        }
        else
        {
            const uint32_t signedScalarInitial = (group == 0u) ? 0x7FFFFFC0u : 0x80000040u;
            const uint32_t signedScalarStep = (group == 0u) ? 1u : (0u - 2u);
            expected[base + kScalar] = kThreads * step;
            expected[base + kSignedScalar] = signedScalarInitial + kThreads * signedScalarStep;
            CAPTURE(group);
            checkAtomicHistory(AtomicOpKind::Add, 0u, output[base + kScalar], scalarOps);
            checkAtomicHistory(AtomicOpKind::Add, signedScalarInitial, output[base + kSignedScalar], signedScalarOps);
        }
    }
    CHECK(output == expected);
}

TEST_CASE("group-shared atomic and clears every thread's bit", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    CAPTURE(isSigned);
    const std::vector<uint32_t> output = groupOutputs(isSigned ? "signedAndMain" : "andMain");
    const uint32_t scalarSlot = isSigned ? kSignedScalar : kScalar;
    std::vector<uint32_t> expected(kOutputWords, kGuard);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        const std::array<uint32_t, kWords> bits = ownedBits(group);
        std::array<std::vector<AtomicOp>, kWords> wordOps;
        std::vector<AtomicOp> scalarOps;
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t bit = thread / kWords;
            const uint32_t word = thread % kWords;
            if (bit >= word + group * 4u && ((bit + word + group) % 5u) != 0u)
            {
                const uint32_t mask = ~(1u << bit);
                wordOps[word].push_back(AtomicOp{ .oldValue = output[base + kReturned + thread], .operand = mask });
                expected[base + kReturned + thread] = output[base + kReturned + thread];
                if (word == 0u)
                {
                    scalarOps.push_back(AtomicOp{ .oldValue = output[base + kScalarReturned + thread], .operand = mask });
                    expected[base + kScalarReturned + thread] = output[base + kScalarReturned + thread];
                }
            }
        }
        for (uint32_t word = 0; word < kWords; ++word)
        {
            expected[base + kCounters + word] = ~bits[word];
            CAPTURE(group, word);
            checkAtomicHistory(AtomicOpKind::And, 0xFFFFFFFFu, output[base + kCounters + word], wordOps[word]);
        }
        expected[base + scalarSlot] = ~bits[0];
        CAPTURE(group);
        checkAtomicHistory(AtomicOpKind::And, 0xFFFFFFFFu, output[base + scalarSlot], scalarOps);
    }
    CHECK(output == expected);
}

TEST_CASE("group-shared atomic xor flips every thread's bit", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    CAPTURE(isSigned);
    const std::vector<uint32_t> output = groupOutputs(isSigned ? "signedXorMain" : "xorMain");
    const uint32_t scalarSlot = isSigned ? kSignedScalar : kScalar;
    std::vector<uint32_t> expected(kOutputWords, kGuard);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        const std::array<uint32_t, kWords> bits = ownedBits(group);
        std::array<std::vector<AtomicOp>, kWords> wordOps;
        std::vector<AtomicOp> scalarOps;
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t bit = thread / kWords;
            const uint32_t word = thread % kWords;
            if (bit >= word + group * 4u && ((bit + word + group) % 5u) != 0u)
            {
                const uint32_t mask = 1u << bit;
                wordOps[word].push_back(AtomicOp{ .oldValue = output[base + kReturned + thread], .operand = mask });
                expected[base + kReturned + thread] = output[base + kReturned + thread];
                if (word == 0u)
                {
                    scalarOps.push_back(AtomicOp{ .oldValue = output[base + kScalarReturned + thread], .operand = mask });
                    expected[base + kScalarReturned + thread] = output[base + kScalarReturned + thread];
                }
            }
        }
        for (uint32_t word = 0; word < kWords; ++word)
        {
            expected[base + kCounters + word] = 0x0F0F0F0Fu ^ bits[word];
            CAPTURE(group, word);
            checkAtomicHistory(AtomicOpKind::Xor, 0x0F0F0F0Fu, output[base + kCounters + word], wordOps[word]);
        }
        expected[base + scalarSlot] = 0x0F0F0F0Fu ^ bits[0];
        CAPTURE(group);
        checkAtomicHistory(AtomicOpKind::Xor, 0x0F0F0F0Fu, output[base + scalarSlot], scalarOps);
    }
    CHECK(output == expected);
}

TEST_CASE("group-shared atomic min and max compare uint unsigned and int signed", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    const bool isMax = GENERATE(false, true);
    CAPTURE(isSigned, isMax);
    const std::string_view entry = isSigned ? (isMax ? "signedMaxMain" : "signedMinMain") : (isMax ? "maxMain" : "minMain");
    const std::vector<uint32_t> output = groupOutputs(entry);
    // The value each counter and scalar starts from: the type's least for max, its greatest for min.
    const uint32_t initial = isSigned ? (isMax ? 0x80000000u : 0x7FFFFFFFu) : (isMax ? 0u : 0xFFFFFFFFu);
    const AtomicOpKind kind = isSigned ? (isMax ? AtomicOpKind::SignedMax : AtomicOpKind::SignedMin) : (isMax ? AtomicOpKind::Max : AtomicOpKind::Min);
    const uint32_t scalarSlot = isSigned ? kSignedScalar : kScalar;
    std::vector<uint32_t> expected(kOutputWords, kGuard);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        std::fill_n(expected.begin() + static_cast<std::ptrdiff_t>(base), kCounters, initial);
        uint32_t& scalarKept = expected[base + scalarSlot];
        scalarKept = initial;
        std::array<std::vector<AtomicOp>, kCounters> counterOps;
        std::vector<AtomicOp> scalarOps;
        scalarOps.reserve(kThreads);
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t value = comparedValue(thread, group);
            const uint32_t counter = thread % kCounters;
            expected[base + counter] = applyAtomicOp(kind, expected[base + counter], value);
            scalarKept = applyAtomicOp(kind, scalarKept, value);
            counterOps[counter].push_back(AtomicOp{ .oldValue = output[base + kReturned + thread], .operand = value });
            scalarOps.push_back(AtomicOp{ .oldValue = output[base + kScalarReturned + thread], .operand = value });
            expected[base + kReturned + thread] = output[base + kReturned + thread];
            expected[base + kScalarReturned + thread] = output[base + kScalarReturned + thread];
        }
        for (uint32_t counter = 0; counter < kCounters; ++counter)
        {
            CAPTURE(group, counter);
            checkAtomicHistory(kind, initial, output[base + counter], counterOps[counter]);
        }
        CAPTURE(group);
        checkAtomicHistory(kind, initial, output[base + scalarSlot], scalarOps);
    }
    CHECK(output == expected);
}

TEST_CASE("group-shared atomic exchange hands every value on once", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    CAPTURE(isSigned);
    const std::vector<uint32_t> output = groupOutputs(isSigned ? "signedExchangeMain" : "exchangeMain");
    const uint32_t scalarSlot = isSigned ? kSignedScalar : kScalar;
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        for (uint32_t counter = 0; counter < kCounters; ++counter)
        {
            const uint32_t initial = isSigned ? (0u - (1000u + group * 100u + counter)) : (1000u + group * 100u + counter);
            std::vector<std::pair<uint32_t, uint32_t>> exchanges;
            exchanges.reserve(kThreads / kCounters);
            for (uint32_t thread = counter; thread < kThreads; thread += kCounters)
            {
                const uint32_t value = group * kThreads + thread + 1u;
                const uint32_t written = isSigned ? (0u - value) : value;
                exchanges.emplace_back(output[base + kReturned + thread], written);
            }
            CAPTURE(group, counter);
            checkExchangeChain(initial, output[base + counter], exchanges);
        }
        const uint32_t scalarInitial = isSigned ? (0u - (2000u + group)) : (2000u + group);
        std::vector<std::pair<uint32_t, uint32_t>> scalarExchanges;
        scalarExchanges.reserve(kThreads);
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t value = group * kThreads + thread + 1u;
            const uint32_t written = isSigned ? (0u - value) : value;
            scalarExchanges.emplace_back(output[base + kScalarReturned + thread], written);
        }
        CAPTURE(group);
        checkExchangeChain(scalarInitial, output[base + scalarSlot], scalarExchanges);
        for (uint32_t word = kCounters; word < kReturned; ++word)
        {
            if (word == scalarSlot)
            {
                continue;
            }
            CAPTURE(group, word);
            CHECK(output[base + word] == kGuard);
        }
        for (uint32_t word = kOrReturned; word < kGroupOutputWords; ++word)
        {
            CAPTURE(group, word);
            CHECK(output[base + word] == kGuard);
        }
    }
}

TEST_CASE("group-shared atomic operations return the prior value and store the updated one", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    CAPTURE(isSigned);
    const std::vector<uint32_t> output = groupOutputs(isSigned ? "signedReturnedValuesMain" : "returnedValuesMain");
    std::vector<uint32_t> expected(kOutputWords, kGuard);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        for (uint32_t op = 0; op < kCounters; ++op)
        {
            const auto [arrayOld, arrayNew] = returnOpExpected(isSigned, op, group);
            expected[base + op] = arrayNew;
            expected[base + kReturned + op] = arrayOld;

            const auto [scalarOld, scalarNew] = returnOpExpected(isSigned, op, group + 2u);
            expected[base + kScalarReturned + op] = scalarOld;
            expected[base + kScalarReturned + kCounters + op] = scalarNew;
        }
    }
    CHECK(output == expected);
}

TEST_CASE("group-shared atomic store and load publish values across a group barrier", "[conformance][atomic]")
{
    test::requireGpu();
    const bool isSigned = GENERATE(false, true);
    CAPTURE(isSigned);
    const std::vector<uint32_t> output = groupOutputs(isSigned ? "signedLoadStoreMain" : "loadStoreMain");
    std::vector<uint32_t> expected(kOutputWords, kGuard);
    for (uint32_t group = 0; group < kGroups; ++group)
    {
        const uint32_t base = groupBase(group);
        const uint32_t expectedScalar = isSigned ? std::bit_cast<uint32_t>(-100000 - static_cast<int32_t>(group) * 12345) : (0xA5000001u + group * 0x00110011u);
        for (uint32_t thread = 0; thread < kThreads; ++thread)
        {
            const uint32_t counter = thread % kCounters;
            expected[base + kReturned + thread] = isSigned
                                                      ? std::bit_cast<uint32_t>(-1000 - static_cast<int32_t>(group) * 100 - static_cast<int32_t>(counter) * 17)
                                                      : (0xB0000000u | (group << 16) | (counter * 17u + 3u));
            expected[base + kScalarReturned + thread] = expectedScalar;
        }
    }
    CHECK(output == expected);
}
