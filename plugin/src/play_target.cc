#include "play_target.hh"
#include "npp/menuCmdID.h"
#include "logger.hh"
#include "npp_utils.hh"

#include <optional>

#include "nppdoom_version.h"

namespace nppdoom
{
    std::unique_ptr<new_tab_target> new_tab_target::open(const ::NppData& npp_data)
    {
        // Ask for the Notepad++ view first, so a failure leaves no empty tab. The new tab opens in this view.
        const std::optional<HWND> npp_view_hwnd = npp_utils::get_current_scintilla_hwnd(npp_data);
        if (!npp_view_hwnd) {
            NPPDOOM_LOG_WARN("NPPM_GETCURRENTSCINTILLA failed");
            return nullptr;
        }

        const HWND npp_hwnd = npp_data._nppHandle;
        /**
         * https://npp-user-manual.org/docs/plugin-communication/#2072nppm_menucommand
         * [2072] NPPM_MENUCOMMAND
         * Calls all possible Notepad++ menu commands.
         *
         * Parameters:
         *
         * wParam [in]    int, must be zero.
         * lParam [in]    int commandID, see menuCmdID.h for all possible values.
         * Return value:  Returns True
         **/
        ::SendMessageW(npp_hwnd, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

        // https://npp-user-manual.org/docs/plugin-communication/#2084nppm_getcurrentbufferid
        const uintptr_t npp_buffer_id = static_cast<uintptr_t>(::SendMessageW(npp_hwnd, NPPM_GETCURRENTBUFFERID, 0, 0));

        /**
         * https://npp-user-manual.org/docs/plugin-communication/#2139nppm_setuntitledname
         * [2139] NPPM_SETUNTITLEDNAME
         * Rename the tab name for an untitled tab.
         *
         * Parameters:
         *
         * wParam [in]    UINT_PTR id - BufferID of the tab.
         * lParam [in]    wchar_t* newName - the desired new name of the tab
         * Return value:  Return TRUE upon success; FALSE upon failure
         **/
        // Name the tab. `NPPM_SETUNTITLEDNAME` needs Notepad++ 8.6.8 or later.
        if (!::SendMessageW(npp_hwnd, NPPM_SETUNTITLEDNAME, static_cast<WPARAM>(npp_buffer_id), reinterpret_cast<LPARAM>(NPPDOOM_NAME_WSTRING))) {
            NPPDOOM_LOG_DEBUG("NPPM_SETUNTITLEDNAME failed, tab keeps its default name");
        }

        const int npp_view = *npp_view_hwnd == npp_data._scintillaSecondHandle ? SUB_VIEW : MAIN_VIEW;
        return std::unique_ptr<new_tab_target>(new new_tab_target(npp_hwnd, *npp_view_hwnd, npp_view, npp_buffer_id));
    }

    new_tab_target::new_tab_target(const HWND npp_hwnd, const HWND npp_view_hwnd, const int npp_view, const uintptr_t npp_buffer_id)
        : _npp_hwnd{ npp_hwnd }
        , _npp_view_hwnd{ npp_view_hwnd }
        , _npp_view{ npp_view }
        , _npp_buffer_id{ npp_buffer_id }
    {}

    HWND new_tab_target::get_npp_view_hwnd() const { return _npp_view_hwnd; }

    HWND new_tab_target::get_canvas_sci_hwnd() const { return _npp_view_hwnd; }

    uintptr_t new_tab_target::get_npp_buffer_id() const { return _npp_buffer_id; }

    // Notepad++ shows and hides the tab itself.
    void new_tab_target::on_npp_buffer_activated(const uintptr_t npp_buffer_id) { _shown = npp_buffer_id == _npp_buffer_id; }

    bool new_tab_target::is_shown() const { return _shown; }

    bool new_tab_target::bring_to_front() { return npp_utils::activate_buffer(_npp_hwnd, _npp_buffer_id, _npp_view); }

} // namespace
