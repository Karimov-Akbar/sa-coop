#include "pages/updates/UpdatesPage.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/release/Releases.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/shell/Shell.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

constexpr float kLeft = 90, kText = 736;         // the notes' column, as wide as the site's
constexpr float kRowX = 30, kRowW = kText + 120;  // a version's row: its date ends where the text does
constexpr float kIndent = 20;                    // an item's text stands right of its dot
constexpr float kCodePad = 5;                    // the grey box of `code` around its text

std::wstring Day(const std::string& iso) {  // 2026-12-04 -> 04.12.2026, in English Dec 4, 2026, in Chinese as it is
    int month = iso.size() == 10 ? atoi(iso.c_str() + 5) : 0;
    if (month < 1 || month > 12 || i18n::Current() == i18n::Lang::Zh) return Utf8ToWide(iso);
    std::string year = iso.substr(0, 4), day = iso.substr(8);
    if (i18n::Current() != i18n::Lang::En) return Utf8ToWide(day + "." + iso.substr(5, 2) + "." + year);
    return Utf8ToWide(std::string("JanFebMarAprMayJunJulAugSepOctNovDec").substr((month - 1) * 3, 3) + " " + std::to_string(atoi(day.c_str())) +
                      ", " + year);
}

// The text of one version as the site shows it, set in lines once: its lists under their headings, the **title** of an
// item and `code` in the menu's light blue
class Notes {
public:
    float height = 0;

    void Set(Painter& g, const release::Release& r, bool installed) {
        if (m_set && m_of == r && m_installed == installed) return;
        m_of = r, m_installed = installed, m_set = true;
        m_lines.clear();
        height = 6;
        if (installed) Plain(TR(L"Эта версия установлена у вас.", L"This is the version you have."), colour::kSelected);
        const auto& notes = r.Notes(i18n::Current() != i18n::Lang::Ru);
        if (notes.empty()) Plain(TR(L"Список изменений есть на странице версии.",
                                    L"The list of changes is on the version's page."), colour::kDim);
        for (const release::Section& s : notes) {
            height += 8;
            m_lines.push_back({height, false, {{0, 0, Utf8ToWide(s.title), Look::Heading}}});
            height += g.LineHeight(style::kLabel) + 10;
            for (const std::string& item : s.items) Item(g, Utf8ToWide(item));
            height += 6;
        }
    }

    // from y down; only the lines between top and bottom
    void Draw(Painter& g, float y, float top, float bottom) const {
        const float lh = g.LineHeight(style::kBody);
        for (const Line& l : m_lines) {
            float at = y + l.y;
            if (at + lh < top || at > bottom) continue;
            if (l.dot) g.Dot(kLeft + 7, at + lh / 2, 2, colour::kGray);
            for (const Piece& p : l.pieces) {
                if (p.look == Look::Heading) {
                    g.Text(style::kLabel, kLeft, at, p.text, colour::kSelected);
                    continue;
                }
                if (p.look == Look::Code) g.Fill(kLeft + p.x - kCodePad, at + 2, p.w + 2 * kCodePad, lh - 4, 0x1FFFFFFF);
                g.Text(style::kBody, kLeft + p.x, at, p.text,
                       p.look == Look::Text ? colour::kGray : p.look == Look::Dim ? colour::kDim : colour::kSelected);
            }
        }
    }

private:
    enum class Look { Text, Title, Code, Heading, Dim };
    struct Piece {
        float x, w;
        std::wstring text;
        Look look;
    };
    struct Line {
        float y;
        bool dot;
        std::vector<Piece> pieces;
    };

    void Plain(const wchar_t* text, Colour c) {
        m_lines.push_back({height, false, {{0, 0, text, c == colour::kDim ? Look::Dim : Look::Title}}});
        height += Gfx().LineHeight(style::kBody) + 6;
    }

    // Words over lines no wider than the column. A word may be of several pieces («`[voice]`,»), they stay together.
    void Item(Painter& g, const std::wstring& s) {
        const float gap = g.Width(style::kBody, L" ");
        m_lines.push_back({height, true, {}});
        float x = kIndent;  // where the line ends so far
        std::vector<Piece> word;
        std::wstring text;
        bool title = false, code = false;
        auto cut = [&] {
            if (text.empty()) return;
            Look look = code ? Look::Code : title ? Look::Title : Look::Text;
            word.push_back({0, g.Width(style::kBody, text), text, look});
            text.clear();
        };
        auto place = [&] {
            float w = 0;
            for (const Piece& p : word) w += p.w + (p.look == Look::Code ? 2 * kCodePad : 0);
            if (x > kIndent && x + gap + w > kText) {
                height += g.LineHeight(style::kBody);
                m_lines.push_back({height, false, {}});
                x = kIndent;
            }
            std::vector<Piece>& line = m_lines.back().pieces;
            bool first = x > kIndent;  // a space stands before the word's first piece
            for (Piece& p : word) {
                if (first && !line.empty() && line.back().look == p.look) {  // one run of one look is drawn at once
                    Piece& run = line.back();
                    run.text += L" " + p.text, run.w += gap + p.w;
                    x = run.x + run.w + (run.look == Look::Code ? kCodePad : 0);
                } else {
                    if (first) x += gap;
                    if (p.look == Look::Code) x += kCodePad;
                    p.x = x, x += p.w + (p.look == Look::Code ? kCodePad : 0);
                    line.push_back(std::move(p));
                }
                first = false;
            }
            word.clear();
        };
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == L'`') {
                cut(), code = !code;
            } else if (!code && s.compare(i, 2, L"**") == 0) {
                cut(), title = !title, ++i;
            } else if (s[i] == L' ') {
                cut();
                if (!word.empty()) place();
            } else {
                text += s[i];
            }
        }
        cut();
        if (!word.empty()) place();
        height += g.LineHeight(style::kBody) + 4;
    }

    release::Release m_of;
    bool m_installed = false, m_set = false;
    std::vector<Line> m_lines;
};

