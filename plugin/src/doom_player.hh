#pragma once
#include <Windows.h>
#include "doom_session.hh"
#include "iwad_source.hh"
#include "play_target.hh"
#include "utils.hh"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace nppdoom
{
    // What a player needs besides its target.
    struct player_settings final
    {
        HWND npp_hwnd{ nullptr };                   // Notepad++ main window
        std::filesystem::path engine_module_path;   // MJDOOM.dll
        std::filesystem::path engine_config_dir;    // engine settings and saves
    };

    // Plays DOOM in a target: owns the target, the session and the frame timer.
    class doom_player final
    {
    public:
        //
        // Lifetime
        //

        // Starts DOOM in `target`, with a frame timer that calls `frame_timer_proc`.
        // Throws `std::runtime_error` with a message for the user.
        doom_player(
            std::unique_ptr<play_target> target,
            const player_settings& settings,
            iwad_source iwad,
            void (CALLBACK* frame_timer_proc)(HWND, UINT, UINT_PTR, DWORD) noexcept
        );
        doom_player(const doom_player&) = delete;
        doom_player& operator=(const doom_player&) = delete;

        // Stops DOOM and returns the canvas window to normal editing. Does nothing and returns `false` inside a tick or another stop.
        [[nodiscard]] bool try_stop() noexcept;

        // Stops using the canvas window without restoring it, for when Notepad++ is closing its windows.
        void detach_canvas() noexcept;

        // Asks for a stop outside the tick. `tick` returns `false` from then on, and the first reason becomes the stop's error.
        void request_stop(std::wstring reason = {}) noexcept;
        bool stop_requested() const noexcept;

        // The engine's error, or the first reason given to `request_stop`, if any.
        std::optional<std::wstring> take_error() noexcept;


        //
        // Playback
        //

        // Runs one engine tick, or nothing while paused or already in a tick.
        // Returns `false` once DOOM has quit or a stop was requested.
        bool tick();

        void pause();
        void resume();


        //
        // Target
        //

        // Notepad++ buffer DOOM plays in.
        uintptr_t get_npp_buffer_id() const;

        // Shows or hides DOOM for the buffer Notepad++ just activated.
        void on_npp_buffer_activated(uintptr_t npp_buffer_id);

        // Sets DOOM up again after Notepad++ restyles its views.
        void on_npp_view_restyled();

        // Whether DOOM is shown since the last `on_npp_buffer_activated`.
        bool is_shown() const;

        // Activates the tab of the Notepad++ buffer. Returns `false` when no tab holds it.
        bool bring_to_front();


        //
        // Rendering
        //

        void cycle_render_mode(int step);


        //
        // Input
        //

        // Whether DOOM has the keyboard.
        bool is_focused() const;
        void post_key(int key, int ch, bool pressed);

    private:
        // NOTE: Keep this order. (_frame_timer -> _session -> _target, each uses the next)
        std::unique_ptr<play_target> _target;
        doom_session _session;
        utils::scoped_timer _frame_timer;
    };

} // namespace
