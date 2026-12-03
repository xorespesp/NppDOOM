#include "plugin_impl.hh"
#include "npp/menuCmdID.h"
#include "logger.hh"
#include "npp_utils.hh"
#include "sci_control.hh"
#include "utils.hh"

#include <atomic>
#include <array>
#include <bit>
#include <chrono>
#include <ranges>
#include <span>
#include <algorithm>
#include <filesystem>
#include <optional>
#include <vector>
#include <Windows.h>
#include <shellapi.h>

#include "mjdoom/mjdoom.h"
#include "ascii_raster.hh"
#include "iwad_source.hh"
#include "nppdoom_version.h"

class DoomEngine;

namespace 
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

    const char* RenderModeName(const RenderMode mode)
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
    COLORREF AdaptToBackground(const COLORREF color, const bool dark_background)
    {
        if (dark_background) { return color; }
        return RGB(GetRValue(color) * 55 / 100, GetGValue(color) * 55 / 100, GetBValue(color) * 55 / 100);
    }

    constexpr int kColorLevels{ 6 };            // per channel, 6x6x6 = 216 colours
    constexpr int kFallbackIndicator{ 9 };      // only used when `NPPM_ALLOCATEINDICATOR` fails
    constexpr std::chrono::milliseconds kFrameInterval{ 30 };
    constexpr std::chrono::milliseconds kStatsInterval{ 1000 };   // how often render stats reach the log and the status bar

    // Text conversion tuning
    constexpr double kGamma{ 0.6 };             // global contrast curve, lifts DOOM's dark scenes
    constexpr float kTextureMix{ 0.3f };        // share of texture brightness in wall and flat tones

    // Indicator id for the colour boxes, allocated from Notepad++ once per session. (an allocation can't be given back)
    int AllocateBlockIndicatorId()
    {
        static const int id = [] {
            const std::optional<int> allocated = npp_utils::allocate_indicator_ids(PluginImpl::instance().getNppData()._nppHandle, 1);
            NPPDOOM_LOG_DEBUG("block indicator = {} (allocated {})", allocated.value_or(kFallbackIndicator), allocated.has_value());
            return allocated.value_or(kFallbackIndicator);
        }();
        return id;
    }

    std::array<bool, 256> s_swallowed_keys{};       // keys DOOM let go of while still physically down, per virtual key

    bool& SwallowedKey(const DWORD vk) { return s_swallowed_keys[vk & 0xFF]; }

    // The character a virtual key types without modifiers, in lowercase; 0 for none.
    int KeyChar(const DWORD vk)
    {
        const UINT ch = ::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR);    // letters come uppercase, dead keys with the top bit set
        return (ch >= ' ' && ch < 0x7F) ? std::tolower(static_cast<int>(ch)) : 0;
    }

    // `bgra` as the engine stores it, with blue in the low byte.
    uint32_t QuantizeToIndicatorValue(const uint32_t bgra)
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

        std::atomic_bool paused{ true };                // no engine ticks
        bool ticking{ false };                          // the engine timer is inside `MJ_Tick`
        bool stop_requested{ false };                   // a pending stop, asked for where DOOM can't stop yet (inside the tick or an exception guard); the timer or the menu command does it

        uintptr_t active_scintilla_buffer_id{ 0 };

        std::filesystem::path plugin_image_path;
        std::filesystem::path resource_dir_path;
        std::optional<SelectedIWADSource> iwad;         // NOTE: ahead of `hDoomMod` (the engine module unloads first)
        utils::unique_module hDoomMod;
        mj_create_fn fnCreate{ nullptr };
        mj_tick_fn fnTick{ nullptr };
        mj_post_key_fn fnPostKey{ nullptr };
        std::optional<std::wstring> engine_error;       // the error DOOM stopped with, if any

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
        std::array<int, 256> held_keys{};               // engine key DOOM holds down per virtual key, 0 when up

        int& HeldKey(const DWORD vk) { return held_keys[vk & 0xFF]; }

        // Posts a key to the engine and remembers which keys it holds down.
        void PostKey(const DWORD vk, const int key, const int ch, const bool pressed)
        {
            HeldKey(vk) = pressed ? key : 0;
            // An engine key that several virtual keys send goes up only when none of them holds it.
            if (!pressed && std::find(held_keys.begin(), held_keys.end(), key) != held_keys.end()) { return; }
            fnPostKey(pressed ? 1 : 0, key, ch);
        }

        // Lets go of every key DOOM holds when it stops getting keys.
        void ReleaseHeldKeys()
        {
            for (size_t vk = 0; vk < held_keys.size(); ++vk) {
                if (held_keys[vk]) {
                    fnPostKey(0, held_keys[vk], 0);
                    held_keys[vk] = 0;
                    s_swallowed_keys[vk] = true;  // repeats and release of a key still down skip the new focus
                }
            }
        }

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
                ? std::wstring(PluginImpl::kPluginName)
                : std::format(L"{}: {}", PluginImpl::kPluginName, render_stats);
            ::SendMessageW(PluginImpl::instance().getNppData()._nppHandle, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(text.c_str()));
        }

        // Puts the status bar back to the language name if the DOOM buffer is still shown.
        void RestoreStatusBar() const
        {
            const HWND npp = PluginImpl::instance().getNppData()._nppHandle;
            if (static_cast<uintptr_t>(::SendMessageW(npp, NPPM_GETCURRENTBUFFERID, 0, 0)) != active_scintilla_buffer_id) { return; }
            const std::wstring desc = npp_utils::get_current_language_description(npp);
            ::SendMessageW(npp, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(desc.c_str()));
        }

        RenderContext()
        {
            plugin_image_path = utils::get_current_module_image_path();
            resource_dir_path = plugin_image_path.parent_path();
            NPPDOOM_LOG_DEBUG(L"plugin_image_path = {}", plugin_image_path.native());
            NPPDOOM_LOG_DEBUG(L"resource_dir_path = {}", resource_dir_path.native());

            hDoomMod = utils::load_library(resource_dir_path / "MJDOOM.dll");
            const auto getApiVersion = std::bit_cast<mj_get_api_version_fn>(::GetProcAddress(hDoomMod.get(), "MJ_GetApiVersion"));
            const int apiVersion = getApiVersion ? getApiVersion() : -1;
            if (apiVersion == MJ_API_VERSION) {
                fnCreate = std::bit_cast<mj_create_fn>(::GetProcAddress(hDoomMod.get(), "MJ_Create"));
                fnTick = std::bit_cast<mj_tick_fn>(::GetProcAddress(hDoomMod.get(), "MJ_Tick"));
                fnPostKey = std::bit_cast<mj_post_key_fn>(::GetProcAddress(hDoomMod.get(), "MJ_PostKey"));
            }
            NPPDOOM_LOG_DEBUG("hDoomMod = {}, MJDOOM API {} (expected {})", static_cast<const void*>(hDoomMod.get()), apiVersion, MJ_API_VERSION);
        }

        RenderContext(const RenderContext&) = delete;
        RenderContext& operator=(const RenderContext&) = delete;
    }; // struct

    utils::unique_hook s_key_hook;
    std::unique_ptr<RenderContext> s_render_ctx;
    std::optional<std::wstring> s_unreported_error;    // a caught failure with no DOOM running to report it

    // Runs a menu command, then the stop or error it caused, safe outside the tick. (Run DOOM can fail before its timer exists)
    template <void (*Command)()>
    void GuardedCommand() noexcept
    {
        s_unreported_error.reset();
        kExceptionGuard.invoke("menu command", Command);
        if (s_render_ctx && s_render_ctx->stop_requested) {
            kExceptionGuard.invoke("menu command", PluginImpl::COMMAND_StopDOOM);
        }
        if (s_unreported_error) {
            kExceptionGuard.invoke("menu command", [] {
                const std::wstring text = L"NppDOOM failed.\n\n" + *s_unreported_error;
                ::MessageBoxW(PluginImpl::instance().getNppData()._nppHandle, text.c_str(), PluginImpl::kPluginName.data(), MB_OK | MB_ICONERROR);
            });
            s_unreported_error.reset();
        }
    }

} // namespace

