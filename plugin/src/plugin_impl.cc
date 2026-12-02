#include "plugin_impl.hh"
#include "npp/menuCmdID.h"
#include "utils.hh"

#include <atomic>
#include <array>
#include <bit>
#include <chrono>
#include <thread>
#include <random>
#include <limits>
#include <algorithm>
#include <filesystem>
#include <optional>
#include <vector>
#include <cmath>
#include <numbers>
#include <Windows.h>
#include <shellapi.h>

#include "mjdoom/mjdoom.h"
#include "ascii_raster.hh"
#include "iwad_source.hh"
#include "nppdoom_version.h"

#define UM_STOPDOOM (WM_APP + 0x9000)

class DoomEngine;

namespace 
{
    // DOOM draws a 320x200 image meant for a 4:3 screen, so the text grid is fitted to that ratio.
    constexpr double kTargetAspect{ 4.0 / 3.0 };
    constexpr int kMinGridCols{ 16 }, kMinGridRows{ 8 };
    constexpr int kMaxGridCols{ MJ_FRAME_WIDTH }, kMaxGridRows{ MJ_FRAME_HEIGHT }; // NOTE: more cells than frame pixels add cost, not detail

    enum class RenderMode
    {
        Mono,           // the frame as text in the editor text colour, glyphs picked from the engine G-buffer
        Highlight,      // `Mono` text coloured by look, with hues only on entities, the held weapon and the exit. (few style runs)
        TrueColor,      // `Mono` text on black, each glyph inked with the picture colour under it, lit level cells textured
        Backdrop,       // `TrueColor` text without the texture detail, over dark boxes of the picture colour behind the level
        SurfaceDebug,   // space cells coloured from the G-buffer (the level as a view-space normal map, the rest by look), 2D parts in their picture colour
    };

    // Block modes paint space cells with value-coloured box indicators instead of drawing text. (the surface debug view)
    constexpr bool IsBlockMode(const RenderMode mode) { return mode == RenderMode::SurfaceDebug; }

    // Styled modes colour their text through Scintilla styles, which split text segments and so cost a draw call per run.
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

    // Highlight mode styles, one per `ascii_raster::Look`.
    // Plain text documents only use style 0, so these numbers are free.
    constexpr int kLookStyleBase{ 1 };

    // True colour styles, one per `ascii_raster::CubeColor` index, after Scintilla's predefined styles.
    // NOTE: `SCI_SETSTYLINGEX` takes `char` bytes but reads them unsigned, so styles above 127 work.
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
    constexpr std::chrono::milliseconds kStatsInterval{ 1000 };   // how often render stats reach the log and the status bar

    // Text conversion tuning
    constexpr double kGamma{ 0.6 };             // global contrast curve, lifts DOOM's dark scenes
    constexpr float kTextureMix{ 0.3f };        // share of texture brightness in wall and flat tones

