// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/deadnation_glyphs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include "ui/imgui_core.h"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "imstb_truetype.h"
#endif

namespace Fastnation::DeadNationGlyphs {
namespace {
#ifndef _WIN32
// Linux draws the key letters with the built-in Cinzel font instead of GDI.
stbtt_fontinfo* Font() {
    static stbtt_fontinfo font;
    static const bool ready = [] {
        const auto ttf = ImGui::Core::CinzelBoldFont();
        return stbtt_InitFont(&font, ttf.data(), stbtt_GetFontOffsetForIndex(ttf.data(), 0)) != 0;
    }();
    return ready ? &font : nullptr;
}

float LineWidth(stbtt_fontinfo* font, std::string_view text, float scale) {
    int width = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        int advance, bearing;
        stbtt_GetCodepointHMetrics(font, u8(text[i]), &advance, &bearing);
        width += advance + (i + 1 < text.size() ? stbtt_GetCodepointKernAdvance(font, u8(text[i]), u8(text[i + 1])) : 0);
    }
    return width * scale;
}

// Coverage (0..255) of the label centered in a w x h key face; two lines when one would be too small.
std::vector<u8> KeyLegend(std::string_view label, int w, int h, float max_height, float max_width, bool aspect_correct) {
    std::vector<u8> coverage(size_t(w) * h);
    auto* font = Font();
    if (!font || label.empty()) return coverage;
    int ascent, descent, gap;
    stbtt_GetFontVMetrics(font, &ascent, &descent, &gap);
    const float aspect_x = aspect_correct ? float(w) / float(h) : 1.f;
    std::vector<std::string_view> lines{label};
    float scale_y = stbtt_ScaleForPixelHeight(font, h * max_height);
    scale_y *= std::min(1.f, w * max_width / std::max(1.f, LineWidth(font, label, scale_y * aspect_x)));
    if (const auto space = label.rfind(' '); space != label.npos && scale_y < stbtt_ScaleForPixelHeight(font, h * (max_height * 0.53f))) {
        lines = {label.substr(0, space), label.substr(space + 1)};
        scale_y = stbtt_ScaleForPixelHeight(font, h * (max_height * 0.58f));
        scale_y *= std::min(1.f, w * max_width / std::max(1.f, std::max(LineWidth(font, lines[0], scale_y * aspect_x),
                                                                       LineWidth(font, lines[1], scale_y * aspect_x))));
    }
    const float scale_x = scale_y * aspect_x;
    const float cap = ascent * scale_y * 0.72f, pitch = cap * 1.45f;  // Cinzel is all capitals
    float baseline = (h + cap) * 0.5f - pitch * (lines.size() - 1) * 0.5f;
    for (const auto line : lines) {
        float x = (w - LineWidth(font, line, scale_x)) * 0.5f;
        for (size_t i = 0; i < line.size(); ++i) {
            const int c = u8(line[i]);
            int advance, bearing, gw, gh, gx, gy;
            stbtt_GetCodepointHMetrics(font, c, &advance, &bearing);
            const float shift = x - std::floor(x);
            if (u8* glyph = stbtt_GetCodepointBitmapSubpixel(font, scale_x, scale_y, shift, 0, c, &gw, &gh, &gx, &gy)) {
                for (int y = 0; y < gh; ++y)
                    for (int col = 0; col < gw; ++col) {
                        const int px = int(std::floor(x)) + gx + col, py = int(baseline) + gy + y;
                        if (px >= 0 && py >= 0 && px < w && py < h)
                            coverage[size_t(py) * w + px] = std::max(coverage[size_t(py) * w + px], glyph[y * gw + col]);
                    }
                stbtt_FreeBitmap(glyph, nullptr);
            }
            x += advance * scale_x + (i + 1 < line.size() ? stbtt_GetCodepointKernAdvance(font, c, u8(line[i + 1])) * scale_x : 0);
        }
        baseline += pitch;
    }
    return coverage;
}
#endif

// Below the tallest atlas. The slots stay on whole texels in every level written.
constexpr u32 X0 = 0, Y0 = 3520, Columns = 18, Rows = 5, SlotW = 224, SlotH = 112;
constexpr u32 Width = Columns * SlotW, Height = Rows * SlotH, Slots = Columns * Rows;
// The drawings are in the game's pixels, 64 to the em: its round buttons are 72 px cells with a 54 px button in the middle.
constexpr float Scale = Em / 64, KeyH = 54;
constexpr u32 PadX = 8, PadY = 2, CellH = 108;
static_assert(CellH == 72 * Scale && PadY * 2 + CellH <= SlotH);
static_assert(FirstCode + Slots <= 0x100 && X0 + Width <= Atlas && Y0 + Height <= Atlas);
static_assert(((X0 | Y0 | SlotW | SlotH) & ((1u << (Levels - 1)) - 1)) == 0);

struct Slot { Icon icon; u64 serial; bool drawn; };
std::mutex lock;  // everything below but `serial` and `count`
std::vector<Slot> slots;
std::array<Cell, Slots> cells;
std::array<std::vector<u32>, Levels> corner;  // the slots' RGBA8, as the atlases
u32 next;
std::atomic<u64> serial;
std::atomic<u32> count;

// ---- The drawings ----

float FaceWidth(const Icon& icon) {
    switch (icon.shape) {
    case Shape::Key: return icon.text.size() <= 1 ? KeyH : icon.text.size() <= 4 ? 92 : 118;
    case Shape::Mouse: return icon.part < 4 ? 40 : 50;  // with its side buttons
    case Shape::Bumper: return 66;
    case Shape::Trigger: return 58;
    default: return KeyH;
    }
}
u32 CellWidth(const Icon& icon) { return u32(std::lround((FaceWidth(icon) + 2 * Margin) * Scale)); }

// A legend in the controller screen's font, its ink centered, at most `room` wide: sampled finely enough to have both its
// coverage of a texel and the distance to its outline.
class Legend {
    static constexpr int Fine = 4;
    int w, h;  // in samples
    std::vector<u8> ink;

public:
    Legend(const std::string& text, u32 width, float em, float room) : w(int(width) * Fine), h(int(CellH) * Fine), ink(size_t(w) * h) {
        if (text.empty()) return;
        em *= Scale * Fine, room *= Scale * Fine;
#ifdef _WIN32
        const std::wstring wide(text.begin(), text.end());  // key names are ASCII
        const HDC dc = CreateCompatibleDC(nullptr);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        u32* pixels{};
        const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
        if (bitmap) {
            const HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
            const auto face = [&](float size) {
                return CreateFontW(-int(std::lround(size)), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Bahnschrift Condensed");
            };
            HFONT font = face(em);
            const HGDIOBJ old_font = SelectObject(dc, font);
            SIZE size{};
            GetTextExtentPoint32W(dc, wide.data(), int(wide.size()), &size);
            if (size.cx > room) {
                const HFONT smaller = face(em * room / size.cx);
                SelectObject(dc, smaller);
                DeleteObject(std::exchange(font, smaller));
            }
            const MAT2 identity{{0, 1}, {0, 0}, {0, 0}, {0, 1}};
            GLYPHMETRICS capital{};
            GetGlyphOutlineW(dc, L'H', GGO_METRICS, &capital, 0, nullptr, &identity);
            SetTextAlign(dc, TA_CENTER | TA_BASELINE);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            TextOutW(dc, w / 2, (h + int(capital.gmBlackBoxY)) / 2, wide.data(), int(wide.size()));
            GdiFlush();
            std::transform(pixels, pixels + ink.size(), ink.begin(), [](u32 pixel) { return u8(pixel); });
            SelectObject(dc, old_font), SelectObject(dc, old_bitmap);
            DeleteObject(font), DeleteObject(bitmap);
        }
        DeleteDC(dc);
#else
        ink = KeyLegend(text, w, h, em / h, room / w, false);
#endif
        // The font centers a letter with the space around it, which is uneven: the ink itself goes to the middle.
        int first = w, last = -1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (ink[size_t(y) * w + x] > 127) first = std::min(first, x), last = std::max(last, x);
        const int shift = last < 0 ? 0 : (first + last + 1 - w) / 2;
        for (int y = 0; shift && y < h; ++y) {
            const auto row = ink.begin() + size_t(y) * w;
            if (shift > 0) std::shift_left(row, row + w, shift), std::fill(row + w - shift, row + w, u8(0));
            else std::shift_right(row, row + w, -shift), std::fill(row, row - shift, u8(0));
        }
    }
    float Coverage(u32 x, u32 y) const {
        u32 sum = 0;
        for (int j = 0; j < Fine; ++j)
            for (int i = 0; i < Fine; ++i) sum += ink[(size_t(y) * Fine + j) * w + size_t(x) * Fine + i];
        return sum / (255.f * Fine * Fine);
    }
    // The signed distance of every texel to the outline, negative on the ink, lowered by `down`.
    std::vector<float> Distances(float down) const {
        constexpr int reach = int(8 * Scale * Fine);  // as far as an atlas goes
        std::array<std::vector<int>, 2> column;       // up and down to the nearest sample off the ink, and on it
        for (int on = 0; on < 2; ++on) {
            auto& to = column[on];
            to.assign(ink.size(), reach);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t at = size_t(y) * w + x;
                    if ((ink[at] > 127) == bool(on)) to[at] = 0;
                    else if (y) to[at] = std::min(to[at], to[at - w] + 1);
                }
            for (int y = h - 2; y >= 0; --y)
                for (int x = 0; x < w; ++x) to[size_t(y) * w + x] = std::min(to[size_t(y) * w + x], to[size_t(y + 1) * w + x] + 1);
        }
        std::vector<float> distances(ink.size() / (Fine * Fine));
        const int drop = int(std::lround(down * Scale * Fine));
        for (size_t at = 0; at < distances.size(); ++at) {
            const int x = int(at % (w / Fine)) * Fine + Fine / 2, y = std::clamp(int(at / (w / Fine)) * Fine + Fine / 2 - drop, 0, h - 1);
            const bool on = ink[size_t(y) * w + x] > 127;
            const int* const row = column[!on].data() + size_t(y) * w;
            int nearest = reach * reach;
            for (int i = std::max(x - reach, 0); i < std::min(x + reach, w); ++i) nearest = std::min(nearest, (i - x) * (i - x) + row[i] * row[i]);
            distances[at] = (std::sqrt(float(nearest)) - .5f) / (Scale * Fine) * (on ? -1 : 1);
        }
        return distances;
    }
};

// Signed distance to a rounded box centered on the origin, and to the segment a-b: negative inside.
float Box(float x, float y, float half_w, float half_h, float r) {
    const float qx = std::abs(x) - half_w + r, qy = std::abs(y) - half_h + r;
    return std::min(std::max(qx, qy), 0.f) + std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) - r;
}
float Segment(float x, float y, float ax, float ay, float bx, float by) {
    const float dx = bx - ax, dy = by - ay, t = std::clamp(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
    return std::hypot(x - ax - t * dx, y - ay - t * dy);
}
float Covered(float distance) { return std::clamp(.5f - distance * Scale, 0.f, 1.f); }

// The mouse is drawn without its side buttons unless one of them is the lit one: two bars on its left, 5 over 4.
float MouseX(const Icon& icon, float x) { return icon.part < 4 ? x : x - 5; }
float Side(int part, float x, float y) { return Box(x + 21.5f, y + (part == 4 ? -8.5f : 8.5f), 3.5f, 7, 2.5f); }

// The outline of an icon. A left shoulder button is round at the outer corner; a right one is its mirror.
float Edge(const Icon& icon, float x, float y) {
    const float half_w = FaceWidth(icon) * .5f;
    const auto shoulder = [&](float half_h, float outer, float inner) {
        if (icon.part) x = -x;
        return Box(x, y, half_w, half_h, y > 0 ? 9.f : x < 0 ? outer : inner);
    };
    switch (icon.shape) {
    case Shape::Key: case Shape::Arrow: return Box(x, y, half_w, KeyH * .5f, 11);
    case Shape::Mouse: {
        const float body = Box(MouseX(icon, x), y, 20, KeyH * .5f, 20);
        return icon.part < 4 ? body : std::min({body, Side(4, x, y), Side(5, x, y)});
    }
    case Shape::Bumper: return shoulder(20, 20, 9);
    case Shape::Trigger: return shoulder(27, 30, 16);
    case Shape::Stick: {  // pushed by an arrowhead, as on the game's L3 and R3
        const float arrow = Segment(std::abs(x), y, 0, -16, 10, -26) - 3;
        return std::min(arrow, std::max(std::hypot(x, y - 4) - 23, 3 - arrow));
    }
    default: return std::hypot(x, y) - KeyH * .5f;
    }
}

// The white symbol of an icon at a point from its middle; `edge` is the distance to its outline.
float Symbol(const Icon& icon, float x, float y, float edge) {
    switch (icon.shape) {
    case Shape::Arrow: {
        for (int i = 0; i < icon.part; ++i) x = std::exchange(y, -x);
        constexpr float s = KeyH * .23f;
        return Covered(std::min(Segment(x, y, 0, s, 0, -s), Segment(std::abs(x), y, 0, -s, s * .8f, -s * .2f)) - 2.4f);
    }
    case Shape::Menu: return Covered(Segment(x, y - std::clamp(std::round(y / 8.5f), -1.f, 1.f) * 8.5f, -11, 0, 11, 0) - 2);
    case Shape::View: {  // a window over another
        const float front = Box(x - 3.5f, y - 3.5f, 10.5f, 8.5f, 2), back = Box(x + 3.5f, y + 4, 10.5f, 8.5f, 2);
        return std::max(Covered(std::abs(front) - 1.7f), std::min(Covered(std::abs(back) - 1.7f), Covered(4.2f - front)));
    }
    case Shape::Mouse: {
        constexpr float split = -2;
        const float button = std::max(y - split + 1.8f, edge + 3.4f);
        switch (icon.part) {
        case 1: return Covered(std::max(button, x + 1.8f));
        case 2: return Covered(std::max(button, 1.8f - x));
        case 3: return Covered(Box(x, y + 13, 3.5f, 7, 3));
        case 4: case 5: return Covered(Side(icon.part, x, y));
        default: return 0;
        }
    }
    default: return 0;
    }
}

// The fonts' shader reads alpha as a distance: 127 on the outline, 16 more or less per pixel inside or outside it. The
// color has the rest. As in the game's art, the buttons are black with a grey ring and a white symbol, but the shoulders
// and the sticks are white with their name cut out.
void Draw(u32 slot) {
    const Icon& icon = slots[slot].icon;
    const u32 w = cells[slot].w;
    const bool cut = icon.shape >= Shape::Bumper;
    const float em = cut ? icon.shape == Shape::Stick ? 30.f : 38.f : icon.text.size() > 1 ? 32.4f : 36.7f;
    const Legend legend(icon.text, w, em, FaceWidth(icon) - (cut ? 14 : 12));
    const std::vector<float> name = cut ? legend.Distances(icon.shape == Shape::Stick ? 5.f : icon.shape == Shape::Trigger ? 2.f : 0.f) : std::vector<float>{};
    const u32 left = slot % Columns * SlotW, top = slot / Columns * SlotH;
    for (u32 y = 0; y < SlotH; ++y) std::fill_n(&corner[0][(top + y) * Width + left], SlotW, 0u);
    for (u32 y = 0; y < CellH; ++y)
        for (u32 x = 0; x < w; ++x) {
            const float px = (x + .5f - w * .5f) / Scale, py = (y + .5f - CellH * .5f) / Scale;
            float edge = Edge(icon, px, py), grey = 255;
            if (cut) {
                edge = std::max(edge, -name[size_t(y) * w + x]);
            } else {
                float ring = Covered(-edge - 1.9f);  // out to the cell's end, so the small levels do not darken it
                if (icon.shape == Shape::Mouse) {
                    const float mx = MouseX(icon, px);
                    ring = std::max(ring, Covered(std::min(std::abs(py + 2), std::max(std::abs(mx), py + 2)) - 1));
                    if (icon.part >= 4 && mx < -21) ring = .6f;  // a side button; the lit one is white
                }
                grey = std::lerp(ring * 188, 255.f, std::max(legend.Coverage(x, y), Symbol(icon, px, py, edge)));
            }
            const u32 alpha = u32(std::clamp(127.5f - 16 * edge, 0.f, 255.f));
            corner[0][(top + PadY + y) * Width + left + PadX + x] = u32(grey + .5f) * 0x010101u | alpha << 24;
        }
    for (u32 m = 1; m < Levels; ++m) {
        const u32 pitch = Width >> m, above = Width >> (m - 1);
        for (u32 y = top >> m; y < (top + SlotH) >> m; ++y)
            for (u32 x = left >> m; x < (left + SlotW) >> m; ++x) {
                const u32* from = &corner[m - 1][y * 2 * above + x * 2];
                u32 texel = 0;
                for (u32 shift = 0; shift < 32; shift += 8) {
                    u32 sum = 2;
                    for (const u32 at : {0u, 1u, above, above + 1}) sum += from[at] >> shift & 0xff;
                    texel |= sum / 4 << shift;
                }
                corner[m][y * pitch + x] = texel;
            }
    }
    slots[slot].drawn = true;
}

constexpr u32 TileBytes = 256;
// A texel's place in its 8x8 micro tile: the bits of x and y interleaved.
constexpr u32 Morton(u32 x, u32 y) {
    u32 at = 0;
    for (u32 b = 0; b < 3; ++b) at |= (x >> b & 1) << 2 * b | (y >> b & 1) << (2 * b + 1);
    return at;
}
}  // namespace

