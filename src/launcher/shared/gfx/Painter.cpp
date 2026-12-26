#include "shared/gfx/Painter.h"

#include <windows.h>
#include <shlwapi.h>
#include <gdiplus.h>

#include <algorithm>
#include <bitset>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

#include "common/lib/i18n/I18n.h"
#include "common/lib/log/Log.h"
#include "shared/lib/res/Resources.h"

namespace coop::launcher::gfx {

namespace G = Gdiplus;

namespace {

constexpr const wchar_t* kFontRes[] = {L"FONT_GOTHIC", L"FONT_MENU", L"FONT_TEXT", L"FONT_PRICE"};
constexpr const wchar_t* kFontName[] = {L"SA Gothic", L"SA Menu", L"SA Text", L"SA Pricedown"};
constexpr const wchar_t* kPicRes[] = {
    L"PIC_LOGO",     L"PIC_CROSS",    L"PIC_BACK2",    L"PIC_BACK3",    L"PIC_BACK4",    L"PIC_BACK5",
    L"PIC_BACK6",    L"PIC_BACK7",    L"PIC_BACK8",    L"PIC_SCREEN01", L"PIC_SCREEN02", L"PIC_SCREEN04",
    L"PIC_SCREEN07", L"PIC_SCREEN09", L"PIC_SCREEN11", L"PIC_SCREEN14", L"PIC_SCREEN15"};
static_assert(std::size(kPicRes) == (size_t)Pic::Count);

struct Scaled {
    std::unique_ptr<G::Bitmap> bitmap;
    std::unique_ptr<G::CachedBitmap> cached;
};

struct State {
    ULONG_PTR token = 0;
    std::unique_ptr<G::PrivateFontCollection> collection;
    std::unique_ptr<G::FontFamily> family[4];
    std::unique_ptr<G::FontFamily> system;  // Windows' own, for the characters the game's fonts lack (Chinese, ß)
    std::bitset<0x10000> has[4];            // the characters of each family
    std::map<std::pair<int, int>, std::unique_ptr<G::Font>> fonts;  // (face, size in 1/100 px); past the faces: the system's
    std::unique_ptr<G::Bitmap> pics[(size_t)Pic::Count];  // decoded when first drawn (eight characters of 2x: 0.3 s)
    std::map<std::tuple<int, int, int>, Scaled> scaled;  // (pic, device w, h): pictures drawn at their pixel size
    std::unique_ptr<G::StringFormat> format;
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldDib = nullptr;
    void* bits = nullptr;
    int w = 0, h = 0;
    float k = 1;
    std::unique_ptr<G::Graphics> g;
};
State s_;

G::Color ToColor(Colour c) { return G::Color((BYTE)(c >> 24), (BYTE)(c >> 16), (BYTE)(c >> 8), (BYTE)c); }

G::Font* FontOf(const Style& s) {
    auto key = std::make_pair((int)s.face, (int)(s.size * 100));
    auto& f = s_.fonts[key];
    if (!f) f = std::make_unique<G::Font>(s_.family[(int)s.face].get(), s.size, G::FontStyleRegular, G::UnitPixel);
    return f.get();
}

G::Font* SystemFontOf(const Style& s) {
    auto& f = s_.fonts[std::make_pair(-1, (int)(s.size * 100))];
    if (!f) f = std::make_unique<G::Font>(s_.system.get(), s.size, G::FontStyleBold, G::UnitPixel);
    return f.get();
}

std::wstring Shown(const Style& s, std::wstring_view text) {
    std::wstring t(text);
    if (!s.upper || t.empty()) return t;
    if (i18n::Current() == i18n::Lang::Tr) std::replace(t.begin(), t.end(), L'i', (wchar_t)0x130);  // its capital has the dot, İ
    for (size_t at = 0; (at = t.find((wchar_t)0xDF, at)) != std::wstring::npos;) t.replace(at, 1, L"SS");  // ß
    CharUpperBuffW(t.data(), (DWORD)t.size());
    return t;
}

// A line cut where the game's font has no such character: a piece of its own font, then one of the system's.
struct Run {
    std::wstring_view text;
    bool own;
};
std::vector<Run> Runs(const Style& s, std::wstring_view t) {
    const auto& has = s_.has[(int)s.face];
    std::vector<Run> out;
    size_t from = 0;
    bool own = true;
    for (size_t i = 0; i < t.size(); ++i) {
        bool mine = t[i] == L' ' ? own : has[(uint16_t)t[i]];
        if (mine != own && i > from) out.push_back({t.substr(from, i - from), own}), from = i;
        own = mine;
    }
    out.push_back({t.substr(from), own});
    return out;
}

// The characters of a font of the exe, read through GDI: GDI+ does not tell them
void ReadCharacters(int face, std::string_view bytes) {
    DWORD count = 0;
    HANDLE added = AddFontMemResourceEx((void*)bytes.data(), (DWORD)bytes.size(), nullptr, &count);
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             DEFAULT_QUALITY, DEFAULT_PITCH, kFontName[face]);
    HGDIOBJ old = SelectObject(dc, font);
    std::vector<uint8_t> buf(GetFontUnicodeRanges(dc, nullptr));
    auto* set = (GLYPHSET*)buf.data();
    if (!buf.empty() && GetFontUnicodeRanges(dc, set))
        for (DWORD i = 0; i < set->cRanges; ++i)
            for (USHORT k = 0; k < set->ranges[i].cGlyphs; ++k) s_.has[face].set((uint16_t)(set->ranges[i].wcLow + k));
    SelectObject(dc, old);
    DeleteObject(font);
    DeleteDC(dc);
    if (added) RemoveFontMemResourceEx(added);
}

float Ascent(const G::FontFamily& fam, float size, INT style) { return size * fam.GetCellAscent(style) / fam.GetEmHeight(style); }

// Where a line of the style is drawn so that its glyphs sit in the middle of the line box, as CSS places them.
float LineTop(const Style& s, float y) {
    G::FontFamily* fam = s_.family[(int)s.face].get();
    float spacing = s.size * fam->GetLineSpacing(G::FontStyleRegular) / fam->GetEmHeight(G::FontStyleRegular);
    return y + (s.size * s.line - spacing) * 0.5f;
}

std::unique_ptr<G::Bitmap> Decode(std::string_view bytes) {
    if (bytes.empty()) return nullptr;
    IStream* stream = SHCreateMemStream((const BYTE*)bytes.data(), (UINT)bytes.size());
    if (!stream) return nullptr;
    std::unique_ptr<G::Bitmap> out;
    {
        G::Bitmap decoded(stream);
        if (decoded.GetLastStatus() == G::Ok) {
            // a copy of its own: a bitmap read from a stream keeps reading it
            out.reset(decoded.Clone(0, 0, (INT)decoded.GetWidth(), (INT)decoded.GetHeight(), PixelFormat32bppPARGB));
        }
    }
    stream->Release();
    return out;
}

G::Bitmap* Source(Pic pic) {
    auto& b = s_.pics[(size_t)pic];
    if (!b) b = Decode(res::Bytes(kPicRes[(size_t)pic]));
    return b.get();
}

// The picture scaled to dw x dh device pixels, once per window size with the best filter: GDI+ scaling every frame
// was the slowest part of a frame.
Scaled* ScaledOf(Pic pic, int dw, int dh, bool stretched) {
    G::Bitmap* src = Source(pic);
    if (!src || dw < 1 || dh < 1) return nullptr;
    Scaled& sc = s_.scaled[{(int)pic * 2 + stretched, dw, dh}];
    if (!sc.cached) {
        sc.bitmap = std::make_unique<G::Bitmap>(dw, dh, PixelFormat32bppPARGB);
        G::Graphics gb(sc.bitmap.get());
        gb.SetInterpolationMode(G::InterpolationModeHighQualityBicubic);
        gb.SetPixelOffsetMode(G::PixelOffsetModeHalf);
        G::ImageAttributes clamp;
        clamp.SetWrapMode(G::WrapModeTileFlipXY);  // no dark seam at the edges of a scaled picture
        // as Figma's FILL, which the design gives every picture: scaled evenly to cover the box, its middle shown
        // (stretched, the cross of 64x128 in its 48x78 came out squashed against the design, 10.12)
        float iw = (float)src->GetWidth(), ih = (float)src->GetHeight();
        float s = std::max((float)dw / iw, (float)dh / ih), sw = stretched ? iw : (float)dw / s, sh = stretched ? ih : (float)dh / s;
        gb.DrawImage(src, G::RectF(0, 0, (float)dw, (float)dh), (iw - sw) / 2, (ih - sh) / 2, sw, sh, G::UnitPixel, &clamp);
        sc.cached = std::make_unique<G::CachedBitmap>(sc.bitmap.get(), s_.g.get());
    }
    return &sc;
}

void FreeFrame() {
    s_.g.reset();
    if (s_.dc) {
        SelectObject(s_.dc, s_.oldDib);
        DeleteObject(s_.dib);
        DeleteDC(s_.dc);
    }
    s_.dc = nullptr, s_.dib = nullptr, s_.bits = nullptr, s_.w = s_.h = 0;
}

bool PngEncoder(CLSID& out) {
    UINT count = 0, size = 0;
    if (G::GetImageEncodersSize(&count, &size) != G::Ok || !size) return false;
    std::vector<uint8_t> buf(size);
    auto* codecs = (G::ImageCodecInfo*)buf.data();
    if (G::GetImageEncoders(count, size, codecs) != G::Ok) return false;
    for (UINT i = 0; i < count; ++i)
        if (wcscmp(codecs[i].MimeType, L"image/png") == 0) return out = codecs[i].Clsid, true;
    return false;
}

}  // namespace