// Hosts MJDOOM in Notepad++, drawing frames into the DOOM buffer and passing keys to the engine.
class DoomEngine final
{
public:
    static void Present(void* userctx, const mj_frame_t* frame_ptr) noexcept
    {
        const mj_frame_t& frame = *frame_ptr;
        auto& render_ctx = *static_cast<RenderContext*>(userctx);
        if (render_ctx.editor.get_doc_pointer() != render_ctx.doom_document) { return; }   // a view showing another document keeps it
        const Clock::time_point begin_tp = Clock::now();
        ::SendMessageW(render_ctx.editor.get_hwnd(), WM_SETREDRAW, FALSE, 0);
        // NOTE: Only a zero event mask keeps the frame write silent.
        // Plugins widen the mask. (e.g: ComparePlus adds `SC_PERFORMED_USER`, which every indicator fill carries)
        // Each notification reaches Notepad++ and every plugin. (about 10 ms a frame for the fills alone)
        const sci::modification_flags org_event_mask = render_ctx.editor.get_mod_event_mask();
        render_ctx.editor.set_mod_event_mask(sci::modification_flags::none);
        // Read-only between frames. (keys, pastes and other plugins can't edit it)
        render_ctx.editor.set_read_only(false);
        Clock::time_point setup_tp = begin_tp, converted_tp = begin_tp;
        bool drawn = false;
        kExceptionGuard.invoke("frame drawing", [&] {
            render_ctx.EnsureGrid();
            render_ctx.SwitchRenderMode(render_ctx.surface_debug ? RenderMode::SurfaceDebug : render_ctx.chosen_mode);
            setup_tp = Clock::now();
            converted_tp = render_ctx.applied_mode == RenderMode::SurfaceDebug
                ? _drawColorCells(render_ctx, frame)
                : _drawText(render_ctx, frame);
            // NOTE: The view can still scroll, as "scroll beyond last line" lets it move past the frame's last row.
            if (render_ctx.editor.get_first_visible_line() != 0) {
                render_ctx.editor.set_first_visible_line(0);
            }
            drawn = true;
        });
        render_ctx.editor.set_read_only(true);
        render_ctx.editor.set_mod_event_mask(org_event_mask);
        const Clock::time_point sci_tp = Clock::now();
        ::SendMessageW(render_ctx.editor.get_hwnd(), WM_SETREDRAW, TRUE, 0);
        ::InvalidateRect(render_ctx.editor.get_hwnd(), NULL, FALSE);
        ::UpdateWindow(render_ctx.editor.get_hwnd()); // paint right away so its cost shows up in the stats
        if (drawn) {
            kExceptionGuard.invoke("frame stats", [&] {
                _accumulateStats(render_ctx, begin_tp, setup_tp, converted_tp, sci_tp, Clock::now());
            });
        }
    }

    // Quit from the menu or a fatal error, called inside `MJ_Create` / `MJ_Tick`. (which then return 0)
    static void OnExit(void* userctx, int code, const mj_u8char_t* message) noexcept
    {
        auto& render_ctx = *static_cast<RenderContext*>(userctx);
        kExceptionGuard.invoke("engine exit", [&] {
            const std::wstring text = message ? utils::string::utf8_to_wide(message) : L"";
            NPPDOOM_LOG_INFO(L"----- ENGINE EXIT ({}) {}", code, text);
            if (code != 0) {
                render_ctx.engine_error = text;    // waits until `COMMAND_StopDOOM` can show it
            }
        });
    }

