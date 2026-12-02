#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <string_view>
#include <vector>

#include "mjdoom/mjdoom.h"

// Turns engine frames into ASCII text and cell colours for the render modes.
namespace ascii_raster
{
    struct GrayImage final
    {
        int width{ 0 }, height{ 0 };
        std::vector<uint8_t> pixels;

        void Resize(const int w, const int h) { width = w; height = h; pixels.resize(static_cast<size_t>(w) * h); }
        uint8_t At(const int x, const int y) const noexcept { return pixels[static_cast<size_t>(y) * width + x]; }
    };

    // Text frame that `FromGBuffer` writes, `cols` glyphs per row and rows `stride` bytes apart.
    struct TextGrid final
    {
        int cols{ 0 }, rows{ 0 }, stride{ 0 };
        char* text{ nullptr };

        char* Row(const int y) const noexcept { return text + static_cast<size_t>(y) * stride; }
    };

    // One frame's G-buffer from the engine. (layout in mjdoom.h)
    struct GBufferView final
    {
        const uint16_t* surface{ nullptr };
        const uint8_t* light{ nullptr };
        const uint8_t* facing{ nullptr };
        const mj_thing_t* things{ nullptr };
        const mj_line_t* lines{ nullptr };
        int thing_count{ 0 }, line_count{ 0 };
        int width{ MJ_FRAME_WIDTH }, height{ MJ_FRAME_HEIGHT };

        uint16_t Surface(const int x, const int y) const noexcept { return surface[static_cast<size_t>(y) * width + x]; }
        uint8_t Light(const int x, const int y) const noexcept { return light[static_cast<size_t>(y) * width + x]; }
        uint8_t Facing(const int x, const int y) const noexcept { return facing[static_cast<size_t>(y) * width + x]; }
    };

    inline GBufferView FrameGBuffer(const mj_frame_t& frame)
    {
        return { frame.surface, frame.light, frame.facing, frame.things, frame.lines, frame.thing_count, frame.line_count };
    }

    using ToneLut = std::array<uint8_t, 256>;

    inline ToneLut MakeGammaLut(const double gamma)
    {
        ToneLut lut{};
        for (int i = 0; i < 256; ++i) {
            lut[static_cast<size_t>(i)] = static_cast<uint8_t>(std::clamp(std::pow(i / 255.0, gamma) * 255.0 + 0.5, 0.0, 255.0));
        }
        return lut;
    }

    // BT.601 luma of a BGRA buffer.
    inline void ToGray(const uint32_t* bgra, const int width, const int height, GrayImage& out)
    {
        out.Resize(width, height);
        for (size_t i = 0, n = out.pixels.size(); i < n; ++i) {
            const uint32_t p = bgra[i];
            const uint32_t b = p & 0xFF, g = (p >> 8) & 0xFF, r = (p >> 16) & 0xFF;
            out.pixels[i] = static_cast<uint8_t>((r * 299 + g * 587 + b * 114 + 500) / 1000);
        }
    }