    int s_block_indicator{ -1 };
    bool s_ticking{ false };    // the engine timer is inside `MJ_Tick`
    bool s_stop_requested{ false };                 // stop asked for while ticking, done once the tick returns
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
        // NOTE: Scintilla colours are 0xBBGGRR, and an indicator value of 0 means no indicator, so `SC_INDICVALUEBIT` keeps black visible.
        return SC_INDICVALUEBIT | q(r) | (q(g) << 8) | (q(b) << 16);
    }

    using Clock = std::chrono::steady_clock;
    using Millis = std::chrono::duration<double, std::milli>;

    struct FrameStats final
    {
        int frames{ 0 }, intervals{ 0 };
        Millis convert_dur{}, sci_dur{}, paint_dur{}, interval_dur{};
        long long sci_calls{ 0 }, runs{ 0 };
    };

    // What the text grid is fitted to, so a change in any of these re-evaluates the grid.
    struct GridKey final
    {
        sptr_t zoom{ 0 };
        sptr_t text_w{ 0 }, text_h{ 0 };            // width of 10 cells and the line height, so font changes count too
        sptr_t padding{ 0 };                        // text area padding left and right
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

        std::atomic_bool flag_update_frame{ false };

        uintptr_t active_scintilla_buffer_id{ 0 };
        HWND active_scintilla_hwnd{ nullptr };

        std::filesystem::path plugin_image_path;
        std::filesystem::path resource_dir_path;
        std::optional<SelectedIWADSource> iwad;         // declared ahead of `hDoomMod`, so the engine module is unloaded first
        utils::unique_module hDoomMod;
        mj_create_fn fnCreate{ nullptr };
        mj_tick_fn fnTick{ nullptr };
        mj_post_key_fn fnPostKey{ nullptr };
        std::optional<std::wstring> engine_error;       // why the engine stopped with an error, from `on_exit`

        RenderMode render_mode{ RenderMode::Mono };          // mode the view is set up for, plain text until the first frame
        RenderMode chosen_mode{ kDefaultRenderMode };        // mode picked with the keys, set up by the next frame
        RenderMode mode_before_debug{ kDefaultRenderMode };  // mode to return to when the surface debug view closes
        bool block_view_applied{ false };
        bool doom_view_applied{ false };
        bool saved_caret_line_set{ false };
        SciFnDirect sci_fn{ nullptr };
        sptr_t sci_ptr{ 0 };
        sptr_t saved_layout_cache{ 0 };
        sptr_t saved_indentation_guides{ 0 };
        sptr_t saved_view_ws{ 0 }, saved_view_eol{ 0 }, saved_edge_mode{ 0 };
        sptr_t saved_caret_line_back{ 0 };
        sptr_t doom_document{ 0 };                      // `SCI_GETDOCPOINTER` of the DOOM buffer
        FrameStats stats;
        std::optional<Clock::time_point> last_frame_tp; // start of the previous frame
        std::wstring render_stats;                      // latest stats line for the status bar
        std::array<int, 256> held_keys{};               // engine key DOOM holds down per virtual key, 0 when up

        int& HeldKey(const DWORD vk) { return held_keys[vk & 0xFF]; }

        // Posts a key to the engine and remembers which keys it holds down.
        // An engine key two virtual keys send (W and Up) goes up only when neither holds it.
        void PostKey(const DWORD vk, const int key, const int ch, const bool pressed)
        {
            HeldKey(vk) = pressed ? key : 0;
            if (!pressed && std::find(held_keys.begin(), held_keys.end(), key) != held_keys.end()) { return; }
            fnPostKey(pressed ? 1 : 0, key, ch);
        }

        // Lets go of every key DOOM holds when it stops getting keys.
        // The keys are still down, so their repeats and release are swallowed instead of reaching the new focus.
        void ReleaseHeldKeys()
        {
            for (size_t vk = 0; vk < held_keys.size(); ++vk) {
                if (held_keys[vk]) {
                    fnPostKey(0, held_keys[vk], 0);
                    held_keys[vk] = 0;
                    s_swallowed_keys[vk] = true;
                }
            }
        }

        // Direct call into the Scintilla view, skipping the window message dispatch.
        sptr_t Sci(const unsigned int msg, const uptr_t wParam = 0, const sptr_t lParam = 0) const
        {
            return sci_fn(sci_ptr, msg, wParam, lParam);
        }

        void FillTextCells(const char ch)
        {
            for (int y = 0; y < rows; ++y) {
                std::fill_n(&text_frame_buffer[static_cast<size_t>(y) * stride], cols, ch);
            }
        }

        // Frame bytes the document holds, without the last line end. (a document of `rows` lines)
        size_t DocumentLength() const { return text_frame_buffer.empty() ? 0 : text_frame_buffer.size() - 1; }

        // Replaces the whole document with `text_frame_buffer` and drops every colour cell.
        void ReplaceWholeDocument()
        {
            Sci(SCI_SETTARGETRANGE, 0, Sci(SCI_GETLENGTH));
            Sci(SCI_REPLACETARGET, DocumentLength(), reinterpret_cast<sptr_t>(text_frame_buffer.data()));
            if (s_block_indicator >= 0) {
                Sci(SCI_SETINDICATORCURRENT, static_cast<uptr_t>(s_block_indicator));
                Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
            }
            std::fill(prev_cell_values.begin(), prev_cell_values.end(), 0);
            Sci(SCI_SETFIRSTVISIBLELINE, 0);
            Sci(SCI_SETXOFFSET, 0);
        }

        // Fits a 4:3 grid into the visible area at the current zoom, so zooming the editor trades glyph size for detail.
        // Recomputed only when the `GridKey` changes, so it is cheap to call every frame.
        void EnsureGrid()
        {
            const COLORREF back = static_cast<COLORREF>(Sci(SCI_STYLEGETBACK, STYLE_DEFAULT));
            dark_background = (GetRValue(back) * 299 + GetGValue(back) * 587 + GetBValue(back) * 114) < 128 * 1000;

            GridKey key;
            key.zoom = Sci(SCI_GETZOOM);
            key.text_w = Sci(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<sptr_t>("0000000000"));
            key.text_h = Sci(SCI_TEXTHEIGHT, 0);
            key.padding = Sci(SCI_GETMARGINLEFT) + Sci(SCI_GETMARGINRIGHT);
            RECT rc{};
            ::GetClientRect(active_scintilla_hwnd, &rc);
            key.client_w = rc.right - rc.left;
            key.client_h = rc.bottom - rc.top;
            if (key == grid_key && !text_frame_buffer.empty()) { return; }
            grid_key = key;

            // Cell size at the current zoom, measured over 10 chars to keep the fractional part of the width.
            const double cell_w = static_cast<double>(key.text_w) / 10.0;
            const double cell_h = static_cast<double>(key.text_h);
            if (cell_w <= 0.0 || cell_h <= 0.0) { return; }

            sptr_t margins_w = Sci(SCI_GETMARGINLEFT) + Sci(SCI_GETMARGINRIGHT);
            for (int i = 0, n = static_cast<int>(Sci(SCI_GETMARGINS)); i < n; ++i) {
                margins_w += Sci(SCI_GETMARGINWIDTHN, static_cast<uptr_t>(i));
            }
            // Leaves one column spare, since the line number margin can grow by a digit once the grid is written.
            const int avail_cols = static_cast<int>(static_cast<double>(key.client_w - margins_w) / cell_w) - 1;
            const int avail_rows = static_cast<int>(Sci(SCI_LINESONSCREEN));

            int new_cols = avail_cols, new_rows = avail_rows;
            if (avail_cols * cell_w > avail_rows * cell_h * kTargetAspect) {
                new_cols = static_cast<int>(avail_rows * cell_h * kTargetAspect / cell_w);    // height bound
            }
            else {
                new_rows = static_cast<int>(avail_cols * cell_w / kTargetAspect / cell_h);    // width bound
            }
            // The caps scale the grid down as a whole, so it keeps its 4:3 shape.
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

            LOG_DEBUG("text grid {} x {} (cell {:.2f} x {:.0f} px, zoom {}, view {} x {}, dark {:d})"
                , cols, rows, cell_w, cell_h, key.zoom, key.client_w, key.client_h, dark_background);
        }

        // Sets the view up for block modes while DOOM is on screen.
        // (`RestoreViewSettings` puts the layout cache back; the indicator is ours, so its style stays)
        void ApplyBlockViewSettings()
        {
            if (block_view_applied) { return; }
            saved_layout_cache = Sci(SCI_GETLAYOUTCACHE);

            // NOTE: Hiding the text style to skip drawing spaces doesn't work,
            // since hidden text gets zero width and the indicator boxes vanish with it.
            if (saved_layout_cache < SC_CACHE_PAGE) {
                Sci(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);         // text never changes, keep line layouts
            }
            Sci(SCI_INDICSETSTYLE, static_cast<uptr_t>(s_block_indicator), INDIC_FULLBOX);
            Sci(SCI_INDICSETFLAGS, static_cast<uptr_t>(s_block_indicator), SC_INDICFLAG_VALUEFORE);
            Sci(SCI_INDICSETALPHA, static_cast<uptr_t>(s_block_indicator), SC_ALPHA_OPAQUE);
            Sci(SCI_INDICSETOUTLINEALPHA, static_cast<uptr_t>(s_block_indicator), SC_ALPHA_OPAQUE);
            Sci(SCI_INDICSETUNDER, static_cast<uptr_t>(s_block_indicator), FALSE);
            block_view_applied = true;
            LOG_DEBUG("block view settings applied (indicator {}, layout cache {} -> {})",
                s_block_indicator, saved_layout_cache, Sci(SCI_GETLAYOUTCACHE));
        }

        void RestoreViewSettings()
        {
            if (!block_view_applied) { return; }
            Sci(SCI_SETLAYOUTCACHE, static_cast<uptr_t>(saved_layout_cache));
            block_view_applied = false;
            LOG_DEBUG("block view settings restored");
        }

        // Colours are blended from the editor background.
        void ApplyHighlightStyles()
        {
            std::array<char, 256> font{};
            Sci(SCI_STYLEGETFONT, STYLE_DEFAULT, reinterpret_cast<sptr_t>(font.data()));
            const sptr_t size = Sci(SCI_STYLEGETSIZEFRACTIONAL, STYLE_DEFAULT);
            const sptr_t back = Sci(SCI_STYLEGETBACK, STYLE_DEFAULT);
            const sptr_t plain = Sci(SCI_STYLEGETFORE, STYLE_DEFAULT);
            const auto define = [&](const int style, const COLORREF fore) {
                Sci(SCI_STYLESETFONT, static_cast<uptr_t>(style), reinterpret_cast<sptr_t>(font.data()));
                Sci(SCI_STYLESETSIZEFRACTIONAL, static_cast<uptr_t>(style), size);
                Sci(SCI_STYLESETBACK, static_cast<uptr_t>(style), back);
                Sci(SCI_STYLESETFORE, static_cast<uptr_t>(style), static_cast<sptr_t>(fore));
            };
            const COLORREF back_rgb = static_cast<COLORREF>(back), plain_rgb = static_cast<COLORREF>(plain);
            // From the background toward the look's colour, so a stronger tone stands out more on light and dark themes alike.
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

        // Black like a terminal in any theme, with the line ends filled so whole rows stay black.
        void ApplyTrueColorStyles()
        {
            std::array<char, 256> font{};
            Sci(SCI_STYLEGETFONT, STYLE_DEFAULT, reinterpret_cast<sptr_t>(font.data()));
            const sptr_t size = Sci(SCI_STYLEGETSIZEFRACTIONAL, STYLE_DEFAULT);
            constexpr int levels = ascii_raster::kCubeLevels;
            for (int r = 0; r < levels; ++r) {
                for (int g = 0; g < levels; ++g) {
                    for (int b = 0; b < levels; ++b) {
                        const int style = kTrueStyleBase + ascii_raster::CubeColor{ r, g, b }.Index();
                        const auto channel = [](const int level) { return static_cast<BYTE>(level * 255 / (levels - 1)); };
                        Sci(SCI_STYLESETFONT, static_cast<uptr_t>(style), reinterpret_cast<sptr_t>(font.data()));
                        Sci(SCI_STYLESETSIZEFRACTIONAL, static_cast<uptr_t>(style), size);
                        Sci(SCI_STYLESETBACK, static_cast<uptr_t>(style), static_cast<sptr_t>(RGB(0, 0, 0)));
                        Sci(SCI_STYLESETFORE, static_cast<uptr_t>(style), static_cast<sptr_t>(RGB(channel(r), channel(g), channel(b))));
                        Sci(SCI_STYLESETEOLFILLED, static_cast<uptr_t>(style), TRUE);
                    }
                }
            }
        }

        // Turns off editor decorations that would draw over the frame, only while DOOM is on screen. (view settings, shared with other documents)
        // These are indentation guides, whitespace and line end marks, the long line edge and the current line highlight.
        void ApplyDoomViewSettings()
        {
            if (doom_view_applied) { return; }
            saved_view_ws = Sci(SCI_GETVIEWWS);
            saved_view_eol = Sci(SCI_GETVIEWEOL);
            saved_edge_mode = Sci(SCI_GETEDGEMODE);
            Sci(SCI_SETVIEWWS, SCWS_INVISIBLE);
            Sci(SCI_SETVIEWEOL, FALSE);
            Sci(SCI_SETEDGEMODE, EDGE_NONE);
            HideRestyledDecorations(true);
            doom_view_applied = true;
        }

        // Hides the decorations Notepad++ sets again on restyles, keeping their values for the restore.
        // Unless `take_all`, a decoration that is already hidden keeps its saved value.
        // NOTE: The current line highlight wins over style backgrounds, so it would lay a band over the black of the true colour modes.
        void HideRestyledDecorations(const bool take_all)
        {
            const sptr_t guides = Sci(SCI_GETINDENTATIONGUIDES);
            if (take_all || guides != SC_IV_NONE) {
                saved_indentation_guides = guides;
                Sci(SCI_SETINDENTATIONGUIDES, SC_IV_NONE);
            }
            // NOTE: The highlight shows exactly when its element colour is set, so restoring it needs the colour itself.
            const bool caret_line_set = Sci(SCI_GETELEMENTISSET, SC_ELEMENT_CARET_LINE_BACK) != 0;
            if (take_all || caret_line_set) {
                saved_caret_line_set = caret_line_set;
                saved_caret_line_back = Sci(SCI_GETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK);
                Sci(SCI_RESETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK);
            }
        }

        // NOTE: Notepad++ sets the next document up before `NPPN_BUFFERACTIVATED` reaches plugins, so values it has set again stay.
        void RestoreDoomViewSettings()
        {
            if (!doom_view_applied) { return; }
            if (Sci(SCI_GETINDENTATIONGUIDES) == SC_IV_NONE) {
                Sci(SCI_SETINDENTATIONGUIDES, static_cast<uptr_t>(saved_indentation_guides));
            }
            if (saved_caret_line_set && !Sci(SCI_GETELEMENTISSET, SC_ELEMENT_CARET_LINE_BACK)) {
                Sci(SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, saved_caret_line_back);
            }
            if (Sci(SCI_GETVIEWWS) == SCWS_INVISIBLE) { Sci(SCI_SETVIEWWS, static_cast<uptr_t>(saved_view_ws)); }
            if (!Sci(SCI_GETVIEWEOL)) { Sci(SCI_SETVIEWEOL, static_cast<uptr_t>(saved_view_eol)); }
            if (Sci(SCI_GETEDGEMODE) == EDGE_NONE) { Sci(SCI_SETEDGEMODE, static_cast<uptr_t>(saved_edge_mode)); }
            doom_view_applied = false;
        }

        // The block indicator as an opaque box under the text, for the backdrop mode.
        void ApplyBackdropSettings()
        {
            Sci(SCI_INDICSETSTYLE, static_cast<uptr_t>(s_block_indicator), INDIC_FULLBOX);
            Sci(SCI_INDICSETFLAGS, static_cast<uptr_t>(s_block_indicator), SC_INDICFLAG_VALUEFORE);
            Sci(SCI_INDICSETALPHA, static_cast<uptr_t>(s_block_indicator), SC_ALPHA_OPAQUE);
            Sci(SCI_INDICSETOUTLINEALPHA, static_cast<uptr_t>(s_block_indicator), SC_ALPHA_OPAQUE);
            Sci(SCI_INDICSETUNDER, static_cast<uptr_t>(s_block_indicator), TRUE);
        }

        // Styles and indicator settings of the current mode.
        // NOTE: They belong to the view, and Notepad++ clears all styles (`SCI_STYLECLEARALL`) on buffer activation and on restyles.
        void ApplyModeSetup()
        {
            if (render_mode == RenderMode::Highlight) {
                ApplyHighlightStyles();
            }
            else if (IsTrueColorMode(render_mode)) {
                ApplyTrueColorStyles();
            }
            if (render_mode == RenderMode::Backdrop) {
                ApplyBackdropSettings();
            }
        }

        // Sets the view up again after Notepad++ restyles it.
        // NOTE: A dark mode change sends two restyle notifications, so only what Notepad++ has really set again is taken over.
        void ReapplyAfterRestyle()
        {
            HideRestyledDecorations(false);
            ApplyModeSetup();
        }

        // Hands the DOOM document back as plain editable text once DOOM stops, if it is still in the view.
        // With undo collection on again, text typed into it later marks it modified, so closing it asks first.
        void ReleaseFrameDocument()
        {
            if (Sci(SCI_GETDOCPOINTER) != doom_document) { return; }
            Sci(SCI_SETREADONLY, FALSE);
            Sci(SCI_SETUNDOCOLLECTION, TRUE);
            Sci(SCI_EMPTYUNDOBUFFER);
            ClearStyles();
            if (s_block_indicator >= 0) {
                Sci(SCI_SETINDICATORCURRENT, static_cast<uptr_t>(s_block_indicator));
                Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
            }
        }

        // Back to style 0 everywhere, when leaving a styled mode.
        void ClearStyles()
        {
            style_bytes.assign(static_cast<size_t>(Sci(SCI_GETLENGTH)), 0);
            Sci(SCI_STARTSTYLING, 0, 0);
            Sci(SCI_SETSTYLINGEX, style_bytes.size(), reinterpret_cast<sptr_t>(style_bytes.data()));
        }

        void SwitchRenderMode(const RenderMode mode)
        {
            if (mode == render_mode) { return; }
            const RenderMode old_mode = render_mode;
            render_mode = mode;

            if (IsStyledMode(old_mode)) {
                ClearStyles();
            }
            if (old_mode == RenderMode::Backdrop) {
                Sci(SCI_SETINDICATORCURRENT, static_cast<uptr_t>(s_block_indicator));
                Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
            }
            if (IsBlockMode(mode) && !IsBlockMode(old_mode)) {
                FillTextCells(' ');
                ReplaceWholeDocument();
                ApplyBlockViewSettings();
            }
            else if (IsBlockMode(mode)) {
                std::fill(prev_cell_values.begin(), prev_cell_values.end(), 0);   // repaint every cell
            }
            else if (IsBlockMode(old_mode)) {
                Sci(SCI_SETINDICATORCURRENT, static_cast<uptr_t>(s_block_indicator));
                Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
                RestoreViewSettings();
            }
            ApplyModeSetup();
            stats = {};
            LOG_DEBUG("----- RENDER MODE: {}", RenderModeName(mode));
        }

        // Takes effect on the next frame, which switches the view over inside its redraw lock.
        void PickRenderMode(const RenderMode mode)
        {
            chosen_mode = mode;
        }

        // The debug view counts as the mode it was opened from.
        void StepRenderMode(const int step)
        {
            constexpr std::array kCycle{ RenderMode::Mono, RenderMode::Highlight, RenderMode::TrueColor, RenderMode::Backdrop };
            constexpr int count = static_cast<int>(kCycle.size());
            const RenderMode base = (chosen_mode == RenderMode::SurfaceDebug) ? mode_before_debug : chosen_mode;
            const int at = static_cast<int>(std::find(kCycle.begin(), kCycle.end(), base) - kCycle.begin());
            PickRenderMode(kCycle[static_cast<size_t>(((at + step) % count + count) % count)]);
        }

        void ToggleSurfaceDebug()
        {
            if (chosen_mode == RenderMode::SurfaceDebug) {
                PickRenderMode(mode_before_debug);
            }
            else {
                mode_before_debug = chosen_mode;
                PickRenderMode(RenderMode::SurfaceDebug);
            }
        }

        // Shows the latest render stats in the status bar's language field.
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
            int lang = 0;
            ::SendMessageW(npp, NPPM_GETCURRENTLANGTYPE, 0, reinterpret_cast<LPARAM>(&lang));
            std::wstring desc(static_cast<size_t>(::SendMessageW(npp, NPPM_GETLANGUAGEDESC, static_cast<WPARAM>(lang), 0)), L'\0');
            ::SendMessageW(npp, NPPM_GETLANGUAGEDESC, static_cast<WPARAM>(lang), reinterpret_cast<LPARAM>(desc.data()));
            ::SendMessageW(npp, NPPM_SETSTATUSBAR, STATUSBAR_DOC_TYPE, reinterpret_cast<LPARAM>(desc.c_str()));
        }

        RenderContext()
        {
            plugin_image_path = utils::get_current_module_image_path();
            resource_dir_path = plugin_image_path.parent_path();
            LOG_DEBUG(L"plugin_image_path = {}", plugin_image_path.native());
            LOG_DEBUG(L"resource_dir_path = {}", resource_dir_path.native());

            hDoomMod = utils::load_library(resource_dir_path / "MJDOOM.dll");
            const auto getApiVersion = std::bit_cast<mj_get_api_version_fn>(::GetProcAddress(hDoomMod.get(), "MJ_GetApiVersion"));
            const int apiVersion = getApiVersion ? getApiVersion() : -1;
            if (apiVersion == MJ_API_VERSION) {
                fnCreate = std::bit_cast<mj_create_fn>(::GetProcAddress(hDoomMod.get(), "MJ_Create"));
                fnTick = std::bit_cast<mj_tick_fn>(::GetProcAddress(hDoomMod.get(), "MJ_Tick"));
                fnPostKey = std::bit_cast<mj_post_key_fn>(::GetProcAddress(hDoomMod.get(), "MJ_PostKey"));
            }
            LOG_DEBUG("hDoomMod = {}, MJDOOM API {} (expected {})", static_cast<const void*>(hDoomMod.get()), apiVersion, MJ_API_VERSION);
        }

        RenderContext(const RenderContext&) = delete;
        RenderContext& operator=(const RenderContext&) = delete;
    };

    HHOOK _hKeyHook{};
    std::unique_ptr<RenderContext> s_render_ctx;

    // Exception barrier handler: logs, then stops DOOM with the reason shown, as for an engine error.
    // The frame timer does the stop, so it never runs inside the code that failed.
    void OnCaughtException(const std::string_view where, const std::string_view what) noexcept
    {
        utils::log_caught_exception(where, what);
        if (!s_render_ctx) { return; }
        s_stop_requested = true;
        try {
            if (!s_render_ctx->engine_error) {
                s_render_ctx->engine_error = std::format(L"Plugin error in {}: {}", utils::string::ansi_to_wide(where), utils::string::ansi_to_wide(what));
            }
        }
        catch (...) {}
    }

    // Run DOOM can fail before its frame timer exists, so a menu command does a requested stop itself.
    template <void (*Command)()>
    void GuardedCommand() noexcept
    {
        utils::invoke_guarded("menu command", Command);
        if (s_stop_requested && !s_ticking) {
            s_stop_requested = false;
            utils::invoke_guarded("menu command", PluginImpl::COMMAND_StopDOOM);
        }
    }

} // namespace

