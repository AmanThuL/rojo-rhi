//----------------------------------------------------------------------------------------------------------------------
/// @file CrashDump.cpp
/// @brief Writes a minidump of the test process when a fatal structured exception goes unhandled on Windows.
//----------------------------------------------------------------------------------------------------------------------

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <dbghelp.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

namespace {
    // Catch2 reports a fault from the top-level filter (SetUnhandledExceptionFilter) that it installs around each test case
    // body, so a filter installed before the run would be reached only after that report. The vectored handler here sees a
    // fatal code first and only puts the dump filter on top: it writes nothing, because a frame may still handle the
    // exception, as drivers and debug layers do. The dump filter runs for an unhandled exception alone, writes the dump and
    // passes on to the filter it displaced, which is Catch2's while a case runs.

    decltype(&MiniDumpWriteDump) gWriteDump = nullptr;
    wchar_t gDirectory[MAX_PATH]{};
    // gNext is the filter the dump filter displaced. gLock makes installing the dump filter and storing it one step, so a
    // fault on another thread cannot reach the dump filter and find the predecessor not yet stored.
    SRWLOCK gLock = SRWLOCK_INIT;
    LPTOP_LEVEL_EXCEPTION_FILTER gNext = nullptr;
    std::atomic<DWORD> gWriter = 0;
    INIT_ONCE gOnce = INIT_ONCE_STATIC_INIT;

    // The longest name writeDump gives a file, with its separator and terminator.
    constexpr wchar_t kLongestName[] = L"\\RojoRHITests-4294967295-00000000T000000Z-3.dmp";

    // The codes Catch2 reports as fatal.
    bool isFatal(DWORD code)
    {
        return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
               code == EXCEPTION_INT_DIVIDE_BY_ZERO;
    }

