#pragma once
#include <Windows.h>
#include "mjdoom/mjdoom.h"

#include <cstdint>
#include <memory>

namespace nppdoom
{
    class render_context final
    {
    public:
        explicit render_context(HWND npp_hwnd);
        ~render_context();
        render_context(const render_context&) = delete;
        render_context& operator=(const render_context&) = delete;


        //
        // View
        //

        // Takes the new canvas over in `view_hwnd`. `false` when its Scintilla can't write frames.
        bool acquire(HWND view_hwnd, uintptr_t canvas_buffer_id);

        // Returns the view to normal editing.
        void release();

        // Stops using the view without restoring it, for when Notepad++ is closing its windows.
        void detach();

        // Gives the view its editor settings back until `resume`.
        void pause();
        void resume();

        // Whether the view is showing the canvas.
        bool is_canvas_visible() const;

        // Sets the view up again after Notepad++ restyles it.
        void reapply_view_settings();

        HWND get_view_hwnd() const;
        uintptr_t get_canvas_buffer_id() const;


        //
        // Frames
        //

        // Draws the frame while the view shows the canvas.
        void present(const ::mj_frame_t& frame) noexcept;

        void cycle_render_mode(int step);
        void toggle_surface_debug();

    private:
        class impl;
        std::unique_ptr<impl> _impl;
    };

} // namespace