// Hosts MJDOOM in Notepad++, drawing frames into the DOOM buffer and passing keys to the engine.
class DoomEngine final
{
public:
    // Drawing sits behind a barrier and the view is restored either way, so a failed frame leaves it neither frozen nor editable.
    static void Present(void* /*user*/, const mj_frame_t* frame_ptr) noexcept
    {
        const mj_frame_t& frame = *frame_ptr;
        auto& ctx = *s_render_ctx;
        if (ctx.Sci(SCI_GETDOCPOINTER) != ctx.doom_document) { return; }   // a view showing another document keeps it
        const Clock::time_point begin_tp = Clock::now();
        ::SendMessageW(ctx.active_scintilla_hwnd, WM_SETREDRAW, FALSE, 0);
        // NOTE: Only a zero event mask keeps the frame write silent.
        // A change is notified if any of its flags is in the mask, and plugins widen the mask. (e.g: ComparePlus adds `SC_PERFORMED_USER`, which every indicator fill carries)
        // Each notification reaches Notepad++ and every plugin. (about 10 ms a frame for the fills alone)
        const sptr_t org_event_mask = ctx.Sci(SCI_GETMODEVENTMASK);
        ctx.Sci(SCI_SETMODEVENTMASK, 0);
        // The document is read-only between frames, so keys, pastes and other plugins can't edit it.
        ctx.Sci(SCI_SETREADONLY, FALSE);
        Clock::time_point setup_tp = begin_tp, converted_tp = begin_tp;
        try {
            ctx.EnsureGrid();
            if (ctx.chosen_mode != ctx.render_mode) {
                ctx.SwitchRenderMode(ctx.chosen_mode);
            }
            setup_tp = Clock::now();
            converted_tp = IsBlockMode(ctx.render_mode)
                ? _drawColorCells(frame)
                : _drawText(frame);
            // NOTE: The view can still scroll, as "scroll beyond last line" lets it move past the frame's last row.
            if (ctx.Sci(SCI_GETFIRSTVISIBLELINE) != 0) {
                ctx.Sci(SCI_SETFIRSTVISIBLELINE, 0);
            }
        }
        catch (...) {
            utils::handle_caught_exception("frame drawing");
        }
        ctx.Sci(SCI_SETREADONLY, TRUE);
        ctx.Sci(SCI_SETMODEVENTMASK, static_cast<uptr_t>(org_event_mask));
        const Clock::time_point sci_tp = Clock::now();
        ::SendMessageW(ctx.active_scintilla_hwnd, WM_SETREDRAW, TRUE, 0);
        ::InvalidateRect(ctx.active_scintilla_hwnd, NULL, FALSE);
        ::UpdateWindow(ctx.active_scintilla_hwnd); // paint right away so its cost shows up in the stats
        utils::invoke_guarded("frame stats", [&] { _accumulateStats(begin_tp, setup_tp, converted_tp, sci_tp, Clock::now()); });
    }

