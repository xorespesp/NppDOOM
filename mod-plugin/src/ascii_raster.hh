#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <string_view>
#include <vector>

#include "../../mod-engine/src/doom/dg_gbuffer.h"

// Frame -> text conversion for the ASCII modes, driven by the engine G-buffer.
// Plain C++: box filtering and lookups on buffers of at most 640x400 need no image library.
namespace ascii_raster
{
    struct GrayImage final
    {
        int width{ 0 }, height{ 0 };
        std::vector<uint8_t> pixels;

        void Resize(const int w, const int h) { width = w; height = h; pixels.resize(static_cast<size_t>(w) * h); }
        uint8_t At(const int x, const int y) const noexcept { return pixels[static_cast<size_t>(y) * width + x]; }
    };

    // Where the converters write: `cols` glyphs per row, rows `stride` bytes apart.
    struct TextGrid final
    {
        int cols{ 0 }, rows{ 0 }, stride{ 0 };
        char* text{ nullptr };

        char* Row(const int y) const noexcept { return text + static_cast<size_t>(y) * stride; }
    };

    // The engine G-buffer, see dg_gbuffer.h.
    struct GBufferView final
    {
        const uint16_t* surface{ nullptr };
        const uint8_t* light{ nullptr };
        int width{ DG_GBUFFER_RESX }, height{ DG_GBUFFER_RESY };

        uint16_t Surface(const int x, const int y) const noexcept { return surface[static_cast<size_t>(y) * width + x]; }
        uint8_t Light(const int x, const int y) const noexcept { return light[static_cast<size_t>(y) * width + x]; }
    };

    using ToneLut = std::array<uint8_t, 256>;

