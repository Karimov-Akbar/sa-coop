#include "shared/ui/widgets/Widgets.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "common/lib/util/Util.h"
#include "shared/ui/input/Input.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::ui::w {

namespace {
std::string g_focus;          // id of the focused text box
std::string g_firstTextBox;   // for Tab cycling
std::vector<std::string> g_textBoxes;
bool g_tabPressed = false, g_shiftTab = false;
size_t g_caret = std::string::npos;
uint64_t g_caretTime = 0;

constexpr uint32_t kPanelBg = 0xFF000000;
constexpr uint32_t kFieldBg = 0xFF090C10;

bool Hover(float x, float y, float w, float h) {
    auto& st = In().State();
    return st.mouseX >= x && st.mouseX < x + w && st.mouseY >= y && st.mouseY < y + h;
}
}  // namespace

void BeginFrame() {
    g_textBoxes.clear();
    auto& st = In().State();
    g_tabPressed = false;
    for (int vk : st.keyDowns)
        if (vk == VK_TAB) {
            g_tabPressed = true;
            g_shiftTab = st.shift;
        }
    // clicking anywhere outside text boxes removes focus (re-acquired by the box under the cursor)
    if (st.lmbPressed) g_focus.clear();
}

void EndFrame() {
    if (g_tabPressed && !g_textBoxes.empty()) {
        size_t idx = 0;
        for (size_t i = 0; i < g_textBoxes.size(); ++i)
            if (g_textBoxes[i] == g_focus) idx = i;
        if (g_focus.empty()) idx = g_shiftTab ? g_textBoxes.size() - 1 : 0;
        else idx = g_shiftTab ? (idx + g_textBoxes.size() - 1) % g_textBoxes.size() : (idx + 1) % g_textBoxes.size();
        g_focus = g_textBoxes[idx];
        g_caret = std::string::npos;
    }
}

void SetFocus(const char* id) {
    g_focus = id;
    g_caret = std::string::npos;
}

bool AnyTextFocused() { return !g_focus.empty(); }

float Panel(float x, float y, float w, float h, const char* asciiTitle) {
    auto& g = Gfx();
    float s = g.Scale();
    g.Rect(x, y, w, h, kPanelBg);
    g.RectOutline(x, y, w, h, kSaLine, std::max(1.0f, s));
    // the title in the game's gothic font, like "Main Menu" on the game's own pages
    float th = 58 * s;
    g.GameText(GAME_FONT_GOTHIC, x + 52 * s, y + 16 * s, asciiTitle, th, kSaBlue);
    return y + 16 * s + th;
}

void Label(float x, float y, const std::string& utf8, uint32_t argb, bool small) {
    Gfx().Text(small ? FONT_SMALL : FONT_NORMAL, x, y, utf8, argb, TEXT_SHADOW);
}

// A menu item: text centred in (x, y, w, h), light blue when selected or under the mouse. The game's star beside it came
// over the next word on the tight tabs of the U window (the user's word, 04.11).
static bool MenuItem(float x, float y, float w, float h, FontId font, const std::string& label, bool enabled, bool selected) {
    auto& g = Gfx();
    bool hover = enabled && Hover(x, y, w, h);
    bool lit = enabled && (selected || hover);
    float tx = x + (w - g.TextWidth(font, label)) * 0.5f, ty = y + (h - g.LineHeight(font)) * 0.5f;
    g.Text(font, tx, ty, label, !enabled ? 0xFF353F4A : lit ? kSaBlue : kSaSlate, TEXT_SHADOW);
    return hover && In().State().lmbPressed;
}

bool Button(const char* id, float x, float y, float w, float h, const std::string& label, bool enabled, bool lit,
            bool big) {
    return MenuItem(x, y, w, h, big ? FONT_BIG : FONT_MENU, label, enabled, lit);
}

bool Tab(const char* id, float x, float y, float w, float h, const std::string& label, bool active, bool small) {
    return MenuItem(x, y, w, h, small ? FONT_MENU_SMALL : FONT_MENU, label, true, active) && !active;
}

std::wstring ClipboardText() {
    std::wstring clip;
    if (!OpenClipboard(nullptr)) return clip;
    if (HANDLE hc = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(hc)) {
            clip = p;
            GlobalUnlock(hc);
        }
    }
    CloseClipboard();
    return clip;
}

