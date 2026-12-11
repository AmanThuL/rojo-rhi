//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanPresentCostTests.cpp
/// @brief Measures Vulkan presentation and stresses it with an unpatched Win32 window.
//----------------------------------------------------------------------------------------------------------------------

#if defined(_WIN32)

#include <rojoRHI/RHI.h>

#include "VulkanDevice.h"
#include "VulkanPresentation.h"

#include <catch2/catch_test_macros.hpp>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace rojoRHI;
using namespace std::chrono_literals;

namespace {
    using Clock = std::chrono::steady_clock;
    using Nanoseconds = std::chrono::nanoseconds;
    using SwapchainStatus = vulkan::SwapchainStatus;

    constexpr Extent2D kWindowExtent{ 1280, 720 };
    constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
    constexpr wchar_t kWindowClass[] = L"RojoRHIVulkanPresentCost";
    constexpr uint64_t kOneSecondNs = 1'000'000'000;

    LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        // The case keeps the HWND alive until the swapchain and device have drained.
        if (message == WM_CLOSE)
        {
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    RECT windowRect(Extent2D extent)
    {
        RECT rect{ 0, 0, static_cast<LONG>(extent.width), static_cast<LONG>(extent.height) };
        if (AdjustWindowRectEx(&rect, kWindowStyle, FALSE, 0) == 0)
        {
            return {};
        }
        return rect;
    }

    struct TestWindow
    {
        TestWindow()
        {
            WNDCLASSW windowClass{};
            windowClass.lpfnWndProc = windowProcedure;
            windowClass.hInstance = instance;
            windowClass.lpszClassName = kWindowClass;
            registered = RegisterClassW(&windowClass) != 0;
            if (!registered)
            {
                error = GetLastError();
                return;
            }
            const RECT rect = windowRect(kWindowExtent);
            if (rect.right == rect.left)
            {
                error = GetLastError();
                return;
            }
            handle = CreateWindowExW(
                0,
                kWindowClass,
                L"RojoRHI Vulkan presentation test",
                kWindowStyle | WS_VISIBLE,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                rect.right - rect.left,
                rect.bottom - rect.top,
                nullptr,
                nullptr,
                instance,
                nullptr
            );
            if (handle == nullptr)
            {
                error = GetLastError();
            }
        }

        ~TestWindow()
        {
            if (handle != nullptr)
            {
                DestroyWindow(handle);
            }
            if (registered)
            {
                UnregisterClassW(kWindowClass, instance);
            }
        }

        TestWindow(const TestWindow&) = delete;
        TestWindow& operator=(const TestWindow&) = delete;

        const HINSTANCE instance = GetModuleHandleW(nullptr);
        HWND handle = nullptr;
        DWORD error = 0;
        bool registered = false;
    };

    void pumpMessages()
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0)
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    Extent2D clientExtent(HWND window)
    {
        RECT rect{};
        if (IsIconic(window) != 0 || GetClientRect(window, &rect) == 0 || rect.right <= rect.left || rect.bottom <= rect.top)
        {
            return {};
        }
        return { static_cast<uint32_t>(rect.right - rect.left), static_cast<uint32_t>(rect.bottom - rect.top) };
    }

    template<typename T> T requireCreated(const Result<T>& created)
    {
        INFO((created ? "ok" : created.error().message));
        REQUIRE(created.has_value());
        return *created;
    }

    struct TestDevice
    {
        TestDevice()
        {
            DeviceDesc desc{ .pipelineCacheData = false };
#ifndef NDEBUG
            desc.validation = true;
#endif
            const Result<Device> created = createDevice(desc);
            if (!created && created.error().category == ErrorCategory::Unsupported)
            {
                SKIP("Vulkan device unavailable: " << created.error().message);
            }
            device = requireCreated(created);
        }

        ~TestDevice()
        {
            destroy();
        }

        void destroy()
        {
            if (std::exchange(alive, false))
            {
                destroyDevice(device);
            }
        }

        TestDevice(const TestDevice&) = delete;
        TestDevice& operator=(const TestDevice&) = delete;

        Device device;
        bool alive = true;
    };

    Result<Swapchain> createSwapchain(Device device, HWND window, PresentMode mode)
    {
        return device.createSwapchain({ .nativeSurface = window, .mode = mode, .label = "test.vulkan.presentCost" });
    }

    // A transient null acquire can be retried. Out-of-date or missing images need a resize outside the frame.
    bool resizeIfNeeded(Swapchain swapchain, Extent2D extent, bool restored)
    {
        const SwapchainImpl& state = SwapchainImpl::of(swapchain);
        if (extent.width == 0 || state.status == SwapchainStatus::SurfaceLost)
        {
            return false;
        }
        if (restored || extent.width != state.core.extent.width || extent.height != state.core.extent.height ||
            (!state.pendingResize && (state.status == SwapchainStatus::OutOfDate || state.core.images.empty())))
        {
            swapchain.resize(extent);
            return true;
        }
        return false;
    }

