//----------------------------------------------------------------------------------------------------------------------
/// @file DrawDeathTests.cpp
/// @brief Death tests for the valid-usage rules of roots, draws, dispatches, indirect commands and the addresses they take.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Core/DeviceCore.h"
#include "Support/Conformance.h"
#include "Support/Death.h"
#include "Support/GpuKit.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace rojoRHI;
using test::PassKit;

namespace {
    constexpr std::array<Format, 1> kRgba8 = { Format::RGBA8Unorm };
    constexpr std::array<std::byte, 16> kBytes = {};

    // Also opens a pass with a vertex pipeline bound.
    Addr readyIndirect(PassKit& kit, bool mesh = false)
    {
        kit.readyToDraw(mesh);
        return kit.device.address(kit.buffer(BufferUsage::IndirectArgs), 256);
    }

    Addr plainAddress(PassKit& kit)
    {
        return kit.device.address(kit.buffer(BufferUsage::None), 256);
    }
} // namespace

TEST_CASE("VU-rojo-abi-0001 setRoot is given the null address", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-abi-0001", [] {
        PassKit kit;
        kit.list.setRoot(Addr{});
    });
}

TEST_CASE("A failed rule prints its statement and where the reference defines it", "[contract][death]")
{
    const auto body = [] {
        PassKit kit;
        kit.list.setRoot(Addr{});
    };
    ROJORHI_EXPECT_ABORT(
        "VU-rojo-abi-0001: setRoot was given the null address\n  Rule: `root` is not a null address.\n  Read: docs/spec/05-shader-abi.md#commandlistsetroot",
        body
    );
}

TEST_CASE("VU-rojo-abi-0002 setRoot is given an address not 256 bytes aligned", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-abi-0002", [] {
        PassKit kit;
        kit.list.setRoot(kit.device.address(kit.buffer(BufferUsage::None), 4));
    });
}

TEST_CASE("VU-rojo-buffer-0009 setRoot is given an address of a destroyed buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0009", [] {
        PassKit kit;
        const Buffer buffer = kit.buffer(BufferUsage::None);
        const Addr address = kit.device.address(buffer);
        kit.device.destroy(buffer);
        kit.list.setRoot(address);
    });
}

TEST_CASE("VU-rojo-buffer-0009 an indirect draw is given an address past the end of its buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0009", [] {
        PassKit kit;
        kit.readyToDraw();
        const Buffer buffer = kit.buffer(BufferUsage::IndirectArgs, 1024);
        kit.list.drawIndirect(kit.device.address(buffer, 1023) + 1, 1);
    });
}

TEST_CASE("VU-rojo-buffer-0009 a dispatch is given the address of a destroyed buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0009", [] {
        PassKit kit;
        kit.list.setPipeline(kit.compute());
        const Buffer buffer = kit.buffer(BufferUsage::IndirectArgs);
        const Addr address = kit.device.address(buffer);
        kit.device.destroy(buffer);
        kit.list.dispatchIndirect(address);
    });
}

TEST_CASE("VU-rojo-buffer-0020 setRoot is given frame data of an earlier frame", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0020", [] {
        PassKit kit;
        const Addr stale = kit.list.uploadFrameData(kBytes);
        kit.list.end();
        const std::array<CommandList, 1> lists{ kit.list };
        kit.device.queue(QueueType::Graphics).submit(lists);
        kit.device.endFrame();
        kit.device.beginFrame();
        CommandList next = kit.device.acquireCommandList(QueueType::Graphics, "next");
        next.setRoot(stale);
    });
}

TEST_CASE("VU-rojo-buffer-0020 frame data of the slot's last frame is used while the list that keeps its page has not written", "[contract][death]")
{
    // The producing list keeps its page in the slot, and acquiring it again does not mark the page as the new frame's:
    // only its first write does, as a claim would.
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0020", [] {
        PassKit kit;
        const Addr stale = kit.list.uploadFrameData(kBytes);
        kit.list.end();
        const std::array<CommandList, 1> lists{ kit.list };
        kit.device.queue(QueueType::Graphics).submit(lists);
        kit.device.endFrame();
        for (uint32_t frame = 1; frame < DeviceDesc{}.framesInFlight; ++frame)
        {
            kit.device.beginFrame();
            kit.device.endFrame();
        }
        kit.device.beginFrame();
        CommandList keeper = kit.device.acquireCommandList(QueueType::Graphics, "keeper");
        CommandList next = kit.device.acquireCommandList(QueueType::Graphics, "next");
        (void)keeper;
        next.setRoot(stale);
    });
}

