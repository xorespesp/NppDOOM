#include "plugin_impl.hh"
#include "npp/menuCmdID.h"
#include "utils.hh"

#include <atomic>
#include <array>
#include <thread>
#include <random>
#include <limits>
#include <algorithm>
#include <filesystem>
#include <vector>
#include <cmath>
#include <numbers>
#include <Windows.h>

#include "scintilla_utils.hh"
#include "../../engine/src/mjdoom/mjdoom.h"
#include "ascii_raster.hh"

#define UM_STOPDOOM (WM_APP + 0x9000)

class DoomEngine;

namespace 
{
    // DOOM draws a 320x200 image meant for a 4:3 screen, so the text grid is fitted to that ratio.
    constexpr double kTargetAspect{ 4.0 / 3.0 };
    constexpr int kMinGridCols{ 16 }, kMinGridRows{ 8 };
    constexpr int kMaxGridCols{ 640 }, kMaxGridRows{ 300 };

    enum class RenderMode
    {
        Mono,           // the frame as text in the editor text colour, glyphs picked from the engine G-buffer
        Highlight,      // `Mono` text with entities coloured by kind and the level in grey tones. (few style runs)
        TrueColor,      // `Mono` text on black, each glyph inked with the picture colour under it, near surfaces textured
        Backdrop,       // `TrueColor` text without the texture detail, over dark boxes of the picture colour behind the level
        SurfaceDebug,   // space cells coloured from the G-buffer, the level as a view-space normal map and the rest by look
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
    constexpr double kStatsIntervalMs{ 1000.0 }; // how often render stats reach the log and the status bar

    // Text conversion tuning
    constexpr double kGamma{ 0.6 };             // global contrast curve, lifts DOOM's dark scenes
    constexpr float kTextureMix{ 0.3f };        // share of texture brightness in wall and flat tones

    int s_block_indicator{ -1 };

    double QpcNowMs()
    {
        static const double freq = [] {
            LARGE_INTEGER f{};
            ::QueryPerformanceFrequency(&f);
            return static_cast<double>(f.QuadPart);
        }();
        LARGE_INTEGER c{};
        ::QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * 1000.0 / freq;
    }

    // `bgra` as the engine stores it, with blue in the low byte.
    uint32_t QuantizeToIndicatorValue(const uint32_t bgra)
    {
        const auto q = [](const uint32_t c) -> uint32_t {
            const uint32_t level = (c * (kColorLevels - 1) + 127) / 255;
            return level * 255 / (kColorLevels - 1);
        };
        const uint32_t b = bgra & 0xFF, g = (bgra >> 8) & 0xFF, r = (bgra >> 16) & 0xFF;
        // Scintilla colours are 0xBBGGRR. `SC_INDICVALUEBIT` also keeps black from being 0. (0 = no indicator)
        return SC_INDICVALUEBIT | q(r) | (q(g) << 8) | (q(b) << 16);
    }

    struct FrameStats final
    {
        int frames{ 0 }, intervals{ 0 };
        double convert_ms{ 0 }, sci_ms{ 0 }, paint_ms{ 0 }, interval_ms{ 0 };
        long long sci_calls{ 0 }, runs{ 0 };
    };

    // What the text grid is fitted to. The grid is re-evaluated whenever one of these changes.
    struct GridKey final
    {
        sptr_t zoom{ 0 };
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
        std::shared_ptr<std::remove_pointer_t<HMODULE>> hDoomMod;
        mj_create_fn fnCreate{ nullptr };
        mj_tick_fn fnTick{ nullptr };
        mj_post_key_fn fnPostKey{ nullptr };
        std::string exit_message;                       // why the engine stopped, from `on_exit`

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
        sptr_t saved_caret_line_back{ 0 };
        FrameStats stats;
        double last_frame_ms{ 0 };
        std::string render_stats;                       // latest stats line for the status bar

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

        // Replaces the whole document with `text_frame_buffer` and drops every colour cell.
        void ReplaceWholeDocument()
        {
            Sci(SCI_SETTARGETRANGE, 0, Sci(SCI_GETLENGTH));
            Sci(SCI_REPLACETARGET, text_frame_buffer.size(), reinterpret_cast<sptr_t>(text_frame_buffer.data()));
            if (s_block_indicator >= 0) {
                Sci(SCI_SETINDICATORCURRENT, s_block_indicator);
                Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
            }
            std::fill(prev_cell_values.begin(), prev_cell_values.end(), 0);
            Sci(SCI_SETFIRSTVISIBLELINE, 0);
            Sci(SCI_SETXOFFSET, 0);
        }

