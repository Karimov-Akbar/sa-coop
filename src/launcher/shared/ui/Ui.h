#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "shared/gfx/Painter.h"

namespace coop::launcher::ui {

enum class PageId { Main, Start, Host, Saves, Join, Settings, Updates, Help, Install, Network, Folders };

enum class Sound { Highlight, Select, Back, Error, Mission, Noise, Start };
void Play(Sound sound);
void SetSoundOn(bool on);
void SetVolume(float volume);  // 0..1

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool Has(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

// What happened since the last pass. Positions are on the canvas.
struct Input {
    float mx = -1, my = -1;
    bool moved = false;
    bool click = false;     // the left button went up
    bool rightClick = false;
    int key = 0;            // a virtual key pressed
    bool ctrl = false;
    std::wstring typed;     // characters typed
    float wheel = 0;        // notches, up is positive
    int wait = 0;           // tests (--shot): ms before this pass
};

enum class Window { None, Minimize, Close };

// An immediate-mode menu of the game: a page calls Item, Row, Field... in order on every pass, and they draw
// themselves and say whether the player chose them. The keyboard walks them in that order (up and down, Enter, left
// and right on a row), the mouse focuses what it is over, as on the site.
class Ui {
public:
    float W = 1280, H = 720;  // the canvas, never under 1280x720 (gfx::Painter scales it to the window)
    gfx::Painter& g = gfx::Gfx();
    std::wstring hint;        // the key hint in the bottom right corner (the game's helper)
    bool root = true;         // the page is the first of the stack: «Выход» instead of «Назад»

    // hoverPicked: the router set the focus from the last pass's rectangles of this page (the mouse's item is known);
    // frozen: the mouse moves no focus (a key is being set on the focused row)
    void Begin(const Input& in, int focus, bool hoverPicked = false, bool frozen = false);
    void End();
    int Focus() const { return m_focus; }
    int Count() const { return m_count; }
    const Input& In() const { return m_in; }
    bool Typing() const { return m_typing; }

    // a menu item of the game; true when chosen. Selected: drawn with the cross even without the focus.
    bool Item(std::wstring_view label, float x, float y, bool enabled = true, bool selected = false);
    // a row with a value: +1 or -1 when changed with the keys or a click on its value, 2 when chosen with Enter
    int Row(std::wstring_view label, std::wstring_view value, float x, float y, float width, gfx::Colour valueColour = 0);
    // a small item (the site's .mi--small): no cross, only the colour
    bool Link(std::wstring_view text, float x, float y, gfx::Align align = gfx::Align::Left);
    // a text field: true when Enter is pressed in it. maxLen in characters.
    bool Field(std::wstring_view label, std::wstring& value, float x, float y, float width, size_t maxLen = 64,
               std::wstring_view placeholder = {});
    // a row whose value is typed in: focused, the keys go into it (a nickname, a password); true when Enter is pressed
    bool RowField(std::wstring_view label, std::wstring& value, float x, float y, float width, size_t maxLen = 32,
                  std::wstring_view empty = {});
    // a row with the game's sixteen volume bars as its value: level 0..1; true when it changed
    bool Bars(std::wstring_view label, float& level, float x, float y, float width);
    float BarsWidth() const { return 146; }
    // an item with a dim line under it (the start choice, help)
    bool Option(std::wstring_view label, std::wstring_view desc, float x, float y, gfx::Colour descColour = gfx::colour::kDim);
    // anything clickable that is not on the keyboard's way (a picture, a row of a list drawn by the page)
    bool Area(const Rect& r, bool focusable = true);
    // what follows scrolls inside this part of the canvas: it shows and takes the mouse only there; {}: everywhere again
    void Within(const Rect& r);
    // the window's own buttons in the top right corner
    Window Controls();

    float ItemWidth(std::wstring_view label) const;
    float ItemHeight() const { return 45.4f; }

    // navigation, done by the app's router after the pass
    void Go(PageId page) { m_go = page, m_goSet = true; }
    // the page becomes the only one (the installation gives way to the main screen)
    void Open(PageId page) { m_go = page, m_goSet = true, m_open = true; }
    bool WantsOpen() const { return m_open; }
    void Back() { m_back = true; }
    bool WantsGo(PageId& out) const { return m_goSet ? (out = m_go, true) : false; }
    bool WantsBack() const { return m_back; }
    // the page asks for one more pass (a value changed in the middle of this one)
    void Again() { m_again = true; }
    bool WantsAgain() const { return m_again; }
    // the page asks the window to minimize or close (after the game has started)
    void Request(Window w) { m_request = w; }
    Window Requested() const { return m_request; }

    // what the window needs between passes
    const std::vector<Rect>& Hot() const { return m_hot; }  // interactive rectangles of the last pass
    int HotIndexAt(float x, float y) const;                 // the focusable under the point, -1 when none
    Window ControlAt(float x, float y) const;

private:
    bool Hover(const Rect& r) const {
        return m_in.mx >= 0 && r.Has(m_in.mx, m_in.my) && (m_within.w <= 0 || m_within.Has(m_in.mx, m_in.my));
    }
    int Take(const Rect& r);  // registers a focusable, returns its index

    Input m_in;
    int m_focus = 0, m_count = 0;
    bool m_typing = false;
    bool m_hoverPicked = false, m_frozen = false;
    std::vector<Rect> m_hot;
    std::vector<int> m_hotIndex;  // focusable index of each hot rect (-1: not on the keyboard's way)
    Rect m_min, m_close, m_within;
    PageId m_go = PageId::Main;
    bool m_goSet = false, m_back = false, m_again = false, m_open = false;
    Window m_request = Window::None;
};

}  // namespace coop::launcher::ui
