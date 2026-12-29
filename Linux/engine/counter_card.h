// counter_card.h - the FPS counter's card for the Linux layer (1.1.4): the Windows engine's Console card
// (Engine\lf_counter.inl, CounterDrawConsole) drawn the same way - its rounded box, the stripe, base -> shown FPS, the
// generator and upscaler pills, and with "Advanced" the frame time line under them - into a picture of the CPU's,
// RGBA a byte each, the colours already times their alpha. The Windows engine writes the letters with GDI; here they
// are counter_font.h's (DejaVu Sans Bold, made at 48 px), each pixel the mean of the ink it covers at the size wanted.
// counter_vk.h puts the picture onto the frames. Nothing here is Vulkan's: it builds and is tested on Windows too.
#pragma once
#include "counter_font.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// What the card says.
struct CounterFigures
{
    int base = -1, shown = -1;          // the game's own frames a second, and all shown (-1: not known yet)
    bool both = false;                  // frames in between are made: both figures, the generator's pill lit
    bool advanced = false;              // "Advanced": the frame time line
    bool plain = false;                 // GitHub 148: the figures alone, no card behind them (the counter before 1.1.4)
    int screen_h = 1080;                // the frame's height (the card grows with it, as on Windows)
    int size = 100;                     // the app's counter size, percent
    int multiplier = 2;                 // x2..x12
    int maker = 0;                      // who makes the frames in between: 0 SMFG, 1 SMT, else SMAI (1.1.6)
    int adaptive = 0;                   // > 0: adaptive, frames shown a second
    bool smsr = false;                  // SMSR 1.1 makes the game's frames whole
    std::vector<float> gaps;            // advanced: the last frames' times (ms), oldest first
};

class CounterCard
{
public:
    static constexpr int kMaxW = 640, kMaxH = 320, kGaps = 160;
    std::vector<uint32_t> rgba = std::vector<uint32_t>(static_cast<size_t>(kMaxW) * kMaxH, 0u);  // kMaxW a row
    int w = 0, h = 0;

