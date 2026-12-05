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
        // Canvas window
        //

        // Takes the new canvas over in `canvas_sci_hwnd`. `false` when its Scintilla can't write frames.
        bool acquire(HWND canvas_sci_hwnd, uintptr_t npp_buffer_id);

        // Returns the canvas window to normal editing.
        void release();

        // Stops using the canvas window without restoring it, for when Notepad++ is closing its windows.
        void detach();

        // Gives the canvas window its editor settings back until `resume`.
        void pause();
        void resume();

        // Whether the canvas window is showing the canvas.
        bool is_canvas_visible() const;

        // Applies DOOM's styles and settings to the canvas window again, after it was restyled.
        void reapply_canvas_settings();


        //
        // Frames
        //

        // Draws the frame while the canvas window shows the canvas.
        void present(const ::mj_frame_t& frame) noexcept;

        void cycle_render_mode(int step);

    private:
        class impl;
        std::unique_ptr<impl> _impl;
    };

} // namespace
