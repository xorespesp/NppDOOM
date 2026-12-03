#pragma once
#include "logger.hh"

#include <cassert>
#include <concepts>
#include <exception>
#include <functional>
#include <string_view>
#include <type_traits>

namespace nppdoom
{
    // Stops exceptions from leaving code that C calls, such as Win32 callbacks and DLL exports.
    // Each one is logged, then passed to `handler`.
    class exception_guard final
    {
    public:
        using handler_type = void (*)(std::string_view where, std::string_view what) noexcept;

    public:
        explicit constexpr exception_guard(const handler_type handler) noexcept : _handler{ handler }
        {
            assert(handler && "an exception guard needs a handler");
        }

        // Call only inside a catch block.
        void report_exception(const std::string_view where, const std::exception_ptr& exception) const noexcept
        {
            assert(exception && "pass std::current_exception() inside a catch block");
            if (!exception) { return; }     // nothing failed

            try { std::rethrow_exception(exception); }
            catch (const std::exception& e) { this->_report(where, e.what()); }
            catch (...) { this->_report(where, "unknown exception"); }
        }

        template <class Fn>
            requires std::invocable<Fn&>
        std::invoke_result_t<Fn&> invoke(const std::string_view where, std::invoke_result_t<Fn&> fallback, Fn&& fn) const noexcept
        {
            try { return std::invoke(fn); }
            catch (...) { this->report_exception(where, std::current_exception()); return fallback; }
        }

        template <class Fn>
            requires std::invocable<Fn&> && std::is_void_v<std::invoke_result_t<Fn&>>
        void invoke(const std::string_view where, Fn&& fn) const noexcept
        {
            try { std::invoke(fn); }
            catch (...) { this->report_exception(where, std::current_exception()); }
        }

    private:
        void _report(const std::string_view where, const std::string_view what) const noexcept
        {
            try { NPPDOOM_LOG_ERROR("exception in {}: {}", where, what); } catch (...) {}
            _handler(where, what);
        }

    private:
        handler_type _handler;
    };

    // Gets every exception that `kGlobalExceptionGuard` catches, after it is logged. The plugin defines it.
    void global_exception_guard_handler(std::string_view where, std::string_view what) noexcept;

    // Guards every entry point that Notepad++, Windows or the engine calls through C.
    inline constexpr exception_guard kGlobalExceptionGuard{ &global_exception_guard_handler };

} // namespace
