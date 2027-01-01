//----------------------------------------------------------------------------------------------------------------------
/// @file BufferCoreTests.cpp
/// @brief Tests the record the core keeps for a buffer and the label default.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Core/Memory.h"
#include "DrainOnExit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>

using namespace rojoRHI;

namespace {
    [[maybe_unused]] bool sameShape(const TileShape& left, const TileShape& right)
    {
        return left.width == right.width && left.height == right.height && left.depth == right.depth && left.bytes == right.bytes &&
               left.mipTailFirst == right.mipTailFirst && left.mipTailBytes == right.mipTailBytes;
    }

    [[maybe_unused]] void runFrames(Device device, uint32_t count)
    {
        for (uint32_t frame = 0; frame < count; ++frame)
        {
            device.beginFrame();
            device.endFrame();
        }
    }

    struct PoolLockGate
    {
        std::atomic<bool> readReturned{ false };
        std::atomic<bool> retireRan{ false };
        std::atomic<bool> retiredBeforeReturn{ false };
        std::atomic<bool> enteredReleased{ false };
        std::atomic<bool> readCalled{ false };
        std::latch entered{ 1 };
        std::mutex waitMutex;
        std::condition_variable waitCv;
        bool destroyFinished = false;
        bool retireRanDuringRead = true;
        bool recordIntactDuringRead = false;

        void releaseEntered()
        {
            if (!enteredReleased.exchange(true, std::memory_order_acq_rel))
            {
                entered.count_down();
            }
        }

        void onRetire()
        {
            if (!readReturned.load(std::memory_order_acquire))
            {
                retiredBeforeReturn.store(true, std::memory_order_release);
            }
            retireRan.store(true, std::memory_order_release);
        }

        void onRead(bool intact)
        {
            readCalled.store(true, std::memory_order_release);
            releaseEntered();
            {
                std::unique_lock lock(waitMutex);
                // Bounded wait: only a broken unlocked read wakes early after destroy and retire complete.
                waitCv.wait_for(lock, std::chrono::milliseconds(50), [&] { return destroyFinished; });
            }
            retireRanDuringRead = retireRan.load(std::memory_order_acquire);
            recordIntactDuringRead = intact;
            readReturned.store(true, std::memory_order_release);
        }
    };

    struct GateGuard
    {
        PoolLockGate& gate;
        std::thread& thread;

        void finish()
        {
            gate.releaseEntered();
            if (thread.joinable())
            {
                thread.join();
            }
        }

        ~GateGuard()
        {
            finish();
        }
    };

    thread_local PoolLockGate* g_tileExtentGate = nullptr;

    struct TileExtentGateScope
    {
        explicit TileExtentGateScope(PoolLockGate& gate)
        {
            g_tileExtentGate = &gate;
        }

        TileExtentGateScope(const TileExtentGateScope&) = delete;
        TileExtentGateScope& operator=(const TileExtentGateScope&) = delete;

        ~TileExtentGateScope()
        {
            g_tileExtentGate = nullptr;
        }
    };

    core::TileExtent waitForDestroyTileExtent(Format format, TextureType type)
    {
        if (g_tileExtentGate != nullptr)
        {
            g_tileExtentGate->onRead(format == Format::RGBA8Unorm && type == TextureType::Tex2D);
        }
        return core::standardTileExtent(format, type);
    }

