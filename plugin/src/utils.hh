#pragma once
#include <Windows.h>
#include <stdio.h>
#include <mutex>
#include <array>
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
        template <typename... _Args>
        static inline std::string c_format(
            const std::string& c_fmt, // use `const std::string&` instead of `std::string_view`
            _Args&&... args)
        {
            std::string s;

            const int sz = ::_scprintf(c_fmt.c_str(), std::forward<_Args>(args)...);
            if (sz > 0) {
                s.resize(sz + 1); // +1 for null terminator space
                ::_snprintf_s(s.data(), s.size(), s.size(), c_fmt.c_str(), std::forward<_Args>(args)...);
                s.pop_back(); // trim null terminator
            }

            return s;
        }

        template <typename... _Args>
        static inline std::wstring c_wformat(
            const std::wstring& c_wfmt, // use `const std::wstring&` instead of `std::wstring_view`
            _Args&&... args)
        {
            std::wstring s;

            const int sz = ::_scwprintf(c_wfmt.c_str(), std::forward<_Args>(args)...);
            if (sz > 0) {
                s.resize(sz + 1); // +1 for null terminator space
                ::_snwprintf_s(s.data(), s.size(), s.size(), c_wfmt.c_str(), std::forward<_Args>(args)...);
                s.pop_back(); // trim null terminator
            }

            return s;
        }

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

        // non-copyable
        simple_logger(const simple_logger&) = delete;
        simple_logger& operator= (const simple_logger&) = delete;

    public:
        static simple_logger& instance() {
            static simple_logger inst_{};
            return inst_;
        }

        void log(
            const std::source_location& src_loc,
            const level /*lv*/,
            const std::string& msg)
        {
            const std::string_view
                //src_func_name{ src_loc.function_name() },
                src_file_path{ src_loc.file_name() },
                src_file_name{ src_file_path.substr(src_file_path.find_last_of("/\\") + 1) };

            const std::string s = utils::string::c_format(
                "| %.*s:%lu | TID 0x%X | %s\n"
                , static_cast<int>(src_file_name.size()), src_file_name.data()
                , src_loc.line()
                , ::GetCurrentThreadId()
                , msg.c_str()
            );

            std::unique_lock lk{ _mtx };
            ::OutputDebugStringA(s.c_str());
        }

        void log(
            const std::source_location& src_loc,
            const level /*lv*/,
            const std::wstring& msg)
        {
            const std::string_view
                //src_func_name{ src_loc.function_name() },
                src_file_path{ src_loc.file_name() },
                src_file_name{ src_file_path.substr(src_file_path.find_last_of("/\\") + 1) };

            const std::wstring s = utils::string::c_wformat(
                L"| %.*S:%lu | TID 0x%X | %s\n"
                , static_cast<int>(src_file_name.size()), src_file_name.data()
                , src_loc.line()
                , ::GetCurrentThreadId()
                , msg.c_str()
            );

            std::unique_lock lk{ _mtx };
            ::OutputDebugStringW(s.c_str());
        }

        template <typename... _Args>
        void log(
            const std::source_location& src_loc,
            const level lv,
            const std::string& c_fmt, // use `const std::string&` instead of `std::string_view`
            _Args&&... args)
        {
            std::string s;

            const int sz = ::_scprintf(c_fmt.c_str(), std::forward<_Args>(args)...);
            if (sz > 0) {
                s.resize(sz + 1); // +1 for null terminator space
                ::_snprintf_s(s.data(), s.size(), s.size(), c_fmt.c_str(), std::forward<_Args>(args)...);
                s.pop_back(); // trim null terminator
            }

            this->log(src_loc, lv, s);
        }

        template <typename... _Args>
        void log(
            const std::source_location& src_loc,
            const level lv,
            const std::wstring& c_fmt, // use `const std::string&` instead of `std::string_view`
            _Args&&... args)
        {
            std::wstring s;

            const int sz = ::_scwprintf(c_fmt.c_str(), std::forward<_Args>(args)...);
            if (sz > 0) {
                s.resize(sz + 1); // +1 for null terminator space
                ::_snwprintf_s(s.data(), s.size(), s.size(), c_fmt.c_str(), std::forward<_Args>(args)...);
                s.pop_back(); // trim null terminator
            }

            this->log(src_loc, lv, s);
        }

    }; // class

    static inline HMODULE get_current_module_handle()
    {
        // https://stackoverflow.com/a/6924332
        HMODULE hmod{};
        if (!::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            std::bit_cast<LPCWSTR>(&get_current_module_handle),
            &hmod))
        {
            LOG_DEBUG("GetModuleHandleExW failed (last err = %lu)", ::GetLastError());
            return nullptr;
        }

        return hmod;
    }

    static inline std::filesystem::path get_current_module_image_path()
    {
        std::array<wchar_t, MAX_PATH> buff{};
        if (!::GetModuleFileNameW(get_current_module_handle(), &buff[0], static_cast<DWORD>(buff.size()))) {
            LOG_CRITICAL("GetModuleFileNameW failed (last err = %lu)", ::GetLastError());
            throw std::runtime_error{ "GetModuleFileNameW failed" };
        }

        return std::filesystem::path{ buff.data() };
    }

    static inline std::filesystem::path expand_env_path(
        const std::wstring& env_path /* use `const std::wstring&` instead of `std::wstring_view` */)
    {
        std::array<wchar_t, MAX_PATH> buff{};
        const auto sz = ::ExpandEnvironmentStringsW(env_path.c_str(), &buff[0], static_cast<DWORD>(buff.size()));
        if (!sz) {
            LOG_CRITICAL("ExpandEnvironmentStringsW failed (last err = %lu)", ::GetLastError());
            throw std::runtime_error{ "ExpandEnvironmentStringsW failed" };
        }

        return std::filesystem::path{ buff.data() };
    }

} // namespace