    inline ToneLut MakeGammaLut(const double gamma)
    {
        ToneLut lut{};
        for (int i = 0; i < 256; ++i) {
            lut[i] = static_cast<uint8_t>(std::clamp(std::pow(i / 255.0, gamma) * 255.0 + 0.5, 0.0, 255.0));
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

    // Box filter over `channels` interleaved 8-bit values: each output pixel averages the source area it covers
    // (partial pixels weighted); also works for slight upscaling.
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
                    if (overlap > 1e-9) { taps[d].push_back({ s, static_cast<float>(overlap / scale) }); }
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
                    for (const Tap& tap : taps_x[x]) { acc += s[tap.src * channels + c] * tap.weight; }
                    t[static_cast<size_t>(x) * channels + c] = acc;
                }
            }
        }
        for (int y = 0; y < dst_h; ++y) {
            uint8_t* d = dst + static_cast<size_t>(y) * row_len;
            for (size_t i = 0; i < row_len; ++i) {
                float acc = 0.0f;
                for (const Tap& tap : taps_y[y]) { acc += tmp[static_cast<size_t>(tap.src) * row_len + i] * tap.weight; }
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

    // `line_deg`: edge direction 0..180 deg, y up. `low`: the line sits in the lower half of the cell.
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
        bool dark_background{ true };
        const ToneLut* tone{ nullptr };     // applied to the image brightness (things, sky, 2D parts)
        float texture_mix{ 0.3f };          // how much wall/flat texture brightness leaks into the light tone
    };

    // Ramps from no ink to the most ink, per surface kind. 2D parts (HUD, menus) have no G-buffer data
    // and fall back to picture brightness with `kOverlayRamp`.
    constexpr std::string_view kOverlayRamp{ " .`:_+*?%S#@" };
    constexpr std::string_view kWallRamp{ " .,:;+*%#@" };
    constexpr std::string_view kFloorRamp{ " .,:;" };
    constexpr std::string_view kCeilingRamp{ " `'^\"" };
    constexpr std::string_view kSkyRamp{ " .,:" };
    constexpr std::string_view kThingRamp{ " .:+*%&#@" };

    // G-buffer pixel range [begin, end) covered by text cell `i` out of `count` along one axis.
    inline void CellSpan(const int i, const int count, const int size, int& begin, int& end)
    {
        begin = i * size / count;
        end = std::max(begin + 1, (i + 1) * size / count);
        end = std::min(end, size);
        begin = std::min(begin, end - 1);
    }

    // Most common surface id in a G-buffer rectangle, and the mean light level of its pixels.
    inline uint16_t MajoritySurface(const GBufferView& gb, const int x0, const int x1, const int y0, const int y1, float* mean_light = nullptr)
    {
        // Cells cover a handful of pixels, so a short linear table beats a hash map.
        std::array<uint16_t, 64> ids{};
        std::array<int, 64> counts{};
        std::array<int, 64> light_sums{};
        int n = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const uint16_t id = gb.Surface(x, y);
                int k = 0;
                while (k < n && ids[k] != id) { ++k; }
                if (k == n) {
                    if (n == static_cast<int>(ids.size())) { continue; }
                    ids[n] = id;
                    counts[n] = 0;
                    light_sums[n] = 0;
                    ++n;
                }
                counts[k]++;
                light_sums[k] += gb.Light(x, y);
            }
        }
        int best = 0;
        for (int k = 1; k < n; ++k) {
            if (counts[k] > counts[best]) { best = k; }
        }
        if (mean_light) { *mean_light = (n > 0) ? static_cast<float>(light_sums[best]) / counts[best] : 0.0f; }
        return (n > 0) ? ids[best] : static_cast<uint16_t>(DG_SURFACE_NONE);
    }

    // Outline glyph for G-buffer cell [x0,x1) x [y0,y1), 0 if no two 3D surfaces meet.
    // A pixel boundary belongs to the left/upper pixel's cell, so each one is drawn once.
    inline char BoundaryGlyph(const GBufferView& gb, const int x0, const int x1, const int y0, const int y1)
    {
        // DOOM pixels are 1.2 times taller than wide on a 4:3 screen.
        constexpr double kPixelAspect = 1.2;

        int vertical = 0, horizontal = 0;
        double sum_x = 0.0, sum_y = 0.0, sum_xx = 0.0, sum_yy = 0.0, sum_xy = 0.0;
        const auto add = [&](const double px, const double py_pixels) {
            const double py = py_pixels * kPixelAspect;
            sum_x += px; sum_y += py;
            sum_xx += px * px; sum_yy += py * py; sum_xy += px * py;
        };

        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const uint16_t id = gb.Surface(x, y);
                if (DG_SURFACE_KIND(id) == DG_SURFACE_NONE) { continue; }
                if (x + 1 < gb.width) {
                    const uint16_t right = gb.Surface(x + 1, y);
                    if (right != id && DG_SURFACE_KIND(right) != DG_SURFACE_NONE) { ++vertical; add(x + 1.0, y + 0.5); }
                }
                if (y + 1 < gb.height) {
                    const uint16_t below = gb.Surface(x, y + 1);
                    if (below != id && DG_SURFACE_KIND(below) != DG_SURFACE_NONE) { ++horizontal; add(x + 0.5, y + 1.0); }
                }
            }
        }

        const int n = vertical + horizontal;
        if (n == 0) { return 0; }

        const double mean_row = sum_y / n / kPixelAspect;
        const bool low = (mean_row - y0) / (y1 - y0) > 0.5;
        if (horizontal == 0) { return '|'; }
        if (vertical == 0) { return low ? '_' : '-'; }

        // Principal axis of the boundary points: the direction the outline runs in.
        const double mx = sum_x / n, my = sum_y / n;
        return LineGlyph(AxisDegrees(sum_xx / n - mx * mx, sum_yy / n - my * my, sum_xy / n - mx * my), low);
    }

    inline void FromGBuffer(const GrayImage& frame, const GBufferView& gb, const TextGrid& grid, const EngineOptions& opt)
    {
        GrayImage cell;     // image brightness per cell, for textured parts and 2D overlays
        ResizeArea(frame, grid.cols, grid.rows, cell);

        for (int y = 0; y < grid.rows; ++y) {
            int y0 = 0, y1 = 0;
            CellSpan(y, grid.rows, gb.height, y0, y1);
            char* row = grid.Row(y);

            for (int x = 0; x < grid.cols; ++x) {
                int x0 = 0, x1 = 0;
                CellSpan(x, grid.cols, gb.width, x0, x1);

                uint8_t v = cell.At(x, y);
                if (opt.tone) { v = (*opt.tone)[v]; }
                const float image = v / 255.0f;

                float light = 0.0f;
                const uint16_t id = MajoritySurface(gb, x0, x1, y0, y1, &light);
                const unsigned kind = DG_SURFACE_KIND(id);
                if (kind == DG_SURFACE_NONE) {
                    row[x] = RampGlyph(kOverlayRamp, image, opt.dark_background);
                    continue;
                }

                const char edge = BoundaryGlyph(gb, x0, x1, y0, y1);
                if (edge) {
                    row[x] = edge;
                    continue;
                }

                // Light level 0 is the brightest of the 32 colormaps.
                const float lit = 1.0f - std::min(light, static_cast<float>(DG_LIGHT_LEVELS - 1)) / (DG_LIGHT_LEVELS - 1);
                const float shaded = lit * (1.0f - opt.texture_mix) + image * opt.texture_mix;
                switch (kind) {
                case DG_SURFACE_WALL:    row[x] = RampGlyph(kWallRamp, shaded, opt.dark_background); break;
                case DG_SURFACE_FLOOR:   row[x] = RampGlyph(kFloorRamp, shaded, opt.dark_background); break;
                case DG_SURFACE_CEILING: row[x] = RampGlyph(kCeilingRamp, shaded, opt.dark_background); break;
                case DG_SURFACE_SKY:     row[x] = RampGlyph(kSkyRamp, image, opt.dark_background); break;
                default:                 row[x] = RampGlyph(kThingRamp, image, opt.dark_background); break;  // things, weapon
                }
            }
        }
    }

    // Majority surface kind of every cell, row-major `cols` x `rows`.
    inline void CellSurfaceKinds(const GBufferView& gb, const int cols, const int rows, std::vector<uint8_t>& out)
    {
        out.resize(static_cast<size_t>(cols) * rows);
        for (int y = 0; y < rows; ++y) {
            int y0 = 0, y1 = 0;
            CellSpan(y, rows, gb.height, y0, y1);
            for (int x = 0; x < cols; ++x) {
                int x0 = 0, x1 = 0;
                CellSpan(x, cols, gb.width, x0, x1);
                out[static_cast<size_t>(y) * cols + x] = static_cast<uint8_t>(DG_SURFACE_KIND(MajoritySurface(gb, x0, x1, y0, y1)));
            }
        }
    }

    // 0 = grey (too dark or washed out), 1..6 = red, yellow, green, cyan, blue, magenta (60 deg bands).
    inline int HueBucket(const uint32_t bgra)
    {
        const float b = (bgra & 0xFF) / 255.0f, g = ((bgra >> 8) & 0xFF) / 255.0f, r = ((bgra >> 16) & 0xFF) / 255.0f;
        const float max_c = std::max({ r, g, b }), min_c = std::min({ r, g, b }), delta = max_c - min_c;
        if (max_c < 0.12f || delta / max_c < 0.25f) { return 0; }

        float hue = 0.0f;
        if (max_c == r)      { hue = 60.0f * std::fmod((g - b) / delta, 6.0f); }
        else if (max_c == g) { hue = 60.0f * ((b - r) / delta + 2.0f); }
        else                 { hue = 60.0f * ((r - g) / delta + 4.0f); }
        if (hue < 0.0f) { hue += 360.0f; }
        return 1 + static_cast<int>((hue + 30.0f) / 60.0f) % 6;
    }

    // Distinct colour per surface id for the surface debug view, 0xBBGGRR.
    inline uint32_t SurfaceDebugColor(const uint16_t id)
    {
        uint32_t h = static_cast<uint32_t>(id) * 2654435761u;
        h ^= h >> 15;
        const uint32_t r = 64 + (h & 0x7F), g = 64 + ((h >> 8) & 0x7F), b = 64 + ((h >> 16) & 0x7F);
        return r | (g << 8) | (b << 16);
    }

} // namespace ascii_raster
