#include "logger.hh"

#include <Windows.h>
#include <mutex>

namespace nppdoom::utils
{
    namespace
    {
        std::mutex s_output_mutex;

        std::string_view file_name(const std::source_location& src_loc)
        {
            const std::string_view path{ src_loc.file_name() };
            return path.substr(path.find_last_of("/\\") + 1);
        }

        char level_tag(const simple_logger::level lv)
        {
            switch (lv) {
            case simple_logger::level::trace:    return 'T';
            case simple_logger::level::debug:    return 'D';
            case simple_logger::level::info:     return 'I';
            case simple_logger::level::warn:     return 'W';
            case simple_logger::level::err:      return 'E';
            case simple_logger::level::critical:
            default:                             return 'C';
            }
        }

    } // namespace

    void simple_logger::_write(const std::source_location& src_loc, const level lv, const std::string_view msg)
    {
        const std::string s = std::format("| {} | {}:{} | TID 0x{:X} | {}\n", level_tag(lv), file_name(src_loc), src_loc.line(), ::GetCurrentThreadId(), msg);

        std::unique_lock lk{ s_output_mutex };
        ::OutputDebugStringA(s.c_str());
    }

    void simple_logger::_write(const std::source_location& src_loc, const level lv, const std::wstring_view msg)
    {
        const std::string_view file = file_name(src_loc);
        const std::wstring s = std::format(L"| {} | {}:{} | TID 0x{:X} | {}\n"
            , static_cast<wchar_t>(level_tag(lv))
            , std::wstring(file.begin(), file.end()) // source file names are ASCII, so widening each byte is enough
            , src_loc.line()
            , ::GetCurrentThreadId()
            , msg
        );

        std::unique_lock lk{ s_output_mutex };
        ::OutputDebugStringW(s.c_str());
    }

} // namespace
