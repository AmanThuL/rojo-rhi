//----------------------------------------------------------------------------------------------------------------------
/// @file RequireCreated.h
/// @brief Checks creation results and reports the device or resource creation error to Catch2.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Support/Death.h"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string_view>

namespace rojoRHI::test {
    template<class T> T requireCreated(const Result<T>& created, std::string_view object)
    {
        if (!created)
        {
            // A REQUIRE in a death-test child never reaches the parent, so the child reports the setup failure instead.
            if (isDeathChild())
            {
                failDeathSetup(
                    std::format("{} creation failed with error category {}: {}", object, static_cast<int>(created.error().category), created.error().message)
                );
            }
            INFO(object << " creation failed with error category " << static_cast<int>(created.error().category) << " and message " << created.error().message);
            REQUIRE(created.has_value());
        }
        return *created;
    }

    // Checks a setup condition: Catch2's REQUIRE in the parent, a setup failure in a death-test child, where a REQUIRE never reaches the parent.
    inline void requireSetup(bool condition, std::string_view what)
    {
        if (!condition)
        {
            if (isDeathChild())
            {
                failDeathSetup(what);
            }
            INFO(what);
            REQUIRE(condition);
        }
    }
} // namespace rojoRHI::test
