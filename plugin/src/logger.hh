#pragma once
#include <format>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>

#define NPPDOOM_CALL_LOGGER(LEVEL, ...) \
        (::nppdoom::utils::simple_logger::enabled(LEVEL) \
            ? ::nppdoom::utils::simple_logger::instance().log(std::source_location::current(), LEVEL, __VA_ARGS__) \
            : void())

#define NPPDOOM_LOG_TRACE(...)    NPPDOOM_CALL_LOGGER(::nppdoom::utils::simple_logger::level::trace, __VA_ARGS__)
#define NPPDOOM_LOG_DEBUG(...)    NPPDOOM_CALL_LOGGER(::nppdoom::utils::simple_logger::level::debug, __VA_ARGS__)
#define NPPDOOM_LOG_INFO(...)     NPPDOOM_CALL_LOGGER(::nppdoom::utils::simple_logger::level::info, __VA_ARGS__)
#define NPPDOOM_LOG_WARN(...)     NPPDOOM_CALL_LOGGER(::nppdoom::utils::simple_logger::level::warn, __VA_ARGS__)
#define NPPDOOM_LOG_ERROR(...)    NPPDOOM_CALL_LOGGER(::nppdoom::utils::simple_logger::level::err, __VA_ARGS__)
#define NPPDOOM_LOG_CRITICAL(...) NPPDOOM_CALL_LOGGER(::nppdoom::utils::simple_logger::level::critical, __VA_ARGS__)

namespace nppdoom::utils
{
    class simple_logger final
    {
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
            static simple_logger inst{};
            return inst;
        }

        static constexpr bool enabled(const level lv) noexcept { return lv >= min_level; }

        template <typename... Args>
        void log(
            const std::source_location& src_loc,
            const level lv,
            const std::format_string<Args...> fmt,
            Args&&... args)
        {
            this->_write(src_loc, lv, std::format(fmt, std::forward<Args>(args)...));
        }

        template <typename... Args>
        void log(
            const std::source_location& src_loc,
            const level lv,
            const std::wformat_string<Args...> fmt,
            Args&&... args)
        {
            this->_write(src_loc, lv, std::format(fmt, std::forward<Args>(args)...));
        }

    private:
        void _write(const std::source_location& src_loc, level lv, std::string_view msg);
        void _write(const std::source_location& src_loc, level lv, std::wstring_view msg);

    }; // class

} // namespace
