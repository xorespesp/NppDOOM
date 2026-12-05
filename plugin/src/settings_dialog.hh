#pragma once
#include <Windows.h>

#include <filesystem>

namespace nppdoom
{
    struct settings_dialog_options final
    {
        HINSTANCE dll_instance{ nullptr };
        HWND npp_hwnd{ nullptr };
        std::filesystem::path config_folder;    // where the settings file and the IWAD folder are
    };

    // Shows the settings dialog and saves the settings on OK.
    void show_settings_dialog(const settings_dialog_options& opts);

} // namespace
