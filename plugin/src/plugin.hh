#pragma once
#include "npp/PluginInterface.h"
#include "utils.hh"

#include <algorithm>
#include <array>
#include <cassert>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace nppdoom
{
    class plugin final
    {
    public:
        static constexpr std::wstring_view kPluginName{ L"NppDOOM" };    // name in the Plugins menu
        static constexpr int kNumOfCommands{ 4 };                        // menu items, separators included

    private:
        HINSTANCE _dll_instance{};
        ::NppData _npp_data{};                                   // Notepad++ and Scintilla window handles
        std::array<::FuncItem, kNumOfCommands> _func_items{};    // the plugin menu, which Notepad++ keeps and writes command IDs into
        utils::unique_hook _key_hook;

    private:
        plugin() = default;
        ~plugin() = default;
        plugin(const plugin&) = delete;
        plugin& operator=(const plugin&) = delete;

    public:
        static plugin& instance() noexcept {
            static plugin inst{};
            return inst;
        }

    public:
        constexpr std::span<::FuncItem> get_func_items() noexcept { return _func_items; }

        constexpr const ::NppData& get_npp_data() const noexcept { return _npp_data; }
        constexpr void set_npp_data(const ::NppData& npp_data) noexcept { _npp_data = npp_data; }

        // Called from `DllMain` when the DLL loads, under the loader lock.
        void on_module_attach(HINSTANCE dll_instance);

        // Called from `DllMain` when the DLL unloads, under the loader lock.
        void on_module_detach();

        // Starts the plugin. Call once, after `set_npp_data`.
        void init();

        // Releases what the plugin holds before Notepad++ exits.
        void shutdown();

        // Messages that Notepad++ passes to the `messageProc` export.
        LRESULT process_npp_message(UINT msg, WPARAM wparam, LPARAM lparam);

        void process_npp_notification(const ::SCNotification& notify);

    private:
        // Helper function to register plugin commands
        // Returns `false` for an index out of range or a null `func`.
        bool _register_command(
            const size_t index,                  // zero based number to indicate the order of command
            const std::wstring_view name,        // the command name that you want to see in plugin menu
            const ::PFUNCPLUGINCMD func,         // the symbol of function (function pointer) associated with this command. The body should be defined below.
            const bool check_on_init,            // (optional) Make this menu item be checked visually
            ::ShortcutKey* const shortcut_key)   // (optional) Define a shortcut to trigger this command
        {
            if (index >= kNumOfCommands) { return false; }
            if (!func) { return false; }

            ::FuncItem& new_func = _func_items[index];
            assert(name.size() < std::size(new_func._itemName) && "menu item name too long");
            const std::wstring_view fitted = name.substr(0, std::size(new_func._itemName) - 1);
            std::ranges::copy(fitted, new_func._itemName);
            new_func._itemName[fitted.size()] = L'\0';
            new_func._pFunc = func;
            new_func._init2Check = check_on_init;
            new_func._pShKey = shortcut_key;

            return true;
        }

        bool _register_separator(const size_t index) {
            if (index >= kNumOfCommands) { return false; }
            // NOTE: Notepad++ draws an item without a function as a separator line.
            _func_items[index] = ::FuncItem{};
            return true;
        }

        // `WH_KEYBOARD` hook procedure on the Notepad++ UI thread. (not the global `WH_KEYBOARD_LL`)
        // https://learn.microsoft.com/windows/win32/winmsg/keyboardproc
        static LRESULT CALLBACK _key_hook_proc(int code, WPARAM wparam, LPARAM lparam) noexcept;

    public:
        //
        // Commands
        //

        static void command_open_iwad_folder();
        static void command_start_doom();
        static void command_stop_doom();
        static void command_pause_doom();
        static void command_resume_doom();
        static void command_about();

    public:
        // Every caught exception ends up here.
        static void on_caught_exception(std::string_view where, std::string_view what) noexcept;

    }; // class

    // Guards every entry point that Notepad++, Windows or the engine calls through C.
    inline constexpr utils::exception_guard kExceptionGuard{ &plugin::on_caught_exception };

} // namespace
