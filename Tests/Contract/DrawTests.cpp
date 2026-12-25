//----------------------------------------------------------------------------------------------------------------------
/// @file DrawTests.cpp
/// @brief Tests roots, draws, dispatches and indirect commands against chapters 05, 07 and 08.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/Conformance.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

using namespace rojoRHI;
using test::PassKit;

namespace {
    // The flat root layout of chapter 05.
    struct Root
    {
        Addr vertices;
        uint32_t albedo;
        uint32_t drawId;
        uint32_t padding[4];
    };

    constexpr std::array<std::byte, 16> kBytes = {};
} // namespace

TEST_CASE("setRoot binds an address 256 bytes into a buffer and again after a pass", "[contract]")
{
    PassKit kit;
    const Buffer buffer = kit.buffer(BufferUsage::None, 1024);
    kit.list.setRoot(kit.device.address(buffer));
    kit.list.setRoot(kit.device.address(buffer, 768));
    kit.beginSimplePass();
    kit.list.endRenderPass();
    kit.finish();
}

TEST_CASE("pushRoot returns the address of its copy, which setRoot binds again", "[contract]")
{
    PassKit kit;
    const Root root{ .albedo = 3, .drawId = 9 };
    const Addr first = kit.list.pushRoot(root);
    const Addr second = kit.list.pushRoot(root);
    kit.list.setRoot(first);
    CHECK((first.lo != second.lo || first.hi != second.hi));
    kit.finish();
}

TEST_CASE("frame data of the open frame is a valid root, in the list that uploaded it and in another", "[contract]")
{
    PassKit kit;
    const Addr data = kit.list.uploadFrameData(kBytes);
    CommandList other = kit.device.acquireCommandList(QueueType::Graphics, "other");
    other.setRoot(data);
    kit.list.setRoot(data);
    other.end();
    kit.list.end();
    const std::array<CommandList, 2> lists{ kit.list, other };
    kit.device.queue(QueueType::Graphics).submit(lists);
    kit.device.endFrame();
    kit.destroyDevice();
}

TEST_CASE("every direct draw and dispatch records in the state its entry requires", "[contract]")
{
    PassKit kit;
    const Buffer indices16 = kit.initializedBuffer(BufferUsage::Index, std::array<std::byte, 64>{});
    // The second draw starts at index 8 and adds a base vertex of -1 to each index.
    const std::array<uint32_t, 16> words{ 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1 };
    const Buffer indices32 = kit.initializedBuffer(BufferUsage::Index, std::as_bytes(std::span(words)));
    kit.readyToDraw();
    kit.list.draw(3);
    kit.list.draw(0, 0);
    kit.list.drawIndexed(indices16, IndexType::UInt16, 32);
    kit.list.drawIndexed(indices32, IndexType::UInt32, 8, 2, 8, -1, 1);
    kit.list.endRenderPass();
    const Limits limits = kit.device.capabilities().limits;
    if (test::hasMeshShading(kit.device))
    {
        kit.readyToDraw(true);
        kit.list.drawMeshTasks(1, 1, 1);
        kit.list.drawMeshTasks(std::min(limits.maxMeshTaskGroups, limits.maxMeshTaskGroupsTotal), 1, 1);
        kit.list.endRenderPass();
    }
    kit.list.setPipeline(kit.compute());
    kit.list.dispatch(1, 1, 1);
    kit.list.dispatch(limits.maxDispatchGroups, limits.maxDispatchGroups, 0);
    kit.finish();
}

TEST_CASE("an indexed draw may read the last index of a buffer sized to the byte", "[contract]")
{
    PassKit kit;
    const Buffer indices = kit.initializedBuffer(BufferUsage::Index, std::array<std::byte, 6>{});
    kit.readyToDraw();
    kit.list.drawIndexed(indices, IndexType::UInt16, 2, 1, 1);
    kit.list.endRenderPass();
    kit.finish();
}

TEST_CASE("indirect draws take records and an optional count from IndirectArgs buffers", "[contract]")
{
    PassKit kit;
    const Buffer args = kit.initializedBuffer(BufferUsage::IndirectArgs, std::array<std::byte, 1024>{});
    const std::array<std::byte, 4096> zeroIndices{};
    const Buffer indices32 = kit.initializedBuffer(BufferUsage::Index, zeroIndices);
    const Buffer indices16 = kit.initializedBuffer(BufferUsage::Index, zeroIndices);
    const Addr records = kit.device.address(args);
    const Addr count = test::countWhereSupported(kit.device, kit.device.address(args, 1020));
    const uint32_t four = test::withinIndirectLimit(kit.device, 4);
    const uint32_t ten = test::withinIndirectLimit(kit.device, 10);
    kit.readyToDraw();
    kit.list.drawIndirect(records, ten);
    kit.list.drawIndirect(records + 256, four, count);
    kit.list.drawIndexedIndirect(indices32, IndexType::UInt32, records, ten, count);
    kit.list.drawIndexedIndirect(indices16, IndexType::UInt16, records, 1);
    kit.list.endRenderPass();
    if (kit.device.capabilities().meshTasksIndirect)
    {
        kit.readyToDraw(true);
        kit.list.drawMeshTasksIndirect(records, 64, count);
        kit.list.endRenderPass();
    }
    kit.list.setPipeline(kit.compute());
    kit.list.dispatchIndirect(records + 1012);
    kit.finish();
}

