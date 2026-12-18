#pragma once
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shared/ui/Ui.h"

namespace coop::launcher::widgets {

// A screen of the game menu, as the site draws it: its picture in the top right corner and the gothic title.
void Screen(ui::Ui& ui, std::wstring_view title, gfx::Pic art, std::wstring_view hint);

// The loading bar with its two labels (the «Status» component): progress 0..1, or below 0 for an empty bar. A left label
// too long for the bar (an error) wraps upwards; returns the top of the label, where a link above it may go.
float Status(ui::Ui& ui, float x, float y, float w, std::wstring_view left, gfx::Colour leftColour, std::wstring_view right,
             float progress);

// How wide the value of a row at x with this label may be so that the row ends before the screen's picture (09.12: a
// save's title and a folder's name ran under it)
float ValueRoom(ui::Ui& ui, float x, std::wstring_view label);

// The text cut to maxW with "..." (the game's fonts have no ellipsis); front: cut from the start (a path keeps its end)
std::wstring Fit(ui::Ui& ui, const gfx::Style& s, std::wstring text, float maxW, bool front = false);
constexpr float kStatusHeight = 41;

// What is new in a version: a title, the items as a list and the link to all updates; true when the link is chosen.
bool News(ui::Ui& ui, float x, float y, float w, std::wstring_view title, const std::vector<std::wstring>& items);

// The rows of a list are one width: the longest label and value with a gap, never under the kit's 640.
float RowsWidth(ui::Ui& ui, std::initializer_list<std::pair<std::wstring_view, std::wstring_view>> rows);
float RowsWidth(ui::Ui& ui, const std::vector<std::pair<std::wstring, std::wstring>>& rows);

// A titled note in the corner, as the game's help box; returns its height.
float Note(ui::Ui& ui, float x, float y, float w, std::wstring_view title, std::wstring_view text);
// The note right of a list of rows when the screen has room for it there (under the art), under the list otherwise.
void NoteBeside(ui::Ui& ui, float listX, float listW, float listBottom, std::wstring_view title, std::wstring_view text);

}  // namespace coop::launcher::widgets
