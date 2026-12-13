//----------------------------------------------------------------------------------------------------------------------
/// @file TrackerAdviceTests.cpp
/// @brief Tests the validation tracker's advice on barrier records that order no hazard and dispatches barriers split.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/Tracker/Advice.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using test::PassKit;

namespace {
    constexpr std::string_view kPrefix = "tracker advice:";

    constexpr uint64_t kBytes = 256;

    [[maybe_unused]] std::vector<std::string> g_warnings;

    [[maybe_unused]] void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            g_warnings.emplace_back(message);
        }
    }

    // Collects the warnings of the submissions it spans; a kit's device reports its live objects at destruction, after.
    class Warnings
    {
      public:
        Warnings()
        {
            g_warnings.clear();
            setMessageCallback(collectWarning, nullptr);
        }

        ~Warnings()
        {
            setMessageCallback(nullptr, nullptr);
        }

        Warnings(const Warnings&) = delete;
        Warnings& operator=(const Warnings&) = delete;

        // The advice messages, which the kit's other warnings never begin like.
        static std::vector<std::string> advice()
        {
            std::vector<std::string> found;
            for (const std::string& message : g_warnings)
            {
                if (message.starts_with(kPrefix))
                {
                    found.push_back(message);
                }
            }
            return found;
        }
    };

    [[maybe_unused]] ResourceAccess bufferAccess(Buffer buffer, uint64_t offset, uint64_t size, Access access)
    {
        return ResourceAccess{ .buffer = buffer, .offset = offset, .size = size, .stage = Stage::ComputeShader, .access = access };
    }

    [[maybe_unused]] void dispatchWith(CommandList list, std::span<const ResourceAccess> accesses)
    {
        list.declareAccess(accesses);
        list.dispatch(1, 1, 1);
    }

    [[maybe_unused]] void write(CommandList list, Buffer buffer, uint64_t offset = 0, uint64_t size = kBytes)
    {
        const std::array<ResourceAccess, 1> accesses{ bufferAccess(buffer, offset, size, Access::ShaderWrite) };
        dispatchWith(list, accesses);
    }

    [[maybe_unused]] void read(CommandList list, Buffer buffer, uint64_t offset = 0, uint64_t size = kBytes)
    {
        const std::array<ResourceAccess, 1> accesses{ bufferAccess(buffer, offset, size, Access::ShaderRead) };
        dispatchWith(list, accesses);
    }

    [[maybe_unused]] void bufferBarrier(
        CommandList list,
        Buffer buffer,
        Access srcAccess = Access::ShaderWrite,
        Access dstAccess = Access::ShaderRead,
        uint64_t offset = 0,
        uint64_t size = kBytes
    )
    {
        const std::array<BufferBarrier, 1> barriers{ BufferBarrier{ .buffer = buffer,
                                                                    .offset = offset,
                                                                    .size = size,
                                                                    .srcStage = Stage::ComputeShader,
                                                                    .srcAccess = srcAccess,
                                                                    .dstStage = Stage::ComputeShader,
                                                                    .dstAccess = dstAccess } };
        list.barrier({}, barriers);
    }

    [[maybe_unused]] void global(CommandList list, Access dstAccess = Access::ShaderRead | Access::ShaderWrite)
    {
        const std::array<GlobalBarrier, 1> globals{ GlobalBarrier{
            .srcStage = Stage::ComputeShader, .srcAccess = Access::ShaderWrite, .dstStage = Stage::ComputeShader, .dstAccess = dstAccess } };
        list.barrier(globals);
    }

    [[maybe_unused]] void textureBarrier(CommandList list, Texture texture, Layout oldLayout, Layout newLayout)
    {
        const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                      .srcStage = Stage::ComputeShader,
                                                                      .srcAccess = oldLayout == Layout::Undefined ? Access::None : test::accessesOf(oldLayout),
                                                                      .dstStage = Stage::ComputeShader,
                                                                      .dstAccess = test::accessesOf(newLayout),
                                                                      .oldLayout = oldLayout,
                                                                      .newLayout = newLayout } };
        list.barrier({}, {}, barriers);
    }

    [[maybe_unused]] void submit(Device device, CommandList list)
    {
        list.end();
        const std::array<CommandList, 1> lists{ list };
        device.queue(QueueType::Compute).submit(lists);
    }

    // One list of the per-dispatch or the batched shape: 256 writers of 16 bytes each, then 32 readers of 8 writers' bytes
    // each, which write 16 bytes of their own.
    [[maybe_unused]] void writersThenReaders(CommandList list, Buffer values, Buffer results, bool perDispatch)
    {
        constexpr uint64_t kSlice = 16;
        for (uint64_t writer = 0; writer < 256; ++writer)
        {
            write(list, values, writer * kSlice, kSlice);
            if (perDispatch)
            {
                global(list);
            }
        }
        if (!perDispatch)
        {
            global(list);
        }
        for (uint64_t reader = 0; reader < 32; ++reader)
        {
            const std::array<ResourceAccess, 2> accesses{ bufferAccess(values, reader * 8 * kSlice, 8 * kSlice, Access::ShaderRead),
                                                          bufferAccess(results, reader * kSlice, kSlice, Access::ShaderWrite) };
            dispatchWith(list, accesses);
            if (perDispatch)
            {
                global(list);
            }
        }
        if (!perDispatch)
        {
            global(list);
        }
    }
} // namespace