    void submitClear(Device device, Queue graphics, Texture image, Extent2D extent)
    {
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.vulkan.presentClear");
        const TextureBarrier begin{ .texture = image,
                                    .dstStage = Stage::ColorAttachment,
                                    .dstAccess = Access::ColorAttachmentWrite,
                                    .oldLayout = Layout::Undefined,
                                    .newLayout = Layout::ColorAttachment };
        list.barrier({}, {}, { &begin, 1 });
        const ColorAttachment color{ .texture = image, .load = LoadOp::Clear, .clear = { 0.25f, 0.5f, 0.75f, 1.0f } };
        list.beginRenderPass({ .colors = { &color, 1 }, .area = { 0, 0, extent.width, extent.height } });
        list.endRenderPass();
        const TextureBarrier end{ .texture = image,
                                  .srcStage = Stage::ColorAttachment,
                                  .srcAccess = Access::ColorAttachmentWrite,
                                  .oldLayout = Layout::ColorAttachment,
                                  .newLayout = Layout::Present };
        list.barrier({}, {}, { &end, 1 });
        list.end();
        graphics.submit({ &list, 1 });
    }

    LONGLONG counter()
    {
        LARGE_INTEGER ticks{};
        QueryPerformanceCounter(&ticks);
        return ticks.QuadPart;
    }

    void printCost(const char* name, std::span<LONGLONG> samples, double nsPerTick)
    {
        std::ranges::sort(samples);
        const double middle =
            samples.empty() ? 0.0 : (static_cast<double>(samples[(samples.size() - 1) / 2]) + static_cast<double>(samples[samples.size() / 2])) / 2.0;
        const auto percentile = [&](size_t percent) {
            return samples.empty() ? 0.0 : static_cast<double>(samples[(samples.size() * percent + 99) / 100 - 1]) * nsPerTick;
        };
        std::printf(
            "presentcost: %s n=%zu median_ns=%.3f p90_ns=%.3f p99_ns=%.3f min_ns=%.3f\n",
            name,
            samples.size(),
            middle * nsPerTick,
            percentile(90),
            percentile(99),
            samples.empty() ? 0.0 : static_cast<double>(samples.front()) * nsPerTick
        );
    }

    struct PresentWaitResults
    {
        void record(VkResult result, LONGLONG ticks, std::vector<LONGLONG>& samples)
        {
            if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
            {
                samples.push_back(ticks);
            }
            else if (result == VK_TIMEOUT)
            {
                ++timeouts;
            }
            else
            {
                ++otherResults;
            }
        }

        size_t timeouts = 0;
        size_t otherResults = 0;
    };

