// SPDX-License-Identifier: GPL-2.0-or-later
// Dead Nation's controller screen, laid out on a 1280x720 canvas scaled to the game's area.
#include "ui/deadnation_controls_ui.h"
#include "orbis/common/types.h"
#include "debug/live_input.h"
#include "input/deadnation_bindings.h"
#include "input/input_handler.h"
#include "main/config.h"
#include "orbis/common/util.h"
#include "ui/fastnation_ui_theme.h"
#include "ui/imgui_core.h"
#include "ui/imgui_layer.h"
#include "ui/imgui_texture.h"
#include "ui/trophies.h"
#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <initializer_list>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace Fastnation::DeadNationControlsUi {
namespace {
constexpr ImU32 Rgb(u32 hex, float alpha = 1.f) {
    return IM_COL32(hex >> 16 & 0xff, hex >> 8 & 0xff, hex & 0xff, int(alpha * 255.f + .5f));
}

#ifdef _WIN32
// The design's font is Bahnschrift's condensed faces. They are instances of one variable font, of which stb_truetype only
// reaches the regular one: GDI names each, and hands out its glyphs.
struct Face { const wchar_t* name; int weight; };
struct Sized { HDC dc; HFONT font; };

bool FaceInit(ImFontAtlas*, ImFontConfig* src, ImFontBaked* baked, void* data) {
    const Face& face = *static_cast<const Face*>(src->FontData);
    auto& sized = *static_cast<Sized*>(data);
    sized.dc = CreateCompatibleDC(nullptr);
    sized.font = CreateFontW(-std::max(1L, std::lround(baked->Size * baked->RasterizerDensity)), 0, 0, 0, face.weight, 0, 0, 0,
                             DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face.name);
    SelectObject(sized.dc, sized.font);
    baked->Ascent = std::round(baked->Size * .8f);
    baked->Descent = baked->Ascent - baked->Size;
    return true;
}
void FaceDestroy(ImFontAtlas*, ImFontConfig*, ImFontBaked*, void* data) {
    const auto& sized = *static_cast<Sized*>(data);
    DeleteDC(sized.dc);
    DeleteObject(sized.font);
}
bool FaceGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* data, ImWchar codepoint, ImFontGlyph* out,
               float* advance_only) {
    const HDC dc = static_cast<Sized*>(data)->dc;
    const wchar_t character = wchar_t(codepoint);
    WORD index{};
    if (GetGlyphIndicesW(dc, &character, 1, &index, GGI_MARK_NONEXISTING_GLYPHS) != 1 || index == 0xffff) return false;
    const MAT2 identity{{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    GLYPHMETRICS metrics{};
    constexpr UINT format = GGO_GLYPH_INDEX | GGO_UNHINTED | GGO_GRAY8_BITMAP;
    const DWORD bytes = GetGlyphOutlineW(dc, index, format, &metrics, 0, nullptr, &identity);
    if (bytes == GDI_ERROR) return false;
    const float density = baked->RasterizerDensity, advance = metrics.gmCellIncX / density;
    if (advance_only) {
        *advance_only = advance;
        return true;
    }
    out->Codepoint = codepoint;
    out->AdvanceX = advance;
    if (!bytes) return true;  // a space
    std::vector<u8> pixels(bytes);
    GetGlyphOutlineW(dc, index, format, &metrics, bytes, pixels.data(), &identity);
    for (u8& pixel : pixels) pixel = u8(std::min(pixel * 255 / 64, 255));  // GDI counts coverage in 65 levels
    const int width = int(metrics.gmBlackBoxX), height = int(metrics.gmBlackBoxY);
    const ImFontAtlasRectId id = ImFontAtlasPackAddRect(atlas, width, height);
    if (id == ImFontAtlasRectId_Invalid) return false;
    ImTextureRect* rect = ImFontAtlasPackGetRect(atlas, id);
    out->X0 = metrics.gmptGlyphOrigin.x / density;
    out->Y0 = baked->Ascent - metrics.gmptGlyphOrigin.y / density;
    out->X1 = out->X0 + width / density;
    out->Y1 = out->Y0 + height / density;
    out->Visible = true;
    out->PackId = id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out, rect, pixels.data(), ImTextureFormat_Alpha8, (width + 3) & ~3);
    return true;
}
ImFont* AddFace(const Face& face) {
    static const ImFontLoader loader = [] {
        ImFontLoader gdi;
        gdi.Name = "gdi";
        gdi.FontBakedInit = FaceInit;
        gdi.FontBakedDestroy = FaceDestroy;
        gdi.FontBakedLoadGlyph = FaceGlyph;
        gdi.FontBakedSrcLoaderDataSize = sizeof(Sized);
        return gdi;
    }();
    ImFontConfig config;
    config.FontLoader = &loader;
    config.FontData = const_cast<Face*>(&face);
    config.FontDataSize = sizeof(face);
    config.FontDataOwnedByAtlas = false;
    return ImGui::GetIO().Fonts->AddFont(&config);
}
#endif

ImFont* bold_font;
ImFont* semibold_font;
void LoadFonts() {
    if (bold_font) return;
#ifdef _WIN32
    static constexpr Face bold{L"Bahnschrift Condensed", FW_BOLD}, semibold{L"Bahnschrift SemiBold Condensed", FW_NORMAL};
    bold_font = AddFace(bold);
    semibold_font = AddFace(semibold);
#else
    bold_font = semibold_font = UI::g_font_body;
#endif
}

// 2x3 affine: the canvas, and the drawings' own translations, rotations and mirrors.
struct Xform {
    float a{1}, b{}, c{}, d{1}, e{}, f{};
    ImVec2 operator()(ImVec2 p) const { return {a * p.x + c * p.y + e, b * p.x + d * p.y + f}; }
    Xform operator*(const Xform& o) const {
        return {a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d, b * o.c + d * o.d, a * o.e + c * o.f + e, b * o.e + d * o.f + f};
    }
    Xform At(float x, float y) const { return *this * Xform{1, 0, 0, 1, x, y}; }
    Xform Turn(float degrees) const {
        const float r = degrees * 3.14159265f / 180.f;
        return *this * Xform{std::cos(r), std::sin(r), -std::sin(r), std::cos(r)};
    }
    Xform Scale(float x, float y) const { return *this * Xform{x, 0, 0, y}; }
    float Magnification() const { return std::sqrt(std::abs(a * d - b * c)); }
    Xform Inverse() const {
        const float i = 1.f / (a * d - b * c);
        return {d * i, -b * i, -c * i, a * i, (c * f - d * e) * i, (b * e - a * f) * i};
    }
};

using Points = std::vector<ImVec2>;
struct Contour { Points points; bool closed{}; };

// The subset of SVG path data the drawings use: absolute M L H V Q C Z.
std::vector<Contour> Path(std::string_view data) {
    std::vector<Contour> out;
    const std::string text(data);
    const char* s = text.c_str();
    ImVec2 at{};
    char op{};
    const auto number = [&] {
        char* end{};
        const float value = std::strtof(s, &end);
        s = end;
        return value;
    };
    const auto pair = [&] {
        const float x = number();
        return ImVec2{x, number()};
    };
    const auto curve = [&](ImVec2 c1, ImVec2 c2, ImVec2 to) {
        const ImVec2 from = at;
        for (int i = 1; i <= 12; ++i) {
            const float t = i / 12.f, u = 1.f - t;
            out.back().points.push_back(from * (u * u * u) + c1 * (3 * u * u * t) + c2 * (3 * u * t * t) + to * (t * t * t));
        }
        at = to;
    };
    while (*s) {
        if (*s == ' ') {
            ++s;
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(*s))) op = *s++;
        if (op == 'Z') {
            out.back().closed = true;
            op = 0;
        } else if (op == 'M') {
            at = pair();
            out.push_back({{at}});
            op = 'L';
        } else if (op == 'L' || op == 'H' || op == 'V') {
            if (op == 'L') at = pair();
            else (op == 'H' ? at.x : at.y) = number();
            out.back().points.push_back(at);
        } else if (op == 'Q') {
            const ImVec2 control = pair(), to = pair();
            curve(at + (control - at) * (2.f / 3.f), to + (control - to) * (2.f / 3.f), to);
        } else if (op == 'C') {
            const ImVec2 c1 = pair(), c2 = pair();
            curve(c1, c2, pair());
        } else {
            ++s;
        }
    }
    return out;
}
Contour Shape(std::string_view data) { return Path(data).front(); }