        // Fits a 4:3 grid into the visible area at the current zoom, so zooming the editor trades glyph size for detail.
        // Recomputed only when zoom or view size changes, so it is cheap to call every frame.
        void EnsureGrid()
        {
            const COLORREF back = static_cast<COLORREF>(Sci(SCI_STYLEGETBACK, STYLE_DEFAULT));
            dark_background = (GetRValue(back) * 299 + GetGValue(back) * 587 + GetBValue(back) * 114) < 128 * 1000;

            GridKey key;
            key.zoom = Sci(SCI_GETZOOM);
            RECT rc{};
            ::GetClientRect(active_scintilla_hwnd, &rc);
            key.client_w = rc.right - rc.left;
            key.client_h = rc.bottom - rc.top;
            if (key == grid_key && !text_frame_buffer.empty()) { return; }
            grid_key = key;

            // Cell size at the current zoom. Measuring 10 chars keeps the fractional part of the width.
            const double cell_w = static_cast<double>(Sci(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<sptr_t>("0000000000"))) / 10.0;
            const double cell_h = static_cast<double>(Sci(SCI_TEXTHEIGHT, 0));
            if (cell_w <= 0.0 || cell_h <= 0.0) { return; }

            sptr_t margins_w = Sci(SCI_GETMARGINLEFT) + Sci(SCI_GETMARGINRIGHT);
            for (int i = 0, n = static_cast<int>(Sci(SCI_GETMARGINS)); i < n; ++i) {
                margins_w += Sci(SCI_GETMARGINWIDTHN, i);
            }
            // Leaves one column spare, since the line number margin can grow by a digit once the grid is written.
            const int avail_cols = static_cast<int>((key.client_w - margins_w) / cell_w) - 1;
            const int avail_rows = static_cast<int>(Sci(SCI_LINESONSCREEN));

            int new_cols = avail_cols, new_rows = avail_rows;
            if (avail_cols * cell_w > avail_rows * cell_h * kTargetAspect) {
                new_cols = static_cast<int>(avail_rows * cell_h * kTargetAspect / cell_w);    // height bound
            }
            else {
                new_rows = static_cast<int>(avail_cols * cell_w / kTargetAspect / cell_h);    // width bound
            }
            new_cols = std::clamp(new_cols, kMinGridCols, kMaxGridCols);
            new_rows = std::clamp(new_rows, kMinGridRows, kMaxGridRows);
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

            LOG_DEBUG("text grid %d x %d (cell %.2f x %.0f px, zoom %d, view %ld x %ld, dark %d)"
                , cols, rows, cell_w, cell_h, static_cast<int>(key.zoom), key.client_w, key.client_h, dark_background);
        }

        // These settings belong to the view, not the document, so they apply only while DOOM is on screen. (restored on pause and stop)
        void ApplyBlockViewSettings()
        {
            if (block_view_applied) { return; }
            saved_layout_cache = Sci(SCI_GETLAYOUTCACHE);

            // NOTE: Hiding the text style to skip drawing spaces doesn't work. Hidden text gets zero width, and the indicator boxes vanish with it.
            if (saved_layout_cache < SC_CACHE_PAGE) {
                Sci(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);         // text never changes, keep line layouts
            }
            Sci(SCI_INDICSETSTYLE, s_block_indicator, INDIC_FULLBOX);
            Sci(SCI_INDICSETFLAGS, s_block_indicator, SC_INDICFLAG_VALUEFORE);
            Sci(SCI_INDICSETALPHA, s_block_indicator, SC_ALPHA_OPAQUE);
            Sci(SCI_INDICSETOUTLINEALPHA, s_block_indicator, SC_ALPHA_OPAQUE);
            Sci(SCI_INDICSETUNDER, s_block_indicator, FALSE);
            block_view_applied = true;
            LOG_DEBUG("block view settings applied (indicator %d, layout cache %d -> %d)",
                s_block_indicator, static_cast<int>(saved_layout_cache), static_cast<int>(Sci(SCI_GETLAYOUTCACHE)));
        }