    void measurePresent(PresentMode mode, const char* name, size_t warmupFrames, size_t measuredFrames, bool measureWait)
    {
        const TestWindow window;
        INFO("creating the presentation test window, Win32 error " << window.error);
        REQUIRE(window.handle != nullptr);
        pumpMessages();
        TestDevice test;
        const Result<Swapchain> created = createSwapchain(test.device, window.handle, mode);
        if (!created && created.error().category == ErrorCategory::Unsupported)
        {
            SKIP(name << ": " << created.error().message);
        }
        Swapchain swapchain = requireCreated(created);
        const SwapchainImpl& state = SwapchainImpl::of(swapchain);
        const DeviceImpl& native = DeviceImpl::of(test.device);
        Queue graphics = test.device.queue(QueueType::Graphics);

        LARGE_INTEGER frequency{};
        REQUIRE(QueryPerformanceFrequency(&frequency) != 0);
        REQUIRE(frequency.QuadPart > 0);
        const double nsPerTick = 1.0e9 / static_cast<double>(frequency.QuadPart);
        std::vector<LONGLONG> samples;
        samples.reserve(measuredFrames);
        size_t nullAcquires = 0;
        size_t outOfDate = 0;
        size_t minimized = 0;
        PresentWaitResults waitResults;
        size_t unissuedWaits = 0;
        bool wasMinimized = false;
        for (size_t frame = 0; frame < warmupFrames + measuredFrames && state.status != SwapchainStatus::SurfaceLost; ++frame)
        {
            pumpMessages();
            const Extent2D extent = clientExtent(window.handle);
            if (extent.width == 0)
            {
                ++minimized;
                wasMinimized = true;
                continue;
            }
            resizeIfNeeded(swapchain, extent, std::exchange(wasMinimized, false));
            test.device.beginFrame();
            const Texture image = swapchain.acquire();
            if (image.bits == 0)
            {
                ++nullAcquires;
            }
            else
            {
                submitClear(test.device, graphics, image, state.core.extent);
                if (frame < warmupFrames)
                {
                    graphics.present(swapchain);
                }
                else if (measureWait)
                {
                    VkPresentWait2InfoKHR wait{ VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR };
                    wait.timeout = kOneSecondNs;
                    const uint64_t previousId = state.current.lastPresentId;
                    graphics.present(swapchain);
                    const LONGLONG before = counter();
                    wait.presentId = state.current.lastPresentId;
                    // A rejected present queues retirement work, but its ID is invalid for a native present wait.
                    if (wait.presentId > previousId)
                    {
                        const VkResult result = native.vkd.vkWaitForPresent2KHR(native.device, state.current.handle, &wait);
                        const LONGLONG after = counter();
                        waitResults.record(result, after - before, samples);
                    }
                    else
                    {
                        ++unissuedWaits;
                    }
                }
                else
                {
                    const LONGLONG before = counter();
                    graphics.present(swapchain);
                    const LONGLONG after = counter();
                    samples.push_back(after - before);
                }
            }
            outOfDate += state.status == SwapchainStatus::OutOfDate;
            test.device.endFrame();
        }
        const bool surfaceLost = state.status == SwapchainStatus::SurfaceLost;
        test.device.destroy(swapchain);
        test.destroy();

        printCost(name, samples, nsPerTick);
        std::printf("presentcost_frames: %s null_acquires=%zu out_of_date=%zu minimized=%zu\n", name, nullAcquires, outOfDate, minimized);
        if (measureWait)
        {
            std::printf(
                "presentcost_waits: %s timeouts=%zu other_results=%zu unissued_waits=%zu\n", name, waitResults.timeouts, waitResults.otherResults, unissuedWaits
            );
        }
        CHECK_FALSE(surfaceLost);
        REQUIRE_FALSE(samples.empty());
    }

    struct PresentTimeline
    {
        LONGLONG entry;
        LONGLONG returned;
        LONGLONG progressObserved;
        LONGLONG fenceObserved;
        LONGLONG presentObserved;
    };

    std::optional<PresentTimeline> pollPresentTimeline(
        const DeviceImpl& native,
        const vulkan::SwapchainGeneration& generation,
        VkSemaphore progress,
        uint64_t progressValue,
        LONGLONG entry,
        LONGLONG returned,
        LONGLONG ticksPerSecond
    )
    {
        const VkFence presentFence = generation.presents.back().fence;
        VkPresentWait2InfoKHR wait{ VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR };
        wait.presentId = generation.lastPresentId;
        wait.timeout = 0;
        const LONGLONG deadline = returned + ticksPerSecond;
        // Each sample is the first host observation after present returned.
        std::optional<LONGLONG> observedProgress;
        std::optional<LONGLONG> fence;
        std::optional<LONGLONG> presented;
        while ((!observedProgress || !fence || !presented) && counter() < deadline)
        {
            if (!observedProgress)
            {
                uint64_t completed = 0;
                if (native.vkd.vkGetSemaphoreCounterValue(native.device, progress, &completed) == VK_SUCCESS && completed >= progressValue)
                {
                    observedProgress = counter();
                }
            }
            if (!fence && native.vkd.vkGetFenceStatus(native.device, presentFence) == VK_SUCCESS)
            {
                fence = counter();
            }
            if (!presented)
            {
                const VkResult result = native.vkd.vkWaitForPresent2KHR(native.device, generation.handle, &wait);
                if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
                {
                    presented = counter();
                }
            }
        }
        if (observedProgress && fence && presented && std::max({ *observedProgress, *fence, *presented }) <= deadline)
        {
            return PresentTimeline{ entry, returned, *observedProgress, *fence, *presented };
        }
        return std::nullopt;
    }

