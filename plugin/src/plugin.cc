#include "plugin.hh"
#include "npp/menuCmdID.h"
#include "doom_session.hh"
#include "iwad_source.hh"
#include "key_router.hh"
#include "logger.hh"
#include "npp_utils.hh"
#include "utils.hh"

#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <Windows.h>
#include <shellapi.h>

#include "nppdoom_version.h"

namespace nppdoom
{
    namespace 
    {
        std::unique_ptr<doom_session> s_session;
        key_router s_key_router;                           // outlives a run (a key can stay down after DOOM stops)
        std::optional<std::wstring> s_unreported_error;    // a caught failure with no DOOM running to report it

        // Runs a menu command, then handles any stop or error it caused. Run DOOM can fail before the frame timer exists.
        template <void (*Command)()>
        void guarded_command() noexcept
        {
            s_unreported_error.reset();
            kExceptionGuard.invoke("menu command", Command);
            if (s_session && s_session->stop_requested()) {
                kExceptionGuard.invoke("menu command", plugin::command_stop_doom);
            }
            if (s_unreported_error) {
                kExceptionGuard.invoke("menu command", [] {
                    const std::wstring text = L"NppDOOM failed.\n\n" + *s_unreported_error;
                    ::MessageBoxW(plugin::instance().get_npp_data()._nppHandle, text.c_str(), plugin::kPluginName.data(), MB_OK | MB_ICONERROR);
                });
                s_unreported_error.reset();
            }
        }

        std::filesystem::path get_config_folder()
        {
            return npp_utils::get_plugins_config_dir(plugin::instance().get_npp_data()._nppHandle) / "NppDOOM";
        }

        std::filesystem::path get_plugin_folder()
        {
            return utils::get_current_module_image_path().parent_path();
        }

    } // namespace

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

            const bool handled = s_key_router.process_key_event(vk, is_key_released, was_key_down, s_session.get());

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
        kExceptionGuard.report_exception("key hook", std::current_exception());
        return ::CallNextHookEx(instance()._key_hook.get(), code, wparam, lparam);   // the key goes on to Notepad++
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

