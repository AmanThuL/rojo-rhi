//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanScopeTests.cpp
/// @brief Tests Vulkan scope timestamp pool growth, skipped resets across empty recordings, counters and reported ticks.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Recording.h"
#include "Core/Records.h"
#include "Support/Conformance.h"
#include "Support/MessageScope.h"
#include "VulkanDevice.h"
#include "VulkanRecording.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr uint32_t kInitialPoolQueries = vulkan::ListTimestamps::kPoolQueries;
    constexpr uint32_t kInitialScopes = kInitialPoolQueries / 2;
    constexpr uint32_t kScopes = kInitialScopes + 1;
    constexpr uint32_t kGrownQueries = 2u * kInitialPoolQueries;
    constexpr uint32_t kSecondGrownQueries = 4u * kInitialPoolQueries;
    constexpr uint32_t kLastPair = 2u * kInitialScopes;
    constexpr uint32_t kFramesInFlight = 2;
    constexpr uint64_t kFillBytes = 16ull << 20;

#if defined(NDEBUG)
    constexpr bool kValidation = false;
#else
    constexpr bool kValidation = true;
#endif

    // Collects warnings and errors across the process while it lives; declare before the device so teardown is covered.
    class MessageCollection
    {
      public:
        MessageCollection() : m_scope(&collect, this)
        {
        }

        MessageCollection(const MessageCollection&) = delete;
        MessageCollection& operator=(const MessageCollection&) = delete;

        std::vector<std::string> all()
        {
            const std::lock_guard lock(m_mutex);
            for (const std::string& message : m_messages)
            {
                UNSCOPED_INFO("message: " << message);
            }
            return m_messages;
        }

      private:
        static void collect(MessageSeverity severity, std::string_view message, void* user)
        {
            // Ignore loader warnings such as a skipped driver, which are about the machine; errors still count.
            if (severity == MessageSeverity::Info || (severity == MessageSeverity::Warning && message.starts_with("Vulkan Loader Message")))
            {
                return;
            }
            MessageCollection& collection = *static_cast<MessageCollection*>(user);
            const std::lock_guard lock(collection.m_mutex);
            collection.m_messages.emplace_back(message);
        }

        std::mutex m_mutex;
        std::vector<std::string> m_messages;
        // Declared last so the scope detaches and waits for in-flight calls before the state above is destroyed.
        test::MessageScope m_scope;
    };

    Device makeTimedDevice()
    {
        DeviceDesc desc;
        desc.validation = kValidation;
        desc.scopeTimings = true;
        desc.framesInFlight = kFramesInFlight;
        desc.pipelineCacheData = false;
        const Result<Device> created = createDevice(desc);
        REQUIRE(created.has_value());
        return *created;
    }

    Device openTimedDevice()
    {
        Device device = makeTimedDevice();
        if (DeviceImpl::of(device).timestamps.validBits(QueueType::Graphics) == 0 || !device.capabilities().scopeTimings)
        {
            destroyDevice(device);
            SKIP("the device reports no scopeTimings");
        }
        return device;
    }

    Buffer makeTimedBuffer(Device device)
    {
        const Result<Buffer> created = device.createBuffer({ .size = kFillBytes, .usage = BufferUsage::ShaderWrite, .label = "test.timed" });
        REQUIRE(created.has_value());
        return *created;
    }

    uint32_t stamp(uint32_t ordinal, uint32_t pair)
    {
        return (ordinal << 16) | pair;
    }

    const core::ScopeRecord& lastScope(CommandList list)
    {
        const std::vector<core::ScopeRecord>& log = core::coreOf(list).scopeLog;
        REQUIRE(!log.empty());
        return log.back();
    }

    // Default labels take no frame-arena page, so recording creates and destroys query pools alone.
    void recordScopes(CommandList list, uint32_t count)
    {
        for (uint32_t scope = 0; scope < count; ++scope)
        {
            list.beginScope("");
            list.endScope();
        }
    }

    void recordTimedScopes(CommandList list, Buffer timed, uint32_t count)
    {
        REQUIRE(count > 0u);
        recordScopes(list, count - 1u);
        list.beginScope("");
        list.fillBuffer(timed, 0, kFillBytes, 0x01020304u);
        list.endScope();
    }

    void checkDuration(const ScopeTiming& timing)
    {
        INFO("scope " << std::string(timing.label));
        CHECK(std::isfinite(timing.gpuMilliseconds));
        CHECK(timing.gpuMilliseconds >= 0.0);
        CHECK(std::isfinite(timing.gpuBeginMilliseconds));
        CHECK(timing.gpuBeginMilliseconds >= 0.0);
    }

    // Checks the last timed scope's ticks and the retired frame's report after the frame wait has read the list's pools.
    void checkLastTicks(
        Device device,
        const vulkan::ListNative* kept,
        uint32_t timedScopes,
        size_t expectedPools,
        uint32_t expectedQueries,
        bool expectPositive = true,
        uint32_t untimedScopes = 0
    )
    {
        REQUIRE(kept != nullptr);
        REQUIRE(timedScopes > 0u);
        const uint32_t lastPair = 2u * (timedScopes - 1u);
        CHECK(kept->timestamps.pools.size() == expectedPools);
        CHECK(kept->timestamps.poolQueries() == expectedQueries);
        REQUIRE(kept->timestamps.available.size() == timedScopes * 2u);
        REQUIRE(kept->timestamps.ticks.size() == timedScopes * 2u);
        CHECK(kept->timestamps.available[lastPair] == 1u);
        CHECK(kept->timestamps.available[lastPair + 1u] == 1u);
        const uint32_t bits = DeviceImpl::of(device).timestamps.validBits(QueueType::Graphics);
        const std::optional<uint64_t> duration = vulkan::scopeDuration(kept->timestamps.ticks[lastPair], kept->timestamps.ticks[lastPair + 1u], bits);
        REQUIRE(duration.has_value());
        if (expectPositive)
        {
            CHECK(*duration > 0u);
        }
        const std::span<const ScopeTiming> report = device.scopeTimings();
        REQUIRE(report.size() == size_t{ timedScopes } + untimedScopes);
        if (untimedScopes == 0u)
        {
            for (const ScopeTiming& timing : report)
            {
                checkDuration(timing);
            }
        }
        else
        {
            checkDuration(report[timedScopes - 1u]);
            for (uint32_t i = 0; i < untimedScopes; ++i)
            {
                const ScopeTiming& untimed = report[size_t{ timedScopes } + i];
                CHECK(untimed.gpuBeginMilliseconds == 0.0);
                CHECK(untimed.gpuMilliseconds == 0.0);
            }
        }
        if (expectPositive)
        {
            CHECK(report[timedScopes - 1u].gpuBeginMilliseconds > 0.0);
            CHECK(report[timedScopes - 1u].gpuMilliseconds > 0.0);
        }
    }

    void runEmptyFrame(Device device)
    {
        device.beginFrame();
        device.endFrame();
    }

    void submitAndAdvance(Device device, CommandList list)
    {
        list.end();
        device.queue(QueueType::Graphics).submit(std::array{ list });
        device.endFrame();
        runEmptyFrame(device);
    }
} // namespace