    void printPresentTimeline(const char* mode, std::span<const PresentTimeline> samples, double nsPerTick)
    {
        struct Interval
        {
            const char* name;
            LONGLONG PresentTimeline::* first;
            LONGLONG PresentTimeline::* last;
        };
        constexpr Interval intervals[] = {
            { "entry_to_return", &PresentTimeline::entry, &PresentTimeline::returned },
            { "entry_to_progress_observed", &PresentTimeline::entry, &PresentTimeline::progressObserved },
            { "entry_to_fence_observed", &PresentTimeline::entry, &PresentTimeline::fenceObserved },
            { "entry_to_present_observed", &PresentTimeline::entry, &PresentTimeline::presentObserved },
            { "return_to_progress_observed", &PresentTimeline::returned, &PresentTimeline::progressObserved },
            { "progress_observed_to_fence_observed", &PresentTimeline::progressObserved, &PresentTimeline::fenceObserved },
            { "fence_observed_to_present_observed", &PresentTimeline::fenceObserved, &PresentTimeline::presentObserved },
            { "progress_observed_to_present_observed", &PresentTimeline::progressObserved, &PresentTimeline::presentObserved },
        };
        std::vector<LONGLONG> ticks(samples.size());
        for (const auto& [name, first, last] : intervals)
        {
            std::ranges::transform(samples, ticks.begin(), [&](const PresentTimeline& sample) { return sample.*last - sample.*first; });
            std::ranges::sort(ticks);
            const double middle =
                ticks.empty() ? 0.0 : (static_cast<double>(ticks[(ticks.size() - 1) / 2]) + static_cast<double>(ticks[ticks.size() / 2])) / 2.0;
            const auto percentile = [&](size_t percent) {
                return ticks.empty() ? 0.0 : static_cast<double>(ticks[(ticks.size() * percent + 99) / 100 - 1]) * nsPerTick;
            };
            std::printf(
                "presentlat: %s %s n=%zu median_ns=%.3f p90_ns=%.3f p99_ns=%.3f min_ns=%.3f max_ns=%.3f "
                "observation=first_host_observation_after_present_return\n",
                mode,
                name,
                ticks.size(),
                middle * nsPerTick,
                percentile(90),
                percentile(99),
                ticks.empty() ? 0.0 : static_cast<double>(ticks.front()) * nsPerTick,
                ticks.empty() ? 0.0 : static_cast<double>(ticks.back()) * nsPerTick
            );
        }
    }

    void measurePresentTimeline(PresentMode mode, const char* name)
    {
        constexpr size_t kWarmupFrames = 200;
        constexpr size_t kMeasuredFrames = 500;
        const TestWindow window;
        INFO("creating the presentation test window, Win32 error " << window.error);
        REQUIRE(window.handle != nullptr);
        pumpMessages();
        TestDevice test;
        const Result<Swapchain> created = createSwapchain(test.device, window.handle, mode);
        if (!created && created.error().category == ErrorCategory::Unsupported)
        {
            SKIP(name << ": " << created.error().message);
        }
        Swapchain swapchain = requireCreated(created);
        const SwapchainImpl& state = SwapchainImpl::of(swapchain);
        const DeviceImpl& native = DeviceImpl::of(test.device);
        Queue graphics = test.device.queue(QueueType::Graphics);
        const vulkan::QueueProgress& progress = QueueImpl::of(graphics).progress;

        LARGE_INTEGER frequency{};
        REQUIRE(QueryPerformanceFrequency(&frequency) != 0);
        REQUIRE(frequency.QuadPart > 0);
        const double nsPerTick = 1.0e9 / static_cast<double>(frequency.QuadPart);
        std::vector<PresentTimeline> samples;
        samples.reserve(kMeasuredFrames);
        size_t progressObservedAfterFence = 0;
        size_t presentObservedBeforeFence = 0;
        size_t timeouts = 0;
        size_t rejected = 0;
        size_t staleProgress = 0;
        bool wasMinimized = false;
        for (size_t frame = 0; frame < kWarmupFrames + kMeasuredFrames && state.status != SwapchainStatus::SurfaceLost; ++frame)
        {
            pumpMessages();
            const Extent2D extent = clientExtent(window.handle);
            if (extent.width == 0)
            {
                wasMinimized = true;
                continue;
            }
            resizeIfNeeded(swapchain, extent, std::exchange(wasMinimized, false));
            test.device.beginFrame();
            const uint64_t previousProgress = progress.value.load(std::memory_order_relaxed);
            const Texture image = swapchain.acquire();
            if (image.bits != 0)
            {
                submitClear(test.device, graphics, image, state.core.extent);
                if (frame < kWarmupFrames)
                {
                    graphics.present(swapchain);
                }
                else
                {
                    // The clear consumes this frame's sole acquire and signals progress before present's separate batch.
                    const uint64_t progressValue = progress.value.load(std::memory_order_relaxed);
                    const uint64_t previousId = state.current.lastPresentId;
                    const LONGLONG entry = counter();
                    graphics.present(swapchain);
                    const LONGLONG returned = counter();
                    const bool progressAdvanced = progressValue > previousProgress;
                    staleProgress += !progressAdvanced;
                    if (state.current.lastPresentId <= previousId)
                    {
                        ++rejected;
                    }
                    else if (progressAdvanced)
                    {
                        const auto timeline =
                            pollPresentTimeline(native, state.current, progress.semaphore, progressValue, entry, returned, frequency.QuadPart);
                        if (timeline)
                        {
                            progressObservedAfterFence += timeline->progressObserved > timeline->fenceObserved;
                            presentObservedBeforeFence += timeline->presentObserved < timeline->fenceObserved;
                            samples.push_back(*timeline);
                        }
                        else
                        {
                            ++timeouts;
                        }
                    }
                }
            }
            test.device.endFrame();
        }
        const bool surfaceLost = state.status == SwapchainStatus::SurfaceLost;
        test.device.destroy(swapchain);
        test.destroy();

        printPresentTimeline(name, samples, nsPerTick);
        std::printf(
            "presentlat_order: %s progress_observed_after_fence=%zu present_observed_before_fence=%zu timeouts=%zu rejected=%zu stale_progress=%zu "
            "observation=first_host_observation_after_present_return\n",
            name,
            progressObservedAfterFence,
            presentObservedBeforeFence,
            timeouts,
            rejected,
            staleProgress
        );
        CHECK_FALSE(surfaceLost);
        REQUIRE_FALSE(samples.empty());
    }

