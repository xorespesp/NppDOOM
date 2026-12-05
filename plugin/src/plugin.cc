#include "plugin.hh"
#include "npp/menuCmdID.h"
#include "doom_session.hh"
#include "exception_guard.hh"
#include "iwad_source.hh"
#include "key_router.hh"
#include "logger.hh"
#include "npp_utils.hh"
#include "resource.h"
#include "utils.hh"

#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <Windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include "nppdoom_version.h"

namespace nppdoom
{
    namespace
    {
        std::filesystem::path get_config_folder(const HWND npp)
        {
            return npp_utils::get_plugins_config_dir(npp) / NPPDOOM_NAME_WSTRING;
        }

        std::filesystem::path get_plugin_folder()
        {
            return utils::get_current_module_image_path().parent_path();
        }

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
            switch (msg) {
            case WM_INITDIALOG:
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
                // NOTE: `lparam` of `WM_INITDIALOG` is the Notepad++ window.
                ::SendMessageW(reinterpret_cast<HWND>(lparam), NPPM_DARKMODESUBCLASSANDTHEME,
                    static_cast<WPARAM>(NppDarkMode::dmfInit), reinterpret_cast<LPARAM>(dialog));
                ::SetFocus(::GetDlgItem(dialog, IDOK));
                return FALSE;    // focus set above
            case WM_NOTIFY: {
                const auto& link = *reinterpret_cast<const NMLINK*>(lparam);
                if (link.hdr.code != NM_CLICK && link.hdr.code != NM_RETURN) { break; }
                kGlobalExceptionGuard.invoke("about link", [&] {
                    const std::wstring target = link.hdr.idFrom == IDC_ABOUT_LICENSE
                        ? (get_plugin_folder() / L"licenses").wstring()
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

    // Runs a menu command, then handles any stop or error it caused.
    // A failure before DOOM runs has no frame timer to handle it.
    template <void (plugin::*Command)()>
    void plugin::_wrap_menu_command() noexcept
    {
        plugin& self = instance();
        self._unreported_error.reset();
        kGlobalExceptionGuard.invoke("menu command", [&self] { (self.*Command)(); });
        if (self._run && self._run->session.stop_requested()) {
            kGlobalExceptionGuard.invoke("menu command", [&self] { self.command_stop_doom(); });
        }
        if (self._unreported_error) {
            kGlobalExceptionGuard.invoke("menu command", [&self] {
                const std::wstring text = NPPDOOM_NAME_WSTRING L" failed.\n\n" + *self._unreported_error;
                ::MessageBoxW(self._npp_data._nppHandle, text.c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
            });
            self._unreported_error.reset();
        }
    }

    // `WH_KEYBOARD` hook procedure on the Notepad++ UI thread. (not the global `WH_KEYBOARD_LL`)
    // https://learn.microsoft.com/windows/win32/winmsg/keyboardproc
    LRESULT CALLBACK plugin::_key_hook_proc(
        const int code,
        const WPARAM wparam,
        const LPARAM lparam) noexcept
    try
    {
        // NOTE: `HC_NOREMOVE` reports a key a peek left in the queue, and the same key comes again with `HC_ACTION`.
        if (code == HC_ACTION)
        {
            // https://learn.microsoft.com/windows/win32/winmsg/keyboardproc#lparam-in
            // https://learn.microsoft.com/windows/win32/inputdev/about-keyboard-input#keystroke-message-flags
            const WORD vk = LOWORD(wparam);
            const WORD key_flags = HIWORD(lparam);
            const WORD repeat_count = LOWORD(lparam);                              // above 1 when keydowns were combined
            const bool is_extended_key = (key_flags & KF_EXTENDED) == KF_EXTENDED; // 0xE0 scancode prefix
            const bool was_key_down = (key_flags & KF_REPEAT) == KF_REPEAT;        // set on autorepeat
            const bool is_key_released = (key_flags & KF_UP) == KF_UP;             // set on keyup

            plugin& self = instance();
            doom_session* const session = self._run ? &self._run->session : nullptr;
            const bool handled = self._key_router.process_key_event(vk, is_key_released, was_key_down, session);

            if (handled)
            {
                NPPDOOM_LOG_TRACE("{}() : HANDLE {} (vk 0x{:X}, extended {:d}, repeat {})"
                    , __func__
                    , (is_key_released) ? "KEYUP" : "KEYDOWN"
                    , vk
                    , is_extended_key
                    , repeat_count
                );

                return 1;   // block the key
            }
        }

        return ::CallNextHookEx(instance()._key_hook.get(), code, wparam, lparam);
    }
    catch (...)
    {
        kGlobalExceptionGuard.report_exception("key hook", std::current_exception());
        return ::CallNextHookEx(instance()._key_hook.get(), code, wparam, lparam);   // the key goes on to Notepad++
    }

    void CALLBACK plugin::_frame_timer_proc(HWND, UINT, UINT_PTR, DWORD) noexcept
    {
        kGlobalExceptionGuard.invoke("frame timer", [] {
            plugin& self = instance();
            if (!self._run) { return; }
            doom_session& session = self._run->session;
            // An exception guard asked for a stop. Do it even while paused.
            if (session.stop_requested()) {
                self.command_stop_doom();
                return;
            }
            // Release DOOM's keys when it loses focus, so auto-repeat doesn't reach a menu or another window.
            if (!session.is_focused()) {
                self._key_router.drop_doom_strokes(session);
            }
            if (!session.tick()) {
                // DOOM quit, or a stop was requested.
                self.command_stop_doom();
            }
        });
    }

    void plugin::on_module_attach(HINSTANCE dll_instance)
    {
        _dll_instance = dll_instance;
    }

    void plugin::on_module_detach()
    { }

    void plugin::init()
    {
        NPPDOOM_LOG_DEBUG("{} ENTER", __func__);

        this->_register_menu_command(0, L"Run DOOM", &_wrap_menu_command<&plugin::command_start_doom>, false, nullptr);
        this->_register_menu_command(1, L"Open IWAD Folder...", &_wrap_menu_command<&plugin::command_open_iwad_folder>, false, nullptr);
        this->_register_menu_separator(2);
        this->_register_menu_command(3, L"About...", &_wrap_menu_command<&plugin::command_about>, false, nullptr);

        // Set the hook after the menu, so the menu works even if this fails.
        _key_hook.reset(::SetWindowsHookExW(WH_KEYBOARD, _key_hook_proc, _dll_instance, ::GetCurrentThreadId()));
        if (!_key_hook) {
            NPPDOOM_LOG_WARN("SetWindowsHookExW failed (last err = {})", ::GetLastError());
        }
    }

    void plugin::shutdown()
    {
        NPPDOOM_LOG_DEBUG("{} ENTER", __func__);

        _key_hook.reset();
        if (!_run) { return; }
        
        _run->session.detach_view(); // Notepad++ is about to destroy its views, maybe while a tick is still drawing into one.
        if (_run->session.try_stop()) {
            _run.reset();
        } else {
            _run->session.request_stop();      // inside a tick or another stop, the reset would destroy the session under it
        }
    }

    LRESULT plugin::process_npp_message([[maybe_unused]] UINT msg, [[maybe_unused]] WPARAM wparam, [[maybe_unused]] LPARAM lparam)
    {
        return TRUE;
    }

    void plugin::process_npp_notification(const ::SCNotification& notify)
    {
        switch (notify.nmhdr.code) {
        case NPPN_BUFFERACTIVATED:
        {
            /**
             * https://npp-user-manual.org/docs/plugin-communication/#1010nppn_bufferactivated
             * [1010] NPPN_BUFFERACTIVATED
             * To notify plugins that a buffer was activated (put to foreground).
             *
             * Fields:
             *
             * code:          NPPN_BUFFERACTIVATED
             * hwndFrom:      hwndNpp
             * idFrom:        BufferID
             **/

            const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
            const uintptr_t buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

            NPPDOOM_LOG_DEBUG("\tNPPN_BUFFERACTIVATED (BufferID {:X}, NppHwnd {})"
                , buffer_id
                , static_cast<const void*>(npp_hwnd)
            );

            if (_run) {
                if (_run->session.get_canvas_buffer_id() == buffer_id) {
                    _run->session.resume();
                } else {
                    _key_router.drop_doom_strokes(_run->session);
                    _run->session.pause();
                }
            }

            break;
        }
        case NPPN_FILECLOSED:
        {
            /**
             * https://npp-user-manual.org/docs/plugin-communication/#1005nppn_fileclosed
             * [1005] NPPN_FILECLOSED
             * To notify plugins that the file that used to be referenced by BufferID has been closed
             *
             * Fields:
             *
             * code:          NPPN_FILECLOSED
             * hwndFrom:      hwndNpp
             * idFrom:        BufferID
             *
             * Usage Note: By the time this notification is handled, the file that used to be referenced by BufferID is no longer available
             * (unless the same file was open in both Views, for example by having been cloned to the other View).
             * If the plugin needs to do any processing regarding the actual file that was closed (including getting its path or other meta-information),
             * the plugin will need to respond to NPPN_FILEBEFORECLOSE and store the information; it can then use that stored information while handling this notification.
             **/

            const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
            const uintptr_t buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

            NPPDOOM_LOG_DEBUG("\tNPPN_FILECLOSED (BufferID {:X}, NppHwnd {})"
                , buffer_id
                , static_cast<const void*>(npp_hwnd)
            );

            if (_run && _run->session.get_canvas_buffer_id() == buffer_id) {
                this->command_stop_doom();
            }

            break;
        }
        case NPPN_LANGCHANGED:
        case NPPN_WORDSTYLESUPDATED:
        case NPPN_DARKMODECHANGED:
        {
            if (_run) {
                _run->session.reapply_view_settings();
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

    void plugin::command_open_iwad_folder()
    {
        const HWND npp = _npp_data._nppHandle;
        const std::filesystem::path folder = get_config_folder(npp);
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        // NOTE: `ShellExecuteW` returns a value above 32 on success, not a module handle.
        if (ec || reinterpret_cast<INT_PTR>(::ShellExecuteW(npp, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
            NPPDOOM_LOG_WARN(L"couldn't open {}", folder.native());
            ::MessageBoxW(npp, (NPPDOOM_NAME_WSTRING L" couldn't open " + folder.wstring()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
        }
    }

    void plugin::command_start_doom()
    {
        // Only one DOOM runs at a time, so show its tab instead. (`NPPN_BUFFERACTIVATED` then resumes it)
        const bool is_already_running = _run.has_value();
        if (is_already_running) {
            const doom_session& session = _run->session;
            const bool is_tab_shown = npp_utils::activate_buffer(
                _npp_data._nppHandle, 
                session.get_canvas_buffer_id(), 
                session.get_view_hwnd() == _npp_data._scintillaSecondHandle ? SUB_VIEW : MAIN_VIEW // canvas_view
            );
            if (!is_tab_shown) {
                NPPDOOM_LOG_WARN("no tab holds the DOOM canvas");
            }
            return;
        }

        NPPDOOM_LOG_INFO("----- START DOOM!!");

        const HWND npp = _npp_data._nppHandle;
        const std::filesystem::path plugin_folder = get_plugin_folder();
        const iwad_search_folders iwad_folders{ get_config_folder(npp), plugin_folder };
        NPPDOOM_LOG_DEBUG(L"plugin folder = {}", plugin_folder.native());

        // Find the IWAD before opening a new tab, so a missing IWAD doesn't leave an empty tab.
        std::optional<iwad_source> iwad;
        // Show a clearer message than the generic one.
        try {
            iwad = find_iwad(iwad_folders);
        }
        catch (const std::exception& e) {
            NPPDOOM_LOG_WARN("IWAD setup failed: {}", e.what());
            ::MessageBoxW(npp, NPPDOOM_NAME_WSTRING L" couldn't prepare its IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            return;
        }
        if (!iwad) {
            ::MessageBoxW(npp, NPPDOOM_NAME_WSTRING L" couldn't unpack its built-in IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            return;
        }
        NPPDOOM_LOG_INFO(L"IWAD = {}", iwad->get_name());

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
        ::SendMessageW(npp, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

        // https://npp-user-manual.org/docs/plugin-communication/#2084nppm_getcurrentbufferid
        const uintptr_t canvas_buffer_id = static_cast<uintptr_t>(::SendMessageW(npp, NPPM_GETCURRENTBUFFERID, 0, 0));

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
        if (!::SendMessageW(npp, NPPM_SETUNTITLEDNAME, static_cast<WPARAM>(canvas_buffer_id), reinterpret_cast<LPARAM>(NPPDOOM_NAME_WSTRING))) {
            NPPDOOM_LOG_DEBUG("NPPM_SETUNTITLEDNAME failed, tab keeps its default name");
        }

        const std::optional<HWND> view_hwnd = npp_utils::get_current_scintilla_hwnd(_npp_data);
        if (!view_hwnd) {
            NPPDOOM_LOG_WARN("NPPM_GETCURRENTSCINTILLA failed");
            return;
        }

        try {
            _run.emplace(
                doom_session::options{
                    .npp_hwnd = npp,
                    .view_hwnd = *view_hwnd,
                    .canvas_buffer_id = canvas_buffer_id,
                    .engine_module_path = plugin_folder / "MJDOOM.dll",
                    .engine_config_dir = iwad_folders.config / "mjdoom",
                },
                std::move(*iwad)
            );
        }
        catch (const std::exception& e) {
            NPPDOOM_LOG_WARN("DOOM failed to start: {}", e.what());
            ::MessageBoxW(npp, utils::string::ansi_to_wide(e.what()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
            return;
        }
    }

    void plugin::command_stop_doom()
    {
        if (!_run) { return; }
        doom_session& session = _run->session;
        // Inside a tick or another stop, the session can't be destroyed yet, so the stop finishes after that one returns.
        if (!session.try_stop()) {
            session.request_stop();
            return;
        }
        NPPDOOM_LOG_INFO("----- STOP DOOM!!");
        kGlobalExceptionGuard.invoke("stop", [this, &session] { _key_router.drop_doom_strokes(session); });
        const std::optional<std::wstring> stop_error = session.take_error();
        _run.reset();
        // NOTE: Show the error only after cleanup. (the message box runs a message loop that must not reach a half-stopped DOOM)
        if (stop_error) {
            ::MessageBoxW(_npp_data._nppHandle, (L"DOOM stopped with an error.\n\n" + *stop_error).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
        }
    }

    void plugin::command_pause_doom()
    {
        if (!_run) { return; }
        _key_router.drop_doom_strokes(_run->session);
        _run->session.pause();
    }

    void plugin::command_resume_doom()
    {
        if (_run) { _run->session.resume(); }
    }

    void plugin::command_about()
    {
        NPPDOOM_LOG_DEBUG("{} ENTER", __func__);
        const INITCOMMONCONTROLSEX controls{ sizeof(INITCOMMONCONTROLSEX), ICC_LINK_CLASS };    // for the SysLink controls
        ::InitCommonControlsEx(&controls);
        if (::DialogBoxParamW(_dll_instance, MAKEINTRESOURCEW(IDD_ABOUT), _npp_data._nppHandle,
                &about_dialog_proc, reinterpret_cast<LPARAM>(_npp_data._nppHandle)) == -1) {
            NPPDOOM_LOG_WARN("DialogBoxParamW failed (last err = {})", ::GetLastError());
        }
    }

    // exception_guard.hh
    void global_exception_guard_handler(const std::string_view where, const std::string_view what) noexcept
    {
        plugin& self = plugin::instance();
        if (self._run) { self._run->session.request_stop(); }
        try {
            std::wstring reason = std::format(L"Plugin error in {}: {}", utils::string::ansi_to_wide(where), utils::string::ansi_to_wide(what));
            if (!self._run) { self._unreported_error = std::move(reason); }
            else { self._run->session.request_stop(std::move(reason)); }
        }
        catch (...) {}
    }

} // namespace