TEST_CASE("a Vulkan list whose last recording needed two query pools takes one pool of every query it claimed", "[vulkan]")
{
    test::requireGpu();
    MessageCollection messages;
    Device device = openTimedDevice();
    const Buffer timed = makeTimedBuffer(device);
    const vulkan::ListNative* kept = nullptr;

    for (uint64_t frame = 1; frame <= 5; frame += kFramesInFlight)
    {
        INFO("frame " << frame);
        const Counters waitBefore = device.counters();
        device.beginFrame();
        const Counters waitAfter = device.counters();
        if (frame == 3)
        {
            // One wait, two query pool reads from frame 1, and one command pool reset.
            CHECK(waitAfter.nativeHostCalls - waitBefore.nativeHostCalls == 4u);
            checkLastTicks(device, kept, kScopes, 2u, kInitialPoolQueries);
        }
        else if (frame == 5)
        {
            // One wait, one query pool read from frame 3's grown pool, and one command pool reset.
            CHECK(waitAfter.nativeHostCalls - waitBefore.nativeHostCalls == 3u);
            checkLastTicks(device, kept, kScopes, 1u, kGrownQueries);
        }

        // Frame 1 snapshots after acquisition to leave out list creation and its initial object name call.
        Counters before = device.counters();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        if (frame == 1)
        {
            before = device.counters();
        }
        const vulkan::ListNative& native = CommandListImpl::of(list).native;
        CHECK((kept == nullptr || kept == &native));
        kept = &native;
        recordTimedScopes(list, timed, kScopes);
        const Counters after = device.counters();
        if (frame == 1)
        {
            // Two 256-query pools created and each reset once on creation.
            CHECK(after.nativeCreateCalls - before.nativeCreateCalls == 2u);
            CHECK(after.nativeHostCalls - before.nativeHostCalls == 2u);
            CHECK(native.timestamps.pools.size() == 2u);
            CHECK(native.timestamps.poolQueries() == kInitialPoolQueries);
        }
        else if (frame == 3)
        {
            // Acquisition skipped resetting the two old pools; the first claim destroyed them (2) and made one 512 pool
            // (1), resetting it once.
            CHECK(after.nativeCreateCalls - before.nativeCreateCalls == 3u);
            CHECK(after.nativeHostCalls - before.nativeHostCalls == 1u);
            CHECK(native.timestamps.pools.size() == 1u);
            CHECK(native.timestamps.poolQueries() == kGrownQueries);
        }
        else
        {
            // Acquisition reset the single 512-query pool once; recording created and destroyed nothing.
            CHECK(after.nativeCreateCalls == before.nativeCreateCalls);
            CHECK(after.nativeHostCalls - before.nativeHostCalls == 1u);
            CHECK(native.timestamps.pools.size() == 1u);
            CHECK(native.timestamps.poolQueries() == kGrownQueries);
        }
        CHECK(lastScope(list).timestamp == stamp(native.ordinal, kLastPair));
        submitAndAdvance(device, list);
    }

    const Counters finalBefore = device.counters();
    device.beginFrame();
    const Counters finalAfter = device.counters();
    CHECK(finalAfter.nativeHostCalls - finalBefore.nativeHostCalls == 3u);
    checkLastTicks(device, kept, kScopes, 1u, kGrownQueries);
    device.endFrame();
    device.destroy(timed);
    destroyDevice(device);
    CHECK(messages.all().empty());
}

