//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Device.cpp
/// @brief Implements D3D12 device creation and teardown, the handle seams, the core-served device entries and the shared helpers `D3D12Common.h` declares.
//----------------------------------------------------------------------------------------------------------------------

#include "D3D12Device.h"

#include <rojoRHI/RHI.h>

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "D3D12Common.h"
#include "D3D12Dlss.h"
#include "D3D12Pipelines.h"
#include "D3D12Presentation.h"
#include "D3D12Recording.h"
#include "D3D12Resources.h"
#include "D3D12Xess.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rojoRHI {
    namespace {
        // A window is the D3D12 backend's native surface (VU-rojo-present-0002).
        bool isWindow(const void* surface)
        {
            return IsWindow(static_cast<HWND>(const_cast<void*>(surface))) != FALSE;
        }

        // In declaration order, the reverse of the order `teardown` destroys it in.
        Result<void> createState(DeviceImpl& impl)
        {
            impl.messages.attach(impl.device(), impl.loaded.layer);
            if (Result<void> created = d3d12::createQueues(impl); !created)
            {
                return created;
            }
            if (Result<void> created = impl.frames.create(impl); !created)
            {
                return created;
            }
            if (Result<void> created = impl.descriptors.create(impl); !created)
            {
                return created;
            }
            impl.directory.create(impl.descriptors.viewCapacity());
            if (Result<void> reported = d3d12::reportCapabilities(impl); !reported)
            {
                return reported;
            }
            if (Result<void> created = impl.roots.create(impl); !created)
            {
                return created;
            }
            if (Result<void> created = impl.timestamps.create(impl); !created)
            {
                return created;
            }
            if (Result<void> created = impl.kernels.create(*impl.device(), *impl.roots.kernel()); !created)
            {
                return created;
            }
            return impl.stager.create(impl);
        }

        // Runs whether or not all of the state was created: the queues finish, the core retires every record, the
        // pipeline library and the kept fences go, then every native object is released in reverse order of creation,
        // the device last. A Debug build checks that no reference to the device outlives it.
        void teardown(DeviceImpl* impl)
        {
            d3d12::idleQueues(*impl);
            impl->stager.idle();
            impl->core.beginDestroy();
            // Every pipeline has retired, so the library and the bytes it reads go now.
            impl->pipelineCache.release();
            d3d12::releaseSwapchains(*impl);
            d3d12::unloadFidelityFx(impl->fsr);
            d3d12::shutdownDlss(*impl);
            d3d12::unloadXess(impl->xess);
            impl->frames.releaseAll();
            // The factory that made the device outlives it, and the device's reference is the last one released.
            d3d12::Com<ID3D12DeviceFactory> factory = impl->loaded.factory;
            ID3D12Device12* device = impl->loaded.device.detach();
            delete impl;
            [[maybe_unused]] const ULONG remaining = device->Release();
            ROJORHI_INTERNAL_ASSERT(remaining == 0, "a reference to the D3D12 device outlived destroyDevice");
            factory.reset();
        }
    } // namespace

    DeviceImpl& DeviceImpl::of(Device device)
    {
        core::checkObject(device.m_impl, "Device");
        return *device.m_impl;
    }

    Device DeviceImpl::wrap(DeviceImpl* impl)
    {
        Device device;
        device.m_impl = impl;
        return device;
    }

    QueueImpl& QueueImpl::of(Queue queue)
    {
        core::checkObject(queue.m_impl, "Queue");
        return *queue.m_impl;
    }

    Queue QueueImpl::wrap(QueueImpl* impl)
    {
        Queue queue;
        queue.m_impl = impl;
        return queue;
    }

    CommandListImpl& CommandListImpl::of(CommandList list)
    {
        core::checkObject(list.m_impl, "CommandList");
        return *list.m_impl;
    }

    CommandList CommandListImpl::wrap(CommandListImpl* impl)
    {
        CommandList list;
        list.m_impl = impl;
        return list;
    }

    SwapchainImpl& SwapchainImpl::of(Swapchain swapchain)
    {
        core::checkObject(swapchain.m_impl, "Swapchain");
        return *swapchain.m_impl;
    }

    Swapchain SwapchainImpl::wrap(SwapchainImpl* impl)
    {
        Swapchain swapchain;
        swapchain.m_impl = impl;
        return swapchain;
    }

    namespace core {
        DeviceCore& coreOf(Device device)
        {
            return DeviceImpl::of(device).core;
        }
    } // namespace core

    Result<Device> createDevice(const DeviceDesc& desc) noexcept
    {
        if (Result<void> valid = core::validateDeviceDesc(desc); !valid)
        {
            return std::unexpected(std::move(valid.error()));
        }
        // The PIX GPU capturer loads before the device factory, so that the capturer can attach to it.
        const bool capturer = desc.enableCapture && d3d12::loadCapturer();
        Result<d3d12::Loaded> loaded = d3d12::loadDevice();
        if (!loaded)
        {
            return std::unexpected(std::move(loaded.error()));
        }
        auto impl = std::make_unique<DeviceImpl>(desc, std::move(*loaded));
        d3d12::setName(impl->device(), impl->core.label());
        const std::wstring beside = d3d12::executableDirectory();
        impl->fsr.fidelityFx = d3d12::loadFidelityFx(beside);
        impl->dlss = d3d12::loadDlss(*impl, beside, desc.applicationId);
        impl->xess = d3d12::loadXess(*impl->device(), beside);
        core::RetireHooks hooks;
        hooks.context = impl.get();
        hooks.buffer = d3d12::retireBuffer;
        hooks.heap = d3d12::retireHeap;
        hooks.texture = d3d12::retireTexture;
        hooks.view = d3d12::retireView;
        hooks.fence = d3d12::retireFence;
        hooks.pipeline = d3d12::retirePipeline;
        hooks.shaderLibrary = d3d12::retireShaderLibrary;
        hooks.upscaler = d3d12::retireUpscaler;
        hooks.frameSlot = d3d12::reuseSlot;
        hooks.waitFrame = d3d12::waitFrame;
        hooks.scopeTimes = d3d12::scopeTimes;
        impl->core.setRetireHooks(hooks);
        if (Result<void> created = createState(*impl); !created)
        {
            teardown(impl.release());
            return std::unexpected(std::move(created.error()));
        }
        impl->core.capabilities().capture = capturer;
        // The cache copies the bytes it keeps, so the caller's blob is read only here.
        impl->pipelineCache.open(*impl, desc.pipelineCache);
        impl->core.setSurfaceCheck(isWindow);
        // Only a device created with enableCapture captures: the capturer is process-wide, and another device may have loaded it.
        // The hook follows Capabilities::capture, fixed at creation, since a loaded capturer is never unloaded.
        if (capturer)
        {
            impl->core.setCaptureAvailable(d3d12::startCapture);
        }
        else
        {
            impl->core.setCaptureAvailable(desc.enableCapture ? d3d12::refuseWithoutCapturer : d3d12::refuseCapture);
        }
        impl->core.setArenaSource(d3d12::createArenaPage);
        return DeviceImpl::wrap(impl.release());
    }

    void destroyDevice(Device device) noexcept
    {
        teardown(&DeviceImpl::of(device));
    }

    const Capabilities& Device::capabilities() const noexcept
    {
        return DeviceImpl::of(*this).core.capabilities();
    }

    FormatCapabilities Device::formatCapabilities(Format format) const noexcept
    {
        return DeviceImpl::of(*this).core.formatCapabilities(format);
    }

    Queue Device::queue(QueueType type) noexcept
    {
        DeviceImpl& impl = DeviceImpl::of(*this);
        const size_t index = static_cast<size_t>(type);
        ROJORHI_INTERNAL_ASSERT(index < impl.queues.size(), "a QueueType outside the enumerators has no queue");
        return QueueImpl::wrap(&impl.queues[index]);
    }

    Counters Device::counters() const noexcept
    {
        return DeviceImpl::of(*this).core.counters();
    }

    std::span<const ScopeTiming> Device::scopeTimings() noexcept
    {
        return DeviceImpl::of(*this).core.scopeTimings();
    }

    void Device::destroy(Pipeline pipeline) noexcept
    {
        DeviceImpl::of(*this).core.destroy(pipeline);
    }

    void Device::destroy(ShaderLibrary library) noexcept
    {
        DeviceImpl::of(*this).core.destroy(library);
    }

    void Device::destroy(Upscaler upscaler) noexcept
    {
        DeviceImpl::of(*this).core.destroy(upscaler);
    }
} // namespace rojoRHI

