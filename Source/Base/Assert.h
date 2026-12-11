//----------------------------------------------------------------------------------------------------------------------
/// @file Assert.h
/// @brief Defines the valid-usage check of non-Release builds, the private logging macros and their path to the public message callback.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstdlib>
#include <format>
#include <string_view>

namespace rojoRHI::base {
    void emitMessage(MessageSeverity severity, std::string_view message);

    // Reaches stderr even when a callback is installed, so an abort that follows never loses its reason.
    void emitFatal(std::string_view message);

    // Per thread; VU-rojo-core-0008 reads it.
    bool insideMessageCallback();
} // namespace rojoRHI::base

#define ROJORHI_LOG_INFO(...) ::rojoRHI::base::emitMessage(::rojoRHI::MessageSeverity::Info, std::format(__VA_ARGS__))
#define ROJORHI_LOG_WARN(...) ::rojoRHI::base::emitMessage(::rojoRHI::MessageSeverity::Warning, std::format(__VA_ARGS__))
#define ROJORHI_LOG_ERROR(...) ::rojoRHI::base::emitMessage(::rojoRHI::MessageSeverity::Error, std::format(__VA_ARGS__))
#define ROJORHI_LOG_FATAL(...) ::rojoRHI::base::emitFatal(std::format(__VA_ARGS__))

#ifndef NDEBUG
// Reports "<id>: <text>" to the message callback and to stderr, then aborts. `cond` is evaluated once.
#define ROJORHI_VU(cond, id, ...)                                                                                                                              \
    do                                                                                                                                                         \
    {                                                                                                                                                          \
        if (!(cond))                                                                                                                                           \
        {                                                                                                                                                      \
            ::rojoRHI::base::emitFatal(std::format("{}: {}", id, std::format(__VA_ARGS__)));                                                                   \
            std::abort();                                                                                                                                      \
        }                                                                                                                                                      \
    } while (0)
#else
// Release evaluates neither the condition nor the message arguments.
#define ROJORHI_VU(cond, id, ...) ((void)0)
#endif

#ifndef NDEBUG
// For the library's own invariants, never a rule a caller can break.
#define ROJORHI_INTERNAL_ASSERT(cond, msg)                                                                                                                     \
    do                                                                                                                                                         \
    {                                                                                                                                                          \
        if (!(cond))                                                                                                                                           \
        {                                                                                                                                                      \
            ::rojoRHI::base::emitFatal(std::format("internal error: {} ({}:{})", msg, __FILE__, __LINE__));                                                    \
            std::abort();                                                                                                                                      \
        }                                                                                                                                                      \
    } while (0)
#else
#define ROJORHI_INTERNAL_ASSERT(cond, msg) ((void)0)
#endif
