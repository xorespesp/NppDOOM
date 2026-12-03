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

namespace 
{
    std::unique_ptr<nppdoom::doom_session> s_session;
    nppdoom::key_router s_key_router;                  // outlives a run (a key can stay down after DOOM stops)
    std::optional<std::wstring> s_unreported_error;    // a caught failure with no DOOM running to report it

    // Runs a menu command, then the stop or error it caused, safe outside the tick. (Run DOOM can fail before its timer exists)
    template <void (*Command)()>
    void GuardedCommand() noexcept
    {
        s_unreported_error.reset();
        kExceptionGuard.invoke("menu command", Command);
        if (s_session && s_session->stop_requested()) {
            kExceptionGuard.invoke("menu command", plugin::COMMAND_StopDOOM);
        }
        if (s_unreported_error) {
            kExceptionGuard.invoke("menu command", [] {
                const std::wstring text = L"NppDOOM failed.\n\n" + *s_unreported_error;
                ::MessageBoxW(plugin::instance().getNppData()._nppHandle, text.c_str(), plugin::kPluginName.data(), MB_OK | MB_ICONERROR);
            });
            s_unreported_error.reset();
        }
    }

} // namespace

LRESULT CALLBACK plugin::_keyHookProc(
    const int nCode,
    const WPARAM wParam,
    const LPARAM lParam) noexcept
try
{
    // NOTE: `HC_NOREMOVE` reports a key a peek left in the queue, and the same key comes again with `HC_ACTION`.
    if (nCode == HC_ACTION)
    {
        // https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc#lparam-in
        // https://learn.microsoft.com/ko-kr/windows/win32/inputdev/about-keyboard-input#keystroke-message-flags
        const WORD vkCode = LOWORD(wParam);
        const WORD keyFlags = HIWORD(lParam);
        const WORD repeatCount = LOWORD(lParam);                            // repeat count, above 1 when several keydowns were combined into one message
        const bool isExtendedKey = (keyFlags & KF_EXTENDED) == KF_EXTENDED; // extended-key flag, 1 if scancode has 0xE0 prefix
        const bool wasKeyDown = (keyFlags & KF_REPEAT) == KF_REPEAT;        // previous key-state flag, 1 on autorepeat
        const bool isKeyReleased = (keyFlags & KF_UP) == KF_UP;             // transition-state flag, 1 on keyup

        const bool bHandled = s_key_router.process_key_event(vkCode, isKeyReleased, wasKeyDown, s_session.get());

        if (bHandled)
        {
            NPPDOOM_LOG_TRACE("{}() : HANDLE {} (vkCode 0x{:X}, extKey {:d}, rptCnt {})"
                , __func__
                , (isKeyReleased) ? "KEYUP" : "KEYDOWN"
                , vkCode
                , isExtendedKey
                , repeatCount
            );

            return 1;// block key event
        }
    }

    return ::CallNextHookEx(instance()._keyHook.get(), nCode, wParam, lParam);
}
catch (...)
{
    kExceptionGuard.report_exception("key hook", std::current_exception());
    return ::CallNextHookEx(instance()._keyHook.get(), nCode, wParam, lParam);   // the key goes on to Notepad++
}

void plugin::onPluginModuleAttach(HINSTANCE hInstDLL)
{
    _hInstDLL = hInstDLL;
}

void plugin::onPluginModuleDetach()
{ }

void plugin::pluginInit()
{
    NPPDOOM_LOG_DEBUG("{} ENTER", __func__);

    _registerPluginCommand(0, L"Run DOOM", &GuardedCommand<COMMAND_StartDOOM>, false, nullptr);
    _registerPluginCommand(1, L"Open IWAD Folder...", &GuardedCommand<COMMAND_OpenIWADFolder>, false, nullptr);
    _registerMenuSeparator(2);
    _registerPluginCommand(3, L"About...", &GuardedCommand<COMMAND_About>, false, nullptr);

    // After the menu, which stays even without the hook. (DOOM then gets no keys)
    _keyHook.reset(::SetWindowsHookExW(WH_KEYBOARD, _keyHookProc, _hInstDLL, ::GetCurrentThreadId()));
    if (!_keyHook) {
        NPPDOOM_LOG_WARN("SetWindowsHookExW failed (last err = {})", ::GetLastError());
    }
}

