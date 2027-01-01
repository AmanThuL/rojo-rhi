//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12DebugTests.cpp
/// @brief Tests that debug-layer messages reach the message callback with their severity, and that a removed device is reported.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "D3D12Common.h"
#include "D3D12Device.h"
#include "Support/Death.h"
#include "Support/MessageScope.h"

#include <catch2/catch_test_macros.hpp>

#include <d3d12sdklayers.h>
#include <dxgi1_6.h>

#include <cstddef>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace rojoRHI;

namespace {
    // `layer` and `gbv` always select the debug layer, `mode` in Debug builds only.
#if defined(ROJORHI_D3D12_DEBUG_LAYER) || defined(ROJORHI_D3D12_DEBUG_GBV) || (defined(ROJORHI_D3D12_DEBUG_MODE) && !defined(NDEBUG))
    constexpr bool kDebugLayer = true;
#else
    constexpr bool kDebugLayer = false;
#endif
#if defined(ROJORHI_D3D12_DEBUG_GBV)
    constexpr bool kGpuValidation = true;
#else
    constexpr bool kGpuValidation = false;
#endif

    struct Seen
    {
        MessageSeverity severity;
        std::string text;
    };

    // Restores the default sink when it goes out of scope.
    class Recorder
    {
      public:
        Recorder() : m_scope(&Recorder::record, this)
        {
        }

        Recorder(const Recorder&) = delete;

        Recorder& operator=(const Recorder&) = delete;

        size_t count(MessageSeverity severity, std::string_view needle)
        {
            const std::lock_guard lock(m_mutex);
            size_t found = 0;
            for (const Seen& message : m_seen)
            {
                if (message.severity == severity && message.text.find(needle) != std::string::npos)
                {
                    ++found;
                }
            }
            return found;
        }

        std::string dump()
        {
            const std::lock_guard lock(m_mutex);
            std::string out;
            for (const Seen& message : m_seen)
            {
                out += message.text + "\n";
            }
            return out;
        }

      private:
        static void record(MessageSeverity severity, std::string_view message, void* user)
        {
            auto& self = *static_cast<Recorder*>(user);
            const std::lock_guard lock(self.m_mutex);
            self.m_seen.push_back({ severity, std::string(message) });
        }

        std::mutex m_mutex;
        std::vector<Seen> m_seen;
        // Declared last so the scope detaches and waits for in-flight calls before the state above is destroyed.
        test::MessageScope m_scope;
    };

    // Only a device with the debug layer on has one.
    d3d12::Com<ID3D12InfoQueue> infoQueue(DeviceImpl& impl)
    {
        d3d12::Com<ID3D12InfoQueue> queue;
        REQUIRE(SUCCEEDED(impl.device()->QueryInterface(IID_PPV_ARGS(queue.put()))));
        return queue;
    }
} // namespace

TEST_CASE("a debug-layer warning reaches the message callback as Warning", "[d3d12]")
{
    if (!kDebugLayer)
    {
        SKIP("the build selects no debug layer");
    }
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    {
        Recorder recorder;
        const d3d12::Com<ID3D12InfoQueue> queue = infoQueue(DeviceImpl::of(*created));
        REQUIRE(SUCCEEDED(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_WARNING, "test.d3d12.warning")));
        INFO(recorder.dump());
        CHECK(recorder.count(MessageSeverity::Warning, "test.d3d12.warning") == 1);
    }
    destroyDevice(*created);
}

TEST_CASE("a debug-layer info message reaches the message callback as Info", "[d3d12]")
{
    if (!kDebugLayer)
    {
        SKIP("the build selects no debug layer");
    }
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    {
        Recorder recorder;
        const d3d12::Com<ID3D12InfoQueue> queue = infoQueue(DeviceImpl::of(*created));
        REQUIRE(SUCCEEDED(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_INFO, "test.d3d12.info")));
        INFO(recorder.dump());
        CHECK(recorder.count(MessageSeverity::Info, "test.d3d12.info") == 1);
    }
    destroyDevice(*created);
}

TEST_CASE("a debug-layer error aborts after reaching the callback", "[d3d12][death]")
{
    if (!kDebugLayer)
    {
        SKIP("the build selects no debug layer");
    }
    ROJORHI_EXPECT_ABORT("test.d3d12.error", [] {
        Result<Device> created = createDevice();
        REQUIRE(created.has_value());
        const d3d12::Com<ID3D12InfoQueue> queue = infoQueue(DeviceImpl::of(*created));
        queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_ERROR, "test.d3d12.error");
    });
}

TEST_CASE("a removed device is reported with its reason before the entry fails", "[d3d12]")
{
    if (!kDebugLayer)
    {
        SKIP("the build selects no debug layer");
    }
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    {
        Recorder recorder;
        impl.device()->RemoveDevice();
        const Error error = d3d12::failure(impl, DXGI_ERROR_DEVICE_REMOVED, "test");

        INFO(recorder.dump());
        CHECK(error.category == ErrorCategory::DriverFailure);
        CHECK(recorder.count(MessageSeverity::Error, "test") >= 1);
        CHECK(recorder.count(MessageSeverity::Error, "removed") >= 1);
    }
    destroyDevice(*created);
}

TEST_CASE("GPU-based validation is reported in the debug layer startup message", "[d3d12]")
{
    if (!kGpuValidation)
    {
        SKIP("the build does not select GPU-based validation");
    }
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    {
        const d3d12::Com<ID3D12InfoQueue> queue = infoQueue(DeviceImpl::of(*created));
        const UINT64 count = queue->GetNumStoredMessages();
        bool found = false;
        std::string startup;
        for (UINT64 index = 0; index < count; ++index)
        {
            SIZE_T size = 0;
            if (FAILED(queue->GetMessage(index, nullptr, &size)) || size == 0)
            {
                continue;
            }
            std::vector<std::byte> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (FAILED(queue->GetMessage(index, message, &size)))
            {
                continue;
            }
            if (message->ID == D3D12_MESSAGE_ID_CREATEDEVICE_DEBUG_LAYER_STARTUP_OPTIONS)
            {
                const std::string text = message->pDescription != nullptr ? std::string(message->pDescription, message->DescriptionByteLength) : std::string();
                startup += text + "\n";
                if (text.find("GPU-Based Validation is enabled") != std::string::npos)
                {
                    found = true;
                }
            }
        }
        INFO(startup);
        CHECK(found);
    }
    destroyDevice(*created);
}

TEST_CASE("detaching the router twice is harmless", "[d3d12]")
{
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    impl.messages.detach();
    impl.messages.detach();
    destroyDevice(*created);
}
