#include "icon.h"

#include <algorithm>
#include <cmath>

static constexpr Rgb GREY{0x80, 0x86, 0x8E};
static constexpr Rgb WHITE{0xFF, 0xFF, 0xFF};

// 5x7 digits, one row per byte, bit 4 = left column.
static constexpr uint8_t DIGITS[10][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
};

Rgb profile_color(uint8_t p) {
    switch (p) {
        case 0: return {0x1E, 0x6F, 0xE8};
        case 1: return {0x1F, 0xA6, 0x4A};
        default: return {0xC0, 0x2E, 0xC4};
    }
}

namespace {

struct Painter {
    Canvas& c;

    void put(int x, int y, Rgb col, uint8_t a) {
        if (x < 0 || y < 0 || x >= c.size || y >= c.size) return;
        auto i = (y * c.size + x) * 4;
        c.px[i] = col[0], c.px[i + 1] = col[1], c.px[i + 2] = col[2], c.px[i + 3] = a;
    }

    // signed distance (positive inside) to a rounded square [0,n]^2 with corner radius r
    static float rounded_dist(float x, float y, float n, float r) {
        float dx = x - std::clamp(x, r, n - r), dy = y - std::clamp(y, r, n - r);
        if (dx == 0 && dy == 0) return std::min({x, y, n - x, n - y});
        return r - std::sqrt(dx * dx + dy * dy);
    }

    // Rounded square covering the canvas; border = 0 fills it.
    void rounded(Rgb col, int border) {
        float n = float(c.size), r = std::max(n * 0.22f, 2.0f);
        for (int y = 0; y < c.size; y++)
            for (int x = 0; x < c.size; x++) {
                float d = rounded_dist(x + 0.5f, y + 0.5f, n, r);
                float a = std::clamp(d + 0.5f, 0.0f, 1.0f);
                if (border) a *= std::clamp(border - d + 0.5f, 0.0f, 1.0f);
                if (a > 0) put(x, y, col, uint8_t(a * 255));
            }
    }

    void rect(int x0, int y0, int w, int h, Rgb col) {
        for (int y = y0; y < y0 + h; y++)
            for (int x = x0; x < x0 + w; x++) put(x, y, col, 255);
    }

    void digit(int d, Rgb col) {
        int s = std::max(c.size / 8, 1), x0 = (c.size - 5 * s) / 2, y0 = (c.size - 7 * s) / 2;
        for (int row = 0; row < 7; row++)
            for (int colm = 0; colm < 5; colm++)
                if (DIGITS[d % 10][row] & (0x10 >> colm)) rect(x0 + colm * s, y0 + row * s, s, s, col);
    }

    void key_grid(Rgb col) {
        int n = c.size, k = std::max(n / 5, 2), gap = std::max(n / 16, 1);
        int x0 = (n - (3 * k + 2 * gap)) / 2, y0 = (n - (2 * k + gap)) / 2;
        for (int row = 0; row < 2; row++)
            for (int colm = 0; colm < 3; colm++) rect(x0 + colm * (k + gap), y0 + row * (k + gap), k, k, col);
    }
};

}  // namespace

Canvas render_icon(Look look, int size) {
    Canvas c{size, std::vector<uint8_t>(size * size * 4)};
    Painter p{c};
    int border = std::max(size / 8, 2);
    switch (look.kind) {
        case Look::Local:
            p.rounded(GREY, 0);
            p.key_grid(WHITE);
            break;
        case Look::Offline:
            p.rounded(GREY, border);
            p.key_grid({0xB0, 0xB4, 0xBA});
            break;
        case Look::Forward:
            if (look.ready) {
                p.rounded(profile_color(look.profile), 0);
                p.digit(look.profile + 1, WHITE);
            } else {
                p.rounded(profile_color(look.profile), border);
                p.digit(look.profile + 1, profile_color(look.profile));
            }
            break;
    }
    return c;
}
