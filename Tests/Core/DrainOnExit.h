//----------------------------------------------------------------------------------------------------------------------
/// @file DrainOnExit.h
/// @brief Drains a stack-built device core when a test scope ends, so a failed check does not leave it live.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Core/DeviceCore.h"

namespace rojoRHI::test {
    // Drains a stack-built core on scope exit, so a failed REQUIRE does not leave it live for ~DeviceCore to assert on. It
    // is for cores whose cases acquire no command lists: a case that acquires one and fails with it unsubmitted aborts on
    // VU-rojo-device-0005, which names the cause. Nor is it for a validating core whose case leaves Compute or Copy work
    // unjoined to Graphics in the open frame: ending that frame aborts on VU-rojo-device-0006.
    struct DrainOnExit
    {
        core::DeviceCore& target;

        explicit DrainOnExit(core::DeviceCore& target) : target(target)
        {
        }
        DrainOnExit(const DrainOnExit&) = delete;
        DrainOnExit& operator=(const DrainOnExit&) = delete;

        ~DrainOnExit()
        {
            if (target.frameOpen())
            {
                target.endFrame();
            }
            target.beginDestroy();
        }
    };
} // namespace rojoRHI::test
