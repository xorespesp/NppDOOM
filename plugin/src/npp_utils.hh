#pragma once
#include <Windows.h>
#include "npp/PluginInterface.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

// Notepad++ terms:
//   view      one of the two Scintilla windows Notepad++ edits in (main, sub). Shows the document of its active tab.
//   Buffer    Notepad++'s wrapper of one document. Adds the file path, encoding and language.
//   BufferID  address of a `Buffer`, the id Notepad++ messages use. A tab cloned to the other view keeps the same one.
// NOTE: Activating a tab sets the view's styles and lexer and the document's read-only state again.

namespace nppdoom::npp_utils
{
    // None on error.
    inline std::optional<HWND> get_current_scintilla_hwnd(const ::NppData& npp_data)
    {
        int view = -1;
        /**
         * https://npp-user-manual.org/docs/plugin-communication/#2028nppm_getcurrentscintilla
         * [2028] NPPM_GETCURRENTSCINTILLA
         * Retrieves the current Scintilla view
         *
         * Parameters:
         *
         * wParam [in]    int, must be zero.
         * lParam [out]   int * currentEdit, pointer to the buffer receiving the current view.
         *                The returned value can be one of the following:
         *                   0   The main view
         *                   1   The second view
         *                  -1   In case of an error
         * Return value:  Returns always True
         **/
        ::SendMessageW(npp_data._nppHandle, NPPM_GETCURRENTSCINTILLA, 0, reinterpret_cast<LPARAM>(&view));
        switch (view) {
        case 0:  return npp_data._scintillaMainHandle;
        case 1:  return npp_data._scintillaSecondHandle;
        default: return std::nullopt;
        }
    }

    // Activates the tab that holds the buffer. A buffer open in both views is activated in `priority_view`. (`MAIN_VIEW` or `SUB_VIEW`)
    // Returns `false` when no tab holds it.
    inline bool activate_buffer(const HWND npp_hwnd, const uintptr_t buffer_id, const int priority_view)
    {
        /**
         * https://npp-user-manual.org/docs/plugin-communication/#2081nppm_getposfrombufferid
         * [2081] NPPM_GETPOSFROMBUFFERID
         * Gets 0-based document viewIndex and docIndex from given buffer ID, encoded as a single 32-bit integer:
         * The 30 lowest bits of the return value are the docIndex.
         * Bit 30 indicates which viewIndex has the buffer (0 for main view, 1 for secondary view).
         *
         * Parameters:
         * 
         * wParam [in]    UINT_PTR bufferID
         * lParam [in]    int priorityView, which must be either 0 (main view) or 1 (secondary view).
         *                It will search the chosen view first, but if the given bufferID cannot be found in the chosen view, the other view will also be searched.
         * Return value:  Returns -1 if bufferID doesn’t exist, else returns the encoded viewIndex and docIndex.
         **/

        // The view is in the top 2 bits and the tab index in the other 30.
        const int pos = static_cast<int>(::SendMessageW(npp_hwnd, NPPM_GETPOSFROMBUFFERID, static_cast<WPARAM>(buffer_id), priority_view));
        if (pos == -1) { return false; }

        /**
         * https://npp-user-manual.org/docs/plugin-communication/#2052nppm_activatedoc
         * [2052] NPPM_ACTIVATEDOC
         * Switches to the document by the given viewIndex and docIndex.
         *
         * Parameters:
         *
         * wParam [in]    int viewIndex, which must be either 0 (main view) or 1 (secondary view).
         * lParam [in]    int docIndex, a 0-based index which indicates which document to activate from the selected view’s list of documents.
         * Return value:  Returns True
         **/
        ::SendMessageW(npp_hwnd, NPPM_ACTIVATEDOC, static_cast<WPARAM>((pos >> 30) & 0x3), static_cast<LPARAM>(pos & 0x3FFFFFFF));
        return true;
    }

    // The current document's language as the status bar shows it.
    inline std::wstring get_current_language_description(const HWND npp_hwnd)
    {
        int lang_type_id = 0;   // a `LangType` value
        ::SendMessageW(npp_hwnd, NPPM_GETCURRENTLANGTYPE, 0, reinterpret_cast<LPARAM>(&lang_type_id));

        std::wstring lang_desc(static_cast<size_t>(::SendMessageW(npp_hwnd, NPPM_GETLANGUAGEDESC, static_cast<WPARAM>(lang_type_id), 0)), L'\0');
        ::SendMessageW(npp_hwnd, NPPM_GETLANGUAGEDESC, static_cast<WPARAM>(lang_type_id), reinterpret_cast<LPARAM>(lang_desc.data()));
        return lang_desc;
    }

    inline std::filesystem::path get_plugins_config_dir(const HWND npp_hwnd)
    {
        const auto length = static_cast<size_t>(::SendMessageW(npp_hwnd, NPPM_GETPLUGINSCONFIGDIR, 0, 0));
        std::wstring dir(length, L'\0');
        ::SendMessageW(npp_hwnd, NPPM_GETPLUGINSCONFIGDIR, length + 1, reinterpret_cast<LPARAM>(dir.data()));
        return dir;
    }

    // First of `count` indicator ids kept for the caller until Notepad++ exits, none on failure.
    inline std::optional<int> allocate_indicator_ids(const HWND npp_hwnd, const int count)
    {
        int first = 0;
        /**
         * https://npp-user-manual.org/docs/plugin-communication/#2137nppm_allocateindicator
         * [2137] NPPM_ALLOCATEINDICATOR
         * Obtains a number of consecutive indicator IDs dynamically, with the guarantee of these IDs not clashing with Notepad++'s own internal indicator usage,
         * nor usage by any other plugins that use this API to allocate their needed indicators.
         *
         * Parameters:
         *
         * wParam [in]    int, numberOfIndicators.
         * lParam [out]   int, pointer to firstIndicatorID.
         * Return value:  Returns 0 on failure, nonzero on success
         *
         * If successful, (*firstIndicatorID)+0 thru (*firstIndicatorID)+numberOfIndicators-1 are the indicator numbers
         * that have been set as reserved for use by the caller.
         **/
        const bool allocated = ::SendMessageW(npp_hwnd, NPPM_ALLOCATEINDICATOR, static_cast<WPARAM>(count), reinterpret_cast<LPARAM>(&first)) != 0;
        if (!allocated || first <= 0) { return std::nullopt; }
        return first;
    }

} // namespace
