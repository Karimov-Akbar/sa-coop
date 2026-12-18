#include "app/router/Router.h"

#include <windows.h>

namespace coop::launcher::app {

void Router::Open(ui::PageId first) {
    m_stack.clear();
    Push(first);
}

void Router::Push(ui::PageId id) {
    auto page = MakePage(id);
    int focus = page->FirstFocus();
    m_stack.push_back({std::move(page), focus});
    m_lastCount = 0;
}

bool Router::Busy() const { return !m_stack.empty() && m_stack.back().page->Busy(); }

bool Router::Frame(ui::Ui& ui, const ui::Input& given) {
    m_command = ui::Window::None;
    if (m_stack.empty()) return false;
    ui::Input in = given;
    int focus = m_stack.back().focus;
    bool capturing = m_stack.back().page->Capturing();
    // The mouse picks its item before the pass, from the last pass's rectangles of this page (the layout is the same):
    // decided in the middle of the pass, the items drawn before the new one kept the old focus lit (09.12)
    bool picked = in.moved && m_lastCount > 0 && !capturing;
    if (picked) {
        int hot = ui.HotIndexAt(in.mx, in.my);
        if (hot >= 0 && hot != focus) focus = hot, ui::Play(ui::Sound::Highlight);
    }
    // the keyboard walks the items of the last pass; in a text field up and down still leave it
    if (!capturing && (in.key == VK_UP || in.key == VK_DOWN || in.key == VK_TAB) && m_lastCount > 0) {
        bool up = in.key == VK_UP || (in.key == VK_TAB && in.ctrl);
        focus = (focus + (up ? -1 : 1) + m_lastCount) % m_lastCount;
        ui::Play(ui::Sound::Highlight);
        in.key = 0;
    }
    bool escape = !capturing && in.key == VK_ESCAPE;
    if (escape) in.key = 0;

    ui.Begin(in, focus, picked, capturing);  // a key being set: the cross stays on its row (09.12 it went with the mouse)
    ui.root = m_stack.size() == 1;
    m_stack.back().page->Frame(ui);
    m_command = ui.Controls();  // over the page, as the window's own buttons
    if (ui.Requested() != ui::Window::None) m_command = ui.Requested();
    ui.End();

    if (in.moved && ui.Focus() != focus) ui::Play(ui::Sound::Highlight);  // a layout that moved (Ui::Take)
    int count = ui.Count();
    m_stack.back().focus = count > 0 && ui.Focus() >= count ? count - 1 : ui.Focus();
    m_lastCount = count;

    ui::PageId next;
    if (ui.WantsGo(next)) {
        if (ui.WantsOpen()) m_stack.clear();
        Push(next);
        return true;
    }
    if ((ui.WantsBack() || escape) && m_stack.size() > 1) {
        ui::Play(ui::Sound::Back);
        m_stack.pop_back();
        m_stack.back().page->Shown();
        m_lastCount = 0;
        return true;
    }
    return ui.WantsAgain();
}

}  // namespace coop::launcher::app