TEST_CASE("VU-rojo-buffer-0020 frame data of the slot's last frame is used after the keeping list's first upload took a page of its own", "[contract][death]")
{
    // An upload larger than a standard page does not fit the kept page, so the list leaves it as the frame that last wrote
    // it left it.
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0020", [] {
        PassKit kit;
        const Addr stale = kit.list.uploadFrameData(kBytes);
        kit.list.end();
        const std::array<CommandList, 1> lists{ kit.list };
        kit.device.queue(QueueType::Graphics).submit(lists);
        kit.device.endFrame();
        for (uint32_t frame = 1; frame < DeviceDesc{}.framesInFlight; ++frame)
        {
            kit.device.beginFrame();
            kit.device.endFrame();
        }
        kit.device.beginFrame();
        CommandList keeper = kit.device.acquireCommandList(QueueType::Graphics, "keeper");
        const std::vector<std::byte> large((1u << 20) + 1);
        (void)keeper.uploadFrameData(large);
        keeper.setRoot(stale);
    });
}

TEST_CASE("VU-rojo-buffer-0020 an indirect dispatch reads frame data of an earlier frame", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-buffer-0020", [] {
        PassKit kit;
        const Addr stale = kit.list.uploadFrameData(kBytes);
        kit.list.end();
        const std::array<CommandList, 1> lists{ kit.list };
        kit.device.queue(QueueType::Graphics).submit(lists);
        kit.device.endFrame();
        kit.device.beginFrame();
        CommandList next = kit.device.acquireCommandList(QueueType::Graphics, "next");
        next.setPipeline(kit.compute());
        next.dispatchIndirect(stale);
    });
}

TEST_CASE("VU-rojo-cmd-0023 draw is recorded outside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0023", [] {
        PassKit kit;
        kit.list.draw(3);
    });
}

TEST_CASE("VU-rojo-cmd-0023 draw is recorded with a mesh pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0023", [] {
        PassKit kit;
        test::requireMeshShading(kit.device);
        kit.readyToDraw(true);
        kit.list.draw(3);
    });
}

TEST_CASE("VU-rojo-cmd-0023 draw is recorded with no pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0023", [] {
        PassKit kit;
        kit.beginSimplePass();
        kit.list.draw(3);
    });
}

TEST_CASE("VU-rojo-cmd-0024 draw is recorded before a viewport and scissor are set", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0024", [] {
        PassKit kit;
        kit.beginSimplePass();
        kit.list.setPipeline(kit.graphics(kRgba8));
        kit.list.draw(3);
    });
}

TEST_CASE("VU-rojo-cmd-0025 drawIndexed is recorded before a viewport and scissor are set", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0025", [] {
        PassKit kit;
        kit.beginSimplePass();
        kit.list.setPipeline(kit.graphics(kRgba8));
        kit.list.drawIndexed(kit.buffer(BufferUsage::Index), IndexType::UInt16, 3);
    });
}

TEST_CASE("VU-rojo-cmd-0025 drawIndexed is recorded outside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0025", [] {
        PassKit kit;
        kit.list.drawIndexed(kit.buffer(BufferUsage::Index), IndexType::UInt16, 3);
    });
}

TEST_CASE("VU-rojo-cmd-0026 drawIndexed reads a buffer without the Index usage", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0026", [] {
        PassKit kit;
        kit.readyToDraw();
        kit.list.drawIndexed(kit.buffer(BufferUsage::None), IndexType::UInt16, 3);
    });
}

TEST_CASE("VU-rojo-cmd-0026 drawIndexed reads indices past the end of the buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0026", [] {
        PassKit kit;
        kit.readyToDraw();
        kit.list.drawIndexed(kit.buffer(BufferUsage::Index, 64), IndexType::UInt32, 8, 1, 9);
    });
}

