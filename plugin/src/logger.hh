#pragma once
#include <format>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>

#define _CALL_LOGGER(LEVEL, ...) \
        (::utils::simple_logger::enabled(LEVEL) \
            ? ::utils::simple_logger::instance().log(std::source_location::current(), LEVEL, __VA_ARGS__) \
            : void())

#define LOG_TRACE(...)    _CALL_LOGGER(::utils::simple_logger::level::trace, __VA_ARGS__)
#define LOG_DEBUG(...)    _CALL_LOGGER(::utils::simple_logger::level::debug, __VA_ARGS__)
#define LOG_INFO(...)     _CALL_LOGGER(::utils::simple_logger::level::info, __VA_ARGS__)
#define LOG_WARN(...)     _CALL_LOGGER(::utils::simple_logger::level::warn, __VA_ARGS__)
#define LOG_ERROR(...)    _CALL_LOGGER(::utils::simple_logger::level::err, __VA_ARGS__)
#define LOG_CRITICAL(...) _CALL_LOGGER(::utils::simple_logger::level::critical, __VA_ARGS__)

namespace utils
{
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

#ifdef NDEBUG
        static constexpr level min_level{ level::info };
#else
        static constexpr level min_level{ level::debug };
#endif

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

        static constexpr bool enabled(const level lv) noexcept { return lv >= min_level; }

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
        void write(const std::source_location& src_loc, level lv, std::string_view msg);
        void write(const std::source_location& src_loc, level lv, std::wstring_view msg);

    }; // class

} // namespace
