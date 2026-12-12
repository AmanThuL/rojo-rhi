#include <rojoRHI/RHI.h>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("the version macros name interface 1.3.1", "[contract]")
{
    STATIC_REQUIRE(ROJORHI_VERSION_MAJOR == 1);
    STATIC_REQUIRE(ROJORHI_VERSION_MINOR == 3);
    STATIC_REQUIRE(ROJORHI_VERSION_PATCH == 1);
}
