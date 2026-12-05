#include "doom_session.hh"
#include "exception_guard.hh"
#include "logger.hh"

#include <bit>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "nppdoom_version.h"

namespace nppdoom
{
    namespace
    {
        // Sets `flag` while it lives.
        struct flag_guard final {
            explicit flag_guard(bool& flag) noexcept : _flag{ flag } { _flag = true; }
            ~flag_guard() { _flag = false; }
            flag_guard(const flag_guard&) = delete;
            flag_guard& operator=(const flag_guard&) = delete;
        private:
            bool& _flag;
        };

    } // namespace

    //
    // Engine host callbacks
    //

    struct doom_session::engine_callbacks final
    {
        static void on_present(void* userctx, const ::mj_frame_t* frame) noexcept
        {
            static_cast<doom_session*>(userctx)->_render_ctx.present(*frame);
        }

        // Called inside `MJ_Create` or `MJ_Tick` when DOOM quits or hits a fatal error. They then return 0.
        static void on_exit(void* userctx, int code, const ::mj_u8char_t* message) noexcept
        {
            auto& session = *static_cast<doom_session*>(userctx);
            kGlobalExceptionGuard.invoke("engine exit", [&] {
                const std::wstring text = message ? utils::string::utf8_to_wide(message) : L"";
                NPPDOOM_LOG_INFO(L"----- ENGINE EXIT ({}) {}", code, text);
                if (code != 0) {
                    session._stop_error = text;     // waits until the stop can show it
                }
            });
        }

        static void on_log(void* /*userctx*/, int level, const ::mj_u8char_t* line) noexcept
        {
            kGlobalExceptionGuard.invoke("engine log", [&] {
                const std::wstring text = utils::string::utf8_to_wide(line);
                if (level == MJ_LOG_ERROR) {
                    NPPDOOM_LOG_WARN(L"[MJDOOM] {}", text);
                } else {
                    NPPDOOM_LOG_INFO(L"[MJDOOM] {}", text);
                }
            });
        }

        engine_callbacks() = delete;
    };


    //
    // Lifetime
    //

    doom_session::doom_session(options opts, iwad_source target_iwad_source)
        : _iwad{ std::move(target_iwad_source) }
        , _render_ctx{ opts.npp_hwnd }
    {
        //
        // Engine module
        //
        {
            _engine_module = utils::load_library(opts.engine_module_path);
            const auto get_api_version = std::bit_cast<::mj_get_api_version_fn>(::GetProcAddress(_engine_module.get(), "MJ_GetApiVersion"));
            const int api_version = get_api_version ? get_api_version() : -1;
            if (api_version == MJ_API_VERSION) {
                _create_fn = std::bit_cast<::mj_create_fn>(::GetProcAddress(_engine_module.get(), "MJ_Create"));
                _tick_fn = std::bit_cast<::mj_tick_fn>(::GetProcAddress(_engine_module.get(), "MJ_Tick"));
                _post_key_fn = std::bit_cast<::mj_post_key_fn>(::GetProcAddress(_engine_module.get(), "MJ_PostKey"));
            }
            NPPDOOM_LOG_DEBUG("engine_module = {}, MJDOOM API {} (expected {})", static_cast<const void*>(_engine_module.get()), api_version, MJ_API_VERSION);
        }

        //
        // View
        //
        {
            if (!_render_ctx.acquire(opts.view_hwnd, opts.canvas_buffer_id)) {
                NPPDOOM_LOG_WARN("SCI_REPLACETARGETMINIMAL unsupported, Notepad++ too old");
                throw std::runtime_error{ NPPDOOM_NAME_STRING " needs Notepad++ 8.4.8 or later." };
            }
            NPPDOOM_LOG_DEBUG("canvas buffer {:X}, view {}", opts.canvas_buffer_id, static_cast<const void*>(opts.view_hwnd));
        }

        //
        // Engine start
        //
        {
            // The engine only creates the last folder. Failing here only loses settings and saves.
            if (std::error_code ec; !std::filesystem::create_directories(opts.engine_config_dir, ec) && ec) {
                NPPDOOM_LOG_WARN(L"couldn't make {}", opts.engine_config_dir.native());
            }
            const std::u8string config_dir = opts.engine_config_dir.u8string();     // throws for a path that isn't valid UTF-16

            ::mj_host_t host{};
            host.user = this;
            host.present = &engine_callbacks::on_present;
            host.on_exit = &engine_callbacks::on_exit;
            host.log = &engine_callbacks::on_log;

            ::mj_options_t engine_options{};
            _iwad.fill_iwad_options(engine_options);
            engine_options.config_dir = config_dir.c_str();
            engine_options.enable_gbuffer = 1;

            if (!_create_fn || !_tick_fn || !_post_key_fn || !_create_fn(&host, &engine_options)) {
                NPPDOOM_LOG_WARN("MJ_Create failed");
                throw std::runtime_error{ _stop_error
                    ? "DOOM stopped with an error.\n\n" + utils::string::wide_to_ansi(*_stop_error)
                    : NPPDOOM_NAME_STRING " couldn't start its engine." };
            }

            _paused = false;
        }
    }

    bool doom_session::try_stop() noexcept
    {
        // NOTE: Fails inside a tick or another stop. Another plugin's message loop can call back in here during either one,
        // and the caller would then destroy the session while that tick or stop is still running.
        if (_in_tick || _releasing) { return false; }
        if (_stopped) { return true; }
        _stopped = true;
        _paused = true;
        // A restore step that fails becomes the stop's error, and the stop still succeeds.
        const flag_guard releasing_guard{ _releasing };
        kGlobalExceptionGuard.invoke("stop", [this] { _render_ctx.release(); });
        return true;
    }

    void doom_session::request_stop(std::wstring reason) noexcept
    {
        _stop_requested = true;
        if (!reason.empty() && !_stop_error) {
            _stop_error = std::move(reason);
        }
    }

    //
    // Playback
    //

    bool doom_session::tick()
    {
        // A message loop pumped during the frame can call back in here.
        if (_paused || _in_tick) { return !_stop_requested; }

        const flag_guard in_tick_guard{ _in_tick };

        // The engine callbacks catch their own exceptions, so nothing throws out of here.
        const bool running = _tick_fn() != 0;
        return running && !_stop_requested;
    }

    void doom_session::pause()
    {
        if (_paused) { return; }
        NPPDOOM_LOG_DEBUG("----- PAUSE DOOM!!");
        _paused = true;
        _render_ctx.pause();
    }

    void doom_session::resume()
    {
        if (!_paused || _stopped) { return; }
        // NOTE: Stay paused while the view shows another buffer, as when the canvas was moved or cloned to the other view.
        if (!_render_ctx.is_canvas_visible()) { return; }
        NPPDOOM_LOG_DEBUG("----- RESUME DOOM!!");
        _paused = false;
        _render_ctx.resume();
    }

    //
    // Input
    //

    bool doom_session::is_focused() const
    {
        if (_paused || ::GetFocus() != _render_ctx.get_view_hwnd()) { return false; }
        // NOTE: Menus and window moves read keys while the view keeps the focus.
        return !utils::is_menu_active() && !utils::is_window_moving_or_sizing();
    }

    void doom_session::post_key(const int key, const int ch, const bool pressed)
    {
        _post_key_fn(pressed ? 1 : 0, key, ch);
    }

    //
    // Rendering
    //

    void doom_session::reapply_view_settings()
    {
        // A paused DOOM sets the view up again on resume anyway.
        if (_paused) { return; }
        _render_ctx.reapply_view_settings();
    }

} // namespace
