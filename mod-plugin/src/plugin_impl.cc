#include "plugin_impl.hh"
#include "npp_defs/menuCmdID.h"
#include "utils.hh"

#include <atomic>
#include <array>
#include <thread>
#include <random>
#include <limits>
#include <algorithm>
#include <filesystem>
#include <Windows.h>

#include "console.hh"
#include "scintilla_utils.hh"
#include "../../mod-engine/src/engine_api_exports.hh"

__pragma(warning(push))
__pragma(warning(disable:4819))
#include <opencv2/opencv.hpp>
__pragma(warning(pop))

#define UM_STOPDOOM (WM_APP + 0x9000)

class DoomEngine;

namespace 
{
    constexpr std::string_view kNewLineCharSet{ "\n" };
    constexpr size_t kNewLineCharSetSize{ kNewLineCharSet.size() };
    constexpr int
        kScreenBufferWidth{ 640/* DOOMGENERIC_RESX */},
        kScreenBufferHeight{ 400/* DOOMGENERIC_RESX */},
        kTextFrameWidth{ static_cast<int>(static_cast<float>(kScreenBufferWidth) * 1.0f/* font height ratio */) },
        kTextFrameHeight{ static_cast<int>(static_cast<float>(kScreenBufferHeight) * 0.375f/* font width ratio */)},
        kTextFrameStride{ kTextFrameWidth + kNewLineCharSetSize },
        kTextFrameBufferSize{ kTextFrameStride * kTextFrameHeight };

    static_assert(kNewLineCharSetSize > 0, "!!");

    struct RenderContext final
    {
        std::array<char, kTextFrameBufferSize> text_frame_buffer{};
        std::atomic_bool flag_update_frame{ false };

        uintptr_t active_scintilla_buffer_id{ 0 };
        HWND active_scintilla_hwnd{ nullptr };
        size_t frame_begin_pos{ 0 }, frame_end_pos{ 0 };

        cv::Ptr<cv::CLAHE> clache{ cv::createCLAHE(4.0, cv::Size(8, 8)) };

        std::filesystem::path plugin_image_path;
        std::filesystem::path resource_dir_path;
        // Engine argv. Must outlive the engine DLL, so declared before `hDoomMod`.
        std::array<std::string, 3> engine_args;
        std::array<char*, 3> engine_argv{};
        std::shared_ptr<std::remove_pointer_t<HMODULE>> hDoomMod;
        pfnCreateDoomEngine fnCreateDoomEngine{ nullptr };
        pfnTickDoomEngine fnTickDoomEngine{ nullptr };

        RenderContext()
        {
            std::fill(text_frame_buffer.begin(), text_frame_buffer.end(), '@');

            // fill newline chars
            for (int y = 0; y < kTextFrameHeight; ++y) {
                constexpr int x = kTextFrameWidth;
                const int text_index = (y * kTextFrameStride + x) * 1/* kTextFrameChannelSize */;
                std::memcpy(&text_frame_buffer[text_index], kNewLineCharSet.data(), kNewLineCharSet.size());
            }
            
            plugin_image_path = utils::get_current_module_image_path();
            resource_dir_path = plugin_image_path.parent_path();
            LOG_DEBUG("plugin_image_path = %s", plugin_image_path.string().c_str());
            LOG_DEBUG("resource_dir_path = %s", resource_dir_path.string().c_str());

            hDoomMod = std::shared_ptr<std::remove_pointer_t<HMODULE>>(::LoadLibraryA((resource_dir_path / "NppDOOM-engine.dll").string().c_str()), ::FreeLibrary);
            fnCreateDoomEngine = (pfnCreateDoomEngine)::GetProcAddress(hDoomMod.get(), "CreateDoomEngine");
            fnTickDoomEngine = (pfnTickDoomEngine)::GetProcAddress(hDoomMod.get(), "TickDoomEngine");
            LOG_DEBUG("hDoomMod = 0x%p", hDoomMod.get());
        }
    };

