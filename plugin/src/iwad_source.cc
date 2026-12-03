#include "iwad_source.hh"
#include "logger.hh"
#include "resource.h"
#include "utils.hh"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstring>
#include <fstream>
#include <memory>
#include <string_view>
#include <utility>
#include <Windows.h>

#include <miniz/miniz.h>

namespace nppdoom
{
    namespace
    {
        // When a folder has several IWADs, these come first in this order. The rest are sorted by name.
        constexpr std::array<std::wstring_view, 7> kPreferredNames{
            L"doom.wad", L"doom2.wad", L"plutonia.wad", L"tnt.wad", L"doom1.wad", L"freedoom2.wad", L"freedoom1.wad",
        };

        std::wstring to_lower(std::wstring text)
        {
            ::CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
            return text;
        }

        bool is_iwad_file(const std::filesystem::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            std::array<char, 4> magic{};
            return in.read(magic.data(), static_cast<std::streamsize>(magic.size())) && std::memcmp(magic.data(), "IWAD", magic.size()) == 0;
        }

        // The folder's best-ranked IWAD, or `std::nullopt`.
        std::optional<std::filesystem::path> find_in_folder(const std::filesystem::path& folder)
        {
            std::optional<std::filesystem::path> best;
            std::pair<size_t, std::wstring> best_rank;
            std::error_code ec;
            for (std::filesystem::directory_iterator it{ folder, ec }, end; !ec && it != end; it.increment(ec)) {
                const std::filesystem::path& file = it->path();
                std::error_code type_ec;
                if (!it->is_regular_file(type_ec) || to_lower(file.extension().wstring()) != L".wad" || !is_iwad_file(file)) {
                    continue;
                }
                std::wstring name = to_lower(file.filename().wstring());
                const auto preferred = std::ranges::find(kPreferredNames, name);
                std::pair<size_t, std::wstring> rank{ static_cast<size_t>(preferred - kPreferredNames.begin()), std::move(name) };
                if (!best || rank < best_rank) {
                    best = file;
                    best_rank = std::move(rank);
                }
            }
            return best;
        }

        // The Freedoom zipped into this DLL, unpacked; empty when it can't be.
        std::vector<std::byte> unpack_built_in(std::wstring& name)
        {
            const auto begin_tp = std::chrono::steady_clock::now();
            const HMODULE module = utils::get_current_module_handle();
            const HRSRC resource = ::FindResourceW(module, MAKEINTRESOURCEW(IDR_BUILTIN_IWAD), RT_RCDATA);
            const HGLOBAL loaded = resource ? ::LoadResource(module, resource) : nullptr;
            const void* zip_bytes = loaded ? ::LockResource(loaded) : nullptr;
            if (!zip_bytes) {
                NPPDOOM_LOG_WARN("built-in IWAD resource not found (last err = {})", ::GetLastError());
                return {};
            }

            ::mz_zip_archive zip{};
            if (!::mz_zip_reader_init_mem(&zip, zip_bytes, ::SizeofResource(module, resource), 0)) {
                NPPDOOM_LOG_WARN("built-in IWAD archive unreadable");
                return {};
            }
            const std::unique_ptr<::mz_zip_archive, decltype(&::mz_zip_reader_end)> close_zip{ &zip, &::mz_zip_reader_end };

            // The build zips the one IWAD file, and the engine takes sizes up to `INT_MAX`.
            ::mz_zip_archive_file_stat stat{};
            if (::mz_zip_reader_get_num_files(&zip) != 1 || !::mz_zip_reader_file_stat(&zip, 0, &stat) || stat.m_uncomp_size > INT_MAX) {
                NPPDOOM_LOG_WARN("built-in IWAD archive holds something else");
                return {};
            }
            std::vector<std::byte> data(static_cast<size_t>(stat.m_uncomp_size));
            if (!::mz_zip_reader_extract_to_mem(&zip, 0, data.data(), data.size(), 0)) {
                NPPDOOM_LOG_WARN("built-in IWAD failed to unpack");
                return {};
            }

            name = L"built-in " + utils::string::utf8_to_wide(reinterpret_cast<const char8_t*>(stat.m_filename));
            NPPDOOM_LOG_DEBUG("built-in IWAD unpacked: {} bytes in {} ms", data.size(),
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin_tp).count());
            return data;
        }
    }

    void iwad_source::fill_options(::mj_options_t& options) const
    {
        if (_data.empty()) {
            options.iwad_path = _path.c_str();
        } else {
            options.iwad_data = _data.data();
            options.iwad_size = static_cast<int>(_data.size());   // `unpack_built_in` keeps it within `INT_MAX`
        }
    }

    std::optional<iwad_source> find_iwad(const iwad_search_folders& folders)
    {
        iwad_source iwad;
        // The config folder first, as users can write there without admin rights.
        for (const std::filesystem::path* folder : { &folders.config, &folders.plugin }) {
            if (const std::optional<std::filesystem::path> file = find_in_folder(*folder)) {
                iwad._name = file->wstring();
                iwad._path = file->u8string();
                return iwad;
            }
        }
        iwad._data = unpack_built_in(iwad._name);
        if (iwad._data.empty()) {
            return std::nullopt;
        }
        return iwad;
    }

} // namespace