    // Quit from the menu or a fatal error, called inside `MJ_Create` / `MJ_Tick`. (which then return 0)
    // An error waits in `engine_error` until `COMMAND_StopDOOM` can show it.
    static void OnExit(void* /*user*/, int code, const mj_u8char_t* message) noexcept
    {
        utils::invoke_guarded("engine exit", [&] {
            const std::wstring text = message ? utils::string::utf8_to_wide(message) : L"";
            LOG_DEBUG(L"----- ENGINE EXIT ({}) {}", code, text);
            if (code != 0) {
                s_render_ctx->engine_error = text;
            }
        });
    }

    static void OnLog(void* /*user*/, int level, const mj_u8char_t* line) noexcept
    {
        utils::invoke_guarded("engine log", [&] {
            const std::wstring text = utils::string::utf8_to_wide(line);
            if (level == MJ_LOG_ERROR) {
                LOG_WARN(L"[MJDOOM] {}", text);
            } else {
                LOG_INFO(L"[MJDOOM] {}", text);
            }
        });
    }

private:
    // Draws the frame in a text mode and returns when its own work ended and its Scintilla calls began.
    // Everything a mode computes from the frame runs before that point, so the stats keep the two apart.
    static Clock::time_point _drawText(const mj_frame_t& frame)
    {
        auto& ctx = *s_render_ctx;
        const RenderMode mode = ctx.render_mode;

        ascii_raster::ToGray(frame.rgb, frame.width, frame.height, ctx.gray_frame);
        const ascii_raster::TextGrid grid{ ctx.cols, ctx.rows, ctx.stride, ctx.text_frame_buffer.data() };
        ascii_raster::EngineOptions opt;
        opt.dark_background = ctx.dark_background || IsTrueColorMode(mode);   // true colour draws on black
        opt.texture_detail = mode == RenderMode::TrueColor;
        opt.tone = &ctx.gamma_lut;
        opt.texture_mix = kTextureMix;
        const bool needs_looks = mode == RenderMode::Highlight || mode == RenderMode::Backdrop;
        ascii_raster::FromGBuffer(ctx.gray_frame, ascii_raster::FrameGBuffer(frame), grid, opt, needs_looks ? &ctx.cell_looks : nullptr);
        if (mode == RenderMode::Highlight) {
            _buildHighlightStyles();
        }
        else if (IsTrueColorMode(mode)) {
            _buildTrueColorStyles(frame);
        }
        if (mode == RenderMode::Backdrop) {
            _buildBackdrop();
        }
        const Clock::time_point converted_tp = Clock::now();

        {
            // https://scintillakr.sourceforge.net/ScintillaDoc.html#SCI_REPLACETARGETMINIMAL
            // Scintilla text messages take bytes, so the frame buffer is `char`.
            // NOTE: The target is the whole document, not the frame size, as a stray edit may have changed its length.
            // (a target past the end makes Scintilla insert the frame without deleting anything)
            ctx.Sci(SCI_TARGETWHOLEDOCUMENT);
            ctx.Sci(SCI_REPLACETARGETMINIMAL, ctx.DocumentLength(), reinterpret_cast<sptr_t>(ctx.text_frame_buffer.data()));
            ctx.stats.sci_calls += 2;
        }
        if (IsStyledMode(mode)) {
            if (mode == RenderMode::Highlight && ctx.highlight_styles_dark != ctx.dark_background) {
                ctx.ApplyHighlightStyles();
            }
            // One call styles the whole document; draw cost scales with the number of style runs.
            ctx.Sci(SCI_STARTSTYLING, 0, 0);
            ctx.Sci(SCI_SETSTYLINGEX, ctx.DocumentLength(), reinterpret_cast<sptr_t>(ctx.style_bytes.data()));
            ctx.stats.sci_calls += 2;
        }
        if (mode == RenderMode::Backdrop) {
            _fillBackdrop();
        }
        return converted_tp;
    }

