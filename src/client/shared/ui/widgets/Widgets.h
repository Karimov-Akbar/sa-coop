#pragma once
// Tiny immediate-mode widgets for the co-op menus (mouse + keyboard), drawn in the style of the game's own menus:
// black panels, light blue for the selected item, slate blue for the rest.
#include <cstdint>
#include <string>

namespace coop::ui::w {

// the game's frontend palette
constexpr uint32_t kSaBlue = 0xFFACCBF1;   // selected item, titles
constexpr uint32_t kSaSlate = 0xFF4A5A6B;  // other items
constexpr uint32_t kSaMuted = 0xFF8D9CAD;  // captions and hints (a lighter slate for small text)
constexpr uint32_t kSaGreen = 0xFF5FA04E;  // the money green, lifted for text on black
constexpr uint32_t kSaRed = 0xFFC8282D;    // a little brighter than the health bar, for text on black
constexpr uint32_t kSaLine = 0xFF26303B;   // separators, field borders

void BeginFrame();  // call once per frame before widgets
void EndFrame();

// Returns the y where the content starts (below the title).
float Panel(float x, float y, float w, float h, const char* asciiTitle);
void Label(float x, float y, const std::string& utf8, uint32_t argb = 0xFFE0E0E0, bool small = false);
// A menu item (text, no box). lit = drawn as the selected item, big = the large menu font. Returns true when clicked.
bool Button(const char* id, float x, float y, float w, float h, const std::string& label, bool enabled = true,
            bool lit = false, bool big = false);
bool Tab(const char* id, float x, float y, float w, float h, const std::string& label, bool active, bool small = false);
// Single-line text box. Returns true when Enter was pressed inside it.
bool TextBox(const char* id, float x, float y, float w, float h, std::wstring& value, size_t maxLen,
             bool password = false, bool digitsOnly = false, const char* placeholder = nullptr);
// "< text >" selector. Returns -1/+1 when an arrow was clicked, 0 otherwise.
int Selector(const char* id, float x, float y, float w, float h, const std::string& text);
bool Checkbox(const char* id, float x, float y, const std::string& label, bool& value);
// A slider in (x, y, w, h): a long track and a big knob, min to max in steps of step. A press anywhere on the track puts the
// knob there and drags it while the button is held, the value changing as it moves; the wheel and the left and right
// arrows move it a step while keys (the caller's area under the cursor). mark: a value with a tick on the track (none:
// below min); dim: drawn greyed, still working. Returns true when the value changed.
bool Slider(const char* id, float x, float y, float w, float h, int& value, int min, int max, int step, bool keys,
            int mark = -1, bool dim = false);

void SetFocus(const char* id);
bool AnyTextFocused();
void DrawCursor();
std::wstring ClipboardText();

}  // namespace coop::ui::w
