#include "settings_dialog.hh"
#include "npp/PluginInterface.h"
#include "exception_guard.hh"
#include "iwad_source.hh"
#include "logger.hh"
#include "plugin_config.hh"
#include "resource.h"

#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include "nppdoom_version.h"

namespace nppdoom
{
    namespace
    {
        constexpr std::wstring_view kTitle{ NPPDOOM_NAME_WSTRING };

        struct dialog_state final
        {
            explicit dialog_state(const settings_dialog_options& options)
                : opts{ &options }
                , config{ plugin_config::load_or_default(options.config_folder) }
            {}

            const settings_dialog_options* opts;
            plugin_config config;                       // saved on OK
            std::vector<std::filesystem::path> files;   // the list items after Freedoom
        };

        bool is_same_name(const std::wstring_view a, const std::wstring_view b)
        {
            return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
        }

        // Lists Freedoom and the IWAD folder's IWADs, and selects the chosen one. Freedoom if it has gone from the folder.
        void fill_iwad_list(const HWND dialog, dialog_state& state)
        {
            state.files = list_iwads(state.config.get_iwad_folder());
            const HWND list = ::GetDlgItem(dialog, IDC_SETTINGS_IWAD_LIST);
            ::SendMessageW(list, CB_RESETCONTENT, 0, 0);
            ::SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Freedoom (built-in)"));
            int selected = 0;
            for (const std::filesystem::path& file : state.files) {
                const auto index = static_cast<int>(::SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(file.filename().c_str())));
                if (is_same_name(file.filename().native(), state.config.get_selected_iwad_filename())) { selected = index; }
            }
            if (selected == 0) { state.config.set_selected_iwad_filename({}); }
            ::SendMessageW(list, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
        }

        void read_iwad_choice(const HWND dialog, dialog_state& state)
        {
            const auto index = static_cast<int>(::SendDlgItemMessageW(dialog, IDC_SETTINGS_IWAD_LIST, CB_GETCURSEL, 0, 0));
            const bool is_file = index > 0 && static_cast<size_t>(index) <= state.files.size();
            state.config.set_selected_iwad_filename(is_file ? state.files[static_cast<size_t>(index) - 1].filename().native() : std::wstring{});
        }

        void open_iwad_folder(const HWND dialog, const dialog_state& state)
        {
            const std::filesystem::path folder = state.config.get_iwad_folder();
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            // NOTE: `ShellExecuteW` returns a value above 32 on success, not a module handle.
            if (ec || reinterpret_cast<INT_PTR>(::ShellExecuteW(dialog, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
                NPPDOOM_LOG_WARN(L"couldn't open {}", folder.native());
                ::MessageBoxW(dialog, (NPPDOOM_NAME_WSTRING L" couldn't open " + folder.wstring()).c_str(), kTitle.data(), MB_OK | MB_ICONERROR);
            }
        }

        // The WAD file the user picks, or `std::nullopt` when they cancel.
        std::optional<std::filesystem::path> pick_wad_file(const HWND owner)
        {
            const HRESULT com_init = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            struct com_scope final {
                bool owned;
                ~com_scope() { if (owned) { ::CoUninitialize(); } }
            } const com{ SUCCEEDED(com_init) };

            Microsoft::WRL::ComPtr<::IFileOpenDialog> picker;
            if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
                NPPDOOM_LOG_WARN("couldn't create the file picker");
                return std::nullopt;
            }
            constexpr ::COMDLG_FILTERSPEC kTypes[]{ { L"WAD files", L"*.wad" }, { L"All files", L"*.*" } };
            picker->SetFileTypes(static_cast<UINT>(std::size(kTypes)), kTypes);
            DWORD options = 0;
            picker->GetOptions(&options);
            picker->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);

            Microsoft::WRL::ComPtr<::IShellItem> picked;
            if (FAILED(picker->Show(owner)) || FAILED(picker->GetResult(&picked))) { return std::nullopt; }
            PWSTR path = nullptr;
            if (FAILED(picked->GetDisplayName(SIGDN_FILESYSPATH, &path))) { return std::nullopt; }
            std::filesystem::path file{ path };
            ::CoTaskMemFree(path);
            return file;
        }