    // Style of every document byte from the look of its cell.
    static void _buildHighlightStyles()
    {
        auto& ctx = *s_render_ctx;
        ctx.style_bytes.assign(ctx.text_frame_buffer.size(), 0);   // '\n' keeps style 0
        for (int y = 0; y < ctx.rows; ++y) {
            char* row = &ctx.style_bytes[static_cast<size_t>(y) * ctx.stride];
            for (int x = 0; x < ctx.cols; ++x) {
                const int look = static_cast<int>(ctx.cell_looks[static_cast<size_t>(y) * ctx.cols + x]);
                row[x] = static_cast<char>(kLookStyleBase + look);
                if (x == 0 || row[x] != row[x - 1]) { ctx.stats.runs++; }
            }
        }
    }

    // Style of every document byte from the picture colour of its cell.
    static void _buildTrueColorStyles(const mj_frame_t& frame)
    {
        auto& ctx = *s_render_ctx;
        ctx.cell_pixels.resize(static_cast<size_t>(ctx.cols) * static_cast<size_t>(ctx.rows));
        ascii_raster::ResizeArea(
            reinterpret_cast<const uint8_t*>(frame.rgb), frame.width, frame.height, 4,
            ctx.cols, ctx.rows, reinterpret_cast<uint8_t*>(ctx.cell_pixels.data()));
        const ascii_raster::TextGrid grid{ ctx.cols, ctx.rows, ctx.stride, ctx.text_frame_buffer.data() };
        ascii_raster::TrueColorRuns(grid, ctx.cell_pixels.data(), ctx.cube_bytes);

        ctx.style_bytes.resize(ctx.cube_bytes.size());
        for (size_t i = 0; i < ctx.cube_bytes.size(); ++i) {
            ctx.style_bytes[i] = static_cast<char>(kTrueStyleBase + ctx.cube_bytes[i]);
            if (i == 0 || ctx.cube_bytes[i] != ctx.cube_bytes[i - 1]) { ctx.stats.runs++; }
        }
    }

    // Indicator value of the dark picture colour behind the level per cell, 0 for cells left black.
    // Needs `cell_pixels` from `_buildTrueColorStyles`.
    static void _buildBackdrop()
    {
        auto& ctx = *s_render_ctx;
        ctx.cell_values.resize(ctx.cell_looks.size());
        for (size_t i = 0; i < ctx.cell_values.size(); ++i) {
            uint32_t bgr = 0;
            ctx.cell_values[i] = ascii_raster::BackdropColor(ctx.cell_looks[i], ctx.cell_pixels[i], bgr) ? (SC_INDICVALUEBIT | bgr) : 0;
        }
    }

