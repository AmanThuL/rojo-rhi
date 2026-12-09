//----------------------------------------------------------------------------------------------------------------------
/// @file WindowsSurface.cpp
/// @brief Provides shared hidden Win32 windows for presentation tests.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/Backend.h"

#if defined(ROJORHI_TEST_BACKEND_VULKAN)
#include "TestSeams.h"
#endif

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <array>
#include <cstdint>
#include <mutex>

namespace rojoRHI::test {
    namespace {
        constexpr uint32_t kSurfaceCount = 8;
        constexpr int kSurfaceSize = 256;
        constexpr const wchar_t* kSurfaceClass = L"RojoRHITestSurface";
    } // namespace

    // Each surface is a hidden window whose client area is 256 x 256, the extent a new swapchain takes, never shown, created
    // on first use and alive for the process.
    void* surface(uint32_t index)
    {
#if defined(ROJORHI_TEST_BACKEND_VULKAN)
        if (vulkan::sharedQueuesForced())
        {
            SKIP("Vulkan presentation needs a second queue in the graphics queue family, which has one");
        }
#endif
        if (index >= kSurfaceCount)
        {
            FAIL("the Windows test support has surfaces 0 to 7, and the case asked for surface " << index);
        }
        static std::mutex mutex;
        static bool registered = false;
        static std::array<HWND, kSurfaceCount> windows = {};
        const std::lock_guard lock(mutex);
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        if (!registered)
        {
            WNDCLASSEXW windowClass = {};
            windowClass.cbSize = static_cast<UINT>(sizeof(windowClass));
            windowClass.lpfnWndProc = DefWindowProcW;
            windowClass.hInstance = instance;
            windowClass.lpszClassName = kSurfaceClass;
            if (RegisterClassExW(&windowClass) == 0)
            {
                FAIL("RegisterClassExW for the test surfaces failed with error " << GetLastError());
            }
            registered = true;
        }
        if (windows[index] == nullptr)
        {
            // The window's size includes its frame, so it is grown by the frame the style adds around the client area.
            RECT frame{ 0, 0, kSurfaceSize, kSurfaceSize };
            if (AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0) == 0)
            {
                FAIL("AdjustWindowRectEx for the test surfaces failed with error " << GetLastError());
            }
            windows[index] = CreateWindowExW(
                0,
                kSurfaceClass,
                L"RojoRHI test surface",
                WS_OVERLAPPEDWINDOW,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                frame.right - frame.left,
                frame.bottom - frame.top,
                nullptr,
                nullptr,
                instance,
                nullptr
            );
            if (windows[index] == nullptr)
            {
                FAIL("CreateWindowExW for test surface " << index << " failed with error " << GetLastError());
            }
        }
        return windows[index];
    }
} // namespace rojoRHI::test
