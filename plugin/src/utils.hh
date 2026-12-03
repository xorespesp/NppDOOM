#pragma once
#include "logger.hh"

#include <Windows.h>
#include <array>
#include <bit>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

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

        // UTF-16 to the ANSI code page, characters it lacks becoming its default character.
        static inline std::string wide_to_ansi(const std::wstring_view wide)
        {
            std::string s;
            const int length = static_cast<int>(wide.size());

            const int sz = ::WideCharToMultiByte(CP_ACP, 0, wide.data(), length, nullptr, 0, nullptr, nullptr);
            if (sz > 0) {
                s.resize(static_cast<size_t>(sz));
                ::WideCharToMultiByte(CP_ACP, 0, wide.data(), length, s.data(), sz, nullptr, nullptr);
            }

            return s;
        }

    } // namespace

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
            requires std::invocable<Fn&>
        std::invoke_result_t<Fn&> invoke(const std::string_view where, std::invoke_result_t<Fn&> fallback, Fn&& fn) const noexcept
        {
            try { return std::invoke(fn); }
            catch (...) { report_exception(where, std::current_exception()); return fallback; }
        }

        template <class Fn>
            requires std::invocable<Fn&> && std::is_void_v<std::invoke_result_t<Fn&>>
        void invoke(const std::string_view where, Fn&& fn) const noexcept
        {
            try { std::invoke(fn); }
            catch (...) { report_exception(where, std::current_exception()); }
        }

    public:
        handler_type handler{ [](const std::string_view where, const std::string_view what) noexcept {
            try { NPPDOOM_LOG_ERROR("exception in {}: {}", where, what); } catch (...) {}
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
            NPPDOOM_LOG_WARN("GetModuleHandleExW failed (last err = {})", ::GetLastError());
            return nullptr;
        }

        return hmod;
    }

    static inline std::filesystem::path get_current_module_image_path()
    {
        std::array<wchar_t, MAX_PATH> buff{};
        if (!::GetModuleFileNameW(get_current_module_handle(), &buff[0], static_cast<DWORD>(buff.size()))) {
            NPPDOOM_LOG_CRITICAL("GetModuleFileNameW failed (last err = {})", ::GetLastError());
            throw std::runtime_error{ "GetModuleFileNameW failed" };
        }

        return std::filesystem::path{ buff.data() };
    }

    static inline std::optional<wchar_t> vk_to_unshifted_char(const DWORD vk)
    {
        const UINT ch = ::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR);
        if (ch == 0 || (ch & 0x80000000u) != 0) { return std::nullopt; }      // NOTE: dead keys come with the top bit set
        // NOTE: `MAPVK_VK_TO_CHAR` gives letters in uppercase. `CharLowerW` lowers a single character passed as the pointer's low word.
        const auto lowered = reinterpret_cast<UINT_PTR>(::CharLowerW(reinterpret_cast<LPWSTR>(static_cast<UINT_PTR>(ch))));
        return static_cast<wchar_t>(lowered);
    }

    static inline bool is_menu_active()
    {
        GUITHREADINFO gui{};
        gui.cbSize = sizeof(gui);
        return ::GetGUIThreadInfo(::GetCurrentThreadId(), &gui)
            && (gui.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) != 0;
    }

    static inline bool is_window_moving_or_sizing()
    {
        GUITHREADINFO gui{};
        gui.cbSize = sizeof(gui);
        return ::GetGUIThreadInfo(::GetCurrentThreadId(), &gui) && (gui.flags & GUI_INMOVESIZE) != 0;
    }

    // NOTE: Not `final`, or `std::unique_ptr` can't fold the empty deleter away. (16 bytes instead of 8)
    template <auto Release>
    struct release_with
    {
        void operator()(const auto handle) const noexcept { Release(handle); }
    };

    template <class Handle, auto Release>
    using unique_handle = std::unique_ptr<std::remove_pointer_t<Handle>, release_with<Release>>;

    using unique_module = unique_handle<HMODULE, &::FreeLibrary>;
    using unique_hook = unique_handle<HHOOK, &::UnhookWindowsHookEx>;

    // Null when loading fails.
    static inline unique_module load_library(const std::filesystem::path& path)
    {
        return unique_module{ ::LoadLibraryW(path.c_str()) };
    }

    // Calls `fn(begin, end)` for each run [begin, end) of adjacent elements that `same` holds for. (equal ones by default)
    template <std::ranges::random_access_range Range,
              std::invocable<std::size_t, std::size_t> Fn,
              std::indirect_equivalence_relation<std::ranges::iterator_t<Range>> Same = std::ranges::equal_to>
    void for_each_run(Range&& values, Fn&& fn, Same same = {})
    {
        const auto first = std::ranges::begin(values);
        const auto last = std::ranges::end(values);
        for (auto run_begin = first; run_begin != last;) {
            auto run_end = std::ranges::next(run_begin);
            while (run_end != last && std::invoke(same, *run_begin, *run_end)) { ++run_end; }
            std::invoke(fn, static_cast<std::size_t>(run_begin - first), static_cast<std::size_t>(run_end - first));
            run_begin = run_end;
        }
    }

} // namespace