        void RestoreViewSettings()
        {
            if (!block_view_applied) { return; }
            Sci(SCI_SETLAYOUTCACHE, saved_layout_cache);
            block_view_applied = false;
            LOG_DEBUG("block view settings restored");
        }

        // Styles are per view and other documents' lexers redefine them, so this runs again on resume.
        void ApplyHighlightStyles()
        {
            std::array<char, 256> font{};
            Sci(SCI_STYLEGETFONT, STYLE_DEFAULT, reinterpret_cast<sptr_t>(font.data()));
            const sptr_t size = Sci(SCI_STYLEGETSIZEFRACTIONAL, STYLE_DEFAULT);
            const sptr_t back = Sci(SCI_STYLEGETBACK, STYLE_DEFAULT);
            const sptr_t plain = Sci(SCI_STYLEGETFORE, STYLE_DEFAULT);
            const auto define = [&](const int style, const COLORREF fore) {
                Sci(SCI_STYLESETFONT, style, reinterpret_cast<sptr_t>(font.data()));
                Sci(SCI_STYLESETSIZEFRACTIONAL, style, size);
                Sci(SCI_STYLESETBACK, style, back);
                Sci(SCI_STYLESETFORE, style, static_cast<sptr_t>(fore));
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

        // Turns off editor decorations that would show over the frame, only while DOOM is on screen. (view settings, shared with other documents)
        // Indentation guides draw dotted lines in the leading blanks of rows.
        // The current line highlight wins over style backgrounds, so it would lay a band over the black of the true colour modes.
        void ApplyDoomViewSettings()
        {
            if (doom_view_applied) { return; }
            saved_indentation_guides = Sci(SCI_GETINDENTATIONGUIDES);
            Sci(SCI_SETINDENTATIONGUIDES, SC_IV_NONE);
            // The highlight shows exactly when its element colour is set.
            saved_caret_line_set = Sci(SCI_GETELEMENTISSET, SC_ELEMENT_CARET_LINE_BACK) != 0;
            saved_caret_line_back = Sci(SCI_GETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK);
            Sci(SCI_RESETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK);
            doom_view_applied = true;
        }

        void RestoreDoomViewSettings()
        {
            if (!doom_view_applied) { return; }
            Sci(SCI_SETINDENTATIONGUIDES, static_cast<uptr_t>(saved_indentation_guides));
            if (saved_caret_line_set) {
                Sci(SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, saved_caret_line_back);
            }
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
                Sci(SCI_SETINDICATORCURRENT, s_block_indicator);
                Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
                RestoreViewSettings();
            }
            if (mode == RenderMode::Highlight) {
                ApplyHighlightStyles();
            }
            else if (IsTrueColorMode(mode)) {
                ApplyTrueColorStyles();
            }
            if (mode == RenderMode::Backdrop) {
                ApplyBackdropSettings();
            }
            stats = {};
            LOG_DEBUG("----- RENDER MODE: %s", RenderModeName(mode));
        }

        // Takes effect on the next frame, which switches the view over inside its redraw lock.
        void PickRenderMode(const RenderMode mode)
        {
            chosen_mode = mode;
            render_stats.clear();
            ShowRenderMode();
        }

        // The debug view counts as the mode it was opened from.
        void NextRenderMode()
        {
            const RenderMode base = (chosen_mode == RenderMode::SurfaceDebug) ? mode_before_debug : chosen_mode;
            PickRenderMode(
                (base == RenderMode::Mono) ? RenderMode::Highlight :
                (base == RenderMode::Highlight) ? RenderMode::TrueColor :
                (base == RenderMode::TrueColor) ? RenderMode::Backdrop :
                RenderMode::Mono);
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

        // Shows the mode and the latest render stats in the status bar's language field.
        // Notepad++ overwrites that field on every buffer switch, so resuming shows it again.
        void ShowRenderMode() const
        {
            const std::wstring text = render_stats.empty()
                ? utils::string::c_wformat(L"%ls: %hs", PluginImpl::kPluginName.data(), RenderModeName(chosen_mode))
                : utils::string::c_wformat(L"%ls: %hs | %hs", PluginImpl::kPluginName.data(), RenderModeName(chosen_mode), render_stats.c_str());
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
            LOG_DEBUG("plugin_image_path = %s", plugin_image_path.string().c_str());
            LOG_DEBUG("resource_dir_path = %s", resource_dir_path.string().c_str());

            hDoomMod = std::shared_ptr<std::remove_pointer_t<HMODULE>>(::LoadLibraryA((resource_dir_path / "MJDOOM.dll").string().c_str()), ::FreeLibrary);
            const auto getApiVersion = reinterpret_cast<mj_get_api_version_fn>(::GetProcAddress(hDoomMod.get(), "MJ_GetApiVersion"));
            const int apiVersion = getApiVersion ? getApiVersion() : -1;
            if (apiVersion == MJ_API_VERSION) {
                fnCreate = reinterpret_cast<mj_create_fn>(::GetProcAddress(hDoomMod.get(), "MJ_Create"));
                fnTick = reinterpret_cast<mj_tick_fn>(::GetProcAddress(hDoomMod.get(), "MJ_Tick"));
                fnPostKey = reinterpret_cast<mj_post_key_fn>(::GetProcAddress(hDoomMod.get(), "MJ_PostKey"));
            }
            LOG_DEBUG("hDoomMod = 0x%p, MJDOOM API %d (expected %d)", hDoomMod.get(), apiVersion, MJ_API_VERSION);
        }
    };

    HHOOK _hKeyHook{};
    std::unique_ptr<RenderContext> s_render_ctx;

} // namespace

// Hosts MJDOOM in Notepad++. Frames are drawn into the DOOM buffer and keys go to the engine.
class DoomEngine final
{
public:
    static void Present(void* /*user*/, const mj_frame_t* frame_ptr)
    {
        const mj_frame_t& frame = *frame_ptr;
        auto& ctx = *s_render_ctx;
        const double t_begin = QpcNowMs();
        ::SendMessageW(ctx.active_scintilla_hwnd, WM_SETREDRAW, FALSE, 0);
        ctx.EnsureGrid();
        if (ctx.chosen_mode != ctx.render_mode) {
            ctx.SwitchRenderMode(ctx.chosen_mode);
        }
        const double t_converted = IsBlockMode(ctx.render_mode)
            ? _drawColorCells(frame)
            : _drawText(frame);
        const double t_sci = QpcNowMs();
        ::SendMessageW(ctx.active_scintilla_hwnd, WM_SETREDRAW, TRUE, 0);
        ::InvalidateRect(ctx.active_scintilla_hwnd, NULL, FALSE);
        ::UpdateWindow(ctx.active_scintilla_hwnd); // paint right away so its cost shows up in the stats
        _accumulateStats(t_begin, t_converted, t_sci, QpcNowMs());
    }

