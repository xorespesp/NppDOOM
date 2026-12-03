#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include "mjdoom/mjdoom.h"

// Turns engine frames into text and cell colours for the render modes.
namespace nppdoom::rasterizer
{
    struct gray_image final
    {
        int width{ 0 }, height{ 0 };
        std::vector<uint8_t> pixels;

        void resize(const int w, const int h) { width = w; height = h; pixels.resize(static_cast<size_t>(w) * h); }
        uint8_t get_pixel(const int x, const int y) const noexcept { return pixels[static_cast<size_t>(y) * width + x]; }
    };

    // Row `row` of a row-major array whose rows are `row_length` items long.
    template <std::ranges::contiguous_range Items>
    auto slice_row(Items&& items, const int row_length, const int row)
    {
        return std::span(items).subspan(static_cast<size_t>(row) * static_cast<size_t>(row_length), static_cast<size_t>(row_length));
    }

    // Row-major text buffer, `cols` cells per row and rows `stride` bytes apart.
    struct text_grid final
    {
        int cols{ 0 }, rows{ 0 }, stride{ 0 };
        std::span<char> text;

        // The `cols` cells of row `row`, without its line end.
        std::span<char> get_row_cells(const int row) const { return slice_row(text, stride, row).first(static_cast<size_t>(cols)); }
    };

    // One frame's G-buffer from the engine. (layout in mjdoom.h)
    struct gbuffer_view final
    {
        std::span<const uint16_t> surface;
        std::span<const uint8_t> light, facing;
        std::span<const ::mj_thing_t> things;
        std::span<const ::mj_line_t> lines;
        int width{ MJ_FRAME_WIDTH }, height{ MJ_FRAME_HEIGHT };

        uint16_t get_surface(const int x, const int y) const noexcept { return surface[this->_offset(x, y)]; }
        uint8_t get_light(const int x, const int y) const noexcept { return light[this->_offset(x, y)]; }
        uint8_t get_facing(const int x, const int y) const noexcept { return facing[this->_offset(x, y)]; }