TEST_CASE("VU-rojo-cmd-0027 drawMeshTasks is recorded with a vertex pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0027", [] {
        PassKit kit;
        test::requireMeshShading(kit.device);
        kit.readyToDraw();
        kit.list.drawMeshTasks(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0027 drawMeshTasks is recorded before a viewport and scissor are set", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0027", [] {
        PassKit kit;
        test::requireMeshShading(kit.device);
        kit.beginSimplePass();
        kit.list.setPipeline(kit.graphics(kRgba8, Format::Undefined, 1, PrimitiveClass::Triangle, false, true));
        kit.list.drawMeshTasks(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0028 drawMeshTasks launches more groups than a dimension allows", "[contract][death]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t limit = device.capabilities().limits.maxMeshTaskGroups;
    destroyDevice(device);
    if (limit == 0)
    {
        SKIP(test::kNoMeshShading);
    }
    if (limit == UINT32_MAX)
    {
        SKIP("maxMeshTaskGroups is UINT32_MAX, so no uint32_t group count exceeds it");
    }
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0028", [limit] {
        PassKit kit;
        kit.readyToDraw(true);
        kit.list.drawMeshTasks(0, 1, limit + 1);
    });
}

TEST_CASE("VU-rojo-cmd-0028 drawMeshTasks launches more groups in total than allowed", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0028", [] {
        PassKit kit;
        test::requireMeshShading(kit.device);
        kit.readyToDraw(true);
        const Limits limits = kit.device.capabilities().limits;
        kit.list.drawMeshTasks(limits.maxMeshTaskGroups, limits.maxMeshTaskGroups, 2);
    });
}

TEST_CASE("VU-rojo-cmd-0077 drawMeshTasks is recorded on a device without meshTasks", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0077", [] {
        PassKit kit;
        kit.readyToDraw();
        // As such a device is: its mesh limits are 0 and no mesh pipeline can be bound, so this rule speaks before both.
        Capabilities& capabilities = core::coreOf(kit.device).capabilities();
        capabilities.meshTasks = false;
        capabilities.limits.maxMeshTaskGroups = 0;
        capabilities.limits.maxMeshTaskGroupsTotal = 0;
        kit.list.drawMeshTasks(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0029 dispatch is recorded inside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0029", [] {
        PassKit kit;
        kit.readyToDraw();
        kit.list.dispatch(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0029 dispatch is recorded on a Copy list", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0029", [] {
        PassKit kit(QueueType::Copy);
        kit.list.dispatch(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0030 dispatch is recorded with no compute pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0030", [] {
        PassKit kit;
        kit.list.dispatch(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0030 dispatch is recorded after a render pass unbound the pipeline", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0030", [] {
        PassKit kit;
        kit.list.setPipeline(kit.compute());
        kit.beginSimplePass();
        kit.list.endRenderPass();
        kit.list.dispatch(1, 1, 1);
    });
}

TEST_CASE("VU-rojo-cmd-0031 dispatch launches more groups than a dimension allows", "[contract][death]")
{
    Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    const uint32_t limit = device.capabilities().limits.maxDispatchGroups;
    destroyDevice(device);
    if (limit == UINT32_MAX)
    {
        SKIP("maxDispatchGroups is UINT32_MAX, so no uint32_t group count exceeds it");
    }
    ROJORHI_EXPECT_DEATH("VU-rojo-cmd-0031", [limit] {
        PassKit kit;
        kit.list.setPipeline(kit.compute());
        kit.list.dispatch(1, limit + 1, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0001 drawIndirect is recorded outside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0001", [] {
        PassKit kit;
        kit.list.drawIndirect(kit.device.address(kit.buffer(BufferUsage::IndirectArgs)), 1);
    });
}

TEST_CASE("VU-rojo-indirect-0001 drawIndirect is recorded with a mesh pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0001", [] {
        PassKit kit;
        test::requireMeshShading(kit.device);
        const Addr args = readyIndirect(kit, true);
        kit.list.drawIndirect(args, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0002 drawIndirect is given the null address", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0002", [] {
        PassKit kit;
        kit.readyToDraw();
        kit.list.drawIndirect(Addr{}, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0002 drawIndirect is given an address not 4 bytes aligned", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0002", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.drawIndirect(args + 2, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0002 drawIndirect is given a buffer without IndirectArgs", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0002", [] {
        PassKit kit;
        kit.readyToDraw();
        kit.list.drawIndirect(plainAddress(kit), 1);
    });
}

TEST_CASE("VU-rojo-indirect-0002 drawIndirect reads records past the end of the buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0002", [] {
        PassKit kit;
        kit.readyToDraw();
        // From byte 256 the most records of a 4096-byte buffer pass its end. A lower limit starts them nearer the end.
        const uint32_t count = test::withinIndirectLimit(kit.device, 4096 / 20);
        const uint64_t offset = std::max<uint64_t>(256, 4096 - uint64_t{ count } * sizeof(DrawIndirectArgs) + 4);
        kit.list.drawIndirect(kit.device.address(kit.buffer(BufferUsage::IndirectArgs), offset), count);
    });
}

TEST_CASE("VU-rojo-indirect-0003 drawIndirect is given a maxCount of zero", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0003", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.drawIndirect(args, 0);
    });
}

TEST_CASE("VU-rojo-indirect-0003 drawIndirect is given a maxCount above the limit", "[contract][death]")
{
    // The buffer holds fewer records than the limit plus one, so the count rule must come first.
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0003", [] {
        PassKit kit;
        kit.readyToDraw();
        const Buffer big = kit.buffer(BufferUsage::IndirectArgs, 20ull * test::withinIndirectLimit(kit.device, 70'000));
        kit.list.drawIndirect(kit.device.address(big), kit.device.capabilities().limits.maxDrawIndirectCount + 1);
    });
}

TEST_CASE("VU-rojo-indirect-0004 drawIndirect is given a count address not 4 bytes aligned", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0004", [] {
        PassKit kit;
        test::requireIndirectDrawCount(kit.device);
        const Addr args = readyIndirect(kit);
        kit.list.drawIndirect(args, 1, args + 1026);
    });
}

TEST_CASE("VU-rojo-indirect-0004 drawIndirect is given a count in a buffer without IndirectArgs", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0004", [] {
        PassKit kit;
        test::requireIndirectDrawCount(kit.device);
        const Addr args = readyIndirect(kit);
        kit.list.drawIndirect(args, 1, plainAddress(kit));
    });
}

TEST_CASE("VU-rojo-indirect-0024 drawIndirect is given a count on a device without indirectDrawCount", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0024", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        core::coreOf(kit.device).capabilities().indirectDrawCount = false;
        kit.list.drawIndirect(args, 1, args + 64);
    });
}

