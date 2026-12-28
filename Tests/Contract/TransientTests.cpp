//----------------------------------------------------------------------------------------------------------------------
/// @file TransientTests.cpp
/// @brief Tests valid creation, attachment ops and barrier reuse of Transient textures across every backend.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace rojoRHI;
using test::PassKit;

namespace {
    Texture makeTransient(Device device, Format format, TextureUsage usage)
    {
        return test::requireCreated(
            device.createTexture(
                TextureDesc{
                    .format = format, .extent = { PassKit::kSize, PassKit::kSize, 1 }, .usage = usage | TextureUsage::Transient, .label = "test.transient" }
            ),
            "transient texture"
        );
    }
} // namespace

TEST_CASE("a Transient D32Float attachment ignores stencilLoad and stencilStore, and D32FloatS8 accepts Clear and DontCare", "[contract]")
{
    PassKit kit;
    const Texture depth = makeTransient(kit.device, Format::D32Float, TextureUsage::DepthStencil);
    const Texture depthStencil = makeTransient(kit.device, Format::D32FloatS8, TextureUsage::DepthStencil);
    test::transition(kit.list, depth, Layout::Undefined, Layout::DepthStencilWrite);
    test::transition(kit.list, depthStencil, Layout::Undefined, Layout::DepthStencilWrite);

    // D32Float has no stencil plane, so stencilLoad Load and stencilStore Store are ignored.
    kit.list.beginRenderPass(
        RenderPassDesc{
            .depth = { .texture = depth, .load = LoadOp::Clear, .store = StoreOp::DontCare, .stencilLoad = LoadOp::Load, .stencilStore = StoreOp::Store },
            .area = { 0, 0, PassKit::kSize, PassKit::kSize },
            .label = "test.transient.d32" }
    );
    kit.list.endRenderPass();

    kit.list.beginRenderPass(
        RenderPassDesc{ .depth = { .texture = depthStencil,
                                   .load = LoadOp::Clear,
                                   .store = StoreOp::DontCare,
                                   .stencilLoad = LoadOp::Clear,
                                   .stencilStore = StoreOp::DontCare },
                        .area = { 0, 0, PassKit::kSize, PassKit::kSize },
                        .label = "test.transient.d32s8.clear" }
    );
    kit.list.endRenderPass();

    test::transition(kit.list, depthStencil, Layout::DepthStencilWrite, Layout::DepthStencilWrite);
    kit.list.beginRenderPass(
        RenderPassDesc{ .depth = { .texture = depthStencil,
                                   .load = LoadOp::DontCare,
                                   .store = StoreOp::DontCare,
                                   .stencilLoad = LoadOp::DontCare,
                                   .stencilStore = StoreOp::DontCare },
                        .area = { 0, 0, PassKit::kSize, PassKit::kSize },
                        .label = "test.transient.d32s8.dontcare" }
    );
    kit.list.endRenderPass();

    kit.finish();
    // PassKit::finish destroys the device and its textures; nothing else owns them.
}

TEST_CASE("a Transient color target is reused across passes with barriers from Undefined and ColorAttachment", "[contract]")
{
    PassKit kit;
    const Texture color = makeTransient(kit.device, Format::RGBA8Unorm, TextureUsage::RenderTarget);
    test::transition(kit.list, color, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> clearPass{ ColorAttachment{ .texture = color, .load = LoadOp::Clear, .store = StoreOp::DontCare } };
    const std::array<ColorAttachment, 1> dontCarePass{ ColorAttachment{ .texture = color, .load = LoadOp::DontCare, .store = StoreOp::DontCare } };
    kit.list.beginRenderPass(test::fullPass(clearPass));
    kit.list.endRenderPass();

    test::transition(kit.list, color, Layout::Undefined, Layout::ColorAttachment);
    kit.list.beginRenderPass(test::fullPass(dontCarePass));
    kit.list.endRenderPass();

    test::transition(kit.list, color, Layout::ColorAttachment, Layout::ColorAttachment);
    kit.list.beginRenderPass(test::fullPass(clearPass));
    kit.list.endRenderPass();

    if (kit.device.capabilities().colorAttachmentRead)
    {
        const Texture readable = makeTransient(kit.device, Format::RGBA8Unorm, TextureUsage::RenderTarget | TextureUsage::AttachmentRead);
        test::transition(kit.list, readable, Layout::Undefined, Layout::AttachmentRead);
        const std::array<ColorAttachment, 1> readPass{ ColorAttachment{
            .texture = readable, .load = LoadOp::Clear, .store = StoreOp::DontCare, .readInPass = true } };
        kit.list.beginRenderPass(test::fullPass(readPass));
        kit.list.endRenderPass();

        test::transition(kit.list, readable, Layout::AttachmentRead, Layout::AttachmentRead);
        kit.list.beginRenderPass(test::fullPass(readPass));
        kit.list.endRenderPass();
    }

    kit.finish();
}