    // Quit from the menu or a fatal error, called inside `MJ_Create` / `MJ_Tick`. (which then return 0)
    static void OnExit(void* /*user*/, int code, const char* message)
    {
        s_render_ctx->exit_message = message ? message : "";
        LOG_DEBUG("----- ENGINE EXIT (%d) %s", code, s_render_ctx->exit_message.c_str());
    }

    static void OnLog(void* /*user*/, int level, const char* line)
    {
        if (level == MJ_LOG_ERROR) {
            LOG_WARN("[MJDOOM] %s", line);
        } else {
            LOG_INFO("[MJDOOM] %s", line);
        }
    }

private:
    // Draws the frame in a text mode and returns the time (ms) its own work ended and its Scintilla calls began.
    // Everything a mode computes from the frame runs before that point, so the stats keep the two apart.
    static double _drawText(const mj_frame_t& frame)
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
        const double t_converted = QpcNowMs();

        {
            // https://scintillakr.sourceforge.net/ScintillaDoc.html#SCI_SETTARGETRANGE
            // https://scintillakr.sourceforge.net/ScintillaDoc.html#SCI_REPLACETARGETMINIMAL
            // Scintilla text messages take bytes, so the frame buffer is `char`.

            const int orgVLine = (int)::SendMessageW(ctx.active_scintilla_hwnd, SCI_GETFIRSTVISIBLELINE, 0, 0);
            ::SendMessageW(ctx.active_scintilla_hwnd, SCI_SETTARGETRANGE, 0/*startPos*/, (WPARAM)ctx.text_frame_buffer.size()/*endPos*/);
            ::SendMessageW(ctx.active_scintilla_hwnd, SCI_REPLACETARGETMINIMAL, (WPARAM)ctx.text_frame_buffer.size(), (LPARAM)ctx.text_frame_buffer.data());

            const int newVLine = (int)::SendMessageW(ctx.active_scintilla_hwnd, SCI_GETFIRSTVISIBLELINE, 0, 0);
            ::SendMessageW(ctx.active_scintilla_hwnd, SCI_LINESCROLL, 0, orgVLine - newVLine);
        }
        if (IsStyledMode(mode)) {
            if (mode == RenderMode::Highlight && ctx.highlight_styles_dark != ctx.dark_background) {
                ctx.ApplyHighlightStyles();
            }
            // One call styles the whole document; draw cost scales with the number of style runs.
            ctx.Sci(SCI_STARTSTYLING, 0, 0);
            ctx.Sci(SCI_SETSTYLINGEX, ctx.style_bytes.size(), reinterpret_cast<sptr_t>(ctx.style_bytes.data()));
            ctx.stats.sci_calls += 2;
        }
        if (mode == RenderMode::Backdrop) {
            _fillBackdrop();
        }
        return t_converted;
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

