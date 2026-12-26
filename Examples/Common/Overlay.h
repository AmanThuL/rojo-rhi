#pragma once

#include "Common/Example.h"

#include <rojoRHI/RHI.h>

#include <cstdint>
#include <string>
#include <vector>

struct ImGuiContext;

namespace example {
    // The overlay's platform half, which each window's file implements: Example.cpp over GLFW, Android/AndroidWindow.cpp over
    // a NativeActivity. It makes a Dear ImGui context for `window` with its platform backend, before rojoRHI::imgui::init, and
    // destroys both after that adapter's shutdown.
    ImGuiContext* createOverlayContext(Window& window);
    void newOverlayPlatformFrame();
    void destroyOverlayContext(ImGuiContext* context);

    // An ImGui window showing the last retired frame's GPU scope timings and the last recorded frame's counters.
    class Overlay
    {
      public:
        Overlay(Window& window, rojoRHI::Device device, rojoRHI::Format colorFormat);

        Overlay(const Overlay&) = delete;
        Overlay& operator=(const Overlay&) = delete;

        // One line of the example's own table, drawn under the counters.
        struct Row
        {
            std::string name;
            uint64_t value = 0;
        };

        // Sets the table the next `newFrame` draws under `title`; an empty `rows` draws none.
        void setRows(std::string title, std::vector<Row> rows);

        // Call before destroyDevice, outside a frame.
        void shutdown();

        // Call before Device::beginFrame with the extent `draw` will use this frame, to build the overlay window from the last capture.
        void newFrame(rojoRHI::Extent2D extent);

        // Call right after Device::beginFrame to snapshot scope timings and counter deltas for the next newFrame.
        void capture();

        // Call outside a render pass before the example's own passes to process ImGui texture requests.
        void prepare(rojoRHI::CommandList& list);

        // Draws the overlay onto `image`, which must be in Layout::ColorAttachment, leaving it in Layout::ColorAttachment.
        void draw(rojoRHI::CommandList& list, rojoRHI::Texture image, rojoRHI::Extent2D extent);

      private:
        struct Scope
        {
            std::string label;
            rojoRHI::QueueType queue = rojoRHI::QueueType::Graphics;
            uint32_t depth = 0;
            double gpuMilliseconds = 0.0;
            double gpuBeginMilliseconds = 0.0;
        };

        rojoRHI::Device m_device;
        ImGuiContext* m_context = nullptr;
        uint64_t m_timingsFrame = 0;
        std::vector<Scope> m_scopes;
        rojoRHI::Counters m_previousCounters;
        rojoRHI::Counters m_deltaCounters;
        bool m_hasCounters = false;
        std::string m_rowsTitle;
        std::vector<Row> m_rows;
    };
} // namespace example
