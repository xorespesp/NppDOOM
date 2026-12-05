#include "rasterizer.hh"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>

namespace nppdoom::rasterizer
{
    namespace
    {
        // Empty when `data` is `NULL`, as the G-buffer arrays are while it is off.
        template <class T>
        std::span<const T> span_from_nullable(const T* const data, const int count)
        {
            return data ? std::span<const T>{ data, static_cast<size_t>(std::max(count, 0)) } : std::span<const T>{};
        }

        // `ramp` runs from no ink to the most ink. Bright cells get more ink on a dark background and less on a light one.
        char ramp_glyph(const std::string_view ramp, const float brightness, const bool dark_background)
        {
            const float ink = std::clamp(dark_background ? brightness : 1.0f - brightness, 0.0f, 1.0f);
            return ramp[static_cast<size_t>(ink * static_cast<float>(ramp.size() - 1) + 0.5f)];
        }

        // Glyph for an outline running at `slope_deg` (0..180 deg, y up), `low` when it sits in the lower half of the cell.
        char slope_glyph(const double slope_deg, const bool low)
        {
            // Glyphs are taller than wide, so `/` and `\` cover fairly steep lines.
            if (slope_deg < 20.0 || slope_deg >= 160.0) { return low ? '_' : '-'; }
            if (slope_deg < 75.0) { return '/'; }
            if (slope_deg < 105.0) { return '|'; }
            return '\\';
        }

        // Dominant axis (y-up degrees) of a 2x2 second-moment matrix given in y-down image coordinates.
        double axis_degrees(const double mxx, const double myy, const double mxy)
        {
            const double axis_down = 0.5 * std::atan2(2.0 * mxy, mxx - myy) * 180.0 / std::numbers::pi;
            double deg = std::fmod(-axis_down, 180.0);
            if (deg < 0.0) { deg += 180.0; }
            return deg;
        }

        constexpr bool is_sprite(const cell_look look) { return look >= cell_look::monster && look < cell_look::count; }
        constexpr bool is_held_weapon(const cell_look look) { return look >= cell_look::held_light && look <= cell_look::held_super; }

        // Ramps for the other looks, from no ink to the most ink.
        // Outside 2D parts no two kinds share a glyph, except in `kTextureRamp`.
        constexpr std::string_view kOverlayRamp{ " .`:_+*?%S#@" };
        constexpr std::string_view kWallRamp{ " '\"" };
        constexpr std::string_view kFloorRamp{ ".," };              // no blank (walkable floor always shows)
        constexpr std::string_view kCeilingRamp{ " `" };
        constexpr std::string_view kHeldWeaponRamp{ " :;" };
        constexpr std::string_view kTextureRamp{ "`.,':;\"~^" };    // level fills with `glyph_options::texture_detail`, no blank
        constexpr float kTextureCurve{ 0.75f };                     // lifts midtones toward the denser glyphs
        constexpr std::string_view kMonsterRamp{ "xXHM@" };

        constexpr float kSpriteCover{ 0.25f };                      // share of a cell a sprite needs to claim it

