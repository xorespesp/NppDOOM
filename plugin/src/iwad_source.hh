#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "mjdoom/mjdoom.h"

namespace nppdoom
{
    // Plugin folders where a user can drop an IWAD.
    struct iwad_search_folders final
    {
        std::filesystem::path config;   // this plugin's config folder
        std::filesystem::path plugin;   // this DLL's folder
    };

    // The IWAD the engine runs, owning what it points `mj_options_t` at.
    class iwad_source final
    {
    public:
        // Points `options` at the file path or the unpacked bytes.
        void fill_options(::mj_options_t& options) const;

        // File path, or the built-in IWAD's archived name.
        const std::wstring& get_name() const noexcept { return _name; }

    private:
        friend std::optional<iwad_source> find_iwad(const iwad_search_folders& folders);
        iwad_source() = default;

        std::wstring _name;
        std::u8string _path;            // a user's IWAD file
        std::vector<std::byte> _data;   // the built-in IWAD, unpacked
    };

    // The first user IWAD in `folders`, or else the built-in Freedoom. `std::nullopt` if that can't be unpacked.
    // Throws for a path with no UTF-8 form.
    // NOTE: Keep the result until MJDOOM.dll unloads, as the engine reads an in-memory IWAD directly.
    std::optional<iwad_source> find_iwad(const iwad_search_folders& folders);

} // namespace