    // Boxes `cell_values` under the text, one indicator run per colour.
    // Replacing the text drops the boxes in the replaced range, so all of them are filled again every frame.
    static void _fillBackdrop()
    {
        auto& ctx = *s_render_ctx;
        // Each fill would raise `SCN_MODIFIED` to Notepad++, so mask indicator changes out while filling.
        const sptr_t org_event_mask = ctx.Sci(SCI_GETMODEVENTMASK);
        ctx.Sci(SCI_SETMODEVENTMASK, static_cast<uptr_t>(org_event_mask & ~static_cast<sptr_t>(SC_MOD_CHANGEINDICATOR)));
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
                }
                run_begin = x;
            }
        }
        ctx.Sci(SCI_SETMODEVENTMASK, static_cast<uptr_t>(org_event_mask));
    }

    // Paints one colour per cell for the surface debug view.
    static double _drawColorCells(const mj_frame_t& frame)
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
        const double t_converted = QpcNowMs();

        // Each fill would raise `SCN_MODIFIED` to Notepad++, so mask indicator changes out while filling.
        const sptr_t org_event_mask = ctx.Sci(SCI_GETMODEVENTMASK);
        ctx.Sci(SCI_SETMODEVENTMASK, org_event_mask & ~static_cast<sptr_t>(SC_MOD_CHANGEINDICATOR));
        ctx.Sci(SCI_SETINDICATORCURRENT, s_block_indicator);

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
                    ctx.Sci(SCI_INDICATORFILLRANGE, row_pos + run_begin, x - run_begin);
                    ctx.stats.sci_calls++;
                }
                run_begin = x;
            }
        }

        ctx.Sci(SCI_SETMODEVENTMASK, org_event_mask);
        return t_converted;
    }

    static void _accumulateStats(
        const double t_begin,
        const double t_converted,
        const double t_sci,
        const double t_end)
    {
        auto& ctx = *s_render_ctx;
        auto& st = ctx.stats;
        if (ctx.last_frame_ms > 0) {
            st.interval_ms += t_begin - ctx.last_frame_ms;
            st.intervals++;
        }
        ctx.last_frame_ms = t_begin;
        st.convert_ms += t_converted - t_begin;
        st.sci_ms += t_sci - t_converted;
        st.paint_ms += t_end - t_sci;
        st.frames++;
        if (st.interval_ms < kStatsIntervalMs) { return; }

        const double n = static_cast<double>(st.frames);
        const double fps = (st.intervals > 0) ? 1000.0 * st.intervals / st.interval_ms : 0.0;
        ctx.render_stats = utils::string::c_format("%dx%d %.0ffps | conv %.1f sci %.1f draw %.1f ms"
            , ctx.cols, ctx.rows, fps, st.convert_ms / n, st.sci_ms / n, st.paint_ms / n);
        LOG_DEBUG("[%s] %dx%d | %.1f fps | convert %.2f ms | scintilla %.2f ms (calls %lld, runs %lld) | paint %.2f ms"
            , RenderModeName(ctx.render_mode)
            , ctx.cols, ctx.rows
            , fps
            , st.convert_ms / n
            , st.sci_ms / n
            , static_cast<long long>(st.sci_calls / st.frames)
            , static_cast<long long>(st.runs / st.frames)
            , st.paint_ms / n
        );
        ctx.ShowRenderMode();
        st = {};
    }