    // Boxes `cell_values` under the text, one indicator fill per run of equal colour in a row.
    // NOTE: A text replacement doesn't keep boxes per cell in the replaced range, so all of them are filled again every frame.
    static void _fillBackdrop()
    {
        auto& ctx = *s_render_ctx;
        ctx.Sci(SCI_SETINDICATORCURRENT, static_cast<uptr_t>(s_block_indicator));
        ctx.Sci(SCI_INDICATORCLEARRANGE, 0, ctx.Sci(SCI_GETLENGTH));
        uint32_t current_value = 0;
        for (int y = 0; y < ctx.rows; ++y) {
            const uint32_t* values = &ctx.cell_values[static_cast<size_t>(y) * static_cast<size_t>(ctx.cols)];
            const sptr_t row_pos = static_cast<sptr_t>(y) * ctx.stride;
            int run_begin = 0;
            for (int x = 1; x <= ctx.cols; ++x) {
                const uint32_t run_value = values[run_begin];
                if (x < ctx.cols && values[x] == run_value) { continue; }
                if (run_value != 0) {
                    if (run_value != current_value) {
                        ctx.Sci(SCI_SETINDICATORVALUE, run_value);
                        current_value = run_value;
                        ctx.stats.sci_calls++;
                    }
                    ctx.Sci(SCI_INDICATORFILLRANGE, static_cast<uptr_t>(row_pos + run_begin), x - run_begin);
                    ctx.stats.sci_calls++;
                    ctx.stats.runs++;
                }
                run_begin = x;
            }
        }
    }

    // Paints one colour per cell for the surface debug view.
    static Clock::time_point _drawColorCells(const mj_frame_t& frame)
    {
        auto& ctx = *s_render_ctx;
        const size_t cell_count = static_cast<size_t>(ctx.cols) * ctx.rows;

        // Average picture colour of every cell. (BGRA, 4 interleaved channels)
        ctx.cell_pixels.resize(cell_count);
        ascii_raster::ResizeArea(
            reinterpret_cast<const uint8_t*>(frame.rgb), frame.width, frame.height, 4,
            ctx.cols, ctx.rows, reinterpret_cast<uint8_t*>(ctx.cell_pixels.data()));

        ctx.cell_values.resize(cell_count);
        const ascii_raster::GBufferView gb = ascii_raster::FrameGBuffer(frame);
        for (int y = 0; y < ctx.rows; ++y) {
            int y0 = 0, y1 = 0;
            ascii_raster::CellSpan(y, ctx.rows, gb.height, y0, y1);
            for (int x = 0; x < ctx.cols; ++x) {
                int x0 = 0, x1 = 0;
                ascii_raster::CellSpan(x, ctx.cols, gb.width, x0, x1);
                const size_t i = static_cast<size_t>(y) * ctx.cols + x;
                uint32_t color = 0;
                ctx.cell_values[i] = ascii_raster::DebugCellColor(gb, x0, x1, y0, y1, color)
                    ? (SC_INDICVALUEBIT | color)
                    : QuantizeToIndicatorValue(ctx.cell_pixels[i]);          // 2D parts show their picture colour
            }
        }
        const Clock::time_point converted_tp = Clock::now();

        ctx.Sci(SCI_SETINDICATORCURRENT, static_cast<uptr_t>(s_block_indicator));

        // Merge equal colours into runs and only fill the runs that differ from the previous frame.
        uint32_t current_value = 0;
        for (int y = 0; y < ctx.rows; ++y) {
            const uint32_t* values = &ctx.cell_values[static_cast<size_t>(y) * ctx.cols];
            uint32_t* prev = &ctx.prev_cell_values[static_cast<size_t>(y) * ctx.cols];
            const sptr_t row_pos = static_cast<sptr_t>(y) * ctx.stride;

            int run_begin = 0;
            for (int x = 1; x <= ctx.cols; ++x) {
                const uint32_t run_value = values[run_begin];
                if (x < ctx.cols && values[x] == run_value) { continue; }

                ctx.stats.runs++;
                bool changed = false;
                for (int i = run_begin; i < x; ++i) {
                    if (prev[i] != run_value) { prev[i] = run_value; changed = true; }
                }
                if (changed) {
                    if (run_value != current_value) {
                        ctx.Sci(SCI_SETINDICATORVALUE, run_value);
                        current_value = run_value;
                        ctx.stats.sci_calls++;
                    }
                    ctx.Sci(SCI_INDICATORFILLRANGE, static_cast<uptr_t>(row_pos + run_begin), x - run_begin);
                    ctx.stats.sci_calls++;
                }
                run_begin = x;
            }
        }

        return converted_tp;
    }

    // Grid fitting and mode switches at the start of a frame are Scintilla work, so they count as such.
    static void _accumulateStats(
        const Clock::time_point begin_tp,
        const Clock::time_point setup_tp,
        const Clock::time_point converted_tp,
        const Clock::time_point sci_tp,
        const Clock::time_point end_tp)
    {
        auto& ctx = *s_render_ctx;
        auto& st = ctx.stats;
        if (ctx.last_frame_tp) {
            st.interval_dur += begin_tp - *ctx.last_frame_tp;
            st.intervals++;
        }
        ctx.last_frame_tp = begin_tp;
        st.convert_dur += converted_tp - setup_tp;
        st.sci_dur += (setup_tp - begin_tp) + (sci_tp - converted_tp);
        st.paint_dur += end_tp - sci_tp;
        st.frames++;
        if (st.interval_dur < kStatsInterval) { return; }

        const double n = static_cast<double>(st.frames);
        const double fps = (st.intervals > 0) ? st.intervals / std::chrono::duration<double>(st.interval_dur).count() : 0.0;
        ctx.render_stats = std::format(L"{}x{} {:.0f} fps (conv {:.1f} sci {:.1f} draw {:.1f} ms)"
            , ctx.cols, ctx.rows, fps, st.convert_dur.count() / n, st.sci_dur.count() / n, st.paint_dur.count() / n);
        LOG_DEBUG("[{}] {}x{} | {:.1f} fps | convert {:.2f} ms | scintilla {:.2f} ms (calls {}, runs {}) | paint {:.2f} ms"
            , RenderModeName(ctx.render_mode)
            , ctx.cols, ctx.rows
            , fps
            , st.convert_dur.count() / n
            , st.sci_dur.count() / n
            , st.sci_calls / st.frames
            , st.runs / st.frames
            , st.paint_dur.count() / n
        );
        ctx.ShowStatus();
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

// DOOM takes keys only while its view has the focus, so dialogs and panels keep theirs.
// NOTE: Menus and window moves read keys while the focus stays on the view, so they count as elsewhere.
static bool DoomTakesKeys()
{
    if (!s_render_ctx || !s_render_ctx->flag_update_frame || ::GetFocus() != s_render_ctx->active_scintilla_hwnd) { return false; }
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
            // Notepad++ saw every other key go down, so it gets the release too.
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
            LOG_DEBUG("{}() : HANDLE {} (vkCode 0x{:X}, extKey {:d}, rptCnt {})"
                , __func__
                , (isKeyReleased) ? "KEYUP" : "KEYDOWN"
                , vkCode
                , isExtendedKey
                , repeatCount
            );

            return 1;// block key event
        }
    }

    return ::CallNextHookEx(_hKeyHook, nCode, wParam, lParam);
}
catch (...)
{
    utils::handle_caught_exception("key hook");
    return ::CallNextHookEx(_hKeyHook, nCode, wParam, lParam);   // the key goes on to Notepad++
}

