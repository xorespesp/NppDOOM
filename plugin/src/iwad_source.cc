#include "iwad_source.hh"
#include "logger.hh"
#include "resource.h"
#include "utils.hh"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <Windows.h>

#include <miniz/miniz.h>

namespace nppdoom
{
    namespace
    {
        std::wstring to_lower(std::wstring text)
        {
            ::CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
            return text;
        }
    }

    bool is_iwad_file(const std::filesystem::path& file)
    {
        // The engine takes a file as a WAD only when its name ends in `wad`, and reads any other as a single lump.
        if (to_lower(file.extension().wstring()) != L".wad") { return false; }
        std::ifstream in(file, std::ios::binary);
        std::array<char, 4> magic{};
        return
            in.read(magic.data(), static_cast<std::streamsize>(magic.size())) && 
            std::memcmp(magic.data(),  "IWAD", magic.size()) == 0;
    }

    std::vector<std::filesystem::path> list_iwads(const std::filesystem::path& folder)
    {
        std::vector<std::filesystem::path> files;
        std::error_code ec;
        for (std::filesystem::directory_iterator it{ folder, ec }, end; !ec && it != end; it.increment(ec)) {
            const std::filesystem::path& file = it->path();
            std::error_code type_ec;
            if (it->is_regular_file(type_ec) && is_iwad_file(file)) {
                files.push_back(file);
            }
        }
        std::ranges::sort(files, {}, [](const std::filesystem::path& file) { return to_lower(file.filename().wstring()); });
        return files;
    }

    std::optional<iwad_source> iwad_source::from_file(const std::filesystem::path& file)
    {
        if (!is_iwad_file(file)) { return std::nullopt; }
        NPPDOOM_LOG_INFO(L"IWAD = {}", file.native());
        return iwad_source{ file.u8string() };
    }

    iwad_source iwad_source::from_builtin()
    {
        const auto begin_tp = std::chrono::steady_clock::now();
        const HMODULE module = utils::get_current_module_handle();
        const HRSRC resource = ::FindResourceW(module, MAKEINTRESOURCEW(IDR_BUILTIN_IWAD), RT_RCDATA);
        const HGLOBAL loaded = resource ? ::LoadResource(module, resource) : nullptr;
        const void* zip_bytes = loaded ? ::LockResource(loaded) : nullptr;
        if (!zip_bytes) {
            throw std::runtime_error{ std::format("built-in IWAD resource not found (last err = {})", ::GetLastError()) };
        }

        ::mz_zip_archive zip{};
        if (!::mz_zip_reader_init_mem(&zip, zip_bytes, ::SizeofResource(module, resource), 0)) {
            throw std::runtime_error{ "built-in IWAD archive unreadable" };
        }
        const std::unique_ptr<::mz_zip_archive, decltype(&::mz_zip_reader_end)> close_zip{ &zip, &::mz_zip_reader_end };

        // The build zips the one IWAD file, and the engine takes sizes up to `INT_MAX`.
        ::mz_zip_archive_file_stat stat{};
        if (::mz_zip_reader_get_num_files(&zip) != 1 || !::mz_zip_reader_file_stat(&zip, 0, &stat) || stat.m_uncomp_size > INT_MAX) {
            throw std::runtime_error{ "built-in IWAD archive holds something else" };
        }
        std::vector<std::byte> data(static_cast<size_t>(stat.m_uncomp_size));
        if (!::mz_zip_reader_extract_to_mem(&zip, 0, data.data(), data.size(), 0)) {
            throw std::runtime_error{ "built-in IWAD failed to unpack" };
        }

        const std::u8string name(stat.m_filename, stat.m_filename + std::strlen(stat.m_filename));
        NPPDOOM_LOG_INFO(L"IWAD = built-in {}", utils::string::utf8_to_wide(name));
        NPPDOOM_LOG_DEBUG("built-in IWAD unpacked: {} bytes in {} ms"
            , data.size()
            , std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin_tp).count()
        );
        return iwad_source{ std::move(data) };
    }

    void iwad_source::fill_iwad_options(::mj_options_t& options) const
    {
        if (const auto* path = std::get_if<std::u8string>(&_source)) {
            options.iwad_path = path->c_str();
        } else {
            const auto& data = std::get<std::vector<std::byte>>(_source);
            options.iwad_data = data.data();
            options.iwad_size = static_cast<int>(data.size());     // `from_builtin` keeps it within `INT_MAX`
        }
    }

} // namespace
