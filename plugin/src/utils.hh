#pragma once
#include <Windows.h>
#include <mutex>
#include <array>
#include <cassert>
#include <exception>
#include <format>
#include <functional>
#include <memory>
#include <type_traits>
#include <string>
#include <string_view>
#include <source_location>
#include <filesystem>

#define _CALL_LOGGER(LEVEL, ...) \
        ::utils::simple_logger::instance().log( \
            std::source_location::current(), \
            LEVEL, \
            __VA_ARGS__ \
        )

#define LOG_TRACE(...)    _CALL_LOGGER(::utils::simple_logger::level::trace, __VA_ARGS__)
#define LOG_DEBUG(...)    _CALL_LOGGER(::utils::simple_logger::level::debug, __VA_ARGS__)
#define LOG_INFO(...)     _CALL_LOGGER(::utils::simple_logger::level::info, __VA_ARGS__)
#define LOG_WARN(...)     _CALL_LOGGER(::utils::simple_logger::level::warn, __VA_ARGS__)
#define LOG_ERROR(...)    _CALL_LOGGER(::utils::simple_logger::level::err, __VA_ARGS__)
#define LOG_CRITICAL(...) _CALL_LOGGER(::utils::simple_logger::level::critical, __VA_ARGS__)

namespace utils
{
    namespace string
    {
        // UTF-8 to UTF-16, invalid bytes becoming U+FFFD.
        static inline std::wstring utf8_to_wide(const std::u8string_view utf8)
        {
            std::wstring s;
            const auto* bytes = reinterpret_cast<const char*>(utf8.data());
            const int length = static_cast<int>(utf8.size());

            const int sz = ::MultiByteToWideChar(CP_UTF8, 0, bytes, length, nullptr, 0);
            if (sz > 0) {
                s.resize(static_cast<size_t>(sz));
                ::MultiByteToWideChar(CP_UTF8, 0, bytes, length, s.data(), sz);
            }

            return s;
        }

        // ANSI code page to UTF-16.
        static inline std::wstring ansi_to_wide(const std::string_view ansi)
        {
            std::wstring s;
            const int length = static_cast<int>(ansi.size());

            const int sz = ::MultiByteToWideChar(CP_ACP, 0, ansi.data(), length, nullptr, 0);
            if (sz > 0) {
                s.resize(static_cast<size_t>(sz));
                ::MultiByteToWideChar(CP_ACP, 0, ansi.data(), length, s.data(), sz);
            }

            return s;
        }

    } // namespace

    class simple_logger final {
    public:
        enum class level {
            trace,
            debug,
            info,
            warn,
            err,
            critical,
        };

    private:
        mutable std::mutex _mtx;

    private:
        simple_logger() = default;
        ~simple_logger() = default;
        simple_logger(const simple_logger&) = delete;
        simple_logger& operator= (const simple_logger&) = delete;

    public:
        static simple_logger& instance() {
            static simple_logger inst_{};
            return inst_;
        }

        template <typename... _Args>
        void log(
            const std::source_location& src_loc,
            const level lv,
            const std::format_string<_Args...> fmt,
            _Args&&... args)
        {
            this->write(src_loc, lv, std::format(fmt, std::forward<_Args>(args)...));
        }

        template <typename... _Args>
        void log(
            const std::source_location& src_loc,
            const level lv,
            const std::wformat_string<_Args...> fmt,
            _Args&&... args)
        {
            this->write(src_loc, lv, std::format(fmt, std::forward<_Args>(args)...));
        }

    private:
        static std::string_view file_name(const std::source_location& src_loc)
        {
            const std::string_view path{ src_loc.file_name() };
            return path.substr(path.find_last_of("/\\") + 1);
        }

