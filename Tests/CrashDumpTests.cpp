//----------------------------------------------------------------------------------------------------------------------
/// @file CrashDumpTests.cpp
/// @brief Checks that a fault nothing handles leaves one minidump of the Windows test process, and a handled one none.
//----------------------------------------------------------------------------------------------------------------------

#if defined(_WIN32)

#include "Support/Death.h"

#include <catch2/catch_test_macros.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {
    constexpr const char* kWritten = "rojorhi: minidump written to ";
    // What Catch2 reports for an access violation.
    constexpr const char* kReported = "SIGSEGV - Segmentation violation signal";
    constexpr const wchar_t* kVariable = L"ROJORHI_TEST_DUMP_DIR";

    // In the parent, an empty directory named to the child through the variable, which is restored and the directory removed
    // on the way out. The child runs the case from its top and keeps the directory it inherited.
    class DumpDirectory
    {
      public:
        DumpDirectory()
        {
            if (rojoRHI::test::isDeathChild())
            {
                return;
            }
            mPath = std::filesystem::temp_directory_path() / ("rojorhi-dump-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
            REQUIRE(std::filesystem::create_directory(mPath));
            std::array<wchar_t, 32768> previous{};
            const DWORD length = GetEnvironmentVariableW(kVariable, previous.data(), static_cast<DWORD>(previous.size()));
            mHadPrevious = length > 0 && length < previous.size();
            mPrevious = previous.data();
            REQUIRE(SetEnvironmentVariableW(kVariable, mPath.c_str()) != FALSE);
        }

        ~DumpDirectory()
        {
            if (mPath.empty())
            {
                return;
            }
            SetEnvironmentVariableW(kVariable, mHadPrevious ? mPrevious.c_str() : nullptr);
            std::error_code ignored;
            std::filesystem::remove_all(mPath, ignored);
        }

        DumpDirectory(const DumpDirectory&) = delete;
        DumpDirectory& operator=(const DumpDirectory&) = delete;

        std::vector<std::filesystem::path> dumps() const
        {
            std::vector<std::filesystem::path> found;
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(mPath))
            {
                if (entry.path().extension() == ".dmp")
                {
                    found.push_back(entry.path());
                }
            }
            return found;
        }

      private:
        std::filesystem::path mPath;
        std::wstring mPrevious;
        bool mHadPrevious = false;
    };

    void writeThroughNull()
    {
        volatile int* address = nullptr;
        *address = 1;
    }

    // Catch2 reports on standard output, which the death helper discards, so a child sends it into the captured standard
    // error, where the parent can require the report after the dump line.
    void captureReport()
    {
        if (_dup2(_fileno(stderr), _fileno(stdout)) != 0)
        {
            rojoRHI::test::failDeathSetup("standard output could not be sent to standard error");
        }
    }

    // Apart from any object with a destructor, which a frame with __try cannot hold.
    void handleOwnFault()
    {
        __try
        {
            writeThroughNull();
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    void requireOneDump(const DumpDirectory& directory)
    {
        const std::vector<std::filesystem::path> dumps = directory.dumps();
        REQUIRE(dumps.size() == 1);
        std::ifstream file(dumps.front(), std::ios::binary);
        std::array<char, 4> signature{};
        REQUIRE(file.read(signature.data(), signature.size()).good());
        CHECK(std::string(signature.data(), signature.size()) == "MDMP");
    }
} // namespace

TEST_CASE("an unhandled access violation leaves one minidump", "[contract][death]")
{
    const DumpDirectory directory;
    ROJORHI_EXPECT_ABORT_IN_ORDER(kWritten, kReported, [] {
        captureReport();
        writeThroughNull();
    });
    requireOneDump(directory);
}

TEST_CASE("an unhandled fault on another thread leaves one minidump", "[contract][death]")
{
    const DumpDirectory directory;
    ROJORHI_EXPECT_ABORT_IN_ORDER(kWritten, kReported, [] {
        captureReport();
        std::thread(writeThroughNull).join();
    });
    requireOneDump(directory);
}

TEST_CASE("a fault its own frame handles leaves no minidump, nor does the abort after it", "[contract][death]")
{
    const DumpDirectory directory;
    ROJORHI_EXPECT_ABORT_WITHOUT("test.fault.handled", kWritten, [] {
        handleOwnFault();
        std::fputs("test.fault.handled\n", stderr);
        std::abort();
    });
    CHECK(directory.dumps().empty());
}

#endif // _WIN32
