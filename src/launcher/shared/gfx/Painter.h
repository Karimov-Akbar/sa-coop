#pragma once
#include <cstdint>
#include <string>
#include <string_view>

typedef struct HDC__* HDC;

namespace coop::launcher::gfx {

using Colour = uint32_t;  // 0xAARRGGBB

// The kit's colours: the site's CSS, «SA:COOP UI Kit» in Figma
namespace colour {
constexpr Colour kNormal = 0xFF4A5A6B;    // a menu item without the cursor
constexpr Colour kSelected = 0xFFACCBF1;  // under the cursor, titles
constexpr Colour kGray = 0xFFE1E1E1;      // text
constexpr Colour kDim = 0x99FFFFFF;       // second-rank text
constexpr Colour kContrast = 0xFFA0B0C2;  // hints in the game's question box
constexpr Colour kWhite = 0xFFFFFFFF;
constexpr Colour kGold = 0xFF906210;
constexpr Colour kError = 0xFFC83232;
constexpr Colour kBlack = 0xFF000000;
constexpr Colour kBar = 0xFF707070;       // the empty part of a loading bar
constexpr Colour kOverlay = 0xB3000000;   // under the game's question box
}  // namespace colour

enum class Face { Gothic, Menu, Text, Price };

// A text style of the kit; sizes are for the 1280x720 canvas (the game's menu unit u is 1.5 px there).
struct Style {
    Face face;
    float size;
    bool upper;
    float line;  // line height / size
};

namespace style {
constexpr Style kTitle{Face::Gothic, 73.2f, false, 0.922f};
constexpr Style kItem{Face::Menu, 23.055f, true, 1.15f};
constexpr Style kSmall{Face::Menu, 15.0f, true, 1.15f};
constexpr Style kCard{Face::Menu, 16.5f, true, 1.2f};
constexpr Style kLabel{Face::Menu, 13.8f, true, 1.3f};
constexpr Style kHelper{Face::Menu, 13.8f, true, 1.0f};
constexpr Style kBody{Face::Text, 16.0f, false, 1.45f};
constexpr Style kInput{Face::Text, 21.0f, false, 1.3f};
constexpr Style kPassed{Face::Price, 66.6f, true, 1.0f};
constexpr Style kPrice{Face::Price, 39.0f, true, 1.0f};
constexpr Style kPriceSmall{Face::Price, 24.0f, true, 1.0f};
}  // namespace style

// The game's letter edge (CFont::SetEdge, the site's text-shadow): eight black copies 1u or 2u around the letter.
enum class Edge { None, Thin, Bold };
enum class Align { Left, Center, Right };

// ScreenNN: a character cut out of the game's loading screen NN (the main screen's right side)
enum class Pic {
    Logo, Cross, Back2, Back3, Back4, Back5, Back6, Back7, Back8,
    Screen01, Screen02, Screen04, Screen07, Screen09, Screen11, Screen14, Screen15, Count
};

// Draws the launcher with GDI+ into a buffer of the window's size: Windows 7 has it, it reads the fonts from the exe
// and smooths text and pictures. The canvas is scaled as a whole, so the pages work in the units of the mock-up.
class Painter {
public:
    bool Init();  // false when the fonts or pictures of the exe cannot load
    void Shutdown();

    // A frame of w x h device pixels: canvas px * k = device px.
    void Begin(int w, int h, float k);
    void Present(HDC target);
    bool SavePng(const std::wstring& path);  // the frame as a PNG (tests)

    void Fill(float x, float y, float w, float h, Colour c);
    void Dot(float cx, float cy, float r, Colour c);
    void Line(float x1, float y1, float x2, float y2, float width, Colour c);
    // As Figma's FILL: scaled evenly to cover the box, its middle shown. Stretched: to the box as it is.
    void Picture(Pic pic, float x, float y, float w, float h, bool stretched = false);
    // Two pictures t of the way from a to b (0..1), a dissolve: they are mixed with each other first and laid over the
    // frame as one, so that where both are opaque nothing behind them shows through half-way. Not clipped.
    void Mix(Pic a, float ax, float ay, float aw, float ah, Pic b, float bx, float by, float bw, float bh, float t);
    float Aspect(Pic pic) const;  // width / height

    float Width(const Style& s, std::wstring_view text);
    float LineHeight(const Style& s) const { return s.size * s.line; }
    void Text(const Style& s, float x, float y, std::wstring_view text, Colour c, Edge edge = Edge::None,
              Align align = Align::Left);
    // The text cut to maxW with "..." (the game's fonts have no ellipsis); front: cut from the start (a path keeps its end)
    std::wstring Fit(const Style& s, std::wstring text, float maxW, bool front = false);
    // Words over lines no wider than w; returns the height. A line starting with "• " hangs its bullet.
    float Wrapped(const Style& s, float x, float y, float w, std::wstring_view text, Colour c, bool draw = true);

    void Clip(float x, float y, float w, float h);
    void Unclip();

private:
    void Draw(std::wstring_view text, void* font, float x, float top, Colour c, Edge edge);  // one piece of a line, in one font
};

Painter& Gfx();

}  // namespace coop::launcher::gfx
