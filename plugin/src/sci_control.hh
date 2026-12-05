#pragma once
#include <Windows.h>
#include "npp/Scintilla.h"

#include <bit>
#include <span>
#include <string>
#include <string_view>
#include <utility>

// Scintilla keeps windows and documents apart.
//   window   : shows one document at a time (`SCI_SETDOCPOINTER` swaps it). Holds how it looks:
//              style table, indicator definitions, zoom, scrolling, margins
//   document : can be shown in several windows. Holds what is written:
//              text, style number per byte, indicator values, undo history, read-only state

// Ref: Scintilla 5.3.2 as bundled in Notepad++ 8.4.8
//      https://github.com/notepad-plus-plus/notepad-plus-plus/tree/ac8782db133f3a1b18bfab1c12c7e52b15b8aaaf/scintilla/include (`ScintillaCall.h`, `ScintillaTypes.h`)
namespace nppdoom::npp_utils::sci
{
    using position = ::Sci_Position;
    using line = ::Sci_Position;
    using colour = int;             // 0xBBGGRR
    using colour_alpha = int;       // 0xAABBGGRR

    // Only defines the values the plugin uses.
    enum class line_cache : int { none = SC_CACHE_NONE, caret = SC_CACHE_CARET, page = SC_CACHE_PAGE, document = SC_CACHE_DOCUMENT };
    enum class indent_view : int { none = SC_IV_NONE };
    enum class white_space : int { invisible = SCWS_INVISIBLE };
    enum class edge_visual_style : int { none = EDGE_NONE };
    enum class element : int { caret_line_back = SC_ELEMENT_CARET_LINE_BACK };
    enum class indicator_style : int { full_box = INDIC_FULLBOX };
    enum class indic_flag : int { none = SC_INDICFLAG_NONE, value_fore = SC_INDICFLAG_VALUEFORE };
    enum class alpha : int { opaque = SC_ALPHA_OPAQUE };
    enum class modification_flags : int { none = SC_MOD_NONE };

    // Keys that type into a Scintilla document, edit it or move its caret.
    inline bool is_editing_key(const DWORD vk)
    {
        switch (vk) {
        case VK_BACK: case VK_TAB: case VK_RETURN: case VK_DELETE: case VK_INSERT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
            return true;
        default:
            // NOTE: Dead keys count, as they type with the next key. The cast to `wchar_t` drops their top-bit flag.
            return static_cast<wchar_t>(::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR)) >= L' ';
        }
    }

} // namespace

namespace nppdoom::npp_utils
{
    // A tiny Scintilla control wrapper
    class sci_control final
    {
    public:
        sci_control() = default;
        explicit sci_control(const HWND hwnd) noexcept { this->attach(hwnd); }

        void attach(const HWND hwnd) noexcept
        {
            _hwnd = hwnd;
            _direct_fn = std::bit_cast<::SciFnDirect>(::SendMessageW(hwnd, SCI_GETDIRECTFUNCTION, 0, 0));
            _direct_ptr = static_cast<::sptr_t>(::SendMessageW(hwnd, SCI_GETDIRECTPOINTER, 0, 0));
        }

        // Calls after this do nothing and return 0.
        HWND detach() noexcept
        {
            _direct_fn = nullptr;
            _direct_ptr = 0;
            return std::exchange(_hwnd, nullptr);
        }

        HWND get_hwnd() const noexcept { return _hwnd; }
        bool is_attached() const noexcept { return _direct_fn != nullptr; }

        //
        // Document
        //
        sci::position get_length() const noexcept { return this->_send(SCI_GETLENGTH); }
        void* get_doc_pointer() const noexcept { return reinterpret_cast<void*>(this->_send(SCI_GETDOCPOINTER)); }
        void set_read_only(const bool read_only) const noexcept { this->_send(SCI_SETREADONLY, read_only); }
        // Belongs to the document, not the window.
        void set_undo_collection(const bool collect_undo) const noexcept { this->_send(SCI_SETUNDOCOLLECTION, collect_undo); }
        void empty_undo_buffer() const noexcept { this->_send(SCI_EMPTYUNDOBUFFER); }
        sci::modification_flags get_mod_event_mask() const noexcept { return static_cast<sci::modification_flags>(this->_send(SCI_GETMODEVENTMASK)); }
        // A change is notified when any of its flags is in the mask.
        void set_mod_event_mask(const sci::modification_flags mask) const noexcept { this->_send(SCI_SETMODEVENTMASK, static_cast<::uptr_t>(mask)); }

