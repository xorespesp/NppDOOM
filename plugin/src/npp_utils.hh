#pragma once
#include <Windows.h>
#include "npp/PluginInterface.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string>

namespace nppdoom::npp_utils
{
    // None on error.
    // https://npp-user-manual.org/docs/plugin-communication/#2028-nppm-getcurrentscintilla
    inline std::optional<HWND> get_current_scintilla_hwnd(const ::NppData& npp_data)
    {
        int view = -1;
        ::SendMessageW(npp_data._nppHandle, NPPM_GETCURRENTSCINTILLA, 0, reinterpret_cast<LPARAM>(&view));
        switch (view) {
        case 0:  return npp_data._scintillaMainHandle;
        case 1:  return npp_data._scintillaSecondHandle;
        default: return std::nullopt;
        }
    }

    // The current document's language as the status bar shows it.
    inline std::wstring get_current_language_description(const HWND npp_hwnd)
    {
        int lang = 0;
        ::SendMessageW(npp_hwnd, NPPM_GETCURRENTLANGTYPE, 0, reinterpret_cast<LPARAM>(&lang));
        const auto lang_type = static_cast<WPARAM>(lang);
        std::wstring description(static_cast<size_t>(::SendMessageW(npp_hwnd, NPPM_GETLANGUAGEDESC, lang_type, 0)), L'\0');
        ::SendMessageW(npp_hwnd, NPPM_GETLANGUAGEDESC, lang_type, reinterpret_cast<LPARAM>(description.data()));
        return description;
    }

    inline std::filesystem::path get_plugins_config_dir(const HWND npp_hwnd)
    {
        std::array<wchar_t, MAX_PATH> dir{};
        ::SendMessageW(npp_hwnd, NPPM_GETPLUGINSCONFIGDIR, dir.size(), reinterpret_cast<LPARAM>(dir.data()));
        return dir.data();
    }

    // First of `count` indicator ids kept for the caller until Notepad++ exits, none on failure.
    inline std::optional<int> allocate_indicator_ids(const HWND npp_hwnd, const int count)
    {
        int first = 0;
        const bool allocated = ::SendMessageW(npp_hwnd, NPPM_ALLOCATEINDICATOR, static_cast<WPARAM>(count), reinterpret_cast<LPARAM>(&first)) != 0;
        if (!allocated || first <= 0) { return std::nullopt; }
        return first;
    }

} // namespace