        // Doom's own numbering in `mj_thing_t`, `mj_line_t` and the held weapon surface index. (vanilla values from info.h, p_mobj.h, doomdata.h, doomdef.h)
        namespace doom
        {
            constexpr uint32_t MF_SPECIAL{ 0x1 }, MF_SOLID{ 0x2 }, MF_SHOOTABLE{ 0x4 }, MF_MISSILE{ 0x10000 }, MF_NOBLOOD{ 0x80000 }, MF_CORPSE{ 0x100000 };
            constexpr uint16_t ML_SECRET{ 32 };
            constexpr uint16_t SPR_ARM1{ 55 }, SPR_ARM2{ 56 }, SPR_BON1{ 60 }, SPR_BON2{ 61 }, SPR_BKEY{ 62 }, SPR_RKEY{ 63 }, SPR_YKEY{ 64 },
                SPR_BSKU{ 65 }, SPR_RSKU{ 66 }, SPR_YSKU{ 67 }, SPR_STIM{ 68 }, SPR_MEDI{ 69 }, SPR_CLIP{ 78 }, SPR_AMMO{ 79 }, SPR_ROCK{ 80 },
                SPR_BROK{ 81 }, SPR_CELL{ 82 }, SPR_CELP{ 83 }, SPR_SHEL{ 84 }, SPR_SBOX{ 85 }, SPR_BPAK{ 86 }, SPR_BFUG{ 87 }, SPR_MGUN{ 88 },
                SPR_CSAW{ 89 }, SPR_LAUN{ 90 }, SPR_PLAS{ 91 }, SPR_SHOT{ 92 }, SPR_SGN2{ 93 };
            constexpr uint16_t wp_fist{ 0 }, wp_pistol{ 1 }, wp_shotgun{ 2 }, wp_chaingun{ 3 }, wp_missile{ 4 }, wp_plasma{ 5 }, wp_bfg{ 6 },
                wp_chainsaw{ 7 }, wp_supershotgun{ 8 };

            // Line specials that end the level. (switch 11, 51; walk-over 52, 124)
            constexpr bool is_exit_special(const uint16_t special) { return special == 11 || special == 51 || special == 52 || special == 124; }

            // The key a locked door needs, by its line special. (manual 26-28, 32-34; switch or shot 99, 133-137)
            constexpr std::optional<cell_look> locked_door_key(const uint16_t special)
            {
                switch (special) {
                case 26: case 32: case 99: case 133:  return cell_look::key_blue;
                case 27: case 34: case 136: case 137: return cell_look::key_yellow;
                case 28: case 33: case 134: case 135: return cell_look::key_red;
                default:                              return std::nullopt;
                }
            }
        }

        // Pickups go by sprite, as in `P_TouchSpecialThing`. Everything else goes by its current flags.
        cell_look thing_look(const ::mj_thing_t& thing)
        {
            using namespace doom;
            if (thing.flags & MF_MISSILE) { return cell_look::projectile; }
            if (thing.flags & MF_SPECIAL) {
                switch (thing.sprite) {
                case SPR_STIM: case SPR_MEDI: case SPR_BON1:
                    return cell_look::health;
                case SPR_ARM1: case SPR_ARM2: case SPR_BON2:
                    return cell_look::armor;
                case SPR_CSAW:
                    return cell_look::weapon_melee;
                case SPR_SHOT: case SPR_MGUN:
                    return cell_look::weapon_medium;
                case SPR_SGN2: case SPR_LAUN: case SPR_PLAS:
                    return cell_look::weapon_heavy;
                case SPR_BFUG:
                    return cell_look::weapon_super;
                case SPR_CLIP: case SPR_AMMO: case SPR_SHEL: case SPR_SBOX: case SPR_ROCK: case SPR_BROK: case SPR_CELL: case SPR_CELP: case SPR_BPAK:
                    return cell_look::ammo;
                case SPR_BKEY: case SPR_BSKU:
                    return cell_look::key_blue;
                case SPR_YKEY: case SPR_YSKU:
                    return cell_look::key_yellow;
                case SPR_RKEY: case SPR_RSKU:
                    return cell_look::key_red;
                default:
                    return cell_look::powerup;
                }
            }
            if (thing.flags & MF_CORPSE) { return cell_look::decoration; }
            if (thing.flags & MF_SHOOTABLE) { return (thing.flags & MF_NOBLOOD) ? cell_look::barrel : cell_look::monster; }
            return (thing.flags & MF_SOLID) ? cell_look::obstacle : cell_look::decoration;
        }

        // `weapon` is a `weapontype_t`, ranked by firepower like the weapons to pick up.
        cell_look held_weapon_look(const unsigned weapon)
        {
            using namespace doom;
            switch (weapon) {
            case wp_shotgun: case wp_chaingun:
                return cell_look::held_medium;
            case wp_supershotgun: case wp_missile: case wp_plasma:
                return cell_look::held_heavy;
            case wp_bfg:
                return cell_look::held_super;
            case wp_fist: case wp_pistol: case wp_chainsaw:
            default:
                return cell_look::held_light;
            }
        }