    // The card for `c` (w x h of rgba).
    void Draw(const CounterFigures &c)
    {
        if (c.plain) { DrawPlain(c); return; }
        const int scale = std::clamp(c.screen_h * 100 / 1440 * c.size / 100, 50, 170);
        const float fps_px = 25.0f * scale / 100.0f, badge_px = 13.0f * scale / 100.0f, meta_px = 12.0f * scale / 100.0f;
        const int pad = std::max(7, 11 * scale / 100);
        const int row_gap = std::max(4, 7 * scale / 100);
        const int pill_px = std::max(6, 9 * scale / 100);
        const int pill_py = std::max(2, 4 * scale / 100);
        const int pill_gap = std::max(5, 7 * scale / 100);
        const int accent_w = std::max(2, 3 * scale / 100);
        const int accent_gap = std::max(5, 7 * scale / 100);

        char base_s[16] = {}, shown_s[16] = {};
        const char *arrow_s = " \xE2\x86\x92 ", *fps_s = " FPS";
        if (c.base < 0) snprintf(base_s, sizeof(base_s), "--");
        else snprintf(base_s, sizeof(base_s), "%d", c.base);
        const bool pair = c.both && c.shown >= 0 && c.base >= 0;
        if (pair) snprintf(shown_s, sizeof(shown_s), "%d", c.shown);
        char mfg_s[64] = {};
        const char *maker = c.maker == 0 ? "SMFG" : c.maker == 1 ? "SMT" : "SMAI";
        if (!c.both) snprintf(mfg_s, sizeof(mfg_s), "FG OFF");
        else if (c.adaptive > 1) snprintf(mfg_s, sizeof(mfg_s), "%s \xC2\xB7 Adaptive %d", maker, c.adaptive);
        else snprintf(mfg_s, sizeof(mfg_s), "%s \xC2\xB7 x%d", maker, std::clamp(c.multiplier, 2, 12));
        const char *up_s = c.smsr ? "SMSR 1.1" : "Native";

        const Size sz_base = Measure(fps_px, base_s);
        const Size sz_arrow = pair ? Measure(fps_px, arrow_s) : Size();
        const Size sz_shown = pair ? Measure(fps_px, shown_s) : Size();
        const Size sz_fps = Measure(meta_px, fps_s);
        const Size sz_mfg = Measure(badge_px, mfg_s);
        const Size sz_up = Measure(badge_px, up_s);
        const int top_w = sz_base.cx + sz_arrow.cx + sz_shown.cx + sz_fps.cx;
        const int mfg_pill_w = sz_mfg.cx + 2 * pill_px;
        const int up_pill_w = sz_up.cx + 2 * pill_px;
        const int pill_h = std::max(sz_mfg.cy, sz_up.cy) + 2 * pill_py;
        const int badges_w = mfg_pill_w + pill_gap + up_pill_w;

        // Advanced: the line's numbers - its middle, spread and longest, and the game's own frame time.
        std::vector<float> v(c.gaps.end() - std::min<size_t>(c.gaps.size(), kGaps), c.gaps.end());
        const unsigned n = static_cast<unsigned>(v.size());
        double mean = 0.0, sd = 0.0, most = 0.0;
        char meta_s[128] = {};
        Size sz_meta;
        const int graph_h = c.advanced ? std::max(34, 54 * scale / 100) : 0;
        if (c.advanced)
        {
            double sum = 0.0;
            for (float x : v) { sum += x; most = std::max(most, double(x)); }
            mean = n ? sum / n : 0.0;
            double var = 0.0;
            for (float x : v) var += (x - mean) * (x - mean);
            sd = n ? std::sqrt(var / n) : 0.0;
            if (n >= 8)
                snprintf(meta_s, sizeof(meta_s), "%.2f ms  \xC2\xB7  \xC2\xB1%.2f  \xC2\xB7  max %.1f  \xC2\xB7  game %.1f ms",
                         mean, sd, most, c.base > 0 ? 1000.0 / c.base : 0.0);
            else snprintf(meta_s, sizeof(meta_s), "frametime: sampling\xE2\x80\xA6");
            sz_meta = Measure(meta_px, meta_s);
        }

        const int min_w = (c.advanced ? 344 : 254) * scale / 100;
        const int need_w = pad * 2 + accent_w + accent_gap + std::max({top_w, badges_w, sz_meta.cx});
        w = std::min(kMaxW, (std::max(min_w, need_w) + 1) & ~1);
        const int top_h = sz_base.cy;
        h = pad + top_h + row_gap + pill_h + pad;
        const int sep_y = pad + top_h + row_gap + pill_h + row_gap;
        const int meta_y = sep_y + 1 + row_gap;
        const int graph_y = meta_y + sz_meta.cy + std::max(3, row_gap / 2);
        if (c.advanced) h = graph_y + graph_h + pad;
        h = std::min(kMaxH, (h + 1) & ~1);
        for (int y = 0; y < h; ++y) memset(rgba.data() + static_cast<size_t>(y) * kMaxW, 0, static_cast<size_t>(w) * 4);

        // The card, its edge, and the stripe at its left (lit while frames in between are made).
        const float rad = std::max(6.0f, 10.0f * scale / 100.0f);
        FillRounded(0, 0, w, h, rad, 12, 16, 24, 214);
        StrokeRounded(0, 0, w, h, rad, 1.0f, 255, 255, 255, 38);
        if (c.both) FillRounded(pad - 2, pad, accent_w, h - 2 * pad, 1.5f, 30, 155, 250, 235);
        else FillRounded(pad - 2, pad, accent_w, h - 2 * pad, 1.5f, 124, 135, 155, 200);

        const int cx = pad + accent_w + accent_gap;
        int tx = cx;
        const int ty = pad;
        if (pair)
        {
            Text(tx, ty, fps_px, base_s, 190, 202, 222, 255); tx += sz_base.cx;
            Text(tx, ty, fps_px, arrow_s, 56, 189, 248, 255); tx += sz_arrow.cx;
            Text(tx, ty, fps_px, shown_s, 92, 225, 230, 255); tx += sz_shown.cx;
        }
        else { Text(tx, ty, fps_px, base_s, 241, 245, 249, 255); tx += sz_base.cx; }
        const int fps_y = ty + std::max(0, sz_base.cy - sz_fps.cy - std::max(2, 4 * scale / 100));
        Text(tx, fps_y, meta_px, fps_s, 126, 139, 160, 255);

        // The pills: the generator with its multiplier, and the upscaler.
        const int by = ty + top_h + row_gap;
        const float pill_rad = std::max(4.0f, 6.0f * scale / 100.0f);
        if (c.both)
        {
            FillRounded(cx, by, mfg_pill_w, pill_h, pill_rad, 30, 155, 250, 48);
            StrokeRounded(cx, by, mfg_pill_w, pill_h, pill_rad, 1.0f, 56, 189, 248, 115);
            Text(cx + pill_px, by + pill_py, badge_px, mfg_s, 186, 230, 253, 255);
        }
        else
        {
            FillRounded(cx, by, mfg_pill_w, pill_h, pill_rad, 148, 163, 184, 28);
            StrokeRounded(cx, by, mfg_pill_w, pill_h, pill_rad, 1.0f, 148, 163, 184, 70);
            Text(cx + pill_px, by + pill_py, badge_px, mfg_s, 180, 192, 208, 255);
        }
        const int ux = cx + mfg_pill_w + pill_gap;
        if (c.smsr)
        {
            FillRounded(ux, by, up_pill_w, pill_h, pill_rad, 16, 185, 129, 44);
            StrokeRounded(ux, by, up_pill_w, pill_h, pill_rad, 1.0f, 52, 211, 153, 110);
            Text(ux + pill_px, by + pill_py, badge_px, up_s, 167, 243, 208, 255);
        }
        else
        {
            FillRounded(ux, by, up_pill_w, pill_h, pill_rad, 148, 163, 184, 26);
            StrokeRounded(ux, by, up_pill_w, pill_h, pill_rad, 1.0f, 148, 163, 184, 65);
            Text(ux + pill_px, by + pill_py, badge_px, up_s, 165, 178, 196, 255);
        }

        if (c.advanced)
        {
            FillRounded(cx, sep_y, w - cx - pad, 1, 0.0f, 255, 255, 255, 24);
            Text(cx, meta_y, meta_px, meta_s, 203, 213, 225, 255);
            const int gw = w - cx - pad;
            const int gbox_h = std::max(16, h - pad - graph_y);
            const float grad = std::max(4.0f, 6.0f * scale / 100.0f);
            FillRounded(cx, graph_y, gw, gbox_h, grad, 7, 10, 16, 170);
            StrokeRounded(cx, graph_y, gw, gbox_h, grad, 1.0f, 255, 255, 255, 22);
            if (n >= 2)
            {
                const int inner = 3;
                const int ix = cx + inner, iw = std::max(4, gw - 2 * inner);
                const int iy = graph_y + inner, ih = std::max(6, gbox_h - 2 * inner);
                const double top = std::max({2.0 * mean, most * 1.08, 1.0});
                const int mid_y = iy + ih - static_cast<int>(ih * std::min(1.0, mean / top));
                Segment(float(ix), float(mid_y), float(ix + iw - 1), float(mid_y), 1.0f, 148, 163, 184, 70);
                const float stroke = std::max(1.35f, 1.5f * scale / 100.0f);
                float px = 0.0f, py = 0.0f;
                for (unsigned i = 0; i < n; ++i)
                {
                    const float x = ix + static_cast<float>((iw - 1) * double(i + kGaps - n) / double(kGaps - 1));
                    const float y = iy + ih - static_cast<float>(ih * std::min(1.0, v[i] / top));
                    if (i > 0)
                    {
                        const bool spike = v[i] > mean * 1.45 && v[i] - mean > 4.0;
                        Segment(px, py, x, y, stroke, spike ? 251 : 56, spike ? 191 : 189, spike ? 36 : 248, 245);
                    }
                    px = x; py = y;
                }
            }
        }
    }

private:
    struct Size { int cx = 0, cy = 0; };