TEST_CASE("a pass records a root, executes, then draws directly under each root recorded, and a dispatch follows", "[contract]")
{
    PassKit kit;
    // Ten records of one triangle each, so the executes draw something on a backend that runs them.
    std::array<DrawIndirectArgs, 10> draws{};
    for (uint32_t i = 0; i < draws.size(); ++i)
    {
        draws[i] = DrawIndirectArgs{ .drawId = i, .vertexCount = 3, .instanceCount = 1 };
    }
    const Addr records = kit.list.uploadFrameData(std::as_bytes(std::span(draws)), 4);
    const Addr first = kit.list.pushRoot(Root{ .albedo = 1 });
    const uint32_t ten = test::withinIndirectLimit(kit.device, 10);
    kit.readyToDraw();
    // An execute, a direct draw that reads the root recorded before the execute, a root, a direct and a lone draw, then a root
    // and a draw that follow a lone one.
    kit.list.setRoot(first);
    kit.list.drawIndirect(records, ten);
    kit.list.draw(3);
    const Addr second = kit.list.pushRoot(Root{ .albedo = 2 });
    kit.list.draw(3);
    kit.list.drawIndirect(records, 1);
    kit.list.setRoot(first);
    kit.list.draw(3);
    kit.list.setRoot(second);
    kit.list.drawIndirect(records, ten);
    kit.list.endRenderPass();
    // A pass whose encoder only executes, then a dispatch under the root recorded last.
    kit.readyToDraw();
    kit.list.setRoot(first);
    kit.list.drawIndirect(records, ten);
    kit.list.endRenderPass();
    kit.list.setPipeline(kit.compute());
    kit.list.dispatch(1, 1, 1);
    kit.list.setRoot(second);
    kit.list.dispatch(1, 1, 1);
    kit.finish();
}

TEST_CASE("frame data serves as the records and count of indirect commands", "[contract]")
{
    PassKit kit;
    const std::array<DrawIndirectArgs, 2> draws{};
    const uint32_t two = test::withinIndirectLimit(kit.device, 2);
    const std::array<uint32_t, 1> drawCount{ two };
    const std::array<DispatchIndirectArgs, 1> dispatches{};
    const Addr records = kit.list.uploadFrameData(std::as_bytes(std::span(draws)), 4);
    const Addr count = test::countWhereSupported(kit.device, kit.list.uploadFrameData(std::as_bytes(std::span(drawCount)), 4));
    const Addr groups = kit.list.uploadFrameData(std::as_bytes(std::span(dispatches)), 4);
    kit.readyToDraw();
    kit.list.drawIndirect(records, two, count);
    kit.list.endRenderPass();
    kit.list.setPipeline(kit.compute());
    kit.list.dispatchIndirect(groups);
    kit.finish();
}

TEST_CASE("an indirect draw of the largest allowed maxCount names a sufficiently large buffer", "[contract]")
{
    PassKit kit;
    const Limits limits = kit.device.capabilities().limits;
    const uint64_t size = uint64_t{ limits.maxDrawIndirectCount } * sizeof(DrawIndirectArgs);
    if (size > limits.maxBufferSize)
    {
        // Chapter 15 bounds the count and the buffer size separately, so a device may allow more records than one buffer holds.
        kit.finish();
        SKIP("maxDrawIndirectCount records exceed maxBufferSize, so no buffer holds the largest maxCount");
    }
    Result<Buffer> created = kit.device.createBuffer(
        BufferDesc{ .size = size, .memory = Memory::Gpu, .usage = BufferUsage::IndirectArgs | BufferUsage::ShaderWrite, .label = "kit.buffer" }
    );
    if (!created)
    {
        kit.finish();
        SKIP("the device could not make a buffer of maxDrawIndirectCount records: " << created.error().message);
    }
    const Buffer args = *created;
    kit.list.fillBuffer(args, 0, size, 0);
    const std::array barriers{ BufferBarrier{
        .buffer = args, .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::IndirectArgs, .dstAccess = Access::IndirectArgs } };
    kit.list.barrier({}, barriers);
    kit.readyToDraw();
    kit.list.drawIndirect(kit.device.address(args), limits.maxDrawIndirectCount);
    kit.list.endRenderPass();
    kit.finish();
}

TEST_CASE("pushRoot accepts the roots chapter 05 allows and returns an address", "[contract]")
{
    static_assert(std::is_same_v<decltype(std::declval<CommandList&>().pushRoot(Root{})), Addr>);
    static_assert(std::is_standard_layout_v<Root> && std::is_trivially_copyable_v<Root>);
    struct Largest
    {
        std::array<uint32_t, 16384> words;
    };
    PassKit kit;
    (void)kit.list.pushRoot(Largest{});
    kit.finish();
}
