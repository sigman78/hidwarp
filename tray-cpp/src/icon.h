// Tray icon artwork, rendered to RGBA at any size (no image files, crisp at every DPI).
//
// * Local: a grey key cap with a 3x2 grid of keys.
// * Forwarding, host ready: filled in the profile's colour (same as the device LED) with
//   the profile number.
// * Forwarding, host not ready yet: outline in the profile's colour.
// * Device not connected: grey outline with a dim key grid.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

struct Look {
    enum Kind : uint8_t { Local, Offline, Forward } kind = Offline;
    uint8_t profile = 0;
    bool ready = false;

    int id() const { return kind | profile << 2 | ready << 4; }  // cache key
    bool operator==(const Look&) const = default;
};

using Rgb = std::array<uint8_t, 3>;

// Profile colours, matching the device's status LED (blue, green, magenta).
Rgb profile_color(uint8_t p);

struct Canvas {
    int size;
    std::vector<uint8_t> px;  // RGBA, row-major, top row first, not premultiplied

    uint8_t alpha(int x, int y) const { return px[(y * size + x) * 4 + 3]; }
    Rgb rgb(int x, int y) const {
        auto i = (y * size + x) * 4;
        return {px[i], px[i + 1], px[i + 2]};
    }
};

Canvas render_icon(Look look, int size);
