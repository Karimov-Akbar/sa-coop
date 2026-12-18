#pragma once
#include <memory>
#include <vector>

#include "shared/ui/Page.h"

namespace coop::launcher::app {

// The stack of screens: Esc and «Назад» go one down, and the page below gets its cursor back where it was.
class Router {
public:
    void Open(ui::PageId first);
    void Push(ui::PageId page);  // over the page shown now
    // one pass of the top page; true when the window must be drawn again at once (a page changed)
    bool Frame(ui::Ui& ui, const ui::Input& in);
    bool Busy() const;
    uint64_t FrameAt() const { return m_stack.empty() ? 0 : m_stack.back().page->FrameAt(); }
    ui::Window Command() const { return m_command; }
    // the window asks between passes: is the mouse over something else than in the last pass
    int LastHotAt(const ui::Ui& ui, float x, float y) const { return ui.HotIndexAt(x, y); }
    int Focus() const { return m_stack.empty() ? 0 : m_stack.back().focus; }

private:
    struct Entry {
        std::unique_ptr<ui::Page> page;
        int focus = 0;
    };
    std::vector<Entry> m_stack;
    int m_lastCount = 0;
    ui::Window m_command = ui::Window::None;
};

std::unique_ptr<ui::Page> MakePage(ui::PageId id);

}  // namespace coop::launcher::app
