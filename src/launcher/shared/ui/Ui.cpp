#include "shared/ui/Ui.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace coop::launcher::ui {

using namespace gfx;

namespace {
constexpr float kItemH = 45.4f;   // 30u: the height of a menu item
constexpr float kPad = 60.0f;     // 40u: where the label starts, the cross stands left of it
constexpr float kLabelY = 9.0f;   // the label's line box inside the item
constexpr float kValueGap = 48.0f;  // between a row's label and its value at their longest (as widgets::RowsWidth)

Colour Faded(Colour c, bool enabled) { return enabled ? c : (c & 0x00FFFFFF) | 0x80000000; }
bool CaretOn() { return (GetTickCount() / 530) % 2 == 0; }
}  // namespace

void Ui::Begin(const Input& in, int focus, bool hoverPicked, bool frozen) {
    m_in = in;
    m_focus = focus;
    m_hoverPicked = hoverPicked;
    m_frozen = frozen;
    m_count = 0;
    m_typing = false;
    m_hot.clear();
    m_hotIndex.clear();
    m_within = {};
    m_goSet = m_back = m_again = m_open = false;
    m_request = Window::None;
    hint.clear();
}

void Ui::End() {
    if (!hint.empty()) g.Text(style::kHelper, W - 45, H - 15 - g.LineHeight(style::kHelper), hint, colour::kWhite, Edge::None, Align::Right);
}

void Ui::Within(const Rect& r) {
    m_within = r;
    if (r.w > 0) g.Clip(r.x, r.y, r.w, r.h);
    else g.Unclip();
}

int Ui::Take(const Rect& r) {
    int idx = m_count++;
    Rect shown = r;
    if (m_within.w > 0) {
        shown.x = std::max(r.x, m_within.x), shown.y = std::max(r.y, m_within.y);
        shown.w = std::min(r.x + r.w, m_within.x + m_within.w) - shown.x;
        shown.h = std::min(r.y + r.h, m_within.y + m_within.h) - shown.y;
    }
    m_hot.push_back(shown);
    m_hotIndex.push_back(idx);
    // The mouse focuses what it is over, as on the site. The router sets that before the pass from the last pass's
    // rectangles; a layout that moved since gets it here, and one more pass, so an item drawn before this one does not
    // stay lit with the old focus (09.12: two crosses at once).
    if (m_in.moved && !m_hoverPicked && !m_frozen && Hover(r) && idx != m_focus) m_focus = idx, m_again = true;
    return idx;
}

int Ui::HotIndexAt(float x, float y) const {
    for (size_t i = m_hot.size(); i-- > 0;)
        if (m_hot[i].Has(x, y)) return m_hotIndex[i];
    return -1;
}

Window Ui::ControlAt(float x, float y) const {
    if (m_min.Has(x, y)) return Window::Minimize;
    if (m_close.Has(x, y)) return Window::Close;
    return Window::None;
}

float Ui::ItemWidth(std::wstring_view label) const { return kPad + g.Width(style::kItem, label); }

bool Ui::Item(std::wstring_view label, float x, float y, bool enabled, bool selected) {
    Rect r{x, y, ItemWidth(label), kItemH};
    int idx = Take(r);
    bool focused = idx == m_focus;
    bool lit = enabled && (focused || selected);
    if (lit) g.Picture(Pic::Cross, x, y, 48, 78);
    g.Text(style::kItem, x + kPad, y + kLabelY, label, Faded(lit ? colour::kSelected : colour::kNormal, enabled), Edge::Bold);
    bool chosen = enabled && ((m_in.click && Hover(r)) || (focused && m_in.key == VK_RETURN));
    if (chosen) Play(Sound::Select), m_again = true;
    return chosen;
}

int Ui::Row(std::wstring_view label, std::wstring_view value, float x, float y, float width, Colour valueColour) {
    Rect r{x, y, width, kItemH};
    int idx = Take(r);
    bool focused = idx == m_focus;
    if (focused) g.Picture(Pic::Cross, x, y, 48, 78);
    Colour c = focused ? colour::kSelected : colour::kNormal;
    // A value never runs onto the label (a key being set, a long microphone's name, 09.12). One with too little room is
    // drawn smaller, then both of them, and only what is too long even so is cut (21.12: words cut with "..." where some
    // languages are longer).
    const float room = width - 2 * kPad - kValueGap, labelW = g.Width(style::kItem, label), valueW = g.Width(style::kItem, value);
    float kl = 1, kv = valueW > 0 ? std::clamp((room - labelW) / valueW, 0.7f, 1.0f) : 1;
    if (labelW + valueW * kv > room) kl = kv = std::max(0.6f, room / (labelW + valueW));
    auto smaller = [](float k) {
        Style s = style::kItem;
        s.size = k < 1 ? std::floor(s.size * k * 2) / 2 : s.size;  // half pixels: a font is kept for every size
        return s;
    };
    const Style ls = smaller(kl), vs = smaller(kv);
    const float mid = y + kLabelY + g.LineHeight(style::kItem) / 2;
    g.Text(ls, x + kPad, mid - g.LineHeight(ls) / 2, label, c, Edge::Bold);
    g.Text(vs, x + width - kPad, mid - g.LineHeight(vs) / 2, g.Fit(vs, std::wstring(value), room - g.Width(ls, label)),
           valueColour ? valueColour : c, Edge::Bold, Align::Right);
    int change = 0;
    if (m_in.click && Hover(r)) change = 2;
    else if (focused && m_in.key == VK_LEFT) change = -1;
    else if (focused && m_in.key == VK_RIGHT) change = 1;
    else if (focused && m_in.key == VK_RETURN) change = 2;
    // The row was drawn with the value before the change: the page draws again at once with the new one (09.12: a
    // value seemed to stay or to come back, and the next click turned it back)
    if (change) Play(Sound::Select), m_again = true;  // arrows sound as Enter and a click do
    return change;
}