    template<typename Handle, typename Allocate, typename Invoke> void checkQueryHoldsPoolLock(Allocate&& allocate, Invoke&& invoke)
    {
        PoolLockGate gate;
        core::DeviceCore core{ DeviceDesc{ .framesInFlight = 2 } };
        const test::DrainOnExit drain{ core };
        core::RetireHooks hooks;
        hooks.context = &gate;
        if constexpr (std::is_same_v<Handle, Buffer>)
        {
            hooks.buffer = [](void* context, core::BufferRecord&) { static_cast<PoolLockGate*>(context)->onRetire(); };
        }
        else
        {
            static_assert(std::is_same_v<Handle, Texture>);
            hooks.texture = [](void* context, core::TextureRecord&) { static_cast<PoolLockGate*>(context)->onRetire(); };
        }
        core.setRetireHooks(hooks);

        const Handle handle = allocate(core);
        REQUIRE(handle.bits != 0);

        std::thread destroyer([&] {
            gate.entered.wait();
            core.destroy(handle);
            for (uint32_t frame = 0; frame < core.framesInFlight() + 1; ++frame)
            {
                core.beginFrame();
                core.endFrame();
            }
            {
                const std::lock_guard lock(gate.waitMutex);
                gate.destroyFinished = true;
            }
            gate.waitCv.notify_all();
        });
        GateGuard guard{ gate, destroyer };

        invoke(core, handle, gate);

        guard.finish();
        CHECK(gate.readCalled.load(std::memory_order_acquire));
        CHECK_FALSE(gate.retireRanDuringRead);
        CHECK(gate.recordIntactDuringRead);
        CHECK(gate.retireRan.load(std::memory_order_acquire));
        CHECK_FALSE(gate.retiredBeforeReturn.load(std::memory_order_acquire));
    }
} // namespace

TEST_CASE("a buffer without a label is recorded as rojorhi.buffer.unnamed", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Buffer buffer = test::requireCreated(device.createBuffer({ .size = 8 }), "buffer");
    const auto found = core::coreOf(device).pool<Buffer>().lookup(buffer);
    REQUIRE(found.record != nullptr);
    CHECK(found.record->label == "rojorhi.buffer.unnamed");
    destroyDevice(device);
}

TEST_CASE("a buffer's record keeps its label, size, memory and usage", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const Buffer buffer =
        test::requireCreated(device.createBuffer({ .size = 96, .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite, .label = "test.buffer" }), "buffer");
    const auto found = core::coreOf(device).pool<Buffer>().lookup(buffer);
    REQUIRE(found.record != nullptr);
    CHECK(found.record->label == "test.buffer");
    CHECK(found.record->size == 96);
    CHECK(found.record->memory == Memory::Gpu);
    CHECK(found.record->usage == BufferUsage::ShaderWrite);
    destroyDevice(device);
}

TEST_CASE("a buffer's record keeps the length of its initial data, also for a Gpu buffer", "[core]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const std::byte bytes[12] = {};
    const Buffer gpu = test::requireCreated(device.createBuffer({ .size = 64 }, bytes), "gpu buffer");
    const Buffer none = test::requireCreated(device.createBuffer({ .size = 64 }), "none buffer");
    CHECK(core::coreOf(device).pool<Buffer>().lookup(gpu).record->initialBytes == 12);
    CHECK(core::coreOf(device).pool<Buffer>().lookup(none).record->initialBytes == 0);
    destroyDevice(device);
}

TEST_CASE("buffer query reads finish before destroy and retire reset the record", "[core]")
{
    int payload = 7;
    const auto allocate = [&](core::DeviceCore& core) {
        return core.pool<Buffer>().allocate({ .label = "test.lock.buffer", .size = 64, .memory = Memory::Upload, .native = &payload });
    };

    checkQueryHoldsPoolLock<Buffer>(allocate, [&](core::DeviceCore& core, Buffer buffer, PoolLockGate& gate) {
        const std::optional<uint64_t> value = core::readBufferAddress(core, buffer, 8, 4096, [&](const core::BufferRecord& record) {
            gate.onRead(record.size == 64 && record.native == &payload);
            return uint64_t{ 42 };
        });
        REQUIRE(value.has_value());
        CHECK(*value == 42);
    });

    checkQueryHoldsPoolLock<Buffer>(allocate, [&](core::DeviceCore& core, Buffer buffer, PoolLockGate& gate) {
        std::byte* const pointer = core::readBufferCpuPointer(core, buffer, [&](const core::BufferRecord& record) {
            gate.onRead(record.size == 64 && record.native == &payload);
            return reinterpret_cast<std::byte*>(record.native);
        });
        CHECK(pointer == reinterpret_cast<std::byte*>(&payload));
    });
}