        // Copies a WAD the user picks into the IWAD folder and chooses it.
        void add_iwad(const HWND dialog, dialog_state& state)
        {
            const std::optional<std::filesystem::path> file = pick_wad_file(dialog);
            if (!file) { return; }
            const std::wstring name = file->filename().wstring();
            if (!is_iwad_file(*file)) {
                ::MessageBoxW(dialog, (name + L" isn't a game WAD (IWAD).").c_str(), kTitle.data(), MB_OK | MB_ICONWARNING);
                return;
            }

            const std::filesystem::path iwad_folder = state.config.get_iwad_folder();
            const std::filesystem::path target = iwad_folder / file->filename();
            std::error_code ec;
            if (!std::filesystem::equivalent(*file, target, ec)) {
                if (std::filesystem::exists(target, ec)
                    && ::MessageBoxW(dialog, (name + L" is already in the IWAD folder. Replace it?").c_str(), kTitle.data(), MB_YESNO | MB_ICONQUESTION) != IDYES) {
                    return;
                }
                std::filesystem::create_directories(iwad_folder, ec);
                if (!std::filesystem::copy_file(*file, target, std::filesystem::copy_options::overwrite_existing, ec)) {
                    NPPDOOM_LOG_WARN(L"couldn't copy {} into {}", file->native(), iwad_folder.native());
                    ::MessageBoxW(dialog, (NPPDOOM_NAME_WSTRING L" couldn't copy " + name + L" into its IWAD folder.").c_str(), kTitle.data(), MB_OK | MB_ICONERROR);
                    return;
                }
            }
            state.config.set_selected_iwad_filename(file->filename().native());
            fill_iwad_list(dialog, state);
        }

        bool save(const HWND dialog, const dialog_state& state)
        {
            if (state.config.save()) { return true; }
            NPPDOOM_LOG_WARN("couldn't save the settings");
            ::MessageBoxW(dialog, NPPDOOM_NAME_WSTRING L" couldn't save its settings.", kTitle.data(), MB_OK | MB_ICONERROR);
            return false;
        }

        INT_PTR CALLBACK settings_dialog_proc(const HWND dialog, const UINT msg, const WPARAM wparam, const LPARAM lparam) noexcept
        {
            auto* state = reinterpret_cast<dialog_state*>(::GetWindowLongPtrW(dialog, DWLP_USER));
            INT_PTR handled = FALSE;
            kGlobalExceptionGuard.invoke("settings dialog", [&]
            {
                switch (msg) {
                case WM_INITDIALOG:
                    state = reinterpret_cast<dialog_state*>(lparam);
                    ::SetWindowLongPtrW(dialog, DWLP_USER, lparam);
                    fill_iwad_list(dialog, *state);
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
                    ::SendMessageW(state->opts->npp_hwnd, 
                        NPPM_DARKMODESUBCLASSANDTHEME,
                        static_cast<WPARAM>(NppDarkMode::dmfInit), reinterpret_cast<LPARAM>(dialog)
                    );
                    handled = TRUE;     // focus on the first control
                    break;
                case WM_ACTIVATE:
                    // The user may have dropped a WAD into the IWAD folder meanwhile.
                    if (state && LOWORD(wparam) != WA_INACTIVE) { fill_iwad_list(dialog, *state); }
                    break;
                case WM_NOTIFY: {
                    const auto& link = *reinterpret_cast<const NMHDR*>(lparam);
                    if (state && link.idFrom == IDC_SETTINGS_IWAD_FOLDER && (link.code == NM_CLICK || link.code == NM_RETURN)) {
                        open_iwad_folder(dialog, *state);
                        handled = TRUE;
                    }
                    break;
                }
                case WM_COMMAND:
                    if (!state) { break; }
                    switch (LOWORD(wparam)) {
                    case IDC_SETTINGS_IWAD_LIST:
                        if (HIWORD(wparam) == CBN_SELCHANGE) { read_iwad_choice(dialog, *state); }
                        break;
                    case IDC_SETTINGS_IWAD_ADD:
                        add_iwad(dialog, *state);
                        handled = TRUE;
                        break;
                    case IDOK:
                        if (save(dialog, *state)) { ::EndDialog(dialog, IDOK); }
                        handled = TRUE;
                        break;
                    case IDCANCEL:
                        ::EndDialog(dialog, IDCANCEL);
                        handled = TRUE;
                        break;
                    default:
                        break;
                    }
                    break;
                default:
                    break;
                }
            });
            return handled;
        }

    } // namespace

    void show_settings_dialog(const settings_dialog_options& opts)
    {
        const INITCOMMONCONTROLSEX controls{ sizeof(INITCOMMONCONTROLSEX), ICC_LINK_CLASS };    // for the SysLink control
        ::InitCommonControlsEx(&controls);
        dialog_state state{ opts };
        if (::DialogBoxParamW(
            opts.dll_instance, 
            MAKEINTRESOURCEW(IDD_SETTINGS), 
            opts.npp_hwnd,
            &settings_dialog_proc, 
            reinterpret_cast<LPARAM>(&state)) == -1)
        {
            NPPDOOM_LOG_WARN("DialogBoxParamW failed (last err = {})", ::GetLastError());
        }
    }

} // namespace
