#include "plugin.hh"
#include "about_dialog.hh"
#include "doom_player.hh"
#include "exception_guard.hh"
#include "iwad_source.hh"
#include "key_router.hh"
#include "logger.hh"
#include "npp_utils.hh"
#include "play_target.hh"
#include "plugin_config.hh"
#include "settings_dialog.hh"
#include "utils.hh"

#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <Windows.h>

#include "nppdoom_version.h"

namespace nppdoom
{
    namespace
    {
        std::filesystem::path get_config_folder(const HWND npp_hwnd)
        {
            return npp_utils::get_plugins_config_dir(npp_hwnd) / NPPDOOM_NAME_WSTRING;
        }

        std::filesystem::path get_plugin_folder()
        {
            return utils::get_current_module_image_path().parent_path();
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
        if (self._player && self._player->stop_requested()) {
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
            doom_player* const player = self._player ? &*self._player : nullptr;
            const bool handled = self._key_router.process_key_event(vk, is_key_released, was_key_down, player);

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
            if (!self._player) { return; }
            doom_player& player = *self._player;
            // An exception guard asked for a stop. Do it even while paused.
            if (player.stop_requested()) {
                self.command_stop_doom();
                return;
            }
            // Release DOOM's keys when it loses focus, so auto-repeat doesn't reach a menu or another window.
            if (!player.is_focused()) {
                self._key_router.drop_doom_strokes(player);
            }
            if (!player.tick()) {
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
        this->_register_menu_command(1, L"Settings...", &_wrap_menu_command<&plugin::command_settings>, false, nullptr);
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
        if (!_player) { return; }
        
        _player->detach_canvas();    // Notepad++ is about to destroy its views, maybe while a tick is still drawing into one.
        if (_player->try_stop()) {
            _player.reset();
        } else {
            _player->request_stop();     // inside a tick or another stop, the reset would destroy the session under it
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
            const uintptr_t npp_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

            NPPDOOM_LOG_DEBUG("\tNPPN_BUFFERACTIVATED (BufferID {:X}, NppHwnd {})"
                , npp_buffer_id
                , static_cast<const void*>(npp_hwnd)
            );

            if (_player) {
                _player->on_npp_buffer_activated(npp_buffer_id);
                if (_player->is_shown()) {
                    this->command_resume_doom();
                } else {
                    this->command_pause_doom();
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
            const uintptr_t npp_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

            NPPDOOM_LOG_DEBUG("\tNPPN_FILECLOSED (BufferID {:X}, NppHwnd {})"
                , npp_buffer_id
                , static_cast<const void*>(npp_hwnd)
            );

            if (_player && _player->get_npp_buffer_id() == npp_buffer_id) {
                this->command_stop_doom();
            }

            break;
        }
        case NPPN_LANGCHANGED:
        case NPPN_WORDSTYLESUPDATED:
        case NPPN_DARKMODECHANGED:
        {
            if (_player) {
                _player->on_npp_view_restyled();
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

    void plugin::command_settings()
    {
        show_settings_dialog({
            .dll_instance = _dll_instance,
            .npp_hwnd = _npp_data._nppHandle,
            .config_folder = get_config_folder(_npp_data._nppHandle),
        });
    }

    std::optional<iwad_source> plugin::_prepare_iwad_source(const plugin_config& config)
    {
        try {
            if (const std::filesystem::path file = config.get_selected_iwad_path(); !file.empty()) {
                if (std::optional<iwad_source> selected = iwad_source::from_file(file)) { return selected; }
                NPPDOOM_LOG_WARN(L"{} isn't a readable IWAD, playing the built-in one", file.native());
            }
            return iwad_source::from_builtin();
        }
        catch (const std::exception& e) {
            NPPDOOM_LOG_WARN("IWAD setup failed: {}", e.what());
            ::MessageBoxW(_npp_data._nppHandle, NPPDOOM_NAME_WSTRING L" couldn't prepare its IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
            return std::nullopt;
        }
    }

    player_settings plugin::_get_player_settings(const plugin_config& config) const
    {
        const std::filesystem::path plugin_folder = get_plugin_folder();
        NPPDOOM_LOG_DEBUG(L"plugin folder = {}", plugin_folder.native());
        return {
            .npp_hwnd = _npp_data._nppHandle,
            .engine_module_path = plugin_folder / "MJDOOM.dll",
            .engine_config_dir = config.get_engine_config_folder(),
        };
    }

    bool plugin::_start_player(std::unique_ptr<play_target> target, const player_settings& settings, iwad_source iwad)
    {
        try {
            _player.emplace(std::move(target), settings, std::move(iwad), &plugin::_frame_timer_proc);
            return true;
        }
        catch (const std::exception& e) {
            NPPDOOM_LOG_WARN("DOOM failed to start: {}", e.what());
            ::MessageBoxW(_npp_data._nppHandle, utils::string::ansi_to_wide(e.what()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
            return false;
        }
    }

    void plugin::command_start_doom()
    {
        // Only one DOOM runs at a time, so show its tab instead. (`NPPN_BUFFERACTIVATED` then resumes it)
        const bool is_already_running = _player.has_value();
        if (is_already_running) {
            if (!_player->bring_to_front()) {
                NPPDOOM_LOG_WARN("no tab holds npp buffer");
            }
            return;
        }

        NPPDOOM_LOG_INFO("----- START DOOM!!");

        const plugin_config config = plugin_config::load_or_default(get_config_folder(_npp_data._nppHandle));

        // Prepare the IWAD and the settings before opening a new tab, so a failure doesn't leave an empty tab.
        std::optional<iwad_source> target_iwad_source = this->_prepare_iwad_source(config);
        if (!target_iwad_source) { return; }
        const player_settings settings = this->_get_player_settings(config);

        std::unique_ptr<play_target> new_target = new_tab_target::open(_npp_data);
        if (!new_target) { return; }
        this->_start_player(
            std::move(new_target), 
            settings, 
            std::move(*target_iwad_source)
        );
    }

    void plugin::command_stop_doom()
    {
        if (!_player) { return; }
        doom_player& player = *_player;
        // Inside a tick or another stop, the session can't be destroyed yet, so the stop finishes after that one returns.
        if (!player.try_stop()) {
            player.request_stop();
            return;
        }
        NPPDOOM_LOG_INFO("----- STOP DOOM!!");
        kGlobalExceptionGuard.invoke("stop", [this, &player] { _key_router.drop_doom_strokes(player); });
        const std::optional<std::wstring> stop_error = player.take_error();
        _player.reset();
        // NOTE: Show the error only after cleanup. (the message box runs a message loop that must not reach a half-stopped DOOM)
        if (stop_error) {
            ::MessageBoxW(_npp_data._nppHandle, (L"DOOM stopped with an error.\n\n" + *stop_error).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
        }
    }

    void plugin::command_pause_doom()
    {
        if (!_player) { return; }
        _key_router.drop_doom_strokes(*_player);
        _player->pause();
    }

    void plugin::command_resume_doom()
    {
        if (_player) { _player->resume(); }
    }

    void plugin::command_about()
    {
        NPPDOOM_LOG_DEBUG("{} ENTER", __func__);
        show_about_dialog({
            .dll_instance = _dll_instance,
            .npp_hwnd = _npp_data._nppHandle,
            .licenses_folder = get_plugin_folder() / L"licenses",
        });
    }

    // exception_guard.hh
    void global_exception_guard_handler(const std::string_view where, const std::string_view what) noexcept
    {
        plugin& self = plugin::instance();
        if (self._player) { self._player->request_stop(); }
        try {
            std::wstring reason = std::format(L"Plugin error in {}: {}", utils::string::ansi_to_wide(where), utils::string::ansi_to_wide(what));
            if (!self._player) { self._unreported_error = std::move(reason); }
            else { self._player->request_stop(std::move(reason)); }
        }
        catch (...) {}
    }

} // namespace