        cell_look line_look(const ::mj_line_t& line)
        {
            if (line.special == 0) { return cell_look::wall; }
            if (doom::is_exit_special(line.special)) { return cell_look::exit; }
            // Secret doors stay hidden, as on the automap.
            return (line.flags & doom::ML_SECRET) ? cell_look::wall : cell_look::usable;
        }

        cell_look surface_look(const gbuffer_view& gb, const uint16_t id)
        {
            const unsigned index = static_cast<unsigned>(id & MJ_SURFACE_INDEX_MASK);
            switch (MJ_SURFACE_KIND(id)) {
            case MJ_SURFACE_WALL:    return index < gb.lines.size() ? line_look(gb.lines[index]) : cell_look::wall;
            case MJ_SURFACE_FLOOR:   return cell_look::floor;
            case MJ_SURFACE_CEILING: return cell_look::ceiling;
            case MJ_SURFACE_SKY:     return cell_look::sky;
            case MJ_SURFACE_THING:   return index < gb.things.size() ? thing_look(gb.things[index]) : cell_look::decoration;
            case MJ_SURFACE_WEAPON:  return held_weapon_look(index);
            default:                 return cell_look::overlay;
            }
        }

        // Pixels covered by text cell `cell` out of `cell_count` along an axis `pixel_count` pixels long.
        pixel_range cell_pixel_range(const int cell, const int cell_count, const int pixel_count)
        {
            const int begin = cell * pixel_count / cell_count;
            const int end = std::min(std::max(begin + 1, (cell + 1) * pixel_count / cell_count), pixel_count);
            return { std::min(begin, end - 1), end };
        }

        // Reads the G-buffer pixels of one text cell.
        // A sprite that covers `kSpriteCover` of it claims the cell, so small sprites don't vanish. Monsters go first.
        cell_info read_cell(const gbuffer_view& gb, const pixel_rect& rect)
        {
            const auto [x0, x1] = rect.x;
            const auto [y0, y1] = rect.y;
            // A cell covers only a few pixels, so a small linear table is enough.
            std::array<uint16_t, 64> ids{};
            std::array<int, 64> counts{};
            std::array<int, 64> light_sums{};
            std::array<uint8_t, 64> facings{};
            size_t n = 0;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const uint16_t id = gb.get_surface(x, y);
                    size_t k = 0;
                    while (k < n && ids[k] != id) { ++k; }
                    if (k == n) {
                        if (n == ids.size()) { continue; }
                        ids[n] = id;
                        counts[n] = 0;
                        light_sums[n] = 0;
                        facings[n] = gb.facing.empty() ? uint8_t{ 0 } : gb.get_facing(x, y);
                        ++n;
                    }
                    counts[k]++;
                    light_sums[k] += gb.get_light(x, y);
                }
            }