u32 Code(const Icon& icon) {
    std::scoped_lock guard(lock);
    const auto known = std::ranges::find(slots, icon, &Slot::icon);
    if (known != slots.end()) return FirstCode + u32(known - slots.begin());
    const u32 slot = next++ % Slots;  // full: the oldest goes, and comes back on its next use
    if (slot == slots.size()) slots.emplace_back();
    const u64 now = serial.load(std::memory_order_relaxed) + 1;
    slots[slot] = {icon, now, false};
    cells[slot] = {u16(X0 + slot % Columns * SlotW + PadX), u16(Y0 + slot / Columns * SlotH + PadY), u16(CellWidth(icon)), u16(CellH), icon.place};
    count.store(u32(slots.size()), std::memory_order_release);
    serial.store(now, std::memory_order_release);
    return FirstCode + slot;
}

u64 Serial() { return serial.load(std::memory_order_acquire); }
std::span<const Cell> Cells() { return std::span(cells).first(count.load(std::memory_order_acquire)); }

u64 Upload(u64 since, const u8* tiles, std::span<const Level, Levels> levels, const std::function<void(u64, const u8*, u64)>& write) {
    std::scoped_lock guard(lock);
    if (corner[0].empty())
        for (u32 m = 0; m < Levels; ++m) corner[m].resize(size_t(Width >> m) * (Height >> m));
    for (u32 i = 0; i < slots.size(); ++i)
        if (!slots[i].drawn) Draw(i);
    std::vector<u8> run;
    for (u32 i = 0; i < slots.size(); ++i) {
        if (slots[i].serial <= since) continue;
        for (u32 m = 0; m < Levels; ++m) {
            // In the small levels a tile also holds other icons and the game's own letters: those keep their texels.
            const u32 x0 = X0 >> m, y0 = Y0 >> m, w = Width >> m, h = Height >> m;
            const u32 left = (X0 + i % Columns * SlotW) >> m, top = (Y0 + i / Columns * SlotH) >> m;
            const u32 first = left / 8, last = (left + (SlotW >> m) - 1) / 8;
            run.resize((last - first + 1) * TileBytes);
            for (u32 row = top / 8; row <= (top + (SlotH >> m) - 1) / 8; ++row) {
                const u64 offset = levels[m].offset + (u64(row) * (levels[m].pitch / 8) + first) * TileBytes;
                std::memcpy(run.data(), tiles + offset, run.size());
                for (u32 y = std::max(row * 8, y0); y < std::min(row * 8 + 8, y0 + h); ++y)
                    for (u32 x = std::max(first * 8, x0); x < std::min(last * 8 + 8, x0 + w); ++x)
                        std::memcpy(run.data() + (x / 8 - first) * TileBytes + Morton(x & 7, y & 7) * 4, &corner[m][(y - y0) * w + x - x0], 4);
                write(offset, run.data(), run.size());
            }
        }
    }
    return serial.load(std::memory_order_relaxed);
}

}  // namespace Fastnation::DeadNationGlyphs