    HHOOK _hKeyHook{};
    std::unique_ptr<RenderContext> s_render_ctx;

} // namespace

class DoomEngine
    : public IDoomEngine
{
private:
    std::array<uint16_t, 16> _doom_key_q{};
    uint32_t _doom_key_q_wr_index{}, _doom_key_q_rd_index{};

public:
    DoomEngine() = default;
    virtual ~DoomEngine() = default;

    void OnInit() override {
        std::fill(_doom_key_q.begin(), _doom_key_q.end(), 0);
    }

    void OnDrawFrame(
        uint32_t* screenBuffer,
        size_t width,
        size_t height) override
    {
        const cv::Mat org_frame(
            static_cast<int>(height),
            static_cast<int>(width),
            CV_8UC4,
            reinterpret_cast<void*>(screenBuffer),
            static_cast<size_t>(width * sizeof(uint32_t))
        );

        //cv::imshow("frame", org_frame);
        //cv::pollKey();

        cv::Mat gray_frame;
        cv::cvtColor(org_frame, gray_frame, cv::COLOR_BGRA2GRAY);
        cv::resize(gray_frame, gray_frame, cv::Size{ kTextFrameWidth, kTextFrameHeight }, 0, 0, cv::InterpolationFlags::INTER_LINEAR);
        s_render_ctx->clache->apply(gray_frame, gray_frame);

        static auto getAsciiChar =
            [](const float intensity, const bool invert = false) -> char {
                constexpr std::string_view charset{ "@#S%?*+_:`. " };
                const float ratio = (invert)
                    ? (1.0f - std::clamp(intensity, 0.0f, 1.0f))
                    : std::clamp(intensity, 0.0f, 1.0f);
                const size_t index = static_cast<size_t>(static_cast<float>(charset.size() - 1) * ratio);
                return charset[index];
            };

        for (int y = 0; y < kTextFrameHeight; ++y) {
            for (int x = 0; x < kTextFrameWidth; ++x) {
                const int text_index = (y * kTextFrameStride + x) * 1/* kTextFrameChannelSize */;
                const float intensity = static_cast<float>(gray_frame.at<uint8_t>(y, x)) / static_cast<float>(std::numeric_limits<uint8_t>::max());
                auto& ch = s_render_ctx->text_frame_buffer[text_index];
                ch = getAsciiChar(intensity);
            }
        }

        ::SendMessageW(s_render_ctx->active_scintilla_hwnd, WM_SETREDRAW, FALSE, 0);
        {
            // https://scintillakr.sourceforge.net/ScintillaDoc.html#SCI_SETTARGETRANGE
            // https://scintillakr.sourceforge.net/ScintillaDoc.html#SCI_REPLACETARGETMINIMAL
            // NOTE: Scintilla control has no Unicode mode, so we use (char *) here

            const int orgVLine = (int)::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_GETFIRSTVISIBLELINE, 0, 0);
            ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_SETTARGETRANGE, 0/*startPos*/, (WPARAM)s_render_ctx->text_frame_buffer.size()/*endPos*/);

            //::SendMessageW(s_render_ctx->active_scintilla_hWnd, SCI_SETREADONLY, FALSE, NULL);
            ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_REPLACETARGETMINIMAL, (WPARAM)s_render_ctx->text_frame_buffer.size(), (LPARAM)s_render_ctx->text_frame_buffer.data());
            //::SendMessageW(s_render_ctx->active_scintilla_hWnd, SCI_SETREADONLY, TRUE, NULL);

            const int newVLine = (int)::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_GETFIRSTVISIBLELINE, 0, 0);
            ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_LINESCROLL, 0, orgVLine - newVLine);
        }
        ::SendMessageW(s_render_ctx->active_scintilla_hwnd, WM_SETREDRAW, TRUE, 0);
        ::InvalidateRect(s_render_ctx->active_scintilla_hwnd, NULL, FALSE);
    }

    int OnGetKey(
        int* pressed,
        uint8_t* doomKey) override
    {
        if (_doom_key_q_rd_index == _doom_key_q_wr_index)
        {
            //key queue is empty
            return 0;
        }
        else
        {
            const uint16_t keyData = _doom_key_q[_doom_key_q_rd_index];
            _doom_key_q_rd_index++;
            _doom_key_q_rd_index %= _doom_key_q.size();

            *pressed = keyData >> 8;
            *doomKey = keyData & 0xFF;
            return 1;
        }
    }

    void OnSetWinTitle(const char*) override {

    }

    void OnQuit(int exitCode) override {
        LOG_DEBUG("OnQuit() ENTER");
        //const auto& nppData = PluginImpl::instance().getNppData();
        //::PostMessageW(nppData._nppHandle, UM_STOPDOOM, 0, 0);
        LOG_DEBUG("OnQuit() LEAVE");
    }

    void SleepMs(uint32_t ms) override {
        ::Sleep(ms);
    }

    uint32_t GetTickCountMs() override {
        return ::GetTickCount();
    }

    bool processKeyEventForDoom(
        const DWORD vkCode,
        const bool isKeyPressed)
    {
        uint8_t doomKeyCode{};
        if (!_mapDoomKeyCode(vkCode, doomKeyCode)) {
            return false;
        }

        const uint16_t doomKeyData = (static_cast<uint16_t>(isKeyPressed) << 8) | doomKeyCode;
        _doom_key_q[_doom_key_q_wr_index] = doomKeyData;
        _doom_key_q_wr_index++;
        _doom_key_q_wr_index %= _doom_key_q.size();
        return true;
    }