    // Box filter over `channels` interleaved 8-bit values.
    // Each output pixel is the weighted average of the source area it covers, which also works for slight upscaling.
    inline void ResizeArea(
        const uint8_t* src, const int src_w, const int src_h, const int channels,
        const int dst_w, const int dst_h, uint8_t* dst)
    {
        struct Tap { int src; float weight; };
        const auto make_taps = [](const int src_size, const int dst_size) {
            std::vector<std::vector<Tap>> taps(static_cast<size_t>(dst_size));
            const double scale = static_cast<double>(src_size) / dst_size;
            for (int d = 0; d < dst_size; ++d) {
                const double begin = d * scale, end = (d + 1) * scale;
                for (int s = static_cast<int>(begin); s < src_size && s < end; ++s) {
                    const double overlap = std::min(end, s + 1.0) - std::max(begin, static_cast<double>(s));
                    if (overlap > 1e-9) { taps[static_cast<size_t>(d)].push_back({ s, static_cast<float>(overlap / scale) }); }
                }
            }
            return taps;
        };
        const auto taps_x = make_taps(src_w, dst_w);
        const auto taps_y = make_taps(src_h, dst_h);

        // horizontal pass into floats, then vertical pass into bytes
        const size_t row_len = static_cast<size_t>(dst_w) * channels;
        std::vector<float> tmp(static_cast<size_t>(src_h) * row_len);
        for (int y = 0; y < src_h; ++y) {
            const uint8_t* s = src + static_cast<size_t>(y) * src_w * channels;
            float* t = &tmp[static_cast<size_t>(y) * row_len];
            for (int x = 0; x < dst_w; ++x) {
                for (int c = 0; c < channels; ++c) {
                    float acc = 0.0f;
                    for (const Tap& tap : taps_x[static_cast<size_t>(x)]) { acc += s[tap.src * channels + c] * tap.weight; }
                    t[static_cast<size_t>(x) * channels + c] = acc;
                }
            }
        }
        for (int y = 0; y < dst_h; ++y) {
            uint8_t* d = dst + static_cast<size_t>(y) * row_len;
            for (size_t i = 0; i < row_len; ++i) {
                float acc = 0.0f;
                for (const Tap& tap : taps_y[static_cast<size_t>(y)]) { acc += tmp[static_cast<size_t>(tap.src) * row_len + i] * tap.weight; }
                d[i] = static_cast<uint8_t>(std::clamp(acc + 0.5f, 0.0f, 255.0f));
            }
        }
    }

    inline void ResizeArea(const GrayImage& src, const int dst_w, const int dst_h, GrayImage& dst)
    {
        dst.Resize(dst_w, dst_h);
        ResizeArea(src.pixels.data(), src.width, src.height, 1, dst_w, dst_h, dst.pixels.data());
    }

    // `ramp` goes from no ink to most ink; ink is light on a dark background, so the mapping flips with the theme.
    inline char RampGlyph(const std::string_view ramp, const float brightness, const bool dark_background)
    {
        const float ink = std::clamp(dark_background ? brightness : 1.0f - brightness, 0.0f, 1.0f);
        return ramp[static_cast<size_t>(ink * static_cast<float>(ramp.size() - 1) + 0.5f)];
    }

    // Glyph for an edge running at `line_deg` (0..180 deg, y up), `low` when it sits in the lower half of the cell.
    inline char LineGlyph(const double line_deg, const bool low)
    {
        // Glyphs are taller than wide, so `/` and `\` already cover fairly steep lines.
        if (line_deg < 20.0 || line_deg >= 160.0) { return low ? '_' : '-'; }
        if (line_deg < 75.0) { return '/'; }
        if (line_deg < 105.0) { return '|'; }
        return '\\';
    }

    // Dominant axis (y-up degrees) of a 2x2 second-moment matrix given in y-down image coordinates.
    inline double AxisDegrees(const double mxx, const double myy, const double mxy)
    {
        const double axis_down = 0.5 * std::atan2(2.0 * mxy, mxx - myy) * 180.0 / std::numbers::pi;
        double deg = std::fmod(-axis_down, 180.0);
        if (deg < 0.0) { deg += 180.0; }
        return deg;
    }

    // --- From the engine G-buffer ---

    struct EngineOptions final
    {
        const ToneLut* tone{ nullptr };     // curve applied to the picture brightness
        float texture_mix{ 0.3f };          // how much wall/flat texture brightness leaks into the light tone
        bool dark_background{ true };
        bool texture_detail{ false };       // visible level fills follow the picture brightness, see `kTextureRamp`
    };

    // What a cell shows, which picks its glyph and colour.
    enum class Look : uint8_t
    {
        Overlay,        // 2D parts (HUD, menus), no G-buffer data
        Wall,
        Floor,
        Ceiling,
        Sky,
        HeldLight,      // fist, pistol or chainsaw in hand
        HeldMedium,     // shotgun or chaingun in hand
        HeldHeavy,      // super shotgun, rocket launcher or plasma rifle in hand
        HeldSuper,      // BFG9000 in hand
        Usable,         // wall of a line with an action: door, switch, lift
        Exit,           // wall of a level exit line
        Monster,        // first sprite look, see `IsSprite`
        Projectile,
        Health,
        Armor,
        WeaponMelee,    // chainsaw to pick up
        WeaponMedium,   // shotgun or chaingun to pick up
        WeaponHeavy,    // super shotgun, rocket launcher or plasma rifle to pick up
        WeaponSuper,    // BFG9000 to pick up
        Ammo,
        KeyBlue,
        KeyYellow,
        KeyRed,
        Powerup,        // any other pickup
        Barrel,
        Obstacle,       // decoration that blocks the way
        Decoration,     // corpses, gore and decoration you can walk through
        Count,
    };