    static void OnLog(void* /*userctx*/, int level, const mj_u8char_t* line) noexcept
    {
        kExceptionGuard.invoke("engine log", [&] {
            const std::wstring text = utils::string::utf8_to_wide(line);
            if (level == MJ_LOG_ERROR) {
                NPPDOOM_LOG_WARN(L"[MJDOOM] {}", text);
            } else {
                NPPDOOM_LOG_INFO(L"[MJDOOM] {}", text);
            }
        });
    }

private:
    // Draws the frame in a text mode and returns when its own work ended and its Scintilla calls began.
    // Everything a mode computes from the frame runs before that point. (the stats keep the two apart)
    static Clock::time_point _drawText(RenderContext& render_ctx, const mj_frame_t& frame)
    {
        const RenderMode mode = render_ctx.applied_mode;

        ascii_raster::ToGray(ascii_raster::FrameRgbPixels(frame), frame.width, frame.height, render_ctx.gray_frame);
        ascii_raster::EngineOptions opt;
        opt.dark_background = render_ctx.dark_background || IsTrueColorMode(mode);   // true colour draws on black
        opt.texture_detail = mode == RenderMode::TrueColor;
        opt.tone = &render_ctx.gamma_lut;
        opt.texture_mix = kTextureMix;
        const bool needs_looks = mode == RenderMode::Highlight || mode == RenderMode::Backdrop;
        ascii_raster::FromGBuffer(render_ctx.gray_frame, ascii_raster::FrameGBuffer(frame), render_ctx.TextFrameGrid(), opt, needs_looks ? &render_ctx.cell_looks : nullptr);
        if (mode == RenderMode::Highlight) {
            _buildHighlightStyles(render_ctx);
        }
        else if (IsTrueColorMode(mode)) {
            _buildTrueColorStyles(render_ctx, frame);
        }
        if (mode == RenderMode::Backdrop) {
            _buildBackdrop(render_ctx);
        }
        const Clock::time_point converted_tp = Clock::now();

        {
            // NOTE: Replaces the whole document, not just the frame's length of it. (a stray edit may have changed the length)
            render_ctx.editor.target_whole_document();
            render_ctx.editor.replace_target_minimal(render_ctx.DocumentText());
            render_ctx.stats.sci_calls += 2;
        }
        if (IsStyledMode(mode)) {
            if (mode == RenderMode::Highlight && render_ctx.highlight_styles_dark != render_ctx.dark_background) {
                render_ctx.ApplyHighlightStyles();
            }
            // One call styles the whole document.
            render_ctx.editor.start_styling(0);
            render_ctx.editor.set_styling_ex(std::span(render_ctx.style_bytes).first(render_ctx.DocumentText().size()));
            render_ctx.stats.sci_calls += 2;
        }
        if (mode == RenderMode::Backdrop) {
            _fillBackdrop(render_ctx);
        }
        return converted_tp;
    }

    // Style of every document byte from the look of its cell.
    static void _buildHighlightStyles(RenderContext& render_ctx)
    {
        render_ctx.style_bytes.assign(render_ctx.text_frame_buffer.size(), 0);   // '\n' keeps style 0
        const ascii_raster::TextGrid styles = render_ctx.GridWithDocumentLayout(render_ctx.style_bytes);
        for (int y = 0; y < render_ctx.rows; ++y) {
            const std::span<char> row = styles.RowCells(y);
            std::ranges::transform(ascii_raster::SliceRow(render_ctx.cell_looks, render_ctx.cols, y), row.begin(),
                [](const ascii_raster::Look look) { return static_cast<char>(kLookStyleBase + static_cast<int>(look)); });
            render_ctx.stats.runs += CountEqualValueRuns(row);
        }
    }

    // Style of every document byte from the picture colour of its cell.
    static void _buildTrueColorStyles(RenderContext& render_ctx, const mj_frame_t& frame)
    {
        render_ctx.cell_pixels.resize(static_cast<size_t>(render_ctx.cols) * static_cast<size_t>(render_ctx.rows));
        ascii_raster::ResizeArea(ascii_raster::FrameRgbPixels(frame), frame.width, frame.height, render_ctx.cols, render_ctx.rows, render_ctx.cell_pixels);
        ascii_raster::TrueColorRuns(render_ctx.TextFrameGrid(), render_ctx.cell_pixels, render_ctx.cube_bytes);

        render_ctx.style_bytes.resize(render_ctx.cube_bytes.size());
        std::ranges::transform(render_ctx.cube_bytes, render_ctx.style_bytes.begin(), [](const uint8_t cube) { return static_cast<char>(kTrueStyleBase + cube); });
        render_ctx.stats.runs += CountEqualValueRuns(render_ctx.cube_bytes);
    }

    // Indicator value of the dark picture colour behind the level per cell, 0 for cells left black.
    // Needs `cell_pixels` from `_buildTrueColorStyles`.
    static void _buildBackdrop(RenderContext& render_ctx)
    {
        render_ctx.cell_values.resize(render_ctx.cell_looks.size());
        for (size_t i = 0; i < render_ctx.cell_values.size(); ++i) {
            const auto bgr = ascii_raster::BackdropColor(render_ctx.cell_looks[i], render_ctx.cell_pixels[i]);
            render_ctx.cell_values[i] = bgr ? (SC_INDICVALUEBIT | *bgr) : 0;
        }
    }