bool Ui::Link(std::wstring_view text, float x, float y, Align align) {
    float w = g.Width(style::kSmall, text);
    float left = align == Align::Left ? x : align == Align::Center ? x - w / 2 : x - w;
    Rect r{left - 6, y - 4, w + 12, g.LineHeight(style::kSmall) + 8};
    int idx = Take(r);
    bool focused = idx == m_focus;
    g.Text(style::kSmall, left, y, text, focused ? colour::kSelected : colour::kNormal, Edge::Bold);
    bool chosen = (m_in.click && Hover(r)) || (focused && m_in.key == VK_RETURN);
    if (chosen) Play(Sound::Select), m_again = true;
    return chosen;
}

bool Ui::Field(std::wstring_view label, std::wstring& value, float x, float y, float width, size_t maxLen,
               std::wstring_view placeholder) {
    const float labelH = g.LineHeight(style::kLabel), lineH = g.LineHeight(style::kInput);
    Rect r{x, y, width, labelH + 6 + lineH + 9};
    int idx = Take(r);
    bool focused = idx == m_focus;
    bool enter = false;
    if (focused) {
        m_typing = true;
        size_t was = value.size();
        for (wchar_t ch : m_in.typed)
            if (ch >= 32 && ch != 127 && value.size() < maxLen) value += ch;
        if (m_in.key == VK_BACK && !value.empty()) {
            if (m_in.ctrl) value.clear();
            else value.pop_back();
        }
        if (value.size() != was) m_again = true;  // what the page shows of it before this field
        enter = m_in.key == VK_RETURN;
    }
    Colour c = focused ? colour::kSelected : colour::kNormal;
    g.Text(style::kLabel, x, y, label, c);
    float ty = y + labelH + 6;
    // a long value shows its end while it is typed in, where the caret is, else its start (an invite link is known by it)
    g.Clip(x, ty, width, lineH);
    float tw = g.Width(style::kInput, value);
    float tx = focused && tw > width - 14 ? x + width - 14 - tw : x;
    if (value.empty() && !placeholder.empty()) g.Text(style::kInput, x, ty, placeholder, colour::kDim);
    else g.Text(style::kInput, tx, ty, value, colour::kWhite);
    g.Unclip();
    if (focused && CaretOn()) g.Fill(std::min(tx + tw, x + width - 13) + 2, ty + lineH - 6, 11, 3, colour::kSelected);
    g.Fill(x, ty + lineH + 6, width, 3, c);
    if (enter) Play(Sound::Select), m_again = true;
    return enter;
}

bool Ui::RowField(std::wstring_view label, std::wstring& value, float x, float y, float width, size_t maxLen,
                  std::wstring_view empty) {
    Rect r{x, y, width, kItemH};
    int idx = Take(r);
    bool focused = idx == m_focus;
    bool enter = false;
    if (focused) {
        m_typing = true;
        size_t was = value.size();
        for (wchar_t ch : m_in.typed)
            if (ch >= 32 && ch != 127 && value.size() < maxLen) value += ch;
        if (m_in.key == VK_BACK && !value.empty()) {
            if (m_in.ctrl) value.clear();
            else value.pop_back();
        }
        if (value.size() != was) m_again = true;
        enter = m_in.key == VK_RETURN;
    }
    if (focused) g.Picture(Pic::Cross, x, y, 48, 78);
    Colour c = focused ? colour::kSelected : colour::kNormal;
    g.Text(style::kItem, x + kPad, y + kLabelY, label, c, Edge::Bold);
    // the value in the text face: a nickname and a password keep their case, which the menu face has not. A long one
    // shows its end, where the caret is, and stays right of the label
    const float right = x + width - kPad, lineH = g.LineHeight(style::kInput), ty = y + (kItemH - lineH) / 2 + 2;
    const float left = x + kPad + g.Width(style::kItem, label) + kValueGap;
    if (value.empty() && !focused) {
        g.Text(style::kItem, right, y + kLabelY, empty, c, Edge::Bold, Align::Right);
    } else {
        g.Clip(left, y, right - left, kItemH);
        g.Text(style::kInput, right - (focused ? 16 : 0), ty, value, colour::kWhite, Edge::Thin, Align::Right);
        g.Unclip();
    }
    if (focused && CaretOn()) g.Fill(right - 11, ty + lineH - 6, 11, 3, colour::kSelected);
    if (m_in.click && Hover(r)) Play(Sound::Select);
    if (enter) Play(Sound::Select), m_again = true;
    return enter;
}