public:
    // Forwards a Windows virtual key to the engine; `false` for keys DOOM doesn't use.
    static bool processKeyEventForDoom(
        const DWORD vkCode,
        const bool isKeyPressed)
    {
        int key{};
        if (!s_render_ctx || !s_render_ctx->fnPostKey || !_mapDoomKeyCode(vkCode, key)) {
            return false;
        }
        s_render_ctx->fnPostKey(isKeyPressed ? 1 : 0, key);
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
         * LeftArrow   : Turn Left
         * RightArrow  : Turn Right
         * Shift       : Run
         * Escape      : Exit Menu
         * Enter       : Select Menu Item
         * Other letters and digits pass through as typed. (cheats and savegame names, except the letters above)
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
            default:         break;
            }
        }

        return false;
    }

}; // class



// `WH_KEYBOARD` hook procedure on the Notepad++ UI thread. (not the global `WH_KEYBOARD_LL`)
// https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc
static LRESULT CALLBACK _KeyHookProc(
    const int nCode,
    const WPARAM wParam,
    const LPARAM lParam)
{
    if (nCode >= HC_ACTION)
    {
        // https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc#lparam-in
        // https://learn.microsoft.com/ko-kr/windows/win32/inputdev/about-keyboard-input#keystroke-message-flags
        const WORD vkCode = LOWORD(wParam);                                 // virtual-key code
        const WORD keyFlags = HIWORD(lParam);
        const WORD repeatCount = LOWORD(lParam);                            // repeat count, above 1 when several keydowns were combined into one message
        const bool isExtendedKey = (keyFlags & KF_EXTENDED) == KF_EXTENDED; // extended-key flag, 1 if scancode has 0xE0 prefix
        const WORD scanCode = (isExtendedKey)                               // scan code
            ? MAKEWORD(LOBYTE(keyFlags), 0xE0)
            : LOBYTE(keyFlags);
        const bool wasKeyDown = (keyFlags & KF_REPEAT) == KF_REPEAT;        // previous key-state flag, 1 on autorepeat
        const bool isKeyReleased = (keyFlags & KF_UP) == KF_UP;             // transition-state flag, 1 on keyup

        bool bHandled = false;

        if (s_render_ctx &&
            s_render_ctx->flag_update_frame)
        {
            if (DoomEngine::processKeyEventForDoom(vkCode, !isKeyReleased))
            {
                bHandled = true;
            }
            else
            {
                const bool isFirstKeyDown = !isKeyReleased && !wasKeyDown;
                switch (vkCode) {
                case VK_F1:
                    if (isFirstKeyDown) { s_render_ctx->NextRenderMode(); }
                    bHandled = true;
                    break;
                case VK_F2:
                    if (isFirstKeyDown) { s_render_ctx->ToggleSurfaceDebug(); }
                    bHandled = true;
                    break;
                default:
                    break;
                }
            }

        }

        if (bHandled)
        {
            LOG_DEBUG("%s() : HANDLE %s (vkCode 0x%X, extKey %d, rptCnt %d)"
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

void PluginImpl::onPluginModuleAttach(HINSTANCE hInstDLL)
{
    _hInstDLL = hInstDLL;
}

void PluginImpl::onPluginModuleDetach()
{ }

void PluginImpl::pluginInit()
{
    LOG_DEBUG("%s ENTER", __func__);

    _hKeyHook = ::SetWindowsHookExW(WH_KEYBOARD, _KeyHookProc, _hInstDLL, ::GetCurrentThreadId());
    if (!_hKeyHook) {
        LOG_DEBUG("SetWindowsHookEx failed.");
        return;
    }

    _registerPluginCommand(0, L"Version", COMMAND_Version, false, nullptr);
    _registerPluginCommand(1, L"Run DOOM", COMMAND_StartDOOM, false, nullptr);
}

// NOTE: Don't forget to deallocate your shortcut here!
void PluginImpl::pluginCleanUp()
{
    LOG_DEBUG("%s ENTER", __func__);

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
        
        const HWND curr_scintilla_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        LOG_DEBUG("\tNPPM_BUFFERACTIVATED (ScintillaBuffID %X, ScintillaHwnd %X)"
            , curr_scintilla_buffer_id
            , curr_scintilla_hwnd
        );

        if (s_render_ctx)
        {
            const bool 
                bOldState = s_render_ctx->flag_update_frame,
                bNewState = (curr_scintilla_buffer_id == s_render_ctx->active_scintilla_buffer_id);

            if (bOldState != bNewState) {
                LOG_DEBUG("----- %s DOOM!!", (bNewState) ? "RESUME" : "PAUSE");
                s_render_ctx->flag_update_frame = bNewState;
                if (IsBlockMode(s_render_ctx->render_mode)) {
                    if (bNewState) {
                        s_render_ctx->ApplyBlockViewSettings();
                    }
                    else {
                        s_render_ctx->RestoreViewSettings();
                    }
                }
                else if (bNewState && s_render_ctx->render_mode == RenderMode::Highlight) {
                    s_render_ctx->ApplyHighlightStyles();
                }
                else if (bNewState && IsTrueColorMode(s_render_ctx->render_mode)) {
                    s_render_ctx->ApplyTrueColorStyles();
                    if (s_render_ctx->render_mode == RenderMode::Backdrop) {
                        s_render_ctx->ApplyBackdropSettings();
                    }
                }
                if (bNewState) {
                    s_render_ctx->ApplyDoomViewSettings();
                    s_render_ctx->stats = {};
                    s_render_ctx->render_stats.clear();     // numbers from before the pause
                    s_render_ctx->last_frame_ms = 0;        // so the pause doesn't count as a frame interval
                    s_render_ctx->ShowRenderMode();
                }
                else {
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

        const HWND curr_scintilla_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        LOG_DEBUG("\tNPPM_FILECLOSED (ScintillaBuffID %X, ScintillaHwnd %X)"
            , curr_scintilla_buffer_id
            , curr_scintilla_hwnd
        );

        if (s_render_ctx && curr_scintilla_buffer_id == s_render_ctx->active_scintilla_buffer_id) {
            
            PluginImpl::COMMAND_StopDOOM();
        }

        break;
    }
    case SCN_CHARADDED:
    {
        LOG_DEBUG("SCN_CHARADDED: ch 0x%X", notify.ch);
        break;
    }
    case SCN_KEY:
    {
        LOG_DEBUG("SCN_KEY: ch 0x%X", notify.ch);
        break;
    }
    default: break;
    }
}

void PluginImpl::COMMAND_Version()
{
    LOG_DEBUG("%s ENTER", __func__);
    ::MessageBoxW(
        NULL,
        L"Build: " __DATE__ L", " __TIME__,
        kPluginName.data(),
        MB_OK
    );
}

void PluginImpl::COMMAND_StartDOOM()
{
    if (s_render_ctx) { return; }

    LOG_DEBUG("----- START DOOM!!");

    const auto& nppData = PluginImpl::instance().getNppData();

    // Open a new document
    ::SendMessageW(nppData._nppHandle, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

    // https://npp-user-manual.org/docs/plugin-communication/#2084-nppm-getcurrentbufferid
    const uintptr_t currScintillaBufferID = ::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTBUFFERID, 0, 0);


    // Tab title. Only untitled buffers can be renamed this way. (Notepad++ 8.6.9 or later; older versions: internal `NPPMSG + 63`)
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

    // Every tick rewrites the whole frame, so undo collection stays off; otherwise each `SCI_REPLACETARGETMINIMAL`
    // piles up for good. (a document property, so only the DOOM buffer is affected)
    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_SETUNDOCOLLECTION, FALSE, 0);
    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_EMPTYUNDOBUFFER, 0, 0);

    s_render_ctx->sci_fn = reinterpret_cast<SciFnDirect>(::SendMessageW(currScintillaHwnd, SCI_GETDIRECTFUNCTION, 0, 0));
    s_render_ctx->sci_ptr = static_cast<sptr_t>(::SendMessageW(currScintillaHwnd, SCI_GETDIRECTPOINTER, 0, 0));

    if (s_block_indicator < 0) {
        int id_begin = 0;
        const BOOL allocated = static_cast<BOOL>(::SendMessageW(nppData._nppHandle, NPPM_ALLOCATEINDICATOR, 1, reinterpret_cast<LPARAM>(&id_begin)));
        s_block_indicator = (allocated && id_begin > 0) ? id_begin : kFallbackIndicator;
        LOG_DEBUG("block indicator = %d (allocated %d)", s_block_indicator, allocated);
    }

    s_render_ctx->EnsureGrid(); // fits the grid to the view and writes a blank frame
    s_render_ctx->ApplyDoomViewSettings();

    float widthRatio, heightRatio;
    scintilla_utils::GetFontAspectRatio(
        s_render_ctx->active_scintilla_hwnd,
        widthRatio, 
        heightRatio
    );

    LOG_DEBUG("Scintilla FONT RATIO: %f x %f", widthRatio, heightRatio);
    LOG_DEBUG("ScintillaBuffID %X, ScintillaHwnd %X"
        , s_render_ctx->active_scintilla_buffer_id
        , s_render_ctx->active_scintilla_hwnd
    );

    {
        auto& ctx = *s_render_ctx;
        wchar_t npp_config_dir[MAX_PATH]{};
        ::SendMessageW(nppData._nppHandle, NPPM_GETPLUGINSCONFIGDIR, MAX_PATH, reinterpret_cast<LPARAM>(npp_config_dir));
        // A user-supplied doom.wad wins over the bundled free IWAD. (the engine tells the game apart by file name, so keep the names)
        std::filesystem::path iwad = ctx.resource_dir_path / "doom.wad";
        if (std::error_code ec; !std::filesystem::exists(iwad, ec)) {
            iwad = ctx.resource_dir_path / "freedoom1.wad";
        }
        LOG_DEBUG("IWAD = %s", iwad.string().c_str());
        const std::string iwad_path = iwad.string();
        const std::string config_dir = (std::filesystem::path(npp_config_dir) / "NppDOOM").string();

        mj_host_t host{};
        host.present = &DoomEngine::Present;
        host.on_exit = &DoomEngine::OnExit;
        host.log = &DoomEngine::OnLog;
        mj_options_t options{};
        options.iwad_path = iwad_path.c_str();
        options.config_dir = config_dir.c_str();
        options.enable_gbuffer = 1;

        if (!ctx.fnCreate || !ctx.fnCreate(&host, &options)) {
            LOG_DEBUG("MJ_Create failed: %s", ctx.exit_message.c_str());
            PluginImpl::COMMAND_StopDOOM();
            return;
        }
    }

    s_render_ctx->flag_update_frame = true;
    s_render_ctx->ShowRenderMode();

    ::SetTimer(nppData._nppHandle, 
        reinterpret_cast<UINT_PTR>(&PluginImpl::instance()), 
        30,
        +[](HWND, UINT, UINT_PTR nTimerID, DWORD) -> void
        {
            auto pThis = reinterpret_cast<PluginImpl*>(nTimerID);
            static_cast<void>(pThis);

            if (s_render_ctx && s_render_ctx->flag_update_frame && !s_render_ctx->fnTick()) {
                // The engine stopped for good (see `DoomEngine::OnExit`); the next Run DOOM loads a fresh DLL.
                PluginImpl::COMMAND_StopDOOM();
            }
        });
}

void PluginImpl::COMMAND_StopDOOM()
{
    if (!s_render_ctx) { return; }
    LOG_DEBUG("----- STOP DOOM!!");
    auto& pluginInst = PluginImpl::instance();
    s_render_ctx->flag_update_frame = false;
    ::KillTimer(pluginInst.getNppData()._nppHandle, reinterpret_cast<UINT_PTR>(&pluginInst));
    s_render_ctx->RestoreViewSettings();
    s_render_ctx->RestoreDoomViewSettings();
    s_render_ctx->RestoreStatusBar();
    s_render_ctx.reset();
}

void PluginImpl::COMMAND_PauseDOOM()
{
    s_render_ctx->flag_update_frame = false;
}

void PluginImpl::COMMAND_ResumeDOOM()
{
    s_render_ctx->flag_update_frame = true;
}