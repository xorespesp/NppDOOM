// Hashes the frames of the IWAD's attract demo, so engine builds for different CPUs can be compared.
// usage: mjdoom_frame_hasher <MJDOOM.dll> <IWAD> <tics> <output folder>
//   - Runs <tics> game tics on a virtual clock.
//   - Writes <output folder>\frames.txt; one line per frame, with a hash of each frame buffer.
//     Two builds match when these files match line by line.
//   - Keeps the engine config in <output folder>\config.
#include <Windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#include "mjdoom/mjdoom.h"

namespace
{
    constexpr uint64_t kTicRate = 35;       // game tics per second
    constexpr size_t kPaletteColors = 256;

    struct module_deleter final {
        void operator()(const HMODULE module) const noexcept { ::FreeLibrary(module); }
    };
    using unique_module = std::unique_ptr<std::remove_pointer_t<HMODULE>, module_deleter>;

    // FNV-1a, 64-bit
    constexpr uint64_t hash_bytes(const std::span<const std::byte> bytes) noexcept
    {
        uint64_t hash = 0xcbf29ce484222325ull;
        for (const std::byte byte : bytes) {
            hash = (hash ^ std::to_integer<uint64_t>(byte)) * 0x100000001b3ull;
        }
        return hash;
    }

    // A frame buffer as bytes, empty when the engine leaves it out.
    template <typename T>
    std::span<const std::byte> buffer_bytes(const T* const data, const size_t count) noexcept {
        return data ? std::as_bytes(std::span{ data, count }) : std::span<const std::byte>{};
    }

    std::string_view to_string_view(const mj_u8char_t* const text) noexcept {
        return text ? std::string_view{ reinterpret_cast<const char*>(text) } : std::string_view{};
    }

    template <typename Fn>
    Fn get_engine_function(const HMODULE engine, const char* const name)
    {
        const auto fn = std::bit_cast<Fn>(::GetProcAddress(engine, name));
        if (!fn) { throw std::runtime_error(std::format("The engine has no {}.", name)); }
        return fn;
    }

    // Hosts the engine on a virtual clock and records a line of hashes for every frame.
    class frame_recorder final
    {
    public:
        ::mj_host_t make_host() noexcept
        {
            ::mj_host_t host{};
            host.user = this;
            host.present = &frame_recorder::_on_present;
            host.on_exit = &frame_recorder::_on_exit;
            host.ticks_ms = &frame_recorder::_get_ticks_ms;
            host.sleep_ms = &frame_recorder::_sleep_ms;
            host.log = &frame_recorder::_on_log;
            return host;
        }

        // Moves the clock to the time of game tic `tic`, so the next `MJ_Tick` runs that tic.
        void advance_to(const int tic) noexcept
        {
            _tic = tic;
            const auto tic_ms = static_cast<uint32_t>((static_cast<uint64_t>(tic) * 1000 + kTicRate - 1) / kTicRate);
            _now_ms = std::max(_now_ms, tic_ms);
        }

        const std::string& get_lines() const noexcept { return _lines; }

    private:
        static void _on_present(void* const user, const ::mj_frame_t* const frame) noexcept {
            static_cast<frame_recorder*>(user)->_record(*frame);
        }

        static void _on_exit(void*, const int code, const mj_u8char_t* const message) noexcept {
            std::cerr << std::format("The engine stopped with code {}: {}\n", code, to_string_view(message));
        }

        static uint32_t _get_ticks_ms(void* const user) noexcept { return static_cast<frame_recorder*>(user)->_now_ms; }
        static void _sleep_ms(void* const user, const uint32_t ms) noexcept { static_cast<frame_recorder*>(user)->_now_ms += ms; }

        static void _on_log(void*, const int level, const mj_u8char_t* const line) noexcept {
            (level == MJ_LOG_ERROR ? std::cerr : std::cout) << to_string_view(line) << '\n';
        }

        void _record(const ::mj_frame_t& frame)
        {
            const size_t pixels = static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height);
            const std::array hashes{
                hash_bytes(buffer_bytes(frame.indices, pixels)),
                hash_bytes(buffer_bytes(frame.palette, kPaletteColors)),
                hash_bytes(buffer_bytes(frame.rgb, pixels)),
                hash_bytes(buffer_bytes(frame.surface, pixels)),
                hash_bytes(buffer_bytes(frame.light, pixels)),
                hash_bytes(buffer_bytes(frame.facing, pixels)),
                hash_bytes(buffer_bytes(frame.things, static_cast<size_t>(frame.thing_count))),
                hash_bytes(buffer_bytes(frame.lines, static_cast<size_t>(frame.line_count))),
            };
            const auto out = std::back_inserter(_lines);
            std::format_to(out, "{}", _tic);
            for (const uint64_t hash : hashes) { std::format_to(out, " {:016x}", hash); }
            _lines += '\n';
        }

    private:
        std::string _lines{ "# tic indices palette rgb surface light facing things lines\n" };
        uint32_t _now_ms{};
        int _tic{};
    };

    void run(const std::filesystem::path& dll_path, const std::filesystem::path& iwad_path, const int tics, const std::filesystem::path& out_folder)
    {
        const std::filesystem::path config_folder = out_folder / "config";
        std::filesystem::create_directories(config_folder);

        const unique_module engine{ ::LoadLibraryW(dll_path.c_str()) };
        if (!engine) { throw std::runtime_error(std::format("Couldn't load the engine. (error {})", ::GetLastError())); }
        if (get_engine_function<::mj_get_api_version_fn>(engine.get(), "MJ_GetApiVersion")() != MJ_API_VERSION) {
            throw std::runtime_error("The engine has a different API version.");
        }
        const auto create = get_engine_function<::mj_create_fn>(engine.get(), "MJ_Create");
        const auto tick = get_engine_function<::mj_tick_fn>(engine.get(), "MJ_Tick");

        frame_recorder recorder;
        const ::mj_host_t host = recorder.make_host();
        const std::u8string iwad = iwad_path.u8string();
        const std::u8string config = config_folder.u8string();
        ::mj_options_t opts{};
        opts.iwad_path = iwad.c_str();
        opts.config_dir = config.c_str();
        opts.enable_gbuffer = 1;
        if (!create(&host, &opts)) { throw std::runtime_error("The engine didn't start."); }

        for (int tic = 1; tic <= tics; ++tic) {
            recorder.advance_to(tic);
            if (!tick()) { throw std::runtime_error(std::format("The engine stopped at tic {}.", tic)); }
        }

        std::ofstream file{ out_folder / "frames.txt", std::ios::binary };
        if (!(file << recorder.get_lines()).flush()) { throw std::runtime_error("Couldn't write frames.txt."); }
    }

} // namespace

int wmain(int argc, wchar_t** argv)
{
    const std::span args{ argv, static_cast<size_t>(argc) };
    if (args.size() != 5) {
        std::cerr << "usage: mjdoom_frame_hasher <MJDOOM.dll> <IWAD> <tics> <output folder>\n";
        return 2;
    }
    try {
        run(args[1], args[2], std::stoi(args[3]), args[4]);
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