void PluginImpl::onPluginModuleAttach(HINSTANCE hInstDLL)
{
    _hInstDLL = hInstDLL;
}

void PluginImpl::onPluginModuleDetach()
{ }

void PluginImpl::pluginInit()
{
    LOG_DEBUG("{} ENTER", __func__);

    utils::caught_exception_handler = &OnCaughtException;

    _registerPluginCommand(0, L"Run DOOM", &GuardedCommand<COMMAND_StartDOOM>, false, nullptr);
    _registerPluginCommand(1, L"Open IWAD Folder...", &GuardedCommand<COMMAND_OpenIWADFolder>, false, nullptr);
    _registerMenuSeparator(2);
    _registerPluginCommand(3, L"About...", &GuardedCommand<COMMAND_About>, false, nullptr);

    // After the menu, which stays even without the hook. (DOOM then gets no keys)
    _hKeyHook = ::SetWindowsHookExW(WH_KEYBOARD, _KeyHookProc, _hInstDLL, ::GetCurrentThreadId());
    if (!_hKeyHook) {
        LOG_DEBUG("SetWindowsHookEx failed.");
    }
}

void PluginImpl::pluginCleanUp()
{
    LOG_DEBUG("{} ENTER", __func__);

    ::UnhookWindowsHookEx(_hKeyHook);
    _hKeyHook = nullptr;

    s_render_ctx.reset();
}

LRESULT PluginImpl::processNppMessage(UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    static_cast<void>(uMsg);
    static_cast<void>(wParam);
    static_cast<void>(lParam);

    if (uMsg == UM_STOPDOOM)
    {
        LOG_DEBUG("UM_STOPDOOM RECV");
        PluginImpl::COMMAND_StopDOOM();
    }

    return TRUE;
}

