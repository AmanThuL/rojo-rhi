//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12SwapchainProxy.h
/// @brief Declares a scoped proxy for observing and injecting D3D12 swapchain resize failures.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "D3D12Common.h"

#include <dxgi1_6.h>

#include <cstddef>

namespace rojoRHI::d3d12 {
    struct SwapchainNative;
} // namespace rojoRHI::d3d12

namespace rojoRHI::test {
    // The swapchain must outlive the guard. The test thread alone uses it while the proxy is installed.
    class D3D12SwapchainProxy
    {
      public:
        enum class Failure
        {
            None,
            ResizeBuffers,
            GetBuffer,
        };

        explicit D3D12SwapchainProxy(d3d12::SwapchainNative& native);
        ~D3D12SwapchainProxy();

        D3D12SwapchainProxy(const D3D12SwapchainProxy&) = delete;
        D3D12SwapchainProxy& operator=(const D3D12SwapchainProxy&) = delete;

        void setFailure(Failure failure);
        size_t resizeCalls() const;

      private:
        class Proxy;

        d3d12::SwapchainNative& m_native;
        d3d12::Com<IDXGISwapChain3> m_original;
        d3d12::Com<Proxy> m_proxy;
    };
} // namespace rojoRHI::test