Contour Ellipse(float cx, float cy, float rx, float ry) {
    Contour out{{}, true};
    const int count = std::clamp(int(std::max(rx, ry) * 2.f), 16, 64);
    for (int i = 0; i < count; ++i) {
        const float angle = 6.28318531f * i / count;
        out.points.push_back({cx + rx * std::cos(angle), cy + ry * std::sin(angle)});
    }
    return out;
}
Contour Circle(float cx, float cy, float r) { return Ellipse(cx, cy, r, r); }
Contour Box(float x, float y, float w, float h, float r = 0) {
    r = std::min({r, w / 2, h / 2});
    if (r <= 0) return {{{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, true};
    Contour out{{}, true};
    const ImVec2 corners[]{{x + w - r, y + r}, {x + w - r, y + h - r}, {x + r, y + h - r}, {x + r, y + r}};
    for (int corner = 0; corner < 4; ++corner)
        for (int i = 0; i <= 5; ++i) {
            const float angle = 1.57079633f * (corner - 1 + i / 5.f);
            out.points.push_back(corners[corner] + ImVec2{std::cos(angle), std::sin(angle)} * r);
        }
    return out;
}

// A flat color, a top to bottom gradient over the shape's box, or the lit sphere of the dark buttons.
struct Paint {
    enum Kind { Flat, Down, Orb } kind{Flat};
    ImU32 first{}, last{}, middle{};
    float middle_at{-1};
    Paint(ImU32 color) : first(color), last(color) {}
    Paint(Kind kind, ImU32 first, ImU32 last) : kind(kind), first(first), last(last) {}
    Paint(Kind kind, ImU32 first, float at, ImU32 middle, ImU32 last) : kind(kind), first(first), last(last), middle(middle), middle_at(at) {}
    bool Linear() const { return middle_at < 0 && kind != Orb; }  // vertex colors on the outline render it exactly
    ImU32 At(ImVec2 unit) const {
        if (kind == Flat) return first;
        const float t = std::clamp(kind == Down ? unit.y : std::hypot(unit.x - .35f, unit.y - .28f) / .8f, 0.f, 1.f);
        ImU32 from = first, to = last;
        float u = t;
        if (middle_at >= 0) {
            if (t < middle_at) to = middle, u = t / middle_at;
            else from = middle, u = (t - middle_at) / (1.f - middle_at);
        }
        ImU32 mixed = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const int a = from >> shift & 0xff, b = to >> shift & 0xff;
            mixed |= ImU32(a + int((b - a) * u + .5f)) << shift;
        }
        return mixed;
    }
};
const Paint red{Paint::Down, Rgb(0xff6a5c), .45f, Rgb(0xd91418), Rgb(0x7c0307)};
const Paint orb{Paint::Orb, Rgb(0xff6b66), .45f, Rgb(0xb50d12), Rgb(0x3f0204)};
const Paint silver{Paint::Down, Rgb(0xffffff), .55f, Rgb(0x9a9a9a), Rgb(0xdddddd)};
const Paint glass{Paint::Down, Rgb(0xffffff, .14f), Rgb(0x000000, .72f)};

Points Dense(const Contour& contour, float step) {
    Points out;
    const size_t count = contour.points.size(), edges = contour.closed ? count : count - 1;
    for (size_t i = 0; i < edges; ++i) {
        const ImVec2 a = contour.points[i], d = contour.points[(i + 1) % count] - a;
        const int parts = std::max(1, int(std::hypot(d.x, d.y) / step));
        for (int k = 0; k < parts; ++k) out.push_back(a + d * (float(k) / parts));
    }
    if (!contour.closed) out.push_back(contour.points.back());
    return out;
}

enum Anchor { Left, Middle, Right };

struct Canvas {
    ImDrawList* list;
    Xform root;
    float alpha{1};

    ImU32 Tint(ImU32 color) const { return (color & ~IM_COL32_A_MASK) | ImU32((color >> IM_COL32_A_SHIFT) * alpha + .5f) << IM_COL32_A_SHIFT; }

    // Repaints the vertices added since `first`, keeping their anti-aliasing coverage.
    void Shade(int first, const Xform& xf, const Contour& contour, const Paint& paint) {
        ImVec2 lo = contour.points[0], hi = lo;
        for (const ImVec2 p : contour.points) lo = ImMin(lo, p), hi = ImMax(hi, p);
        const ImVec2 size = ImMax(hi - lo, ImVec2{.01f, .01f});
        const Xform back = xf.Inverse();
        for (int i = first; i < list->VtxBuffer.Size; ++i) {
            ImDrawVert& v = list->VtxBuffer[i];
            const ImVec2 unit = (back(v.pos) - lo) / size;
            const ImU32 color = Tint(paint.At(unit));
            const u32 coverage = v.col >> IM_COL32_A_SHIFT;
            v.col = (color & ~IM_COL32_A_MASK) | ((color >> IM_COL32_A_SHIFT) * coverage / 255) << IM_COL32_A_SHIFT;
        }
    }

    // The outline on screen. Arcs and closed curves end where they began: a repeated point makes spikes and breaks the fill.
    static Points OnScreen(const Xform& xf, const Points& local, bool closed) {
        Points out;
        for (const ImVec2 p : local)
            if (const ImVec2 at = xf(p); out.empty() || ImLengthSqr(at - out.back()) > .04f) out.push_back(at);
        if (closed && out.size() > 1 && ImLengthSqr(out.front() - out.back()) <= .04f) out.pop_back();
        return out;
    }
    static void Clockwise(Points& points) {  // ImGui fringes, and the halo grows, outwards of clockwise outlines
        float area = 0;
        for (size_t i = 0; i < points.size(); ++i) {
            const ImVec2 a = points[i], b = points[(i + 1) % points.size()];
            area += a.x * b.y - b.x * a.y;
        }
        if (area < 0) std::ranges::reverse(points);
    }

    // Bands along an outline with round joins: each ring is an offset to the side (positive is outwards of a clockwise
    // outline) and its color.
    struct Ring { float offset; ImU32 color; };
    void Strip(const Points& points, bool closed, std::initializer_list<Ring> rings) {
        const int count = int(points.size());
        if (count < 2) return;
        const auto direction = [&](int from) {
            const ImVec2 d = points[(from + 1) % count] - points[from];
            return d * (1.f / std::hypot(d.x, d.y));
        };
        struct Sample { ImVec2 at, positive, negative; };
        std::vector<Sample> samples;
        for (int i = 0; i < count; ++i) {
            const ImVec2 d0 = direction(!closed && !i ? 0 : (i + count - 1) % count);
            const ImVec2 d1 = direction(!closed && i == count - 1 ? i - 1 : i);
            const ImVec2 n0{d0.y, -d0.x}, n1{d1.y, -d1.x};
            const float dot = d0.x * d1.x + d0.y * d1.y, turn = std::atan2(d0.x * d1.y - d0.y * d1.x, dot);
            const ImVec2 miter = (n0 + n1) * (1.f / std::max(1.f + dot, .5f));
            const int steps = std::abs(turn) > .1f ? int(std::ceil(std::abs(turn) / .3f)) : 0;
            if (!steps) samples.push_back({points[i], miter, miter});
            for (int j = 0; steps && j <= steps; ++j) {  // an arc on the outer side of the corner, the miter inside
                const float c = std::cos(turn * j / steps), s = std::sin(turn * j / steps);
                const ImVec2 n{n0.x * c - n0.y * s, n0.x * s + n0.y * c};
                samples.push_back({points[i], turn > 0 ? n : miter, turn > 0 ? miter : n});
            }
        }
        const int length = int(samples.size()), width = int(rings.size()), links = closed ? length : length - 1;
        list->PrimReserve(links * (width - 1) * 6, length * width);
        const u32 base = list->_VtxCurrentIdx;
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        for (const Sample& sample : samples)
            for (const Ring& ring : rings)
                list->PrimWriteVtx(sample.at + (ring.offset > 0 ? sample.positive : sample.negative) * ring.offset, uv, ring.color);
        for (int i = 0; i < links; ++i)
            for (int r = 0; r + 1 < width; ++r) {
                const u32 a = base + i * width + r, b = base + (i + 1) % length * width + r;
                for (const u32 index : {a, b, b + 1, a, b + 1, a + 1}) list->PrimWriteIdx(index);
            }
    }

    // A soft, gaussian falloff outwards of a shape: the glow of the lit parts, or a shadow.
    void Halo(const Xform& xf, const Contour& contour, ImU32 color, float sigma) {
        if (alpha <= 0) return;
        Points points = OnScreen(xf, contour.points, true);
        Clockwise(points);
        const ImU32 peak = Tint(color);
        const float step = sigma * xf.Magnification() * .5f;
        const auto at = [&](int i, float coverage) {
            return Ring{step * i, (peak & ~IM_COL32_A_MASK) | ImU32((peak >> IM_COL32_A_SHIFT) * coverage) << IM_COL32_A_SHIFT};
        };
        Strip(points, true, {at(0, 1.f), at(1, .62f), at(2, .32f), at(3, .13f), at(4, .05f), at(5, 0.f)});
    }

    void Fill(const Xform& xf, const Contour& contour, const Paint& paint) {
        if (alpha <= 0) return;
        if (paint.Linear()) {
            Points points = OnScreen(xf, contour.points, true);
            Clockwise(points);
            const int first = list->VtxBuffer.Size;
            list->AddConcavePolyFilled(points.data(), int(points.size()), paint.kind == Paint::Flat ? Tint(paint.first) : IM_COL32_WHITE);
            if (paint.kind != Paint::Flat) Shade(first, xf, contour, paint);
            return;
        }
        // Gradients with a middle color need vertices inside: a mesh of rings around the middle of the (convex) shape.
        constexpr int rings = 6;
        const Points outline = Dense({contour.points, true}, 8.f);
        ImVec2 lo = outline[0], hi = lo;
        for (const ImVec2 p : outline) lo = ImMin(lo, p), hi = ImMax(hi, p);
        const ImVec2 center = (lo + hi) * .5f, size = hi - lo, uv = ImGui::GetFontTexUvWhitePixel();
        const int count = int(outline.size());
        list->PrimReserve(count * 3 + (rings - 1) * count * 6, 1 + rings * count);
        const u32 base = list->_VtxCurrentIdx;
        list->PrimWriteVtx(xf(center), uv, Tint(paint.At((center - lo) / size)));
        for (int ring = 1; ring <= rings; ++ring)
            for (const ImVec2 p : outline) {
                const ImVec2 at = center + (p - center) * (float(ring) / rings);
                list->PrimWriteVtx(xf(at), uv, Tint(paint.At((at - lo) / size)));
            }
        for (int i = 0; i < count; ++i) {
            const int next = (i + 1) % count;
            list->PrimWriteIdx(base);
            list->PrimWriteIdx(base + 1 + i);
            list->PrimWriteIdx(base + 1 + next);
            for (int ring = 1; ring < rings; ++ring) {
                const u32 inner = base + 1 + (ring - 1) * count, outer = inner + count;
                for (const u32 index : {inner + i, outer + i, outer + next, inner + i, outer + next, inner + next})
                    list->PrimWriteIdx(index);
            }
        }
    }

    void Stroke(const Xform& xf, const Contour& contour, const Paint& paint, float width, bool round = false) {
        if (alpha <= 0) return;
        const Points points = OnScreen(xf, paint.kind == Paint::Flat ? contour.points : Dense(contour, 8.f), contour.closed);
        if (points.size() < 2) return;
        const float half = width * xf.Magnification() * .5f, solid = std::max(half - .5f, 0.f);
        const int first = list->VtxBuffer.Size;
        const ImU32 color = paint.kind == Paint::Flat ? Tint(paint.first) : IM_COL32_WHITE, clear = color & ~IM_COL32_A_MASK;
        // A pixel of anti-aliasing on each side.
        Strip(points, contour.closed, {{-half - .5f, clear}, {-solid, color}, {solid, color}, {half + .5f, clear}});
        if (round && !contour.closed)
            for (const ImVec2 end : {points.front(), points.back()}) list->AddCircleFilled(end, half, color);
        if (paint.kind != Paint::Flat) Shade(first, xf, contour, paint);
    }
    void Strokes(const Xform& xf, std::string_view data, ImU32 color, float width) {
        for (const Contour& contour : Path(data)) Stroke(xf, contour, color, width, true);
    }

    void Rect(float x, float y, float w, float h, const Paint& paint, float r = 0) { Fill(root, Box(x, y, w, h, r), paint); }
    // Vertical bands of a multi-stop gradient, sharp at the stops: {position 0..1, color}; `r` rounds the outer corners.
    void Bands(float x, float y, float w, float h, std::initializer_list<std::pair<float, ImU32>> stops, float r = 0) {
        for (auto it = stops.begin(); it + 1 < stops.end(); ++it) {
            const float top = y + h * it->first, bottom = y + h * (it + 1)->first;
            const bool first_band = it == stops.begin(), last_band = it + 2 == stops.end();
            if (!r) {
                list->AddRectFilledMultiColor(root({x, top}), root({x + w, bottom}), Tint(it->second), Tint(it->second),
                                              Tint((it + 1)->second), Tint((it + 1)->second));
                continue;
            }
            const ImDrawFlags corners = (first_band ? ImDrawFlags_RoundCornersTop : 0) | (last_band ? ImDrawFlags_RoundCornersBottom : 0);
            const int first = list->VtxBuffer.Size;
            // A band reaches under the next one, so no seam shows between their anti-aliased edges.
            list->AddRectFilled(root({x, top}), root({x + w, last_band ? bottom : bottom + 1.5f}), IM_COL32_WHITE, r * root.a,
                                corners ? corners : ImDrawFlags_RoundCornersNone);
            Shade(first, root, Box(x, top, w, bottom - top), Paint{Paint::Down, it->second, (it + 1)->second});
        }
    }

    float Width(float size, const char* text, ImFont* font) const {
        return font->CalcTextSizeA(size * root.a, FLT_MAX, 0.f, text).x / root.a;
    }
    // Text on its baseline, like the design's.
    void Text(float x, float y, float size, ImU32 color, const char* text, Anchor anchor = Left, bool semibold = false, ImU32 shadow = 0,
              float fit = 0) {
        ImFont* font = semibold ? semibold_font : bold_font;
        if (fit) size *= std::min(1.f, fit / Width(size, text, font));  // no wider than `fit`
        const float px = size * root.a;
        ImVec2 pos = root({x, y});
        pos.x -= font->CalcTextSizeA(px, FLT_MAX, 0.f, text).x * int(anchor) * .5f;
        pos.y -= font->GetFontBaked(px)->Ascent;
        if (shadow) list->AddText(font, px, pos + ImVec2{1.5f, 1.5f} * root.a, Tint(shadow), text);
        list->AddText(font, px, pos, Tint(color), text);
    }
};

// ---- Glyphs: every button, key and mouse icon, centered on (cx, cy) ----

struct Colors { Paint face; ImU32 ring, ink; };
Colors ColorsOf(bool on) {
    return on ? Colors{Rgb(0xffffff), Rgb(0xffffff), Rgb(0x96070b)} : Colors{orb, Rgb(0xd9d9d9), Rgb(0xffffff)};
}

constexpr std::string_view dpad_key = "M-13 -44Q-13 -48 -9 -48H9Q13 -48 13 -44V-24L0 -11L-13 -24Z";
constexpr std::string_view arrow_names[]{"up", "right", "down", "left"};  // every 90 degrees

void Label(Canvas& canvas, float cx, float cy, const char* text, float size, ImU32 ink) {
    canvas.Text(cx, cy + size * .36f, size, ink, text, Middle);
}

// `letter`: the name a face button has on another gamepad, in place of its symbol.
// kind: a face button, L1/R1/L2/R2, "R3", "sticks", a d-pad direction or "sides" (left and right).
void PadGlyph(Canvas& canvas, std::string_view kind, float cx, float cy, bool on, float h = 24, const char* letter = nullptr) {
    const Colors colors = ColorsOf(on);
    const float r = h / 2 - 1.1f;
    const Xform xf = canvas.root.At(cx, cy);
    const auto body = [&](const Contour& shape) {
        canvas.Fill(xf, shape, colors.face);
        canvas.Stroke(xf, shape, colors.ring, 2.2f);
    };
    const std::string name(kind);
    if (kind == "sticks") {
        for (const float side : {-1.f, 1.f}) {
            body(Circle(side * (r + 3), 0, r));
            Label(canvas, cx + side * (r + 3), cy, side < 0 ? "L" : "R", h * .52f, colors.ink);
        }
    } else if (kind == "R3" || kind == "L3") {
        body(Circle(0, 0, r));
        Label(canvas, cx, cy, name.c_str(), h * .5f, colors.ink);
    } else if (kind == "square" || kind == "cross" || kind == "circle" || kind == "triangle") {
        const float k = r * .46f;
        body(Circle(0, 0, r));
        if (letter) Label(canvas, cx, cy, letter, h * .68f, colors.ink);
        else if (kind == "circle") canvas.Stroke(xf, Circle(0, 0, k * 1.1f), colors.ink, 2.5f);
        else if (kind == "square") canvas.Stroke(xf, Box(-k, -k, 2 * k, 2 * k), colors.ink, 2.5f);
        else if (kind == "cross") canvas.Strokes(xf, std::format("M{0} {0}L{1} {1}M{1} {0}L{0} {1}", -k, k), colors.ink, 2.5f);
        else canvas.Strokes(xf, std::format("M0 {}L{} {}H{}Z", -k * 1.25f, k * 1.15f, k * .75f, -k * 1.15f), colors.ink, 2.5f);
    } else if (kind.size() == 2 && (kind[0] == 'L' || kind[0] == 'R')) {
        const float w = h * 1.6f, tall = h * (kind[1] == '1' ? .82f : 1.f) - 2.2f, x = -w / 2, y = -tall / 2;
        if (kind[1] == '1') {
            body(Shape(std::format("M{} {}V{}Q{} {} {} {}H{}Q{} {} {} {}V{}Z", x, y + tall, y + tall * .42f, x, y, x + w * .25f, y,
                                   x + w * .75f, x + w, y, x + w, y + tall * .42f, y + tall)));
        } else {
            const float a = kind[0] == 'L' ? .38f : .14f, b = kind[0] == 'L' ? .14f : .38f;
            body(Shape(std::format("M{} {}L{} {}Q{} {} {} {}H{}Q{} {} {} {}L{} {}Z", x, y + tall, x + w * .06f, y + tall * a, x + w * .1f, y,
                                   x + w * .32f, y, x + w * .68f, x + w * .9f, y, x + w * .94f, y + tall * b, x + w, y + tall)));
        }
        Label(canvas, cx, cy + .5f, name.c_str(), h * .52f, colors.ink);
    } else {
        const Contour key = Shape(dpad_key);
        const Xform pad = xf.Scale(h / 101, h / 101);
        for (int i = 0; i < 4; ++i) {
            const bool down = arrow_names[i] == kind || (kind == "sides" && (i == 1 || i == 3));
            const Xform turned = pad.Turn(90.f * i);
            canvas.Fill(turned, key, down ? (on ? Paint{Rgb(0xffffff)} : red) : Paint{Rgb(0x000000, .45f)});
            canvas.Stroke(turned, key, on ? Rgb(0xffffff) : Rgb(0xe6e6e6), 7);
        }
    }
}

void Arrow(Canvas& canvas, float cx, float cy, float s, ImU32 ink, std::string_view direction) {
    const auto turn = std::ranges::find(arrow_names, direction) - std::begin(arrow_names);
    canvas.Strokes(canvas.root.At(cx, cy).Turn(90.f * turn),
                   std::format("M0 {0}V{1}M{2} {3}L0 {1}L{4} {3}", s, -s, -s * .8f, -s * .2f, s * .8f), ink, 2.4f);
}
bool IsArrow(std::string_view token) { return std::ranges::contains(arrow_names, token); }

// The tokens whose cap does not read as the token in capitals.
constexpr std::pair<std::string_view, const char*> key_names[]{
    {"lshift", "SHFT"}, {"rshift", "R SHFT"}, {"lctrl", "CTRL"}, {"rctrl", "R CTRL"}, {"lalt", "ALT"}, {"ralt", "R ALT"},
    {"backspace", "BKSP"}, {"capslock", "CAPS"}, {"escape", "ESC"}, {"delete", "DEL"}, {"insert", "INS"}, {"pgdown", "PGDN"},
    {"lmeta", "WIN"}, {"rmeta", "R WIN"}, {"kp0", "NUM0"}, {"kp1", "NUM1"}, {"kp2", "NUM2"}, {"kp3", "NUM3"}, {"kp4", "NUM4"},
    {"kp5", "NUM5"}, {"kp6", "NUM6"}, {"kp7", "NUM7"}, {"kp8", "NUM8"}, {"kp9", "NUM9"}, {"grave", "`"}, {"minus", "-"},
    {"equals", "="}, {"lbracket", "["}, {"rbracket", "]"}, {"semicolon", ";"}, {"apostrophe", "'"}, {"comma", ","}, {"period", "."},
    {"slash", "/"}, {"backslash", "\\"}};

}  // namespace
ImFont* BoldFont() {
    LoadFonts();
    return bold_font;
}