Painter& Gfx() {
    static Painter p;
    return p;
}

bool Painter::Init() {
    G::GdiplusStartupInput input;
    if (G::GdiplusStartup(&s_.token, &input, nullptr) != G::Ok) {
        LOGE("GDI+ did not start");
        return false;
    }
    s_.collection = std::make_unique<G::PrivateFontCollection>();
    for (int i = 0; i < 4; ++i) {
        std::string_view bytes = res::Bytes(kFontRes[i]);
        // the collection reads the bytes where they lie: the exe's resources stay for the life of the process
        if (bytes.empty() || s_.collection->AddMemoryFont(bytes.data(), (INT)bytes.size()) != G::Ok) {
            LOGE("Font %d did not load", i);
            return false;
        }
    }
    for (int i = 0; i < 4; ++i) {
        s_.family[i] = std::make_unique<G::FontFamily>(kFontName[i], s_.collection.get());
        if (s_.family[i]->GetLastStatus() != G::Ok) {
            LOGE("Font family %d is missing in the collection", i);
            return false;
        }
    }
    for (int i = 0; i < 4; ++i) ReadCharacters(i, res::Bytes(kFontRes[i]));
    s_.system = std::make_unique<G::FontFamily>(L"Microsoft YaHei");
    if (s_.system->GetLastStatus() != G::Ok) s_.system.reset(G::FontFamily::GenericSansSerif()->Clone());
    for (size_t i = 0; i < (size_t)Pic::Count; ++i) {
        if (res::Bytes(kPicRes[i]).empty()) {
            LOGE("Picture %u is missing", (unsigned)i);
            return false;
        }
    }
    s_.format.reset(G::StringFormat::GenericTypographic()->Clone());
    s_.format->SetFormatFlags(s_.format->GetFormatFlags() | G::StringFormatFlagsMeasureTrailingSpaces |
                              G::StringFormatFlagsNoWrap | G::StringFormatFlagsNoClip);
    return true;
}