bool TextBox(const char* id, float x, float y, float w, float h, std::wstring& value, size_t maxLen, bool password,
             bool digitsOnly, const char* placeholder) {
    auto& g = Gfx();
    float s = g.Scale();
    auto& st = In().State();
    g_textBoxes.push_back(id);
    bool hover = Hover(x, y, w, h);
    if (hover && st.lmbPressed) {
        g_focus = id;
        g_caret = std::string::npos;
    }
    bool focused = g_focus == id;
    bool enter = false;
    // the caret belongs to the focused box only (an empty box after it used to reset it every frame)
    if (focused && (g_caret == std::string::npos || g_caret > value.size())) g_caret = value.size();
    if (focused) {
        for (int vk : st.keyDowns) {
            switch (vk) {
                case VK_BACK:
                    if (g_caret > 0) value.erase(--g_caret, 1);
                    break;
                case VK_DELETE:
                    if (g_caret < value.size()) value.erase(g_caret, 1);
                    break;
                case VK_LEFT:
                    if (g_caret > 0) --g_caret;
                    break;
                case VK_RIGHT:
                    if (g_caret < value.size()) ++g_caret;
                    break;
                case VK_HOME:
                    g_caret = 0;
                    break;
                case VK_END:
                    g_caret = value.size();
                    break;
                case VK_RETURN:
                    enter = true;
                    break;
                case 'V':
                    if (st.ctrl)
                        for (wchar_t c : ClipboardText()) {
                            if (value.size() >= maxLen) break;
                            if (c < 0x20 || (digitsOnly && (c < L'0' || c > L'9'))) continue;
                            value.insert(value.begin() + (ptrdiff_t)g_caret++, c);
                        }
                    break;
                default:
                    break;
            }
        }
        for (wchar_t c : st.chars) {
            if (st.ctrl || value.size() >= maxLen) continue;
            if (digitsOnly && (c < L'0' || c > L'9')) continue;
            value.insert(value.begin() + (ptrdiff_t)g_caret++, c);
            g_caretTime = NowMs();
        }
    }
    g.Rect(x, y, w, h, kFieldBg);
    g.RectOutline(x, y, w, h, focused ? kSaBlue : (hover ? kSaSlate : kSaLine), std::max(1.0f, 1.5f * s));
    std::wstring shown = password ? std::wstring(value.size(), L'•') : value;
    float ty = y + (h - g.LineHeight(FONT_NORMAL)) * 0.5f;
    float pad = 8 * s;
    float caretX = g.TextWidthW(FONT_NORMAL, std::wstring_view(shown).substr(0, focused ? g_caret : 0));
    float offset = std::max(0.0f, caretX - (w - 2 * pad));
    // crude clipping: drop characters that scrolled out on the left
    std::wstring visible = shown;
    float cut = 0;
    while (!visible.empty() && cut < offset) {
        cut += g.TextWidthW(FONT_NORMAL, visible.substr(0, 1));
        visible.erase(0, 1);
    }
    g.Clip(x, y, w - pad * 0.5f, h);  // an invite link is longer than any box
    if (value.empty() && !focused && placeholder) g.Text(FONT_NORMAL, x + pad, ty, placeholder, kSaSlate, 0);
    else g.TextW(FONT_NORMAL, x + pad, ty, visible, 0xFFFFFFFF, 0);
    g.ClipEnd();
    if (focused && ((NowMs() - g_caretTime) / 500) % 2 == 0)
        g.Rect(x + pad + caretX - cut, ty + 2 * s, 2 * s, g.LineHeight(FONT_NORMAL) - 4 * s, kSaBlue);
    return enter;
}

