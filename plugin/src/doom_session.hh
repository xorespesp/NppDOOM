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
            HWND view_hwnd{ nullptr };                  // Scintilla view of the new DOOM document
            uintptr_t buffer_id{ 0 };                   // Notepad++ buffer of that document
            std::filesystem::path engine_module_path;   // MJDOOM.dll
            std::filesystem::path engine_config_dir;    // engine settings and saves
        };


        //
        // Lifetime
        //
        
        // Loads a fresh engine and starts DOOM in the view.
        // On failure the view is back to plain editing, and it throws `std::runtime_error` with a message for the user. (in the ANSI code page)
        doom_session(options opts, SelectedIWADSource target_iwad_source);
        doom_session(const doom_session&) = delete;
        doom_session& operator=(const doom_session&) = delete;

        // Stops DOOM and hands the view back to plain editing. (the engine unloads with the session)
        // Inside a tick it can't, and returns `false` without doing anything.
        [[nodiscard]] bool try_stop() noexcept;

        // Asks for a stop at a safe point, `tick` returning `false` from now on.
        // The first reason given is the stop's error.
        void request_stop(std::wstring reason = {}) noexcept;
        bool stop_requested() const noexcept { return _stop_requested; }

        // The stop's error, if any. (the engine's, or the first reason given to `request_stop`)
        std::optional<std::wstring> take_error() noexcept {
            return std::exchange(_stop_error, std::nullopt);
        }


        //
        // Playback
        //
        
        // One engine tick, skipped while paused or already ticking. `false` once DOOM has stopped for good or was asked to stop.
        bool tick();
        // Stops the ticks and gives the view its editor settings back. (for while another buffer is shown)
        void pause();
        void resume();


        //
        // Input
        //
        
        // DOOM takes keys only while its view has the focus. (dialogs and panels keep theirs)
        bool takes_keys() const;
        void post_key(int key, int ch, bool pressed);


        //
        // Rendering
        //
        
        // Notepad++ buffer of the DOOM document.
        uintptr_t get_buffer_id() const { return _render_ctx.active_scintilla_buffer_id; }

        // Sets the view up again after Notepad++ restyles it.
        void restyle();

        void step_render_mode(const int step) { _render_ctx.StepRenderMode(step); }
        void toggle_surface_debug() { _render_ctx.ToggleSurfaceDebug(); }

    private:
        std::atomic_bool _paused{ true }; // no engine ticks
        bool _in_tick{ false };           // the engine is on the stack
        bool _stop_requested{ false };
        bool _stopped{ false };

        SelectedIWADSource _iwad;         // NOTE: ahead of `_engine_module` (the engine module unloads first)
        utils::unique_module _engine_module;

        ::mj_create_fn _create_fn{ nullptr };
        ::mj_tick_fn _tick_fn{ nullptr };
        ::mj_post_key_fn _post_key_fn{ nullptr };

        std::optional<std::wstring> _stop_error;

        RenderContext _render_ctx;
    };

} // namespace
