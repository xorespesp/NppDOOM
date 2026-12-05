#pragma once
#include "npp/PluginInterface.h"
#include <Windows.h>

#include <cstdint>
#include <memory>

namespace nppdoom
{
    // Where a player plays: the Notepad++ buffer and the Scintilla window DOOM draws in.
    class play_target
    {
    public:
        play_target() = default;
        virtual ~play_target() = default;
        play_target(const play_target&) = delete;
        play_target& operator=(const play_target&) = delete;

        // Notepad++ view that shows the Notepad++ buffer and keeps the keyboard focus.
        virtual HWND get_npp_view_hwnd() const = 0;

        // Scintilla window that shows the canvas, the document DOOM draws in.
        virtual HWND get_canvas_sci_hwnd() const = 0;

        // Notepad++ buffer DOOM plays in.
        virtual uintptr_t get_npp_buffer_id() const = 0;

        // Shows or hides DOOM for the buffer Notepad++ just activated.
        virtual void on_npp_buffer_activated(uintptr_t npp_buffer_id) = 0;

        // Whether DOOM is shown since the last `on_npp_buffer_activated`.
        virtual bool is_shown() const = 0;

        // Activates the tab of the Notepad++ buffer. Returns `false` when no tab holds it.
        virtual bool bring_to_front() = 0;
    };

    // DOOM in a new tab of its own.
    class new_tab_target final : public play_target
    {
    public:
        // Opens a new tab in the current Notepad++ view. `nullptr` when Notepad++ doesn't tell which one it is.
        static std::unique_ptr<new_tab_target> open(const ::NppData& npp_data);
        new_tab_target(const new_tab_target&) = delete;
        new_tab_target& operator=(const new_tab_target&) = delete;

        HWND get_npp_view_hwnd() const override;
        HWND get_canvas_sci_hwnd() const override;
        uintptr_t get_npp_buffer_id() const override;
        void on_npp_buffer_activated(uintptr_t npp_buffer_id) override;
        bool is_shown() const override;
        bool bring_to_front() override;

    private:
        new_tab_target(HWND npp_hwnd, HWND npp_view_hwnd, int npp_view, uintptr_t npp_buffer_id);

        HWND _npp_hwnd;
        HWND _npp_view_hwnd;
        int _npp_view;          // `MAIN_VIEW` or `SUB_VIEW`
        uintptr_t _npp_buffer_id;
        bool _shown{ true };    // the new tab is the active one
    };

} // namespace