int Selector(const char* id, float x, float y, float w, float h, const std::string& text) {
    auto& g = Gfx();
    float s = g.Scale();
    float bw = h;
    int r = 0;
    g.Rect(x, y, w, h, kFieldBg);
    g.RectOutline(x, y, w, h, kSaLine, std::max(1.0f, 1.5f * s));
    auto arrow = [&](float ax, const char* glyph) {
        bool hover = Hover(ax, y, bw, h);
        g.Text(FONT_MENU, ax + bw * 0.5f, y + (h - g.LineHeight(FONT_MENU)) * 0.5f, glyph, hover ? kSaBlue : kSaSlate,
               TEXT_CENTER);
        return hover && In().State().lmbPressed;
    };
    if (arrow(x, "<")) r = -1;
    if (arrow(x + w - bw, ">")) r = +1;
    float ty = y + (h - g.LineHeight(FONT_NORMAL)) * 0.5f;
    g.Text(FONT_NORMAL, x + w * 0.5f, ty, text, 0xFFFFFFFF, TEXT_CENTER | TEXT_SHADOW);
    return r;
}

bool Checkbox(const char* id, float x, float y, const std::string& label, bool& value) {
    auto& g = Gfx();
    float s = g.Scale();
    float box = g.LineHeight(FONT_NORMAL) * 0.8f;
    float tw = g.TextWidth(FONT_NORMAL, label);
    bool hover = Hover(x, y, box + 10 * s + tw, box);
    g.Rect(x, y, box, box, kFieldBg);
    g.RectOutline(x, y, box, box, hover ? kSaBlue : kSaSlate, std::max(1.0f, 1.5f * s));
    if (value) g.Rect(x + box * 0.22f, y + box * 0.22f, box * 0.56f, box * 0.56f, kSaBlue);
    g.Text(FONT_NORMAL, x + box + 10 * s, y - box * 0.1f, label, 0xFFE0E0E0, TEXT_SHADOW);
    if (hover && In().State().lmbPressed) {
        value = !value;
        return true;
    }
    return false;
}

bool Slider(const char* id, float x, float y, float w, float h, int& value, int min, int max, int step, bool keys, int mark,
            bool dim) {
    static std::string dragging;  // the slider the button went down on, while it is held
    auto& g = Gfx();
    auto& st = In().State();
    float s = g.Scale();
    float kw = h * 0.5f, lo = x + kw * 0.5f, span = std::max(1.0f, w - kw);  // the knob's middle runs lo .. lo + span
    auto place = [&](int v) { return lo + span * (float)(v - min) / (float)std::max(1, max - min); };
    int was = value;
    bool hover = Hover(x, y, w, h);
    if (hover && st.lmbPressed) dragging = id;
    if (dragging == id) {
        if (!st.lmb) dragging.clear();
        else {
            float t = std::clamp((st.mouseX - lo) / span, 0.0f, 1.0f);
            value = min + (int)std::lround(t * (float)(max - min) / (float)step) * step;
        }
    }
    if (keys && dragging.empty() && !AnyTextFocused()) {
        for (int vk : st.keyDowns)
            if (vk == VK_LEFT || vk == VK_RIGHT) value += vk == VK_LEFT ? -step : step;
        value += st.wheel * step;
    }
    value = std::clamp(value, min, max);
    bool lit = !dim && (hover || dragging == id);
    float th = std::max(2.0f, h * 0.16f), ty = y + (h - th) * 0.5f, at = place(value);
    g.Rect(lo, ty, span, th, kSaLine);                                          // the track
    g.Rect(lo, ty, at - lo, th, dim ? kSaSlate : kSaBlue);                      // up to the knob
    if (mark >= min && mark <= max) g.Rect(place(mark) - s, y + h * 0.2f, 2 * s, h * 0.6f, kSaMuted);
    g.Rect(at - kw * 0.5f, y + h * 0.1f, kw, h * 0.8f, dim ? 0xFF3A4450 : lit ? kSaBlue : 0xFFC8D0DA);  // the knob
    g.RectOutline(at - kw * 0.5f, y + h * 0.1f, kw, h * 0.8f, 0xFF000000, std::max(1.0f, s));
    return value != was;
}

void DrawCursor() {
    auto& g = Gfx();
    auto& st = In().State();
    float s = std::max(1.0f, g.Scale());
    float x = st.mouseX, y = st.mouseY;
    // simple arrow made of rectangles
    for (int i = 0; i < 14; ++i) {
        float len = (float)(i < 10 ? i + 1 : 14 - i) * s;
        g.Rect(x, y + i * s, len + 2 * s, s, 0xFF000000);
        g.Rect(x + s, y + i * s, std::max(0.0f, len - s), s, 0xFFFFFFFF);
    }
}

}  // namespace coop::ui::w