private:
    static bool _mapDoomKeyCode(
        const DWORD vkCode,
        uint8_t& doomKeyCode/* out */)
    {
        /**
         * F           : Fire
         * E           : Use
         * W/A/S/D     : Forward / Strafe Left / Backward / Strafe Right
         * LeftArrow   : Turn Left
         * RightArrow  : Turn Right
         * Shift       : Run
         * Escape      : Exit Menu
         * Enter       : Select Menu Item
         */
        const bool isAlphaOrNumber =
            ('A' <= vkCode && vkCode <= 'Z') ||
            ('0' <= vkCode && vkCode <= '9');

        if (isAlphaOrNumber)
        {
            switch (vkCode) {
            case 'F':        doomKeyCode = KEY_FIRE; return true;
            case 'E':        doomKeyCode = KEY_USE; return true;
            case 'W':        doomKeyCode = KEY_UPARROW; return true;
            case 'A':        doomKeyCode = KEY_STRAFE_L; return true;
            case 'S':        doomKeyCode = KEY_DOWNARROW; return true;
            case 'D':        doomKeyCode = KEY_STRAFE_R; return true;
            default:
                doomKeyCode = static_cast<uint8_t>(std::tolower(static_cast<uint8_t>(vkCode)));
                return true;
            }
        }
        else
        {
            switch (vkCode) {
            case VK_UP:      doomKeyCode = KEY_UPARROW; return true;
            case VK_LEFT:    doomKeyCode = KEY_LEFTARROW; return true;
            case VK_DOWN:    doomKeyCode = KEY_DOWNARROW; return true;
            case VK_RIGHT:   doomKeyCode = KEY_RIGHTARROW; return true;
            case VK_RETURN:  doomKeyCode = KEY_ENTER; return true;
            case VK_ESCAPE:  doomKeyCode = KEY_ESCAPE; return true;
            case VK_SHIFT:   doomKeyCode = KEY_RSHIFT; return true;
            default:         break;
            }
        }

        return false;
    }

}; // class

static DoomEngine s_doom;