TEST_CASE("a repeated buffer barrier is advised once with its count", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    std::vector<std::string> advice;
    {
        const Warnings warnings;
        kit.list.setPipeline(kit.compute());
        write(kit.list, buffer);
        for (int call = 0; call < 4; ++call)
        {
            bufferBarrier(kit.list, buffer);
        }
        read(kit.list, buffer);
        submit(kit.device, kit.list);
        advice = Warnings::advice();
    }
    REQUIRE(advice.size() == 1);
    CHECK(
        advice[0] ==
        "tracker advice: in the list \"kit.list\" on the Compute queue, 3 of 4 barrier records order no observed hazard; the first is buffer barrier 0 of "
        "barrier call 2, bytes 0 to 256 of the buffer \"kit.buffer\"; advice reads declared and observed accesses only, and takes a draw or dispatch that "
        "declares some of its accesses to declare all"
    );
    kit.list = kit.device.acquireCommandList(QueueType::Compute, "kit.list");
    kit.finish();
#endif
}

TEST_CASE("a same-layout texture barrier with no use since the last one is advised", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Texture texture = kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled | TextureUsage::Storage);
    std::vector<std::string> advice;
    {
        const Warnings warnings;
        kit.list.setPipeline(kit.compute());
        textureBarrier(kit.list, texture, Layout::Undefined, Layout::ShaderWrite);
        const std::array<ResourceAccess, 1> writes{ ResourceAccess{ .texture = texture, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
        dispatchWith(kit.list, writes);
        textureBarrier(kit.list, texture, Layout::ShaderWrite, Layout::ShaderWrite);
        textureBarrier(kit.list, texture, Layout::ShaderWrite, Layout::ShaderWrite);
        const std::array<ResourceAccess, 1> reads{ ResourceAccess{ .texture = texture, .stage = Stage::ComputeShader, .access = Access::ShaderRead } };
        dispatchWith(kit.list, reads);
        submit(kit.device, kit.list);
        advice = Warnings::advice();
    }
    REQUIRE(advice.size() == 1);
    constexpr std::string_view expected = "tracker advice: in the list \"kit.list\" on the Compute queue, 1 of 3 barrier records order no observed hazard; "
                                          "the first is texture barrier 0 of barrier call 3, mips 0 to 1 and layers 0 to 1 of the texture \"kit.texture\"";
    CHECK(advice[0].starts_with(expected));
    kit.list = kit.device.acquireCommandList(QueueType::Compute, "kit.list");
    kit.finish();
#endif
}

TEST_CASE("three independent dispatches split by barriers are advised as one batch", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    std::vector<std::string> advice;
    {
        const Warnings warnings;
        kit.list.setPipeline(kit.compute());
        for (uint64_t slice = 0; slice < 3; ++slice)
        {
            write(kit.list, buffer, slice * 64, 64);
            global(kit.list);
        }
        submit(kit.device, kit.list);
        advice = Warnings::advice();
    }
    REQUIRE(advice.size() == 1);
    CHECK(
        advice[0] ==
        "tracker advice: in the list \"kit.list\" on the Compute queue, 1 run of independent dispatches is split by barriers; the first, from dispatch 1, "
        "has 3 dispatches and 2 barrier calls between them, where one batch before the first dependent use would do; advice reads declared and observed "
        "accesses only, and takes a draw or dispatch that declares some of its accesses to declare all"
    );
    kit.list = kit.device.acquireCommandList(QueueType::Compute, "kit.list");
    kit.finish();
#endif
}

TEST_CASE("the tracker gives no advice where every barrier orders a hazard or cannot be judged", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite | BufferUsage::IndirectArgs);
    const Buffer other = kit.buffer(BufferUsage::ShaderWrite);
    const Texture texture = kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled | TextureUsage::Storage);
    const auto silent = [&](const auto& record) {
        const Warnings warnings;
        CommandList list = kit.device.acquireCommandList(QueueType::Compute, "advice.list");
        list.setPipeline(pipeline);
        record(list);
        submit(kit.device, list);
        return Warnings::advice();
    };

    SECTION("a needed barrier between a write and its read")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  bufferBarrier(list, buffer);
                  read(list, buffer);
              }).empty());
    }
    SECTION("a barrier between two reads, then a write in the second read's dispatch")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  global(list);
                  read(list, buffer);
                  bufferBarrier(list, buffer, Access::None, Access::ShaderRead | Access::ShaderWrite);
                  const std::array<ResourceAccess, 1> both{ bufferAccess(buffer, 0, kBytes, Access::ShaderRead | Access::ShaderWrite) };
                  dispatchWith(list, both);
              }).empty());
    }
    SECTION("a transition")
    {
        CHECK(silent([&](CommandList list) {
                  textureBarrier(list, texture, Layout::Undefined, Layout::ShaderWrite);
                  textureBarrier(list, texture, Layout::ShaderWrite, Layout::ShaderRead);
                  textureBarrier(list, texture, Layout::ShaderRead, Layout::ShaderWrite);
              }).empty());
    }
    SECTION("a global barrier")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  global(list);
                  global(list);
                  read(list, buffer);
              }).empty());
    }
    SECTION("a barrier after an undeclared dispatch that may have written its memory")
    {
        // Without the opaque-work rule the second barrier would be advised: the first already orders the declared write.
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  bufferBarrier(list, buffer, Access::ShaderWrite, Access::ShaderRead | Access::ShaderWrite);
                  list.dispatch(1, 1, 1);
                  bufferBarrier(list, buffer, Access::ShaderWrite, Access::ShaderRead | Access::ShaderWrite);
                  read(list, buffer);
              }).empty());
    }
    SECTION("a barrier a later global barrier repeats, with an undeclared dispatch between")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  bufferBarrier(list, buffer);
                  list.dispatch(1, 1, 1);
                  global(list, Access::ShaderRead);
                  read(list, buffer);
              }).empty());
    }
    SECTION("a barrier at the end of a list, read by the next submission")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  bufferBarrier(list, buffer);
              }).empty());
        CHECK(silent([&](CommandList list) { read(list, buffer); }).empty());
    }
    SECTION("an indirect read of written arguments")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  const std::array<BufferBarrier, 1> barriers{ BufferBarrier{ .buffer = buffer,
                                                                              .srcStage = Stage::ComputeShader,
                                                                              .srcAccess = Access::ShaderWrite,
                                                                              .dstStage = Stage::IndirectArgs,
                                                                              .dstAccess = Access::IndirectArgs } };
                  list.barrier({}, barriers);
                  list.dispatchIndirect(kit.device.address(buffer));
              }).empty());
    }
    SECTION("dependent dispatches split by barriers")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  global(list);
                  const std::array<ResourceAccess, 2> step{ bufferAccess(buffer, 0, kBytes, Access::ShaderRead),
                                                            bufferAccess(other, 0, kBytes, Access::ShaderWrite) };
                  dispatchWith(list, step);
                  global(list);
                  read(list, other);
                  global(list);
              }).empty());
    }
    SECTION("two independent dispatches split by a barrier")
    {
        CHECK(silent([&](CommandList list) {
                  write(list, buffer);
                  global(list);
                  write(list, other);
                  global(list);
              }).empty());
    }
    kit.finish();
