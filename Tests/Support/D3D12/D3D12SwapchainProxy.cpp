//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12SwapchainProxy.cpp
/// @brief Observes DXGI resize calls and injects resize or back-buffer fetch failures.
//----------------------------------------------------------------------------------------------------------------------
#include "D3D12SwapchainProxy.h"

#include "D3D12Presentation.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <utility>

namespace rojoRHI::test {
    class D3D12SwapchainProxy::Proxy final : public IDXGISwapChain4
    {
      public:
        explicit Proxy(d3d12::Com<IDXGISwapChain4> target) : m_target(std::move(target))
        {
        }

        size_t resizeCalls = 0;

        void setFailure(Failure failure)
        {
            m_failure = failure;
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) noexcept override
        {
            if (object == nullptr)
            {
                return E_POINTER;
            }
            if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIDeviceSubObject) || iid == __uuidof(IDXGISwapChain) ||
                iid == __uuidof(IDXGISwapChain1) || iid == __uuidof(IDXGISwapChain2) || iid == __uuidof(IDXGISwapChain3) || iid == __uuidof(IDXGISwapChain4))
            {
                AddRef();
                *object = static_cast<IDXGISwapChain4*>(this);
                return S_OK;
            }
            *object = nullptr;
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE AddRef() noexcept override
        {
            return ++m_references;
        }

        ULONG STDMETHODCALLTYPE Release() noexcept override
        {
            const ULONG remaining = --m_references;
            if (remaining == 0)
            {
                delete this;
            }
            return remaining;
        }

        HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) noexcept override
        {
            return m_target->SetPrivateData(name, size, data);
        }

        HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* object) noexcept override
        {
            return m_target->SetPrivateDataInterface(name, object);
        }

        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) noexcept override
        {
            return m_target->GetPrivateData(name, size, data);
        }

        HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** parent) noexcept override
        {
            return m_target->GetParent(iid, parent);
        }

        HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** device) noexcept override
        {
            return m_target->GetDevice(iid, device);
        }

        HRESULT STDMETHODCALLTYPE Present(UINT interval, UINT flags) noexcept override
        {
            return m_target->Present(interval, flags);
        }

        HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** buffer) noexcept override
        {
            if (m_failure == Failure::GetBuffer && index == 1)
            {
                *buffer = nullptr;
                return DXGI_ERROR_INVALID_CALL;
            }
            return m_target->GetBuffer(index, iid, buffer);
        }

        HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL fullscreen, IDXGIOutput* target) noexcept override
        {
            return m_target->SetFullscreenState(fullscreen, target);
        }

        HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* fullscreen, IDXGIOutput** target) noexcept override
        {
            return m_target->GetFullscreenState(fullscreen, target);
        }

        HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* desc) noexcept override
        {
            return m_target->GetDesc(desc);
        }

        HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) noexcept override
        {
            ++resizeCalls;
            if (m_failure == Failure::ResizeBuffers)
            {
                return DXGI_ERROR_INVALID_CALL;
            }
            return m_target->ResizeBuffers(count, width, height, format, flags);
        }

        HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* target) noexcept override
        {
            return m_target->ResizeTarget(target);
        }

        HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** output) noexcept override
        {
            return m_target->GetContainingOutput(output);
        }

        HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* statistics) noexcept override
        {
            return m_target->GetFrameStatistics(statistics);
        }

        HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* count) noexcept override
        {
            return m_target->GetLastPresentCount(count);
        }

        HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* desc) noexcept override
        {
            return m_target->GetDesc1(desc);
        }

        HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) noexcept override
        {
            return m_target->GetFullscreenDesc(desc);
        }

        HRESULT STDMETHODCALLTYPE GetHwnd(HWND* window) noexcept override
        {
            return m_target->GetHwnd(window);
        }

        HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** window) noexcept override
        {
            return m_target->GetCoreWindow(iid, window);
        }

        HRESULT STDMETHODCALLTYPE Present1(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) noexcept override
        {
            return m_target->Present1(interval, flags, parameters);
        }

        BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() noexcept override
        {
            return m_target->IsTemporaryMonoSupported();
        }

        HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** output) noexcept override
        {
            return m_target->GetRestrictToOutput(output);
        }

        HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* color) noexcept override
        {
            return m_target->SetBackgroundColor(color);
        }

        HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* color) noexcept override
        {
            return m_target->GetBackgroundColor(color);
        }

        HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION rotation) noexcept override
        {
            return m_target->SetRotation(rotation);
        }

        HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* rotation) noexcept override
        {
            return m_target->GetRotation(rotation);
        }

        HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) noexcept override
        {
            return m_target->SetSourceSize(width, height);
        }

        HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) noexcept override
        {
            return m_target->GetSourceSize(width, height);
        }

        HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT latency) noexcept override
        {
            return m_target->SetMaximumFrameLatency(latency);
        }

        HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* latency) noexcept override
        {
            return m_target->GetMaximumFrameLatency(latency);
        }

        HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() noexcept override
        {
            return m_target->GetFrameLatencyWaitableObject();
        }

        HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* matrix) noexcept override
        {
            return m_target->SetMatrixTransform(matrix);
        }

        HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* matrix) noexcept override
        {
            return m_target->GetMatrixTransform(matrix);
        }

        UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() noexcept override
        {
            return m_target->GetCurrentBackBufferIndex();
        }

        HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE colorSpace, UINT* support) noexcept override
        {
            return m_target->CheckColorSpaceSupport(colorSpace, support);
        }

        HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE colorSpace) noexcept override
        {
            return m_target->SetColorSpace1(colorSpace);
        }

        HRESULT STDMETHODCALLTYPE ResizeBuffers1(
            UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags, const UINT* nodeMasks, IUnknown* const* presentQueues
        ) noexcept override
        {
            return m_target->ResizeBuffers1(count, width, height, format, flags, nodeMasks, presentQueues);
        }

        HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* metadata) noexcept override
        {
            return m_target->SetHDRMetaData(type, size, metadata);
        }

      private:
        d3d12::Com<IDXGISwapChain4> m_target;
        Failure m_failure = Failure::None;
        std::atomic<ULONG> m_references = 1;
    };

    D3D12SwapchainProxy::D3D12SwapchainProxy(d3d12::SwapchainNative& native) : m_native(native)
    {
        d3d12::Com<IDXGISwapChain4> target;
        REQUIRE(SUCCEEDED(native.swapchain->QueryInterface(IID_PPV_ARGS(target.put()))));
        m_proxy = d3d12::Com<Proxy>(new Proxy(std::move(target)));

        m_original = std::move(native.swapchain);
        m_proxy->AddRef();
        native.swapchain = d3d12::Com<IDXGISwapChain3>(m_proxy.get());
    }

    D3D12SwapchainProxy::~D3D12SwapchainProxy()
    {
        m_native.swapchain = std::move(m_original);
    }

    void D3D12SwapchainProxy::setFailure(Failure failure)
    {
        m_proxy->setFailure(failure);
    }

    size_t D3D12SwapchainProxy::resizeCalls() const
    {
        return m_proxy->resizeCalls;
    }
} // namespace rojoRHI::test