// WH_KEYBOARD HookProc. (NOT WH_KEYBOARD_LL!!)
// https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc
static LRESULT CALLBACK _KeyHookProc(
    const int nCode,
    const WPARAM wParam,
    const LPARAM lParam)
{
    if (nCode >= HC_ACTION)
    {
        // https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc#lparam-in
        // https://learn.microsoft.com/ko-kr/windows/win32/inputdev/about-keyboard-input#keystroke-message-flags
        const WORD vkCode = LOWORD(wParam);                                 // virtual-key code
        const WORD keyFlags = HIWORD(lParam);
        const WORD repeatCount = LOWORD(lParam);                            // repeat count, > 0 if several keydown messages was combined into one message
        const bool isExtendedKey = (keyFlags & KF_EXTENDED) == KF_EXTENDED; // extended-key flag, 1 if scancode has 0xE0 prefix
        const WORD scanCode = (isExtendedKey)                               // scan code
            ? MAKEWORD(LOBYTE(keyFlags), 0xE0)
            : LOBYTE(keyFlags);
        const bool wasKeyDown = (keyFlags & KF_REPEAT) == KF_REPEAT;        // previous key-state flag, 1 on autorepeat
        const bool isKeyReleased = (keyFlags & KF_UP) == KF_UP;             // transition-state flag, 1 on keyup

        bool bHandled = false;

        if (s_render_ctx &&
            s_render_ctx->flag_update_frame)
        {
            if (s_doom.processKeyEventForDoom(vkCode, !isKeyReleased))
            {
                bHandled = true;
            }
            else
            {
                switch (vkCode) {
                case VK_F1: {
                    if (isKeyReleased) {

                    }
                    bHandled = true;
                    break;
                }
                default:
                    break;
                }
            }

        }

        if (bHandled)
        {
            LOG_DEBUG("%s() : HANDLE %s (vkCode 0x%X, extKey %d, rptCnt %d)"
                , __func__
                , (isKeyReleased) ? "KEYUP" : "KEYDOWN"
                , vkCode
                , isExtendedKey
                , repeatCount
            );

            return 1;// block key event
        }
    }

    return ::CallNextHookEx(_hKeyHook, nCode, wParam, lParam);
}

void PluginImpl::onPluginModuleAttach(HINSTANCE hInstDLL)
{
    _hInstDLL = hInstDLL;
}

void PluginImpl::onPluginModuleDetach()
{ }

void PluginImpl::pluginInit()
{
    Console::Open();
    LOG_DEBUG("%s ENTER", __func__);

    _hKeyHook = ::SetWindowsHookExW(WH_KEYBOARD, _KeyHookProc, _hInstDLL, ::GetCurrentThreadId());
    if (!_hKeyHook) {
        LOG_DEBUG("SetWindowsHookEx failed.");
        return;
    }

    _registerPluginCommand(0, L"Version", COMMAND_Version, false, nullptr);
    _registerPluginCommand(1, L"Run DOOM", COMMAND_StartDOOM, false, nullptr);
}

// NOTE: Don't forget to deallocate your shortcut here!
void PluginImpl::pluginCleanUp()
{
    LOG_DEBUG("%s ENTER", __func__);

    ::UnhookWindowsHookEx(_hKeyHook);
    _hKeyHook = nullptr;

    s_render_ctx.reset();

    Console::Close();
}

LRESULT PluginImpl::processNppMessage(UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    static_cast<void>(uMsg);
    static_cast<void>(wParam);
    static_cast<void>(lParam);

    if (uMsg == UM_STOPDOOM)
    {
        LOG_DEBUG("UM_STOPDOOM RECV");
        PluginImpl::COMMAND_StopDOOM();
    }

    return TRUE;
}

