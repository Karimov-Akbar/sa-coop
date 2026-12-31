#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace coop::ui {

class Chat {
public:
    // text: UTF-8, may contain colour codes {RRGGBB}; argb: base colour.
    void Add(const std::string& text, uint32_t argb = 0xFFFFFFFF);
    void AddSystem(const std::string& text) { Add(text, 0xFFFFC864); }
    void AddError(const std::string& text) { Add(text, 0xFFFF6464); }

    void Open();
    void Close();
    bool IsOpen() const { return m_open; }
#ifdef COOP_TESTBOT
    int TestLineCount() const { return (int)m_lines.size(); }
    std::wstring TestLastLine() const { return m_lines.empty() ? std::wstring() : m_lines.back().text; }
    uint32_t TestLastColor() const { return m_lines.empty() ? 0u : m_lines.back().color; }
#endif

    // Feeds per-frame input while open. Returns true if the chat should close.
    void ProcessInput();
    void Render();

    std::function<void(const std::string& utf8)> onSubmit;

private:
    struct Line {
        std::wstring text;
        uint32_t color;
        uint64_t time;
    };
    std::deque<Line> m_lines;
    std::wstring m_input;
    size_t m_cursor = 0;
    std::vector<std::wstring> m_history;
    int m_histPos = -1;
    int m_scroll = 0;
    bool m_open = false;
    uint64_t m_openTime = 0;
};

Chat& TheChat();

}  // namespace coop::ui