std::string CapText(std::string_view token) {
    for (const auto& [name, text] : key_names)
        if (name == token) return text;
    std::string upper(token);
    for (char& c : upper) c = char(std::toupper(static_cast<unsigned char>(c)));
    return upper;
}
namespace {
// The token of the key that types this character.
std::string TokenOf(char character) {
    for (const auto& [name, text] : key_names)
        if (text[0] == character && !text[1]) return std::string(name);
    return std::string(1, char(std::tolower(static_cast<unsigned char>(character))));
}

// Three widths only: a square, a word, and the long keys.
float KeyWidth(std::string_view token, float h = 24) {
    if (IsArrow(token) || CapText(token).size() == 1) return h;
    constexpr std::string_view longer[]{"space", "lshift", "rshift", "enter", "backspace"};
    return h * (std::ranges::contains(longer, token) ? 3.f : 2.1f);
}

void KeyCap(Canvas& canvas, std::string_view token, float cx, float cy, bool on, float h = 24) {
    const Colors colors = ColorsOf(on);
    const float w = KeyWidth(token, h), x = cx - w / 2, y = cy - h / 2;
    canvas.Rect(x, y + 2, w, h - 2, on ? Rgb(0x9c9c9c) : Rgb(0x000000), 5);
    const Contour face = Box(x + .9f, y + .9f, w - 1.8f, h - 3.6f, 5);
    canvas.Fill(canvas.root, face, colors.face);
    canvas.Stroke(canvas.root, face, colors.ring, 1.8f);
    if (IsArrow(token)) return Arrow(canvas, cx, cy - 1, h * .25f, colors.ink, token);
    const std::string text = CapText(token);
    Label(canvas, cx, cy - 1, text.c_str(), h * (text.size() > 1 ? .6f : .68f), colors.ink);
}

// A small mouse with the bound button lit: 1 left, 2 right, 3 wheel, 4 side back, 5 side forward.
void MouseGlyph(Canvas& canvas, int button, float cx, float cy, bool on, float h = 24) {
    const bool side = button >= 4;  // two bars on its left, forward over back
    if (side) cx += h * .11f;
    const float w = h * .76f, x = cx - w / 2, y = cy - h / 2 + 1, tall = h - 2, r = w / 2, split = y + tall * .46f;
    const Paint body = on ? Paint{Rgb(0x2a0103)} : orb;
    const ImU32 white = Rgb(0xffffff);
    const Contour shell = Box(x, y, w, tall, r);
    canvas.Fill(canvas.root, shell, body);
    // The lit button is the whole quarter of the mouse: no wheel over it, which would hide which side it is.
    if (button == 1) canvas.Fill(canvas.root, Shape(std::format("M{0} {1}V{2}C{0} {3} {4} {5} {6} {5}V{1}Z", x, split, y + r, y + r * .45f, x + r * .45f, y, cx)), white);
    if (button == 2) canvas.Fill(canvas.root, Shape(std::format("M{0} {1}C{2} {1} {3} {4} {3} {5}V{6}H{0}Z", cx, y, x + w - r * .45f, x + w, y + r * .45f, y + r, split)), white);
    canvas.Strokes(canvas.root, std::format("M{} {}H{}M{} {}V{}", x, split, x + w, cx, y, split), white, 1.5f);
    canvas.Stroke(canvas.root, shell, white, 1.8f);
    if (button == 3) canvas.Rect(cx - 2.5f, y + 2.5f, 5, 8, white, 2);
    for (int i = 5; side && i >= 4; --i) {
        const float bw = h * .14f, bh = h * .27f, middle = y + tall / 2;
        canvas.Rect(x - 2.4f - bw, i == 5 ? middle - bh - .7f : middle + .7f, bw, bh, i == button ? Paint{white} : Paint{Rgb(0xffffff, .38f)}, 1.2f);
    }
}

// ---- The rows ----

struct Phrase {
    std::string_view english;
    const char* text[14];
};
constexpr Phrase phrases[]{
#include "patches/deadnation_translations.inc"
};
int language;  // the game's, in its own order; past the last one: English
const char* Tr(std::string_view english, int lang = language) {
    const auto it = std::ranges::find(phrases, english, &Phrase::english);
    if (it == std::end(phrases)) return english.data();
    return unsigned(lang) < std::size(it->text) && it->text[lang] ? it->text[lang] : it->english.data();
}
std::string Numbered(std::string_view english, int number) {
    std::string text = Tr(english);
    if (const size_t at = text.find('#'); at != std::string::npos) text.replace(at, 1, std::to_string(number));
    return text;
}
// Capitals for the Latin and Cyrillic letters of the game's languages.
std::string Upper(std::string_view text) {
    std::string upper;
    for (const char *at = text.data(), *end = at + text.size(); at < end;) {
        unsigned c = 0;
        at += ImTextCharFromUtf8(&c, at, end);
        if ((c >= 'a' && c <= 'z') || (c >= 0xe0 && c <= 0xfe && c != 0xf7) || (c >= 0x430 && c <= 0x44f)) c -= 32;
        else if (c >= 0x450 && c <= 0x45f) c -= 80;
        else if (c >= 0x100 && c <= 0x17e && (c & 1) == ((c >= 0x139 && c <= 0x148) || c >= 0x179 ? 0u : 1u)) --c;
        char utf8[5];
        upper.append(utf8, ImTextCharToUtf8(utf8, c));
    }
    return upper;
}

// The actions in the order of Input::DeadNation::actions from FirstButton on, after the sticks' row.
constexpr std::string_view rows[]{
    "Moving / aiming", "Fire weapon", "Reload", "Throw item", "Rush", "Close combat", "Previous weapon", "Next weapon",
    "Previous item", "Next item", "Quick Select #", "Quick Select #", "Quick Select #", "Quick Select #"};
constexpr int row_count = int(std::size(rows));
static_assert(row_count - 1 == Input::DeadNation::Count - Input::DeadNation::FirstButton);
// What each row's button does in the game's own menus, where those follow the bindings (!fixed_menus).
constexpr std::string_view menu_uses[row_count]{
    "menu navigation", "next tab", "", "previous tab", "", "", "menu navigation", "menu navigation",
    "menu navigation", "menu navigation", "confirm", "back", "", ""};
std::string RowName(int row) { return row < 10 ? Tr(rows[row]) : Numbered(rows[row], row - 9); }
constexpr float X = 72, Y = 135, LW = 540, RH = 36, GX = X + LW - 73;  // the list in its frame, and the glyph column
constexpr float CX = 952, FY = 697.5f;                                 // the right column's middle, the footer's

struct Shown {
    std::string_view part;  // the gamepad's
    std::string keys;       // the keyboard's tokens
};
// The drawing's part for a gamepad input.
std::string_view PartOf(std::string_view token) {
    constexpr std::pair<std::string_view, std::string_view> parts[]{
        {"l1", "L1"}, {"r1", "R1"}, {"l2", "L2"}, {"r2", "R2"}, {"l3", "L3"}, {"r3", "R3"},
        {"pad_up", "up"}, {"pad_down", "down"}, {"pad_left", "left"}, {"pad_right", "right"}};
    for (const auto& [name, part] : parts)
        if (name == token) return part;
    return token;
}

bool HasToken(std::string_view tokens, std::string_view token) {
    while (!tokens.empty()) {
        const size_t space = tokens.find(' ');
        if (tokens.substr(0, space) == token) return true;
        tokens.remove_prefix(space == std::string_view::npos ? tokens.size() : space + 1);
    }
    return false;
}

}  // namespace
int MouseButton(std::string_view token) {
    constexpr std::string_view names[]{"leftbutton", "rightbutton", "middlebutton", "sidebuttonback", "sidebuttonforward"};
    const int at = int(std::ranges::find(names, token) - std::begin(names));
    return at == int(std::size(names)) ? 0 : at + 1;
}
namespace {

// What a row shows for the keyboard: its key or mouse button, or for movement its keys and the mouse.
void Bound(Canvas& canvas, std::string_view keys, float cx, float cy, bool on) {
    if (const int button = MouseButton(keys)) return MouseGlyph(canvas, button, cx, cy, on);
    if (keys.find(' ') == std::string_view::npos) return KeyCap(canvas, keys, cx, cy, on);
    std::string four;
    for (int i = 0; i < 4; ++i) {
        const size_t space = keys.find(' ');
        if (const std::string cap = CapText(keys.substr(0, space)); cap.size() == 1) four += cap;
        keys.remove_prefix(space + 1);
    }
    const std::string_view label = four.size() == 4 ? std::string_view(four) : "KEYS";
    KeyCap(canvas, label, cx - 12, cy, on);
    MouseGlyph(canvas, 0, cx - 12 + KeyWidth(label) / 2 + 16, cy, on);
}

// ---- The drawings: a part lights up with the row bound to it ----

struct Lights {
    const float* rows_lit;  // how far each row is highlighted
    const Shown* shown;
    float Pad(std::string_view part) const {
        float lit = 0;
        for (int i = 0; i < row_count; ++i) {
            const std::string_view own = shown[i].part;
            if (own == part || (part == "R3stick" && (own == "sticks" || own == "R3")) || (part == "sticks" && own == "L3"))
                lit = std::max(lit, rows_lit[i]);
        }
        return lit;
    }
    float Key(std::string_view token) const {
        float lit = 0;
        for (int i = 0; i < row_count; ++i)
            if (HasToken(shown[i].keys, token)) lit = std::max(lit, rows_lit[i]);
        return lit;
    }
};

void Glow(Canvas& canvas, const Xform& xf, const Contour& shape) { canvas.Halo(xf, shape, Rgb(0xff4a40, .55f), 6); }

// A part of the drawing: its outline, then the same shape in red as far as it is lit, each with its symbol on top.
template <typename Detail>
void Part(Canvas& canvas, const Xform& xf, const Contour& shape, float lit, const Detail& detail) {
    canvas.Fill(xf, shape, Rgb(0x000000, .34f));
    canvas.Stroke(xf, shape, Rgb(0xe6e6e6), 3.4f);
    detail();
    if (lit <= 0) return;
    canvas.alpha = lit;
    Glow(canvas, xf, shape);
    canvas.Fill(xf, shape, red);
    canvas.Stroke(xf, shape, Rgb(0xffffff), 3.4f);
    detail();
    canvas.alpha = 1;
}

// A line drawing of the pad, in a 600 x 420 box.
void Controller(Canvas& canvas, const Lights& lights) {
    const Xform box = canvas.root.At(CX - 300 * .66f, 370 - 206 * .66f).Scale(.66f, .66f);
    const ImU32 ink = Rgb(0xe6e6e6), white = Rgb(0xffffff);
    const auto none = [] {};
    for (const bool right : {false, true}) {
        const float x = 300 + (right ? 166.f : -166.f);
        const Xform side = box.At(x, 0).Scale(right ? -1.f : 1.f, 1);  // drawn as the left one, mirrored for the right
        Part(canvas, side, Shape("M-36 52V34Q-36 8 -6 8H10Q34 8 36 30L38 52Z"), lights.Pad(right ? "R2" : "L2"), none);
        Part(canvas, side.At(4, 9).At(0, 90).Turn(-9).At(0, -90), Shape("M-48 92Q-46 68 -14 66H16Q46 68 52 82L53 90Q4 82 -48 92Z"),
             lights.Pad(right ? "R1" : "L1"), none);
        const ImVec2 label = canvas.root.Inverse()(box({x, 41}));
        canvas.Text(label.x, label.y, 22 * .66f, ink, right ? "R2" : "L2", Middle);
    }
    const Contour shell = Shape("M172 98C222 90 378 90 428 98C478 98 508 112 524 140C556 196 578 276 578 334C578 382 560 404 534 404"
                                "C506 404 488 380 468 344C452 316 434 302 404 302H196C166 302 148 316 132 344C112 380 94 404 66 404"
                                "C40 404 22 382 22 334C22 276 44 196 76 140C92 112 122 98 172 98Z");
    canvas.Fill(box, shell, glass);
    canvas.Stroke(box, shell, white, 4.6f);
    canvas.Stroke(box, Shape("M210 98L218 180Q220 196 236 196H364Q380 196 382 180L390 98"), ink, 3.2f, true);
    for (const auto& [x, turn] : {std::pair{187.f, -12.f}, {413.f, 12.f}})
        canvas.Stroke(box.At(x, 124).Turn(turn), Box(-5, -12, 10, 24, 5), ink, 3.2f);
    canvas.Stroke(box, Circle(300, 240, 12), ink, 3.2f);
    for (int i = 0; i < 4; ++i)
        Part(canvas, box.At(126, 178).Turn(90.f * i), Shape(dpad_key), lights.Pad(arrow_names[i]), none);
    const auto face = [&](std::string_view name, float dx, float dy, std::string_view symbol) {
        const Xform at = box.At(474 + dx, 178 + dy);
        Part(canvas, at, Circle(0, 0, 17), lights.Pad(name), [&] {
            if (name == "circle") canvas.Stroke(at, Circle(0, 0, 7.5f), white, 3.2f);
            else canvas.Strokes(at, symbol, white, 3.2f);
        });
    };
    face("triangle", 0, -36, "M0 -8.5L8 5.5H-8Z");
    face("circle", 36, 0, "");
    face("cross", 0, 36, "M-6 -6L6 6M6 -6L-6 6");
    face("square", -36, 0, "M-6.5 -6.5H6.5V6.5H-6.5Z");
    for (const float x : {220.f, 380.f})
        Part(canvas, box, Circle(x, 250, 36), lights.Pad(x > 300 ? "R3stick" : "sticks"), [&] {
            const float alpha = canvas.alpha;
            canvas.alpha = alpha * .7f;
            canvas.Stroke(box, Circle(x, 250, 24), ink, 3.2f);
            canvas.alpha = alpha;
        });
}

// A full-size board, 22.5 x 6.25 key units.
constexpr float U = 22.8f;
void Keyboard(Canvas& canvas, const Lights& lights) {
    constexpr float cx = CX, cy = 314, w = 22.5f * U, h = 6.25f * U, x0 = cx - w / 2, y0 = cy - h / 2;
    const Contour board = Box(x0 - 11, y0 - 11, w + 22, h + 22, 12);
    canvas.Fill(canvas.root, board, glass);
    canvas.Stroke(canvas.root, board, Rgb(0xffffff), 3.4f);
    const auto key = [&](std::string_view token, const char* label, float x, float y, float kw = 1, float kh = 1) {
        const float bx = x0 + x * U + 1.5f, by = y0 + y * U + 1.5f, bw = kw * U - 3, bh = kh * U - 3;
        const Contour cap = Box(bx, by, bw, bh, 4);
        const float mx = bx + bw / 2, my = by + bh / 2;
        const auto mark = [&] {
            if (IsArrow(token)) return Arrow(canvas, mx, my, 6, Rgb(0xffffff), token);
            const bool single = std::string_view(label).size() < 2;
            canvas.Text(mx, my + (single ? 4 : 3), single ? 10.5f : 7.8f, Rgb(0xffffff), label, Middle);
        };
        canvas.Fill(canvas.root, cap, Rgb(0x000000, .38f));
        canvas.Stroke(canvas.root, cap, Rgb(0xcfcfcf), 1.3f);
        mark();
        const float lit = lights.Key(token);
        if (lit <= 0) return;
        canvas.alpha = lit;
        Glow(canvas, canvas.root, cap);
        canvas.Fill(canvas.root, cap, red);
        canvas.Stroke(canvas.root, cap, Rgb(0xffffff), 1.8f);
        mark();
        canvas.alpha = 1;
    };
    struct Cap { std::string_view token; const char* label; float width = 1; };
    const auto run = [&](float x, float y, std::initializer_list<Cap> caps) {
        for (const Cap& cap : caps) key(cap.token, cap.label, x, y, cap.width), x += cap.width;
    };
    // The keys of one unit: each one's token and label are its character.
    const auto ones = [&](float x, float y, std::string_view characters) {
        for (const char c : characters) {
            const char label[]{c, 0};
            key(TokenOf(c), label, x++, y);
        }
    };
    key("escape", "ESC", 0, 0);
    for (int i = 1; i <= 12; ++i) {
        const std::string label = std::format("F{}", i), token = std::format("f{}", i);
        key(token, label.c_str(), (i - 1) + 2 + (i - 1) / 4 * .5f, 0);
    }
    run(15.25f, 0, {{"printscreen", "PRT"}, {"scrolllock", "SCR"}, {"pausebreak", "PAU"}});
    ones(0, 1.25f, "`1234567890-=");
    key("backspace", "BKSP", 13, 1.25f, 2);
    key("tab", "TAB", 0, 2.25f, 1.5f);
    ones(1.5f, 2.25f, "QWERTYUIOP[]");
    key("backslash", "\\", 13.5f, 2.25f, 1.5f);
    key("capslock", "CAPS", 0, 3.25f, 1.75f);
    ones(1.75f, 3.25f, "ASDFGHJKL;'");
    key("enter", "ENTER", 12.75f, 3.25f, 2.25f);
    key("lshift", "SHFT", 0, 4.25f, 2.25f);
    ones(2.25f, 4.25f, "ZXCVBNM,./");
    key("rshift", "SHFT", 12.25f, 4.25f, 2.75f);
    run(0, 5.25f, {{"lctrl", "CTRL", 1.25f}, {"lmeta", "WIN", 1.25f}, {"lalt", "ALT", 1.25f}, {"space", "", 6.25f},
                   {"ralt", "ALT", 1.25f}, {"rmeta", "WIN", 1.25f}, {"menu", "FN", 1.25f}, {"rctrl", "CTRL", 1.25f}});
    run(15.25f, 1.25f, {{"insert", "INS"}, {"home", "HM"}, {"pgup", "PU"}});
    run(15.25f, 2.25f, {{"delete", "DEL"}, {"end", "END"}, {"pgdown", "PD"}});
    key("up", "", 16.25f, 4.25f);
    run(15.25f, 5.25f, {{"left", ""}, {"down", ""}, {"right", ""}});
    run(18.5f, 1.25f, {{"numlock", "NUM"}, {"kpslash", "/"}, {"kpasterisk", "*"}, {"kpminus", "-"}});
    run(18.5f, 2.25f, {{"kp7", "7"}, {"kp8", "8"}, {"kp9", "9"}});
    run(18.5f, 3.25f, {{"kp4", "4"}, {"kp5", "5"}, {"kp6", "6"}});
    run(18.5f, 4.25f, {{"kp1", "1"}, {"kp2", "2"}, {"kp3", "3"}});
    run(18.5f, 5.25f, {{"kp0", "0", 2}, {"kpperiod", "."}});
    key("kpplus", "+", 21.5f, 2.25f, 1, 2);
    key("kpenter", "ENT", 21.5f, 4.25f, 1, 2);
}

// The mouse under the board, same line style; each button lights on its own.
void Mouse(Canvas& canvas, const Lights& lights) {
    const Xform at = canvas.root.At(CX, 459);
    const ImU32 white = Rgb(0xffffff);
    const Contour shell = Shape("M-31 -18Q-31 -46 0 -46Q31 -46 31 -18V14Q31 48 0 48Q-31 48 -31 14Z");
    canvas.Fill(at, shell, glass);
    canvas.Stroke(at, shell, white, 3);
    const float moving = lights.Key("mouse");
    if (moving > 0) {
        canvas.alpha = moving;
        Glow(canvas, at, shell);
        canvas.Fill(at, shell, red);
        canvas.Stroke(at, shell, white, 3);
        canvas.alpha = 1;
    }
    constexpr std::string_view buttons[]{"leftbutton", "rightbutton", "middlebutton", "sidebuttonforward", "sidebuttonback"};
    const Contour parts[]{Shape("M-31 -8V-18Q-31 -46 0 -46V-8Z"), Shape("M0 -46Q31 -46 31 -18V-8H0Z"), Box(-5, -36, 10, 22, 5),
                          Box(-38, -9, 11, 17, 3), Box(-38, 13, 11, 17, 3)};
    for (int i = 0; i < 5; ++i) {
        canvas.Fill(at, parts[i], i < 2 ? Rgb(0x000000, .34f * (1 - moving)) : Rgb(0x111111));
        canvas.Stroke(at, parts[i], white, 3);
        const float lit = lights.Key(buttons[i]);
        if (lit <= 0) continue;
        canvas.alpha = lit;
        Glow(canvas, at, parts[i]);
        canvas.Fill(at, parts[i], red);
        canvas.Stroke(at, parts[i], white, 3);
        canvas.alpha = 1;
    }
}

// ---- The background: graphite, a faint grid and slowly drifting blood cells ----

struct Cell { float x, y, radius, angle, opacity, seconds, delay; };
constexpr Cell cells[]{
    {579,403,19,-4,0.35f,8.5f,1.6f}, {655,454,17,-49,0.26f,5.5f,4.5f}, {888,30,20,56,0.41f,8.7f,1.4f}, {19,380,8,-37,0.24f,5.2f,2.4f},
    {564,607,14,17,0.34f,9,4.1f}, {356,718,20,41,0.43f,6.9f,1.6f}, {370,51,17,-12,0.49f,7.3f,7}, {1085,0,10,49,0.33f,10.9f,4.3f},
    {93,453,17,-28,0.18f,7,6.7f}, {970,85,10,-48,0.16f,9.8f,1.7f}, {716,322,9,28,0.19f,8.9f,1}, {539,153,11,57,0.47f,6.8f,6},
    {270,284,18,17,0.18f,10.9f,2.3f}, {331,556,11,-24,0.17f,5.5f,3.2f}, {311,433,12,-6,0.53f,7.9f,4.5f}, {1109,132,9,49,0.48f,6.5f,1.2f},
    {946,677,10,54,0.5f,8.6f,3.6f}, {133,28,20,-31,0.43f,6.5f,5.4f}, {763,211,9,26,0.17f,6.4f,3.6f}, {1091,442,11,50,0.22f,5.1f,1.4f},
    {571,44,9,-16,0.37f,5.8f,2.1f}, {1140,706,16,23,0.38f,5.8f,0.2f}, {23,655,16,56,0.15f,8.8f,4.3f}, {935,230,20,-51,0.36f,9.4f,8.5f},
    {943,507,17,50,0.28f,9.1f,8.2f}, {1115,300,17,44,0.37f,8.7f,3.3f}, {746,438,8,17,0.55f,10.3f,7.5f}, {497,529,15,-7,0.48f,5.5f,4.1f},
    {38,433,13,-32,0.43f,8,4.9f}, {1178,184,7,-24,0.42f,6.2f,1.1f}, {1159,475,13,47,0.27f,9,1.8f}, {552,580,19,46,0.3f,8.5f,2.7f},
    {174,357,18,42,0.43f,10.7f,3}, {216,324,11,-34,0.31f,8.8f,4.3f}, {404,604,20,-6,0.17f,5.2f,4.5f}, {53,510,14,-23,0.46f,5.1f,0.7f},
    {582,18,18,-32,0.2f,5.3f,3.3f}, {571,454,16,37,0.53f,9.1f,1.8f}, {608,129,7,-3,0.43f,6.1f,1.7f}, {443,502,14,14,0.45f,7.4f,5.8f},
};

void Background(Canvas& canvas, double time) {
    // A radial gradient centered at (70%, 50%), as a mesh.
    constexpr int columns = 32, lines = 18;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    ImDrawList* list = canvas.list;
    list->PrimReserve(columns * lines * 6, (columns + 1) * (lines + 1));
    const u32 base = list->_VtxCurrentIdx;
    const Paint fade{Paint::Down, Rgb(0x24201f), Rgb(0x0b0a0a)};
    for (int y = 0; y <= lines; ++y)
        for (int x = 0; x <= columns; ++x) {
            const float u = float(x) / columns, v = float(y) / lines;
            const float t = std::hypot(u - .7f, v - .5f) / .8f;
            list->PrimWriteVtx(canvas.root({u * 1280, v * 720}), uv, fade.At({0, t}));
        }
    for (int y = 0; y < lines; ++y)
        for (int x = 0; x < columns; ++x) {
            const u32 a = base + y * (columns + 1) + x, b = a + columns + 1;
            for (const u32 index : {a, a + 1, b + 1, a, b + 1, b}) list->PrimWriteIdx(index);
        }
    for (int x = 0; x < 1280; x += 64) canvas.Rect(x - .5f, 0, 1, 720, Rgb(0xffffff, .03f));
    for (int y = 0; y < 720; y += 64) canvas.Rect(0, y - .5f, 1280, 1, Rgb(0xffffff, .03f));
    for (const Cell& cell : cells) {
        const double cycle = (time + cell.delay) / cell.seconds, whole = std::floor(cycle);
        float t = float(cycle - whole);
        if (int(whole) & 1) t = 1 - t;  // there and back
        t = t * t * (3 - 2 * t);
        const Xform xf = canvas.root.At(cell.x, cell.y).Turn(cell.angle).At(-10 + 20 * t, -8 + 20 * t).Turn(-14 + 30 * t);
        const float r = cell.radius;
        canvas.alpha = cell.opacity;
        canvas.Fill(xf, Ellipse(0, 0, r, r * .62f), Rgb(0xb50d12));
        canvas.alpha = 1;
        canvas.Fill(xf, Ellipse(0, 0, r * .45f, r * .24f), Rgb(0x000000, .45f));
    }
}

// ---- The screen ----

class Screen final : public ImGui::Layer {
public:
    void Open(int which, int game_language) {
        if (shown.exchange(true)) return;
        player = which;
        opening_language = game_language;
        ImGui::Core::AcquireGamepadInputCapture();  // the game does not see the pad while this is up
        restart = true;
        AddLayer(this);
    }
    void Draw() override;

private:
    std::atomic<bool> shown{}, restart{};
    int player{}, opening_language{};  // set before publishing the layer
    // Only the drawing thread from here on.
    bool armed{}, closing{};
    int selected{}, capture{-1};  // capture: which of the row's inputs is being asked for (movement has four), -1: none
    SDL_JoystickID device{};      // the gamepad on show; 0: player 1's keyboard and mouse, or player 2 without one
    float lit[row_count]{};
};
Screen screen;

bool Pressed(std::initializer_list<ImGuiKey> keys, bool repeat = false) {
    return std::ranges::any_of(keys, [repeat](ImGuiKey key) { return ImGui::IsKeyPressed(key, repeat); });
}

void Screen::Draw() {
    using namespace ImGui;
    namespace Dn = Input::DeadNation;
    auto& controllers = *Common::Singleton<Input::GameControllers>::Instance();
    LoadFonts();
    const auto own = [&] {
        SDL_Gamepad* pad = controllers[player]->m_sdl_gamepad;
        return pad ? SDL_GetGamepadID(pad) : 0;
    };
    std::vector<std::pair<SDL_JoystickID, std::string>> pads;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; i < count; ++i) {
        if (ids[i] == Fastnation::LiveInput::Gamepad()) continue;
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        pads.emplace_back(ids[i], Upper(name ? name : "gamepad"));
    }
    SDL_free(ids);
    if (restart.exchange(false)) {
        armed = closing = false;
        selected = 0, capture = -1;
        language = opening_language;
        std::ranges::fill(lit, 0.f);
        // The player's own gamepad, or the keyboard without one (player 1: or when the last input was the keyboard's).
        device = !player && !ImGui::Core::GamepadPrompts() ? 0 : own();
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);  // either gamepad moves this screen
    }
    std::vector<SDL_JoystickID> devices;
    if (!player) devices.push_back(0);
    for (const auto& pad : pads) devices.push_back(pad.first);
    if (device && !std::ranges::contains(devices, device)) device = own();

    const auto keyboard = [&] { return !player && !device; };
    const auto gamepad = [&] { return device && device == own() ? controllers[player]->m_sdl_gamepad : nullptr; };
    const auto held = [&] {
        if (!Dn::HeldInput(nullptr).empty()) return true;
        for (int i = 0; i < 2; ++i)
            if (SDL_Gamepad* pad = controllers[i]->m_sdl_gamepad; pad && !Dn::HeldInput(pad).empty()) return true;
        return false;
    };
    // Showing a gamepad gives it to the player; showing the keyboard lets player 1's go.
    const auto turn = [&](int step) {
        if (devices.empty()) return;
        const int size = int(devices.size()), at = int(std::ranges::find(devices, device) - devices.begin());
        device = devices[at == size ? (step > 0 ? 0 : size - 1) : (at + step + size) % size];
        const bool was = controllers.keyboard_player1;
        controllers.SetPlayerGamepad(player, device);
        Input::ReleaseAllInputs();
        if (controllers.keyboard_player1 != was) Dn::Save();
    };
    const auto reassign = [&] {
        if (keyboard() || (selected && gamepad())) capture = 0, armed = false;  // the sticks stay where they are
    };

    // The press that opened the screen, or that was just bound, must not answer it: input counts once nothing is held.
    if (!armed) {
        armed = !held();
    } else if (capture >= 0) {
        SDL_Gamepad* const pad = gamepad();
        const std::string token = keyboard() || pad ? Dn::HeldInput(pad) : "escape";
        if (token == "escape" || token == "options" || IsKeyDown(ImGuiKey_Escape)) {
            capture = -1, armed = false;
        } else if (!token.empty()) {
            Dn::Assign(player, keyboard(), selected ? selected + Dn::FirstButton - 1 : capture, token);
            Dn::Save();
            capture = selected || capture == 3 ? -1 : capture + 1;
            armed = false;
        }
    } else if (!closing) {
        const int step = Pressed({ImGuiKey_DownArrow, ImGuiKey_S, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown}, true) -
                         Pressed({ImGuiKey_UpArrow, ImGuiKey_W, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp}, true);
        selected = (selected + step + row_count) % row_count;
        if (const int side = Pressed({ImGuiKey_RightArrow, ImGuiKey_D, ImGuiKey_GamepadDpadRight}) -
                             Pressed({ImGuiKey_LeftArrow, ImGuiKey_A, ImGuiKey_GamepadDpadLeft}))
            turn(side);
        if (Pressed({ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown})) reassign();
        if (Pressed({ImGuiKey_Delete, ImGuiKey_GamepadFaceUp})) Dn::Reset(player, keyboard()), Dn::Save();
        if (Pressed({ImGuiKey_Escape, ImGuiKey_GamepadFaceRight})) closing = true;
    }

    const Dn::Bindings& bound = Dn::Current();
    std::array<Shown, row_count> view;
    view[0] = {"sticks", std::format("{} {} {} {} mouse", bound.keys[0], bound.keys[1], bound.keys[2], bound.keys[3])};
    for (int i = 1; i < row_count; ++i) {
        const int action = i + Dn::FirstButton - 1;
        view[i] = {PartOf(bound.pads[player][action]), bound.keys[action]};
    }

    const ImGuiIO& io = GetIO();
    const float scale = std::min(io.DisplaySize.x / 1280.f, io.DisplaySize.y / 720.f);
    const ImVec2 origin = (io.DisplaySize - ImVec2{1280, 720} * scale) * .5f;
    SetNextWindowPos({0, 0});
    SetNextWindowSize(io.DisplaySize);
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    Begin("##DeadNationControls", nullptr,
          ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
              ImGuiWindowFlags_NoNav);
    Canvas canvas{GetWindowDrawList(), {scale, 0, 0, scale, origin.x, origin.y}};
    const ImVec2 mouse = canvas.root.Inverse()(io.MousePos);
    const auto over = [&](float x, float y, float w, float h) {
        return mouse.x >= x && mouse.x < x + w && mouse.y >= y && mouse.y < y + h;
    };
    const bool pointing = armed && !closing && capture < 0;
    const bool clicked = pointing && IsMouseClicked(ImGuiMouseButton_Left);
    const float pulse = capture >= 0 ? .65f + .35f * float(std::sin(GetTime() * 7)) : 1.f;  // while an input is awaited

    Background(canvas, GetTime());
    canvas.Text(X - 10, 97, 47, Rgb(0xffffff), Tr("CONTROLLER CONFIGURATION"), Left, false, Rgb(0x000000), 600);

    // The white frame around the list only, over the same translucent black as the device selector.
    const float height = row_count * RH;
    canvas.Rect(X - 5, Y - 5, LW + 10, height + 10, Rgb(0x000000, .55f));
    canvas.Stroke(canvas.root, Box(X - 8.5f, Y - 8.5f, LW + 17, height + 17), silver, 7);
    for (int i = 0; i < row_count; ++i) {
        const float y = Y + i * RH, cy = y + RH / 2;
        if (pointing && (io.MouseDelta.x || io.MouseDelta.y || clicked) && over(X, y, LW, RH)) {
            selected = i;
            if (clicked) reassign();
        }
        const float fade = io.DeltaTime / .14f;
        lit[i] += std::clamp(float(i == selected) - lit[i], -fade, fade);
        if (lit[i] > 0) {
            canvas.alpha = lit[i];
            canvas.Bands(X, y + 1, LW, RH - 2,
                         {{0.f, Rgb(0xe8201f)}, {.5f, Rgb(0xa4070c)}, {.52f, Rgb(0x8e0308)}, {1.f, Rgb(0xc00d12)}});
            const ImVec2 a = canvas.root({X, y + RH - 3}), m = canvas.root({X + LW * .45f, y + RH - 1}), b = canvas.root({X + LW, y + RH - 1});
            const ImU32 end = canvas.Tint(Rgb(0xff5a48, 0.f)), middle = canvas.Tint(Rgb(0xffd0c4));
            canvas.list->AddRectFilledMultiColor(a, m, end, middle, middle, end);
            canvas.list->AddRectFilledMultiColor({m.x, a.y}, b, middle, end, end, middle);
            canvas.alpha = 1;
        }
        const std::string name = RowName(i);
        canvas.Text(X + 20, y + 26, 24, Rgb(0xffffff), name.c_str(), Left, false, Rgb(0x000000), 390);
        if (!Input::DeadNation::fixed_menus && !menu_uses[i].empty()) {
            const float used = canvas.Width(24, name.c_str(), bold_font) + 8;
            canvas.Text(X + 20 + used, y + 26, 18, Rgb(0xffffff), fmt::format("({})", Tr(menu_uses[i])).c_str(), Left, false,
                        Rgb(0x000000), 390 - used);
        }
        for (const bool on : {false, true}) {
            canvas.alpha = (on ? lit[i] : 1 - lit[i]) * (i == selected ? pulse : 1.f);
            if (canvas.alpha <= 0) continue;
            if (keyboard()) Bound(canvas, view[i].keys, GX, cy, on);
            else PadGlyph(canvas, view[i].part, GX, cy, on);
        }
        canvas.alpha = 1;
    }

    // The right column: the action, the device's drawing, the player and the device selector.
    canvas.Text(CX, 558, 34, Rgb(0xffffff), Upper(RowName(selected)).c_str(), Middle, false, Rgb(0x000000), 540);
    const char* hint = keyboard() ? "Assign a key for this function" : "Assign a button for this function";
    if (capture >= 0) {
        constexpr const char* directions[]{"Press the key for up", "Press the key for left", "Press the key for down",
                                           "Press the key for right"};
        hint = !keyboard() ? "Press a button (Options to cancel)" : selected ? "Press a key (Esc to cancel)" : directions[capture];
    }
    canvas.alpha = pulse;
    canvas.Text(CX, 590, 20, Rgb(0xffffff), Tr(hint), Middle, true, 0, 540);
    canvas.alpha = 1;
    const Lights lights{lit, view.data()};
    if (keyboard()) Keyboard(canvas, lights), Mouse(canvas, lights);
    else Controller(canvas, lights);

    // The player's chip, set off the background by a light edge.
    const std::string who = Numbered("PLAYER #", player + 1);
    const float chip_width = std::max(100.f, canvas.Width(20, who.c_str(), bold_font) + 28);
    const Contour chip = Box(CX - chip_width / 2, 66, chip_width, 28, 5);
    canvas.Bands(CX - chip_width / 2, 66, chip_width, 28,
                 {{0.f, Rgb(0xe8201f)}, {.5f, Rgb(0xa4070c)}, {.52f, Rgb(0x8e0308)}, {1.f, Rgb(0xc00d12)}}, 5);
    canvas.Stroke(canvas.root, chip, Rgb(0xff8a7d, .55f), 1.2f);
    canvas.Text(CX, 87, 20, Rgb(0xffffff), who.c_str(), Middle);
    const Contour selector = Box(CX - 230, 123, 460, 44, 4);
    canvas.Fill(canvas.root, selector, Rgb(0x000000, .55f));
    canvas.Stroke(canvas.root, selector, silver, 2.5f);
    for (const int tip : {-1, 1}) {
        const float x = CX + tip * 204.f;
        const Contour triangle = Shape(std::format("M{} 145L{} 134V156Z", x + tip * 8, x - tip * 7));
        canvas.Fill(canvas.root, triangle, red);
        canvas.Stroke(canvas.root, triangle, Rgb(0xffffff), 2);
        if (clicked && over(x - 24, 126, 48, 38)) turn(tip);
    }
    std::string name = Tr(keyboard() ? "KEYBOARD & MOUSE" : "NO CONTROLLER");
    for (size_t i = 0; i < pads.size(); ++i)
        if (pads[i].first == device) name = pads.size() > 1 ? std::format("{} \u00b7 {}", i + 1, pads[i].second) : pads[i].second;
    canvas.Text(CX, 153, 23, Rgb(0xffffff), name.c_str(), Middle, false, 0, 350);
    for (size_t i = 0; i < devices.size(); ++i) {
        canvas.alpha = devices[i] == device ? 1.f : .28f;
        canvas.Fill(canvas.root, Circle(CX + (i - (devices.size() - 1) * .5f) * 16, 180, 3.5f), Rgb(0xffffff));
    }
    canvas.alpha = 1;

    // The footer: the prompts from the right edge inwards, and the device's at the left.
    canvas.Rect(0, 674, 1280, 46, Rgb(0x000000, .78f));
    canvas.Bands(0, 673, 1280, 2, {{0.f, Rgb(0xffffff)}, {.55f, Rgb(0x9a9a9a)}, {1.f, Rgb(0xdddddd)}});
    constexpr struct { std::string_view button; const char* xbox; std::string_view key; const char* label; } hints[]{
        {"circle", "B", "escape", "BACK"}, {"triangle", "Y", "delete", "RESET TO DEFAULTS"}, {"cross", "A", "enter", "REASSIGN"}};
    const auto style = ImGui::Core::ControllerPrompts();
    const bool xbox = style == Fastnation::PromptStyle::Xbox ||
                      (style != Fastnation::PromptStyle::PlayStation && gamepad() && !ImGui::Core::IsPlayStationGamepad(gamepad()));
    float right = 1220;
    for (const auto& prompt : hints) {
        const float width = keyboard() ? KeyWidth(prompt.key, 26) : 26 - 2.2f;
        if (keyboard()) KeyCap(canvas, prompt.key, right - width / 2, FY, false, 26);
        else PadGlyph(canvas, prompt.button, right - width / 2, FY, false, 26, xbox ? prompt.xbox : nullptr);
        canvas.Text(right - width - 12, FY + 8, 23, Rgb(0xffffff), Tr(prompt.label), Right, true);
        right -= width + 12 + canvas.Width(23, Tr(prompt.label), semibold_font) + 44;
    }
    const float width = keyboard() ? 58.f : 96 * 28 / 101.f;
    if (keyboard()) {
        KeyCap(canvas, "left", 60 + width / 2 - 16, FY, false, 26);
        KeyCap(canvas, "right", 60 + width / 2 + 16, FY, false, 26);
    } else {
        PadGlyph(canvas, "sides", 60 + width / 2, FY, false, 28);
    }
    canvas.Text(60 + width + 12, FY + 8, 23, Rgb(0xffffff), Numbered("CHANGE PLAYER # DEVICE", player + 1).c_str(), Left, true, 0,
                right - 60 - width - 12);
    End();
    PopStyleVar(2);

    // Keep the input that closes the screen from reaching the menu behind it.
    if (closing && !IsKeyDown(ImGuiKey_Escape) && !IsKeyDown(ImGuiKey_GamepadFaceRight)) {
        ImGui_ImplSDL3_SetGamepadMode(Fastnation::LiveInput::Gamepad() ? ImGui_ImplSDL3_GamepadMode_AutoAll
                                                                        : ImGui_ImplSDL3_GamepadMode_AutoFirst);
        ImGui::Core::ReleaseGamepadInputCapture();
        if (!player) ImGui::Core::SetPromptDevice(device);
        RemoveLayer(this);
        shown = false;
    }
}
// The trophy list over the gallery menu: the controls screen's background, frame and footer around a scrolled list.
class TrophyList final : public ImGui::Layer {
public:
    void Open(int game_language) {
        if (shown.exchange(true)) return;
        opening_language = game_language;
        ImGui::Core::AcquireGamepadInputCapture();  // the game does not see the pad while this is up
        restart = true;
        AddLayer(this);
    }
    void Draw() override;

private:
    static constexpr int visible = 9;
    std::atomic<bool> shown{}, restart{};
    int opening_language{};  // set before publishing the layer
    // Only the drawing thread from here on.
    void SortBy(bool rarity);
    bool closing{}, by_rarity{};
    std::array<int, Fastnation::Trophies::Count> order;  // the trophy ids, in the order they are listed
    int selected{}, first{};  // positions in `order`: the selected trophy, and the first one listed
    std::array<std::optional<ImGui::RefCountedTexture>, Fastnation::Trophies::Count> icons;  // each decoded when first listed
};
TrophyList trophy_list;

