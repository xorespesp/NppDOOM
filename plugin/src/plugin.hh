#pragma once
#include "npp/PluginInterface.h" // All difinitions of plugin interface
#include "utils.hh"

#include <array>
#include <memory>
#include <string>
#include <string_view>


class plugin final {
public:
    static constexpr std::wstring_view kPluginName{ L"NppDOOM" }; // [STEP 1] Here define your plugin name
    static constexpr int kNumOfCommands{ 4 }; // [STEP 2] Here define the number of your plugin commands

private:
    HINSTANCE _hInstDLL{};
    NppData _nppData{}; // The plugin data that Notepad++ needs
    std::array<FuncItem, kNumOfCommands> _pluginFuncItems{}; // The data of Notepad++ that you can use in your plugin commands
    utils::unique_hook _keyHook;

private:
    plugin() = default;
    ~plugin() = default;
    plugin(const plugin&) = delete;
    plugin& operator=(const plugin&) = delete;

public:
    static plugin& instance() noexcept {
        static plugin inst_{};
        return inst_;
    }

public:
    constexpr const FuncItem* getPluginFuncsArray() const noexcept { return _pluginFuncItems.data(); }
    constexpr FuncItem* getPluginFuncsArray() noexcept { return _pluginFuncItems.data(); }

    constexpr const NppData& getNppData() const noexcept { return _nppData; }
    constexpr void setNppData(const NppData& nppData) noexcept { _nppData = nppData; }

    //
    // It will be called while plugin module loading
    //
    void onPluginModuleAttach(HINSTANCE hModule);

    //
    // It will be called while plugin module unloading
    //
    void onPluginModuleDetach();

    //
    // Initialization of your plugin 
    // (You should fill your plugins commands here)
    //
    void pluginInit();

    //
    // Clean up your plugin
    // (Especially for the shortcut)
    //
    void pluginCleanUp();

    //
    // Here you can process the Npp Messages 
    // I will make the messages accessible little by little, according to the need of plugin development.
    // Please let me know if you need to access to some messages :
    // http://sourceforge.net/forum/forum.php?forum_id=482781
    //
    LRESULT processNppMessage(UINT uMsg, WPARAM wParam, LPARAM lParam);

    void processNppNotification(const SCNotification& nppn);

private:

    //
    // Helper function to register plugin commands
    //
    bool _registerPluginCommand(
        const size_t cmdIndex,               // zero based number to indicate the order of command
        const std::wstring_view cmdName,     // the command name that you want to see in plugin menu
        const PFUNCPLUGINCMD pCmdFunc,       // the symbol of function (function pointer) associated with this command. The body should be defined below. See Step 4.
        const bool bCheckOnInit,             // (optional) Make this menu item be checked visually
        ShortcutKey* const pShortcutKey      // (optional) Define a shortcut to trigger this command
    ) {
        if (cmdIndex >= kNumOfCommands) { return false; }
        if (!pCmdFunc) { return false; }

        FuncItem& new_func = _pluginFuncItems[cmdIndex];
        ::lstrcpyW(new_func._itemName, cmdName.data());
        new_func._pFunc = pCmdFunc;
        new_func._init2Check = bCheckOnInit;
        new_func._pShKey = pShortcutKey;

        return true;
    }

    bool _registerMenuSeparator(const size_t cmdIndex) {
        if (cmdIndex >= kNumOfCommands) { return false; }
        // NOTE: Notepad++ draws an item without a function as a separator line.
        _pluginFuncItems[cmdIndex] = FuncItem{};
        return true;
    }

    // `WH_KEYBOARD` hook procedure on the Notepad++ UI thread. (not the global `WH_KEYBOARD_LL`)
    // https://learn.microsoft.com/ko-kr/windows/win32/winmsg/keyboardproc
    static LRESULT CALLBACK _keyHookProc(int nCode, WPARAM wParam, LPARAM lParam) noexcept;

    //----------------------------------------------//
    //-- STEP 4. DEFINE YOUR ASSOCIATED FUNCTIONS --//
    //----------------------------------------------//
public:
    static void COMMAND_OpenIWADFolder();
    static void COMMAND_StartDOOM();
    static void COMMAND_StopDOOM();
    static void COMMAND_PauseDOOM();
    static void COMMAND_ResumeDOOM();
    static void COMMAND_About();

public:
    // Every caught exception ends up here
    static void OnCaughtException(std::string_view where, std::string_view what) noexcept;

}; // class

// Guards every entry point that Notepad++, Windows or the engine calls through C.
inline constexpr utils::exception_guard kExceptionGuard{ &plugin::OnCaughtException };