#endif
}

TEST_CASE("the per-dispatch shape of 256 writers and 32 readers is advised and the batched shape is not", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const Buffer values = kit.buffer(BufferUsage::ShaderWrite);
    const Buffer results = kit.buffer(BufferUsage::ShaderWrite);
    const auto adviceOf = [&](bool perDispatch, std::string_view label) {
        const Warnings warnings;
        CommandList list = kit.device.acquireCommandList(QueueType::Compute, label);
        list.setPipeline(pipeline);
        writersThenReaders(list, values, results, perDispatch);
        submit(kit.device, list);
        return Warnings::advice();
    };
    CHECK(adviceOf(false, "advice.batched").empty());
    const std::vector<std::string> advice = adviceOf(true, "advice.perDispatch");
    REQUIRE(advice.size() == 1);
    constexpr std::string_view expected = "tracker advice: in the list \"advice.perDispatch\" on the Compute queue, 2 runs of independent dispatches are "
                                          "split by barriers; the first, from dispatch 1, has 256 dispatches and 255 barrier calls between them";
    CHECK(advice[0].starts_with(expected));
    kit.finish();
#endif
}

TEST_CASE("a label clean in its first submissions is advised when it later over-synchronizes, once", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    const auto adviceOf = [&](int repeats) {
        const Warnings warnings;
        CommandList list = kit.device.acquireCommandList(QueueType::Compute, "advice.list");
        list.setPipeline(pipeline);
        write(list, buffer);
        for (int call = 0; call <= repeats; ++call)
        {
            bufferBarrier(list, buffer);
        }
        read(list, buffer);
        global(list);
        submit(kit.device, list);
        return Warnings::advice();
    };
    CHECK(adviceOf(0).empty());
    CHECK(adviceOf(0).empty());
    const std::vector<std::string> advice = adviceOf(2);
    REQUIRE(advice.size() == 1);
    CHECK(advice[0].find(", 2 of 4 barrier records order no observed hazard;") != std::string::npos);
    CHECK(adviceOf(5).empty());
    kit.finish();
#endif
}

