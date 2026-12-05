#include "doom_player.hh"

#include <chrono>
#include <stdexcept>
#include <utility>

#include "nppdoom_version.h"

namespace nppdoom
{
    namespace
    {
        constexpr std::chrono::milliseconds kFrameInterval{ 30 };
    }

    doom_player::doom_player(
        std::unique_ptr<play_target> target,
        const player_settings& settings,
        iwad_source iwad,
        void (CALLBACK* const frame_timer_proc)(HWND, UINT, UINT_PTR, DWORD) noexcept
    )
        : _target{ std::move(target) }
        , _session{
            doom_session::options{
                .npp_hwnd = settings.npp_hwnd,
                .canvas_sci_hwnd = _target->get_canvas_sci_hwnd(),
                .npp_buffer_id = _target->get_npp_buffer_id(),
                .engine_module_path = settings.engine_module_path,
                .engine_config_dir = settings.engine_config_dir,
            },
            std::move(iwad)
        }
        // An address makes the timer ID unique on the window.
        , _frame_timer{ settings.npp_hwnd, reinterpret_cast<UINT_PTR>(&_session), kFrameInterval, frame_timer_proc }
    {
        if (!_frame_timer) { throw std::runtime_error(NPPDOOM_NAME_STRING " couldn't start its frame timer."); }
    }

    bool doom_player::try_stop() noexcept { return _session.try_stop(); }

    void doom_player::detach_canvas() noexcept { _session.detach_canvas(); }

    void doom_player::request_stop(std::wstring reason) noexcept { _session.request_stop(std::move(reason)); }

    bool doom_player::stop_requested() const noexcept { return _session.stop_requested(); }

    std::optional<std::wstring> doom_player::take_error() noexcept { return _session.take_error(); }

    bool doom_player::tick() { return _session.tick(); }

    void doom_player::pause() { _session.pause(); }

    void doom_player::resume() { _session.resume(); }

    uintptr_t doom_player::get_npp_buffer_id() const { return _target->get_npp_buffer_id(); }

    void doom_player::on_npp_buffer_activated(const uintptr_t npp_buffer_id) { _target->on_npp_buffer_activated(npp_buffer_id); }

    void doom_player::on_npp_view_restyled() { _session.reapply_canvas_settings(); }

    bool doom_player::is_shown() const { return _target->is_shown(); }

    bool doom_player::bring_to_front() { return _target->bring_to_front(); }

    void doom_player::cycle_render_mode(const int step) { _session.cycle_render_mode(step); }

    bool doom_player::is_focused() const
    {
        if (_session.is_paused() || ::GetFocus() != _target->get_npp_view_hwnd()) { return false; }
        // NOTE: Menus and window moves read keys while the Notepad++ view keeps the focus.
        return !utils::is_menu_active() && !utils::is_window_moving_or_sizing();
    }

    void doom_player::post_key(const int key, const int ch, const bool pressed) { _session.post_key(key, ch, pressed); }

} // namespace
