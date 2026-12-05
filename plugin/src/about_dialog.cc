#include "about_dialog.hh"
#include "npp/PluginInterface.h"
#include "exception_guard.hh"
#include "logger.hh"
#include "resource.h"

#include <string>
#include <commctrl.h>
#include <shellapi.h>

namespace nppdoom
{
    namespace
    {
        void center_syslink(const HWND dialog, const int id) noexcept
        {
            const HWND link = ::GetDlgItem(dialog, id);
            RECT room{};
            ::GetWindowRect(link, &room);
            ::MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&room), 2);
            SIZE ideal{};
            ::SendMessageW(link, LM_GETIDEALSIZE, static_cast<WPARAM>(room.right - room.left), reinterpret_cast<LPARAM>(&ideal));
            const int x = room.left + (room.right - room.left - ideal.cx) / 2;
            ::SetWindowPos(link, nullptr, x, room.top, ideal.cx, room.bottom - room.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }

        INT_PTR CALLBACK about_dialog_proc(const HWND dialog, const UINT msg, const WPARAM wparam, const LPARAM lparam) noexcept
        {
            const auto* opts = reinterpret_cast<const about_dialog_options*>(::GetWindowLongPtrW(dialog, DWLP_USER));
            switch (msg) {
            case WM_INITDIALOG:
                opts = reinterpret_cast<const about_dialog_options*>(lparam);
                ::SetWindowLongPtrW(dialog, DWLP_USER, lparam);
                ::SetDlgItemTextW(dialog, IDC_ABOUT_BUILD, L"Build time: " __DATE__ L", " __TIME__);
                center_syslink(dialog, IDC_ABOUT_HOMEPAGE);
                center_syslink(dialog, IDC_ABOUT_LICENSE);
                /**
                 * https://npp-user-manual.org/docs/plugin-communication/#2136nppm_darkmodesubclassandtheme
                 * [2136] NPPM_DARKMODESUBCLASSANDTHEME
                 * Add support for generic dark mode.
                 *
                 * Parameters:
                 *
                 * wParam [in]    ULONG dmFlags : values in namespace NppDarkMode
                 *                  dmfInit           Standard flags for main parent after its children are initialized.
                 *                  dmfHandleChange   Standard flags for main parent usually used in NPPN_DARKMODECHANGED.
                 * lParam [in]    HWND pluginWindowHandle,
                 * Return value:  Returns succesful combinations of flags.
                 *
                 * It is important for the message to be sent after controls are initialized, otherwise it may not affect all controls correctly.
                 **/
                // Takes Notepad++'s dark mode. Versions without this message leave the dialog light.
                ::SendMessageW(opts->npp_hwnd,
                    NPPM_DARKMODESUBCLASSANDTHEME,
                    static_cast<WPARAM>(NppDarkMode::dmfInit), reinterpret_cast<LPARAM>(dialog)
                );
                ::SetFocus(::GetDlgItem(dialog, IDOK));
                return FALSE;    // focus set above
            case WM_NOTIFY: {
                const auto& link = *reinterpret_cast<const NMLINK*>(lparam);
                if (!opts || (link.hdr.code != NM_CLICK && link.hdr.code != NM_RETURN)) { break; }
                kGlobalExceptionGuard.invoke("about link", [&] {
                    const std::wstring target = link.hdr.idFrom == IDC_ABOUT_LICENSE
                        ? opts->licenses_folder.wstring()
                        : std::wstring(link.item.szUrl);
                    if (reinterpret_cast<INT_PTR>(::ShellExecuteW(dialog, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
                        NPPDOOM_LOG_WARN(L"couldn't open {}", target);
                    }
                });
                return TRUE;
            }
            case WM_COMMAND:
                if (LOWORD(wparam) == IDOK || LOWORD(wparam) == IDCANCEL) {
                    ::EndDialog(dialog, 0);
                    return TRUE;
                }
                break;
            default:
                break;
            }
            return FALSE;
        }

    } // namespace

    void show_about_dialog(const about_dialog_options& opts)
    {
        const INITCOMMONCONTROLSEX controls{ sizeof(INITCOMMONCONTROLSEX), ICC_LINK_CLASS };    // for the SysLink controls
        ::InitCommonControlsEx(&controls);
        if (::DialogBoxParamW(opts.dll_instance, MAKEINTRESOURCEW(IDD_ABOUT), opts.npp_hwnd,
                &about_dialog_proc, reinterpret_cast<LPARAM>(&opts)) == -1) {
            NPPDOOM_LOG_WARN("DialogBoxParamW failed (last err = {})", ::GetLastError());
        }
    }

} // namespace