TEST_CASE("VU-rojo-indirect-0025 drawIndexedIndirect is given a count on a device without indirectDrawCount", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0025", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        core::coreOf(kit.device).capabilities().indirectDrawCount = false;
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, args, 1, args + 64);
    });
}

TEST_CASE("VU-rojo-indirect-0006 drawIndexedIndirect is recorded outside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0006", [] {
        PassKit kit;
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, kit.device.address(kit.buffer(BufferUsage::IndirectArgs)), 1);
    });
}

TEST_CASE("VU-rojo-indirect-0007 drawIndexedIndirect reads a buffer without the Index usage", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0007", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::None), IndexType::UInt16, args, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0008 drawIndexedIndirect is given the null address", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0008", [] {
        PassKit kit;
        kit.readyToDraw();
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, Addr{}, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0008 drawIndexedIndirect reads records past the end of the buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0008", [] {
        PassKit kit;
        kit.readyToDraw();
        const uint32_t count = test::withinIndirectLimit(kit.device, 4096 / 24);
        const uint64_t offset = std::max<uint64_t>(256, 4096 - uint64_t{ count } * sizeof(DrawIndexedIndirectArgs) + 4);
        const Addr args = kit.device.address(kit.buffer(BufferUsage::IndirectArgs), offset);
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, args, count);
    });
}

TEST_CASE("VU-rojo-indirect-0009 drawIndexedIndirect is given a maxCount of zero", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0009", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, args, 0);
    });
}

TEST_CASE("VU-rojo-indirect-0009 drawIndexedIndirect is given a maxCount above the limit with a small buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0009", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, args, kit.device.capabilities().limits.maxDrawIndirectCount + 1);
    });
}

TEST_CASE("VU-rojo-indirect-0010 drawIndexedIndirect is given a count address not 4 bytes aligned", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0010", [] {
        PassKit kit;
        test::requireIndirectDrawCount(kit.device);
        const Addr args = readyIndirect(kit);
        kit.list.drawIndexedIndirect(kit.buffer(BufferUsage::Index), IndexType::UInt16, args, 1, args + 1026);
    });
}

