#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace nppdoom
{
    class plugin_config final
    {
    public:
        static plugin_config load_or_default(const std::filesystem::path& config_folder);

    public:
        bool save() const;

        // Where users drop their IWADs.
        std::filesystem::path get_iwad_folder() const;

        // Where the engine keeps its settings and saves.
        std::filesystem::path get_engine_config_folder() const;

        // The selected IWAD's file name in the IWAD folder, empty for the built-in Freedoom.
        const std::wstring& get_selected_iwad_filename() const noexcept;
        // Returns `false` for anything but a file name.
        bool set_selected_iwad_filename(std::wstring_view filename);

        // The selected IWAD's full path, empty for the built-in Freedoom.
        std::filesystem::path get_selected_iwad_path() const;

    private:
        explicit plugin_config(std::filesystem::path config_folder)
            : _config_folder{ std::move(config_folder) }
        {}

    private:
        std::filesystem::path _config_folder;
        std::wstring _selected_iwad_filename;
    };

} // namespace