    // Fills document bytes [begin, end) with the block indicator in `value`, setting the value only when it changes.
    static void _fillBlockIndicatorRange(RenderContext& render_ctx, const size_t begin, const size_t end, const uint32_t value, uint32_t& current_value)
    {
        if (value != current_value) {
            render_ctx.editor.set_indicator_value(static_cast<int>(value));
            current_value = value;
            render_ctx.stats.sci_calls++;
        }
        render_ctx.editor.indicator_fill_range(static_cast<sci::position>(begin), static_cast<sci::position>(end - begin));
        render_ctx.stats.sci_calls++;
    }

    // Boxes `cell_values` under the text, one indicator fill per run of equal colour in a row.
    // NOTE: Fills every box again each frame. (the frame's text replacement drops them)
    static void _fillBackdrop(RenderContext& render_ctx)
    {
        render_ctx.editor.set_indicator_current(render_ctx.block_indicator_id);
        render_ctx.editor.indicator_clear_range(0, render_ctx.editor.get_length());
        uint32_t current_value = 0;
        for (int y = 0; y < render_ctx.rows; ++y) {
            const auto values = ascii_raster::SliceRow(render_ctx.cell_values, render_ctx.cols, y);
            const size_t row_pos = static_cast<size_t>(y) * static_cast<size_t>(render_ctx.stride);
            utils::for_each_run(values, [&](const size_t begin, const size_t end) {
                if (values[begin] == 0) { return; }
                _fillBlockIndicatorRange(render_ctx, row_pos + begin, row_pos + end, values[begin], current_value);
                render_ctx.stats.runs++;
            });
        }
    }

    // Paints one colour per cell for the surface debug view.
    static Clock::time_point _drawColorCells(RenderContext& render_ctx, const mj_frame_t& frame)
    {
        const size_t cell_count = static_cast<size_t>(render_ctx.cols) * render_ctx.rows;

        // Average picture colour of every cell.
        render_ctx.cell_pixels.resize(cell_count);
        ascii_raster::ResizeArea(ascii_raster::FrameRgbPixels(frame), frame.width, frame.height, render_ctx.cols, render_ctx.rows, render_ctx.cell_pixels);

        render_ctx.cell_values.resize(cell_count);
        const ascii_raster::GBufferView gb = ascii_raster::FrameGBuffer(frame);
        const ascii_raster::TextGrid grid = render_ctx.TextFrameGrid();
        for (int y = 0; y < render_ctx.rows; ++y) {
            const auto values = ascii_raster::SliceRow(render_ctx.cell_values, render_ctx.cols, y);
            const auto pixels = ascii_raster::SliceRow(render_ctx.cell_pixels, render_ctx.cols, y);
            for (int x = 0; x < render_ctx.cols; ++x) {
                const size_t i = static_cast<size_t>(x);
                const auto color = ascii_raster::DebugCellColor(gb, ascii_raster::CellPixelRect(gb, grid, x, y));
                values[i] = color ? (SC_INDICVALUEBIT | *color) : QuantizeToIndicatorValue(pixels[i]);  // 2D parts show their picture colour
            }
        }
        const Clock::time_point converted_tp = Clock::now();

        render_ctx.editor.set_indicator_current(render_ctx.block_indicator_id);

        // Merge equal colours into runs and only fill the runs that differ from the previous frame.
        uint32_t current_value = 0;
        for (int y = 0; y < render_ctx.rows; ++y) {
            const auto values = ascii_raster::SliceRow(render_ctx.cell_values, render_ctx.cols, y);
            const auto prev = ascii_raster::SliceRow(render_ctx.prev_cell_values, render_ctx.cols, y);
            const size_t row_pos = static_cast<size_t>(y) * static_cast<size_t>(render_ctx.stride);
            utils::for_each_run(values, [&](const size_t begin, const size_t end) {
                render_ctx.stats.runs++;
                const uint32_t value = values[begin];
                const auto prev_run = prev.subspan(begin, end - begin);
                if (std::ranges::all_of(prev_run, [value](const uint32_t v) { return v == value; })) { return; }
                std::ranges::fill(prev_run, value);
                _fillBlockIndicatorRange(render_ctx, row_pos + begin, row_pos + end, value, current_value);
            });
        }

        return converted_tp;
    }