void PluginImpl::processNppNotifcation(const SCNotification& notify)
{
    switch (notify.nmhdr.code) {
    case NPPN_BUFFERACTIVATED: 
    {
        // https://npp-user-manual.org/docs/plugin-communication/#1010-nppn-bufferactivated
        // nmhdr.hwndFrom:   hwndNpp
        // nmhdr.idFrom:     BufferID
        
        const HWND curr_scintilla_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        LOG_DEBUG("\tNPPM_BUFFERACTIVATED (ScintillaBuffID %X, ScintillaHwnd %X)"
            , curr_scintilla_buffer_id
            , curr_scintilla_hwnd
        );

        if (s_render_ctx)
        {
            const bool 
                bOldState = s_render_ctx->flag_update_frame,
                bNewState = (curr_scintilla_buffer_id == s_render_ctx->active_scintilla_buffer_id);

            if (bOldState != bNewState) {
                LOG_DEBUG("----- %s DOOM!!", (bNewState) ? "RESUME" : "PAUSE");
                s_render_ctx->flag_update_frame = bNewState;
                if (bNewState) {
                   //...
                }
            }
        }

        break;
    }
    case NPPN_FILECLOSED: 
    {
        // https://npp-user-manual.org/docs/plugin-communication/#1005-nppn-fileclosed
        // nmhdr.hwndFrom:   hwndNpp
        // nmhdr.idFrom:     BufferID

        const HWND curr_scintilla_hwnd = static_cast<HWND>(notify.nmhdr.hwndFrom);
        const uintptr_t curr_scintilla_buffer_id = static_cast<uintptr_t>(notify.nmhdr.idFrom);

        LOG_DEBUG("\tNPPM_FILECLOSED (ScintillaBuffID %X, ScintillaHwnd %X)"
            , curr_scintilla_buffer_id
            , curr_scintilla_hwnd
        );

        if (s_render_ctx && curr_scintilla_buffer_id == s_render_ctx->active_scintilla_buffer_id) {
            
            PluginImpl::COMMAND_StopDOOM();
        }

        break;
    }
    case SCN_CHARADDED:
    {
        LOG_DEBUG("SCN_CHARADDED: ch 0x%X", notify.ch);
        break;
    }
    case SCN_KEY:
    {
        LOG_DEBUG("SCN_KEY: ch 0x%X", notify.ch);
        break;
    }
    default: break;
    }
}

void PluginImpl::COMMAND_Version()
{
    LOG_DEBUG("%s ENTER", __func__);
    ::MessageBoxW(
        NULL,
        L"Build: " __DATE__ L", " __TIME__,
        kPluginName.data(),
        MB_OK
    );
}