namespace rojoRHI::d3d12 {
    namespace {
        // In milliseconds; a longer wait runs in slices of this length.
        constexpr uint64_t kWaitSliceMs = 10'000;

        // The calling thread's fence-wait event: auto-reset, made on the thread's first wait and closed at its exit,
        // unless a wait timed out, which leaves the event armed for good.
        class WaitEvent
        {
          public:
            WaitEvent() = default;

            WaitEvent(const WaitEvent&) = delete;

            WaitEvent& operator=(const WaitEvent&) = delete;

            ~WaitEvent()
            {
                // An armed event stays open: closing it would let the fence signal whatever handle reuses its value.
                if (m_event != nullptr && !m_armed)
                {
                    CloseHandle(m_event);
                }
            }

            // Logs and aborts, in every build, when no event can be made.
            HANDLE get(std::string_view what)
            {
                if (m_event == nullptr)
                {
                    m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                    if (m_event == nullptr)
                    {
                        ROJORHI_LOG_FATAL("CreateEventW for a wait on {} failed with error {}", what, GetLastError());
                        std::abort();
                    }
                }
                return m_event;
            }

            // The arming of a timed-out wait may never be signalled before the thread exits.
            void leaveArmed()
            {
                m_armed = true;
            }

          private:
            HANDLE m_event = nullptr;
            bool m_armed = false;
        };
    } // namespace

    uint32_t hresultBits(HRESULT result)
    {
        return static_cast<uint32_t>(result);
    }

