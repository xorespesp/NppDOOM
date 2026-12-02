#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "mjdoom/mjdoom.h"

// Plugin folders where a user can drop an IWAD.
struct IWADSearchFolders final
{
    std::filesystem::path config;   // this plugin's config folder
    std::filesystem::path plugin;   // this DLL's folder
};

// The IWAD the engine runs, owning what it points `mj_options_t` at.
class SelectedIWADSource final
{
public:
    // Points `options` at the file path or the unpacked bytes.
    void Fill(mj_options_t& options) const;

    // File path, or the built-in IWAD's archived name. (for logs)
    const std::wstring& Name() const noexcept { return _name; }

private:
    friend std::optional<SelectedIWADSource> FindIWAD(const IWADSearchFolders& folders);
    SelectedIWADSource() = default;

    std::wstring _name;
    std::u8string _path;            // a user's IWAD file
    std::vector<std::byte> _data;   // the built-in IWAD, unpacked
};

// The first user IWAD in `folders`, else the built-in Freedoom. (nullopt when that can't be unpacked)
// Throws for a path with no UTF-8 form.
// NOTE: The engine keeps reading an in-memory IWAD, so the result has to outlive MJDOOM.dll.
std::optional<SelectedIWADSource> FindIWAD(const IWADSearchFolders& folders);
