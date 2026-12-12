//----------------------------------------------------------------------------------------------------------------------
/// @file LiveKitDevices.cpp
/// @brief Reports live kit devices at case end, aborting when a passing or skipping case leaves one alive.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/PassKit.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

namespace rojoRHI::test {
    namespace {
        // Checks the live-kit registry at the end of every test case. A failing case may have unwound from a failed
        // assertion before finishing its kit, so its live kits are reported and forgotten without aborting to keep
        // that failure visible.
        class LiveKitDevices final : public Catch::EventListenerBase
        {
          public:
            using Catch::EventListenerBase::EventListenerBase;

            void testCaseEnded(const Catch::TestCaseStats& stats) override;
        };

        void LiveKitDevices::testCaseEnded(const Catch::TestCaseStats& stats)
        {
            if (stats.totals.assertions.failed > 0)
            {
                reportLiveKitDevices();
                forgetLiveKitDevices();
                return;
            }
            abortOnLiveKitDevices();
        }
    } // namespace
} // namespace rojoRHI::test

CATCH_REGISTER_LISTENER(rojoRHI::test::LiveKitDevices)