bool Ui::Bars(std::wstring_view label, float& level, float x, float y, float width) {
    Rect r{x, y, width, kItemH};
    int idx = Take(r);
    bool focused = idx == m_focus;
    if (focused) g.Picture(Pic::Cross, x, y, 48, 78);
    Colour c = focused ? colour::kSelected : colour::kNormal;
    g.Text(style::kItem, x + kPad, y + kLabelY, label, c, Edge::Bold);
    // the game's bars (u = 1.5 px): sixteen of 3u, rising from 4u to 19u, on a pitch of 100u / 16
    constexpr float kU = 1.5f, kPitch = 100 * kU / 16;
    const float bx = x + width - kPad - BarsWidth(), bottom = y + kItemH / 2 + 15;
    int lit = (int)(level * 16 + 0.5f);
    for (int i = 0; i < 16; ++i) {
        float h = (4 + i) * kU, left = bx + i * kPitch;
        g.Fill(left + 1.5f, bottom - h + 1.5f, 3 * kU, h, colour::kBlack);  // the game's shadow under each bar
        g.Fill(left, bottom - h, 3 * kU, h, i < lit ? colour::kSelected : colour::kNormal);
    }
    int was = lit;
    Rect bars{bx - 6, y, BarsWidth() + 12, kItemH};
    if (m_in.click && Hover(bars)) lit = std::clamp((int)((m_in.mx - bx) / kPitch) + 1, 0, 16);
    else if (focused && m_in.key == VK_LEFT) lit = std::max(0, lit - 1);
    else if (focused && m_in.key == VK_RIGHT) lit = std::min(16, lit + 1);
    if (lit == was) return false;
    level = lit / 16.0f;
    Play(Sound::Select);
    m_again = true;  // the bars were drawn at the old level
    return true;
}

bool Ui::Option(std::wstring_view label, std::wstring_view desc, float x, float y, Colour descColour) {
    float w = std::max(ItemWidth(label), kPad + g.Width(style::kBody, desc));
    Rect r{x, y, w, kItemH + g.LineHeight(style::kBody)};
    int idx = Take(r);
    bool focused = idx == m_focus;
    if (focused) g.Picture(Pic::Cross, x, y, 48, 78);
    g.Text(style::kItem, x + kPad, y + kLabelY, label, focused ? colour::kSelected : colour::kNormal, Edge::Bold);
    g.Text(style::kBody, x + kPad, y + kItemH, desc, descColour);
    bool chosen = (m_in.click && Hover(r)) || (focused && m_in.key == VK_RETURN);
    if (chosen) Play(Sound::Select), m_again = true;
    return chosen;
}

bool Ui::Area(const Rect& r, bool focusable) {
    bool chosen = m_in.click && Hover(r);
    if (focusable) {
        int idx = Take(r);
        chosen |= idx == m_focus && m_in.key == VK_RETURN;
    } else {
        m_hot.push_back(r);
        m_hotIndex.push_back(-1);
    }
    if (chosen) m_again = true;
    return chosen;
}

Window Ui::Controls() {
    // the window has no frame of Windows: its buttons are the game's, light blue with the black edge. Places and the
    // cross's size as in the final design of the main screen (10.12)
    m_min = {W - 114, 14, 40, 36};
    m_close = {W - 70, 16, 40, 36};
    bool overMin = Hover(m_min), overClose = Hover(m_close);
    for (auto [r, over, close] : {std::tuple{m_min, overMin, false}, std::tuple{m_close, overClose, true}}) {
        Colour c = over ? colour::kWhite : colour::kSelected;
        float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        if (!close) {
            g.Fill(cx - 8.5f, cy + 4.5f, 17, 6, colour::kBlack);
            g.Fill(cx - 7, cy + 6, 14, 3, c);
        } else {
            g.Line(cx - 6, cy - 6, cx + 6, cy + 6, 5.4f, colour::kBlack);
            g.Line(cx + 6, cy - 6, cx - 6, cy + 6, 5.4f, colour::kBlack);
            g.Line(cx - 5.2f, cy - 5.2f, cx + 5.2f, cy + 5.2f, 3.2f, c);
            g.Line(cx + 5.2f, cy - 5.2f, cx - 5.2f, cy + 5.2f, 3.2f, c);
        }
    }
    if (m_in.click && overMin) return Window::Minimize;
    if (m_in.click && overClose) return Window::Close;
    return Window::None;
}

}  // namespace coop::launcher::ui