    // GitHub 148, "Figures only": as the Windows engine's CounterDraw - "95/380" (or the one figure without frames in
    // between), white with a dark edge, 24 px on 1440 lines times the app's size, nothing behind it.
    void DrawPlain(const CounterFigures &c)
    {
        const int scale = std::clamp(c.screen_h * 100 / 1440 * c.size / 100, 35, 220);
        const float px = 24.0f * scale / 100.0f;
        char s[32] = {};
        if (c.base < 0) snprintf(s, sizeof(s), "-");
        else if (c.both && c.shown >= 0) snprintf(s, sizeof(s), "%d/%d", c.base, c.shown);
        else snprintf(s, sizeof(s), "%d", c.base);
        const int edge = std::max(1, 2 * scale / 100);
        const Size sz = Measure(px, s);
        w = std::min(kMaxW, (sz.cx + 2 * edge + 3) & ~1);
        h = std::min(kMaxH, (sz.cy + 2 * edge + 1) & ~1);
        for (int y = 0; y < h; ++y) memset(rgba.data() + static_cast<size_t>(y) * kMaxW, 0, static_cast<size_t>(w) * 4);
        // The edge: the figures once at every place around their own, then the figures.
        for (int dy = -edge; dy <= edge; ++dy)
            for (int dx = -edge; dx <= edge; ++dx)
                if ((dx || dy) && dx * dx + dy * dy <= edge * edge + 1) Text(edge + dx, edge + dy, px, s, 0, 0, 0, 150);
        Text(edge, edge, px, s, 255, 255, 255, 255);
    }