TEST_CASE("a Vulkan recording without scopes between two large recordings keeps the pending growth and skips wasted resets", "[vulkan]")
{
    test::requireGpu();
    MessageCollection messages;
    Device device = openTimedDevice();
    const Buffer timed = makeTimedBuffer(device);

    // Frame 1: two 256-query pools created and reset once each.
    device.beginFrame();
    CommandList first = device.acquireCommandList(QueueType::Graphics, "test.list");
    const vulkan::ListNative* kept = &CommandListImpl::of(first).native;
    const Counters firstBefore = device.counters();
    recordTimedScopes(first, timed, kScopes);
    const Counters firstAfter = device.counters();
    CHECK(firstAfter.nativeCreateCalls - firstBefore.nativeCreateCalls == 2u);
    CHECK(firstAfter.nativeHostCalls - firstBefore.nativeHostCalls == 2u);
    CHECK(kept->timestamps.pools.size() == 2u);
    CHECK(kept->timestamps.poolQueries() == kInitialPoolQueries);
    CHECK(lastScope(first).timestamp == stamp(kept->ordinal, kLastPair));
    submitAndAdvance(device, first);

    // Frame 3: retires frame 1, skips resetting the two old pools, and records no scopes.
    const Counters emptyWaitBefore = device.counters();
    device.beginFrame();
    const Counters emptyWaitAfter = device.counters();
    CHECK(emptyWaitAfter.nativeHostCalls - emptyWaitBefore.nativeHostCalls == 4u);
    checkLastTicks(device, kept, kScopes, 2u, kInitialPoolQueries);
    const Counters emptyBefore = device.counters();
    CommandList empty = device.acquireCommandList(QueueType::Graphics, "test.list");
    REQUIRE(&CommandListImpl::of(empty).native == kept);
    empty.end();
    const Counters emptyAfter = device.counters();
    CHECK(emptyAfter.nativeCreateCalls == emptyBefore.nativeCreateCalls);
    CHECK(emptyAfter.nativeHostCalls == emptyBefore.nativeHostCalls);
    CHECK(kept->timestamps.pools.size() == 2u);
    CHECK(kept->timestamps.poolQueries() == kInitialPoolQueries);
    CHECK(kept->timestamps.previous == kScopes * 2u);
    CHECK(kept->timestamps.next == 0u);
    device.queue(QueueType::Graphics).submit(std::array{ empty });
    device.endFrame();
    runEmptyFrame(device);

    // Frame 5: retires frame 3 (no query reads), skips resetting the two old pools again, and grows on the first claim.
    const Counters grownWaitBefore = device.counters();
    device.beginFrame();
    const Counters grownWaitAfter = device.counters();
    CHECK(grownWaitAfter.nativeHostCalls - grownWaitBefore.nativeHostCalls == 2u);
    CHECK(device.scopeTimings().empty());
    const Counters grownBefore = device.counters();
    CommandList grown = device.acquireCommandList(QueueType::Graphics, "test.list");
    REQUIRE(&CommandListImpl::of(grown).native == kept);
    recordTimedScopes(grown, timed, kScopes);
    const Counters grownAfter = device.counters();
    CHECK(grownAfter.nativeCreateCalls - grownBefore.nativeCreateCalls == 3u);
    CHECK(grownAfter.nativeHostCalls - grownBefore.nativeHostCalls == 1u);
    CHECK(kept->timestamps.pools.size() == 1u);
    CHECK(kept->timestamps.poolQueries() == kGrownQueries);
    CHECK(lastScope(grown).timestamp == stamp(kept->ordinal, kLastPair));
    submitAndAdvance(device, grown);

    // Frame 7: retires frame 5 with one query pool read from the grown 512-query pool.
    const Counters finalBefore = device.counters();
    device.beginFrame();
    const Counters finalAfter = device.counters();
    CHECK(finalAfter.nativeHostCalls - finalBefore.nativeHostCalls == 3u);
    checkLastTicks(device, kept, kScopes, 1u, kGrownQueries);
    device.endFrame();
    device.destroy(timed);
    destroyDevice(device);
    CHECK(messages.all().empty());
}

