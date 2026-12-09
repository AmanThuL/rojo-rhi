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
#endif