void Painter::Shutdown() {
    FreeFrame();
    s_.scaled.clear();
    s_.fonts.clear();
    for (auto& f : s_.family) f.reset();
    s_.system.reset();
    for (auto& p : s_.pics) p.reset();
    s_.format.reset();
    s_.collection.reset();
    if (s_.token) G::GdiplusShutdown(s_.token);
    s_.token = 0;
}

void Painter::Begin(int w, int h, float k) {
    w = w < 1 ? 1 : w, h = h < 1 ? 1 : h;
    if (w != s_.w || h != s_.h) {
        FreeFrame();
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        s_.dc = CreateCompatibleDC(nullptr);
        s_.dib = CreateDIBSection(s_.dc, &bi, DIB_RGB_COLORS, &s_.bits, nullptr, 0);
        s_.oldDib = SelectObject(s_.dc, s_.dib);
        s_.w = w, s_.h = h;
    }
    if (k != s_.k) s_.scaled.clear();
    s_.k = k;
    s_.g = std::make_unique<G::Graphics>(s_.dc);
    s_.g->SetSmoothingMode(G::SmoothingModeAntiAlias);
    s_.g->SetTextRenderingHint(G::TextRenderingHintAntiAlias);
    s_.g->SetInterpolationMode(G::InterpolationModeHighQualityBicubic);
    s_.g->SetPixelOffsetMode(G::PixelOffsetModeHalf);
    s_.g->Clear(G::Color(255, 0, 0, 0));
    s_.g->ScaleTransform(k, k);
}