    static void _accumulateStats(
        RenderContext& render_ctx,
        const Clock::time_point begin_tp,
        const Clock::time_point setup_tp,
        const Clock::time_point converted_tp,
        const Clock::time_point sci_tp,
        const Clock::time_point end_tp)
    {
        auto& st = render_ctx.stats;
        if (render_ctx.last_frame_tp) {
            st.interval_dur += begin_tp - *render_ctx.last_frame_tp;
            st.intervals++;
        }
        render_ctx.last_frame_tp = begin_tp;
        st.convert_dur += converted_tp - setup_tp;
        st.sci_dur += (setup_tp - begin_tp) + (sci_tp - converted_tp);    // grid fitting and mode switches at the frame start are Scintilla work
        st.paint_dur += end_tp - sci_tp;
        st.frames++;
        if (st.interval_dur < kStatsInterval) { return; }

        const double n = static_cast<double>(st.frames);
        const double fps = (st.intervals > 0) ? st.intervals / std::chrono::duration<double>(st.interval_dur).count() : 0.0;
        render_ctx.render_stats = std::format(L"{}x{} {:.0f} fps (conv {:.1f} sci {:.1f} draw {:.1f} ms)"
            , render_ctx.cols, render_ctx.rows, fps, st.convert_dur.count() / n, st.sci_dur.count() / n, st.paint_dur.count() / n);
        NPPDOOM_LOG_DEBUG("[{}] {}x{} | {:.1f} fps | convert {:.2f} ms | scintilla {:.2f} ms (calls {}, runs {}) | paint {:.2f} ms"
            , RenderModeName(render_ctx.applied_mode)
            , render_ctx.cols, render_ctx.rows
            , fps
            , st.convert_dur.count() / n
            , st.sci_dur.count() / n
            , st.sci_calls / st.frames
            , st.runs / st.frames
            , st.paint_dur.count() / n
        );
        render_ctx.ShowStatus();
        st = {};
    }

public:
    // Forwards a Windows virtual key to the engine as its bound key and its own character; `false` for keys DOOM doesn't use.
    static bool processKeyEventForDoom(
        const DWORD vkCode,
        const bool isKeyPressed)
    {
        int key{};
        if (!s_render_ctx || !s_render_ctx->fnPostKey || !_mapDoomKeyCode(vkCode, key)) {
            return false;
        }
        s_render_ctx->PostKey(vkCode, key, KeyChar(vkCode), isKeyPressed);
        return true;
    }

private:
    static bool _mapDoomKeyCode(
        const DWORD vkCode,
        int& key/* out */)
    {
        /**
         * F           : Fire
         * E           : Use
         * W/A/S/D     : Forward / Strafe Left / Backward / Strafe Right
         * Up/Down     : Forward / Backward
         * Left/Right  : Turn Left / Turn Right
         * Shift       : Run
         * Escape      : Open / Close Menu
         * Enter       : Select Menu Item
         * Space       : Use
         * Tab         : Automap
         * Backspace   : Menu Back / Erase
         * -/=         : Smaller / Larger View, Automap Zoom
         * F1          : Help Screen
         * Other letters and digits pass through unchanged.
         */
        const bool isAlphaOrNumber =
            ('A' <= vkCode && vkCode <= 'Z') ||
            ('0' <= vkCode && vkCode <= '9');

        if (isAlphaOrNumber)
        {
            // Sent as the keys of MJDOOM's default bindings. (fire = right Ctrl, use = space, strafe = `,` / `.`)
            switch (vkCode) {
            case 'F':        key = MJ_KEY_RCTRL; return true;
            case 'E':        key = ' '; return true;
            case 'W':        key = MJ_KEY_UPARROW; return true;
            case 'A':        key = ','; return true;
            case 'S':        key = MJ_KEY_DOWNARROW; return true;
            case 'D':        key = '.'; return true;
            default:
                key = std::tolower(static_cast<int>(vkCode));
                return true;
            }
        }
        else
        {
            switch (vkCode) {
            case VK_UP:      key = MJ_KEY_UPARROW; return true;
            case VK_LEFT:    key = MJ_KEY_LEFTARROW; return true;
            case VK_DOWN:    key = MJ_KEY_DOWNARROW; return true;
            case VK_RIGHT:   key = MJ_KEY_RIGHTARROW; return true;
            case VK_RETURN:  key = MJ_KEY_ENTER; return true;
            case VK_ESCAPE:  key = MJ_KEY_ESCAPE; return true;
            case VK_SHIFT:   key = MJ_KEY_RSHIFT; return true;
            case VK_F1:      key = MJ_KEY_F1; return true;
            case VK_SPACE:   key = ' '; return true;
            case VK_TAB:     key = MJ_KEY_TAB; return true;
            case VK_BACK:    key = MJ_KEY_BACKSPACE; return true;
            case VK_OEM_MINUS: key = '-'; return true;
            case VK_OEM_PLUS:  key = '='; return true;
            default:         break;
            }
        }

        return false;
    }

}; // class



// Keys that edit a Scintilla document or move its caret.
static bool IsEditingKey(const DWORD vk)
{
    switch (vk) {
    case VK_DELETE: case VK_INSERT: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        return true;
    default:
        return ::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) != 0;
    }
}

// DOOM takes keys only while its view has the focus. (dialogs and panels keep theirs)
static bool DoomTakesKeys()
{
    if (!s_render_ctx || s_render_ctx->paused || ::GetFocus() != s_render_ctx->editor.get_hwnd()) { return false; }
    // NOTE: Menus and window moves count as elsewhere. (they read keys while the focus stays on the view)
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    return !(::GetGUIThreadInfo(::GetCurrentThreadId(), &gui)
        && (gui.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE)) != 0);
}

// `WH_KEYBOARD` hook procedure on the Notepad++ UI thread. (not the global `WH_KEYBOARD_LL`)
// https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc
static LRESULT CALLBACK _KeyHookProc(
    const int nCode,
    const WPARAM wParam,
    const LPARAM lParam) noexcept