        //
        // Target
        // Text is bytes, and indicators on the text a replacement covers don't survive it.
        //
        // NOTE: An `end` past the document end makes the replacement insert without deleting anything.
        void set_target_range(const sci::position start, const sci::position end) const noexcept { this->_send(SCI_SETTARGETRANGE, static_cast<::uptr_t>(start), end); }
        void target_whole_document() const noexcept { this->_send(SCI_TARGETWHOLEDOCUMENT); }
        sci::position replace_target(const std::string_view text) const noexcept { return this->_send(SCI_REPLACETARGET, text.size(), reinterpret_cast<::sptr_t>(text.data())); }
        // NOTE: Needs Scintilla 5.3.2, before which the message is unknown and answers 0.
        // https://www.scintilla.org/ScintillaDoc.html#SCI_REPLACETARGETMINIMAL
        sci::position replace_target_minimal(const std::string_view text) const noexcept { return this->_send(SCI_REPLACETARGETMINIMAL, text.size(), reinterpret_cast<::sptr_t>(text.data())); }

        //
        // Styling
        // Style definitions belong to the window, shared by every document in it.
        //
        void start_styling(const sci::position start) const noexcept { this->_send(SCI_STARTSTYLING, static_cast<::uptr_t>(start)); }
        // NOTE: Style bytes are read unsigned, so styles above 127 work.
        void set_styling_ex(const std::span<const char> styles) const noexcept { this->_send(SCI_SETSTYLINGEX, styles.size(), reinterpret_cast<::sptr_t>(styles.data())); }
        std::string style_get_font(const int style) const
        {
            std::string font(static_cast<size_t>(this->_send(SCI_STYLEGETFONT, static_cast<::uptr_t>(style))), '\0');
            this->_send(SCI_STYLEGETFONT, static_cast<::uptr_t>(style), reinterpret_cast<::sptr_t>(font.data()));
            return font;
        }
        void style_set_font(const int style, const char* const font_name) const noexcept { this->_send(SCI_STYLESETFONT, static_cast<::uptr_t>(style), reinterpret_cast<::sptr_t>(font_name)); }
        int style_get_size_fractional(const int style) const noexcept { return static_cast<int>(this->_send(SCI_STYLEGETSIZEFRACTIONAL, static_cast<::uptr_t>(style))); }
        void style_set_size_fractional(const int style, const int size_hundredth_points) const noexcept { this->_send(SCI_STYLESETSIZEFRACTIONAL, static_cast<::uptr_t>(style), size_hundredth_points); }
        sci::colour style_get_fore(const int style) const noexcept { return static_cast<sci::colour>(this->_send(SCI_STYLEGETFORE, static_cast<::uptr_t>(style))); }
        sci::colour style_get_back(const int style) const noexcept { return static_cast<sci::colour>(this->_send(SCI_STYLEGETBACK, static_cast<::uptr_t>(style))); }
        void style_set_fore(const int style, const sci::colour fore) const noexcept { this->_send(SCI_STYLESETFORE, static_cast<::uptr_t>(style), fore); }
        void style_set_back(const int style, const sci::colour back) const noexcept { this->_send(SCI_STYLESETBACK, static_cast<::uptr_t>(style), back); }
        void style_set_eol_filled(const int style, const bool eol_filled) const noexcept { this->_send(SCI_STYLESETEOLFILLED, static_cast<::uptr_t>(style), eol_filled); }

        //
        // Indicators
        //
        void set_indicator_current(const int indicator) const noexcept { this->_send(SCI_SETINDICATORCURRENT, static_cast<::uptr_t>(indicator)); }
        // With `sci::indic_flag::value_fore` the low 24 bits are the colour, 0xBBGGRR. Black needs `SC_INDICVALUEBIT`, as 0 draws nothing.
        void set_indicator_value(const int value) const noexcept { this->_send(SCI_SETINDICATORVALUE, static_cast<::uptr_t>(value)); }
        void indicator_fill_range(const sci::position start, const sci::position length) const noexcept { this->_send(SCI_INDICATORFILLRANGE, static_cast<::uptr_t>(start), length); }
        void indicator_clear_range(const sci::position start, const sci::position length) const noexcept { this->_send(SCI_INDICATORCLEARRANGE, static_cast<::uptr_t>(start), length); }
        void indic_set_style(const int indicator, const sci::indicator_style style) const noexcept { this->_send(SCI_INDICSETSTYLE, static_cast<::uptr_t>(indicator), static_cast<::sptr_t>(style)); }
        void indic_set_flags(const int indicator, const sci::indic_flag flags) const noexcept { this->_send(SCI_INDICSETFLAGS, static_cast<::uptr_t>(indicator), static_cast<::sptr_t>(flags)); }
        void indic_set_alpha(const int indicator, const sci::alpha alpha) const noexcept { this->_send(SCI_INDICSETALPHA, static_cast<::uptr_t>(indicator), static_cast<::sptr_t>(alpha)); }
        void indic_set_outline_alpha(const int indicator, const sci::alpha alpha) const noexcept { this->_send(SCI_INDICSETOUTLINEALPHA, static_cast<::uptr_t>(indicator), static_cast<::sptr_t>(alpha)); }
        void indic_set_under(const int indicator, const bool under) const noexcept { this->_send(SCI_INDICSETUNDER, static_cast<::uptr_t>(indicator), under); }

