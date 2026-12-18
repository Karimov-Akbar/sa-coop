#include "widgets/chrome/Chrome.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "shared/lib/i18n/Lang.h"

namespace coop::launcher::widgets {

using namespace gfx;

void Screen(ui::Ui& ui, std::wstring_view title, Pic art, std::wstring_view hint) {
    float aspect = ui.g.Aspect(art);
    float w = 384, h = w / aspect;
    ui.g.Picture(art, ui.W - w, 0, w, h);
    ui.g.Text(style::kTitle, 60, 42, title, colour::kSelected, Edge::Thin);
    ui.hint.assign(hint);
}

float Status(ui::Ui& ui, float x, float y, float w, std::wstring_view left, Colour leftColour, std::wstring_view right,
             float progress) {
    auto& g = ui.g;
    // the label keeps clear of the right one and wraps upwards: the bar stays on the line of «Начать игру»
    float avail = w - (right.empty() ? 0 : g.Width(style::kLabel, right) + 16);
    float top = y - (g.Wrapped(style::kLabel, x, y, avail, left, leftColour, false) - g.LineHeight(style::kLabel));
    g.Wrapped(style::kLabel, x, top, avail, left, leftColour);
    g.Text(style::kLabel, x + w, y, right, colour::kNormal, Edge::None, Align::Right);
    float by = y + kStatusHeight - 15;
    g.Fill(x, by, w, 15, colour::kBlack);  // the game's bar: a black frame of 2u, the empty part grey
    g.Fill(x + 3, by + 3, w - 6, 9, colour::kBar);
    if (progress > 0) g.Fill(x + 3, by + 3, (w - 6) * (progress > 1 ? 1 : progress), 9, colour::kGray);
    return top;
}

std::wstring Fit(ui::Ui& ui, const Style& s, std::wstring text, float maxW, bool front) {
    return ui.g.Fit(s, std::move(text), maxW, front);
}

bool News(ui::Ui& ui, float x, float y, float w, std::wstring_view title, const std::vector<std::wstring>& items) {
    auto& g = ui.g;
    g.Text(style::kCard, x, y, title, colour::kGray);
    y += g.LineHeight(style::kCard) + 9.5f;
    std::wstring list;
    for (size_t i = 0; i < items.size() && i < 6; ++i) list += (i ? L"\n• " : L"• ") + items[i];
    // the list stands a little right of its title, as in the design of the main screen (10.12)
    if (!list.empty()) y += g.Wrapped(style::kBody, x + 5, y, w - 5, list, colour::kGray) + 10;
    return ui.Link(TR(L"Все обновления", L"All updates"), x, y);
}

float Note(ui::Ui& ui, float x, float y, float w, std::wstring_view title, std::wstring_view text) {
    auto& g = ui.g;
    g.Text(style::kLabel, x, y, title, colour::kSelected);
    float h = g.LineHeight(style::kLabel) + 6;
    h += g.Wrapped(style::kBody, x, y + h, w, text, colour::kGray);
    return h;
}

namespace {
constexpr float kRowGap = 48;  // between a row's label and its value at their longest
float RowWidth(ui::Ui& ui, std::wstring_view label, std::wstring_view value) {
    return ui.g.Width(style::kItem, label) + ui.g.Width(style::kItem, value) + 120 + kRowGap;
}
}  // namespace

namespace {
// a list at x=30 ends its values before the screen's picture (384 wide in the top right corner): Ui::Row cuts a value
// that does not fit then
float Capped(ui::Ui& ui, float w) { return std::ceil(std::min(w, ui.W - 384 - 16 - 30 + 60)); }
}  // namespace

float RowsWidth(ui::Ui& ui, std::initializer_list<std::pair<std::wstring_view, std::wstring_view>> rows) {
    float w = 640;
    for (auto& [label, value] : rows) w = std::max(w, RowWidth(ui, label, value));
    return Capped(ui, w);
}

float RowsWidth(ui::Ui& ui, const std::vector<std::pair<std::wstring, std::wstring>>& rows) {
    float w = 640;
    for (auto& [label, value] : rows) w = std::max(w, RowWidth(ui, label, value));
    return Capped(ui, w);
}

void NoteBeside(ui::Ui& ui, float listX, float listW, float listBottom, std::wstring_view title, std::wstring_view text) {
    // beside the list under the picture; under it only when there is no room, as it may run into the items below
    float x = listX + listW + 40, room = ui.W - 40 - x;
    if (room >= 240) Note(ui, x, 420, std::min(470.0f, room), title, text);
    else Note(ui, 90, listBottom + 24, 640, title, text);
}

float ValueRoom(ui::Ui& ui, float x, std::wstring_view label) {
    // the screen's picture is 384 wide in the top right corner; the value ends where the row's label, value and gaps
    // (RowWidth: 60 before the label, kRowGap and 60 after the value) put it
    return ui.W - 384 - 16 - x - ui.g.Width(style::kItem, label) - 60 - kRowGap;
}

}  // namespace coop::launcher::widgets