try
{
    // NOTE: `HC_NOREMOVE` reports a key a peek left in the queue, and the same key comes again with `HC_ACTION`.
    if (nCode == HC_ACTION)
    {
        // https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc#lparam-in
        // https://learn.microsoft.com/ko-kr/windows/win32/inputdev/about-keyboard-input#keystroke-message-flags
        const WORD vkCode = LOWORD(wParam);
        const WORD keyFlags = HIWORD(lParam);
        const WORD repeatCount = LOWORD(lParam);                            // repeat count, above 1 when several keydowns were combined into one message
        const bool isExtendedKey = (keyFlags & KF_EXTENDED) == KF_EXTENDED; // extended-key flag, 1 if scancode has 0xE0 prefix
        const bool wasKeyDown = (keyFlags & KF_REPEAT) == KF_REPEAT;        // previous key-state flag, 1 on autorepeat
        const bool isKeyReleased = (keyFlags & KF_UP) == KF_UP;             // transition-state flag, 1 on keyup

        bool bHandled = false;

        // Ctrl and Alt combinations stay with Notepad++, as the key mapping passes neither modifier to DOOM.
        const bool doomFocused = DoomTakesKeys();
        const bool withModifier = ::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0;

        // After DOOM lets go of a key that is still down, its repeats and release go nowhere, and a fresh press counts again.
        if (SwallowedKey(vkCode)) {
            if (isKeyReleased) { SwallowedKey(vkCode) = false; bHandled = true; }
            else if (wasKeyDown) { bHandled = true; }
            else { SwallowedKey(vkCode) = false; }
        }
        if (!bHandled && isKeyReleased)
        {
            // A release goes to DOOM only for a key it holds, wherever the focus is.
            // Every other release goes to Notepad++. (it saw the key go down)
            if (s_render_ctx && s_render_ctx->HeldKey(vkCode)) {
                s_render_ctx->PostKey(vkCode, s_render_ctx->HeldKey(vkCode), 0, false);
                bHandled = doomFocused;
            }
        }
        else if (!bHandled && doomFocused && !withModifier)
        {
            if (DoomEngine::processKeyEventForDoom(vkCode, true))
            {
                bHandled = true;
            }
            else
            {
                const bool isFirstKeyDown = !wasKeyDown;
                switch (vkCode) {
                case VK_OEM_PERIOD:
                    if (isFirstKeyDown) { s_render_ctx->StepRenderMode(1); }
                    bHandled = true;
                    break;
                case VK_OEM_COMMA:
                    if (isFirstKeyDown) { s_render_ctx->StepRenderMode(-1); }
                    bHandled = true;
                    break;
                case VK_F12:
                    if (isFirstKeyDown) { s_render_ctx->ToggleSurfaceDebug(); }
                    bHandled = true;
                    break;
                default:
                    // Keys that would edit the frame document or move its caret go nowhere.
                    bHandled = IsEditingKey(vkCode);
                    break;
                }
            }

        }

        if (bHandled)
        {
            NPPDOOM_LOG_TRACE("{}() : HANDLE {} (vkCode 0x{:X}, extKey {:d}, rptCnt {})"
                , __func__
                , (isKeyReleased) ? "KEYUP" : "KEYDOWN"
                , vkCode
                , isExtendedKey
                , repeatCount
            );

            return 1;// block key event
        }
    }

    return ::CallNextHookEx(s_key_hook.get(), nCode, wParam, lParam);
}
catch (...)
{
    kExceptionGuard.report_exception("key hook", std::current_exception());
    return ::CallNextHookEx(s_key_hook.get(), nCode, wParam, lParam);   // the key goes on to Notepad++
}

void PluginImpl::onPluginModuleAttach(HINSTANCE hInstDLL)
{
    _hInstDLL = hInstDLL;
}

void PluginImpl::onPluginModuleDetach()
{ }

void PluginImpl::pluginInit()
{
    NPPDOOM_LOG_DEBUG("{} ENTER", __func__);

    _registerPluginCommand(0, L"Run DOOM", &GuardedCommand<COMMAND_StartDOOM>, false, nullptr);
    _registerPluginCommand(1, L"Open IWAD Folder...", &GuardedCommand<COMMAND_OpenIWADFolder>, false, nullptr);
    _registerMenuSeparator(2);
    _registerPluginCommand(3, L"About...", &GuardedCommand<COMMAND_About>, false, nullptr);

    // After the menu, which stays even without the hook. (DOOM then gets no keys)
    s_key_hook.reset(::SetWindowsHookExW(WH_KEYBOARD, _KeyHookProc, _hInstDLL, ::GetCurrentThreadId()));
    if (!s_key_hook) {
        NPPDOOM_LOG_WARN("SetWindowsHookExW failed (last err = {})", ::GetLastError());
    }
}

void PluginImpl::pluginCleanUp()
{
    NPPDOOM_LOG_DEBUG("{} ENTER", __func__);

    s_key_hook.reset();
    if (s_render_ctx && s_render_ctx->ticking) {
        s_render_ctx->stop_requested = true;
        return; // skips the reset, which unloads the engine module
    }
    s_render_ctx.reset();
}

LRESULT PluginImpl::processNppMessage(UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    static_cast<void>(uMsg);
    static_cast<void>(wParam);
    static_cast<void>(lParam);
    return TRUE;
}