        //
        // Window decorations
        // Shared by every document in the window.
        //
        sci::white_space get_view_ws() const noexcept { return static_cast<sci::white_space>(this->_send(SCI_GETVIEWWS)); }
        void set_view_ws(const sci::white_space view_ws) const noexcept { this->_send(SCI_SETVIEWWS, static_cast<::uptr_t>(view_ws)); }
        bool get_view_eol() const noexcept { return this->_send(SCI_GETVIEWEOL) != 0; }
        void set_view_eol(const bool visible) const noexcept { this->_send(SCI_SETVIEWEOL, visible); }
        sci::edge_visual_style get_edge_mode() const noexcept { return static_cast<sci::edge_visual_style>(this->_send(SCI_GETEDGEMODE)); }
        void set_edge_mode(const sci::edge_visual_style edge_mode) const noexcept { this->_send(SCI_SETEDGEMODE, static_cast<::uptr_t>(edge_mode)); }
        sci::indent_view get_indentation_guides() const noexcept { return static_cast<sci::indent_view>(this->_send(SCI_GETINDENTATIONGUIDES)); }
        void set_indentation_guides(const sci::indent_view indent_view) const noexcept { this->_send(SCI_SETINDENTATIONGUIDES, static_cast<::uptr_t>(indent_view)); }
        bool get_element_is_set(const sci::element element) const noexcept { return this->_send(SCI_GETELEMENTISSET, static_cast<::uptr_t>(element)) != 0; }
        sci::colour_alpha get_element_colour(const sci::element element) const noexcept { return static_cast<sci::colour_alpha>(this->_send(SCI_GETELEMENTCOLOUR, static_cast<::uptr_t>(element))); }
        void set_element_colour(const sci::element element, const sci::colour_alpha colour) const noexcept { this->_send(SCI_SETELEMENTCOLOUR, static_cast<::uptr_t>(element), colour); }
        void reset_element_colour(const sci::element element) const noexcept { this->_send(SCI_RESETELEMENTCOLOUR, static_cast<::uptr_t>(element)); }

        //
        // Layout and scrolling
        //
        sci::line_cache get_layout_cache() const noexcept { return static_cast<sci::line_cache>(this->_send(SCI_GETLAYOUTCACHE)); }
        void set_layout_cache(const sci::line_cache cache_mode) const noexcept { this->_send(SCI_SETLAYOUTCACHE, static_cast<::uptr_t>(cache_mode)); }
        sci::line get_first_visible_line() const noexcept { return this->_send(SCI_GETFIRSTVISIBLELINE); }
        void set_first_visible_line(const sci::line display_line) const noexcept { this->_send(SCI_SETFIRSTVISIBLELINE, static_cast<::uptr_t>(display_line)); }
        void set_x_offset(const int x_offset) const noexcept { this->_send(SCI_SETXOFFSET, static_cast<::uptr_t>(x_offset)); }
        sci::line lines_on_screen() const noexcept { return this->_send(SCI_LINESONSCREEN); }
        int get_zoom() const noexcept { return static_cast<int>(this->_send(SCI_GETZOOM)); }
        int text_width(const int style, const char* const text) const noexcept { return static_cast<int>(this->_send(SCI_TEXTWIDTH, static_cast<::uptr_t>(style), reinterpret_cast<::sptr_t>(text))); }
        int text_height(const sci::line line_number) const noexcept { return static_cast<int>(this->_send(SCI_TEXTHEIGHT, static_cast<::uptr_t>(line_number))); }
        int get_margins() const noexcept { return static_cast<int>(this->_send(SCI_GETMARGINS)); }
        int get_margin_width_n(const int margin) const noexcept { return static_cast<int>(this->_send(SCI_GETMARGINWIDTHN, static_cast<::uptr_t>(margin))); }
        int get_margin_left() const noexcept { return static_cast<int>(this->_send(SCI_GETMARGINLEFT)); }
        int get_margin_right() const noexcept { return static_cast<int>(this->_send(SCI_GETMARGINRIGHT)); }

    private:
        ::sptr_t _send(const unsigned int msg, const ::uptr_t wparam = 0, const ::sptr_t lparam = 0) const noexcept
        {
            if (!_direct_fn) { return 0; }
            return _direct_fn(_direct_ptr, msg, wparam, lparam);
        }

    private:
        HWND _hwnd{ nullptr };
        ::SciFnDirect _direct_fn{ nullptr };
        ::sptr_t _direct_ptr{ 0 };
    };

} // namespace
