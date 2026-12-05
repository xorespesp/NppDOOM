#include "plugin_config.hh"
#include "logger.hh"
#include "nppdoom_version.h"

#include <fstream>
#include <system_error>

#include <nlohmann/json.hpp>

NLOHMANN_JSON_NAMESPACE_BEGIN
    template <>
    struct adl_serializer<nppdoom::plugin_config>
    {
        static void to_json(nlohmann::ordered_json& json, const nppdoom::plugin_config& config)
        {
            json = { { "selected_iwad", std::filesystem::path{ config.get_selected_iwad_filename() } } };    // `path` converts to UTF-8
        }

        static void from_json(const nlohmann::ordered_json& json, nppdoom::plugin_config& config)
        {
            if (const auto it = json.find("selected_iwad"); it != json.end() && it->is_string()) {
                const std::filesystem::path filename = it->get<std::filesystem::path>();
                if (!config.set_selected_iwad_filename(filename.native())) {
                    NPPDOOM_LOG_WARN(L"{} in the settings isn't a file name, playing the built-in IWAD", filename.native());
                }
            }
        }
    };
NLOHMANN_JSON_NAMESPACE_END

namespace nppdoom
{
    namespace
    {
        std::filesystem::path get_config_file(const std::filesystem::path& config_folder)
        {
            return config_folder / NPPDOOM_NAME_WSTRING L".json";
        }
    }

    plugin_config plugin_config::load_or_default(const std::filesystem::path& config_folder)
    {
        plugin_config config{ config_folder };
        const std::filesystem::path file = get_config_file(config_folder);
        std::ifstream in(file, std::ios::binary);
        if (!in) { return config; }
        const nlohmann::ordered_json json = nlohmann::ordered_json::parse(in, /* cb */ nullptr, /* allow_exceptions */ false);
        if (json.is_discarded()) {
            NPPDOOM_LOG_WARN(L"{} isn't valid JSON, using the defaults", file.native());
            return config;
        }
        json.get_to(config);
        return config;
    }

    bool plugin_config::save() const
    {
        const nlohmann::ordered_json json = *this;
        std::error_code ec;
        std::filesystem::create_directories(_config_folder, ec);
        bool is_saved = false; {
            std::ofstream out(get_config_file(_config_folder), std::ios::binary | std::ios::trunc);
            out << json.dump(2) << '\n' << std::flush;
            is_saved = !out.fail();
        }
        return is_saved;
    }

    std::filesystem::path plugin_config::get_iwad_folder() const
    {
        return _config_folder / L"iwad";
    }

    std::filesystem::path plugin_config::get_engine_config_folder() const
    {
        return _config_folder / L"mjdoom";
    }

    const std::wstring& plugin_config::get_selected_iwad_filename() const noexcept
    {
        return _selected_iwad_filename;
    }

    bool plugin_config::set_selected_iwad_filename(const std::wstring_view filename)
    {
        // `.` and `..` have no parent path either, but they name folders.
        if (const std::filesystem::path name{ filename }; 
            name.has_parent_path() || name == L"." || name == L"..") {
            return false;
        }
        _selected_iwad_filename = filename;
        return true;
    }

    std::filesystem::path plugin_config::get_selected_iwad_path() const
    {
        return _selected_iwad_filename.empty()
            ? std::filesystem::path{}
            : this->get_iwad_folder() / _selected_iwad_filename;
    }

} // namespace