    std::chrono::seconds stressDuration()
    {
        const char* configured = std::getenv("ROJORHI_PRESENT_STRESS_SECONDS");
        if (configured == nullptr)
        {
            return 60s;
        }
        const std::string_view text(configured);
        uint32_t seconds = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), seconds);
        INFO("ROJORHI_PRESENT_STRESS_SECONDS must be a positive integer");
        REQUIRE(error == std::errc{});
        REQUIRE(end == text.data() + text.size());
        REQUIRE(seconds > 0);
        return std::chrono::seconds(seconds);
    }

    struct StressRun
    {
        static constexpr uint64_t kBufferBytes = 64;

        StressRun(Device stressDevice, std::chrono::seconds runDuration)
            : device(stressDevice), duration(runDuration),
              fillBuffer(requireCreated(device.createBuffer({ .size = kBufferBytes, .usage = BufferUsage::ShaderWrite, .label = "test.stress.fill" }))),
              copySource(requireCreated(device.createBuffer({ .size = kBufferBytes, .memory = Memory::Upload, .label = "test.stress.copySource" }, zeros))),
              copyTarget(requireCreated(device.createBuffer({ .size = kBufferBytes, .label = "test.stress.copyTarget" }))),
              computeFence(requireCreated(device.createFence(0, "test.stress.compute"))), copyFence(requireCreated(device.createFence(0, "test.stress.copy"))),
              handoffFence(requireCreated(device.createFence(0, "test.stress.handoff")))
        {
        }

        void timeout(const char* operation)
        {
            ++timeouts;
            stop = true;
            std::fprintf(stderr, "presentstress timeout in %s\n", operation);
            std::fflush(stderr);
        }

        void pumpWindow()
        {
            pumpMessages();
            ++windowProgress;
        }

        void waitOnWindowThread(FenceValue value, const char* operation)
        {
            const auto deadline = Clock::now() + 2s;
            for (;;)
            {
                pumpWindow();
                const auto remaining = std::chrono::duration_cast<Nanoseconds>(deadline - Clock::now());
                if (remaining <= 0ns)
                {
                    timeout(operation);
                    return;
                }
                const auto slice = std::min(remaining, Nanoseconds(1ms));
                if (device.wait(value, static_cast<uint64_t>(slice.count())))
                {
                    return;
                }
            }
        }

        void runWindowWork(uint64_t frame, Texture image)
        {
            Queue compute = device.queue(QueueType::Compute);
            Queue copy = device.queue(QueueType::Copy);
            if (image.bits != 0)
            {
                CommandList list = device.acquireCommandList(QueueType::Compute, "test.stress.acquireHandoff");
                const TextureBarrier barrier{ .texture = image,
                                              .srcStage = Stage::ComputeShader,
                                              .dstStage = Stage::ComputeShader,
                                              .oldLayout = Layout::Undefined,
                                              .newLayout = Layout::General };
                list.barrier({}, {}, { &barrier, 1 });
                list.end();
                const FenceValue signal{ handoffFence, frame };
                compute.submit({ &list, 1 }, {}, { &signal, 1 });
                ++computeSubmits;
                ++handoffs;
                handoffSubmitted = frame;
            }

            // The two buffers written across frames each stay on one queue. Order their repeated writes explicitly.
            const GlobalBarrier reuse{ .srcStage = Stage::Copy, .srcAccess = Access::CopyWrite, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite };
            CommandList fill = device.acquireCommandList(QueueType::Compute, "test.stress.fill");
            fill.barrier({ &reuse, 1 });
            fill.fillBuffer(fillBuffer, 0, kBufferBytes, static_cast<uint32_t>(frame));
            fill.end();
            const FenceValue computeDone{ computeFence, frame };
            compute.submit({ &fill, 1 }, {}, { &computeDone, 1 });
            ++computeSubmits;

            CommandList transfer = device.acquireCommandList(QueueType::Copy, "test.stress.copy");
            transfer.barrier({ &reuse, 1 });
            transfer.copyBuffer(copySource, 0, copyTarget, 0, kBufferBytes);
            transfer.end();
            const FenceValue copyDone{ copyFence, frame };
            copy.submit({ &transfer, 1 }, {}, { &copyDone, 1 });
            ++copySubmits;

            const TextureData initial{ .bytes = texels, .bytesPerRow = 64 * 4 };
            Result<Texture> texture = device.createTexture(
                { .format = Format::RGBA8Unorm, .extent = { 64, 64, 1 }, .usage = TextureUsage::Sampled, .label = "test.stress.texture" }, { &initial, 1 }
            );
            if (texture)
            {
                device.destroy(*texture);
                ++textures;
            }
            else
            {
                textureError = std::move(texture.error());
                stop = true;
            }

            waitOnWindowThread(computeDone, "W waiting for the Compute fill");
            waitOnWindowThread(copyDone, "W waiting for the Copy list");
            ++windowIterations;
        }

        void runWindow()
        {
            {
                const TestWindow owned;
                window = owned.handle;
                windowError = owned.error;
                windowReady = true;
                uint64_t finished = 0;
                while (!closeWindow)
                {
                    pumpWindow();
                    const uint64_t requested = workRequested.load();
                    if (requested != finished)
                    {
                        runWindowWork(requested, workImage);
                        finished = requested;
                        workFinished = finished;
                    }
                    else
                    {
                        std::this_thread::sleep_for(1ms);
                    }
                }
            }
            windowDone = true;
        }

        bool awaitPublication(const std::atomic<uint64_t>& published, uint64_t frame, Clock::time_point deadline, const char* operation)
        {
            bool late = false;
            while (published.load() != frame)
            {
                if (!late && Clock::now() >= deadline)
                {
                    timeout(operation);
                    late = true;
                    // Drain the open frame if W returns. The watchdog owns termination if W is deadlocked.
                }
                std::this_thread::sleep_for(1ms);
            }
            return !late;
        }

        void submitHandoff(Queue graphics, Texture image, uint64_t frame)
        {
            const auto deadline = Clock::now() + 2s;
            const FenceValue wait{ handoffFence, frame };
            if (awaitPublication(handoffSubmitted, frame, deadline, "R waiting for the handoff submission"))
            {
                const auto remaining = std::max(0ns, std::chrono::duration_cast<Nanoseconds>(deadline - Clock::now()));
                if (!device.wait(wait, static_cast<uint64_t>(remaining.count())))
                {
                    timeout("R waiting for the handoff fence");
                }
            }

            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.stress.presentHandoff");
            const TextureBarrier barrier{ .texture = image, .srcStage = Stage::ColorAttachment, .oldLayout = Layout::General, .newLayout = Layout::Present };
            list.barrier({}, {}, { &barrier, 1 });
            list.end();
            graphics.submit({ &list, 1 }, { &wait, 1 });
        }

        void renderFrames(Swapchain swapchain)
        {
            Queue graphics = device.queue(QueueType::Graphics);
            const SwapchainImpl& state = SwapchainImpl::of(swapchain);
            const auto start = Clock::now();
            const auto deadline = start + duration;
            started = true;
            uint64_t acquiredImages = 0;
            bool minimized = false;
            while (!stop && Clock::now() < deadline && state.status != SwapchainStatus::SurfaceLost)
            {
                const Extent2D extent = clientExtent(window);
                const bool visible = extent.width != 0;
                if (resizeIfNeeded(swapchain, extent, minimized))
                {
                    ++resizes;
                    ++renderProgress;
                }
                minimized = !visible;

                device.beginFrame();
                const Texture image = visible ? swapchain.acquire() : Texture{};
                ++renderProgress;
                if (visible && image.bits == 0)
                {
                    ++nullAcquires;
                    device.endFrame();
                    ++frames;
                    ++renderProgress;
                    continue;
                }
                acquiredImages += image.bits != 0;
                const bool handoff = image.bits != 0 && acquiredImages % 4 == 1;
                const uint64_t frame = frames + 1;
                // Publishing the request gives W access to this frame. R keeps it open until W acknowledges completion.
                workImage = handoff ? image : Texture{};
                workRequested = frame;

                if (image.bits != 0)
                {
                    if (handoff)
                    {
                        submitHandoff(graphics, image, frame);
                    }
                    else
                    {
                        submitClear(device, graphics, image, state.core.extent);
                    }
                    // W's independent submissions and staging can run while this thread enters WSI.
                    graphics.present(swapchain);
                    presents += state.status == SwapchainStatus::Ready;
                    ++renderProgress;
                }

                awaitPublication(workFinished, frame, Clock::now() + 2s, "R waiting for W to finish frame work");
                const std::array waits{ FenceValue{ computeFence, frame }, FenceValue{ copyFence, frame } };
                graphics.submit({}, waits);
                device.endFrame();
                ++frames;
                ++renderProgress;
            }
            surfaceLost = state.status == SwapchainStatus::SurfaceLost;
            elapsedSeconds = std::chrono::duration<double>(Clock::now() - start).count();
        }

        void runRender(TestDevice& test)
        {
            while (!windowReady)
            {
                std::this_thread::sleep_for(1ms);
            }
            if (window != nullptr)
            {
                Result<Swapchain> created = createSwapchain(device, window, PresentMode::Fifo);
                if (created)
                {
                    renderFrames(*created);
                    stop = true;
                    ++renderProgress;
                    device.destroy(*created);
                }
                else
                {
                    swapchainError = std::move(created.error());
                }
            }
            stop = true;
            ++renderProgress;
            device.destroy(handoffFence);
            device.destroy(copyFence);
            device.destroy(computeFence);
            device.destroy(copyTarget);
            device.destroy(copySource);
            device.destroy(fillBuffer);
            // W is finished with RojoRHI and keeps pumping until native presentation objects are gone.
            test.destroy();
            renderDone = true;
        }

        void manipulateWindow()
        {
            while (!started && !stop)
            {
                std::this_thread::sleep_for(1ms);
            }
            for (uint64_t step = 0; !stop; ++step)
            {
                std::this_thread::sleep_for(200ms + 50ms * static_cast<int>(step % 3));
                if (stop)
                {
                    break;
                }
                const bool alternate = (step / 4) % 2 != 0;
                BOOL positioned = TRUE;
                switch (step % 4)
                {
                case 0: {
                    const RECT rect = windowRect(alternate ? kWindowExtent : Extent2D{ 960, 540 });
                    positioned =
                        rect.right != rect.left &&
                        SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                    break;
                }
                case 1:
                    positioned = SetWindowPos(window, nullptr, alternate ? 40 : 160, alternate ? 40 : 100, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                    break;
                case 2: ShowWindow(window, SW_MINIMIZE); break;
                case 3: ShowWindow(window, SW_RESTORE); break;
                }
                if (!positioned)
                {
                    windowOpError = GetLastError();
                    windowOpFailed = true;
                    stop = true;
                    break;
                }
                ++windowOps;
            }
            if (started && IsIconic(window) != 0)
            {
                ShowWindow(window, SW_RESTORE);
                ++windowOps;
            }
            manipulatorDone = true;
        }

        void watch()
        {
            const auto start = Clock::now();
            auto lastRender = start;
            auto lastWindow = start;
            uint64_t previousRender = 0;
            uint64_t previousWindow = 0;
            while (!windowDone)
            {
                std::this_thread::sleep_for(500ms);
                const auto now = Clock::now();
                const uint64_t r = renderProgress.load();
                const uint64_t w = windowProgress.load();
                if (r != std::exchange(previousRender, r))
                {
                    lastRender = now;
                }
                if (w != std::exchange(previousWindow, w))
                {
                    lastWindow = now;
                }
                const bool renderStalled = !renderDone && now - lastRender >= 5s;
                const bool windowStalled = !windowDone && now - lastWindow >= 5s;
                if (renderStalled || windowStalled)
                {
                    std::fprintf(
                        stderr,
                        "presentstress watchdog: stalled=%s r_progress=%llu w_progress=%llu elapsed_s=%.3f timeouts=%llu\n",
                        renderStalled ? (windowStalled ? "R,W" : "R") : "W",
                        static_cast<unsigned long long>(r),
                        static_cast<unsigned long long>(w),
                        std::chrono::duration<double>(now - start).count(),
                        static_cast<unsigned long long>(timeouts.load())
                    );
                    std::fflush(stderr);
                    std::_Exit(3);
                }
                if (renderDone && manipulatorDone)
                {
                    closeWindow = true;
                }
            }
        }

        Device device;
        const std::chrono::seconds duration;
        static constexpr std::array<std::byte, kBufferBytes> zeros{};
        static constexpr std::array<std::byte, 64 * 64 * 4> texels{};
        Buffer fillBuffer;
        Buffer copySource;
        Buffer copyTarget;
        Fence computeFence;
        Fence copyFence;
        Fence handoffFence;

        // HWND publication precedes windowReady. The request publishes workImage and workFinished permits its reuse.
        HWND window = nullptr;
        DWORD windowError = 0;
        std::atomic<bool> windowReady = false;
        Texture workImage;
        std::atomic<uint64_t> workRequested = 0;
        std::atomic<uint64_t> handoffSubmitted = 0;
        std::atomic<uint64_t> workFinished = 0;
        std::atomic<bool> started = false;
        std::atomic<bool> stop = false;
        std::atomic<bool> renderDone = false;
        std::atomic<bool> manipulatorDone = false;
        std::atomic<bool> closeWindow = false;
        std::atomic<bool> windowDone = false;
        std::atomic<uint64_t> renderProgress = 0;
        std::atomic<uint64_t> windowProgress = 0;
        std::atomic<uint64_t> timeouts = 0;

        // Each of these results has one writer and is read by the case after joining the threads.
        unsigned long long presents = 0;
        unsigned long long frames = 0;
        unsigned long long nullAcquires = 0;
        unsigned long long resizes = 0;
        unsigned long long windowIterations = 0;
        unsigned long long computeSubmits = 0;
        unsigned long long handoffs = 0;
        unsigned long long copySubmits = 0;
        unsigned long long textures = 0;
        unsigned long long windowOps = 0;
        double elapsedSeconds = 0;
        bool surfaceLost = false;
        bool windowOpFailed = false;
        DWORD windowOpError = 0;
        std::optional<Error> swapchainError;
        std::optional<Error> textureError;
    };
} // namespace