        void write(
            const std::source_location& src_loc,
            const level /*lv*/,
            const std::string_view msg)
        {
            const std::string s = std::format("| {}:{} | TID 0x{:X} | {}\n", file_name(src_loc), src_loc.line(), ::GetCurrentThreadId(), msg);

            std::unique_lock lk{ _mtx };
            ::OutputDebugStringA(s.c_str());
        }

        void write(
            const std::source_location& src_loc,
            const level /*lv*/,
            const std::wstring_view msg)
        {
            const std::string_view file = file_name(src_loc);
            const std::wstring s = std::format(L"| {}:{} | TID 0x{:X} | {}\n"
                , std::wstring(file.begin(), file.end()) // Widening each byte is enough. (source file names are ASCII)
                , src_loc.line()
                , ::GetCurrentThreadId()
                , msg
            );

            std::unique_lock lk{ _mtx };
            ::OutputDebugStringW(s.c_str());
        }

    }; // class

    // Keeps exceptions from leaving code called through C, and reports each one it stops to `handler`.
    // No exception may unwind through the C caller of a Win32 callback, C API callback or DLL export.
    struct exception_guard final {
    public:
        using handler_type = void (*)(std::string_view where, std::string_view what) noexcept;

    public:
        // Call only inside a catch block.
        void report_exception(const std::string_view where, const std::exception_ptr& exception) const noexcept
        {
            assert(exception && "pass std::current_exception() inside a catch block");
            if (!exception) { return; }     // nothing failed

            try { std::rethrow_exception(exception); }
            catch (const std::exception& e) { handler(where, e.what()); }
            catch (...) { handler(where, "unknown exception"); }
        }

        template <class Fn>
        std::invoke_result_t<Fn&> invoke(const std::string_view where, std::invoke_result_t<Fn&> fallback, Fn&& fn) const noexcept
        {
            try { return std::invoke(fn); }
            catch (...) { report_exception(where, std::current_exception()); return fallback; }
        }

        template <class Fn>
            requires std::is_void_v<std::invoke_result_t<Fn&>>
        void invoke(const std::string_view where, Fn&& fn) const noexcept
        {
            try { std::invoke(fn); }
            catch (...) { report_exception(where, std::current_exception()); }
        }

    public:
        handler_type handler{ [](const std::string_view where, const std::string_view what) noexcept {
            try { LOG_ERROR("exception in {}: {}", where, what); } catch (...) {}
        } };
    };

    static inline HMODULE get_current_module_handle()
    {
        // https://stackoverflow.com/a/6924332
        HMODULE hmod{};
        if (!::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            std::bit_cast<LPCWSTR>(&get_current_module_handle),
            &hmod))
        {
            LOG_DEBUG("GetModuleHandleExW failed (last err = {})", ::GetLastError());
            return nullptr;
        }

        return hmod;
    }

    static inline std::filesystem::path get_current_module_image_path()
    {
        std::array<wchar_t, MAX_PATH> buff{};
        if (!::GetModuleFileNameW(get_current_module_handle(), &buff[0], static_cast<DWORD>(buff.size()))) {
            LOG_CRITICAL("GetModuleFileNameW failed (last err = {})", ::GetLastError());
            throw std::runtime_error{ "GetModuleFileNameW failed" };
        }

        return std::filesystem::path{ buff.data() };
    }

    struct module_deleter final
    {
        void operator()(const HMODULE mod) const noexcept { ::FreeLibrary(mod); }
    };

    using unique_module = std::unique_ptr<std::remove_pointer_t<HMODULE>, module_deleter>;

    // Null when loading fails.
    static inline unique_module load_library(const std::filesystem::path& path)
    {
        return unique_module{ ::LoadLibraryW(path.c_str()) };
    }

    struct hook_deleter final
    {
        void operator()(const HHOOK hook) const noexcept { ::UnhookWindowsHookEx(hook); }
    };

    // An installed Windows hook, removed when its one owner goes.
    using unique_hook = std::unique_ptr<std::remove_pointer_t<HHOOK>, hook_deleter>;

} // namespace