TEST_CASE("texture tileShape read finishes before destroy and retire reset the record", "[core]")
{
    // tileShape(Buffer) has no hook to pause under the lock, so it has no gated case here.
    checkQueryHoldsPoolLock<Texture>(
        [](core::DeviceCore& core) {
            core.setTileExtents(waitForDestroyTileExtent);
            return core.pool<Texture>().allocate(
                { .label = "test.lock.texture",
                  .type = TextureType::Tex2D,
                  .format = Format::RGBA8Unorm,
                  .extent = { 256, 256, 1 },
                  .mips = 1,
                  .usage = TextureUsage::Sampled | TextureUsage::Sparse }
            );
        },
        [](core::DeviceCore& core, Texture texture, PoolLockGate& gate) {
            const TileExtentGateScope scope{ gate };
            const TileShape shape = core::tileShape(core, texture);
            const core::TileExtent expected = core::standardTileExtent(Format::RGBA8Unorm, TextureType::Tex2D);
            CHECK(shape.width == expected.width);
            CHECK(shape.height == expected.height);
            CHECK(shape.depth == expected.depth);
            CHECK(shape.bytes == core::kTileBytes);
            CHECK(shape.mipTailFirst == 1u);
            CHECK(shape.mipTailBytes == 0u);
        }
    );
}