    constexpr bool IsSprite(const Look look) { return look >= Look::Monster && look < Look::Count; }
    constexpr bool IsHeldWeapon(const Look look) { return look >= Look::HeldLight && look <= Look::HeldSuper; }

    // Glyph of the looks drawn with a single glyph, 0 for the ramp-drawn ones.
    constexpr auto kLookGlyphs = std::to_array<char>({
        0,      // Overlay
        0,      // Wall
        0,      // Floor
        0,      // Ceiling
        ' ',    // Sky
        0,      // HeldLight
        0,      // HeldMedium
        0,      // HeldHeavy
        0,      // HeldSuper
        '#',    // Usable
        '>',    // Exit
        0,      // Monster
        '*',    // Projectile
        '+',    // Health
        '[',    // Armor
        '(',    // WeaponMelee
        ')',    // WeaponMedium
        ')',    // WeaponHeavy
        ')',    // WeaponSuper
        '!',    // Ammo
        '&',    // KeyBlue
        '&',    // KeyYellow
        '&',    // KeyRed
        '$',    // Powerup
        '0',    // Barrel
        '%',    // Obstacle
        'o',    // Decoration
    });
    static_assert(kLookGlyphs.size() == static_cast<size_t>(Look::Count));

    // Base text colour per look in the highlight mode, 0xRRGGBB for dark themes.
    // (entities that matter in play, the held weapon and the exit; 0 = editor text colour)
    constexpr auto kLookColors = std::to_array<uint32_t>({
        0,          // Overlay
        0,          // Wall
        0,          // Floor
        0,          // Ceiling
        0,          // Sky
        0x505AC8,   // HeldLight: dark blue, as weapons to pick up
        0x6E64F0,   // HeldMedium: indigo
        0x9664FF,   // HeldHeavy: blue violet
        0xC864FF,   // HeldSuper: violet
        0,          // Usable
        0xF05ADC,   // Exit: magenta
        0xFF463C,   // Monster: red
        0xFF8C1E,   // Projectile: orange
        0x5AE66E,   // Health: green
        0x3CC896,   // Armor: teal green
        0x505AC8,   // WeaponMelee: dark blue, the colder end against red monsters
        0x6E64F0,   // WeaponMedium: indigo
        0x9664FF,   // WeaponHeavy: blue violet
        0xC864FF,   // WeaponSuper: violet
        0x6EC85A,   // Ammo: green
        0x5A8CFF,   // KeyBlue
        0xFFDC3C,   // KeyYellow
        0xFF7878,   // KeyRed: lighter than monsters
        0x5ADCE6,   // Powerup: cyan
        0xD29646,   // Barrel: amber
        0,          // Obstacle
        0,          // Decoration
    });
    static_assert(kLookColors.size() == static_cast<size_t>(Look::Count));

    // Strength of that colour per look, from the editor background (0) to the full colour (1).
    // (plain level surfaces and decorations dimmer than what matters in play, weapons by firepower)
    constexpr auto kLookTones = std::to_array<float>({
        1.0f,       // Overlay
        0.75f,      // Wall
        0.55f,      // Floor
        0.35f,      // Ceiling
        0.5f,       // Sky: outlines along the skyline
        0.55f,      // HeldLight
        0.75f,      // HeldMedium
        0.9f,       // HeldHeavy
        1.0f,       // HeldSuper
        1.0f,       // Usable: its glyph tells it apart
        1.0f,       // Exit
        1.0f,       // Monster
        1.0f,       // Projectile
        1.0f,       // Health
        1.0f,       // Armor
        0.55f,      // WeaponMelee
        0.75f,      // WeaponMedium
        0.9f,       // WeaponHeavy
        1.0f,       // WeaponSuper
        1.0f,       // Ammo
        1.0f,       // KeyBlue
        1.0f,       // KeyYellow
        1.0f,       // KeyRed
        1.0f,       // Powerup
        1.0f,       // Barrel
        0.5f,       // Obstacle
        0.4f,       // Decoration
    });
    static_assert(kLookTones.size() == static_cast<size_t>(Look::Count));
    static_assert([] {
        for (const float tone : kLookTones) {
            if (tone <= 0.0f || tone > 1.0f) { return false; }
        }
        return true;
    }(), "every look needs a tone in (0, 1]");