void Painter::Present(HDC target) {
    if (s_.g) s_.g->Flush(G::FlushIntentionSync);
    if (target && s_.dc) BitBlt(target, 0, 0, s_.w, s_.h, s_.dc, 0, 0, SRCCOPY);
}

bool Painter::SavePng(const std::wstring& path) {
    if (!s_.bits) return false;
    if (s_.g) s_.g->Flush(G::FlushIntentionSync);
    G::Bitmap frame(s_.w, s_.h, s_.w * 4, PixelFormat32bppRGB, (BYTE*)s_.bits);
    CLSID png;
    return PngEncoder(png) && frame.Save(path.c_str(), &png, nullptr) == G::Ok;
}

void Painter::Fill(float x, float y, float w, float h, Colour c) {
    G::SolidBrush brush(ToColor(c));
    s_.g->FillRectangle(&brush, x, y, w, h);
}

void Painter::Dot(float cx, float cy, float r, Colour c) {
    G::SolidBrush brush(ToColor(c));
    s_.g->FillEllipse(&brush, cx - r, cy - r, 2 * r, 2 * r);
}

void Painter::Line(float x1, float y1, float x2, float y2, float width, Colour c) {
    G::Pen pen(ToColor(c), width);
    pen.SetStartCap(G::LineCapSquare);
    pen.SetEndCap(G::LineCapSquare);
    s_.g->DrawLine(&pen, x1, y1, x2, y2);
}

float Painter::Aspect(Pic pic) const {
    G::Bitmap* b = Source(pic);
    return b && b->GetHeight() ? (float)b->GetWidth() / (float)b->GetHeight() : 1.0f;
}

void Painter::Picture(Pic pic, float x, float y, float w, float h, bool stretched) {
    Scaled* sc = ScaledOf(pic, (int)(w * s_.k + 0.5f), (int)(h * s_.k + 0.5f), stretched);
    if (!sc) return;
    G::Matrix was;
    s_.g->GetTransform(&was);
    s_.g->ResetTransform();
    s_.g->DrawCachedBitmap(sc->cached.get(), (INT)(x * s_.k + 0.5f), (INT)(y * s_.k + 0.5f));
    s_.g->SetTransform(&was);
}