// The releases as the game's list of saves, newest first; the open one shows its whole text under it (the site's
// «Обновления»). The list is GitHub's, so a new version comes into it by itself.
class Updates : public ui::Page {
public:
    Updates() { release::Fetch(); }
    bool Busy() const override { return release::Status() == release::State::Loading; }
    uint64_t FrameAt() const override { return m_at == m_to ? 0 : GetTickCount64() + 15; }

    void Frame(ui::Ui& ui) override {
        auto& g = ui.g;
        widgets::Screen(ui, TR(L"Обновления", L"Updates"), Pic::Back2, L"");
        const auto& all = release::All();
        if (all.empty()) {
            bool loading = release::Status() == release::State::Loading;
            g.Text(style::kBody, kLeft, 150,
                   loading ? TR(L"Загружаем список версий...",
                                L"Loading the list of versions...") : TR(L"Нет связи с GitHub.", L"No connection to GitHub."),
                   loading ? colour::kDim : colour::kError);
            if (!loading && ui.Link(TR(L"Повторить", L"Try again"), kLeft, 184)) release::Fetch();
        } else {
            List(ui, all);
        }
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
    }

private:
    void List(ui::Ui& ui, const std::vector<release::Release>& all) {
        auto& g = ui.g;
        const float top = 128, bottom = ui.H - 124, view = bottom - top, row = ui.ItemHeight();
        const int count = (int)all.size();
        if (m_open >= count) m_open = -1;
        float body = 0;  // the open version's text with its link
        if (m_open >= 0) {
            m_notes.Set(g, all[m_open], all[m_open].version == game::Current().mod);
            body = m_notes.height + 6 + g.LineHeight(style::kSmall) + 24;
        }
        auto rowY = [&](int i) { return i * row + (m_open >= 0 && i > m_open ? body : 0); };
        const float most = std::max(0.0f, rowY(count - 1) + row + (m_open == count - 1 ? body : 0) - view);

        // the wheel and the keys move the list, a focus moved by the keyboard brings its row into sight
        const ui::Input& in = ui.In();
        float to = m_to - in.wheel * 90;
        if (in.key == VK_NEXT) to += view - row;
        if (in.key == VK_PRIOR) to -= view - row;
        if (in.key == VK_HOME) to = 0;
        if (in.key == VK_END) to = most;
        const float linkY = m_open >= 0 ? rowY(m_open) + row + m_notes.height + 6 : 0;
        int focus = ui.Focus();
        if (focus != m_focus && !in.moved && (focus < count || (focus == count && m_open >= 0))) {
            float y = focus < count ? rowY(focus) : linkY;
            to = std::clamp(to, y + 2 * row - view, y - row);  // clear of the fades
        }
        m_focus = focus;
        m_to = std::clamp(to, 0.0f, most);
        uint64_t now = GetTickCount64();
        m_at += (m_to - m_at) * (1 - std::exp((float)(m_since - (int64_t)now) / 60.0f));
        if (std::fabs(m_to - m_at) < 0.5f) m_at = m_to;
        m_since = (int64_t)now;

        int chosen = -1;
        ui.Within({0, top, kRowX + kRowW, view});
        for (int i = 0; i < count; ++i) {
            const release::Release& r = all[i];
            float y = top + rowY(i) - m_at;
            if (ui.Row(std::to_wstring(i + 1) + L": SA:COOP " + Utf8ToWide(r.version), Day(r.date), kRowX, y, kRowW)) chosen = i;
            if (i == m_open) m_notes.Draw(g, y + row, top, bottom);
        }
        // after the rows on the keyboard's way: the cross stays on its row when another version opens
        if (m_open >= 0 && ui.Link(TR(L"Подробно на GitHub", L"Details on GitHub"), kLeft, top + linkY - m_at)) shell::Open(Utf8ToWide(all[m_open].url));
        for (int i = 0; i < 12; ++i) {  // the text fades where it goes on, above and below
            const Colour shade = (Colour)(230 - i * 19) << 24;
            if (m_at < most) g.Fill(0, bottom - 3 * (i + 1), kRowX + kRowW, 3, shade);
            if (m_at > 0) g.Fill(0, top + 3 * i, kRowX + kRowW, 3, shade);
        }
        ui.Within({});
        if (most > 0) {  // where in the list we are
            ui.hint = TR(L"Колесо или PgUp и PgDn - прокрутка", L"Wheel or PgUp and PgDn - scroll");
            float part = view * view / (view + most);
            g.Fill(kLeft + kText + 24, top, 3, view, 0x404A5A6B);
            g.Fill(kLeft + kText + 24, top + (view - part) * m_at / most, 3, part, colour::kNormal);
        }
        if (chosen >= 0) {  // opened: its row comes up, the text under it
            m_open = chosen == m_open ? -1 : chosen;
            m_at = m_to = std::max(0, chosen - 1) * row;
        }
    }

    Notes m_notes;
    int m_open = 0, m_focus = 0;   // the open version, -1: none; the focus of the last pass
    float m_at = 0, m_to = 0;      // the list's top: shown, and where it glides to
    int64_t m_since = 0;           // GetTickCount64() of the last pass
};

}  // namespace

std::unique_ptr<ui::Page> MakeUpdates() { return std::make_unique<Updates>(); }

}  // namespace coop::launcher::pages