void PluginImpl::COMMAND_StartDOOM()
{
    if (s_render_ctx) { return; }

    LOG_DEBUG("----- START DOOM!!");

    const auto& nppData = PluginImpl::instance().getNppData();

    // Open a new document
    ::SendMessageW(nppData._nppHandle, NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);

    // https://npp-user-manual.org/docs/plugin-communication/#2084-nppm-getcurrentbufferid
    const uintptr_t currScintillaBufferID = ::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTBUFFERID, 0, 0);


    // https://community.notepad-plus-plus.org/topic/18375/nppm_internal_-commands/2?_=1711082070445&lang=ko
    // https://github.com/notepad-plus-plus/notepad-plus-plus/blob/c16f7bbc1e59e86b4d7650f63a10b8fe47fdaac0/PowerEditor/src/resource.h#L466
    //
    // NPPM_INTERNAL_SETFILENAME - Used by netnote plugin
    //
    //#define NPPM_INTERNAL_SETFILENAME (NPPMSG + 63)
    //wParam: BufferID to rename
    //lParam: name to set (TCHAR*)
    //Buffer must have been previously unnamed (eg "new 1" document types)
    ::SendMessageW(nppData._nppHandle, (NPPMSG + 63), (WPARAM)currScintillaBufferID, (LPARAM)L"DOOM");

    // NPPM_GETCURRENTSCINTILLA - Retrieves the current Scintilla view
    // https://npp-user-manual.org/docs/plugin-communication/#2028-nppm-getcurrentscintilla
    // 
    // wParam [in]
    //    must be zero.
    // 
    // lParam [out]
    //    int pointer to the buffer receiving the current view.
    //    The returned value can be one of the following:
    // 	  0          The main view
    //    1          The second view
    //    -1         In case of an error
    int currScintillaView{ -1 };
    ::SendMessageW(nppData._nppHandle, NPPM_GETCURRENTSCINTILLA, 0, (LPARAM)&currScintillaView);
    if (currScintillaView == -1) { return; }
    const HWND currScintillaHwnd = (currScintillaView == 0) ? nppData._scintillaMainHandle : nppData._scintillaSecondHandle;

    // https://www.scintilla.org/ScintillaDoc.html#Zooming
    //const int orgScintillaZoomFactor = static_cast<int>(::SendMessageW(currScintillaHwnd, SCI_GETZOOM, 0, 0));
    //LOG_DEBUG("orgZoom = %d", orgScintillaZoomFactor);
    //::SendMessageW(currScintillaHwnd, SCI_SETZOOM, (WPARAM)-10, 0);

    s_render_ctx = std::make_unique<RenderContext>();
    s_render_ctx->active_scintilla_hwnd = currScintillaHwnd;
    s_render_ctx->active_scintilla_buffer_id = currScintillaBufferID;

    // The whole frame is rewritten on every tick, so keep it out of the undo history.
    // Otherwise every `SCI_REPLACETARGETMINIMAL` call piles up in the undo stack for good.
    // (Undo collection is a document property, so this only affects the DOOM buffer)
    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_SETUNDOCOLLECTION, FALSE, 0);
    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_EMPTYUNDOBUFFER, 0, 0);

    ::SendMessageW(s_render_ctx->active_scintilla_hwnd, SCI_APPENDTEXT, (WPARAM)s_render_ctx->text_frame_buffer.size(), (LPARAM)s_render_ctx->text_frame_buffer.data());

    float widthRatio, heightRatio;
    scintilla_utils::GetFontAspectRatio(
        s_render_ctx->active_scintilla_hwnd,
        widthRatio, 
        heightRatio
    );

    LOG_DEBUG("Scintilla FONT RATIO: %f x %f", widthRatio, heightRatio);
    LOG_DEBUG("ScintillaBuffID %X, ScintillaHwnd %X"
        , s_render_ctx->active_scintilla_buffer_id
        , s_render_ctx->active_scintilla_hwnd
    );

    {
        // The engine keeps argv as `myargv` for its lifetime, so it must not live on this stack frame.
        auto& ctx = *s_render_ctx;
        ctx.engine_args = {
            ctx.plugin_image_path.string(),
            "-iwad",
            (ctx.resource_dir_path / "doom.wad").string()
        };
        for (size_t i = 0; i < ctx.engine_args.size(); ++i) {
            ctx.engine_argv[i] = ctx.engine_args[i].data();
        }

        ctx.fnCreateDoomEngine(&s_doom, static_cast<int>(ctx.engine_argv.size()), ctx.engine_argv.data());
    }

    s_render_ctx->flag_update_frame = true;

    ::SetTimer(nppData._nppHandle, 
        reinterpret_cast<UINT_PTR>(&PluginImpl::instance()), 
        30,
        +[](HWND, UINT, UINT_PTR nTimerID, DWORD) -> void
        {
            auto pThis = reinterpret_cast<PluginImpl*>(nTimerID);
            static_cast<void>(pThis);

            //LOG_DEBUG("TIMERLOOP ENTER");
            if (s_render_ctx && s_render_ctx->flag_update_frame) {
                s_render_ctx->fnTickDoomEngine();
            }
            //LOG_DEBUG("TIMERLOOP LEAVE");
        });
}

void PluginImpl::COMMAND_StopDOOM()
{
    if (!s_render_ctx) { return; }
    LOG_DEBUG("----- STOP DOOM!!");
    auto& pluginInst = PluginImpl::instance();
    s_render_ctx->flag_update_frame = false;
    ::KillTimer(pluginInst.getNppData()._nppHandle, reinterpret_cast<UINT_PTR>(&pluginInst));
    s_render_ctx.reset();
}

void PluginImpl::COMMAND_PauseDOOM()
{
    s_render_ctx->flag_update_frame = false;
}

void PluginImpl::COMMAND_ResumeDOOM()
{
    s_render_ctx->flag_update_frame = true;
}