TEST_CASE("past 256 list labels a rule stops advising new labels and says so once", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    const auto adviceOf = [&](const std::string& label) {
        const Warnings warnings;
        CommandList list = kit.device.acquireCommandList(QueueType::Compute, label);
        list.setPipeline(pipeline);
        write(list, buffer);
        bufferBarrier(list, buffer);
        bufferBarrier(list, buffer);
        read(list, buffer);
        global(list);
        submit(kit.device, list);
        return Warnings::advice();
    };
    static_assert(core::AdviceGate::kLabels == 256);
    size_t advised = 0;
    for (size_t index = 0; index < core::AdviceGate::kLabels; ++index)
    {
        advised += adviceOf(std::format("advice.list{}", index)).size();
    }
    CHECK(advised == core::AdviceGate::kLabels);
    const std::vector<std::string> stop = adviceOf("advice.list256");
    REQUIRE(stop.size() == 1);
    CHECK(
        stop[0] ==
        "tracker advice: 256 list labels on this device have drawn advice on barrier records that order no observed hazard; lists of other labels draw "
        "none from this rule"
    );
    CHECK(adviceOf("advice.list257").empty());
    CHECK(adviceOf("advice.list0").empty());
    kit.finish();
#endif
}

TEST_CASE("every advice message begins with the advice prefix", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const Buffer values = kit.buffer(BufferUsage::ShaderWrite);
    const Buffer results = kit.buffer(BufferUsage::ShaderWrite);
    std::vector<std::string> messages;
    {
        const Warnings warnings;
        for (size_t index = 0; index <= core::AdviceGate::kLabels; ++index)
        {
            CommandList list = kit.device.acquireCommandList(QueueType::Compute, std::format("advice.list{}", index));
            list.setPipeline(pipeline);
            writersThenReaders(list, values, results, true);
            bufferBarrier(list, results, Access::ShaderWrite, Access::ShaderRead, 0, 512);
            bufferBarrier(list, results, Access::ShaderWrite, Access::ShaderRead, 0, 512);
            read(list, results, 0, 512);
            global(list);
            submit(kit.device, list);
        }
        messages = g_warnings;
    }
    // Each rule's advice for every label up to the bound, then each rule's one message at the bound.
    CHECK(messages.size() == 2 * (core::AdviceGate::kLabels + 1));
    for (const std::string& message : messages)
    {
        CHECK(message.starts_with(kPrefix));
        CHECK(std::ranges::all_of(message, [](char c) { return c >= 0x20 && c < 0x7f; }));
    }
    kit.finish();
#endif
}

