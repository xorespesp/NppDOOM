#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "mjdoom/mjdoom.h"

namespace nppdoom
{
    // The IWAD the engine runs, owning what it points `mj_options_t` at.
    class iwad_source final
    {
    public:
        // A user's IWAD file. `std::nullopt` if it isn't one.
        static std::optional<iwad_source> from_file(const std::filesystem::path& file);

        // The Freedoom built into this DLL, unpacked. Throws `std::runtime_error` if broken.
        // NOTE: Keep the result until MJDOOM.dll unloads, as the engine reads an in-memory IWAD directly.
        static iwad_source from_builtin();

    public:
        // Points `options` at the file path or the unpacked bytes.
        void fill_iwad_options(::mj_options_t& options) const;

    private:
        using source_type = std::variant<std::u8string, std::vector<std::byte>>;   // a user's IWAD file, or the built-in one unpacked

        explicit iwad_source(source_type from) : _source{ std::move(from) } {}

        source_type _source;
    };

    // Whether the file is a `.wad` with the IWAD header.
    bool is_iwad_file(const std::filesystem::path& file);

    // The IWADs in `folder`, by name.
    std::vector<std::filesystem::path> list_iwads(const std::filesystem::path& folder);

} // namespace