void PluginImpl::processNppNotifcation(const SCNotification& notify)
{
    switch (notify.nmhdr.code) {
    case NPPN_BUFFERACTIVATED: 
    {
        // https://npp-user-manual.org/docs/plugin-communication/#1010-nppn-bufferactivated
        // nmhdr.hwndFrom:   hwndNpp
        // nmhdr.idFrom:     BufferID
        
        const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        LOG_DEBUG("\tNPPN_BUFFERACTIVATED (BufferID {:X}, NppHwnd {})"
            , curr_scintilla_buffer_id
            , static_cast<const void*>(npp_hwnd)
        );

        if (s_render_ctx)
        {
            const bool 
                bOldState = s_render_ctx->flag_update_frame,
                bNewState = (curr_scintilla_buffer_id == s_render_ctx->active_scintilla_buffer_id);

            if (bOldState != bNewState) {
                LOG_DEBUG("----- {} DOOM!!", (bNewState) ? "RESUME" : "PAUSE");
                s_render_ctx->flag_update_frame = bNewState;
                if (IsBlockMode(s_render_ctx->render_mode)) {
                    if (bNewState) {
                        s_render_ctx->ApplyBlockViewSettings();
                    }
                    else {
                        s_render_ctx->RestoreViewSettings();
                    }
                }
                else if (bNewState) {
                    s_render_ctx->ApplyModeSetup();
                }
                if (bNewState) {
                    s_render_ctx->ApplyDoomViewSettings();
                    s_render_ctx->stats = {};
                    s_render_ctx->render_stats.clear();     // numbers from before the pause
                    s_render_ctx->last_frame_tp.reset();    // so the pause doesn't count as a frame interval
                    s_render_ctx->ShowStatus();             // Notepad++ rewrote the field on the buffer switch
                }
                else {
                    s_render_ctx->ReleaseHeldKeys();
                    s_render_ctx->RestoreDoomViewSettings();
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

        LOG_DEBUG("\tNPPN_FILECLOSED (BufferID {:X}, NppHwnd {})"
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
        if (s_render_ctx && s_render_ctx->flag_update_frame) {
            s_render_ctx->ReapplyAfterRestyle();
            s_render_ctx->ShowStatus();     // a language change writes the language name over it
        }
        break;
    }
    case SCN_CHARADDED:
    {
        LOG_DEBUG("SCN_CHARADDED: ch 0x{:X}", notify.ch);
        break;
    }
    case SCN_KEY:
    {
        LOG_DEBUG("SCN_KEY: ch 0x{:X}", notify.ch);
        break;
    }
    default: break;
    }
}

// This plugin's folder under Notepad++'s plugin config folder.
static std::filesystem::path PluginConfigFolder()
{
    wchar_t npp_config_dir[MAX_PATH]{};
    ::SendMessageW(PluginImpl::instance().getNppData()._nppHandle, NPPM_GETPLUGINSCONFIGDIR, MAX_PATH, reinterpret_cast<LPARAM>(npp_config_dir));
    return std::filesystem::path(npp_config_dir) / "NppDOOM";
}

void PluginImpl::COMMAND_OpenIWADFolder()
{
    const HWND npp = PluginImpl::instance().getNppData()._nppHandle;
    const std::filesystem::path folder = PluginConfigFolder();
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    // NOTE: `ShellExecuteW` returns a value above 32 on success, not a module handle.
    if (ec || reinterpret_cast<INT_PTR>(::ShellExecuteW(npp, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        LOG_DEBUG(L"couldn't open {}", folder.native());
        ::MessageBoxW(npp, (L"NppDOOM couldn't open " + folder.wstring()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
    }
}

void PluginImpl::COMMAND_StartDOOM()
{
    if (s_render_ctx) { return; }

    LOG_DEBUG("----- START DOOM!!");

    const auto& nppData = PluginImpl::instance().getNppData();

    // Open a new document
    ::SendMessageW(nppData._nppHandle, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

    // https://npp-user-manual.org/docs/plugin-communication/#2084-nppm-getcurrentbufferid
    const uintptr_t currScintillaBufferID = static_cast<uintptr_t>(::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTBUFFERID, 0, 0));


    // Renames the tab, which works only for untitled buffers.
    // (`NPPM_SETUNTITLEDNAME` needs Notepad++ 8.6.8 or later)
    if (!::SendMessageW(nppData._nppHandle, NPPM_SETUNTITLEDNAME, (WPARAM)currScintillaBufferID, (LPARAM)L"NppDOOM")) {
        LOG_DEBUG("NPPM_SETUNTITLEDNAME failed, tab keeps its default name");
    }

    // `NPPM_GETCURRENTSCINTILLA` gives 0 for the main view, 1 for the second, -1 on error.
    // https://npp-user-manual.org/docs/plugin-communication/#2028-nppm-getcurrentscintilla
    int currScintillaView{ -1 };
    ::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTSCINTILLA, 0, (LPARAM)&currScintillaView);
    if (currScintillaView == -1) { return; }
    const HWND currScintillaHwnd = (currScintillaView == 0) ? nppData._scintillaMainHandle : nppData._scintillaSecondHandle;

    s_render_ctx = std::make_unique<RenderContext>();
    s_render_ctx->active_scintilla_hwnd = currScintillaHwnd;
    s_render_ctx->active_scintilla_buffer_id = currScintillaBufferID;

    // Undo collection stays off, or every frame's text replacement would pile up for good.
    // (a document property, so only the DOOM buffer is affected)
    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_SETUNDOCOLLECTION, FALSE, 0);
    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_EMPTYUNDOBUFFER, 0, 0);

    s_render_ctx->sci_fn = reinterpret_cast<SciFnDirect>(::SendMessageW(currScintillaHwnd, SCI_GETDIRECTFUNCTION, 0, 0));
    s_render_ctx->sci_ptr = static_cast<sptr_t>(::SendMessageW(currScintillaHwnd, SCI_GETDIRECTPOINTER, 0, 0));
    s_render_ctx->doom_document = s_render_ctx->Sci(SCI_GETDOCPOINTER);

    // Frames are written with `SCI_REPLACETARGETMINIMAL`, from Scintilla 5.3.2 as shipped since Notepad++ 8.4.8.
    // NOTE: Scintilla answers 0 to a message it doesn't know, so a one-space write into the new document tells.
    s_render_ctx->Sci(SCI_TARGETWHOLEDOCUMENT);
    if (s_render_ctx->Sci(SCI_REPLACETARGETMINIMAL, 1, reinterpret_cast<sptr_t>(" ")) != 1) {
        LOG_DEBUG("SCI_REPLACETARGETMINIMAL unsupported, Notepad++ too old");
        ::MessageBoxW(nppData._nppHandle, L"NppDOOM needs Notepad++ 8.4.8 or later.", kPluginName.data(), MB_OK | MB_ICONWARNING);
        PluginImpl::COMMAND_StopDOOM();
        return;
    }

    if (s_block_indicator < 0) {
        int id_begin = 0;
        const BOOL allocated = static_cast<BOOL>(::SendMessageW(nppData._nppHandle, NPPM_ALLOCATEINDICATOR, 1, reinterpret_cast<LPARAM>(&id_begin)));
        s_block_indicator = (allocated && id_begin > 0) ? id_begin : kFallbackIndicator;
        LOG_DEBUG("block indicator = {} (allocated {})", s_block_indicator, allocated);
    }

    s_render_ctx->EnsureGrid(); // fits the grid to the view and writes a blank frame
    s_render_ctx->ApplyDoomViewSettings();

    LOG_DEBUG("ScintillaBuffID {:X}, ScintillaHwnd {}"
        , s_render_ctx->active_scintilla_buffer_id
        , static_cast<const void*>(s_render_ctx->active_scintilla_hwnd)
    );

    {
        auto& ctx = *s_render_ctx;
        const IWADSearchFolders iwad_folders{ PluginConfigFolder(), ctx.resource_dir_path };
        const std::filesystem::path engine_folder = iwad_folders.config / "mjdoom";
        // The engine makes only the last folder of its path. (failing here only loses settings and saves)
        if (std::error_code ec; !std::filesystem::create_directories(engine_folder, ec) && ec) {
            LOG_DEBUG(L"couldn't make {}", engine_folder.native());
        }
        // Caught here for a clearer message than the menu command barrier's. (a path that isn't valid UTF-16, or no memory for the built-in IWAD)
        std::u8string config_dir;
        try {
            ctx.iwad = FindIWAD(iwad_folders);
            config_dir = engine_folder.u8string();
        }
        catch (const std::exception& e) {
            LOG_DEBUG("IWAD or config folder setup failed: {}", e.what());
            ::MessageBoxW(nppData._nppHandle, L"NppDOOM couldn't prepare its IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
        if (!ctx.iwad) {
            ::MessageBoxW(nppData._nppHandle, L"NppDOOM couldn't unpack its built-in IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
        LOG_DEBUG(L"IWAD = {}", ctx.iwad->Name());

        mj_host_t host{};
        host.present = &DoomEngine::Present;
        host.on_exit = &DoomEngine::OnExit;
        host.log = &DoomEngine::OnLog;
        mj_options_t options{};
        ctx.iwad->Fill(options);
        options.config_dir = config_dir.c_str();
        options.enable_gbuffer = 1;

        if (!ctx.fnCreate || !ctx.fnCreate(&host, &options)) {
            LOG_DEBUG("MJ_Create failed");
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
    }

    s_render_ctx->flag_update_frame = true;
    s_render_ctx->ShowStatus();

    ::SetTimer(nppData._nppHandle, 
        reinterpret_cast<UINT_PTR>(&PluginImpl::instance()), 
        30,
        +[](HWND, UINT, UINT_PTR nTimerID, DWORD) noexcept -> void
        {
            utils::invoke_guarded("frame timer", [&] {
                auto pThis = reinterpret_cast<PluginImpl*>(nTimerID);
                static_cast<void>(pThis);

                // A plugin pumping messages inside a frame's notifications would otherwise run the engine again from here.
                if (!s_render_ctx || s_ticking) { return; }
                // A stop an exception barrier asked for, even while paused.
                if (s_stop_requested) {
                    s_stop_requested = false;
                    PluginImpl::COMMAND_StopDOOM();
                    return;
                }
                if (!s_render_ctx->flag_update_frame) { return; }
                // Held keys go up as soon as DOOM stops taking keys, so their repeats don't reach a menu or another window.
                if (!DoomTakesKeys()) {
                    s_render_ctx->ReleaseHeldKeys();
                }
                // The engine callbacks have their own barriers, so nothing throws out of the tick.
                s_ticking = true;
                const bool running = s_render_ctx->fnTick() != 0;
                s_ticking = false;
                if (!running || s_stop_requested) {
                    // The engine stopped for good (see `DoomEngine::OnExit`), or a stop came during the tick.
                    // The next Run DOOM loads a fresh DLL.
                    s_stop_requested = false;
                    PluginImpl::COMMAND_StopDOOM();
                }
            });
        });
}

void PluginImpl::COMMAND_StopDOOM()
{
    if (!s_render_ctx) { return; }
    // Inside `MJ_Tick` the engine module is still on the stack, so the timer stops DOOM once the tick returns.
    if (s_ticking) {
        s_stop_requested = true;
        return;
    }
    LOG_DEBUG("----- STOP DOOM!!");
    auto& pluginInst = PluginImpl::instance();
    s_render_ctx->flag_update_frame = false;
    ::KillTimer(pluginInst.getNppData()._nppHandle, reinterpret_cast<UINT_PTR>(&pluginInst));
    s_render_ctx->ReleaseHeldKeys();
    s_render_ctx->RestoreViewSettings();
    s_render_ctx->RestoreDoomViewSettings();
    s_render_ctx->ReleaseFrameDocument();
    s_render_ctx->RestoreStatusBar();
    const std::optional<std::wstring> engine_error = std::move(s_render_ctx->engine_error);
    s_render_ctx.reset();
    // Shown only after the teardown, as the message box pumps messages that would otherwise find DOOM half stopped.
    if (engine_error) {
        ::MessageBoxW(pluginInst.getNppData()._nppHandle, (L"DOOM stopped with an error.\n\n" + *engine_error).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
    }
}

void PluginImpl::COMMAND_PauseDOOM()
{
    s_render_ctx->flag_update_frame = false;
}

void PluginImpl::COMMAND_ResumeDOOM()
{
    s_render_ctx->flag_update_frame = true;
}

void PluginImpl::COMMAND_About()
{
    LOG_DEBUG("{} ENTER", __func__);
    ::MessageBoxW(
        NULL,
        L"NppDOOM " NPPDOOM_VERSION_WSTRING L"\nBuild: " __DATE__ L", " __TIME__,
        kPluginName.data(),
        MB_OK
    );
}
