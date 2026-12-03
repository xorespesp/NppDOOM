#pragma once
#include "npp/PluginInterface.h"
#include "doom_session.hh"
#include "exception_guard.hh"
#include "iwad_source.hh"
#include "key_router.hh"
#include "utils.hh"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "nppdoom_version.h"

namespace nppdoom
{
    class plugin final
    {
    public:
        static constexpr std::wstring_view kPluginName{ NPPDOOM_NAME_WSTRING };    // name in the Plugins menu
        static constexpr int kNumOfCommands{ 4 };                                  // menu items, separators included

    private:
        // A running DOOM session & tick timer.
        struct doom_run final
        {
            static constexpr std::chrono::milliseconds kFrameInterval{ 30 };

            doom_run(const doom_session::options& opts, iwad_source iwad)
                : session{ opts, std::move(iwad) }
                // An address makes the timer ID unique on the window.
                , frame_timer{ opts.npp_hwnd, reinterpret_cast<UINT_PTR>(&session), kFrameInterval, &plugin::_frame_timer_proc }
            {
                if (!frame_timer) { throw std::runtime_error(NPPDOOM_NAME_STRING " couldn't start its frame timer."); }
            }
            doom_run(const doom_run&) = delete;
            doom_run& operator=(const doom_run&) = delete;

            doom_session session;
            utils::scoped_timer frame_timer;    // after `session`, so it stops first
        };

    private:
        HINSTANCE _dll_instance{};
        ::NppData _npp_data{};                                // Notepad++ and Scintilla window handles
        std::array<::FuncItem, kNumOfCommands> _func_items{}; // the plugin menu, which Notepad++ keeps and writes command IDs into
        utils::unique_hook _key_hook;
        key_router _key_router;                               // NOTE: outlives a run (a key can stay down after DOOM stops)
        std::optional<doom_run> _run;
        std::optional<std::wstring> _unreported_error;        // a caught failure with no DOOM running to report it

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
        bool _register_menu_command(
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

        bool _register_menu_separator(const size_t index) {
            if (index >= kNumOfCommands) { return false; }
            // NOTE: Notepad++ draws an item without a function as a separator line.
            _func_items[index] = ::FuncItem{};
            return true;
        }

    private:
        //
        // Win32 CALLBACKS
        //

        static LRESULT CALLBACK _key_hook_proc(int code, WPARAM wparam, LPARAM lparam) noexcept;
        static void CALLBACK _frame_timer_proc(HWND hwnd, UINT msg, UINT_PTR id, DWORD time) noexcept;

    public:
        template <void (plugin::* Command)()>
        static void _wrap_menu_command() noexcept;

        //
        // Menu Commands
        //

        void command_open_iwad_folder();
        void command_start_doom();
        void command_stop_doom();
        void command_pause_doom();
        void command_resume_doom();
        void command_about();

    private:
        // exception_guard.hh
        friend void global_exception_guard_handler(std::string_view where, std::string_view what) noexcept;

    }; // class

} // namespace