TEST_CASE("a barrier ordering another submission's attachment write is not advised, the same barrier twice in one is", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    // The shape of the counted bench workload C10: each frame keeps the target in ColorAttachment and orders its clear
    // after the previous frame's store; the first frame follows the setup's transition, which already orders it. A barrier
    // is judged only on what its own submission shows, so neither frame's barrier draws advice; a second barrier in the
    // same submission, after the first, does.
    const auto adviceOf = [](bool firstFrameBarrier, bool twice) {
        PassKit kit(QueueType::Graphics, true);
        const Texture target = kit.target();
        test::transition(kit.list, target, Layout::Undefined, Layout::ColorAttachment);
        const auto submitOn = [&](CommandList list) {
            list.end();
            const std::array<CommandList, 1> lists{ list };
            kit.device.queue(QueueType::Graphics).submit(lists);
        };
        submitOn(kit.list);
        const Warnings warnings;
        const std::array<TextureBarrier, 1> toTarget{ TextureBarrier{ .texture = target,
                                                                      .srcStage = Stage::ColorAttachment,
                                                                      .srcAccess = Access::ColorAttachmentWrite,
                                                                      .dstStage = Stage::ColorAttachment,
                                                                      .dstAccess = Access::ColorAttachmentWrite,
                                                                      .oldLayout = Layout::ColorAttachment,
                                                                      .newLayout = Layout::ColorAttachment } };
        const std::array<ColorAttachment, 1> colors{ ColorAttachment{ .texture = target, .load = LoadOp::Clear, .store = StoreOp::Store } };
        for (int frame = 0; frame < 3; ++frame)
        {
            CommandList list = kit.device.acquireCommandList(QueueType::Graphics, "advice.frame");
            if (frame > 0 || firstFrameBarrier)
            {
                list.barrier({}, {}, toTarget);
                if (twice)
                {
                    list.barrier({}, {}, toTarget);
                }
            }
            list.beginRenderPass(test::fullPass(colors));
            list.endRenderPass();
            submitOn(list);
        }
        std::vector<std::string> advice = Warnings::advice();
        kit.list = kit.device.acquireCommandList(QueueType::Graphics, "kit.list");
        kit.finish();
        return advice;
    };
    const std::vector<std::string> noBarrier = adviceOf(false, false);
    CHECK(noBarrier.empty());
    const std::vector<std::string> barriered = adviceOf(true, false);
    CHECK(barriered.empty());
    const std::vector<std::string> repeated = adviceOf(true, true);
    REQUIRE(repeated.size() == 1);
    constexpr std::string_view expected = "in the list \"advice.frame\" on the Graphics queue, 1 of 2 barrier records order no observed hazard; the first "
                                          "is texture barrier 0 of barrier call 2,";
    CHECK(repeated[0].find(expected) != std::string::npos);
#endif
}

