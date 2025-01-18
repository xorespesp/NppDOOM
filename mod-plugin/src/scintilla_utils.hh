#pragma once
#include <Windows.h>

namespace scintilla_utils
{
    static inline void GetFontAspectRatio(
        const HWND hwndScintilla,
        float& widthRatio,
        float& heightRatio)
    {
        const int currStyle = ::SendMessageW(hwndScintilla, SCI_GETSTYLEAT, 0, 0);

        std::array<char, LF_FACESIZE> fontName;
        ::SendMessageW(hwndScintilla, SCI_STYLEGETFONT, currStyle, reinterpret_cast<LPARAM>(fontName.data()));

        HDC hdc = ::GetDC(hwndScintilla);
        HFONT hFont = ::CreateFontA(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, fontName.data()
        );
        HGDIOBJ hOldFont = ::SelectObject(hdc, hFont);

        TEXTMETRICA metric;
        ::GetTextMetricsA(hdc, &metric);

        // https://learn.microsoft.com/en-us/windows/win32/gdi/string-widths-and-heights
        widthRatio = static_cast<float>(metric.tmAveCharWidth) / (metric.tmHeight + metric.tmExternalLeading + metric.tmInternalLeading);
        heightRatio = 1.0f;

        ::SelectObject(hdc, hOldFont);
        ::DeleteObject(hFont);
        ::ReleaseDC(hwndScintilla, hdc);
    }

} // namespace
