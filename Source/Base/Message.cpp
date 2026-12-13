//----------------------------------------------------------------------------------------------------------------------
/// @file Message.cpp
/// @brief Implements the process-wide message callback and its stderr default.
//----------------------------------------------------------------------------------------------------------------------

#include "Base/Assert.h"

#include <cstdio>
#include <mutex>
#include <string>

#ifndef NDEBUG
#include <algorithm>
#include <iterator>
#endif

namespace rojoRHI {
    namespace {
        std::mutex gSinkMutex;
        MessageCallback gCallback = nullptr;
        void* gUser = nullptr;
        thread_local bool gInsideCallback = false;

        const char* severityTag(MessageSeverity severity)
        {
            switch (severity)
            {
            case MessageSeverity::Info: return "info";
            case MessageSeverity::Warning: return "warning";
            case MessageSeverity::Error: return "error";
            }
            return "info";
        }

        void writeDefault(MessageSeverity severity, std::string_view message)
        {
            std::string line = "[RHI] [";
            line += severityTag(severity);
            line += "] ";
            line.append(message);
            line += '\n';
            std::fputs(line.c_str(), stderr);
            std::fflush(stderr);
        }

        bool deliverMessage(MessageSeverity severity, std::string_view message)
        {
            MessageCallback callback = nullptr;
            void* user = nullptr;
            {
                const std::lock_guard<std::mutex> lock(gSinkMutex);
                callback = gCallback;
                user = gUser;
            }

            // A message emitted from inside the callback goes to the default sink: routing it back would re-enter the callback.
            if (callback != nullptr && !gInsideCallback)
            {
                gInsideCallback = true;
                callback(severity, message, user);
                gInsideCallback = false;
                return true;
            }
            writeDefault(severity, message);
            return false;
        }

#ifndef NDEBUG
        struct ValidUsageEntry
        {
            std::string_view id;
            std::string_view statement;
            std::string_view fix;
            std::string_view where;
        };

        // Generated from docs/spec/, sorted by identifier.
#include "Base/ValidUsageTable.inc"

        constexpr bool validUsageTableIsSorted()
        {
            for (std::size_t i = 1; i < std::size(kValidUsageTable); ++i)
            {
                if (!(kValidUsageTable[i - 1].id < kValidUsageTable[i].id))
                {
                    return false;
                }
            }
            return true;
        }

        static_assert(validUsageTableIsSorted(), "kValidUsageTable must be strictly sorted by id: regenerate it from docs/spec/");

        const ValidUsageEntry* findValidUsage(std::string_view id)
        {
            const auto first = std::begin(kValidUsageTable);
            const auto last = std::end(kValidUsageTable);
            const auto it = std::lower_bound(first, last, id, [](const ValidUsageEntry& entry, std::string_view key) { return entry.id < key; });
            return (it != last && it->id == id) ? &*it : nullptr;
        }
#endif
    } // namespace

    void setMessageCallback(MessageCallback callback, void* user) noexcept
    {
        ROJORHI_VU(!base::insideMessageCallback(), "VU-rojo-core-0008", "setMessageCallback was called from inside a message callback");
        const std::lock_guard<std::mutex> lock(gSinkMutex);
        gCallback = callback;
        gUser = user;
    }

    namespace base {
        void emitMessage(MessageSeverity severity, std::string_view message)
        {
            deliverMessage(severity, message);
        }

        void emitFatal(std::string_view message)
        {
            // A callback may keep the message where an abort loses it, so standard error gets it too.
            if (deliverMessage(MessageSeverity::Error, message))
            {
                writeDefault(MessageSeverity::Error, message);
            }
        }

#ifndef NDEBUG
        std::string describeViolation(std::string_view id, std::string_view message)
        {
            std::string text;
            text.append(id).append(": ").append(message);
            const ValidUsageEntry* entry = findValidUsage(id);
            if (entry == nullptr)
            {
                text += "\n  (not in the reference)";
                return text;
            }
            text.append("\n  Rule: ").append(entry->statement);
            if (!entry->fix.empty())
            {
                text.append("\n  Fix: ").append(entry->fix);
            }
            text.append("\n  Read: ").append(entry->where);
            return text;
        }
#endif

        bool insideMessageCallback()
        {
            return gInsideCallback;
        }
    } // namespace base
} // namespace rojoRHI