    // Writes past the CRT and its locks, which the faulting thread may hold.
    void printLine(const char* text)
    {
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), text, static_cast<DWORD>(strlen(text)), &written, nullptr);
    }

    struct Fault
    {
        EXCEPTION_POINTERS* exception;
        DWORD thread;
    };

    // Static buffers and no heap: the fault may have left the heap corrupt or the stack exhausted.
    DWORD WINAPI writeDump(void* parameter)
    {
        const Fault& fault = *static_cast<const Fault*>(parameter);
        SYSTEMTIME now{};
        GetSystemTime(&now);
        static wchar_t path[MAX_PATH]{};
        HANDLE file = INVALID_HANDLE_VALUE;
        DWORD openError = ERROR_SUCCESS;
        // Machines that share the directory can fault with one pid in one second, so a taken name gets a suffix.
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            wchar_t suffix[4]{};
            if (attempt > 0)
            {
                _snwprintf_s(suffix, _TRUNCATE, L"-%d", attempt);
            }
            _snwprintf_s(
                path,
                _TRUNCATE,
                L"%ls\\RojoRHITests-%lu-%04u%02u%02uT%02u%02u%02uZ%ls.dmp",
                gDirectory,
                GetCurrentProcessId(),
                now.wYear,
                now.wMonth,
                now.wDay,
                now.wHour,
                now.wMinute,
                now.wSecond,
                suffix
            );
            file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            openError = file == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
            if (openError != ERROR_FILE_EXISTS)
            {
                break;
            }
        }
        if (file == INVALID_HANDLE_VALUE)
        {
            char line[96]{};
            _snprintf_s(line, _TRUNCATE, "rojorhi: no minidump, its file could not be created, error %lu\n", openError);
            printLine(line);
            return 0;
        }

        MINIDUMP_EXCEPTION_INFORMATION information{ fault.thread, fault.exception, FALSE };
        const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
        const BOOL wrote = gWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, &information, nullptr, nullptr);
        const DWORD error = GetLastError();
        CloseHandle(file);

        static char utf8[3 * MAX_PATH]{};
        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
        static char line[sizeof(utf8) + 80]{};
        if (wrote)
        {
            _snprintf_s(line, _TRUNCATE, "rojorhi: minidump written to %s\n", utf8);
        }
        else
        {
            DeleteFileW(path);
            _snprintf_s(line, _TRUNCATE, "rojorhi: no minidump, MiniDumpWriteDump failed with 0x%08lx\n", error);
        }
        printLine(line);
        return 0;
    }

    // MiniDumpWriteDump runs on a thread of its own: an overflowed stack has no room for it, and it describes the faulting
    // thread only from outside. The faulting thread waits without a timeout, so the exception record and context the writer
    // points at stay valid until it ends; a write that never ends is for the watchdog around the run to kill.
    void writeOnOwnThread(Fault& fault)
    {
        DWORD writer = 0;
        const HANDLE thread = CreateThread(nullptr, 0, writeDump, &fault, CREATE_SUSPENDED, &writer);
        if (thread == nullptr)
        {
            printLine("rojorhi: no minidump, its thread could not be created\n");
            return;
        }
        gWriter = writer;
        if (ResumeThread(thread) == static_cast<DWORD>(-1))
        {
            printLine("rojorhi: no minidump, its thread could not be resumed\n");
        }
        else if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0)
        {
            printLine("rojorhi: the minidump may be incomplete, the wait for its writer failed\n");
        }
        CloseHandle(thread);
    }

    LONG WINAPI dumpThenPassOn(EXCEPTION_POINTERS* exception)
    {
        // A second entry on one thread means the displaced filters lead back here, so it ends the chain. A fault of the
        // writer itself must not wait for itself.
        thread_local bool entered = false;
        if (entered || GetCurrentThreadId() == gWriter)
        {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        entered = true;
        if (isFatal(exception->ExceptionRecord->ExceptionCode))
        {
            // One dump a process; a second faulting thread waits here until it is written.
            BOOL pending = FALSE;
            if (InitOnceBeginInitialize(&gOnce, 0, &pending, nullptr) && pending)
            {
                static Fault fault{};
                fault = { exception, GetCurrentThreadId() };
                writeOnOwnThread(fault);
                InitOnceComplete(&gOnce, 0, nullptr);
            }
        }
        // Released before the call: the predecessor runs Catch2's report.
        AcquireSRWLockShared(&gLock);
        const LPTOP_LEVEL_EXCEPTION_FILTER next = gNext;
        ReleaseSRWLockShared(&gLock);
        const LONG result = next != nullptr ? next(exception) : EXCEPTION_CONTINUE_SEARCH;
        entered = false;
        return result;
    }

    LONG CALLBACK armOnFatal(EXCEPTION_POINTERS* exception)
    {
        if (isFatal(exception->ExceptionRecord->ExceptionCode))
        {
            AcquireSRWLockExclusive(&gLock);
            const LPTOP_LEVEL_EXCEPTION_FILTER displaced = SetUnhandledExceptionFilter(dumpThenPassOn);
            if (displaced != dumpThenPassOn)
            {
                gNext = displaced;
            }
            ReleaseSRWLockExclusive(&gLock);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // The working directory stands in only for a variable that is absent or empty: a dump holds process memory, which must
    // not land where the run did not ask.
    bool chooseDirectory()
    {
        constexpr const wchar_t* kVariable = L"ROJORHI_TEST_DUMP_DIR";
        std::wstring chosen = L".";
        // The size counts the terminator, so it is 1 for an empty value and 0 for an absent one.
        const DWORD size = GetEnvironmentVariableW(kVariable, nullptr, 0);
        if (size > 1)
        {
            chosen.resize(size);
            const DWORD length = GetEnvironmentVariableW(kVariable, chosen.data(), size);
            if (length == 0 || length >= size)
            {
                printLine("rojorhi: no minidumps, ROJORHI_TEST_DUMP_DIR could not be read\n");
                return false;
            }
            chosen.resize(length);
        }

        const DWORD full = GetFullPathNameW(chosen.c_str(), MAX_PATH, gDirectory, nullptr);
        if (full + std::size(kLongestName) > MAX_PATH)
        {
            printLine("rojorhi: no minidumps, the dump directory's path leaves no room for a file name within MAX_PATH\n");
            return false;
        }
        CreateDirectoryW(gDirectory, nullptr);
        const DWORD attributes = GetFileAttributesW(gDirectory);
        if (full == 0 || attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
        {
            printLine("rojorhi: no minidumps, the dump directory is not a directory and cannot be made one\n");
            return false;
        }
        return true;
    }

    // dbghelp.dll is loaded and the directory chosen now, so a fault does neither.
    bool installCrashDump()
    {
        const HMODULE library = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library == nullptr)
        {
            return false;
        }
        gWriteDump = reinterpret_cast<decltype(gWriteDump)>(GetProcAddress(library, "MiniDumpWriteDump"));
        if (gWriteDump == nullptr || !chooseDirectory())
        {
            return false;
        }
        return AddVectoredExceptionHandler(0, armOnFatal) != nullptr;
    }

    // Runs while the test executable starts, before Catch2 runs any case.
    [[maybe_unused]] const bool kCrashDumpInstalled = installCrashDump();
} // namespace

#endif // _WIN32