TEST_CASE("a Vulkan list records 129, 1, 257 and 257 scopes across one slot and grows twice without shrinking", "[vulkan]")
{
    struct Step
    {
        uint32_t scopes;
        size_t pools;
        uint32_t queries;
        uint64_t createCalls;
        uint64_t hostCalls;
        uint64_t retireHostCalls;
    };
    // 129: two 256 pools (2 created, 2 reset).
    // 1: destroys both 256 pools and creates one 512 pool (3 create, 1 reset); keeps 512 without shrinking.
    // 257: acquisition resets pool 0 once, then scope 257 adds a second 512 pool (1 created, 2 host).
    // 257: destroys both 512 pools and creates one 1024 pool (3 create, 1 reset).
    constexpr std::array<Step, 4> kSteps{
        Step{ .scopes = 129u, .pools = 2u, .queries = kInitialPoolQueries, .createCalls = 2u, .hostCalls = 2u, .retireHostCalls = 4u },
        Step{ .scopes = 1u, .pools = 1u, .queries = kGrownQueries, .createCalls = 3u, .hostCalls = 1u, .retireHostCalls = 3u },
        Step{ .scopes = 257u, .pools = 2u, .queries = kGrownQueries, .createCalls = 1u, .hostCalls = 2u, .retireHostCalls = 4u },
        Step{ .scopes = 257u, .pools = 1u, .queries = kSecondGrownQueries, .createCalls = 3u, .hostCalls = 1u, .retireHostCalls = 3u },
    };

    test::requireGpu();
    MessageCollection messages;
    Device device = openTimedDevice();
    const Buffer timed = makeTimedBuffer(device);
    const vulkan::ListNative* kept = nullptr;

    for (size_t i = 0; i < kSteps.size(); ++i)
    {
        const Step& step = kSteps[i];
        INFO("step " << i << " (" << step.scopes << " scopes)");
        const Counters waitBefore = device.counters();
        device.beginFrame();
        const Counters waitAfter = device.counters();
        if (i > 0)
        {
            const Step& prev = kSteps[i - 1];
            CHECK(waitAfter.nativeHostCalls - waitBefore.nativeHostCalls == prev.retireHostCalls);
            checkLastTicks(device, kept, prev.scopes, prev.pools, prev.queries);
        }

        // Step 0 snapshots after acquisition to leave out list creation and its initial object name call.
        Counters before = device.counters();
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.list");
        if (i == 0)
        {
            before = device.counters();
        }
        const vulkan::ListNative& native = CommandListImpl::of(list).native;
        CHECK((kept == nullptr || kept == &native));
        kept = &native;
        recordTimedScopes(list, timed, step.scopes);
        const Counters after = device.counters();
        CHECK(after.nativeCreateCalls - before.nativeCreateCalls == step.createCalls);
        CHECK(after.nativeHostCalls - before.nativeHostCalls == step.hostCalls);
        CHECK(native.timestamps.pools.size() == step.pools);
        CHECK(native.timestamps.poolQueries() == step.queries);
        CHECK(lastScope(list).timestamp == stamp(native.ordinal, 2u * (step.scopes - 1u)));
        submitAndAdvance(device, list);
    }

    const Step& last = kSteps.back();
    const Counters finalBefore = device.counters();
    device.beginFrame();
    const Counters finalAfter = device.counters();
    CHECK(finalAfter.nativeHostCalls - finalBefore.nativeHostCalls == last.retireHostCalls);
    checkLastTicks(device, kept, last.scopes, last.pools, last.queries);
    device.endFrame();
    device.destroy(timed);
    destroyDevice(device);
    CHECK(messages.all().empty());
}

