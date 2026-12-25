//----------------------------------------------------------------------------------------------------------------------
/// @file PassKit.h
/// @brief Declares the helper that builds a device, a recording list, attachment textures and pipelines for the render pass tests.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <string_view>

namespace rojoRHI::test {
    // The library of the standard entries loads when the first pipeline needs it, so a kit that only copies or clears never
    // loads one. It has no destructor, so a death test can abort at any point and an unfinished kit fails at case end.
    class PassKit
    {
      public:
        static constexpr uint32_t kSize = 64;

        // `validation` selects `DeviceDesc::validation`, which a Release build refuses, so only Debug-only tests pass true.
        explicit PassKit(
            QueueType type = QueueType::Graphics,
            bool validation = false,
            bool scopeTimings = false,
            bool debugMarkers = false,
            std::source_location made = std::source_location::current()
        );

        void acquireList();

        // A Graphics kit that does not validate first records the barrier that moves it to `ColorAttachment`, which a pass
        // needs and the case does not record. A validating kit leaves that move to the case, which records or omits it.
        Texture target(Format format = Format::RGBA8Unorm, uint32_t samples = 1, uint32_t mips = 1, uint32_t layers = 1);

        // A Graphics kit that does not validate first records the barrier that moves it to `DepthStencilWrite`. A validating
        // kit leaves that move to the case.
        Texture depthTarget(Format format = Format::D32Float, uint32_t samples = 1);

        Pipeline graphics(
            std::span<const Format> colors,
            Format depth = Format::Undefined,
            uint32_t samples = 1,
            PrimitiveClass primitive = PrimitiveClass::Triangle,
            bool depthBias = false,
            bool mesh = false
        );

        Pipeline graphicsWith(std::span<const ColorTarget> targets, Format depth, const DepthStencilState& depthStencil, uint32_t samples = 1);

        Pipeline compute();

        // A validating kit moves a fresh target to `ColorAttachment`. A kit that moves targets reuses one per list and
        // orders each pass after the previous pass's writes.
        void beginSimplePass();

        Buffer buffer(BufferUsage usage, uint64_t size = 4096, Memory memory = Memory::Gpu);
        Buffer initializedBuffer(BufferUsage usage, std::span<const std::byte> initial);

        Texture texture(Format format = Format::RGBA8Unorm, TextureUsage usage = TextureUsage::Sampled, uint32_t mips = 1, uint32_t layers = 1);

        void readyToDraw(bool mesh = false);

        // Each of the compute and copy queues signals a fence value from a submission with no lists, which a graphics
        // submission with no lists then waits on, as VU-rojo-device-0006 requires of a frame. Each signal waits on the value
        // before it, which another queue signalled (VU-rojo-queue-0009).
        void joinQueues();

        // Submits the list, joins the queues, ends the frame and destroys the device through `destroyDevice()`.
        // Destroy the kit's device only through `finish()` or `destroyDevice()`, which is how the registry knows it is gone.
        void finish();

        // Destroys the kit's device and removes the kit from the live-kit registry. Destroy the kit's device only through
        // `finish()` or `destroyDevice()`, which is how the registry knows it is gone.
        void destroyDevice();

        Device device;
        ShaderLibrary library; // The standard library; null until the first pipeline is created, then kept for the kit's life.
        CommandList list;
        QueueType type;

      private:
        ShaderLibrary ensureLibrary();

        bool m_moveTargets;     // `target` and `depthTarget` move what they create out of `Undefined`; false on a validating kit.
        Texture m_simpleTarget; // This holds the current list's reusable color attachment after its first simple pass.
        Fence m_join;           // The fence `joinQueues` signals and waits on; null until its first call.
        uint64_t m_joined = 0;
        uint64_t m_id = 0;
    };

    std::size_t liveKitDevices();

    // Reports every kit whose device is still alive to standard error and aborts; does nothing when the registry is empty.
    void abortOnLiveKitDevices();

    // Reports every kit whose device is still alive to standard error without aborting, for a case that already failed.
    void reportLiveKitDevices();

    // Clears the live-kit registry without destroying any device, for a case that already failed.
    void forgetLiveKitDevices();

    uint32_t smallestMultisampledCount(Device device, Format format, uint32_t compatibleCounts = ~0u, bool requireResolve = false);
    uint32_t requireDeathTestMultisampledCount(Format format, std::string_view formatNames, uint32_t compatibleCounts = ~0u, bool requireResolve = false);

    RenderPassDesc fullPass(std::span<const ColorAttachment> colors);

    // Chapter 09's table, read by layout.
    Access accessesOf(Layout layout);

    // Every stage on both sides, the write accesses `oldLayout` permits as the source and every access `newLayout` permits
    // as the destination, as a caller ordering any use before it and any use after it would. A discard from `Undefined`
    // names no source access, as VU-rojo-sync-0016 requires.
    void transition(CommandList list, Texture texture, Layout oldLayout, Layout newLayout, const SubresourceRange& range = {});

    // Moves a texture nothing has used out of `Undefined`. It names no source stage, so it orders no earlier work and adds
    // nothing to the barrier Metal 4 holds pending for the list, which the Metal 4 cases read.
    void moveNewTexture(CommandList list, Texture texture, Layout newLayout);
} // namespace rojoRHI::test