void Painter::Mix(Pic a, float ax, float ay, float aw, float ah, Pic b, float bx, float by, float bw, float bh, float t) {
    if (t <= 0) return Picture(a, ax, ay, aw, ah);
    if (t >= 1) return Picture(b, bx, by, bw, bh);
    // Each drawn by itself with its own opacity, the second over the first, the opaque middle of both went a quarter
    // into what lies behind half-way: so the two are mixed by hand, pixel by pixel, straight into the frame's buffer.
    struct Layer {
        Scaled* sc;
        int x, y, w, h;
        G::BitmapData data;
    } layer[2] = {{nullptr, (int)(ax * s_.k + 0.5f), (int)(ay * s_.k + 0.5f), (int)(aw * s_.k + 0.5f), (int)(ah * s_.k + 0.5f), {}},
                  {nullptr, (int)(bx * s_.k + 0.5f), (int)(by * s_.k + 0.5f), (int)(bw * s_.k + 0.5f), (int)(bh * s_.k + 0.5f), {}}};
    layer[0].sc = ScaledOf(a, layer[0].w, layer[0].h, false);
    layer[1].sc = ScaledOf(b, layer[1].w, layer[1].h, false);
    if (!layer[0].sc || !layer[1].sc || !s_.bits) return;
    int locked = 0;
    for (Layer& l : layer) {
        G::Rect all(0, 0, l.w, l.h);
        if (l.sc->bitmap->LockBits(&all, G::ImageLockModeRead, PixelFormat32bppPARGB, &l.data) != G::Ok) break;
        ++locked;
    }
    if (locked == 2) {
        s_.g->Flush(G::FlushIntentionSync);  // what GDI+ drew so far is in the buffer before it is mixed into
        GdiFlush();
        const uint32_t wb = (uint32_t)(t * 256 + 0.5f), wa = 256 - wb;
        int x0 = std::max(0, std::min(layer[0].x, layer[1].x)), x1 = std::min(s_.w, std::max(layer[0].x + layer[0].w, layer[1].x + layer[1].w));
        int y0 = std::max(0, std::min(layer[0].y, layer[1].y)), y1 = std::min(s_.h, std::max(layer[0].y + layer[0].h, layer[1].y + layer[1].h));
        for (int y = y0; y < y1; ++y) {
            uint32_t* dst = (uint32_t*)s_.bits + (size_t)y * s_.w;
            const uint32_t* row[2];
            for (int i = 0; i < 2; ++i) {
                const Layer& l = layer[i];
                row[i] = y >= l.y && y < l.y + l.h ? (const uint32_t*)((const uint8_t*)l.data.Scan0 + (size_t)(y - l.y) * l.data.Stride) : nullptr;
            }
            for (int x = x0; x < x1; ++x) {
                uint32_t pa = row[0] && x >= layer[0].x && x < layer[0].x + layer[0].w ? row[0][x - layer[0].x] : 0;
                uint32_t pb = row[1] && x >= layer[1].x && x < layer[1].x + layer[1].w ? row[1][x - layer[1].x] : 0;
                if (!(pa | pb)) continue;
                // premultiplied ARGB: the mix of the two, then over the frame
                uint32_t mix = 0;
                for (int c = 0; c < 32; c += 8) mix |= ((((pa >> c) & 255) * wa + ((pb >> c) & 255) * wb + 128) >> 8) << c;
                uint32_t keep = 255 - (mix >> 24), under = dst[x], out = 0xFF000000;
                for (int c = 0; c < 24; c += 8) out |= std::min<uint32_t>(255, ((mix >> c) & 255) + (((under >> c) & 255) * keep + 127) / 255) << c;
                dst[x] = out;
            }
        }
    }
    for (int i = 0; i < locked; ++i) layer[i].sc->bitmap->UnlockBits(&layer[i].data);
}

float Painter::Width(const Style& s, std::wstring_view text) {
    if (text.empty()) return 0;
    std::wstring t = Shown(s, text);
    G::RectF box;
    G::Graphics* g = s_.g.get();
    std::unique_ptr<G::Graphics> probe;
    static HDC probeDc = CreateCompatibleDC(nullptr);  // measuring before the first frame
    if (!g) {
        probe = std::make_unique<G::Graphics>(probeDc);
        g = probe.get();
    }
    float w = 0;
    for (const Run& r : Runs(s, t)) {
        g->MeasureString(r.text.data(), (INT)r.text.size(), r.own ? FontOf(s) : SystemFontOf(s), G::PointF(0, 0), s_.format.get(), &box);
        w += box.Width;
    }
    return w;
}

