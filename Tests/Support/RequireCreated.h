//----------------------------------------------------------------------------------------------------------------------
/// @file RequireCreated.h
/// @brief Checks creation results and reports the device or resource creation error to Catch2.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace rojoRHI::test {
    template<class T> T requireCreated(const Result<T>& created, std::string_view object)
    {
        if (!created)
        {
            INFO(object << " creation failed with error category " << static_cast<int>(created.error().category) << " and message " << created.error().message);
            REQUIRE(created.has_value());
        }
        return *created;
    }
} // namespace rojoRHI::test