TEST_CASE("concurrent address, cpuPointer and tileShape race destroy and retire in Release", "[core]")
{
#ifndef NDEBUG
    SKIP("in Debug a query losing the race to destroy reports VU-rojo-core-0002");
#else
    constexpr uint32_t kFramesInFlight = 2;
    constexpr uint64_t kMaxRounds = 20'000;
    constexpr uint64_t kAddrOffset = 8;

    Device device = test::requireCreated(createDevice({ .framesInFlight = kFramesInFlight, .pipelineCacheData = false }), "device");

    struct Round
    {
        std::atomic<uint64_t> published{ 0 };
        std::atomic<uint64_t> entered{ 0 };
        std::atomic<uint64_t> destroyDone{ 0 };
        std::atomic<uint64_t> finished{ 0 };
        std::atomic<bool> stop{ false };
        Buffer upload{};
        Buffer sparseBuffer{};
        Texture sparseTexture{};
        TileShape expectedTextureShape{};
        std::atomic<uint64_t> iterations{ 0 };
        std::atomic<uint64_t> badTextureShapes{ 0 };
    };

    struct ReaderGuard
    {
        Round& round;
        std::thread& thread;

        void finish()
        {
            round.stop.store(true, std::memory_order_release);
            if (thread.joinable())
            {
                thread.join();
            }
        }

        ~ReaderGuard()
        {
            finish();
        }
    };

    Round round;
    std::thread reader([&] {
        uint64_t seen = 0;
        for (;;)
        {
            uint64_t current = round.published.load(std::memory_order_acquire);
            while (current == seen)
            {
                if (round.stop.load(std::memory_order_acquire))
                {
                    return;
                }
                std::this_thread::yield();
                current = round.published.load(std::memory_order_acquire);
            }
            seen = current;
            const Buffer upload = round.upload;
            const Buffer sparseBuffer = round.sparseBuffer;
            const Texture sparseTexture = round.sparseTexture;
            const TileShape expectedTextureShape = round.expectedTextureShape;
            round.entered.store(current, std::memory_order_release);
            uint64_t tail = 0;
            for (;;)
            {
                // On Null only tileShape(Texture) can report a torn or reused record; the other calls stay for sanitizers.
                (void)device.address(upload, kAddrOffset);
                (void)device.cpuPointer(upload);
                (void)device.tileShape(sparseBuffer);
                const TileShape textureShape = device.tileShape(sparseTexture);
                if (!sameShape(textureShape, expectedTextureShape) && !sameShape(textureShape, TileShape{}))
                {
                    round.badTextureShapes.fetch_add(1, std::memory_order_relaxed);
                }
                round.iterations.fetch_add(1, std::memory_order_relaxed);
                if (round.stop.load(std::memory_order_acquire) || (round.destroyDone.load(std::memory_order_acquire) >= current && ++tail >= 32))
                {
                    break;
                }
            }
            round.finished.store(current, std::memory_order_release);
        }
    });
    ReaderGuard guard{ round, reader };

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    uint64_t rounds = 0;
    while (rounds < kMaxRounds && std::chrono::steady_clock::now() < deadline)
    {
        const uint64_t current = rounds + 1;
        const Buffer upload =
            test::requireCreated(device.createBuffer({ .size = 64, .memory = Memory::Upload, .label = "test.race.upload.buffer.long.label" }), "upload buffer");
        const Buffer sparseBuffer = test::requireCreated(
            device.createBuffer({ .size = 65536, .memory = Memory::Gpu, .usage = BufferUsage::Sparse, .label = "test.race.sparse.buffer.long.label" }),
            "sparse buffer"
        );
        const Texture sparseTexture = test::requireCreated(
            device.createTexture(
                { .type = TextureType::Tex2D,
                  .format = Format::RGBA8Unorm,
                  .extent = { 256, 256, 1 },
                  .mips = 1,
                  .usage = TextureUsage::Sampled | TextureUsage::Sparse,
                  .label = "test.race.sparse.texture.long.label" }
            ),
            "sparse texture"
        );

        round.upload = upload;
        round.sparseBuffer = sparseBuffer;
        round.sparseTexture = sparseTexture;
        round.expectedTextureShape = device.tileShape(sparseTexture);
        round.published.store(current, std::memory_order_release);

        while (round.entered.load(std::memory_order_acquire) < current)
        {
            std::this_thread::yield();
        }
        device.destroy(upload);
        device.destroy(sparseBuffer);
        device.destroy(sparseTexture);
        // Destroying while no frame is open schedules release on the next frame; framesInFlight + 1 frames retire it.
        runFrames(device, kFramesInFlight + 1);
        // Reuse the retired slots with different objects while the reader keeps querying the old handles.
        const Buffer decoyUpload = test::requireCreated(
            device.createBuffer({ .size = 128, .memory = Memory::Upload, .label = "test.race.decoy.upload.buffer.long.label" }), "decoy upload"
        );
        const Buffer decoySparseBuffer = test::requireCreated(
            device.createBuffer({ .size = 131072, .memory = Memory::Gpu, .usage = BufferUsage::Sparse, .label = "test.race.decoy.sparse.buffer.long.label" }),
            "decoy sparse buffer"
        );
        const Texture decoyTexture = test::requireCreated(
            device.createTexture(
                { .type = TextureType::Tex2D,
                  .format = Format::RGBA16Float,
                  .extent = { 64, 64, 1 },
                  .mips = 1,
                  .usage = TextureUsage::Sampled,
                  .label = "test.race.decoy.plain.texture.long.label" }
            ),
            "decoy texture"
        );
        round.destroyDone.store(current, std::memory_order_release);

        while (round.finished.load(std::memory_order_acquire) < current)
        {
            std::this_thread::yield();
        }
        device.destroy(decoyUpload);
        device.destroy(decoySparseBuffer);
        device.destroy(decoyTexture);
        runFrames(device, kFramesInFlight + 1);
        rounds = current;
    }

    guard.finish();

    CHECK(rounds > 0);
    CHECK(round.iterations.load() > 0);
    CHECK(round.badTextureShapes.load() == 0);
    destroyDevice(device);
#endif
}
