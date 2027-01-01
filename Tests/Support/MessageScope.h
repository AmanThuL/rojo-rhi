//----------------------------------------------------------------------------------------------------------------------
/// @file MessageScope.h
/// @brief Routes RojoRHI messages through a permanent sink so listener data may end when a scope does.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <mutex>
#include <string_view>

namespace rojoRHI::test {
    // Installs a message listener for its lifetime through a sink that is never destroyed. One scope may live at a time.
    class MessageScope
    {
      public:
        MessageScope(MessageCallback callback, void* user)
        {
            Sink& target = sink();
            {
                const std::lock_guard lock(target.mutex);
                target.callback = callback;
                target.user = user;
            }
            setMessageCallback(&forward, &target);
        }

        MessageScope(const MessageScope&) = delete;
        MessageScope& operator=(const MessageScope&) = delete;

        ~MessageScope()
        {
            // Detach before clearing so new messages take the default sink instead of entering the lock.
            // Once cleared, a thread that copied the forwarder either already ran, finds no listener,
            // or reaches the listener of a scope that has begun since, which is alive.
            setMessageCallback(nullptr, nullptr);
            Sink& target = sink();
            const std::lock_guard lock(target.mutex);
            target.callback = nullptr;
            target.user = nullptr;
        }

        // Calls the forwarder directly with the sink, simulating a thread that copied it before the scope ended.
        static void deliverLate(MessageSeverity severity, std::string_view message)
        {
            forward(severity, message, &sink());
        }

      private:
        struct Sink
        {
            std::mutex mutex;
            MessageCallback callback = nullptr;
            void* user = nullptr;
        };

        static Sink& sink()
        {
            // Never destroyed because a thread that copied the callback before teardown may still call the forwarder at exit.
            static Sink& instance = *new Sink();
            return instance;
        }

        static void forward(MessageSeverity severity, std::string_view message, void* user)
        {
            auto& target = *static_cast<Sink*>(user);
            // Hold the lock across the call so destruction cannot return while the listener runs or uses its user data.
            const std::lock_guard lock(target.mutex);
            if (target.callback != nullptr)
            {
                target.callback(severity, message, target.user);
            }
        }
    };
} // namespace rojoRHI::test