void plugin::pluginCleanUp()
{
    NPPDOOM_LOG_DEBUG("{} ENTER", __func__);

    _keyHook.reset();
    if (!s_session) { return; }
    if (s_session->try_stop()) {
        s_session.reset();
    } else {
        s_session->request_stop();      // inside a tick the reset would unload the engine module under it
    }
}

LRESULT plugin::processNppMessage([[maybe_unused]] UINT uMsg, [[maybe_unused]] WPARAM wParam, [[maybe_unused]] LPARAM lParam)
{
    return TRUE;
}

void plugin::processNppNotification(const SCNotification& notify)
{
    switch (notify.nmhdr.code) {
    case NPPN_BUFFERACTIVATED: 
    {
        // https://npp-user-manual.org/docs/plugin-communication/#1010-nppn-bufferactivated
        // nmhdr.hwndFrom:   hwndNpp
        // nmhdr.idFrom:     BufferID
        
        const HWND npp_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        NPPDOOM_LOG_DEBUG("\tNPPN_BUFFERACTIVATED (BufferID {:X}, NppHwnd {})"
            , curr_scintilla_buffer_id
            , static_cast<const void*>(npp_hwnd)
        );

        if (s_session) {
            if (s_session->get_canvas_buffer_id() == curr_scintilla_buffer_id) {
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
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        NPPDOOM_LOG_DEBUG("\tNPPN_FILECLOSED (BufferID {:X}, NppHwnd {})"
            , curr_scintilla_buffer_id
            , static_cast<const void*>(npp_hwnd)
        );

        if (s_session && s_session->get_canvas_buffer_id() == curr_scintilla_buffer_id) {
            plugin::COMMAND_StopDOOM();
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

static std::filesystem::path PluginConfigFolder()
{
    return npp_utils::get_plugins_config_dir(plugin::instance().getNppData()._nppHandle) / "NppDOOM";
}

static std::filesystem::path PluginFolder()
{
    return utils::get_current_module_image_path().parent_path();
}

void plugin::COMMAND_OpenIWADFolder()
{
    const HWND npp = plugin::instance().getNppData()._nppHandle;
    const std::filesystem::path folder = PluginConfigFolder();
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    // NOTE: `ShellExecuteW` returns a value above 32 on success, not a module handle.
    if (ec || reinterpret_cast<INT_PTR>(::ShellExecuteW(npp, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        NPPDOOM_LOG_WARN(L"couldn't open {}", folder.native());
        ::MessageBoxW(npp, (L"NppDOOM couldn't open " + folder.wstring()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
    }
}

void plugin::COMMAND_StartDOOM()
{
    if (s_session) { return; }

    NPPDOOM_LOG_INFO("----- START DOOM!!");

    const auto& nppData = plugin::instance().getNppData();
    const std::filesystem::path plugin_folder = PluginFolder();
    const IWADSearchFolders iwad_folders{ PluginConfigFolder(), plugin_folder };
    NPPDOOM_LOG_DEBUG(L"plugin folder = {}", plugin_folder.native());

    // Before the new tab, so a missing IWAD leaves no empty tab behind.
    std::optional<SelectedIWADSource> iwad;
    // Caught here for a clearer message than the menu command guard's. (a path with no UTF-8 form, or no memory for the built-in IWAD)
    try {
        iwad = FindIWAD(iwad_folders);
    }
    catch (const std::exception& e) {
        NPPDOOM_LOG_WARN("IWAD setup failed: {}", e.what());
        ::MessageBoxW(nppData._nppHandle, L"NppDOOM couldn't prepare its IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
        return;
    }
    if (!iwad) {
        ::MessageBoxW(nppData._nppHandle, L"NppDOOM couldn't unpack its built-in IWAD.", kPluginName.data(), MB_OK | MB_ICONERROR);
        return;
    }
    NPPDOOM_LOG_INFO(L"IWAD = {}", iwad->Name());

    ::SendMessageW(nppData._nppHandle, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

    // https://npp-user-manual.org/docs/plugin-communication/#2084-nppm-getcurrentbufferid
    const uintptr_t currScintillaBufferID = static_cast<uintptr_t>(::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTBUFFERID, 0, 0));

    // Renames the tab, which works only for untitled buffers.
    // (`NPPM_SETUNTITLEDNAME` needs Notepad++ 8.6.8 or later)
    if (!::SendMessageW(nppData._nppHandle, NPPM_SETUNTITLEDNAME, (WPARAM)currScintillaBufferID, (LPARAM)L"NppDOOM")) {
        NPPDOOM_LOG_DEBUG("NPPM_SETUNTITLEDNAME failed, tab keeps its default name");
    }

    const std::optional<HWND> currScintilla = npp_utils::get_current_scintilla_hwnd(nppData);
    if (!currScintilla) {
        NPPDOOM_LOG_WARN("NPPM_GETCURRENTSCINTILLA failed");
        return;
    }

    try {
        s_session = std::make_unique<nppdoom::doom_session>(
            nppdoom::doom_session::options{
                .view_hwnd = *currScintilla,
                .canvas_buffer_id = currScintillaBufferID,
                .engine_module_path = plugin_folder / "MJDOOM.dll",
                .engine_config_dir = iwad_folders.config / "mjdoom",
            },
            std::move(*iwad)
        );
    }
    catch (const std::exception& e) {
        NPPDOOM_LOG_WARN("DOOM failed to start: {}", e.what());
        ::MessageBoxW(nppData._nppHandle, utils::string::ansi_to_wide(e.what()).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
        return;
    }

    constexpr std::chrono::milliseconds kFrameInterval{ 30 };
    ::SetTimer(nppData._nppHandle,
        reinterpret_cast<UINT_PTR>(&plugin::instance()),
        static_cast<UINT>(kFrameInterval.count()),
        +[](HWND, UINT, UINT_PTR, DWORD) noexcept -> void
        {
            kExceptionGuard.invoke("frame timer", [] {
                if (!s_session) { return; }
                // A stop an exception guard asked for, even while paused.
                if (s_session->stop_requested()) {
                    plugin::COMMAND_StopDOOM();
                    return;
                }
                // Held keys go up as soon as DOOM loses the focus. (their repeats mustn't reach a menu or another window)
                if (!s_session->is_focused()) {
                    s_key_router.drop_doom_strokes(*s_session);
                }
                if (!s_session->tick()) {
                    // The engine stopped for good (quit or a fatal error), or a stop came during the tick.
                    // The next Run DOOM loads a fresh DLL.
                    plugin::COMMAND_StopDOOM();
                }
            });
        });
}

void plugin::COMMAND_StopDOOM()
{
    if (!s_session) { return; }
    // Inside a tick the timer stops DOOM once the tick returns. (the engine module is still on the stack)
    if (!s_session->try_stop()) {
        s_session->request_stop();
        return;
    }
    NPPDOOM_LOG_INFO("----- STOP DOOM!!");
    auto& pluginInst = plugin::instance();
    ::KillTimer(pluginInst.getNppData()._nppHandle, reinterpret_cast<UINT_PTR>(&pluginInst));
    kExceptionGuard.invoke("stop", [] { s_key_router.drop_doom_strokes(*s_session); });
    const std::optional<std::wstring> stop_error = s_session->take_error();
    s_session.reset();
    // Shown only after the teardown, as the message box pumps messages that would otherwise find DOOM half stopped.
    if (stop_error) {
        ::MessageBoxW(pluginInst.getNppData()._nppHandle, (L"DOOM stopped with an error.\n\n" + *stop_error).c_str(), kPluginName.data(), MB_OK | MB_ICONERROR);
    }
}

void plugin::COMMAND_PauseDOOM()
{
    if (!s_session) { return; }
    s_key_router.drop_doom_strokes(*s_session);
    s_session->pause();
}

void plugin::COMMAND_ResumeDOOM()
{
    if (s_session) { s_session->resume(); }
}

void plugin::COMMAND_About()
{
    NPPDOOM_LOG_DEBUG("{} ENTER", __func__);
    ::MessageBoxW(
        NULL,
        L"NppDOOM " NPPDOOM_VERSION_WSTRING L"\nBuild: " __DATE__ L", " __TIME__,
        kPluginName.data(),
        MB_OK
    );
}

void plugin::OnCaughtException(const std::string_view where, const std::string_view what) noexcept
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
