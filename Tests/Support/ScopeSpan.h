//----------------------------------------------------------------------------------------------------------------------
/// @file ScopeSpan.h
/// @brief Declares the check of a scope inside a render pass: a time within its pass's, or zero in both fields.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

namespace rojoRHI::test {
    // A scope's interval on its queue's clock, in milliseconds.
    struct ScopeSpan
    {
        double begin = 0.0;
        double end = 0.0;
    };

    inline ScopeSpan spanOf(const ScopeTiming& timing)
    {
        return ScopeSpan{ .begin = timing.gpuBeginMilliseconds, .end = timing.gpuBeginMilliseconds + timing.gpuMilliseconds };
    }

    // What the comparisons below allow: 1e-6 ms, which is 1 ns. A begin and a duration are each converted from ticks to a
    // double on their own and an end is their sum, so a scope that ends with its pass can differ from the pass's end in the
    // last digits of the value, about 1e-9 ms for a queue some hours old. One nanosecond covers that. It is below a tick of
    // Metal 4's clock, about 42 ns on the Apple M4 Pro, and no more than one tick of a clock that counts nanoseconds.
    inline constexpr double kScopeRounding = 1e-6;

    // Zero in both fields: how chapter 14 reports a scope a backend leaves untimed.
    inline bool scopeUntimed(ScopeSpan scope)
    {
        return scope.begin == 0.0 && scope.end == 0.0;
    }

    // A time: finite, begun above zero, ending no earlier than it began, and inside the pass's interval, which is finite,
    // begun above zero and ends no earlier than it began.
    inline bool scopeWithin(ScopeSpan scope, ScopeSpan pass)
    {
        return std::isfinite(scope.begin) && std::isfinite(scope.end) && scope.begin > 0.0 && scope.end >= scope.begin && std::isfinite(pass.begin) &&
               std::isfinite(pass.end) && pass.begin > 0.0 && pass.end >= pass.begin && scope.begin >= pass.begin - kScopeRounding &&
               scope.end <= pass.end + kScopeRounding;
    }

    // What every pass reports whatever its scopes do: a finite begin above zero and a finite duration, not negative.
    inline void checkPassTimed(const ScopeTiming& pass)
    {
        INFO("pass " << pass.label);
        CHECK(std::isfinite(pass.gpuBeginMilliseconds));
        CHECK(pass.gpuBeginMilliseconds > 0.0);
        CHECK(std::isfinite(pass.gpuMilliseconds));
        CHECK(pass.gpuMilliseconds >= 0.0);
    }

    // Chapter 14: a scope inside a render pass either reports a time within its pass's or, left untimed by the backend,
    // zero in both fields. Anything else, a bare non-negative duration included, fails.
    inline void checkScopeInPass(ScopeSpan scope, ScopeSpan pass)
    {
        INFO("scope " << scope.begin << " to " << scope.end << " ms, pass " << pass.begin << " to " << pass.end << " ms");
        CHECK((scopeUntimed(scope) || scopeWithin(scope, pass)));
    }

    inline void checkScopeInPass(const ScopeTiming& scope, const ScopeTiming& pass)
    {
        INFO("scope " << scope.label << " in pass " << pass.label);
        checkScopeInPass(spanOf(scope), spanOf(pass));
    }
} // namespace rojoRHI::test