        this->_register_command(0, L"Run DOOM", &guarded_command<command_start_doom>, false, nullptr);
        this->_register_command(1, L"Open IWAD Folder...", &guarded_command<command_open_iwad_folder>, false, nullptr);
        this->_register_separator(2);
        this->_register_command(3, L"About...", &guarded_command<command_about>, false, nullptr);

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
        if (!s_session) { return; }
        if (s_session->try_stop()) {
            s_session.reset();
        } else {
            s_session->request_stop();      // inside a tick the reset would unload the engine module under it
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
            // https://npp-user-manual.org/docs/plugin-communication/#1010-nppn-bufferactivated
            // nmhdr.hwndFrom:   hwndNpp
            // nmhdr.idFrom:     BufferID
        
            const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
            const uintptr_t buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

            NPPDOOM_LOG_DEBUG("\tNPPN_BUFFERACTIVATED (BufferID {:X}, NppHwnd {})"
                , buffer_id
                , static_cast<const void*>(npp_hwnd)
            );

            if (s_session) {
                if (s_session->get_canvas_buffer_id() == buffer_id) {
                    s_session->resume();
                } else {
                    s_key_router.drop_doom_strokes(*s_session);
                    s_session->pause();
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
            const uintptr_t buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

            NPPDOOM_LOG_DEBUG("\tNPPN_FILECLOSED (BufferID {:X}, NppHwnd {})"
                , buffer_id
                , static_cast<const void*>(npp_hwnd)
            );

            if (s_session && s_session->get_canvas_buffer_id() == buffer_id) {
                this->command_stop_doom();
            }

            break;
        }
        case NPPN_LANGCHANGED:
        case NPPN_WORDSTYLESUPDATED:
        case NPPN_DARKMODECHANGED:
        {
            if (s_session) {
                s_session->reapply_view_settings();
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
        const HWND npp = plugin::instance().get_npp_data()._nppHandle;
        const std::filesystem::path folder = get_config_folder();
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        // NOTE: `ShellExecuteW` returns a value above 32 on success, not a module handle.
        if (ec || reinterpret_cast<INT_PTR>(::ShellExecuteW(npp, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
            NPPDOOM_LOG_WARN(L"couldn't open {}", folder.native());
            ::MessageBoxW(npp, (L"NppDOOM couldn't open " + folder.wstring()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
        }
    }

    void plugin::command_start_doom()
    {
        if (s_session) { return; }

        NPPDOOM_LOG_INFO("----- START DOOM!!");

        const auto& npp_data = plugin::instance().get_npp_data();
        const std::filesystem::path plugin_folder = get_plugin_folder();
        const iwad_search_folders iwad_folders{ get_config_folder(), plugin_folder };
        NPPDOOM_LOG_DEBUG(L"plugin folder = {}", plugin_folder.native());

        // Find the IWAD before opening a new tab, so a missing IWAD doesn't leave an empty tab.
        std::optional<iwad_source> iwad;
        // Show a clearer message than the generic one.
        try {
            iwad = find_iwad(iwad_folders);
        }
        catch (const std::exception& e) {
            NPPDOOM_LOG_WARN("IWAD setup failed: {}", e.what());
            ::MessageBoxW(npp_data._nppHandle, L"NppDOOM couldn't prepare its IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            return;
        }
        if (!iwad) {
            ::MessageBoxW(npp_data._nppHandle, L"NppDOOM couldn't unpack its built-in IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            return;
        }
        NPPDOOM_LOG_INFO(L"IWAD = {}", iwad->get_name());

        ::SendMessageW(npp_data._nppHandle, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

        // https://npp-user-manual.org/docs/plugin-communication/#2084-nppm-getcurrentbufferid
        const uintptr_t canvas_buffer_id = static_cast<uintptr_t>(::SendMessageW(npp_data._nppHandle, NPPM_GETCURRENTBUFFERID, 0, 0));

        // Name the tab. `NPPM_SETUNTITLEDNAME` needs Notepad++ 8.6.8 or later.
        if (!::SendMessageW(npp_data._nppHandle, NPPM_SETUNTITLEDNAME, static_cast<WPARAM>(canvas_buffer_id), reinterpret_cast<LPARAM>(L"NppDOOM"))) {
            NPPDOOM_LOG_DEBUG("NPPM_SETUNTITLEDNAME failed, tab keeps its default name");
        }

        const std::optional<HWND> view_hwnd = npp_utils::get_current_scintilla_hwnd(npp_data);
        if (!view_hwnd) {
            NPPDOOM_LOG_WARN("NPPM_GETCURRENTSCINTILLA failed");
            return;
        }

        try {
            s_session = std::make_unique<doom_session>(
                doom_session::options{
                    .npp_hwnd = npp_data._nppHandle,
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
            ::MessageBoxW(npp_data._nppHandle, utils::string::ansi_to_wide(e.what()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
            return;
        }

        constexpr std::chrono::milliseconds kFrameInterval{ 30 };
        ::SetTimer(npp_data._nppHandle,
            reinterpret_cast<UINT_PTR>(&plugin::instance()),
            static_cast<UINT>(kFrameInterval.count()),
            +[](HWND, UINT, UINT_PTR, DWORD) noexcept -> void
            {
                kExceptionGuard.invoke("frame timer", [] {
                    if (!s_session) { return; }
                    // An exception guard asked for a stop. Do it even while paused.
                    if (s_session->stop_requested()) {
                        plugin::command_stop_doom();
                        return;
                    }
                    // Release DOOM's keys when it loses focus, so auto-repeat doesn't reach a menu or another window.
                    if (!s_session->is_focused()) {
                        s_key_router.drop_doom_strokes(*s_session);
                    }
                    if (!s_session->tick()) {
                        // DOOM quit, or a stop was requested.
                        plugin::command_stop_doom();
                    }
                });
            });
    }

    void plugin::command_stop_doom()
    {
        if (!s_session) { return; }
        // Inside a tick the engine is still running, so the timer stops DOOM after the tick.
        if (!s_session->try_stop()) {
            s_session->request_stop();
            return;
        }
        NPPDOOM_LOG_INFO("----- STOP DOOM!!");
        auto& inst = plugin::instance();
        ::KillTimer(inst.get_npp_data()._nppHandle, reinterpret_cast<UINT_PTR>(&inst));
        kExceptionGuard.invoke("stop", [] { s_key_router.drop_doom_strokes(*s_session); });
        const std::optional<std::wstring> stop_error = s_session->take_error();
        s_session.reset();
        // NOTE: Show the error only after cleanup. (the message box runs a message loop that must not reach a half-stopped DOOM)
        if (stop_error) {
            ::MessageBoxW(inst.get_npp_data()._nppHandle, (L"DOOM stopped with an error.\n\n" + *stop_error).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
        }
    }

    void plugin::command_pause_doom()
    {
        if (!s_session) { return; }
        s_key_router.drop_doom_strokes(*s_session);
        s_session->pause();
    }

    void plugin::command_resume_doom()
    {
        if (s_session) { s_session->resume(); }
    }

    void plugin::command_about()
    {
        NPPDOOM_LOG_DEBUG("{} ENTER", __func__);
        ::MessageBoxW(
            nullptr,
            L"NppDOOM " NPPDOOM_VERSION_WSTRING L"\nBuild: " __DATE__ L", " __TIME__,
            kPluginName.data(),
            MB_OK
        );
    }

    void plugin::on_caught_exception(const std::string_view where, const std::string_view what) noexcept
    {
        try { NPPDOOM_LOG_ERROR("exception in {}: {}", where, what); } catch (...) {}
        if (s_session) { s_session->request_stop(); }
        try {
            std::wstring reason = std::format(L"Plugin error in {}: {}", utils::string::ansi_to_wide(where), utils::string::ansi_to_wide(what));
            if (!s_session) { s_unreported_error = std::move(reason); }
            else { s_session->request_stop(std::move(reason)); }
        }
        catch (...) {}
    }

} // namespace