TEST_CASE("a Vulkan list past 2^16 queries records its further scopes untimed, warns once, and grows to 2^16 on its next recording", "[vulkan]")
{
    constexpr uint32_t kMaxQueries = vulkan::ListTimestamps::kMaxQueries;
    constexpr uint32_t kCapacity = kMaxQueries / 2u;
    constexpr uint32_t kInitialMaxPools = kMaxQueries / kInitialPoolQueries;
    test::requireGpu();
    MessageCollection messages;
    Device device = openTimedDevice();

    // Frame 1: fills 256 pools of 256 queries; further scopes take no query and emit no timestamp call.
    device.beginFrame();
    CommandList full = device.acquireCommandList(QueueType::Graphics, "test.list");
    const vulkan::ListNative* kept = &CommandListImpl::of(full).native;
    const Counters fullBefore = device.counters();
    recordScopes(full, kCapacity);
    const Counters fullAfter = device.counters();
    CHECK(fullAfter.nativeCreateCalls - fullBefore.nativeCreateCalls == kInitialMaxPools);
    CHECK(fullAfter.nativeHostCalls - fullBefore.nativeHostCalls == kInitialMaxPools);
    CHECK(kept->timestamps.pools.size() == kInitialMaxPools);
    CHECK(kept->timestamps.poolQueries() == kInitialPoolQueries);
    CHECK(lastScope(full).timestamp == stamp(kept->ordinal, kMaxQueries - 2u));

    const uint64_t untimedBefore = core::coreOf(full).counts.nativeRecordCalls;
    full.beginScope("test.untimed");
    CHECK(core::coreOf(full).counts.nativeRecordCalls == untimedBefore);
    CHECK(lastScope(full).timestamp == core::kNoTimestamp);
    full.endScope();
    full.beginScope("");
    CHECK(lastScope(full).timestamp == core::kNoTimestamp);
    full.endScope();
    CHECK(core::coreOf(full).counts.nativeRecordCalls == untimedBefore);
    CHECK(kept->timestamps.pools.size() == kInitialMaxPools);
    submitAndAdvance(device, full);

    // Frame 3: retires frame 1 (one wait, 256 pool reads, one command pool reset), checks untimed scopes and the single
    // warning, then skips resetting the 256 pools and replaces them with one pool of 2^16 on the first claim.
    const Counters waitBefore = device.counters();
    device.beginFrame();
    const Counters waitAfter = device.counters();
    CHECK(waitAfter.nativeHostCalls - waitBefore.nativeHostCalls == uint64_t{ kInitialMaxPools } + 2u);
    checkLastTicks(device, kept, kCapacity, kInitialMaxPools, kInitialPoolQueries, false, 2u);
    const std::span<const ScopeTiming> report = device.scopeTimings();
    CHECK(report[kCapacity].label == "test.untimed");
    const std::vector<std::string> collected = messages.all();
    REQUIRE(collected.size() == 1u);
    CHECK(collected[0].find("frame 1") != std::string::npos);

    const Counters grownBefore = device.counters();
    CommandList grown = device.acquireCommandList(QueueType::Graphics, "test.list");
    REQUIRE(&CommandListImpl::of(grown).native == kept);
    recordScopes(grown, 1u);
    const Counters grownAfter = device.counters();
    CHECK(grownAfter.nativeCreateCalls - grownBefore.nativeCreateCalls == uint64_t{ kInitialMaxPools } + 1u);
    CHECK(grownAfter.nativeHostCalls - grownBefore.nativeHostCalls == 1u);
    CHECK(kept->timestamps.pools.size() == 1u);
    CHECK(kept->timestamps.poolQueries() == kMaxQueries);
    CHECK(lastScope(grown).timestamp == stamp(kept->ordinal, 0u));
    submitAndAdvance(device, grown);

    // Frame 5: retires frame 3 with one query pool read from the 2^16-query pool and no second warning.
    const Counters finalBefore = device.counters();
    device.beginFrame();
    const Counters finalAfter = device.counters();
    CHECK(finalAfter.nativeHostCalls - finalBefore.nativeHostCalls == 3u);
    checkLastTicks(device, kept, 1u, 1u, kMaxQueries, false);
    device.endFrame();
    destroyDevice(device);
    CHECK(messages.all().size() == 1u);
}