TEST_CASE("advice is silent where following it would break the list", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const auto adviceOf = [&](const auto& record) {
        const Warnings warnings;
        CommandList list = kit.device.acquireCommandList(QueueType::Compute, "advice.list");
        list.setPipeline(pipeline);
        record(list);
        submit(kit.device, list);
        return Warnings::advice();
    };

    SECTION("a barrier a later call's global record repeats, with a record of that call chaining from it")
    {
        // Without the first barrier, the second call's buffer record cannot chain from the global record of its own call,
        // so the read is unordered.
        const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
        CHECK(adviceOf([&](CommandList list) {
                  write(list, buffer);
                  const std::array<BufferBarrier, 1> toCopy{ BufferBarrier{ .buffer = buffer,
                                                                            .size = kBytes,
                                                                            .srcStage = Stage::ComputeShader,
                                                                            .srcAccess = Access::ShaderWrite,
                                                                            .dstStage = Stage::Copy,
                                                                            .dstAccess = Access::CopyRead } };
                  list.barrier({}, toCopy);
                  const std::array<GlobalBarrier, 1> globals{ GlobalBarrier{
                      .srcStage = Stage::ComputeShader, .srcAccess = Access::ShaderWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyRead } };
                  const std::array<BufferBarrier, 1> toCompute{ BufferBarrier{ .buffer = buffer,
                                                                               .size = kBytes,
                                                                               .srcStage = Stage::Copy,
                                                                               .srcAccess = Access::CopyRead,
                                                                               .dstStage = Stage::ComputeShader,
                                                                               .dstAccess = Access::ShaderRead } };
                  list.barrier(globals, toCompute);
                  read(list, buffer);
              }).empty());
    }
    SECTION("dispatches through placed buffers that alias")
    {
        const Heap heap = test::requireCreated(kit.device.createHeap(HeapDesc{ .size = 1u << 16, .label = "advice.heap" }), "heap");
        std::array<Buffer, 3> aliases{};
        for (Buffer& alias : aliases)
        {
            alias = test::requireCreated(
                kit.device.createBuffer(
                    BufferDesc{ .size = kBytes, .usage = BufferUsage::ShaderWrite, .label = "advice.alias" }, {}, Placement{ .heap = heap }
                ),
                "alias buffer"
            );
        }
        CHECK(adviceOf([&](CommandList list) {
                  for (const Buffer alias : aliases)
                  {
                      write(list, alias);
                      global(list);
                  }
              }).empty());
    }
    SECTION("independent dispatches whose barrier calls transition a texture on either side of the middle one")
    {
        const Buffer first = kit.buffer(BufferUsage::ShaderWrite);
        const Buffer last = kit.buffer(BufferUsage::ShaderWrite);
        const Texture texture = kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled | TextureUsage::Storage);
        CHECK(adviceOf([&](CommandList list) {
                  write(list, first);
                  textureBarrier(list, texture, Layout::Undefined, Layout::ShaderWrite);
                  const std::array<ResourceAccess, 1> writes{ ResourceAccess{
                      .texture = texture, .stage = Stage::ComputeShader, .access = Access::ShaderWrite } };
                  dispatchWith(list, writes);
                  textureBarrier(list, texture, Layout::ShaderWrite, Layout::ShaderRead);
                  write(list, last);
                  global(list);
              }).empty());
    }
    SECTION("independent dispatches where a barrier between them orders an earlier write the middle one reads")
    {
        const Buffer earlier = kit.buffer(BufferUsage::ShaderWrite);
        const Buffer first = kit.buffer(BufferUsage::ShaderWrite);
        const Buffer last = kit.buffer(BufferUsage::ShaderWrite);
        CHECK(adviceOf([&](CommandList list) { write(list, earlier); }).empty());
        CHECK(adviceOf([&](CommandList list) {
                  write(list, first);
                  global(list);
                  read(list, earlier);
                  global(list);
                  write(list, last);
                  global(list);
              }).empty());
    }
    SECTION("a whole-texture barrier after an undeclared dispatch, though another layer's use is later")
    {
        // Layer 0's last observed use is its transition, before the undeclared dispatch, which may have written it.
        const Texture texture = kit.texture(Format::RGBA8Unorm, TextureUsage::Sampled | TextureUsage::Storage, 1, 2);
        CHECK(adviceOf([&](CommandList list) {
                  textureBarrier(list, texture, Layout::Undefined, Layout::ShaderWrite);
                  list.dispatch(1, 1, 1);
                  const std::array<ResourceAccess, 1> layer1{ ResourceAccess{ .texture = texture,
                                                                              .range = SubresourceRange{ .baseLayer = 1, .layerCount = 1 },
                                                                              .stage = Stage::ComputeShader,
                                                                              .access = Access::ShaderWrite } };
                  dispatchWith(list, layer1);
                  const auto sameLayout = [&](const SubresourceRange& range) {
                      const std::array<TextureBarrier, 1> barriers{ TextureBarrier{ .texture = texture,
                                                                                    .range = range,
                                                                                    .srcStage = Stage::ComputeShader,
                                                                                    .srcAccess = Access::ShaderWrite,
                                                                                    .dstStage = Stage::ComputeShader,
                                                                                    .dstAccess = Access::ShaderRead | Access::ShaderWrite,
                                                                                    .oldLayout = Layout::ShaderWrite,
                                                                                    .newLayout = Layout::ShaderWrite } };
                      list.barrier({}, {}, barriers);
                  };
                  sameLayout(SubresourceRange{ .baseLayer = 1, .layerCount = 1 });
                  sameLayout(SubresourceRange{});
                  const std::array<ResourceAccess, 1> layer0{ ResourceAccess{ .texture = texture,
                                                                              .range = SubresourceRange{ .baseLayer = 0, .layerCount = 1 },
                                                                              .stage = Stage::ComputeShader,
                                                                              .access = Access::ShaderRead } };
                  dispatchWith(list, layer0);
              }).empty());
    }
    SECTION("a barrier that orders an undeclared write for a later read, after a declared read")
    {
        // The undeclared dispatch may have written the buffer; the declared read after it replaces no write, so the barrier
        // to the copy read is the only thing ordering that write for it.
        const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
        const Buffer target = kit.buffer(BufferUsage::ShaderWrite);
        CHECK(adviceOf([&](CommandList list) {
                  list.dispatch(1, 1, 1);
                  read(list, buffer);
                  const std::array<BufferBarrier, 1> toCopy{ BufferBarrier{ .buffer = buffer,
                                                                            .size = kBytes,
                                                                            .srcStage = Stage::ComputeShader,
                                                                            .srcAccess = Access::ShaderWrite,
                                                                            .dstStage = Stage::Copy,
                                                                            .dstAccess = Access::CopyRead } };
                  list.barrier({}, toCopy);
                  list.copyBuffer(buffer, 0, target, 0, kBytes);
                  const std::array<BufferBarrier, 1> toWrite{ BufferBarrier{ .buffer = buffer,
                                                                             .size = kBytes,
                                                                             .srcStage = Stage::ComputeShader | Stage::Copy,
                                                                             .srcAccess = Access::None,
                                                                             .dstStage = Stage::ComputeShader,
                                                                             .dstAccess = Access::ShaderWrite } };
                  list.barrier({}, toWrite);
                  write(list, buffer);
              }).empty());
    }
    SECTION("the second of two records in a call, on memory the submission names first there")
    {
        // In a steady state the second record orders the previous submission's write; it shares its call's position with the
        // first, so neither is an earlier event of the submission.
        const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
        CHECK(adviceOf([&](CommandList list) {
                  const std::array<BufferBarrier, 2> barriers{ BufferBarrier{ .buffer = buffer,
                                                                              .srcStage = Stage::Copy,
                                                                              .srcAccess = Access::CopyWrite,
                                                                              .dstStage = Stage::ComputeShader,
                                                                              .dstAccess = Access::ShaderWrite },
                                                               BufferBarrier{ .buffer = buffer,
                                                                              .srcStage = Stage::ComputeShader,
                                                                              .srcAccess = Access::ShaderWrite,
                                                                              .dstStage = Stage::ComputeShader,
                                                                              .dstAccess = Access::ShaderWrite } };
                  list.barrier({}, barriers);
                  write(list, buffer);
              }).empty());
    }
    SECTION("past the bound on judged state, a barrier whose shadows later uses split")
    {
        // The global barrier orders the first read before the write as the buffer barrier does, so the buffer barrier is
        // redundant; the slice reads between split its shadow past the bound, so it is not judged.
        constexpr uint64_t kSlices = core::SubmissionAdvice::kShadowCap + 1;
        const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite, kSlices * 4);
        CHECK(adviceOf([&](CommandList list) {
                  read(list, buffer, 0, kSlices * 4);
                  bufferBarrier(list, buffer, Access::None, Access::ShaderWrite, 0, kSlices * 4);
                  for (uint64_t slice = 0; slice < kSlices; ++slice)
                  {
                      read(list, buffer, slice * 4, 4);
                  }
                  global(list, Access::ShaderWrite);
                  write(list, buffer, 0, kSlices * 4);
              }).empty());
    }
    SECTION("past the bound on judged footprints, a run of independent dispatches")
    {
        constexpr uint64_t kWriters = core::SubmissionAdvice::kShadowCap + 1;
        const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite, kWriters * 4);
        CHECK(adviceOf([&](CommandList list) {
                  for (uint64_t writer = 0; writer < kWriters; ++writer)
                  {
                      write(list, buffer, writer * 4, 4);
                      global(list);
                  }
              }).empty());
    }
    kit.finish();