// The game's order, or by grade from platinum down; equal grades keep the game's order.
void TrophyList::SortBy(bool rarity) {
    by_rarity = rarity;
    std::iota(order.begin(), order.end(), 0);
    if (rarity) std::ranges::stable_sort(order, std::greater{}, Fastnation::Trophies::GradeOf);
}

void TrophyList::Draw() {
    using namespace ImGui;
    constexpr float list_width = 1136, row_height = 56;
    constexpr int last = Fastnation::Trophies::Count - 1, scroll = last + 1 - visible;  // the last trophy, the furthest first one
    constexpr const char* grade_names[]{"Bronze", "Silver", "Gold", "Platinum"};
    constexpr u32 grade_colors[]{0xb98b6b, 0xafb5bd, 0xc99e4b, 0x7cc0f2};  // the grades' colors, from the game's bronze to platinum
    LoadFonts();
    if (restart.exchange(false)) {
        closing = false;
        selected = first = 0;
        SortBy(false);
        language = opening_language;
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);  // either gamepad moves this list
    }
    const ImGuiIO& io = GetIO();
    if (!closing) {
        if (const int wheel = int(std::lround(io.MouseWheel))) {
            first = std::clamp(first - wheel, 0, scroll);
            selected = std::clamp(selected, first, first + visible - 1);
        } else {
            const int step = Pressed({ImGuiKey_DownArrow, ImGuiKey_S, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown}, true) -
                             Pressed({ImGuiKey_UpArrow, ImGuiKey_W, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp}, true);
            selected = std::clamp(selected + step, 0, last);
            first = std::clamp(first, selected - visible + 1, selected);  // the selection stays in view
        }
        if (Pressed({ImGuiKey_Q, ImGuiKey_GamepadFaceLeft})) {  // the selected trophy stays selected
            const int id = order[selected];
            SortBy(!by_rarity);
            selected = int(std::ranges::find(order, id) - order.begin());
            first = std::clamp(first, selected - visible + 1, selected);
        }
        if (Pressed({ImGuiKey_Escape, ImGuiKey_GamepadFaceRight})) closing = true;
    }

    const float scale = std::min(io.DisplaySize.x / 1280.f, io.DisplaySize.y / 720.f);
    const ImVec2 origin = (io.DisplaySize - ImVec2{1280, 720} * scale) * .5f;
    SetNextWindowPos({0, 0});
    SetNextWindowSize(io.DisplaySize);
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    Begin("##DeadNationTrophies", nullptr,
          ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
              ImGuiWindowFlags_NoNav);
    Canvas canvas{GetWindowDrawList(), {scale, 0, 0, scale, origin.x, origin.y}};
    Background(canvas, GetTime());
    canvas.Text(X - 10, 97, 47, Rgb(0xffffff), Tr("TROPHIES"), Left, false, Rgb(0x000000), 600);

    const auto unlocked = Fastnation::Trophies::UnlockedMask();  // nullopt while the progress cannot be read
    if (unlocked) {
        const int earned = std::popcount(*unlocked & ((u64{1} << Fastnation::Trophies::Count) - 1));
        const std::string count = std::format("{} / {}", earned, Fastnation::Trophies::Count);
        canvas.Text(X + list_width, 97, 24, Rgb(0xffffff), count.c_str(), Right, true);
    }
    const float height = visible * row_height;
    canvas.Rect(X - 5, Y - 5, list_width + 10, height + 10, Rgb(0x000000, .55f));
    canvas.Stroke(canvas.root, Box(X - 8.5f, Y - 8.5f, list_width + 17, height + 17), silver, 7);
    for (int row = 0; row < visible; ++row) {
        const int pos = first + row, id = order[pos];
        const float y = Y + row * row_height, cy = y + row_height / 2;
        const bool earned = unlocked && (*unlocked >> id & 1);
        if (pos == selected) {
            canvas.Bands(X, y + 1, list_width, row_height - 2,
                         {{0.f, Rgb(0xe8201f)}, {.5f, Rgb(0xa4070c)}, {.52f, Rgb(0x8e0308)}, {1.f, Rgb(0xc00d12)}});
            const ImVec2 a = canvas.root({X, y + row_height - 3}), m = canvas.root({X + list_width * .45f, y + row_height - 1}),
                         b = canvas.root({X + list_width, y + row_height - 1});
            const ImU32 end = canvas.Tint(Rgb(0xff5a48, 0.f)), middle = canvas.Tint(Rgb(0xffd0c4));
            canvas.list->AddRectFilledMultiColor(a, m, end, middle, middle, end);
            canvas.list->AddRectFilledMultiColor({m.x, a.y}, b, middle, end, end, middle);
        }
        auto& icon = icons[id];
        if (!icon) icon.emplace(Fastnation::Trophies::DecodeIcon(id));
        // The backend gives a texture its GPU ID a frame after the decode; drawing it before that asserts in ImGui.
        if (*icon && icon->GetTexture().im_id.GetTexID() != ImTextureID_Invalid) {
            canvas.list->AddImage(icon->GetTexture().im_id, canvas.root({X + 12, cy - 24}), canvas.root({X + 60, cy + 24}), {0, 0}, {1, 1},
                                  canvas.Tint(earned ? IM_COL32_WHITE : IM_COL32(64, 64, 64, 255)));
        }
        // The grade on the right, in its own color: the name gives way to it.
        const auto grade = size_t(Fastnation::Trophies::GradeOf(id));
        const std::string rarity = Upper(Tr(grade_names[grade]));
        const float rarity_width = canvas.Width(20, rarity.c_str(), semibold_font);
        const std::string name(Fastnation::Trophies::Name(id, language));
        canvas.Text(X + 76, cy + 26 * .36f, 26, Rgb(earned ? 0xffffff : 0x5a5a5a), name.c_str(), Left, false, Rgb(0x000000),
                    list_width - 100 - rarity_width - 24);
        canvas.Text(X + list_width - 16, cy + 20 * .36f, 20, Rgb(earned ? grade_colors[grade] : (grade_colors[grade] >> 1) & 0x7f7f7f), rarity.c_str(), Right, true);
    }
    if (scroll > 0) {  // the scroll bar, when the list is longer than its frame
        const float x = X + list_width + 14, thumb = height * visible / (last + 1);
        canvas.Rect(x, Y, 4, height, Rgb(0xffffff, .25f));
        canvas.Rect(x, Y + (height - thumb) * first / scroll, 4, thumb, Rgb(0xffffff));
    }

    // The footer: BACK, with the prompt of the device in use.
    canvas.Rect(0, 674, 1280, 46, Rgb(0x000000, .78f));
    canvas.Bands(0, 673, 1280, 2, {{0.f, Rgb(0xffffff)}, {.55f, Rgb(0x9a9a9a)}, {1.f, Rgb(0xdddddd)}});
    const bool keyboard = !ImGui::Core::GamepadPrompts();
    SDL_Gamepad* const pad = (*Common::Singleton<Input::GameControllers>::Instance())[0]->m_sdl_gamepad;
    const auto style = ImGui::Core::ControllerPrompts();
    const bool xbox = style == Fastnation::PromptStyle::Xbox ||
                      (style != Fastnation::PromptStyle::PlayStation && pad && !ImGui::Core::IsPlayStationGamepad(pad));
    const struct { std::string_view button; const char* xbox; std::string_view key; const char* label; } hints[]{
        {"circle", "B", "escape", "BACK"}, {"square", "X", "q", by_rarity ? "RARITY ORDER" : "GAME ORDER"}};
    float right = 1220;
    for (const auto& prompt : hints) {
        const float width = keyboard ? KeyWidth(prompt.key, 26) : 26 - 2.2f;
        if (keyboard) KeyCap(canvas, prompt.key, right - width / 2, FY, false, 26);
        else PadGlyph(canvas, prompt.button, right - width / 2, FY, false, 26, xbox ? prompt.xbox : nullptr);
        canvas.Text(right - width - 12, FY + 8, 23, Rgb(0xffffff), Tr(prompt.label), Right, true);
        right -= width + 12 + canvas.Width(23, Tr(prompt.label), semibold_font) + 44;
    }
    End();
    PopStyleVar(2);

    // Keep the input that closes the list from reaching the menu behind it.
    if (closing && !IsKeyDown(ImGuiKey_Escape) && !IsKeyDown(ImGuiKey_GamepadFaceRight)) {
        ImGui_ImplSDL3_SetGamepadMode(Fastnation::LiveInput::Gamepad() ? ImGui_ImplSDL3_GamepadMode_AutoAll
                                                                        : ImGui_ImplSDL3_GamepadMode_AutoFirst);
        ImGui::Core::ReleaseGamepadInputCapture();
        RemoveLayer(this);
        shown = false;
    }
}
} // namespace

void Open(int player, int game_language) { screen.Open(player, game_language); }
void OpenTrophies(int game_language) { trophy_list.Open(game_language); }
const char* TrophyUnlockedLabel(int game_language) { return Tr("TROPHY UNLOCKED", game_language); }
} // namespace Fastnation::DeadNationControlsUi