    std::string utf8(std::wstring_view text)
    {
        if (text.empty())
        {
            return {};
        }
        const int wide = static_cast<int>(text.size());
        const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), wide, nullptr, 0, nullptr, nullptr);
        std::string result(static_cast<size_t>(size > 0 ? size : 0), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.data(), wide, result.data(), size, nullptr, nullptr);
        return result;
    }

    std::wstring executableDirectory()
    {
        std::wstring path(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (length == 0)
            {
                return {};
            }
            if (length < path.size())
            {
                path.resize(length);
                break;
            }
            path.resize(path.size() * 2);
        }
        const size_t slash = path.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
        {
            return {};
        }
        path.resize(slash);
        return path;
    }

    Error hresultError(HRESULT result, std::string_view what)
    {
        const ErrorCategory category = result == E_OUTOFMEMORY ? ErrorCategory::OutOfMemory : ErrorCategory::DriverFailure;
        return Error{ category, std::format("{} failed with HRESULT 0x{:08X}", what, hresultBits(result)) };
    }

    void widen(std::string_view label, std::wstring& out)
    {
        // A UTF-8 sequence never takes fewer bytes than the UTF-16 code units it decodes to, so one call fills the string.
        out.resize(label.size());
        if (label.empty())
        {
            return;
        }
        const int written = MultiByteToWideChar(CP_UTF8, 0, label.data(), static_cast<int>(label.size()), out.data(), static_cast<int>(out.size()));
        if (written <= 0)
        {
            ROJORHI_LOG_FATAL("MultiByteToWideChar for \"{}\" failed with error {}", label, GetLastError());
            std::abort();
        }
        out.resize(static_cast<size_t>(written));
    }

    void setName(ID3D12Object* object, std::string_view label)
    {
        ROJORHI_INTERNAL_ASSERT(object != nullptr, "setName was given no object");
        ROJORHI_INTERNAL_ASSERT(!label.empty(), "setName was given an empty label; the core defaults every label");
        std::wstring name;
        widen(label, name);
        if (const HRESULT named = object->SetName(name.c_str()); FAILED(named))
        {
            ROJORHI_LOG_FATAL("ID3D12Object::SetName for \"{}\" failed with HRESULT 0x{:08X}", label, hresultBits(named));
            std::abort();
        }
    }

    FenceWait waitForFence(ID3D12Fence* fence, uint64_t value, uint64_t timeoutNs, std::string_view what)
    {
        // A removed device reports UINT64_MAX, which passes every value, so no wait outlives the device.
        FenceWait wait{ false, fence->GetCompletedValue(), 1 };
        wait.reached = wait.completed >= value;
        if (wait.reached || timeoutNs == 0)
        {
            return wait;
        }
        thread_local WaitEvent waitEvent;
        const HANDLE event = waitEvent.get(what);
        const HRESULT armed = fence->SetEventOnCompletion(value, event);
        ++wait.hostCalls;
        if (FAILED(armed))
        {
            ROJORHI_LOG_FATAL("ID3D12Fence::SetEventOnCompletion for {} at {} failed with HRESULT 0x{:08X}", what, value, hresultBits(armed));
            std::abort();
        }
        const bool endless = timeoutNs == UINT64_MAX;
        uint64_t remainingMs = timeoutNs / 1'000'000 + (timeoutNs % 1'000'000 != 0 ? 1 : 0);
        for (;;)
        {
            const uint64_t slice = endless ? kWaitSliceMs : std::min(remainingMs, kWaitSliceMs);
            const auto start = std::chrono::steady_clock::now();
            const DWORD waited = WaitForSingleObject(event, static_cast<DWORD>(slice));
            if (waited == WAIT_OBJECT_0)
            {
                // The wake may be an earlier timed-out wait's arming, so only the fence says whether this value was reached.
                wait.completed = fence->GetCompletedValue();
                ++wait.hostCalls;
                if (wait.completed >= value)
                {
                    wait.reached = true;
                    return wait;
                }
                if (!endless)
                {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
                    remainingMs -= std::min(remainingMs, static_cast<uint64_t>(elapsed.count()));
                }
            }
            else if (waited != WAIT_TIMEOUT)
            {
                ROJORHI_LOG_FATAL("WaitForSingleObject for {} at {} returned {} with error {}", what, value, waited, GetLastError());
                std::abort();
            }
            else if (endless)
            {
                ROJORHI_LOG_WARN("still waiting for {} to reach {} after another {} ms", what, value, kWaitSliceMs);
            }
            else
            {
                remainingMs -= slice;
            }
            if (!endless && remainingMs == 0)
            {
                // The value may have been reached as the last slice ran out, so the fence decides the result. The event stays
                // marked armed either way: the runtime may still be about to signal it.
                wait.completed = fence->GetCompletedValue();
                ++wait.hostCalls;
                wait.reached = wait.completed >= value;
                waitEvent.leaveArmed();
                return wait;
            }
        }
    }

    void failRequired(DeviceImpl& impl, HRESULT result, std::string_view what)
    {
        if (deviceRemoved(result))
        {
            reportRemoval(impl, what);
        }
        ROJORHI_LOG_FATAL("{} failed with HRESULT 0x{:08X}", what, hresultBits(result));
        std::abort();
    }
} // namespace rojoRHI::d3d12
