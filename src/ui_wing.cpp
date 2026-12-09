// WING32.DLL: WinG DCs and 8-bit DIB bitmaps whose pixels the game writes directly, blitted to windows.
#include <cstring>

#include "ui.h"

namespace ui {

uint16_t createDibSection(DC* dc, uint32_t bmi, uint32_t usage, uint32_t* bitsOut);

static GdiObj* selectedBitmap(uint16_t hdc) {
    DC* dc = dcGet(hdc);
    return (dc && dc->memory) ? gdiGet(dc->bitmap, GdiType::Bitmap) : nullptr;
}

static uint32_t bufferStart(GdiObj* o) {
    if (!o || !o->guestBits) return 0;
    return o->guestPitch >= 0 ? o->guestBits : o->guestBits - (uint32_t)(-o->guestPitch) * (o->bh - 1);
}

void registerWinG() {
    using emu::Call;
    auto W = [](const char* name, int argc, emu::ApiFn fn) { emu::defineApi("WING32.dll", name, argc, std::move(fn)); };
    W("WinGCreateDC", 0, [](Call&) -> uint32_t { return dcCreateMemory(); });
    W("WinGRecommendDIBFormat", 1, [](Call& c) -> uint32_t {
        uint32_t p = c.a(0);
        if (!p) return 0;
        memset(emu::mem->ptr(p), 0, 40);
        g.wd(p, 40);
        g.wd(p + 4, 1);
        g.wd(p + 8, 0xffffffffu);  // -1: top-down is the fastest format
        g.ww(p + 12, 1);
        g.ww(p + 14, 8);
        return 1;
    });
    W("WinGCreateBitmap", 3, [](Call& c) -> uint32_t {
        DC* dc = dcGet((uint16_t)c.a(0));
        uint32_t bits = 0;
        uint16_t h = createDibSection(dc, c.a(1), 0, &bits);
        if (c.a(2)) g.wd(c.a(2), bits);
        GdiObj* o = gdiGet(h, GdiType::Bitmap);
        emu::log("WinGCreateBitmap %dx%d %s -> %04x bits %08x", o ? o->bw : 0, o ? o->bh : 0,
                 o && o->guestPitch >= 0 ? "top-down" : "bottom-up", h, bits);
        return h;
    });
    W("WinGGetDIBPointer", 2, [](Call& c) -> uint32_t {
        GdiObj* o = gdiGet((uint16_t)c.a(0), GdiType::Bitmap);
        if (!o) return 0;
        if (c.a(1)) {
            uint32_t p = c.a(1);
            memset(emu::mem->ptr(p), 0, 40);
            g.wd(p, 40);
            g.wd(p + 4, (uint32_t)o->bw);
            g.wd(p + 8, (uint32_t)(o->guestPitch >= 0 ? -o->bh : o->bh));
            g.ww(p + 12, 1);
            g.ww(p + 14, (uint16_t)o->bpp);
        }
        return bufferStart(o);
    });
    W("WinGSetDIBColorTable", 4, [](Call& c) -> uint32_t {
        GdiObj* o = selectedBitmap((uint16_t)c.a(0));
        uint32_t start = c.a(1), n = c.a(2), p = c.a(3);
        if (!o) return 0;
        if (o->colorTable.size() < 256) o->colorTable.resize(256, {0, 0, 0});
        uint32_t k = 0;
        for (; k < n && start + k < 256; k++) o->colorTable[start + k] = {g.rb(p + 4 * k + 2), g.rb(p + 4 * k + 1), g.rb(p + 4 * k)};
        return k;
    });
    W("WinGGetDIBColorTable", 4, [](Call& c) -> uint32_t {
        GdiObj* o = selectedBitmap((uint16_t)c.a(0));
        uint32_t start = c.a(1), n = c.a(2), p = c.a(3);
        if (!o) return 0;
        uint32_t k = 0;
        for (; k < n && start + k < o->colorTable.size(); k++) {
            auto& col = o->colorTable[start + k];
            g.wb(p + 4 * k, col[2]); g.wb(p + 4 * k + 1, col[1]); g.wb(p + 4 * k + 2, col[0]); g.wb(p + 4 * k + 3, 0);
        }
        return k;
    });
    W("WinGBitBlt", 8, [](Call& c) -> uint32_t {
        DC* dst = dcGet((uint16_t)c.a(0));
        GdiObj* src = selectedBitmap((uint16_t)c.a(5));
        if (!dst || !src) return 0;
        blitBitmapToDC(dst, c.i(1), c.i(2), c.i(3), c.i(4), src, c.i(6), c.i(7), c.i(3), c.i(4));
        return 1;
    });
    W("WinGStretchBlt", 10, [](Call& c) -> uint32_t {
        DC* dst = dcGet((uint16_t)c.a(0));
        GdiObj* src = selectedBitmap((uint16_t)c.a(5));
        if (!dst || !src) return 0;
        blitBitmapToDC(dst, c.i(1), c.i(2), c.i(3), c.i(4), src, c.i(6), c.i(7), c.i(8), c.i(9));
        return 1;
    });
    W("WinGCreateHalftonePalette", 0, [](Call&) -> uint32_t { return stockObject(15); });
    W("WinGCreateHalftoneBrush", 3, [](Call& c) -> uint32_t {
        auto o = std::make_unique<GdiObj>();
        o->type = GdiType::Brush;
        o->color = c.a(1);
        return gdiAdd(std::move(o));
    });
}

}  // namespace ui
