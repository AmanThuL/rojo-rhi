#include "Common/Overlay.h"

#include <rojoRHI/ImGuiAdapter.h>

#include <imgui.h>
#include <imgui_impl_glfw.h>

#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <utility>

namespace example {
    namespace {
        const char* queueName(rojoRHI::QueueType queue)
        {
            switch (queue)
            {
            case rojoRHI::QueueType::Graphics: return "Graphics";
            case rojoRHI::QueueType::Compute: return "Compute";
            case rojoRHI::QueueType::Copy: return "Copy";
            }
            return "";
        }

        rojoRHI::Counters diffCounters(const rojoRHI::Counters& current, const rojoRHI::Counters& previous)
        {
            return { .nativeRecordCalls = current.nativeRecordCalls - previous.nativeRecordCalls,
                     .nativeSubmitCalls = current.nativeSubmitCalls - previous.nativeSubmitCalls,
                     .frameDataUploads = current.frameDataUploads - previous.frameDataUploads,
                     .frameArenaBytes = current.frameArenaBytes - previous.frameArenaBytes,
                     .descriptorWrites = current.descriptorWrites - previous.descriptorWrites,
                     .bufferBarriers = current.bufferBarriers - previous.bufferBarriers,
                     .textureBarriers = current.textureBarriers - previous.textureBarriers,
                     .nativeBarriers = current.nativeBarriers - previous.nativeBarriers,
                     .pipelinesCreated = current.pipelinesCreated - previous.pipelinesCreated,
                     .encodersOpened = current.encodersOpened - previous.encodersOpened };
        }
    } // namespace

    Overlay::Overlay(Window& window, rojoRHI::Device device, rojoRHI::Format colorFormat) : m_device(device)
    {
        IMGUI_CHECKVERSION();
        m_context = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;

        if (!ImGui_ImplGlfw_InitForOther(window.handle(), true))
        {
            std::fprintf(stderr, "ImGui_ImplGlfw_InitForOther failed\n");
            std::exit(EXIT_FAILURE);
        }

        if (const rojoRHI::Result<void> result = rojoRHI::imgui::init({ .device = device, .colorFormat = colorFormat, .label = "overlay" }); !result)
        {
            std::fprintf(stderr, "rojoRHI::imgui::init failed: %s\n", result.error().message.c_str());
            std::exit(EXIT_FAILURE);
        }
    }

    void Overlay::setRows(std::string title, std::vector<Row> rows)
    {
        m_rowsTitle = std::move(title);
        m_rows = std::move(rows);
    }

    void Overlay::shutdown()
    {
        if (m_context == nullptr)
        {
            return;
        }
        rojoRHI::imgui::shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext(m_context);
        m_context = nullptr;
    }