#endif
}

TEST_CASE("a conflicting dispatch keeps the independent run that ends with it", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const std::array<Buffer, 3> buffers{ kit.buffer(BufferUsage::ShaderWrite), kit.buffer(BufferUsage::ShaderWrite), kit.buffer(BufferUsage::ShaderWrite) };
    std::vector<std::string> advice;
    {
        const Warnings warnings;
        kit.list.setPipeline(kit.compute());
        for (const size_t index : { 0, 1, 0, 2 })
        {
            write(kit.list, buffers[index]);
            global(kit.list);
        }
        submit(kit.device, kit.list);
        advice = Warnings::advice();
    }
    REQUIRE(advice.size() == 1);
    constexpr std::string_view expected = "tracker advice: in the list \"kit.list\" on the Compute queue, 1 run of independent dispatches is split by "
                                          "barriers; the first, from dispatch 2, has 3 dispatches and 2 barrier calls between them";
    CHECK(advice[0].starts_with(expected));
    kit.list = kit.device.acquireCommandList(QueueType::Compute, "kit.list");
    kit.finish();
#endif
}

TEST_CASE("a label's advice counts every list of that label in its first submission", "[core]")
{
#ifdef NDEBUG
    SKIP("the tracker exists only in a Debug build");
#else
    PassKit kit(QueueType::Compute, true);
    const Pipeline pipeline = kit.compute();
    const Buffer buffer = kit.buffer(BufferUsage::ShaderWrite);
    std::vector<std::string> advice;
    {
        const Warnings warnings;
        std::array<CommandList, 2> lists{};
        for (CommandList& list : lists)
        {
            list = kit.device.acquireCommandList(QueueType::Compute, "advice.list");
            list.setPipeline(pipeline);
            write(list, buffer);
            bufferBarrier(list, buffer);
            bufferBarrier(list, buffer);
            read(list, buffer);
            global(list);
            list.end();
        }
        kit.device.queue(QueueType::Compute).submit(lists);
        advice = Warnings::advice();
    }
    REQUIRE(advice.size() == 1);
    CHECK(advice[0].find("\"advice.list\" on the Compute queue, 2 of 6 barrier records order no observed hazard;") != std::string::npos);
    kit.finish();
#endif
}