void PluginImpl::processNppNotification(const SCNotification& notify)
{
    switch (notify.nmhdr.code) {
    case NPPN_BUFFERACTIVATED: 
    {
        // https://npp-user-manual.org/docs/plugin-communication/#1010-nppn-bufferactivated
        // nmhdr.hwndFrom:   hwndNpp
        // nmhdr.idFrom:     BufferID
        
        const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        NPPDOOM_LOG_DEBUG("\tNPPN_BUFFERACTIVATED (BufferID {:X}, NppHwnd {})"
            , curr_scintilla_buffer_id
            , static_cast<const void*>(npp_hwnd)
        );

        if (s_render_ctx)
        {
            const bool was_paused = s_render_ctx->paused;
            const bool now_paused = (curr_scintilla_buffer_id != s_render_ctx->active_scintilla_buffer_id);

            if (was_paused != now_paused)
            {
                NPPDOOM_LOG_DEBUG("----- {} DOOM!!", now_paused ? "PAUSE" : "RESUME");
                s_render_ctx->paused = now_paused;

                if (s_render_ctx->applied_mode == RenderMode::SurfaceDebug) {
                    if (now_paused) {
                        s_render_ctx->RestoreViewSettings();
                    } else {
                        s_render_ctx->ApplyBlockViewSettings();
                    }
                } else if (!now_paused) {
                    s_render_ctx->ApplyModeSetup();
                }

                if (now_paused) {
                    s_render_ctx->ReleaseHeldKeys();
                    s_render_ctx->RestoreDoomViewSettings();
                } else {
                    s_render_ctx->ApplyDoomViewSettings();
                    s_render_ctx->stats = {};
                    s_render_ctx->render_stats.clear();     // numbers from before the pause
                    s_render_ctx->last_frame_tp.reset();    // so the pause doesn't count as a frame interval
                    s_render_ctx->ShowStatus();             // Notepad++ rewrote the field on the buffer switch
                }
            }
        }

        break;
    }
    case NPPN_FILECLOSED: 
    {
        // https://npp-user-manual.org/docs/plugin-communication/#1005-nppn-fileclosed
        // nmhdr.hwndFrom:   hwndNpp
        // nmhdr.idFrom:     BufferID

        const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        NPPDOOM_LOG_DEBUG("\tNPPN_FILECLOSED (BufferID {:X}, NppHwnd {})"
            , curr_scintilla_buffer_id
            , static_cast<const void*>(npp_hwnd)
        );

        if (s_render_ctx && curr_scintilla_buffer_id == s_render_ctx->active_scintilla_buffer_id) {
            
            PluginImpl::COMMAND_StopDOOM();
        }

        break;
    }
    case NPPN_LANGCHANGED:
    case NPPN_WORDSTYLESUPDATED:
    case NPPN_DARKMODECHANGED:
    {
        // A paused DOOM sets the view up again on resume anyway.
        if (s_render_ctx && !s_render_ctx->paused) {
            s_render_ctx->ReapplyAfterRestyle();
            s_render_ctx->ShowStatus();     // a language change writes the language name over it
        }
        break;
    }
    case SCN_CHARADDED:
    {
        NPPDOOM_LOG_TRACE("SCN_CHARADDED: ch 0x{:X}", notify.ch);
        break;
    }
    case SCN_KEY:
    {
        NPPDOOM_LOG_TRACE("SCN_KEY: ch 0x{:X}", notify.ch);
        break;
    }
    default: break;
    }
}

static std::filesystem::path PluginConfigFolder()
{
    return npp_utils::get_plugins_config_dir(PluginImpl::instance().getNppData()._nppHandle) / "NppDOOM";
}

