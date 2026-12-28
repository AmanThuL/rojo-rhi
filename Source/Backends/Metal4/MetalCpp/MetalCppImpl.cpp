//----------------------------------------------------------------------------------------------------------------------
/// @file MetalCppImpl.cpp
/// @brief Emits the single metal-cpp implementation translation unit the Metal 4 backend links.
//----------------------------------------------------------------------------------------------------------------------
// Exactly one TU must emit metal-cpp's Objective-C class and selector tables. MTL4 uses the
// MTL_PRIVATE_IMPLEMENTATION gate; defining these macros elsewhere violates the ODR.
#include <TargetConditionals.h>

#if defined(ROJORHI_METAL_CONFIGURED_SDK)
#if ROJORHI_METAL_CONFIGURED_SDK == 2 && !TARGET_OS_SIMULATOR
#if TARGET_OS_OSX
#error "RojoRHI was configured for iphonesimulator, but this build targets macOS; use one build folder for each."
#else
#error "RojoRHI was configured for iphonesimulator, but this build targets iphoneos; use one build folder for each."
#endif
#elif ROJORHI_METAL_CONFIGURED_SDK == 1 && (TARGET_OS_SIMULATOR || !TARGET_OS_IOS)
#if TARGET_OS_SIMULATOR
#error "RojoRHI was configured for iphoneos, but this build targets iphonesimulator; use one build folder for each."
#else
#error "RojoRHI was configured for iphoneos, but this build targets macOS; use one build folder for each."
#endif
#elif ROJORHI_METAL_CONFIGURED_SDK == 0 && !TARGET_OS_OSX
#if TARGET_OS_SIMULATOR
#error "RojoRHI was configured for macosx, but this build targets iphonesimulator; use one build folder for each."
#else
#error "RojoRHI was configured for macosx, but this build targets iphoneos; use one build folder for each."
#endif
#endif
#endif

#define NS_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION
#if !TARGET_OS_SIMULATOR
#define MTLFX_PRIVATE_IMPLEMENTATION
#endif

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#if !TARGET_OS_SIMULATOR
#include <MetalFX/MetalFX.hpp>
#endif
#include <QuartzCore/QuartzCore.hpp>