    static void Over(uint32_t &dst, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        if (a == 0) return;
        const unsigned sr = (r * a + 127u) / 255u, sg = (g * a + 127u) / 255u, sb = (b * a + 127u) / 255u;
        if (a == 255) { dst = sr | (sg << 8) | (sb << 16) | (255u << 24); return; }
        const unsigned inv = 255u - a;
        const unsigned dr = dst & 0xFFu, dg = (dst >> 8) & 0xFFu, db = (dst >> 16) & 0xFFu, da = (dst >> 24) & 0xFFu;
        const unsigned orr = std::min(255u, sr + (dr * inv + 127u) / 255u), og = std::min(255u, sg + (dg * inv + 127u) / 255u);
        const unsigned ob = std::min(255u, sb + (db * inv + 127u) / 255u), oa = std::min(255u, a + (da * inv + 127u) / 255u);
        dst = orr | (og << 8) | (ob << 16) | (oa << 24);
    }

    static float RoundedSdf(float px, float py, float x, float y, float rw, float rh, float rad)
    {
        const float hx = 0.5f * rw, hy = 0.5f * rh;
        const float qx = std::fabs(px - (x + hx)) - (hx - rad), qy = std::fabs(py - (y + hy)) - (hy - rad);
        const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rad;
    }

    void FillRounded(int rx, int ry, int rw, int rh, float rad, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const float rr = std::min(rad, 0.5f * static_cast<float>(std::min(rw, rh)));
        for (int py = std::max(0, ry - 1); py < std::min(h, ry + rh + 1); ++py)
            for (int px = std::max(0, rx - 1); px < std::min(w, rx + rw + 1); ++px)
            {
                const float cov = std::clamp(0.5f - RoundedSdf(px + 0.5f, py + 0.5f, float(rx), float(ry), float(rw), float(rh), rr), 0.0f, 1.0f);
                if (cov > 0.004f) Over(rgba[static_cast<size_t>(py) * kMaxW + px], r, g, b, static_cast<uint8_t>(a * cov + 0.5f));
            }
    }

    void StrokeRounded(int rx, int ry, int rw, int rh, float rad, float stroke, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const float rr = std::min(rad, 0.5f * static_cast<float>(std::min(rw, rh))), half = 0.5f * stroke;
        for (int py = std::max(0, ry - 1); py < std::min(h, ry + rh + 1); ++py)
            for (int px = std::max(0, rx - 1); px < std::min(w, rx + rw + 1); ++px)
            {
                const float d = RoundedSdf(px + 0.5f, py + 0.5f, float(rx), float(ry), float(rw), float(rh), rr);
                const float cov = std::clamp(0.5f + half - std::fabs(d + half), 0.0f, 1.0f);
                if (cov > 0.004f) Over(rgba[static_cast<size_t>(py) * kMaxW + px], r, g, b, static_cast<uint8_t>(a * cov + 0.5f));
            }
    }

