//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanApi.h
/// @brief Includes the pinned Vulkan headers without prototypes: every function is reached through a loaded table.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#if defined(_WIN32)
#include <windows.h>

// vulkan_win32.h needs the Win32 types from windows.h.
#include <vulkan/vulkan_win32.h>
#elif defined(__ANDROID__)
// vulkan_android.h declares ANativeWindow itself: the backend hands the pointer to Vulkan and calls no function on it.
#include <vulkan/vulkan_android.h>
#endif

// Defined where the backend presents: the platforms whose window surfaces it creates.
#if defined(_WIN32) || defined(__ANDROID__)
#define ROJORHI_VULKAN_PRESENTS
#endif
