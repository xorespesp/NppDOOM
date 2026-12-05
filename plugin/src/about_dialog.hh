#pragma once
#include <Windows.h>

#include <filesystem>

namespace nppdoom
{
    struct about_dialog_options final
    {
        HINSTANCE dll_instance{ nullptr };
        HWND npp_hwnd{ nullptr };
        std::filesystem::path licenses_folder;  // the license link opens it
    };

    void show_about_dialog(const about_dialog_options& opts);

} // namespace
