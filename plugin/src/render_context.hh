#pragma once
#include <Windows.h>
#include "ascii_raster.hh"
#include "logger.hh"
#include "mjdoom/mjdoom.h"
#include "npp_utils.hh"
#include "plugin.hh"
#include "sci_control.hh"
#include "utils.hh"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nppdoom
{
    namespace sci = npp_utils::sci;

    // Text grid aspect ratio. (DOOM's 320x200 frame is meant for a 4:3 screen)
    constexpr double kTargetAspect{ 4.0 / 3.0 };
    constexpr int kMinGridCols{ 16 }, kMinGridRows{ 8 };
    constexpr int kMaxGridCols{ MJ_FRAME_WIDTH }, kMaxGridRows{ MJ_FRAME_HEIGHT }; // NOTE: more cells than frame pixels add cost, not detail

    enum class RenderMode
    {
        Mono,           // the frame as text in the editor text colour, glyphs picked from the engine G-buffer
        Highlight,      // `Mono` text coloured by look, with hues only on entities, the held weapon and the exit (so few style runs)
        TrueColor,      // `Mono` text on black, each glyph inked with the picture colour under it, lit level cells textured
        Backdrop,       // `TrueColor` text without the texture detail, over dark boxes of the picture colour behind the level
        SurfaceDebug,   // space cells coloured from the G-buffer (the level as a view-space normal map, the rest by look), 2D parts in their picture colour
    };

    // Styled modes colour their text through Scintilla styles.
    constexpr bool IsStyledMode(const RenderMode mode)
    {
        return mode == RenderMode::Highlight || mode == RenderMode::TrueColor || mode == RenderMode::Backdrop;
    }

    // True colour modes ink each glyph with the picture colour, on black.
    constexpr bool IsTrueColorMode(const RenderMode mode) { return mode == RenderMode::TrueColor || mode == RenderMode::Backdrop; }

    constexpr RenderMode kDefaultRenderMode{ RenderMode::Backdrop };

    inline const char* RenderModeName(const RenderMode mode)
    {
        switch (mode) {
        case RenderMode::Highlight:    return "highlight";
        case RenderMode::TrueColor:    return "true color";
        case RenderMode::Backdrop:     return "backdrop";
        case RenderMode::SurfaceDebug: return "surface debug";
        case RenderMode::Mono:
        default:                       return "mono";
        }
    }

    // Highlight mode styles, one per `ascii_raster::Look`. (plain text documents only use style 0)
    constexpr int kLookStyleBase{ 1 };

    // True colour styles, one per `ascii_raster::CubeColor` index, after Scintilla's predefined styles.
    constexpr int kTrueStyleBase{ STYLE_LASTPREDEFINED + 1 };
    static_assert(kTrueStyleBase + ascii_raster::kCubeLevels * ascii_raster::kCubeLevels * ascii_raster::kCubeLevels - 1 <= STYLE_MAX);

    // `ascii_raster::kLookColors` are made for dark themes; light ones get a darker version.
    inline COLORREF AdaptToBackground(const COLORREF color, const bool dark_background)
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

    // Indicator id for the colour boxes, allocated from Notepad++ once per session. (an allocation can't be given back)
    inline int AllocateBlockIndicatorId()
    {
        static const int id = [] {
            const std::optional<int> allocated = npp_utils::allocate_indicator_ids(plugin::instance().getNppData()._nppHandle, 1);
            NPPDOOM_LOG_DEBUG("block indicator = {} (allocated {})", allocated.value_or(kFallbackIndicator), allocated.has_value());
            return allocated.value_or(kFallbackIndicator);
        }();
        return id;
    }

    // `bgra` as the engine stores it, with blue in the low byte.
    inline uint32_t QuantizeToIndicatorValue(const uint32_t bgra)
    {
        const auto q = [](const uint32_t c) -> uint32_t {
            const uint32_t level = (c * (kColorLevels - 1) + 127) / 255;
            return level * 255 / (kColorLevels - 1);
        };
        const uint32_t b = bgra & 0xFF, g = (bgra >> 8) & 0xFF, r = (bgra >> 16) & 0xFF;
        return SC_INDICVALUEBIT | q(r) | (q(g) << 8) | (q(b) << 16);
    }

    template <std::ranges::random_access_range Values>
    long long CountEqualValueRuns(const Values& values)
    {
        long long runs = 0;
        utils::for_each_run(values, [&runs](size_t, size_t) { ++runs; });
        return runs;
    }

    using Clock = std::chrono::steady_clock;
    using Millis = std::chrono::duration<double, std::milli>;

    struct FrameStats final
    {
        int frames{ 0 }, intervals{ 0 };
        Millis convert_dur{}, sci_dur{}, paint_dur{}, interval_dur{};
        long long sci_calls{ 0 }, runs{ 0 };
    };

    // What the text grid is fitted to. (a change in any of these fits it again)
    struct GridKey final
    {
        int zoom{ 0 };
        int text_w{ 0 }, text_h{ 0 };               // width of 10 cells and the line height (font changes count too)
        int padding{ 0 };                           // text area padding left and right
        LONG client_w{ -1 }, client_h{ -1 };
        bool operator==(const GridKey&) const = default;
    };

    // The view DOOM draws in, with its text grid, render modes and the editor settings changed for them.
    struct RenderContext final
    {
        // Text grid fitted to the visible area of the view at the current zoom.
        int cols{ 0 }, rows{ 0 }, stride{ 0 };          // `stride` = `cols` + '\n'
        std::vector<char> text_frame_buffer;            // `rows` * `stride`
        std::vector<uint32_t> prev_cell_values;         // `rows` * `cols`, 0 = not filled yet
        GridKey grid_key;
        bool dark_background{ false };
        ascii_raster::ToneLut gamma_lut{ ascii_raster::MakeGammaLut(kGamma) };
        ascii_raster::GrayImage gray_frame;             // luma of the current frame
        std::vector<uint32_t> cell_pixels;              // average BGRA per cell, for the surface debug view and the true colour modes
        std::vector<uint32_t> cell_values;              // indicator value per cell, for the surface debug view and the backdrop
        bool highlight_styles_dark{ false };            // `dark_background` the highlight styles were made for
        std::vector<char> style_bytes;                  // style of every document byte, for the styled modes
        std::vector<ascii_raster::Look> cell_looks;     // look of each cell, for the highlight and backdrop modes
        std::vector<uint8_t> cube_bytes;                // `ascii_raster::CubeColor` index of every document byte, for the true colour modes

        uintptr_t active_scintilla_buffer_id{ 0 };

        RenderMode applied_mode{ RenderMode::Mono };    // plain text until the first frame
        RenderMode chosen_mode{ kDefaultRenderMode };   // set up by the next frame, inside its redraw lock
        bool surface_debug{ false };                    // shown instead of `chosen_mode`
        bool block_view_applied{ false };
        bool doom_view_applied{ false };
        bool saved_caret_line_set{ false };
        const int block_indicator_id{ AllocateBlockIndicatorId() };
        npp_utils::sci_control editor;                  // the view DOOM runs in
        sci::line_cache saved_layout_cache{};
        sci::indent_view saved_indentation_guides{};
        sci::white_space saved_view_ws{};
        bool saved_view_eol{ false };
        sci::edge_visual_style saved_edge_mode{};
        sci::colour_alpha saved_caret_line_back{ 0 };
        void* doom_document{ nullptr };                 // document of the DOOM buffer
        FrameStats stats;
        std::optional<Clock::time_point> last_frame_tp; // start of the previous frame
        std::wstring render_stats;                      // latest stats line for the status bar

        // The text frame, or another buffer laid out like the document, such as its styles.
        ascii_raster::TextGrid GridWithDocumentLayout(std::vector<char>& bytes) { return { cols, rows, stride, bytes }; }
        ascii_raster::TextGrid TextFrameGrid() { return GridWithDocumentLayout(text_frame_buffer); }

        void FillTextCells(const char ch)
        {
            const ascii_raster::TextGrid grid = TextFrameGrid();
            for (int y = 0; y < rows; ++y) {
                std::ranges::fill(grid.RowCells(y), ch);
            }
        }

        // Frame bytes the document holds, without the last line end. (a document of `rows` lines)
        std::string_view DocumentText() const
        {
            const auto text = std::span(text_frame_buffer).first(text_frame_buffer.empty() ? 0 : text_frame_buffer.size() - 1);
            return { text.data(), text.size() };
        }

        // Replaces the whole document with `text_frame_buffer` and drops every colour cell.
        void ReplaceWholeDocument()
        {
            editor.target_whole_document();
            editor.replace_target(DocumentText());
            editor.set_indicator_current(block_indicator_id);
            editor.indicator_clear_range(0, editor.get_length());
            std::fill(prev_cell_values.begin(), prev_cell_values.end(), 0);
            editor.set_first_visible_line(0);
            editor.set_x_offset(0);
        }

        // Fits a 4:3 grid into the visible area at the current zoom. (zooming the editor trades glyph size for detail)
        // Cheap to call every frame. (recomputed only when the `GridKey` changes)
        void EnsureGrid()
        {
            const COLORREF back = static_cast<COLORREF>(editor.style_get_back(STYLE_DEFAULT));
            dark_background = (GetRValue(back) * 299 + GetGValue(back) * 587 + GetBValue(back) * 114) < 128 * 1000;

            GridKey key;
            key.zoom = editor.get_zoom();
            key.text_w = editor.text_width(STYLE_DEFAULT, "0000000000");
            key.text_h = editor.text_height(0);
            key.padding = editor.get_margin_left() + editor.get_margin_right();
            RECT rc{};
            ::GetClientRect(editor.get_hwnd(), &rc);
            key.client_w = rc.right - rc.left;
            key.client_h = rc.bottom - rc.top;
            if (key == grid_key && !text_frame_buffer.empty()) { return; }
            grid_key = key;

            // Cell size at the current zoom, measured over 10 chars to keep the fractional part of the width.
            const double cell_w = static_cast<double>(key.text_w) / 10.0;
            const double cell_h = static_cast<double>(key.text_h);
            if (cell_w <= 0.0 || cell_h <= 0.0) { return; }

            int margins_w = editor.get_margin_left() + editor.get_margin_right();
            for (int i = 0, n = editor.get_margins(); i < n; ++i) {
                margins_w += editor.get_margin_width_n(i);
            }
            // Leaves one column spare, since the line number margin can grow by a digit once the grid is written.
            const int avail_cols = static_cast<int>(static_cast<double>(key.client_w - margins_w) / cell_w) - 1;
            const int avail_rows = static_cast<int>(editor.lines_on_screen());

            int new_cols = avail_cols, new_rows = avail_rows;
            if (avail_cols * cell_w > avail_rows * cell_h * kTargetAspect) {
                new_cols = static_cast<int>(avail_rows * cell_h * kTargetAspect / cell_w);    // height bound
            }
            else {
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
            if (new_cols == cols && new_rows == rows) { return; }

            cols = new_cols;
            rows = new_rows;
            stride = cols + 1;
            text_frame_buffer.assign(static_cast<size_t>(rows) * stride, ' ');
            for (int y = 0; y < rows; ++y) {
                text_frame_buffer[static_cast<size_t>(y) * stride + cols] = '\n';
            }
            prev_cell_values.assign(static_cast<size_t>(rows) * cols, 0);
            ReplaceWholeDocument();

            NPPDOOM_LOG_DEBUG("text grid {} x {} (cell {:.2f} x {:.0f} px, zoom {}, view {} x {}, dark {:d})"
                , cols, rows, cell_w, cell_h, key.zoom, key.client_w, key.client_h, dark_background);
        }

        // Sets the view up for the surface debug view while DOOM is on screen.
        void ApplyBlockViewSettings()
        {
            if (block_view_applied) { return; }
            saved_layout_cache = editor.get_layout_cache();

            // NOTE: Hiding the text style to skip drawing spaces doesn't work,
            // since hidden text gets zero width and the indicator boxes vanish with it.
            if (saved_layout_cache < sci::line_cache::page) {
                editor.set_layout_cache(sci::line_cache::page);  // text never changes, keep line layouts
            }
            editor.indic_set_style(block_indicator_id, sci::indicator_style::full_box);
            editor.indic_set_flags(block_indicator_id, sci::indic_flag::value_fore);
            editor.indic_set_alpha(block_indicator_id, sci::alpha::opaque);
            editor.indic_set_outline_alpha(block_indicator_id, sci::alpha::opaque);
            editor.indic_set_under(block_indicator_id, false);
            block_view_applied = true;
            NPPDOOM_LOG_DEBUG("block view settings applied (indicator {}, layout cache {} -> {})"
                , block_indicator_id, static_cast<int>(saved_layout_cache), static_cast<int>(editor.get_layout_cache()));
        }

        // Puts the layout cache back, leaving the indicator style. (the indicator is ours)
        void RestoreViewSettings()
        {
            if (!block_view_applied) { return; }
            editor.set_layout_cache(saved_layout_cache);
            block_view_applied = false;
            NPPDOOM_LOG_DEBUG("block view settings restored");
        }

        // Defines a style per look on the editor's font, coloured for the current theme.
        void ApplyHighlightStyles()
        {
            const std::string font = editor.style_get_font(STYLE_DEFAULT);
            const int size = editor.style_get_size_fractional(STYLE_DEFAULT);
            const sci::colour back = editor.style_get_back(STYLE_DEFAULT);
            const sci::colour plain = editor.style_get_fore(STYLE_DEFAULT);
            const auto define = [&](const int style, const COLORREF fore) {
                editor.style_set_font(style, font.c_str());
                editor.style_set_size_fractional(style, size);
                editor.style_set_back(style, back);
                editor.style_set_fore(style, static_cast<sci::colour>(fore));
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
            for (size_t i = 0; i < ascii_raster::kLookColors.size(); ++i) {
                const uint32_t rgb = ascii_raster::kLookColors[i];
                const COLORREF base = rgb ? AdaptToBackground(RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF), dark_background) : plain_rgb;
                define(kLookStyleBase + static_cast<int>(i), blend(base, ascii_raster::kLookTones[i]));
            }
            highlight_styles_dark = dark_background;
        }

        // Black like a terminal in any theme.
        void ApplyTrueColorStyles()
        {
            const std::string font = editor.style_get_font(STYLE_DEFAULT);
            const int size = editor.style_get_size_fractional(STYLE_DEFAULT);
            constexpr int levels = ascii_raster::kCubeLevels;
            for (int r = 0; r < levels; ++r) {
                for (int g = 0; g < levels; ++g) {
                    for (int b = 0; b < levels; ++b) {
                        const int style = kTrueStyleBase + ascii_raster::CubeColor{ r, g, b }.Index();
                        const auto channel = [](const int level) { return static_cast<BYTE>(level * 255 / (levels - 1)); };
                        editor.style_set_font(style, font.c_str());
                        editor.style_set_size_fractional(style, size);
                        editor.style_set_back(style, static_cast<sci::colour>(RGB(0, 0, 0)));
                        editor.style_set_fore(style, static_cast<sci::colour>(RGB(channel(r), channel(g), channel(b))));
                        editor.style_set_eol_filled(style, true);    // whole rows stay black
                    }
                }
            }
        }

        // Turns off editor decorations that would draw over the frame, only while DOOM is on screen. (view settings, shared with other documents)
        // These are indentation guides, whitespace and line end marks, the long line edge and the current line highlight.
        void ApplyDoomViewSettings()
        {
            if (doom_view_applied) { return; }
            saved_view_ws = editor.get_view_ws();
            saved_view_eol = editor.get_view_eol();
            saved_edge_mode = editor.get_edge_mode();
            editor.set_view_ws(sci::white_space::invisible);
            editor.set_view_eol(false);
            editor.set_edge_mode(sci::edge_visual_style::none);
            HideRestyledDecorations(true);
            doom_view_applied = true;
        }

        // Hides the decorations Notepad++ sets again on restyles, keeping their values for the restore.
        // Unless `take_all`, a decoration that is already hidden keeps its saved value.
        void HideRestyledDecorations(const bool take_all)
        {
            const sci::indent_view guides = editor.get_indentation_guides();
            if (take_all || guides != sci::indent_view::none) {
                saved_indentation_guides = guides;
                editor.set_indentation_guides(sci::indent_view::none);
            }
            // The current line highlight wins over style backgrounds. (a band over the black of the true colour modes)
            // NOTE: It shows exactly when its element colour is set. (restoring it needs the colour itself)
            const bool caret_line_set = editor.get_element_is_set(sci::element::caret_line_back);
            if (take_all || caret_line_set) {
                saved_caret_line_set = caret_line_set;
                saved_caret_line_back = editor.get_element_colour(sci::element::caret_line_back);
                editor.reset_element_colour(sci::element::caret_line_back);
            }
        }

        // NOTE: Values Notepad++ has set again stay. (it sets the next document up before `NPPN_BUFFERACTIVATED` reaches plugins)
        void RestoreDoomViewSettings()
        {
            if (!doom_view_applied) { return; }
            if (editor.get_indentation_guides() == sci::indent_view::none) {
                editor.set_indentation_guides(saved_indentation_guides);
            }
            if (saved_caret_line_set && !editor.get_element_is_set(sci::element::caret_line_back)) {
                editor.set_element_colour(sci::element::caret_line_back, saved_caret_line_back);
            }
            if (editor.get_view_ws() == sci::white_space::invisible) { editor.set_view_ws(saved_view_ws); }
            if (!editor.get_view_eol()) { editor.set_view_eol(saved_view_eol); }
            if (editor.get_edge_mode() == sci::edge_visual_style::none) { editor.set_edge_mode(saved_edge_mode); }
            doom_view_applied = false;
        }

        // The block indicator as an opaque box under the text, for the backdrop mode.
        void ApplyBackdropSettings()
        {
            editor.indic_set_style(block_indicator_id, sci::indicator_style::full_box);
            editor.indic_set_flags(block_indicator_id, sci::indic_flag::value_fore);
            editor.indic_set_alpha(block_indicator_id, sci::alpha::opaque);
            editor.indic_set_outline_alpha(block_indicator_id, sci::alpha::opaque);
            editor.indic_set_under(block_indicator_id, true);
        }

        // Styles and indicator settings of the current mode.
        // NOTE: Notepad++ clears all styles (`SCI_STYLECLEARALL`) on buffer activation and on restyles.
        void ApplyModeSetup()
        {
            if (applied_mode == RenderMode::Highlight) {
                ApplyHighlightStyles();
            }
            else if (IsTrueColorMode(applied_mode)) {
                ApplyTrueColorStyles();
            }
            if (applied_mode == RenderMode::Backdrop) {
                ApplyBackdropSettings();
            }
        }

        // Sets the view up again after Notepad++ restyles it.
        void ReapplyAfterRestyle()
        {
            // NOTE: Takes over only what Notepad++ has really set again. (a dark mode change sends two restyle notifications)
            HideRestyledDecorations(false);
            ApplyModeSetup();
        }

        // Hands the DOOM document back as plain editable text once DOOM stops, if it is still in the view.
        void ReleaseFrameDocument()
        {
            if (editor.get_doc_pointer() != doom_document) { return; }
            editor.set_read_only(false);
            // With undo collection, text typed into it later marks it modified. (closing it asks first)
            editor.set_undo_collection(true);
            editor.empty_undo_buffer();
            ClearStyles();
            editor.set_indicator_current(block_indicator_id);
            editor.indicator_clear_range(0, editor.get_length());
        }

        // Back to style 0 everywhere.
        void ClearStyles()
        {
            style_bytes.assign(static_cast<size_t>(editor.get_length()), 0);
            editor.start_styling(0);
            editor.set_styling_ex(style_bytes);
        }

        void SwitchRenderMode(const RenderMode mode)
        {
            if (mode == applied_mode) { return; }
            const RenderMode old_mode = applied_mode;
            applied_mode = mode;

            if (IsStyledMode(old_mode)) {
                ClearStyles();
            }
            if (old_mode == RenderMode::Backdrop) {
                editor.set_indicator_current(block_indicator_id);
                editor.indicator_clear_range(0, editor.get_length());
            }
            if (mode == RenderMode::SurfaceDebug) {
                FillTextCells(' ');
                ReplaceWholeDocument();
                ApplyBlockViewSettings();
            }
            else if (old_mode == RenderMode::SurfaceDebug) {
                editor.set_indicator_current(block_indicator_id);
                editor.indicator_clear_range(0, editor.get_length());
                RestoreViewSettings();
            }
            ApplyModeSetup();
            stats = {};
            NPPDOOM_LOG_DEBUG("----- RENDER MODE: {}", RenderModeName(mode));
        }

        void StepRenderMode(const int step)
        {
            constexpr std::array kCycle{ RenderMode::Mono, RenderMode::Highlight, RenderMode::TrueColor, RenderMode::Backdrop };
            constexpr int count = static_cast<int>(kCycle.size());
            const int at = static_cast<int>(std::find(kCycle.begin(), kCycle.end(), chosen_mode) - kCycle.begin());
            chosen_mode = kCycle[static_cast<size_t>(((at + step) % count + count) % count)];
            surface_debug = false; // Also closes the surface debug view.
        }

        void ToggleSurfaceDebug() { surface_debug = !surface_debug; }

        void ShowStatus() const
        {
            const std::wstring text = render_stats.empty()
                ? std::wstring(plugin::kPluginName)
                : std::format(L"{}: {}", plugin::kPluginName, render_stats);
            ::SendMessageW(plugin::instance().getNppData()._nppHandle, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(text.c_str()));
        }

        // Puts the status bar back to the language name if the DOOM buffer is still shown.
        void RestoreStatusBar() const
        {
            const HWND npp = plugin::instance().getNppData()._nppHandle;
            if (static_cast<uintptr_t>(::SendMessageW(npp, NPPM_GETCURRENTBUFFERID, 0, 0)) != active_scintilla_buffer_id) { return; }
            const std::wstring desc = npp_utils::get_current_language_description(npp);
            ::SendMessageW(npp, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(desc.c_str()));
        }

        // Takes the new DOOM document over in `view`. `false` when its Scintilla can't write frames.
        bool Attach(const HWND view, const uintptr_t buffer_id)
        {
            active_scintilla_buffer_id = buffer_id;
            editor.attach(view);
            // Undo collection stays off for the DOOM buffer, or every frame's text replacement would pile up for good.
            editor.set_undo_collection(false);
            editor.empty_undo_buffer();
            doom_document = editor.get_doc_pointer();

            // Frames are written with `replace_target_minimal`, from Scintilla 5.3.2 as shipped since Notepad++ 8.4.8.
            // NOTE: Checked with a one-space write into the new document.
            editor.target_whole_document();
            if (editor.replace_target_minimal(" ") != 1) { return false; }

            EnsureGrid(); // fits the grid to the view and writes a blank frame
            ApplyDoomViewSettings();
            return true;
        }

        // Hands the view and the DOOM document back to plain editing, and lets go of the view.
        void Close()
        {
            if (!editor.is_attached()) { return; }
            RestoreViewSettings();
            RestoreDoomViewSettings();
            ReleaseFrameDocument();
            RestoreStatusBar();
            editor.detach();
        }

        void Present(const ::mj_frame_t& frame) noexcept
        {
            if (editor.get_doc_pointer() != doom_document) { return; }   // a view showing another document keeps it
            const Clock::time_point begin_tp = Clock::now();
            ::SendMessageW(editor.get_hwnd(), WM_SETREDRAW, FALSE, 0);
            // NOTE: Only a zero event mask keeps the frame write silent.
            // Plugins widen the mask. (e.g: ComparePlus adds `SC_PERFORMED_USER`, which every indicator fill carries)
            // Each notification reaches Notepad++ and every plugin. (about 10 ms a frame for the fills alone)
            const sci::modification_flags org_event_mask = editor.get_mod_event_mask();
            editor.set_mod_event_mask(sci::modification_flags::none);
            // Read-only between frames. (keys, pastes and other plugins can't edit it)
            editor.set_read_only(false);
            Clock::time_point setup_tp = begin_tp, converted_tp = begin_tp;
            bool drawn = false;
            kExceptionGuard.invoke("frame drawing", [&] {
                EnsureGrid();
                SwitchRenderMode(surface_debug ? RenderMode::SurfaceDebug : chosen_mode);
                setup_tp = Clock::now();
                converted_tp = applied_mode == RenderMode::SurfaceDebug
                    ? DrawColorCells(frame)
                    : DrawFrameText(frame);
                // NOTE: The view can still scroll, as "scroll beyond last line" lets it move past the frame's last row.
                if (editor.get_first_visible_line() != 0) {
                    editor.set_first_visible_line(0);
                }
                drawn = true;
            });
            editor.set_read_only(true);
            editor.set_mod_event_mask(org_event_mask);
            const Clock::time_point sci_tp = Clock::now();
            ::SendMessageW(editor.get_hwnd(), WM_SETREDRAW, TRUE, 0);
            ::InvalidateRect(editor.get_hwnd(), NULL, FALSE);
            ::UpdateWindow(editor.get_hwnd()); // paint right away so its cost shows up in the stats
            if (drawn) {
                kExceptionGuard.invoke("frame stats", [&] {
                    AccumulateStats(begin_tp, setup_tp, converted_tp, sci_tp, Clock::now());
                });
            }
        }

        RenderContext() = default;
        ~RenderContext() { kExceptionGuard.invoke("view restore", [this] { this->Close(); }); }
        RenderContext(const RenderContext&) = delete;
        RenderContext& operator=(const RenderContext&) = delete;

    private:
        // Draws the frame in a text mode and returns when its own work ended and its Scintilla calls began.
        // Everything a mode computes from the frame runs before that point. (the stats keep the two apart)
        Clock::time_point DrawFrameText(const ::mj_frame_t& frame)
        {
            const RenderMode mode = applied_mode;

            ascii_raster::ToGray(ascii_raster::FrameRgbPixels(frame), frame.width, frame.height, gray_frame);
            ascii_raster::EngineOptions opt;
            opt.dark_background = dark_background || IsTrueColorMode(mode);   // true colour draws on black
            opt.texture_detail = mode == RenderMode::TrueColor;
            opt.tone = &gamma_lut;
            opt.texture_mix = kTextureMix;
            const bool needs_looks = mode == RenderMode::Highlight || mode == RenderMode::Backdrop;
            ascii_raster::FromGBuffer(gray_frame, ascii_raster::FrameGBuffer(frame), TextFrameGrid(), opt, needs_looks ? &cell_looks : nullptr);
            if (mode == RenderMode::Highlight) {
                BuildHighlightStyles();
            }
            else if (IsTrueColorMode(mode)) {
                BuildTrueColorStyles(frame);
            }
            if (mode == RenderMode::Backdrop) {
                BuildBackdrop();
            }
            const Clock::time_point converted_tp = Clock::now();

            {
                // NOTE: Replaces the whole document, not just the frame's length of it. (a stray edit may have changed the length)
                editor.target_whole_document();
                editor.replace_target_minimal(DocumentText());
                stats.sci_calls += 2;
            }
            if (IsStyledMode(mode)) {
                if (mode == RenderMode::Highlight && highlight_styles_dark != dark_background) {
                    ApplyHighlightStyles();
                }
                // One call styles the whole document.
                editor.start_styling(0);
                editor.set_styling_ex(std::span(style_bytes).first(DocumentText().size()));
                stats.sci_calls += 2;
            }
            if (mode == RenderMode::Backdrop) {
                FillBackdrop();
            }
            return converted_tp;
        }

        // Style of every document byte from the look of its cell.
        void BuildHighlightStyles()
        {
            style_bytes.assign(text_frame_buffer.size(), 0);   // '\n' keeps style 0
            const ascii_raster::TextGrid styles = GridWithDocumentLayout(style_bytes);
            for (int y = 0; y < rows; ++y) {
                const std::span<char> row = styles.RowCells(y);
                std::ranges::transform(ascii_raster::SliceRow(cell_looks, cols, y), row.begin(),
                    [](const ascii_raster::Look look) { return static_cast<char>(kLookStyleBase + static_cast<int>(look)); });
                stats.runs += CountEqualValueRuns(row);
            }
        }

        // Style of every document byte from the picture colour of its cell.
        void BuildTrueColorStyles(const ::mj_frame_t& frame)
        {
            cell_pixels.resize(static_cast<size_t>(cols) * static_cast<size_t>(rows));
            ascii_raster::ResizeArea(ascii_raster::FrameRgbPixels(frame), frame.width, frame.height, cols, rows, cell_pixels);
            ascii_raster::TrueColorRuns(TextFrameGrid(), cell_pixels, cube_bytes);

            style_bytes.resize(cube_bytes.size());
            std::ranges::transform(cube_bytes, style_bytes.begin(), [](const uint8_t cube) { return static_cast<char>(kTrueStyleBase + cube); });
            stats.runs += CountEqualValueRuns(cube_bytes);
        }

        // Indicator value of the dark picture colour behind the level per cell, 0 for cells left black.
        // Needs `cell_pixels` from `BuildTrueColorStyles`.
        void BuildBackdrop()
        {
            cell_values.resize(cell_looks.size());
            for (size_t i = 0; i < cell_values.size(); ++i) {
                const auto bgr = ascii_raster::BackdropColor(cell_looks[i], cell_pixels[i]);
                cell_values[i] = bgr ? (SC_INDICVALUEBIT | *bgr) : 0;
            }
        }

        // Fills document bytes [begin, end) with the block indicator in `value`, setting the value only when it changes.
        void FillBlockIndicatorRange(const size_t begin, const size_t end, const uint32_t value, uint32_t& current_value)
        {
            if (value != current_value) {
                editor.set_indicator_value(static_cast<int>(value));
                current_value = value;
                stats.sci_calls++;
            }
            editor.indicator_fill_range(static_cast<sci::position>(begin), static_cast<sci::position>(end - begin));
            stats.sci_calls++;
        }

        // Boxes `cell_values` under the text, one indicator fill per run of equal colour in a row.
        // NOTE: Fills every box again each frame. (the frame's text replacement drops them)
        void FillBackdrop()
        {
            editor.set_indicator_current(block_indicator_id);
            editor.indicator_clear_range(0, editor.get_length());
            uint32_t current_value = 0;
            for (int y = 0; y < rows; ++y) {
                const auto values = ascii_raster::SliceRow(cell_values, cols, y);
                const size_t row_pos = static_cast<size_t>(y) * static_cast<size_t>(stride);
                utils::for_each_run(values, [&](const size_t begin, const size_t end) {
                    if (values[begin] == 0) { return; }
                    FillBlockIndicatorRange(row_pos + begin, row_pos + end, values[begin], current_value);
                    stats.runs++;
                });
            }
        }

        // Paints one colour per cell for the surface debug view.
        Clock::time_point DrawColorCells(const ::mj_frame_t& frame)
        {
            const size_t cell_count = static_cast<size_t>(cols) * rows;

            // Average picture colour of every cell.
            cell_pixels.resize(cell_count);
            ascii_raster::ResizeArea(ascii_raster::FrameRgbPixels(frame), frame.width, frame.height, cols, rows, cell_pixels);

            cell_values.resize(cell_count);
            const ascii_raster::GBufferView gb = ascii_raster::FrameGBuffer(frame);
            const ascii_raster::TextGrid grid = TextFrameGrid();
            for (int y = 0; y < rows; ++y) {
                const auto values = ascii_raster::SliceRow(cell_values, cols, y);
                const auto pixels = ascii_raster::SliceRow(cell_pixels, cols, y);
                for (int x = 0; x < cols; ++x) {
                    const size_t i = static_cast<size_t>(x);
                    const auto color = ascii_raster::DebugCellColor(gb, ascii_raster::CellPixelRect(gb, grid, x, y));
                    values[i] = color ? (SC_INDICVALUEBIT | *color) : QuantizeToIndicatorValue(pixels[i]);  // 2D parts show their picture colour
                }
            }
            const Clock::time_point converted_tp = Clock::now();

            editor.set_indicator_current(block_indicator_id);

            // Merge equal colours into runs and only fill the runs that differ from the previous frame.
            uint32_t current_value = 0;
            for (int y = 0; y < rows; ++y) {
                const auto values = ascii_raster::SliceRow(cell_values, cols, y);
                const auto prev = ascii_raster::SliceRow(prev_cell_values, cols, y);
                const size_t row_pos = static_cast<size_t>(y) * static_cast<size_t>(stride);
                utils::for_each_run(values, [&](const size_t begin, const size_t end) {
                    stats.runs++;
                    const uint32_t value = values[begin];
                    const auto prev_run = prev.subspan(begin, end - begin);
                    if (std::ranges::all_of(prev_run, [value](const uint32_t v) { return v == value; })) { return; }
                    std::ranges::fill(prev_run, value);
                    FillBlockIndicatorRange(row_pos + begin, row_pos + end, value, current_value);
                });
            }

            return converted_tp;
        }

        void AccumulateStats(
            const Clock::time_point begin_tp,
            const Clock::time_point setup_tp,
            const Clock::time_point converted_tp,
            const Clock::time_point sci_tp,
            const Clock::time_point end_tp)
        {
            auto& st = stats;
            if (last_frame_tp) {
                st.interval_dur += begin_tp - *last_frame_tp;
                st.intervals++;
            }
            last_frame_tp = begin_tp;
            st.convert_dur += converted_tp - setup_tp;
            st.sci_dur += (setup_tp - begin_tp) + (sci_tp - converted_tp);    // grid fitting and mode switches at the frame start are Scintilla work
            st.paint_dur += end_tp - sci_tp;
            st.frames++;
            if (st.interval_dur < kStatsInterval) { return; }

            const double n = static_cast<double>(st.frames);
            const double fps = (st.intervals > 0) ? st.intervals / std::chrono::duration<double>(st.interval_dur).count() : 0.0;
            render_stats = std::format(L"{}x{} {:.0f} fps (conv {:.1f} sci {:.1f} draw {:.1f} ms)"
                , cols, rows, fps, st.convert_dur.count() / n, st.sci_dur.count() / n, st.paint_dur.count() / n);
            NPPDOOM_LOG_DEBUG("[{}] {}x{} | {:.1f} fps | convert {:.2f} ms | scintilla {:.2f} ms (calls {}, runs {}) | paint {:.2f} ms"
                , RenderModeName(applied_mode)
                , cols, rows
                , fps
                , st.convert_dur.count() / n
                , st.sci_dur.count() / n
                , st.sci_calls / st.frames
                , st.runs / st.frames
                , st.paint_dur.count() / n
            );
            ShowStatus();
            st = {};
        }

    }; // struct

} // namespace