TEST_CASE("VU-rojo-indirect-0012 drawMeshTasksIndirect is recorded with a vertex pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0012", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.drawMeshTasksIndirect(args, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0014 drawMeshTasksIndirect is given the null address", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0014", [] {
        PassKit kit;
        test::requireMeshTasksIndirect(kit.device);
        kit.readyToDraw(true);
        kit.list.drawMeshTasksIndirect(Addr{}, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0014 drawMeshTasksIndirect is given a buffer without IndirectArgs", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0014", [] {
        PassKit kit;
        test::requireMeshTasksIndirect(kit.device);
        kit.readyToDraw(true);
        kit.list.drawMeshTasksIndirect(plainAddress(kit), 1);
    });
}

TEST_CASE("VU-rojo-indirect-0015 drawMeshTasksIndirect is given a maxCount of zero", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0015", [] {
        PassKit kit;
        test::requireMeshTasksIndirect(kit.device);
        const Addr args = readyIndirect(kit, true);
        kit.list.drawMeshTasksIndirect(args, 0);
    });
}

TEST_CASE("VU-rojo-indirect-0015 drawMeshTasksIndirect is given a maxCount above the limit with a small buffer", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0015", [] {
        PassKit kit;
        test::requireMeshTasksIndirect(kit.device);
        const Addr args = readyIndirect(kit, true);
        kit.list.drawMeshTasksIndirect(args, kit.device.capabilities().limits.maxDrawIndirectCount + 1);
    });
}

TEST_CASE("VU-rojo-indirect-0016 drawMeshTasksIndirect is given a count in a buffer without IndirectArgs", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0016", [] {
        PassKit kit;
        test::requireMeshTasksIndirect(kit.device);
        const Addr args = readyIndirect(kit, true);
        kit.list.drawMeshTasksIndirect(args, 1, plainAddress(kit));
    });
}

TEST_CASE("VU-rojo-indirect-0026 drawMeshTasksIndirect is given a count on a device without indirectDrawCount", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0026", [] {
        PassKit kit;
        test::requireMeshTasksIndirect(kit.device);
        const Addr args = readyIndirect(kit, true);
        core::coreOf(kit.device).capabilities().indirectDrawCount = false;
        kit.list.drawMeshTasksIndirect(args, 1, args + 64);
    });
}

TEST_CASE("VU-rojo-indirect-0018 dispatchIndirect is recorded with no compute pipeline bound", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0018", [] {
        PassKit kit;
        kit.list.dispatchIndirect(kit.device.address(kit.buffer(BufferUsage::IndirectArgs)));
    });
}

TEST_CASE("VU-rojo-indirect-0018 dispatchIndirect is recorded inside a render pass", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0018", [] {
        PassKit kit;
        const Addr args = readyIndirect(kit);
        kit.list.dispatchIndirect(args);
    });
}

TEST_CASE("VU-rojo-indirect-0019 dispatchIndirect is given the null address", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0019", [] {
        PassKit kit;
        kit.list.setPipeline(kit.compute());
        kit.list.dispatchIndirect(Addr{});
    });
}

TEST_CASE("VU-rojo-indirect-0019 dispatchIndirect is given a buffer without IndirectArgs", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0019", [] {
        PassKit kit;
        kit.list.setPipeline(kit.compute());
        kit.list.dispatchIndirect(plainAddress(kit));
    });
}

TEST_CASE("VU-rojo-indirect-0021 drawIndirect is recorded before a viewport and scissor are set", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0021", [] {
        PassKit kit;
        const Addr args = kit.device.address(kit.buffer(BufferUsage::IndirectArgs), 256);
        kit.beginSimplePass();
        kit.list.setPipeline(kit.graphics(kRgba8));
        kit.list.drawIndirect(args, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0022 drawIndexedIndirect is recorded before a viewport and scissor are set", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0022", [] {
        PassKit kit;
        const Addr args = kit.device.address(kit.buffer(BufferUsage::IndirectArgs), 256);
        const Buffer indices = kit.buffer(BufferUsage::Index);
        kit.beginSimplePass();
        kit.list.setPipeline(kit.graphics(kRgba8));
        kit.list.drawIndexedIndirect(indices, IndexType::UInt16, args, 1);
    });
}

TEST_CASE("VU-rojo-indirect-0023 drawMeshTasksIndirect is recorded before a viewport and scissor are set", "[contract][death]")
{
    ROJORHI_EXPECT_DEATH("VU-rojo-indirect-0023", [] {
        PassKit kit;
        test::requireMeshShading(kit.device);
        const Addr args = kit.device.address(kit.buffer(BufferUsage::IndirectArgs), 256);
        kit.beginSimplePass();
        kit.list.setPipeline(kit.graphics(kRgba8, Format::Undefined, 1, PrimitiveClass::Triangle, false, true));
        kit.list.drawMeshTasksIndirect(args, 1);
    });
}