void PluginImpl::COMMAND_OpenIWADFolder()
{
    const HWND npp = PluginImpl::instance().getNppData()._nppHandle;
    const std::filesystem::path folder = PluginConfigFolder();
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    // NOTE: `ShellExecuteW` returns a value above 32 on success, not a module handle.
    if (ec || reinterpret_cast<INT_PTR>(::ShellExecuteW(npp, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        NPPDOOM_LOG_WARN(L"couldn't open {}", folder.native());
        ::MessageBoxW(npp, (L"NppDOOM couldn't open " + folder.wstring()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
    }
}

void PluginImpl::COMMAND_StartDOOM()
{
    if (s_render_ctx) { return; }

    NPPDOOM_LOG_INFO("----- START DOOM!!");

    const auto& nppData = PluginImpl::instance().getNppData();

    ::SendMessageW(nppData._nppHandle, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

    // https://npp-user-manual.org/docs/plugin-communication/#2084-nppm-getcurrentbufferid
    const uintptr_t currScintillaBufferID = static_cast<uintptr_t>(::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTBUFFERID, 0, 0));


    // Renames the tab, which works only for untitled buffers.
    // (`NPPM_SETUNTITLEDNAME` needs Notepad++ 8.6.8 or later)
    if (!::SendMessageW(nppData._nppHandle, NPPM_SETUNTITLEDNAME, (WPARAM)currScintillaBufferID, (LPARAM)L"NppDOOM")) {
        NPPDOOM_LOG_DEBUG("NPPM_SETUNTITLEDNAME failed, tab keeps its default name");
    }

    const std::optional<HWND> currScintilla = npp_utils::get_current_scintilla_hwnd(nppData);
    if (!currScintilla) {
        NPPDOOM_LOG_WARN("NPPM_GETCURRENTSCINTILLA failed");
        return;
    }
    const HWND currScintillaHwnd = *currScintilla;

    s_render_ctx = std::make_unique<RenderContext>();
    s_render_ctx->active_scintilla_buffer_id = currScintillaBufferID;

    s_render_ctx->editor.attach(currScintillaHwnd);
    // Undo collection stays off for the DOOM buffer, or every frame's text replacement would pile up for good.
    s_render_ctx->editor.set_undo_collection(false);
    s_render_ctx->editor.empty_undo_buffer();
    s_render_ctx->doom_document = s_render_ctx->editor.get_doc_pointer();

    // Frames are written with `replace_target_minimal`, from Scintilla 5.3.2 as shipped since Notepad++ 8.4.8.
    // NOTE: Checked with a one-space write into the new document.
    s_render_ctx->editor.target_whole_document();
    if (s_render_ctx->editor.replace_target_minimal(" ") != 1) {
        NPPDOOM_LOG_WARN("SCI_REPLACETARGETMINIMAL unsupported, Notepad++ too old");
        ::MessageBoxW(nppData._nppHandle, L"NppDOOM needs Notepad++ 8.4.8 or later.", kPluginName.data(), MB_OK | MB_ICONWARNING);
        PluginImpl::COMMAND_StopDOOM();
        return;
    }

    s_render_ctx->EnsureGrid(); // fits the grid to the view and writes a blank frame
    s_render_ctx->ApplyDoomViewSettings();

    NPPDOOM_LOG_DEBUG("ScintillaBuffID {:X}, ScintillaHwnd {}"
        , s_render_ctx->active_scintilla_buffer_id
        , static_cast<const void*>(s_render_ctx->editor.get_hwnd())
    );

    {
        auto& ctx = *s_render_ctx;
        const IWADSearchFolders iwad_folders{ PluginConfigFolder(), ctx.resource_dir_path };
        const std::filesystem::path engine_folder = iwad_folders.config / "mjdoom";
        // The engine makes only the last folder of its path. (failing here only loses settings and saves)
        if (std::error_code ec; !std::filesystem::create_directories(engine_folder, ec) && ec) {
            NPPDOOM_LOG_WARN(L"couldn't make {}", engine_folder.native());
        }
        // Caught here for a clearer message than the menu command guard's. (a path that isn't valid UTF-16, or no memory for the built-in IWAD)
        std::u8string config_dir;
        try {
            ctx.iwad = FindIWAD(iwad_folders);
            config_dir = engine_folder.u8string();
        }
        catch (const std::exception& e) {
            NPPDOOM_LOG_WARN("IWAD or config folder setup failed: {}", e.what());
            ::MessageBoxW(nppData._nppHandle, L"NppDOOM couldn't prepare its IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
        if (!ctx.iwad) {
            ::MessageBoxW(nppData._nppHandle, L"NppDOOM couldn't unpack its built-in IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
        NPPDOOM_LOG_INFO(L"IWAD = {}", ctx.iwad->Name());

        mj_host_t host{};
        host.user = &ctx;
        host.present = &DoomEngine::Present;
        host.on_exit = &DoomEngine::OnExit;
        host.log = &DoomEngine::OnLog;
        mj_options_t options{};
        ctx.iwad->Fill(options);
        options.config_dir = config_dir.c_str();
        options.enable_gbuffer = 1;

        if (!ctx.fnCreate || !ctx.fnCreate(&host, &options)) {
            NPPDOOM_LOG_WARN("MJ_Create failed");
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
    }

    s_render_ctx->paused = false;
    s_render_ctx->ShowStatus();

    ::SetTimer(nppData._nppHandle,
        reinterpret_cast<UINT_PTR>(&PluginImpl::instance()),
        static_cast<UINT>(kFrameInterval.count()),
        +[](HWND, UINT, UINT_PTR, DWORD) noexcept -> void
        {
            kExceptionGuard.invoke("frame timer", [] {
                // A plugin pumping messages inside a frame's notifications would otherwise run the engine again from here.
                if (!s_render_ctx || s_render_ctx->ticking) { return; }
                // A stop an exception guard asked for, even while paused.
                if (s_render_ctx->stop_requested) {
                    PluginImpl::COMMAND_StopDOOM();
                    return;
                }
                if (s_render_ctx->paused) { return; }
                // Held keys go up as soon as DOOM stops taking keys. (their repeats mustn't reach a menu or another window)
                if (!DoomTakesKeys()) {
                    s_render_ctx->ReleaseHeldKeys();
                }
                // Nothing throws out of the tick. (the engine callbacks have their own exception guards)
                s_render_ctx->ticking = true;
                const bool running = s_render_ctx->fnTick() != 0;
                s_render_ctx->ticking = false;
                if (!running || s_render_ctx->stop_requested) {
                    // The engine stopped for good (see `DoomEngine::OnExit`), or a stop came during the tick.
                    // The next Run DOOM loads a fresh DLL.
                    PluginImpl::COMMAND_StopDOOM();
                }
            });
        });
}

void PluginImpl::COMMAND_StopDOOM()
{
    if (!s_render_ctx) { return; }
    // Inside `MJ_Tick` the timer stops DOOM once the tick returns. (the engine module is still on the stack)
    if (s_render_ctx->ticking) {
        s_render_ctx->stop_requested = true;
        return;
    }
    NPPDOOM_LOG_INFO("----- STOP DOOM!!");
    auto& pluginInst = PluginImpl::instance();
    s_render_ctx->paused = true;
    ::KillTimer(pluginInst.getNppData()._nppHandle, reinterpret_cast<UINT_PTR>(&pluginInst));
    // A restore step that fails shows up as the stop's error, and the engine module still goes.
    kExceptionGuard.invoke("stop", [] {
        s_render_ctx->ReleaseHeldKeys();
        s_render_ctx->RestoreViewSettings();
        s_render_ctx->RestoreDoomViewSettings();
        s_render_ctx->ReleaseFrameDocument();
        s_render_ctx->RestoreStatusBar();
    });
    const std::optional<std::wstring> engine_error = std::move(s_render_ctx->engine_error);
    s_render_ctx.reset();
    // Shown only after the teardown, as the message box pumps messages that would otherwise find DOOM half stopped.
    if (engine_error) {
        ::MessageBoxW(pluginInst.getNppData()._nppHandle, (L"DOOM stopped with an error.\n\n" + *engine_error).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
    }
}

void PluginImpl::COMMAND_PauseDOOM()
{
    s_render_ctx->paused = true;
}

void PluginImpl::COMMAND_ResumeDOOM()
{
    s_render_ctx->paused = false;
}

void PluginImpl::COMMAND_About()
{
    NPPDOOM_LOG_DEBUG("{} ENTER", __func__);
    ::MessageBoxW(
        NULL,
        L"NppDOOM " NPPDOOM_VERSION_WSTRING L"\nBuild: " __DATE__ L", " __TIME__,
        kPluginName.data(),
        MB_OK
    );
}

void PluginImpl::OnCaughtException(const std::string_view where, const std::string_view what) noexcept
{
    try { NPPDOOM_LOG_ERROR("exception in {}: {}", where, what); } catch (...) {}
    if (s_render_ctx) { s_render_ctx->stop_requested = true; }
    try {
        std::wstring reason = std::format(L"Plugin error in {}: {}", utils::string::ansi_to_wide(where), utils::string::ansi_to_wide(what));
        if (!s_render_ctx) { s_unreported_error = std::move(reason); }
        else if (!s_render_ctx->engine_error) { s_render_ctx->engine_error = std::move(reason); }
    }
    catch (...) {}
}