    // Glyph ramps of the remaining looks, from no ink to the most ink.
    // Outside 2D parts no glyph repeats across kinds, except in `kTextureRamp`, which picks level fills by picture detail instead of kind.
    constexpr std::string_view kOverlayRamp{ " .`:_+*?%S#@" };
    constexpr std::string_view kWallRamp{ " '\"" };
    constexpr std::string_view kFloorRamp{ ".," };              // no blank, so walkable floor always shows
    constexpr std::string_view kCeilingRamp{ " `" };
    constexpr std::string_view kHeldWeaponRamp{ " :;" };
    constexpr std::string_view kTextureRamp{ "`.,':;\"~^" };    // level fills with `EngineOptions::texture_detail`, no blank
    constexpr float kTextureCurve{ 0.75f };                     // power on the toned brightness, so midtones reach the denser glyphs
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
        constexpr bool IsExitSpecial(const uint16_t special) { return special == 11 || special == 51 || special == 52 || special == 124; }
    }

    // Pickups go by sprite, as `P_TouchSpecialThing` tells them apart, everything else by its current flags.
    inline Look ThingLook(const mj_thing_t& thing)
    {
        using namespace doom;
        if (thing.flags & MF_MISSILE) { return Look::Projectile; }
        if (thing.flags & MF_SPECIAL) {
            switch (thing.sprite) {
            case SPR_STIM: case SPR_MEDI: case SPR_BON1:
                return Look::Health;
            case SPR_ARM1: case SPR_ARM2: case SPR_BON2:
                return Look::Armor;
            case SPR_CSAW:
                return Look::WeaponMelee;
            case SPR_SHOT: case SPR_MGUN:
                return Look::WeaponMedium;
            case SPR_SGN2: case SPR_LAUN: case SPR_PLAS:
                return Look::WeaponHeavy;
            case SPR_BFUG:
                return Look::WeaponSuper;
            case SPR_CLIP: case SPR_AMMO: case SPR_SHEL: case SPR_SBOX: case SPR_ROCK: case SPR_BROK: case SPR_CELL: case SPR_CELP: case SPR_BPAK:
                return Look::Ammo;
            case SPR_BKEY: case SPR_BSKU:
                return Look::KeyBlue;
            case SPR_YKEY: case SPR_YSKU:
                return Look::KeyYellow;
            case SPR_RKEY: case SPR_RSKU:
                return Look::KeyRed;
            default:
                return Look::Powerup;
            }
        }
        if (thing.flags & MF_CORPSE) { return Look::Decoration; }
        if (thing.flags & MF_SHOOTABLE) { return (thing.flags & MF_NOBLOOD) ? Look::Barrel : Look::Monster; }
        return (thing.flags & MF_SOLID) ? Look::Obstacle : Look::Decoration;
    }

    // `weapon` is a `weapontype_t`, ranked by firepower like the weapons to pick up.
    inline Look HeldLook(const unsigned weapon)
    {
        using namespace doom;
        switch (weapon) {
        case wp_shotgun: case wp_chaingun:
            return Look::HeldMedium;
        case wp_supershotgun: case wp_missile: case wp_plasma:
            return Look::HeldHeavy;
        case wp_bfg:
            return Look::HeldSuper;
        default:
            return Look::HeldLight;
        }
    }

    inline Look LineLook(const mj_line_t& line)
    {
        if (line.special == 0) { return Look::Wall; }
        if (doom::IsExitSpecial(line.special)) { return Look::Exit; }
        // Secret doors stay hidden, as on the automap.
        return (line.flags & doom::ML_SECRET) ? Look::Wall : Look::Usable;
    }

    inline Look SurfaceLook(const GBufferView& gb, const uint16_t id)
    {
        const unsigned index = static_cast<unsigned>(id & MJ_SURFACE_INDEX_MASK);
        switch (MJ_SURFACE_KIND(id)) {
        case MJ_SURFACE_WALL:    return (gb.lines && index < static_cast<unsigned>(gb.line_count)) ? LineLook(gb.lines[index]) : Look::Wall;
        case MJ_SURFACE_FLOOR:   return Look::Floor;
        case MJ_SURFACE_CEILING: return Look::Ceiling;
        case MJ_SURFACE_SKY:     return Look::Sky;
        case MJ_SURFACE_THING:   return (gb.things && index < static_cast<unsigned>(gb.thing_count)) ? ThingLook(gb.things[index]) : Look::Decoration;
        case MJ_SURFACE_WEAPON:  return HeldLook(index);
        default:                 return Look::Overlay;
        }
    }

    // G-buffer pixel range [begin, end) covered by text cell `i` out of `count` along one axis.
    inline void CellSpan(const int i, const int count, const int size, int& begin, int& end)
    {
        begin = i * size / count;
        end = std::max(begin + 1, (i + 1) * size / count);
        end = std::min(end, size);
        begin = std::min(begin, end - 1);
    }

    // What the G-buffer holds under one text cell.
    struct CellInfo final
    {
        float light{ 0.0f };                // mean light level of the pixels of `id`
        uint16_t id{ MJ_SURFACE_NONE };     // surface with the most pixels
        uint8_t facing{ 0 };                // facing of that surface, walls only
        Look look{ Look::Overlay };         // what the cell shows, see `ReadCell`
    };

    // Reads the G-buffer pixels [x0,x1) x [y0,y1) of one text cell.
    // A sprite covering `kSpriteCover` of the cell claims it without the most pixels, so small sprites don't vanish.
    // Monsters claim before other sprites.
    inline CellInfo ReadCell(const GBufferView& gb, const int x0, const int x1, const int y0, const int y1)
    {
        // Cells cover a handful of pixels, so a short linear table beats a hash map.
        std::array<uint16_t, 64> ids{};
        std::array<int, 64> counts{};
        std::array<int, 64> light_sums{};
        std::array<uint8_t, 64> facings{};
        size_t n = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const uint16_t id = gb.Surface(x, y);
                size_t k = 0;
                while (k < n && ids[k] != id) { ++k; }
                if (k == n) {
                    if (n == ids.size()) { continue; }
                    ids[n] = id;
                    counts[n] = 0;
                    light_sums[n] = 0;
                    facings[n] = gb.facing ? gb.Facing(x, y) : uint8_t{ 0 };
                    ++n;
                }
                counts[k]++;
                light_sums[k] += gb.Light(x, y);
            }
        }

        CellInfo cell;
        if (n == 0) { return cell; }
        std::array<Look, 64> looks{};
        size_t best = 0, best_sprite = n;
        int monster_pixels = 0, sprite_pixels = 0;
        for (size_t k = 0; k < n; ++k) {
            looks[k] = SurfaceLook(gb, ids[k]);
            if (counts[k] > counts[best]) { best = k; }
            if (looks[k] == Look::Monster) {
                monster_pixels += counts[k];
            }
            else if (IsSprite(looks[k])) {
                sprite_pixels += counts[k];
                if (best_sprite == n || counts[k] > counts[best_sprite]) { best_sprite = k; }
            }
        }
        cell.id = ids[best];
        cell.light = static_cast<float>(light_sums[best]) / static_cast<float>(counts[best]);
        cell.facing = facings[best];
        const float claim = kSpriteCover * static_cast<float>((x1 - x0) * (y1 - y0));
        if (static_cast<float>(monster_pixels) >= claim) { cell.look = Look::Monster; }
        else if (static_cast<float>(sprite_pixels) >= claim) { cell.look = looks[best_sprite]; }
        else { cell.look = looks[best]; }
        return cell;
    }

    // Outline glyph for G-buffer cell [x0,x1) x [y0,y1), or 0 if no two 3D surfaces meet in it.
    // Each pixel boundary belongs to the cell of its left/upper pixel, so it is drawn once.
    inline char BoundaryGlyph(const GBufferView& gb, const int x0, const int x1, const int y0, const int y1)
    {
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

        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const uint16_t id = gb.Surface(x, y);
                if (MJ_SURFACE_KIND(id) == MJ_SURFACE_NONE) { continue; }
                if (x + 1 < gb.width) {
                    const uint16_t right = gb.Surface(x + 1, y);
                    if (right != id && MJ_SURFACE_KIND(right) != MJ_SURFACE_NONE) { ++vertical; add(x + 1.0, y + 0.5, id, right); }
                }
                if (y + 1 < gb.height) {
                    const uint16_t below = gb.Surface(x, y + 1);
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
            glyph = LineGlyph(AxisDegrees(sum_xx / n - mx * mx, sum_yy / n - my * my, sum_xy / n - mx * my), low);
        }
        // `=` marks the floor edge, the outline of where the player can walk.
        if ((glyph == '_' || glyph == '-') && floor_edges * 2 >= n) { glyph = '='; }
        return glyph;
    }

    // Writes the frame as text, and the look of every cell into `looks` when given. (row-major, `grid.cols` x `grid.rows`)
    // Sprites fill their cells, the rest gets outlines where surfaces meet and glyphs from its look elsewhere.
    inline void FromGBuffer(
        const GrayImage& frame, const GBufferView& gb, const TextGrid& grid, const EngineOptions& opt, std::vector<Look>* looks = nullptr)
    {
        GrayImage cell_image;   // picture brightness per cell
        ResizeArea(frame, grid.cols, grid.rows, cell_image);

        std::vector<CellInfo> cells(static_cast<size_t>(grid.cols) * grid.rows);
        for (int y = 0; y < grid.rows; ++y) {
            int y0 = 0, y1 = 0;
            CellSpan(y, grid.rows, gb.height, y0, y1);
            for (int x = 0; x < grid.cols; ++x) {
                int x0 = 0, x1 = 0;
                CellSpan(x, grid.cols, gb.width, x0, x1);
                cells[static_cast<size_t>(y) * grid.cols + x] = ReadCell(gb, x0, x1, y0, y1);
            }
        }
        if (looks) {
            looks->resize(cells.size());
            std::transform(cells.begin(), cells.end(), looks->begin(), [](const CellInfo& cell) { return cell.look; });
        }
        const auto is_monster = [&](const int x, const int y) {
            return x >= 0 && y >= 0 && x < grid.cols && y < grid.rows && cells[static_cast<size_t>(y) * grid.cols + x].look == Look::Monster;
        };

        for (int y = 0; y < grid.rows; ++y) {
            int y0 = 0, y1 = 0;
            CellSpan(y, grid.rows, gb.height, y0, y1);
            char* row = grid.Row(y);

            for (int x = 0; x < grid.cols; ++x) {
                int x0 = 0, x1 = 0;
                CellSpan(x, grid.cols, gb.width, x0, x1);
                const CellInfo& cell = cells[static_cast<size_t>(y) * grid.cols + x];
                const Look look = cell.look;
                const char look_glyph = kLookGlyphs[static_cast<size_t>(look)];

                uint8_t v = cell_image.At(x, y);
                if (opt.tone) { v = (*opt.tone)[v]; }
                const float image = v / 255.0f;

                if (look == Look::Overlay) {
                    row[x] = RampGlyph(kOverlayRamp, image, opt.dark_background);
                    continue;
                }
                if (look == Look::Monster) {
                    // Brightness starts at 0.3, so monsters in the dark still show.
                    row[x] = RampGlyph(kMonsterRamp, 0.3f + 0.7f * image, opt.dark_background);
                    continue;
                }
                if (IsSprite(look)) {
                    row[x] = look_glyph;
                    continue;
                }
                // Level cells next to a monster stay blank, which sets the monster apart from what is behind it.
                if (!IsHeldWeapon(look) && (is_monster(x - 1, y) || is_monster(x + 1, y) || is_monster(x, y - 1) || is_monster(x, y + 1))) {
                    row[x] = ' ';
                    continue;
                }

                const char edge = BoundaryGlyph(gb, x0, x1, y0, y1);
                if (edge) {
                    row[x] = edge;
                    continue;
                }
                if (look_glyph) {
                    row[x] = look_glyph;
                    continue;
                }

                // Light level 0 is the brightest of the 32 colormaps.
                const float lit = 1.0f - std::min(cell.light, static_cast<float>(MJ_LIGHT_LEVELS - 1)) / (MJ_LIGHT_LEVELS - 1);
                float shaded = lit * (1.0f - opt.texture_mix) + image * opt.texture_mix;
                if (look == Look::Wall) {
                    // Walls darken as they turn away from the viewer, so corners show.
                    // The squared, scaled-down curve leaves only the brightest walls at the densest glyph.
                    const float facing_cos = static_cast<float>(std::cos(cell.facing * (2.0 * std::numbers::pi / 256.0)));
                    shaded *= 0.5f + 0.5f * std::max(facing_cos, 0.0f);
                    shaded = 0.85f * shaded * shaded;
                    row[x] = RampGlyph(kWallRamp, shaded, opt.dark_background);
                }
                else if (look == Look::Floor) {
                    row[x] = RampGlyph(kFloorRamp, shaded, opt.dark_background);
                }
                else if (look == Look::Ceiling) {
                    row[x] = RampGlyph(kCeilingRamp, shaded, opt.dark_background);
                }
                else {
                    row[x] = RampGlyph(kHeldWeaponRamp, image, opt.dark_background);
                    continue;
                }
                // Lighting decides whether a level cell shows at all, the picture brightness then its glyph.
                if (opt.texture_detail && row[x] != ' ') {
                    row[x] = RampGlyph(kTextureRamp, std::pow(image, kTextureCurve), opt.dark_background);
                }
            }
        }
    }

    // Surface debug view colour of one cell as 0xBBGGRR, or `false` for 2D parts. (walls, floors and ceilings as a view-space normal map, the rest by look)
    inline bool DebugCellColor(const GBufferView& gb, const int x0, const int x1, const int y0, const int y1, uint32_t& bgr)
    {
        const CellInfo cell = ReadCell(gb, x0, x1, y0, y1);
        if (cell.look == Look::Overlay) { return false; }

        double r = 0.0, g = 0.0, b = 0.0;
        if (cell.look == Look::Monster) { r = 0.70; g = 0.05; b = 0.05; }
        else if (cell.look == Look::Floor) { r = 0.50; g = 1.00; b = 0.50; }
        else if (cell.look == Look::Ceiling) { r = 0.50; g = 0.00; b = 0.50; }
        else if (cell.look == Look::Sky) { r = 0.20; g = 0.20; b = 0.40; }
        else if (cell.look == Look::Wall) {
            const double a = cell.facing * (2.0 * std::numbers::pi / 256.0);
            r = 0.5 + 0.5 * std::sin(a);
            g = 0.5;
            b = 0.5 + 0.5 * std::cos(a);
        }
        else {
            // As in the highlight mode, over a dark grey and with white as the editor text colour.
            const uint32_t rgb = kLookColors[static_cast<size_t>(cell.look)];
            const double tone = kLookTones[static_cast<size_t>(cell.look)];
            const auto lift = [tone](const double c) { return 0.25 + (c - 0.25) * tone; };
            r = lift(rgb ? ((rgb >> 16) & 0xFF) / 255.0 : 1.0);
            g = lift(rgb ? ((rgb >> 8) & 0xFF) / 255.0 : 1.0);
            b = lift(rgb ? (rgb & 0xFF) / 255.0 : 1.0);
        }
        const double shade = BoundaryGlyph(gb, x0, x1, y0, y1) ? 0.6 : 1.0;
        const auto channel = [shade](const double c) { return static_cast<uint32_t>(std::clamp(c * shade * 255.0 + 0.5, 0.0, 255.0)); };
        bgr = channel(r) | (channel(g) << 8) | (channel(b) << 16);
        return true;
    }

    // --- True colour modes ---

    constexpr int kCubeLevels{ 6 };

    // A colour of the cube the true colour modes ink with, a level in [0, `kCubeLevels`) per channel.
    struct CubeColor final
    {
        int r{ 0 }, g{ 0 }, b{ 0 };

        int Index() const noexcept { return (r * kCubeLevels + g) * kCubeLevels + b; }
    };

    constexpr double kTrueSaturation{ 1.6 };    // Doom's palette is muted; this brings its reds, browns and greens out
    constexpr double kTrueMinPeak{ 110.0 };     // floor of the brightest channel, so dark cells still show on black
    constexpr double kTrueLiftGamma{ 0.45 };    // brightness curve the ink follows

    // Ink of a cell for the true colour modes, from the cell's average picture colour as BGRA.
    inline CubeColor TrueColorOf(const uint32_t bgra)
    {
        static const ToneLut lift = MakeGammaLut(kTrueLiftGamma);
        const double b0 = bgra & 0xFF, g0 = (bgra >> 8) & 0xFF, r0 = (bgra >> 16) & 0xFF;
        const double grey = (r0 + g0 + b0) / 3.0;
        const double r = grey + (r0 - grey) * kTrueSaturation;
        const double g = grey + (g0 - grey) * kTrueSaturation;
        const double b = grey + (b0 - grey) * kTrueSaturation;
        const size_t luma = static_cast<size_t>((r0 * 299.0 + g0 * 587.0 + b0 * 114.0) / 1000.0);
        const double peak = std::max({ r, g, b });
        if (peak <= 0.0) {
            // A black cell has no hue to lift, so it gets grey ink at `kTrueMinPeak` instead of black on black.
            const int ink = static_cast<int>((kTrueMinPeak * (kCubeLevels - 1) + 127.5) / 255.0);
            return { ink, ink, ink };
        }
        const double scale = std::max(static_cast<double>(lift[luma]), kTrueMinPeak) / peak;
        const auto level = [scale](const double c) {
            return std::clamp(static_cast<int>((std::clamp(c * scale, 0.0, 255.0) * (kCubeLevels - 1) + 127.5) / 255.0), 0, kCubeLevels - 1);
        };
        return { level(r), level(g), level(b) };
    }

    // Cube colour index per byte of `grid` for the true colour modes, given the average picture colour per cell.
    // Blanks and line ends take the colour before them in the row, as each colour change costs Scintilla a draw call.
    inline void TrueColorRuns(const TextGrid& grid, const uint32_t* cell_bgra, std::vector<uint8_t>& out)
    {
        out.assign(static_cast<size_t>(grid.rows) * static_cast<size_t>(grid.stride), 0);
        for (int y = 0; y < grid.rows; ++y) {
            const char* row = grid.Row(y);
            uint8_t* colors = &out[static_cast<size_t>(y) * static_cast<size_t>(grid.stride)];
            uint8_t current = 0;
            for (int x = 0; x < grid.cols; ++x) {
                if (row[x] != ' ') {
                    const uint32_t bgra = cell_bgra[static_cast<size_t>(y) * static_cast<size_t>(grid.cols) + static_cast<size_t>(x)];
                    current = static_cast<uint8_t>(TrueColorOf(bgra).Index());
                }
                colors[x] = current;
            }
            for (int x = grid.cols; x < grid.stride; ++x) { colors[x] = current; }
        }
    }

    constexpr double kBackdropLiftGamma{ 0.5 };    // raises dark colours, so dim and far walls keep a backdrop
    constexpr double kBackdropScale{ 0.45 };       // keeps the backdrop well below the glyphs drawn on it

    // Backdrop of a cell for the backdrop mode as 0xBBGGRR, or `false` for cells left black.
    // The level gets its picture colour lifted, darkened and snapped to steps of 17, which leaves 7 levels per channel. (the rest stays on black)
    inline bool BackdropColor(const Look look, const uint32_t bgra, uint32_t& bgr)
    {
        static const ToneLut lift = MakeGammaLut(kBackdropLiftGamma);
        if (look != Look::Wall && look != Look::Floor && look != Look::Ceiling && look != Look::Usable && look != Look::Exit) {
            return false;
        }
        const auto dim = [](const uint32_t c) { return static_cast<uint32_t>(lift[c] * kBackdropScale) / 17 * 17; };
        bgr = dim((bgra >> 16) & 0xFF) | (dim((bgra >> 8) & 0xFF) << 8) | (dim(bgra & 0xFF) << 16);
        return bgr != 0;
    }

} // namespace ascii_raster
