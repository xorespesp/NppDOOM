#pragma once
#include <Windows.h>
#include "iwad_source.hh"
#include "mjdoom/mjdoom.h"
#include "render_context.hh"
#include "utils.hh"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>

namespace nppdoom
{
    class doom_session final
    {
    private:
        struct engine_callbacks;

    public:
        struct options final
        {
            HWND npp_hwnd{ nullptr };                   // Notepad++ main window
            HWND view_hwnd{ nullptr };                  // Scintilla view showing the canvas
            uintptr_t canvas_buffer_id{ 0 };            // new empty Notepad++ buffer DOOM draws in
            std::filesystem::path engine_module_path;   // MJDOOM.dll
            std::filesystem::path engine_config_dir;    // engine settings and saves
        };


        //
        // Lifetime
        //
        
        // Loads a fresh engine and starts DOOM in the view.
        // (On failure the view is back to normal editing, and it throws `std::runtime_error`)
        doom_session(options opts, iwad_source target_iwad_source);
        doom_session(const doom_session&) = delete;
        doom_session& operator=(const doom_session&) = delete;

        // Stops DOOM and returns the view to normal editing. The engine unloads when the session is destroyed.
        // Does nothing and returns `false` inside a tick or another stop.
        [[nodiscard]] bool try_stop() noexcept;

        // Stops using the view without restoring it, for when Notepad++ is closing its windows.
        void detach_view() noexcept { _render_ctx.detach(); }

        // Asks for a stop outside the tick. `tick` returns `false` from then on, and the first reason becomes the stop's error.
        void request_stop(std::wstring reason = {}) noexcept;
        bool stop_requested() const noexcept { return _stop_requested; }

        // The engine's error, or the first reason given to `request_stop`, if any.
        std::optional<std::wstring> take_error() noexcept {
            return std::exchange(_stop_error, std::nullopt);
        }


        //
        // Playback
        //
        
        // Runs one engine tick, or nothing while paused or already in a tick.
        // Returns `false` once DOOM has quit or a stop was requested.
        bool tick();

        void pause();
        void resume();


        //
        // Input
        //
        
        bool is_focused() const;
        void post_key(int key, int ch, bool pressed);


        //
        // Rendering
        //
        
        uintptr_t get_canvas_buffer_id() const { return _render_ctx.get_canvas_buffer_id(); }

        // Sets the view up again after Notepad++ restyles it.
        void reapply_view_settings();

        void cycle_render_mode(const int step) { _render_ctx.cycle_render_mode(step); }
        void toggle_surface_debug() { _render_ctx.toggle_surface_debug(); }

    private:
        std::atomic_bool _paused{ true }; // no engine ticks
        bool _in_tick{ false };           // the engine is on the stack
        bool _releasing{ false };         // `try_stop` is restoring the view
        bool _stop_requested{ false };
        bool _stopped{ false };

        iwad_source _iwad;  // NOTE: ahead of `_engine_module` (the engine module unloads first)
        utils::unique_module _engine_module;

        ::mj_create_fn _create_fn{ nullptr };
        ::mj_tick_fn _tick_fn{ nullptr };
        ::mj_post_key_fn _post_key_fn{ nullptr };

        std::optional<std::wstring> _stop_error;

        render_context _render_ctx;
    };

} // namespace
