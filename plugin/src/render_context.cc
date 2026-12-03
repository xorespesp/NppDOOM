#include "render_context.hh"
#include "rasterizer.hh"
#include "logger.hh"
#include "npp_utils.hh"
#include "plugin.hh"
#include "sci_control.hh"
#include "utils.hh"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nppdoom
{
    namespace
    {
        namespace sci = npp_utils::sci;
        using steady_clock = std::chrono::steady_clock;
        using millis = std::chrono::duration<double, std::milli>;

        enum class render_mode
        {
            mono,           // plain glyphs in the editor text colour
            highlight,      // `mono` with entities coloured by kind
            true_color,     // glyphs in the picture colours, on black
            backdrop,       // `true_color` over dark colour boxes
            surface_debug,  // colour blocks of what each cell shows, no glyphs
        };

        // Text grid aspect ratio. (DOOM's 320x200 frame is meant for a 4:3 screen)
        constexpr double kTargetAspect{ 4.0 / 3.0 };
        constexpr int kMinGridCols{ 16 }, kMinGridRows{ 8 };
        constexpr int kMaxGridCols{ MJ_FRAME_WIDTH }, kMaxGridRows{ MJ_FRAME_HEIGHT }; // NOTE: more cells than frame pixels add cost, not detail

        constexpr render_mode kDefaultRenderMode{ render_mode::backdrop };

        // Styled modes colour their text through Scintilla styles.
        constexpr bool is_styled_mode(const render_mode mode)
        {
            return mode == render_mode::highlight || mode == render_mode::true_color || mode == render_mode::backdrop;
        }

        // True colour modes ink each glyph with the picture colour, on black.
        constexpr bool is_true_color_mode(const render_mode mode) { return mode == render_mode::true_color || mode == render_mode::backdrop; }

        const char* render_mode_name(const render_mode mode)
        {
            switch (mode) {
            case render_mode::highlight:     return "highlight";
            case render_mode::true_color:    return "true color";
            case render_mode::backdrop:      return "backdrop";
            case render_mode::surface_debug: return "surface debug";
            case render_mode::mono:
            default:                         return "mono";
            }
        }

        // Highlight mode styles, one per `rasterizer::cell_look`. (plain text documents only use style 0)
        constexpr int kLookStyleBase{ 1 };

        // True colour styles, one per `rasterizer::cube_color` index, after Scintilla's predefined styles.
        constexpr int kTrueStyleBase{ STYLE_LASTPREDEFINED + 1 };
        static_assert(kTrueStyleBase + rasterizer::kCubeLevels * rasterizer::kCubeLevels * rasterizer::kCubeLevels - 1 <= STYLE_MAX);

        // `rasterizer::kLookColors` are made for dark themes; light ones get a darker version.
        COLORREF adapt_to_background(const COLORREF color, const bool dark_background)
        {
            if (dark_background) { return color; }
            return RGB(GetRValue(color) * 55 / 100, GetGValue(color) * 55 / 100, GetBValue(color) * 55 / 100);
        }

        constexpr int kColorLevels{ 6 };            // per channel, 6x6x6 = 216 colours
        constexpr int kFallbackIndicator{ 9 };      // only used when `NPPM_ALLOCATEINDICATOR` fails
        constexpr std::chrono::milliseconds kStatsInterval{ 1000 };   // how often render stats reach the log and the status bar

        // Text conversion tuning
        constexpr double kGamma{ 0.6 };             // global contrast curve, lifts DOOM's dark scenes
        constexpr float kTextureMix{ 0.3f };        // share of texture brightness in wall and flat tones

        // Indicator id for the colour boxes, allocated from Notepad++ only once. (an allocation can't be given back)
        int allocate_block_indicator_id()
        {
            static const int id = [] {
                const std::optional<int> allocated = npp_utils::allocate_indicator_ids(plugin::instance().getNppData()._nppHandle, 1);
                NPPDOOM_LOG_DEBUG("block indicator = {} (allocated {})", allocated.value_or(kFallbackIndicator), allocated.has_value());
                return allocated.value_or(kFallbackIndicator);
            }();
            return id;
        }

        // `bgra` as the engine stores it, with blue in the low byte.
        uint32_t quantize_to_indicator_value(const uint32_t bgra)
        {
            const auto q = [](const uint32_t c) -> uint32_t {
                const uint32_t level = (c * (kColorLevels - 1) + 127) / 255;
                return level * 255 / (kColorLevels - 1);
            };
            const uint32_t b = bgra & 0xFF, g = (bgra >> 8) & 0xFF, r = (bgra >> 16) & 0xFF;
            return SC_INDICVALUEBIT | q(r) | (q(g) << 8) | (q(b) << 16);
        }

        template <std::ranges::random_access_range Values>
        long long count_equal_value_runs(const Values& values)
        {
            long long runs = 0;
            utils::for_each_run(values, [&runs](size_t, size_t) { ++runs; });
            return runs;
        }

        // What the text grid is fitted to. (a change in any of these fits it again)
        struct grid_key final
        {
            int zoom{ 0 };
            int text_w{ 0 }, text_h{ 0 };        // width of 10 cells and the line height (font changes count too)
            int padding{ 0 };                    // text area padding left and right
            LONG client_w{ -1 }, client_h{ -1 };
            bool operator==(const grid_key&) const = default;
        };

        struct frame_stats final
        {
            int frames{ 0 }, intervals{ 0 };
            millis convert_dur{}, sci_dur{}, paint_dur{}, interval_dur{};
            long long sci_calls{ 0 }, runs{ 0 };
        };

        // Editor decorations that would draw over the frame, hidden while DOOM is on screen.
        // (view settings, shared with other documents)
        // These are indentation guides, whitespace and line end marks, the long line edge and the current line highlight.
        class editor_decorations final
        {
        public:
            // Hides each one that shows, keeping its value for the restore.
            // NOTE: One already hidden keeps the value saved before. (a dark mode change sends two restyle notifications)
            void hide(const npp_utils::sci_control& view)
            {
                if (const sci::white_space ws = view.get_view_ws(); ws != sci::white_space::invisible) {
                    _view_ws = ws;
                    view.set_view_ws(sci::white_space::invisible);
                }
                if (view.get_view_eol()) {
                    _view_eol = true;
                    view.set_view_eol(false);
                }
                if (const sci::edge_visual_style edge = view.get_edge_mode(); edge != sci::edge_visual_style::none) {
                    _edge_mode = edge;
                    view.set_edge_mode(sci::edge_visual_style::none);
                }
                if (const sci::indent_view guides = view.get_indentation_guides(); guides != sci::indent_view::none) {
                    _indentation_guides = guides;
                    view.set_indentation_guides(sci::indent_view::none);
                }
                // The current line highlight wins over style backgrounds. (a band over the black of the true colour modes)
                // NOTE: It shows exactly when its element colour is set. (restoring it needs the colour itself)
                if (view.get_element_is_set(sci::element::caret_line_back)) {
                    _caret_line_back = view.get_element_colour(sci::element::caret_line_back);
                    _caret_line_set = true;
                    view.reset_element_colour(sci::element::caret_line_back);
                }
            }

            // Puts back each one still hidden, leaving what Notepad++ has set again. (it sets the next document up before `NPPN_BUFFERACTIVATED` reaches plugins)
            void restore(const npp_utils::sci_control& view)
            {
                if (view.get_indentation_guides() == sci::indent_view::none) {
                    view.set_indentation_guides(_indentation_guides);
                }
                if (_caret_line_set && !view.get_element_is_set(sci::element::caret_line_back)) {
                    view.set_element_colour(sci::element::caret_line_back, _caret_line_back);
                }
                if (view.get_view_ws() == sci::white_space::invisible) { view.set_view_ws(_view_ws); }
                if (!view.get_view_eol()) { view.set_view_eol(_view_eol); }
                if (view.get_edge_mode() == sci::edge_visual_style::none) { view.set_edge_mode(_edge_mode); }
                *this = {};
            }

        private:
            // Saved values, hidden by default. (a decoration off from the start comes back off)
            sci::indent_view _indentation_guides{};
            sci::white_space _view_ws{};
            sci::edge_visual_style _edge_mode{};
            sci::colour_alpha _caret_line_back{ 0 };
            bool _view_eol{ false };
            bool _caret_line_set{ false };
        };

        // Scintilla's page layout cache, which keeps the layout of every visible line between paints.
        // (for the surface debug view only, as its text never changes)
        // NOTE: Hiding the text style instead, to skip drawing the spaces, 
        //       makes the text zero width and the indicator boxes vanish with it.
        class sci_page_layout_cache final
        {
        public:
            void enable(const npp_utils::sci_control& view)
            {
                if (_enabled) { return; }
                _view_mode = view.get_layout_cache();
                if (_view_mode < sci::line_cache::page) {
                    view.set_layout_cache(sci::line_cache::page);
                }
                _enabled = true;
                NPPDOOM_LOG_DEBUG("layout cache {} -> {}"
                    , static_cast<int>(_view_mode), static_cast<int>(view.get_layout_cache())
                );
            }

            // Back to the view's own cache mode.
            void disable(const npp_utils::sci_control& view)
            {
                if (!_enabled) { return; }
                view.set_layout_cache(_view_mode);
                _enabled = false;
                NPPDOOM_LOG_DEBUG("layout cache restored");
            }

        private:
            sci::line_cache _view_mode{};
            bool _enabled{ false };
        };

    } // namespace


    class render_context::impl final
    {
    public:
        impl() = default;
        ~impl();
        impl(const impl&) = delete;
        impl& operator=(const impl&) = delete;

        // View
        bool attach(HWND view_hwnd, uintptr_t canvas_buffer_id);
        void detach();

        void pause();
        void resume();
        void reapply_view_settings();

        HWND get_view_hwnd() const { return _editor.get_hwnd(); }
        uintptr_t get_canvas_buffer_id() const { return _canvas_buffer_id; }

        // Frames
        void present(const ::mj_frame_t& frame) noexcept;
        void cycle_render_mode(int step);
        void toggle_surface_debug() { _surface_debug = !_surface_debug; }

    private:
        // Text grid
        rasterizer::text_grid _grid_with_document_layout(std::vector<char>& bytes);
        rasterizer::text_grid _text_frame_grid();
        void _fill_text_cells(char ch);
        std::string_view _frame_text() const;
        void _replace_whole_document();
        void _ensure_grid();

        // Canvas
        void _release_canvas();

        // Status bar
        void _update_status_bar() const;
        void _restore_status_bar() const;

        // Render modes
        void _update_dark_background();
        void _apply_highlight_styles();
        void _apply_true_color_styles();
        void _apply_block_indicator_style();
        void _apply_render_mode_styles();
        void _clear_styling();
        void _switch_render_mode(render_mode mode);

        // Frame drawing
        steady_clock::time_point _draw_frame_text(const ::mj_frame_t& frame);
        void _build_highlight_styling();
        void _build_true_color_styling(const ::mj_frame_t& frame);
        void _build_backdrop();
        void _fill_block_indicator_range(size_t begin, size_t end, uint32_t value, uint32_t& current_value);
        void _fill_backdrop();
        steady_clock::time_point _draw_color_cells(const ::mj_frame_t& frame);
        void _accumulate_stats(
            steady_clock::time_point begin_tp,
            steady_clock::time_point setup_tp,
            steady_clock::time_point converted_tp,
            steady_clock::time_point sci_tp,
            steady_clock::time_point end_tp
        );

    private:
        // Text grid fitted to the visible area of the view at the current zoom.
        int _cols{ 0 }, _rows{ 0 }, _stride{ 0 };          // `_stride` = `_cols` + '\n'
        std::vector<char> _text_frame_buffer;              // `_rows` * `_stride`
        std::vector<uint32_t> _prev_cell_values;           // `_rows` * `_cols`, 0 = not filled yet
        grid_key _grid_key;
        bool _dark_background{ false };
        rasterizer::tone_lut _gamma_lut{ rasterizer::make_gamma_lut(kGamma) };
        rasterizer::gray_image _gray_frame;               // luma of the current frame
        rasterizer::gray_image _cell_brightness;          // its mean per cell
        rasterizer::area_resizer _resizer;
        std::vector<uint32_t> _cell_pixels;                // average BGRA per cell, for the surface debug view and the true colour modes
        std::vector<uint32_t> _cell_values;                // indicator value per cell, for the surface debug view and the backdrop
        bool _highlight_styles_dark{ false };              // `_dark_background` the highlight styles were made for
        std::vector<char> _style_bytes;                    // style of every document byte, for the styled modes
        std::vector<rasterizer::cell_info> _cells;         // what the G-buffer holds under each cell
        std::vector<uint8_t> _cube_bytes;                  // `rasterizer::cube_color` index of every document byte, for the true colour modes

        npp_utils::sci_control _editor;                    // the view DOOM runs in
        uintptr_t _canvas_buffer_id{ 0 };
        void* _canvas_document{ nullptr };                 // Scintilla document pointer
        editor_decorations _decorations;
        sci_page_layout_cache _page_layout_cache;
        const int _block_indicator_id{ allocate_block_indicator_id() };

        render_mode _applied_mode{ render_mode::mono };    // plain text until the first frame
        render_mode _chosen_mode{ kDefaultRenderMode };    // set up by the next frame, inside its redraw lock
        bool _surface_debug{ false };                      // shown instead of `_chosen_mode`

        frame_stats _stats;
        std::optional<steady_clock::time_point> _last_frame_tp;    // start of the previous frame
        std::wstring _stats_text;                                  // latest stats line for the status bar
    }; // class impl


    //
    // View
    //

    render_context::impl::~impl()
    {
        kExceptionGuard.invoke("view restore", [this] { this->detach(); });
    }

    bool render_context::impl::attach(const HWND view_hwnd, const uintptr_t canvas_buffer_id)
    {
        _canvas_buffer_id = canvas_buffer_id;
        _editor.attach(view_hwnd);
        // Undo collection stays off for the canvas, or every frame's text replacement would pile up for good.
        _editor.set_undo_collection(false);
        _editor.empty_undo_buffer();
        _canvas_document = _editor.get_doc_pointer();

        // Frames are written with `replace_target_minimal`, from Scintilla 5.3.2 as shipped since Notepad++ 8.4.8.
        // NOTE: Checked with a one-space write into the new canvas.
        _editor.target_whole_document();
        if (_editor.replace_target_minimal(" ") != 1) { return false; }

        this->_update_dark_background();
        this->_ensure_grid(); // fits the grid to the view and writes a blank frame
        _decorations.hide(_editor);
        this->_update_status_bar();
        return true;
    }

    void render_context::impl::detach()
    {
        if (!_editor.is_attached()) { return; }
        _page_layout_cache.disable(_editor);
        _decorations.restore(_editor);
        this->_release_canvas();
        this->_restore_status_bar();
        _editor.detach();
    }

    void render_context::impl::pause()
    {
        _page_layout_cache.disable(_editor);
        _decorations.restore(_editor);
    }

    void render_context::impl::resume()
    {
        if (_applied_mode == render_mode::surface_debug) {
            _page_layout_cache.enable(_editor);
        }
        this->_apply_render_mode_styles();
        _decorations.hide(_editor);
        _stats = {};
        _stats_text.clear();      // numbers from before the pause
        _last_frame_tp.reset();     // so the pause doesn't count as a frame interval
        this->_update_status_bar(); // Notepad++ rewrote the field on the buffer switch
    }

    void render_context::impl::reapply_view_settings()
    {
        _decorations.hide(_editor);     // Notepad++ shows some of them again
        this->_apply_render_mode_styles();
        this->_update_status_bar();
    }


    //
    // Frames
    //

    void render_context::impl::present(const ::mj_frame_t& frame) noexcept
    {
        if (_editor.get_doc_pointer() != _canvas_document) { return; }   // a view showing another document keeps it
        const steady_clock::time_point begin_tp = steady_clock::now();
        ::SendMessageW(_editor.get_hwnd(), WM_SETREDRAW, FALSE, 0);
        // NOTE: Only a zero event mask keeps the frame write silent.
        // Plugins widen the mask. (e.g: ComparePlus adds `SC_PERFORMED_USER`, which every indicator fill carries)
        // Each notification reaches Notepad++ and every plugin. (about 10 ms a frame for the fills alone)
        const sci::modification_flags org_event_mask = _editor.get_mod_event_mask();
        _editor.set_mod_event_mask(sci::modification_flags::none);
        // Read-only between frames. (keys, pastes and other plugins can't edit it)
        _editor.set_read_only(false);
        steady_clock::time_point setup_tp = begin_tp, converted_tp = begin_tp;
        bool drawn = false;
        kExceptionGuard.invoke("frame drawing", [&] {
            this->_update_dark_background();
            this->_ensure_grid();
            this->_switch_render_mode(_surface_debug ? render_mode::surface_debug : _chosen_mode);
            setup_tp = steady_clock::now();
            converted_tp = _applied_mode == render_mode::surface_debug
                ? this->_draw_color_cells(frame)
                : this->_draw_frame_text(frame);
            // NOTE: The view can still scroll, as "scroll beyond last line" lets it move past the frame's last row.
            if (_editor.get_first_visible_line() != 0) {
                _editor.set_first_visible_line(0);
            }
            drawn = true;
        });
        _editor.set_read_only(true);
        _editor.set_mod_event_mask(org_event_mask);
        const steady_clock::time_point sci_tp = steady_clock::now();
        ::SendMessageW(_editor.get_hwnd(), WM_SETREDRAW, TRUE, 0);
        ::InvalidateRect(_editor.get_hwnd(), NULL, FALSE);
        ::UpdateWindow(_editor.get_hwnd()); // paint right away so its cost shows up in the stats
        if (drawn) {
            kExceptionGuard.invoke("frame stats", [&] {
                this->_accumulate_stats(begin_tp, setup_tp, converted_tp, sci_tp, steady_clock::now());
            });
        }
    }

    void render_context::impl::cycle_render_mode(const int step)
    {
        constexpr std::array kCycle{ render_mode::mono, render_mode::highlight, render_mode::true_color, render_mode::backdrop };
        constexpr int count = static_cast<int>(kCycle.size());
        const int at = static_cast<int>(std::find(kCycle.begin(), kCycle.end(), _chosen_mode) - kCycle.begin());
        _chosen_mode = kCycle[static_cast<size_t>(((at + step) % count + count) % count)];
        _surface_debug = false;     // also closes the surface debug view
    }


    //
    // Text grid
    //

    // The text frame, or another buffer laid out like the document, such as its styling.
    rasterizer::text_grid render_context::impl::_grid_with_document_layout(std::vector<char>& bytes) { return { _cols, _rows, _stride, bytes }; }
    rasterizer::text_grid render_context::impl::_text_frame_grid() { return this->_grid_with_document_layout(_text_frame_buffer); }

    void render_context::impl::_fill_text_cells(const char ch)
    {
        const rasterizer::text_grid grid = this->_text_frame_grid();
        for (int y = 0; y < _rows; ++y) {
            std::ranges::fill(grid.get_row_cells(y), ch);
        }
    }

    // Frame bytes the document holds, without the last line end. (a document of `_rows` lines)
    std::string_view render_context::impl::_frame_text() const
    {
        const auto text = std::span(_text_frame_buffer).first(_text_frame_buffer.empty() ? 0 : _text_frame_buffer.size() - 1);
        return { text.data(), text.size() };
    }

    // Replaces the whole document with `_text_frame_buffer` and drops every colour cell.
    void render_context::impl::_replace_whole_document()
    {
        _editor.target_whole_document();
        _editor.replace_target(this->_frame_text());
        _editor.set_indicator_current(_block_indicator_id);
        _editor.indicator_clear_range(0, _editor.get_length());
        std::fill(_prev_cell_values.begin(), _prev_cell_values.end(), 0);
        _editor.set_first_visible_line(0);
        _editor.set_x_offset(0);
    }

    // Fits a 4:3 grid into the visible area at the current zoom. (zooming the editor trades glyph size for detail)
    // Cheap to call every frame. (recomputed only when the `grid_key` changes)
    void render_context::impl::_ensure_grid()
    {
        grid_key key;
        key.zoom = _editor.get_zoom();
        key.text_w = _editor.text_width(STYLE_DEFAULT, "0000000000");
        key.text_h = _editor.text_height(0);
        key.padding = _editor.get_margin_left() + _editor.get_margin_right();
        RECT rc{};
        ::GetClientRect(_editor.get_hwnd(), &rc);
        key.client_w = rc.right - rc.left;
        key.client_h = rc.bottom - rc.top;
        if (key == _grid_key && !_text_frame_buffer.empty()) { return; }
        _grid_key = key;

        // Cell size at the current zoom, measured over 10 chars to keep the fractional part of the width.
        const double cell_w = static_cast<double>(key.text_w) / 10.0;
        const double cell_h = static_cast<double>(key.text_h);
        if (cell_w <= 0.0 || cell_h <= 0.0) { return; }

        int margins_w = _editor.get_margin_left() + _editor.get_margin_right();
        for (int i = 0, n = _editor.get_margins(); i < n; ++i) {
            margins_w += _editor.get_margin_width_n(i);
        }
        // Leaves one column spare, since the line number margin can grow by a digit once the grid is written.
        const int avail_cols = static_cast<int>(static_cast<double>(key.client_w - margins_w) / cell_w) - 1;
        const int avail_rows = static_cast<int>(_editor.lines_on_screen());

        int new_cols = avail_cols, new_rows = avail_rows;
        if (avail_cols * cell_w > avail_rows * cell_h * kTargetAspect) {
            new_cols = static_cast<int>(avail_rows * cell_h * kTargetAspect / cell_w);    // height bound
        } else {
            new_rows = static_cast<int>(avail_cols * cell_w / kTargetAspect / cell_h);    // width bound
        }
        // The caps scale the whole grid down. (it keeps its 4:3 shape)
        if (new_cols > kMaxGridCols) {
            new_cols = kMaxGridCols;
            new_rows = static_cast<int>(new_cols * cell_w / kTargetAspect / cell_h);
        }
        if (new_rows > kMaxGridRows) {
            new_rows = kMaxGridRows;
            new_cols = static_cast<int>(new_rows * cell_h * kTargetAspect / cell_w);
        }
        new_cols = std::max(new_cols, kMinGridCols);
        new_rows = std::max(new_rows, kMinGridRows);
        if (new_cols == _cols && new_rows == _rows) { return; }

        _cols = new_cols;
        _rows = new_rows;
        _stride = _cols + 1;
        _text_frame_buffer.assign(static_cast<size_t>(_rows) * _stride, ' ');
        for (int y = 0; y < _rows; ++y) {
            _text_frame_buffer[static_cast<size_t>(y) * _stride + _cols] = '\n';
        }
        _prev_cell_values.assign(static_cast<size_t>(_rows) * _cols, 0);
        this->_replace_whole_document();

        NPPDOOM_LOG_DEBUG("text grid {} x {} (cell {:.2f} x {:.0f} px, zoom {}, view {} x {}, dark {:d})"
            , _cols, _rows, cell_w, cell_h, key.zoom, key.client_w, key.client_h, _dark_background
        );
    }


    //
    // Canvas
    //

    // Hands the canvas back as plain editable text once DOOM stops, if it is still in the view.
    void render_context::impl::_release_canvas()
    {
        if (_editor.get_doc_pointer() != _canvas_document) { return; }
        _editor.set_read_only(false);
        // With undo collection, text typed into it later marks it modified. (closing it asks first)
        _editor.set_undo_collection(true);
        _editor.empty_undo_buffer();
        this->_clear_styling();
        _editor.set_indicator_current(_block_indicator_id);
        _editor.indicator_clear_range(0, _editor.get_length());
    }


    //
    // Status bar
    //

    // Writes the render stats into the language field of the status bar. (Notepad++ has no field for plugins)
    // NOTE: Notepad++ writes the field over on buffer switches and language changes.
    void render_context::impl::_update_status_bar() const
    {
        const std::wstring text = _stats_text.empty()
            ? std::wstring(plugin::kPluginName)
            : std::format(L"{}: {}", plugin::kPluginName, _stats_text);
        ::SendMessageW(plugin::instance().getNppData()._nppHandle, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(text.c_str()));
    }

    // Puts the status bar back to the language name if the canvas is still shown.
    void render_context::impl::_restore_status_bar() const
    {
        const HWND npp = plugin::instance().getNppData()._nppHandle;
        if (static_cast<uintptr_t>(::SendMessageW(npp, NPPM_GETCURRENTBUFFERID, 0, 0)) != _canvas_buffer_id) { return; }
        const std::wstring desc = npp_utils::get_current_language_description(npp);
        ::SendMessageW(npp, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(desc.c_str()));
    }


    //
    // Render modes
    //

    void render_context::impl::_update_dark_background()
    {
        const COLORREF back = static_cast<COLORREF>(_editor.style_get_back(STYLE_DEFAULT));
        _dark_background = (GetRValue(back) * 299 + GetGValue(back) * 587 + GetBValue(back) * 114) < 128 * 1000;
    }

    // Defines a style per look on the editor's font, coloured for the current theme.
    void render_context::impl::_apply_highlight_styles()
    {
        const std::string font = _editor.style_get_font(STYLE_DEFAULT);
        const int size = _editor.style_get_size_fractional(STYLE_DEFAULT);
        const sci::colour back = _editor.style_get_back(STYLE_DEFAULT);
        const sci::colour plain = _editor.style_get_fore(STYLE_DEFAULT);
        const auto define = [&](const int style, const COLORREF fore) {
            _editor.style_set_font(style, font.c_str());
            _editor.style_set_size_fractional(style, size);
            _editor.style_set_back(style, back);
            _editor.style_set_fore(style, static_cast<sci::colour>(fore));
        };
        const COLORREF back_rgb = static_cast<COLORREF>(back), plain_rgb = static_cast<COLORREF>(plain);
        // From the background toward the look's colour. (a stronger tone stands out more on any theme)
        const auto blend = [&](const COLORREF to_rgb, const float tone) {
            const auto mix = [tone](const BYTE from, const BYTE to) {
                return static_cast<BYTE>(static_cast<float>(from) + (static_cast<float>(to) - static_cast<float>(from)) * tone + 0.5f);
            };
            return RGB(mix(GetRValue(back_rgb), GetRValue(to_rgb)), mix(GetGValue(back_rgb), GetGValue(to_rgb)),
                mix(GetBValue(back_rgb), GetBValue(to_rgb)));
        };
        for (size_t i = 0; i < rasterizer::kLookColors.size(); ++i) {
            const uint32_t rgb = rasterizer::kLookColors[i];
            const COLORREF base = rgb ? adapt_to_background(RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF), _dark_background) : plain_rgb;
            define(kLookStyleBase + static_cast<int>(i), blend(base, rasterizer::kLookTones[i]));
        }
        _highlight_styles_dark = _dark_background;
    }

    // Black like a terminal in any theme.
    void render_context::impl::_apply_true_color_styles()
    {
        const std::string font = _editor.style_get_font(STYLE_DEFAULT);
        const int size = _editor.style_get_size_fractional(STYLE_DEFAULT);
        constexpr int levels = rasterizer::kCubeLevels;
        for (int r = 0; r < levels; ++r) {
            for (int g = 0; g < levels; ++g) {
                for (int b = 0; b < levels; ++b) {
                    const int style = kTrueStyleBase + rasterizer::cube_color{ r, g, b }.get_index();
                    const auto channel = [](const int level) { return static_cast<BYTE>(level * 255 / (levels - 1)); };
                    _editor.style_set_font(style, font.c_str());
                    _editor.style_set_size_fractional(style, size);
                    _editor.style_set_back(style, static_cast<sci::colour>(RGB(0, 0, 0)));
                    _editor.style_set_fore(style, static_cast<sci::colour>(RGB(channel(r), channel(g), channel(b))));
                    _editor.style_set_eol_filled(style, true);    // whole rows stay black
                }
            }
        }
    }

    // The block indicator as opaque boxes, under the text for the backdrop or over the spaces for the surface debug view.
    // Never restored, as the indicator is ours.
    void render_context::impl::_apply_block_indicator_style()
    {
        // under_text: true = under the text, false = over it
        const bool under_text = _applied_mode == render_mode::backdrop;
        _editor.indic_set_style(_block_indicator_id, sci::indicator_style::full_box);
        _editor.indic_set_flags(_block_indicator_id, sci::indic_flag::value_fore);
        _editor.indic_set_alpha(_block_indicator_id, sci::alpha::opaque);
        _editor.indic_set_outline_alpha(_block_indicator_id, sci::alpha::opaque);
        _editor.indic_set_under(_block_indicator_id, under_text);
    }

    // Styles and indicator settings of the current mode.
    // NOTE: Notepad++ clears all styles (`SCI_STYLECLEARALL`) on buffer activation and on restyles.
    void render_context::impl::_apply_render_mode_styles()
    {
        if (_applied_mode == render_mode::highlight) {
            this->_apply_highlight_styles();
        }
        else if (is_true_color_mode(_applied_mode)) {
            this->_apply_true_color_styles();
        }
        if (_applied_mode == render_mode::backdrop || _applied_mode == render_mode::surface_debug) {
            this->_apply_block_indicator_style();
        }
    }

    // Back to style 0 everywhere.
    void render_context::impl::_clear_styling()
    {
        _style_bytes.assign(static_cast<size_t>(_editor.get_length()), 0);
        _editor.start_styling(0);
        _editor.set_styling_ex(_style_bytes);
    }

    void render_context::impl::_switch_render_mode(const render_mode mode)
    {
        if (mode == _applied_mode) { return; }
        const render_mode old_mode = _applied_mode;
        _applied_mode = mode;

        if (is_styled_mode(old_mode)) {
            this->_clear_styling();
        }
        if (old_mode == render_mode::backdrop) {
            _editor.set_indicator_current(_block_indicator_id);
            _editor.indicator_clear_range(0, _editor.get_length());
        }
        if (mode == render_mode::surface_debug) {
            this->_fill_text_cells(' ');
            this->_replace_whole_document();
            _page_layout_cache.enable(_editor);
        }
        else if (old_mode == render_mode::surface_debug) {
            _editor.set_indicator_current(_block_indicator_id);
            _editor.indicator_clear_range(0, _editor.get_length());
            _page_layout_cache.disable(_editor);
        }
        this->_apply_render_mode_styles();
        _stats = {};
        NPPDOOM_LOG_DEBUG("----- RENDER MODE: {}", render_mode_name(mode));
    }


    //
    // Frame drawing
    //

    // Draws the frame in a text mode and returns when its own work ended and its Scintilla calls began.
    // Everything a mode computes from the frame runs before that point. (the stats keep the two apart)
    steady_clock::time_point render_context::impl::_draw_frame_text(const ::mj_frame_t& frame)
    {
        const render_mode mode = _applied_mode;

        rasterizer::to_gray(rasterizer::frame_rgb_pixels(frame), frame.width, frame.height, _gray_frame);
        _resizer.resize(_gray_frame, _cols, _rows, _cell_brightness);
        rasterizer::glyph_options opt;
        opt.dark_background = _dark_background || is_true_color_mode(mode);   // true colour draws on black
        opt.texture_detail = mode == render_mode::true_color;
        opt.tone = &_gamma_lut;
        opt.texture_mix = kTextureMix;
        const rasterizer::gbuffer_view gb = rasterizer::frame_gbuffer(frame);
        const rasterizer::text_grid grid = this->_text_frame_grid();
        rasterizer::read_cells(gb, grid, _cells);
        rasterizer::write_glyphs(_cell_brightness, gb, grid, _cells, opt);

        if (mode == render_mode::highlight) {
            this->_build_highlight_styling();
        } else if (is_true_color_mode(mode)) {
            this->_build_true_color_styling(frame);
        } if (mode == render_mode::backdrop) {
            this->_build_backdrop();
        }

        const steady_clock::time_point converted_tp = steady_clock::now();

        {
            // NOTE: Replaces the whole document, not just the frame's length of it. (a stray edit may have changed the length)
            _editor.target_whole_document();
            _editor.replace_target_minimal(this->_frame_text());
            _stats.sci_calls += 2;
        }

        if (is_styled_mode(mode)) {
            if (mode == render_mode::highlight && _highlight_styles_dark != _dark_background) {
                this->_apply_highlight_styles();
            }
            // One call styles the whole document.
            _editor.start_styling(0);
            _editor.set_styling_ex(std::span(_style_bytes).first(this->_frame_text().size()));
            _stats.sci_calls += 2;
        }

        if (mode == render_mode::backdrop) {
            this->_fill_backdrop();
        }
        return converted_tp;
    }

    // Style of every document byte from the look of its cell.
    void render_context::impl::_build_highlight_styling()
    {
        _style_bytes.assign(_text_frame_buffer.size(), 0);   // '\n' keeps style 0
        const rasterizer::text_grid styles = this->_grid_with_document_layout(_style_bytes);
        for (int y = 0; y < _rows; ++y) {
            const std::span<char> row = styles.get_row_cells(y);
            std::ranges::transform(rasterizer::slice_row(_cells, _cols, y), row.begin(),
                [](const rasterizer::cell_info& cell) { return static_cast<char>(kLookStyleBase + static_cast<int>(cell.look)); });
            _stats.runs += count_equal_value_runs(row);
        }
    }

    // Style of every document byte from the picture colour of its cell.
    void render_context::impl::_build_true_color_styling(const ::mj_frame_t& frame)
    {
        _cell_pixels.resize(static_cast<size_t>(_cols) * static_cast<size_t>(_rows));
        _resizer.resize(rasterizer::frame_rgb_pixels(frame), frame.width, frame.height, _cols, _rows, _cell_pixels);
        rasterizer::write_cube_bytes(this->_text_frame_grid(), _cell_pixels, _cube_bytes);

        _style_bytes.resize(_cube_bytes.size());
        std::ranges::transform(_cube_bytes, _style_bytes.begin(), [](const uint8_t cube) { return static_cast<char>(kTrueStyleBase + cube); });
        _stats.runs += count_equal_value_runs(_cube_bytes);
    }

    // Indicator value of the dark picture colour behind the level per cell, 0 for cells left black.
    // Needs `_cell_pixels` from `_build_true_color_styling`.
    void render_context::impl::_build_backdrop()
    {
        _cell_values.resize(_cells.size());
        for (size_t i = 0; i < _cell_values.size(); ++i) {
            const auto bgr = rasterizer::backdrop_color(_cells[i].look, _cell_pixels[i]);
            _cell_values[i] = bgr ? (SC_INDICVALUEBIT | *bgr) : 0;
        }
    }

    // Fills document bytes [begin, end) with the block indicator in `value`, setting the value only when it changes.
    void render_context::impl::_fill_block_indicator_range(const size_t begin, const size_t end, const uint32_t value, uint32_t& current_value)
    {
        if (value != current_value) {
            _editor.set_indicator_value(static_cast<int>(value));
            current_value = value;
            _stats.sci_calls++;
        }
        _editor.indicator_fill_range(static_cast<sci::position>(begin), static_cast<sci::position>(end - begin));
        _stats.sci_calls++;
    }

    // Boxes `_cell_values` under the text, one indicator fill per run of equal colour in a row.
    // NOTE: Fills every box again each frame. (the frame's text replacement drops them)
    void render_context::impl::_fill_backdrop()
    {
        _editor.set_indicator_current(_block_indicator_id);
        _editor.indicator_clear_range(0, _editor.get_length());
        uint32_t current_value = 0;
        for (int y = 0; y < _rows; ++y) {
            const auto values = rasterizer::slice_row(_cell_values, _cols, y);
            const size_t row_pos = static_cast<size_t>(y) * static_cast<size_t>(_stride);
            utils::for_each_run(values, [&](const size_t begin, const size_t end) {
                if (values[begin] == 0) { return; }
                this->_fill_block_indicator_range(row_pos + begin, row_pos + end, values[begin], current_value);
                _stats.runs++;
            });
        }
    }

    // Paints one colour per cell for the surface debug view.
    steady_clock::time_point render_context::impl::_draw_color_cells(const ::mj_frame_t& frame)
    {
        const size_t cell_count = static_cast<size_t>(_cols) * _rows;

        // Average picture colour of every cell.
        _cell_pixels.resize(cell_count);
        _resizer.resize(rasterizer::frame_rgb_pixels(frame), frame.width, frame.height, _cols, _rows, _cell_pixels);

        _cell_values.resize(cell_count);
        const rasterizer::gbuffer_view gb = rasterizer::frame_gbuffer(frame);
        const rasterizer::text_grid grid = this->_text_frame_grid();
        for (int y = 0; y < _rows; ++y) {
            const auto values = rasterizer::slice_row(_cell_values, _cols, y);
            const auto pixels = rasterizer::slice_row(_cell_pixels, _cols, y);
            for (int x = 0; x < _cols; ++x) {
                const size_t i = static_cast<size_t>(x);
                const auto color = rasterizer::surface_debug_color(gb, rasterizer::cell_pixel_rect(gb, grid, x, y));
                values[i] = color ? (SC_INDICVALUEBIT | *color) : quantize_to_indicator_value(pixels[i]);  // 2D parts show their picture colour
            }
        }
        const steady_clock::time_point converted_tp = steady_clock::now();

        _editor.set_indicator_current(_block_indicator_id);

        // Merge equal colours into runs and only fill the runs that differ from the previous frame.
        uint32_t current_value = 0;
        for (int y = 0; y < _rows; ++y) {
            const auto values = rasterizer::slice_row(_cell_values, _cols, y);
            const auto prev = rasterizer::slice_row(_prev_cell_values, _cols, y);
            const size_t row_pos = static_cast<size_t>(y) * static_cast<size_t>(_stride);
            utils::for_each_run(values, [&](const size_t begin, const size_t end) {
                _stats.runs++;
                const uint32_t value = values[begin];
                const auto prev_run = prev.subspan(begin, end - begin);
                if (std::ranges::all_of(prev_run, [value](const uint32_t v) { return v == value; })) { return; }
                std::ranges::fill(prev_run, value);
                this->_fill_block_indicator_range(row_pos + begin, row_pos + end, value, current_value);
            });
        }

        return converted_tp;
    }

    void render_context::impl::_accumulate_stats(
        const steady_clock::time_point begin_tp,
        const steady_clock::time_point setup_tp,
        const steady_clock::time_point converted_tp,
        const steady_clock::time_point sci_tp,
        const steady_clock::time_point end_tp)
    {
        auto& st = _stats;
        if (_last_frame_tp) {
            st.interval_dur += begin_tp - *_last_frame_tp;
            st.intervals++;
        }
        _last_frame_tp = begin_tp;
        st.convert_dur += converted_tp - setup_tp;
        st.sci_dur += (setup_tp - begin_tp) + (sci_tp - converted_tp);    // grid fitting and mode switches at the frame start are Scintilla work
        st.paint_dur += end_tp - sci_tp;
        st.frames++;
        if (st.interval_dur < kStatsInterval) { return; }

        const double n = static_cast<double>(st.frames);
        const double fps = (st.intervals > 0) ? st.intervals / std::chrono::duration<double>(st.interval_dur).count() : 0.0;
        _stats_text = std::format(L"{}x{} {:.0f} fps (conv {:.1f} sci {:.1f} draw {:.1f} ms)"
            , _cols, _rows,
            fps, st.convert_dur.count() / n
            , st.sci_dur.count() / n, st.paint_dur.count() / n
        );

        NPPDOOM_LOG_DEBUG("[{}] {}x{} | {:.1f} fps | convert {:.2f} ms | scintilla {:.2f} ms (calls {}, runs {}) | paint {:.2f} ms"
            , render_mode_name(_applied_mode)
            , _cols, _rows
            , fps
            , st.convert_dur.count() / n
            , st.sci_dur.count() / n
            , st.sci_calls / st.frames
            , st.runs / st.frames
            , st.paint_dur.count() / n
        );
        this->_update_status_bar();
        st = {};
    }


    //
    // render_context
    //

    render_context::render_context() : _impl{ std::make_unique<impl>() } {}
    render_context::~render_context() = default;

    bool render_context::attach(const HWND view_hwnd, const uintptr_t canvas_buffer_id) { return _impl->attach(view_hwnd, canvas_buffer_id); }
    void render_context::detach() { _impl->detach(); }
    void render_context::pause() { _impl->pause(); }
    void render_context::resume() { _impl->resume(); }
    void render_context::reapply_view_settings() { _impl->reapply_view_settings(); }
    HWND render_context::get_view_hwnd() const { return _impl->get_view_hwnd(); }
    uintptr_t render_context::get_canvas_buffer_id() const { return _impl->get_canvas_buffer_id(); }

    void render_context::present(const ::mj_frame_t& frame) noexcept { _impl->present(frame); }
    void render_context::cycle_render_mode(const int step) { _impl->cycle_render_mode(step); }
    void render_context::toggle_surface_debug() { _impl->toggle_surface_debug(); }

} // namespace