TEST_CASE("Vulkan present latency samples include only successful present waits", "[vulkan]")
{
    std::vector<LONGLONG> samples;
    PresentWaitResults results;
    results.record(VK_TIMEOUT, 100, samples);
    results.record(VK_ERROR_OUT_OF_DATE_KHR, 200, samples);
    results.record(VK_NOT_READY, 300, samples);
    CHECK(samples.empty());
    results.record(VK_SUCCESS, 10, samples);
    results.record(VK_SUBOPTIMAL_KHR, 20, samples);
    const std::vector<LONGLONG> expected{ 10, 20 };
    CHECK(samples == expected);
    CHECK(results.timeouts == 1);
    CHECK(results.otherResults == 2);
}

TEST_CASE("Vulkan cost: present", "[.][presentcost]")
{
    SECTION("FIFO")
    {
        measurePresent(PresentMode::Fifo, "present_fifo", 200, 2'000, false);
    }
    SECTION("Immediate")
    {
        measurePresent(PresentMode::Immediate, "present_immediate", 200, 2'000, false);
    }
}

TEST_CASE("Vulkan cost: present latency", "[.][presentcost]")
{
    measurePresent(PresentMode::Immediate, "present_to_wait_immediate", 0, 500, true);
}

TEST_CASE("Vulkan cost: present timeline", "[.][presentcost]")
{
    SECTION("Immediate")
    {
        measurePresentTimeline(PresentMode::Immediate, "immediate");
    }
    SECTION("FIFO")
    {
        measurePresentTimeline(PresentMode::Fifo, "fifo");
    }
}

TEST_CASE("Vulkan presentation stress: a real window, nothing patched", "[.][presentstress]")
{
    const auto duration = stressDuration();
    TestDevice test;
    StressRun run(test.device, duration);
    std::thread windowThread([&] { run.runWindow(); });
    std::thread renderThread([&] { run.runRender(test); });
    std::thread manipulator([&] { run.manipulateWindow(); });
    run.watch();
    renderThread.join();
    manipulator.join();
    windowThread.join();

    INFO("creating the stress window, Win32 error " << run.windowError);
    REQUIRE(run.window != nullptr);
    if (run.swapchainError && run.swapchainError->category == ErrorCategory::Unsupported)
    {
        SKIP("Vulkan presentation unavailable: " << run.swapchainError->message);
    }
    if (run.swapchainError)
    {
        FAIL("Vulkan swapchain creation failed: " << run.swapchainError->message);
    }
    std::printf(
        "presentstress: seconds=%.3f presents=%llu frames=%llu null_acquires=%llu resizes=%llu w_iterations=%llu "
        "compute_submits=%llu handoffs=%llu copy_submits=%llu textures=%llu window_ops=%llu timeouts=%llu\n",
        run.elapsedSeconds,
        run.presents,
        run.frames,
        run.nullAcquires,
        run.resizes,
        run.windowIterations,
        run.computeSubmits,
        run.handoffs,
        run.copySubmits,
        run.textures,
        run.windowOps,
        static_cast<unsigned long long>(run.timeouts.load())
    );
    if (run.textureError)
    {
        FAIL_CHECK("W could not create its texture: " << run.textureError->message);
    }
    INFO("manipulating the stress window, Win32 error " << run.windowOpError);
    CHECK_FALSE(run.windowOpFailed);
    CHECK_FALSE(run.surfaceLost);
    REQUIRE(run.timeouts.load() == 0);
    REQUIRE(run.presents > 0);
    REQUIRE(run.handoffs > 0);
}

#endif