    private:
        size_t _offset(const int x, const int y) const noexcept { return static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x); }
    };

    // The frame's pixels, 0x00RRGGBB (BGRA in memory).
    std::span<const uint32_t> frame_rgb_pixels(const ::mj_frame_t& frame);

    // The frame's G-buffer, its spans empty while the engine has it off.
    gbuffer_view frame_gbuffer(const ::mj_frame_t& frame);

    using tone_lut = std::array<uint8_t, 256>;

    tone_lut make_gamma_lut(double gamma);

    // BT.601 luma of a BGRA buffer.
    void to_gray(std::span<const uint32_t> bgra, int width, int height, gray_image& out);

    // Resizes by averaging the source area under each output pixel. (slight upscaling works too)
    // Keeps its filter weights and buffers between calls. (they change only with the sizes)
    class area_resizer final
    {
    public:
        // Over `channels` interleaved 8-bit values.
        void resize(std::span<const uint8_t> src, int src_w, int src_h, int channels, int dst_w, int dst_h, std::span<uint8_t> dst);
        // Over BGRA pixels, each channel on its own.
        void resize(std::span<const uint32_t> src, int src_w, int src_h, int dst_w, int dst_h, std::span<uint32_t> dst);
        void resize(const gray_image& src, int dst_w, int dst_h, gray_image& dst);

    private:
        struct filter_tap final
        {
            int src;
            float weight;
        };

        // Filter weights of each destination pixel along one axis.
        struct axis_taps final
        {
            int src_size{ -1 }, dst_size{ -1 };
            std::vector<std::vector<filter_tap>> taps;

            void fit(int src, int dst);
        };

        axis_taps _taps_x, _taps_y;
        std::vector<float> _horizontal_pass;    // `src_h` rows of `dst_w` pixels
    };


    //
    // Text from the G-buffer
    //

    struct glyph_options final
    {
        const tone_lut* tone{ nullptr };     // curve applied to the picture brightness
        float texture_mix{ 0.3f };          // how much wall/flat texture brightness leaks into the light tone
        bool dark_background{ true };
        bool texture_detail{ false };       // visible level fills follow the picture brightness
    };

    // What a cell shows, which picks its glyph and colour.
    enum class cell_look : uint8_t
    {
        overlay,        // 2D parts (HUD, menus), no G-buffer data
        wall,
        floor,
        ceiling,
        sky,
        held_light,     // fist, pistol or chainsaw in hand
        held_medium,    // shotgun or chaingun in hand
        held_heavy,     // super shotgun, rocket launcher or plasma rifle in hand
        held_super,     // BFG9000 in hand
        usable,         // wall of a line with an action: door, switch, lift
        exit,           // wall of a level exit line
        monster,        // first sprite look, every look after it is a sprite
        projectile,
        health,
        armor,
        weapon_melee,   // chainsaw to pick up
        weapon_medium,  // shotgun or chaingun to pick up
        weapon_heavy,   // super shotgun, rocket launcher or plasma rifle to pick up
        weapon_super,   // BFG9000 to pick up
        ammo,
        key_blue,
        key_yellow,
        key_red,
        powerup,        // any other pickup
        barrel,
        obstacle,       // decoration that blocks the way
        decoration,     // corpses, gore and decoration you can walk through
        count,
    };

    // Glyph of the looks drawn with a single glyph, 0 for the ramp-drawn ones.
    constexpr auto kLookGlyphs = std::to_array<char>({
        0,      // overlay
        0,      // wall
        0,      // floor
        0,      // ceiling
        ' ',    // sky
        0,      // held_light
        0,      // held_medium
        0,      // held_heavy
        0,      // held_super
        '#',    // usable
        '>',    // exit
        0,      // monster
        '*',    // projectile
        '+',    // health
        '[',    // armor
        '(',    // weapon_melee
        ')',    // weapon_medium
        ')',    // weapon_heavy
        ')',    // weapon_super
        '!',    // ammo
        '&',    // key_blue
        '&',    // key_yellow
        '&',    // key_red
        '$',    // powerup
        '0',    // barrel
        '%',    // obstacle
        'o',    // decoration
    });
    static_assert(kLookGlyphs.size() == static_cast<size_t>(cell_look::count));

    // Base text colour per look, 0xRRGGBB for dark themes, 0 for the editor text colour.
    // Hues go only to entities that matter in play, the held weapon and the exit.
    constexpr auto kLookColors = std::to_array<uint32_t>({
        0,          // overlay
        0,          // wall
        0,          // floor
        0,          // ceiling
        0,          // sky
        0x505AC8,   // held_light: dark blue, as weapons to pick up
        0x6E64F0,   // held_medium: indigo
        0x9664FF,   // held_heavy: blue violet
        0xC864FF,   // held_super: violet
        0,          // usable
        0xF05ADC,   // exit: magenta
        0xFF463C,   // monster: red
        0xFF8C1E,   // projectile: orange
        0x5AE66E,   // health: green
        0x3CC896,   // armor: teal green
        0x505AC8,   // weapon_melee: dark blue, the colder end against red monsters
        0x6E64F0,   // weapon_medium: indigo
        0x9664FF,   // weapon_heavy: blue violet
        0xC864FF,   // weapon_super: violet
        0x6EC85A,   // ammo: green
        0x5A8CFF,   // key_blue
        0xFFDC3C,   // key_yellow
        0xFF7878,   // key_red: lighter than monsters
        0x5ADCE6,   // powerup: cyan
        0xD29646,   // barrel: amber
        0,          // obstacle
        0,          // decoration
    });
    static_assert(kLookColors.size() == static_cast<size_t>(cell_look::count));

    // Strength of that colour per look, from the editor background (0) to the full colour (1).
    // Plain level surfaces and decorations are dimmer than what matters in play, and weapons go by firepower.
    constexpr auto kLookTones = std::to_array<float>({
        1.0f,       // overlay
        0.75f,      // wall
        0.55f,      // floor
        0.35f,      // ceiling
        0.5f,       // sky: outlines along the skyline
        0.55f,      // held_light
        0.75f,      // held_medium
        0.9f,       // held_heavy
        1.0f,       // held_super
        1.0f,       // usable: its glyph tells it apart
        1.0f,       // exit
        1.0f,       // monster
        1.0f,       // projectile
        1.0f,       // health
        1.0f,       // armor
        0.55f,      // weapon_melee
        0.75f,      // weapon_medium
        0.9f,       // weapon_heavy
        1.0f,       // weapon_super
        1.0f,       // ammo
        1.0f,       // key_blue
        1.0f,       // key_yellow
        1.0f,       // key_red
        1.0f,       // powerup
        1.0f,       // barrel
        0.5f,       // obstacle
        0.4f,       // decoration
    });
    static_assert(kLookTones.size() == static_cast<size_t>(cell_look::count));
    static_assert([] {
        for (const float tone : kLookTones) {
            if (tone <= 0.0f || tone > 1.0f) { return false; }
        }
        return true;
    }(), "every look needs a tone in (0, 1]");

    // Pixels [begin, end) along one axis.
    struct pixel_range final
    {
        int begin{ 0 }, end{ 0 };
    };

    // G-buffer pixels under one text cell.
    struct pixel_rect final
    {
        pixel_range x, y;
    };

    // G-buffer pixels under the text cell at column `x`, row `y` of `grid`.
    pixel_rect cell_pixel_rect(const gbuffer_view& gb, const text_grid& grid, int x, int y);

    // What the G-buffer holds under one text cell.
    struct cell_info final
    {
        float light{ 0.0f };                    // mean light level of the pixels of `id`
        uint16_t id{ MJ_SURFACE_NONE };         // surface with the most pixels
        uint8_t facing{ 0 };                    // facing of that surface, walls only
        cell_look look{ cell_look::overlay };   // what the cell shows
    };

    // What the G-buffer holds under every cell of `grid`. (row-major, `grid.cols` x `grid.rows`)
    void read_cells(const gbuffer_view& gb, const text_grid& grid, std::vector<cell_info>& cells);

    // Writes the frame as text into `grid`, given its `cells` from `read_cells` and the picture brightness of each cell.
    void write_glyphs(const gray_image& cell_brightness, const gbuffer_view& gb, const text_grid& grid, std::span<const cell_info> cells, const glyph_options& opt);

    // Surface debug view colour of one cell as 0xBBGGRR, none for 2D parts.
    std::optional<uint32_t> surface_debug_color(const gbuffer_view& gb, const pixel_rect& rect);


    //
    // True colour modes
    //

    constexpr int kCubeLevels{ 6 };

    // A colour of the cube the true colour modes ink with, a level in [0, `kCubeLevels`) per channel.
    struct cube_color final
    {
        int r{ 0 }, g{ 0 }, b{ 0 };

        int get_index() const noexcept { return (r * kCubeLevels + g) * kCubeLevels + b; }
    };

    // Ink of a cell for the true colour modes, from the cell's average picture colour as BGRA.
    cube_color true_color_ink(uint32_t bgra);

    // Cube colour index per byte of `grid` for the true colour modes, given the average picture colour per cell.
    // Blanks and line ends take the colour before them in the row, as each colour change costs Scintilla a draw call.
    void write_cube_bytes(const text_grid& grid, std::span<const uint32_t> cell_bgra, std::vector<uint8_t>& out);


    //
    // Backdrop mode
    //

    // Backdrop of a cell for the backdrop mode as 0xBBGGRR, none for cells left black.
    std::optional<uint32_t> backdrop_color(cell_look look, uint32_t bgra);

} // namespace