    void Segment(float x0, float y0, float x1, float y1, float thick, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, half = 0.5f * thick;
        const int bx0 = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - half - 1.5f)));
        const int bx1 = std::min(w, static_cast<int>(std::ceil(std::max(x0, x1) + half + 1.5f)));
        const int by0 = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - half - 1.5f)));
        const int by1 = std::min(h, static_cast<int>(std::ceil(std::max(y0, y1) + half + 1.5f)));
        for (int py = by0; py < by1; ++py)
            for (int px = bx0; px < bx1; ++px)
            {
                const float fx = px + 0.5f, fy = py + 0.5f;
                const float t = len2 > 1e-6f ? std::clamp(((fx - x0) * dx + (fy - y0) * dy) / len2, 0.0f, 1.0f) : 0.0f;
                const float ex = fx - (x0 + t * dx), ey = fy - (y0 + t * dy);
                const float cov = std::clamp(0.5f - (std::sqrt(ex * ex + ey * ey) - half), 0.0f, 1.0f);
                if (cov > 0.004f) Over(rgba[static_cast<size_t>(py) * kMaxW + px], r, g, b, static_cast<uint8_t>(a * cov + 0.5f));
            }
    }

    // UTF-8 to the letters' codes.
    static std::u32string Codes(const char *s)
    {
        std::u32string out;
        for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s); *p;)
        {
            char32_t c = *p++;
            int more = 0;
            if (c >= 0xF0) { c &= 0x07; more = 3; } else if (c >= 0xE0) { c &= 0x0F; more = 2; } else if (c >= 0xC0) { c &= 0x1F; more = 1; }
            for (; more > 0 && (*p & 0xC0) == 0x80; --more) c = (c << 6) | (*p++ & 0x3F);
            out.push_back(c);
        }
        return out;
    }

    static const CounterGlyph *Glyph(char32_t c)
    {
        for (const CounterGlyph &g : kCounterGlyphs) if (g.code == c) return &g;
        return &kCounterGlyphs['?' - 32];
    }

    // A line of text at `px` (its em, pixels): its advance, and the line's height (GDI's text extent).
    static Size Measure(float px, const char *s)
    {
        if (!s || !*s) return Size();
        double advance = 0.0;
        for (char32_t c : Codes(s)) advance += Glyph(c)->advance64 / 64.0;
        const double k = px / kCounterFontEm;
        return {static_cast<int>(std::ceil(advance * k)), static_cast<int>(std::ceil((kCounterFontAscent + kCounterFontDescent) * k))};
    }

    // The text with the top of its line at (x, y): each letter's ink made smaller (a pixel the mean of the 48 px ink it
    // covers), at its own place to a fraction of a pixel.
    void Text(int x, int y, float px, const char *s, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const double k = px / kCounterFontEm;
        double pen = x;
        for (char32_t c : Codes(s))
        {
            const CounterGlyph *glyph = Glyph(c);
            if (glyph->w && glyph->h) Letter(*glyph, pen + glyph->left * k, y + glyph->top * k, k, r, g, b, a);
            pen += glyph->advance64 / 64.0 * k;
        }
    }

    void Letter(const CounterGlyph &glyph, double gx, double gy, double k, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        const uint8_t *ink = kCounterInk + glyph.at;
        const int x0 = std::max(0, static_cast<int>(std::floor(gx))), x1 = std::min(w, static_cast<int>(std::ceil(gx + glyph.w * k)));
        const int y0 = std::max(0, static_cast<int>(std::floor(gy))), y1 = std::min(h, static_cast<int>(std::ceil(gy + glyph.h * k)));
        for (int py = y0; py < y1; ++py)
        {
            // The rows of ink this pixel covers, and how much of each.
            const double sy0 = (py - gy) / k, sy1 = (py + 1 - gy) / k;
            for (int px = x0; px < x1; ++px)
            {
                const double sx0 = (px - gx) / k, sx1 = (px + 1 - gx) / k;
                double sum = 0.0;
                for (int j = std::max(0, static_cast<int>(std::floor(sy0))); j < std::min<int>(glyph.h, static_cast<int>(std::ceil(sy1))); ++j)
                {
                    const double fy = std::min(sy1, j + 1.0) - std::max(sy0, double(j));
                    if (fy <= 0.0) continue;
                    const uint8_t *row = ink + static_cast<size_t>(j) * glyph.w;
                    for (int i = std::max(0, static_cast<int>(std::floor(sx0))); i < std::min<int>(glyph.w, static_cast<int>(std::ceil(sx1))); ++i)
                    {
                        const double fx = std::min(sx1, i + 1.0) - std::max(sx0, double(i));
                        if (fx > 0.0) sum += fx * fy * row[i];
                    }
                }
                const double cov = sum / ((sx1 - sx0) * (sy1 - sy0) * 255.0);
                if (cov > 0.004) Over(rgba[static_cast<size_t>(py) * kMaxW + px], r, g, b, static_cast<uint8_t>(std::min(1.0, cov) * a + 0.5));
            }
        }
    }
};