    void Overlay::newFrame(rojoRHI::Extent2D extent)
    {
        rojoRHI::imgui::newFrame();
        ImGui_ImplGlfw_NewFrame();
        // Pin ImGui's display size to the extent `draw` will render at: ImGui_ImplGlfw_NewFrame reads the window
        // size after the example's resize check, so a resize in between could otherwise produce scissors outside
        // the overlay render pass area.
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_Once);
        if (ImGui::Begin("GPU", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            if (m_timingsFrame > 0)
            {
                ImGui::Text("Scopes of frame %" PRIu64, m_timingsFrame);
            }
            else
            {
                ImGui::TextUnformatted("Scopes of frame -");
            }

            constexpr ImGuiTableFlags kTableFlags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;
            if (ImGui::BeginTable("scopes", 3, kTableFlags))
            {
                ImGui::TableSetupColumn("Scope");
                ImGui::TableSetupColumn("Queue");
                ImGui::TableSetupColumn("ms");
                ImGui::TableHeadersRow();

                for (const Scope& scope : m_scopes)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    const float indent = float(scope.depth) * 12.0f;
                    if (indent > 0.0f)
                    {
                        ImGui::Indent(indent);
                    }
                    ImGui::TextUnformatted(scope.label.c_str(), scope.label.c_str() + scope.label.size());
                    if (indent > 0.0f)
                    {
                        ImGui::Unindent(indent);
                    }
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(queueName(scope.queue));
                    ImGui::TableSetColumnIndex(2);
                    if (scope.gpuBeginMilliseconds == 0.0 && scope.gpuMilliseconds == 0.0)
                    {
                        ImGui::TextUnformatted("-");
                    }
                    else
                    {
                        ImGui::Text("%.3f", scope.gpuMilliseconds);
                    }
                }
                ImGui::EndTable();
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Counters (last frame recorded)");

            if (ImGui::BeginTable("counters", 2, kTableFlags))
            {
                ImGui::TableSetupColumn("Counter");
                ImGui::TableSetupColumn("Per frame");
                ImGui::TableHeadersRow();

                struct Row
                {
                    const char* name;
                    uint64_t value;
                };
                const std::array rows{
                    Row{ "nativeRecordCalls", m_deltaCounters.nativeRecordCalls }, Row{ "nativeSubmitCalls", m_deltaCounters.nativeSubmitCalls },
                    Row{ "descriptorWrites", m_deltaCounters.descriptorWrites },   Row{ "bufferBarriers", m_deltaCounters.bufferBarriers },
                    Row{ "textureBarriers", m_deltaCounters.textureBarriers },     Row{ "nativeBarriers", m_deltaCounters.nativeBarriers },
                    Row{ "frameDataUploads", m_deltaCounters.frameDataUploads },   Row{ "frameArenaBytes", m_deltaCounters.frameArenaBytes },
                    Row{ "encodersOpened", m_deltaCounters.encodersOpened },       Row{ "pipelinesCreated", m_deltaCounters.pipelinesCreated }
                };
                for (const Row& row : rows)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(row.name);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%" PRIu64, row.value);
                }
                ImGui::EndTable();
            }

            if (!m_rows.empty())
            {
                ImGui::Separator();
                ImGui::TextUnformatted(m_rowsTitle.c_str());
                if (ImGui::BeginTable("rows", 2, kTableFlags))
                {
                    for (const Row& row : m_rows)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(row.name.c_str());
                        ImGui::TableSetColumnIndex(1);
                        ImGui::Text("%" PRIu64, row.value);
                    }
                    ImGui::EndTable();
                }
            }
        }
        ImGui::End();

        ImGui::Render();
    }

    void Overlay::capture()
    {
        // The timings belong to the frame beginFrame waited for, so reading them never stalls; labels are copied
        // because the returned views are invalidated by the next beginFrame.
        m_scopes.clear();
        m_timingsFrame = 0;
        const std::span<const rojoRHI::ScopeTiming> timings = m_device.scopeTimings();
        if (!timings.empty())
        {
            m_timingsFrame = timings.front().frame;
            m_scopes.reserve(timings.size());
            for (const rojoRHI::ScopeTiming& timing : timings)
            {
                m_scopes.push_back(
                    Scope{ .label = std::string(timing.label),
                           .queue = timing.queue,
                           .depth = timing.depth,
                           .gpuMilliseconds = timing.gpuMilliseconds,
                           .gpuBeginMilliseconds = timing.gpuBeginMilliseconds }
                );
            }
        }

        // The counter delta covers work submitted since the previous capture (the last frame recorded), not the
        // retired frame whose timings were snapshotted above.
        const rojoRHI::Counters current = m_device.counters();
        if (m_hasCounters)
        {
            m_deltaCounters = diffCounters(current, m_previousCounters);
        }
        m_previousCounters = current;
        m_hasCounters = true;
    }

    void Overlay::prepare(rojoRHI::CommandList& list)
    {
        rojoRHI::imgui::prepare(list, ImGui::GetDrawData());
    }

    void Overlay::draw(rojoRHI::CommandList& list, rojoRHI::Texture image, rojoRHI::Extent2D extent)
    {
        // Order the overlay's blended writes after the example's last pass on `image`.
        const std::array toOverlay{ rojoRHI::TextureBarrier{ .texture = image,
                                                             .srcStage = rojoRHI::Stage::ColorAttachment,
                                                             .srcAccess = rojoRHI::Access::ColorAttachmentWrite,
                                                             .dstStage = rojoRHI::Stage::ColorAttachment,
                                                             .dstAccess = rojoRHI::Access::ColorAttachmentRead | rojoRHI::Access::ColorAttachmentWrite,
                                                             .oldLayout = rojoRHI::Layout::ColorAttachment,
                                                             .newLayout = rojoRHI::Layout::ColorAttachment } };
        list.barrier({}, {}, toOverlay);

        const std::array attachments{ rojoRHI::ColorAttachment{ .texture = image, .load = rojoRHI::LoadOp::Load, .store = rojoRHI::StoreOp::Store } };
        list.beginRenderPass({ .colors = attachments, .area = { 0, 0, extent.width, extent.height }, .label = "overlay" });
        rojoRHI::imgui::render(list, ImGui::GetDrawData());
        list.endRenderPass();
    }
} // namespace example
