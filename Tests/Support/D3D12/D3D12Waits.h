//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Waits.h
/// @brief Declares the finite timeout a D3D12 case waits for its own GPU work with.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <cstdint>

namespace rojoRHI::test {
    // A case that counts messages and waits on long GPU work waits with this timeout and fails when the wait returns
    // false. An endless wait (UINT64_MAX) logs a warning after every 10 s slice, which such a case reads as a failure on a
    // slow adapter such as WARP (#587). A finite wait logs none, and a hang fails the case in 120 s.
    inline constexpr uint64_t kCaseWaitNs = 120'000'000'000;
} // namespace rojoRHI::test