            cell_info cell;
            if (n == 0) { return cell; }
            std::array<cell_look, 64> looks{};
            size_t best = 0, best_sprite = n;
            int monster_pixels = 0, sprite_pixels = 0;
            for (size_t k = 0; k < n; ++k) {
                looks[k] = surface_look(gb, ids[k]);
                if (counts[k] > counts[best]) { best = k; }
                if (looks[k] == cell_look::monster) {
                    monster_pixels += counts[k];
                }
                else if (is_sprite(looks[k])) {
                    sprite_pixels += counts[k];
                    if (best_sprite == n || counts[k] > counts[best_sprite]) { best_sprite = k; }
                }
            }
            cell.id = ids[best];
            cell.light = static_cast<float>(light_sums[best]) / static_cast<float>(counts[best]);
            cell.facing = facings[best];
            const float claim = kSpriteCover * static_cast<float>((x1 - x0) * (y1 - y0));
            if (static_cast<float>(monster_pixels) >= claim) { cell.look = cell_look::monster; }
            else if (static_cast<float>(sprite_pixels) >= claim) { cell.look = looks[best_sprite]; }
            else { cell.look = looks[best]; }
            return cell;
        }

        // Outline glyph for the pixels of one text cell, or 0 if no two 3D surfaces meet in it.
        char outline_glyph(const gbuffer_view& gb, const pixel_rect& rect)
        {
            const auto [x0, x1] = rect.x;
            const auto [y0, y1] = rect.y;
            // DOOM pixels are 1.2 times taller than wide on a 4:3 screen.
            constexpr double kPixelAspect = 1.2;

            int vertical = 0, horizontal = 0, floor_edges = 0;
            double sum_x = 0.0, sum_y = 0.0, sum_xx = 0.0, sum_yy = 0.0, sum_xy = 0.0;
            const auto add = [&](const double px, const double py_pixels, const uint16_t a, const uint16_t b) {
                const double py = py_pixels * kPixelAspect;
                sum_x += px; sum_y += py;
                sum_xx += px * px; sum_yy += py * py; sum_xy += px * py;
                if ((MJ_SURFACE_KIND(a) == MJ_SURFACE_FLOOR) != (MJ_SURFACE_KIND(b) == MJ_SURFACE_FLOOR)) { ++floor_edges; }
            };

            // Each boundary belongs to the cell of its left or upper pixel, so none is counted twice.
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const uint16_t id = gb.get_surface(x, y);
                    if (MJ_SURFACE_KIND(id) == MJ_SURFACE_NONE) { continue; }
                    if (x + 1 < gb.width) {
                        const uint16_t right = gb.get_surface(x + 1, y);
                        if (right != id && MJ_SURFACE_KIND(right) != MJ_SURFACE_NONE) { ++vertical; add(x + 1.0, y + 0.5, id, right); }
                    }
                    if (y + 1 < gb.height) {
                        const uint16_t below = gb.get_surface(x, y + 1);
                        if (below != id && MJ_SURFACE_KIND(below) != MJ_SURFACE_NONE) { ++horizontal; add(x + 0.5, y + 1.0, id, below); }
                    }
                }
            }

            const int n = vertical + horizontal;
            if (n == 0) { return 0; }

            const double mean_row = sum_y / n / kPixelAspect;
            const bool low = (mean_row - y0) / (y1 - y0) > 0.5;
            char glyph = 0;
            if (horizontal == 0) { glyph = '|'; }
            else if (vertical == 0) { glyph = low ? '_' : '-'; }
            else {
                // The outline runs along the principal axis of the boundary points.
                const double mx = sum_x / n, my = sum_y / n;
                glyph = slope_glyph(axis_degrees(sum_xx / n - mx * mx, sum_yy / n - my * my, sum_xy / n - mx * my), low);
            }
            // `=` marks the floor edge, the outline of where the player can walk.
            if ((glyph == '_' || glyph == '-') && floor_edges * 2 >= n) { glyph = '='; }
            return glyph;
        }

        constexpr double kTrueSaturation{ 1.6 };    // brings out Doom's muted reds, browns and greens
        constexpr double kTrueMinPeak{ 110.0 };     // minimum for the brightest channel, so dark cells show on black
        constexpr double kTrueLiftGamma{ 0.45 };    // brightness curve the ink follows

        constexpr double kBackdropLiftGamma{ 0.5 };    // lifts dark colours, so dim and far walls get a backdrop
        constexpr double kBackdropScale{ 0.45 };       // keeps the backdrop well below the glyphs drawn on it

    } // namespace


    std::span<const uint32_t> frame_rgb_pixels(const ::mj_frame_t& frame)
    {
        return span_from_nullable(frame.rgb, frame.width * frame.height);
    }

    gbuffer_view frame_gbuffer(const ::mj_frame_t& frame)
    {
        const int pixels = frame.width * frame.height;
        return {
            .surface = span_from_nullable(frame.surface, pixels),
            .light = span_from_nullable(frame.light, pixels),
            .facing = span_from_nullable(frame.facing, pixels),
            .things = span_from_nullable(frame.things, frame.thing_count),
            .lines = span_from_nullable(frame.lines, frame.line_count),
            .width = frame.width,
            .height = frame.height,
        };
    }

    tone_lut make_gamma_lut(const double gamma)
    {
        tone_lut lut{};
        for (int i = 0; i < 256; ++i) {
            lut[static_cast<size_t>(i)] = static_cast<uint8_t>(std::clamp(std::pow(i / 255.0, gamma) * 255.0 + 0.5, 0.0, 255.0));
        }
        return lut;
    }

    void to_gray(const std::span<const uint32_t> bgra, const int width, const int height, gray_image& out)
    {
        out.resize(width, height);
        std::ranges::transform(bgra.first(out.pixels.size()), out.pixels.begin(), [](const uint32_t p) {
            const uint32_t b = p & 0xFF, g = (p >> 8) & 0xFF, r = (p >> 16) & 0xFF;
            return static_cast<uint8_t>((r * 299 + g * 587 + b * 114 + 500) / 1000);
        });
    }

    void area_resizer::axis_taps::fit(const int src, const int dst)
    {
        if (src == src_size && dst == dst_size) { return; }
        src_size = src;
        dst_size = dst;
        taps.assign(static_cast<size_t>(dst), {});
        const double scale = static_cast<double>(src) / dst;
        for (int d = 0; d < dst; ++d) {
            const double begin = d * scale, end = (d + 1) * scale;
            for (int s = static_cast<int>(begin); s < src && s < end; ++s) {
                const double overlap = std::min(end, s + 1.0) - std::max(begin, static_cast<double>(s));
                if (overlap > 1e-9) { taps[static_cast<size_t>(d)].push_back({ s, static_cast<float>(overlap / scale) }); }
            }
        }
    }

    void area_resizer::resize(
        const std::span<const uint8_t> src, const int src_w, const int src_h, const int channels,
        const int dst_w, const int dst_h, const std::span<uint8_t> dst)
    {
        _taps_x.fit(src_w, dst_w);
        _taps_y.fit(src_h, dst_h);

        // Horizontal pass into floats, then vertical pass into bytes.
        const size_t channel_count = static_cast<size_t>(channels);
        const int src_row_len = src_w * channels, row_len = dst_w * channels;
        _horizontal_pass.resize(static_cast<size_t>(src_h) * static_cast<size_t>(row_len));
        for (int y = 0; y < src_h; ++y) {
            const auto s = slice_row(src, src_row_len, y);
            const auto t = slice_row(_horizontal_pass, row_len, y);
            for (int x = 0; x < dst_w; ++x) {
                for (size_t c = 0; c < channel_count; ++c) {
                    float acc = 0.0f;
                    for (const filter_tap& tap : _taps_x.taps[static_cast<size_t>(x)]) { acc += s[static_cast<size_t>(tap.src) * channel_count + c] * tap.weight; }
                    t[static_cast<size_t>(x) * channel_count + c] = acc;
                }
            }
        }
        for (int y = 0; y < dst_h; ++y) {
            const auto d = slice_row(dst, row_len, y);
            for (size_t i = 0; i < d.size(); ++i) {
                float acc = 0.0f;
                for (const filter_tap& tap : _taps_y.taps[static_cast<size_t>(y)]) { acc += _horizontal_pass[static_cast<size_t>(tap.src) * d.size() + i] * tap.weight; }
                d[i] = static_cast<uint8_t>(std::clamp(acc + 0.5f, 0.0f, 255.0f));
            }
        }
    }

    void area_resizer::resize(
        const std::span<const uint32_t> src, const int src_w, const int src_h,
        const int dst_w, const int dst_h, const std::span<uint32_t> dst)
    {
        const std::span<const uint8_t> src_bytes{ reinterpret_cast<const uint8_t*>(src.data()), src.size_bytes() };
        const std::span<uint8_t> dst_bytes{ reinterpret_cast<uint8_t*>(dst.data()), dst.size_bytes() };
        this->resize(src_bytes, src_w, src_h, 4, dst_w, dst_h, dst_bytes);
    }

    void area_resizer::resize(const gray_image& src, const int dst_w, const int dst_h, gray_image& dst)
    {
        dst.resize(dst_w, dst_h);
        this->resize(src.pixels, src.width, src.height, 1, dst_w, dst_h, dst.pixels);
    }


    //
    // Text from the G-buffer
    //

    pixel_rect cell_pixel_rect(const gbuffer_view& gb, const text_grid& grid, const int x, const int y)
    {
        return { cell_pixel_range(x, grid.cols, gb.width), cell_pixel_range(y, grid.rows, gb.height) };
    }

    void read_cells(const gbuffer_view& gb, const text_grid& grid, std::vector<cell_info>& cells)
    {
        cells.resize(static_cast<size_t>(grid.cols) * static_cast<size_t>(grid.rows));
        for (int y = 0; y < grid.rows; ++y) {
            const auto row = slice_row(cells, grid.cols, y);
            for (int x = 0; x < grid.cols; ++x) {
                row[static_cast<size_t>(x)] = read_cell(gb, cell_pixel_rect(gb, grid, x, y));
            }
        }
    }

    // Sprites fill their cells, the rest gets outlines where surfaces meet and glyphs from its look elsewhere.
    void write_glyphs(const gray_image& cell_brightness, const gbuffer_view& gb, const text_grid& grid, const std::span<const cell_info> cells, const glyph_options& opt)
    {
        const auto cell_at = [&](const int x, const int y) -> const cell_info& { return slice_row(cells, grid.cols, y)[static_cast<size_t>(x)]; };
        const auto is_monster = [&](const int x, const int y) {
            return x >= 0 && y >= 0 && x < grid.cols && y < grid.rows && cell_at(x, y).look == cell_look::monster;
        };

        const auto glyph_of = [&](const int x, const int y) -> char {
            const cell_info& cell = cell_at(x, y);
            const cell_look look = cell.look;
            const char look_glyph = kLookGlyphs[static_cast<size_t>(look)];

            uint8_t v = cell_brightness.get_pixel(x, y);
            if (opt.tone) { v = (*opt.tone)[v]; }
            const float image = v / 255.0f;

            if (look == cell_look::overlay) { return ramp_glyph(kOverlayRamp, image, opt.dark_background); }
            // Start at 0.3 so monsters in the dark still show.
            if (look == cell_look::monster) { return ramp_glyph(kMonsterRamp, 0.3f + 0.7f * image, opt.dark_background); }
            if (is_sprite(look)) { return look_glyph; }
            // Blank the level cells next to a monster so it stands out.
            if (!is_held_weapon(look) && (is_monster(x - 1, y) || is_monster(x + 1, y) || is_monster(x, y - 1) || is_monster(x, y + 1))) {
                return ' ';
            }
            if (const char edge = outline_glyph(gb, cell_pixel_rect(gb, grid, x, y))) { return edge; }
            if (look_glyph) { return look_glyph; }
            if (is_held_weapon(look)) { return ramp_glyph(kHeldWeaponRamp, image, opt.dark_background); }

            // Only walls, floors and ceilings are left. Light level 0 is the brightest of the 32 colormaps.
            const float lit = 1.0f - std::min(cell.light, static_cast<float>(MJ_LIGHT_LEVELS - 1)) / (MJ_LIGHT_LEVELS - 1);
            float shaded = lit * (1.0f - opt.texture_mix) + image * opt.texture_mix;
            if (look == cell_look::wall) {
                // Darken walls that turn away from the viewer, to bring out corners.
                // Squaring and scaling leave only the brightest walls at the densest glyph.
                const float facing_cos = static_cast<float>(std::cos(cell.facing * (2.0 * std::numbers::pi / 256.0)));
                shaded *= 0.5f + 0.5f * std::max(facing_cos, 0.0f);
                shaded = 0.85f * shaded * shaded;
            }
            const std::string_view ramp = (look == cell_look::wall) ? kWallRamp : (look == cell_look::floor) ? kFloorRamp : kCeilingRamp;
            const char glyph = ramp_glyph(ramp, shaded, opt.dark_background);
            // Lighting decides whether a level cell shows at all, the picture brightness then its glyph.
            return (opt.texture_detail && glyph != ' ') ? ramp_glyph(kTextureRamp, std::pow(image, kTextureCurve), opt.dark_background) : glyph;
        };

        for (int y = 0; y < grid.rows; ++y) {
            const std::span<char> row = grid.get_row_cells(y);
            for (int x = 0; x < grid.cols; ++x) {
                row[static_cast<size_t>(x)] = glyph_of(x, y);
            }
        }
    }

    // The map as a view-space normal map, doors and exits in fixed colours, and locked doors and exits striped.
    std::optional<uint32_t> gbuffer_color(const gbuffer_view& gb, const text_grid& grid, const int x, const int y)
    {
        // Map colour = kNormalMid + kNormalScale * normal. (0.5 and 0.5 give the usual (n + 1) / 2)
        constexpr double kNormalMid{ 0.50 }, kNormalScale{ 0.30 };
        // Fixed colours as 0xRRGGBB, in tones that sit with the normal map.
        constexpr uint32_t kDoor{ 0xE6E6E6 };       // doors, switches and lifts that need no key
        constexpr uint32_t kBlueKeyDoor{ 0x4D66FF }, kYellowKeyDoor{ 0xFFE659 }, kRedKeyDoor{ 0xFF4D4D };
        constexpr uint32_t kExit{ 0xF259F2 };
        constexpr uint32_t kSky{ 0x333366 };
        constexpr double kStripeShade{ 0.35 };      // every other row of a striped cell

        const pixel_rect rect = cell_pixel_rect(gb, grid, x, y);
        const cell_info cell = read_cell(gb, rect);
        double r = 0.0, g = 0.0, b = 0.0;
        // The normal is in view space: x to the right of the screen, y up, z towards the viewer.
        const auto from_normal = [&](const double nx, const double ny, const double nz) {
            r = kNormalMid + kNormalScale * nx;
            g = kNormalMid + kNormalScale * ny;
            b = kNormalMid + kNormalScale * nz;
        };
        const auto from_rgb = [&](const uint32_t rgb) {
            r = ((rgb >> 16) & 0xFF) / 255.0;
            g = ((rgb >> 8) & 0xFF) / 255.0;
            b = (rgb & 0xFF) / 255.0;
        };
        bool striped = false;
        switch (cell.look) {
        case cell_look::floor:      from_normal(0.0, 1.0, 0.0); break;
        case cell_look::ceiling:    from_normal(0.0, -1.0, 0.0); break;
        case cell_look::wall: {
            // Walls stand upright, so their normal is level and the facing angle is all of it.
            const double a = cell.facing * (2.0 * std::numbers::pi / 256.0);
            from_normal(std::sin(a), 0.0, std::cos(a));
            break;
        }
        case cell_look::sky:        from_rgb(kSky); break;
        case cell_look::usable: {
            const unsigned index = static_cast<unsigned>(cell.id & MJ_SURFACE_INDEX_MASK);
            const std::optional<cell_look> key = index < gb.lines.size() ? doom::locked_door_key(gb.lines[index].special) : std::nullopt;
            if (!key) { from_rgb(kDoor); break; }
            from_rgb(*key == cell_look::key_blue ? kBlueKeyDoor : *key == cell_look::key_yellow ? kYellowKeyDoor : kRedKeyDoor);
            striped = true;
            break;
        }
        case cell_look::exit:       from_rgb(kExit); striped = true; break;
        // 2D parts, the weapon in hand and things keep their picture colour.
        case cell_look::overlay:
        case cell_look::held_light: case cell_look::held_medium: case cell_look::held_heavy: case cell_look::held_super:
        case cell_look::monster: case cell_look::projectile: case cell_look::health: case cell_look::armor:
        case cell_look::weapon_melee: case cell_look::weapon_medium: case cell_look::weapon_heavy: case cell_look::weapon_super:
        case cell_look::ammo: case cell_look::key_blue: case cell_look::key_yellow: case cell_look::key_red:
        case cell_look::powerup: case cell_look::barrel: case cell_look::obstacle: case cell_look::decoration:
        case cell_look::count:
            return std::nullopt;
        }
        double shade = outline_glyph(gb, rect) ? 0.6 : 1.0;
        if (striped && y % 2 != 0) { shade *= kStripeShade; }   // so they stand out from walls of a similar colour
        const auto channel = [shade](const double c) { return static_cast<uint32_t>(std::clamp(c * shade * 255.0 + 0.5, 0.0, 255.0)); };
        return channel(r) | (channel(g) << 8) | (channel(b) << 16);
    }


    //
    // True colour modes
    //

    cube_color true_color_ink(const uint32_t bgra)
    {
        static const tone_lut lift = make_gamma_lut(kTrueLiftGamma);
        const double b0 = bgra & 0xFF, g0 = (bgra >> 8) & 0xFF, r0 = (bgra >> 16) & 0xFF;
        const double grey = (r0 + g0 + b0) / 3.0;
        const double r = grey + (r0 - grey) * kTrueSaturation;
        const double g = grey + (g0 - grey) * kTrueSaturation;
        const double b = grey + (b0 - grey) * kTrueSaturation;
        const size_t luma = static_cast<size_t>((r0 * 299.0 + g0 * 587.0 + b0 * 114.0) / 1000.0);
        const double peak = std::max({ r, g, b });
        if (peak <= 0.0) {
            // A black cell has no hue to lift, so use grey ink at `kTrueMinPeak`.
            const int ink = static_cast<int>((kTrueMinPeak * (kCubeLevels - 1) + 127.5) / 255.0);
            return { ink, ink, ink };
        }
        const double scale = std::max(static_cast<double>(lift[luma]), kTrueMinPeak) / peak;
        const auto level = [scale](const double c) {
            return std::clamp(static_cast<int>((std::clamp(c * scale, 0.0, 255.0) * (kCubeLevels - 1) + 127.5) / 255.0), 0, kCubeLevels - 1);
        };
        return { level(r), level(g), level(b) };
    }

    void write_cube_bytes(const text_grid& grid, const std::span<const uint32_t> cell_bgra, std::vector<uint8_t>& out)
    {
        out.assign(static_cast<size_t>(grid.rows) * static_cast<size_t>(grid.stride), 0);
        for (int y = 0; y < grid.rows; ++y) {
            const std::span<const char> row = grid.get_row_cells(y);
            const auto cells = slice_row(cell_bgra, grid.cols, y);
            const auto colors = slice_row(out, grid.stride, y);
            uint8_t current = 0;
            for (size_t x = 0; x < row.size(); ++x) {
                if (row[x] != ' ') { current = static_cast<uint8_t>(true_color_ink(cells[x]).get_index()); }
                colors[x] = current;
            }
            std::ranges::fill(colors.subspan(row.size()), current);
        }
    }


    //
    // Backdrop mode
    //

    // Level cells get their picture colour lifted, darkened and rounded down to steps of 17. Other cells get none.
    std::optional<uint32_t> backdrop_color(const cell_look look, const uint32_t bgra)
    {
        static const tone_lut lift = make_gamma_lut(kBackdropLiftGamma);
        if (look != cell_look::wall && look != cell_look::floor && look != cell_look::ceiling && look != cell_look::usable && look != cell_look::exit) {
            return std::nullopt;
        }
        const auto dim = [](const uint32_t c) { return static_cast<uint32_t>(lift[c] * kBackdropScale) / 17 * 17; };
        const uint32_t bgr = dim((bgra >> 16) & 0xFF) | (dim((bgra >> 8) & 0xFF) << 8) | (dim(bgra & 0xFF) << 16);
        if (bgr == 0) { return std::nullopt; }
        return bgr;
    }

} // namespace