void Painter::Text(const Style& s, float x, float y, std::wstring_view text, Colour c, Edge edge, Align align) {
    if (text.empty()) return;
    std::wstring t = Shown(s, text);
    if (align != Align::Left) {
        float w = Width(s, text);
        x -= align == Align::Center ? w * 0.5f : w;
    }
    std::vector<Run> runs = Runs(s, t);
    if (runs.size() > 1 || !runs[0].own) {  // the pieces side by side, on one baseline
        const float own = LineTop(s, y), ascent = Ascent(*s_.family[(int)s.face], s.size, G::FontStyleRegular),
                    down = ascent - Ascent(*s_.system, s.size, G::FontStyleBold);
        for (const Run& r : runs) {
            Draw(r.text, r.own ? FontOf(s) : SystemFontOf(s), x, r.own ? own : own + down, c, edge);
            G::RectF box;
            s_.g->MeasureString(r.text.data(), (INT)r.text.size(), r.own ? FontOf(s) : SystemFontOf(s), G::PointF(0, 0), s_.format.get(), &box);
            x += box.Width;
        }
        return;
    }
    Draw(t, FontOf(s), x, LineTop(s, y), c, edge);
}

void Painter::Draw(std::wstring_view t, void* fontOf, float x, float top, Colour c, Edge edge) {
    auto* font = (G::Font*)fontOf;
    if (edge != Edge::None) {
        float e = edge == Edge::Bold ? 3.0f : 1.5f;  // 2u and 1u of the 1280x720 canvas
        G::SolidBrush black(G::Color((BYTE)(c >> 24), 0, 0, 0));
        const float d[8][2] = {{e, 0}, {-e, 0}, {0, e}, {0, -e}, {e, e}, {-e, e}, {e, -e}, {-e, -e}};
        for (auto& o : d) s_.g->DrawString(t.data(), (INT)t.size(), font, G::PointF(x + o[0], top + o[1]), s_.format.get(), &black);
    }
    G::SolidBrush brush(ToColor(c));
    s_.g->DrawString(t.data(), (INT)t.size(), font, G::PointF(x, top), s_.format.get(), &brush);
}

std::wstring Painter::Fit(const Style& s, std::wstring text, float maxW, bool front) {
    if (Width(s, text) <= maxW) return text;
    while (text.size() > 1) {
        if (front) text.erase(text.begin());
        else text.pop_back();
        std::wstring tried = front ? L"..." + text : text + L"...";
        if (Width(s, tried) <= maxW) return tried;
    }
    return text;
}

float Painter::Wrapped(const Style& s, float x, float y, float w, std::wstring_view text, Colour c, bool draw) {
    const float lh = LineHeight(s), top = y;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) end = text.size();
        std::wstring_view para = text.substr(start, end - start);
        bool bullet = para.size() >= 2 && para[0] == L'•' && para[1] == L' ';
        float indent = bullet ? s.size * 1.25f : 0;
        if (bullet) {
            para.remove_prefix(2);
            if (draw) Dot(x + s.size * 0.45f, y + lh * 0.5f, s.size * 0.13f, c);
        }
        std::wstring line;
        size_t at = 0;
        bool any = false, space = false;
        while (at <= para.size()) {
            size_t sp = at;  // up to a space or, in Chinese, up to where a line may end without one
            while (sp < para.size() && para[sp] != L' ' && (sp == at || !i18n::MayBreak(para[sp - 1], para[sp]))) ++sp;
            std::wstring_view word = para.substr(at, sp - at);
            std::wstring tried = line.empty() ? std::wstring(word) : line + (space ? L" " : L"") + std::wstring(word);
            space = sp >= para.size() || para[sp] == L' ';
            if (!line.empty() && Width(s, tried) > w - indent) {
                if (draw) Text(s, x + indent, y, line, c);
                y += lh, any = true;
                line.assign(word);
            } else {
                line = std::move(tried);
            }
            at = sp + space;
        }
        if (!line.empty() || !any) {
            if (draw) Text(s, x + indent, y, line, c);
            y += lh;
        }
        start = end + 1;
    }
    return y - top;
}

void Painter::Clip(float x, float y, float w, float h) { s_.g->SetClip(G::RectF(x, y, w, h)); }
void Painter::Unclip() { s_.g->ResetClip(); }

}  // namespace coop::launcher::gfx
