// Build step: writes the exe icon (.ico with 16..64 px, 32-bit PNG-less BMP entries) from the
// tray icon artwork. Usage: mkico out.ico
#include <cstdio>

#include "icon.h"

static void put16(FILE* f, uint16_t v) { std::fwrite(&v, 2, 1, f); }
static void put32(FILE* f, uint32_t v) { std::fwrite(&v, 4, 1, f); }

int main(int argc, char** argv) {
    const int sizes[] = {16, 20, 24, 32, 48, 64};
    FILE* f = argc > 1 ? std::fopen(argv[1], "wb") : nullptr;
    if (!f) return 1;
    put16(f, 0), put16(f, 1), put16(f, uint16_t(std::size(sizes)));  // ICONDIR
    uint32_t offset = 6 + 16 * uint32_t(std::size(sizes));
    for (int s : sizes) {  // ICONDIRENTRY: BITMAPINFOHEADER + BGRA rows + AND mask rows
        uint32_t bytes = 40 + s * s * 4 + s * ((s + 31) / 32 * 4);
        std::fputc(s, f), std::fputc(s, f), std::fputc(0, f), std::fputc(0, f);
        put16(f, 1), put16(f, 32), put32(f, bytes), put32(f, offset);
        offset += bytes;
    }
    for (int s : sizes) {
        auto c = render_icon({Look::Forward, 0, true}, s);
        put32(f, 40), put32(f, s), put32(f, 2 * s), put16(f, 1), put16(f, 32);  // height covers XOR + AND
        for (int i = 0; i < 6; i++) put32(f, 0);
        for (int y = s - 1; y >= 0; y--)  // bottom-up
            for (int x = 0; x < s; x++) {
                auto p = &c.px[(y * s + x) * 4];
                uint8_t bgra[] = {p[2], p[1], p[0], p[3]};
                std::fwrite(bgra, 4, 1, f);
            }
        for (int i = 0; i < s * ((s + 31) / 32 * 4); i++) std::fputc(0, f);  // alpha decides
    }
    return std::fclose(f) ? 1 : 0;
}
