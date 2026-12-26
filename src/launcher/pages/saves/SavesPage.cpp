#include "pages/saves/SavesPage.h"

#include <algorithm>

#include "common/lib/util/Util.h"
#include "entities/coop-config/CoopConfig.h"
#include "entities/game/Game.h"
#include "entities/saves/Backup.h"
#include "entities/saves/Saves.h"
#include "shared/lib/i18n/Lang.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

constexpr int kRows = 10;  // eight slots, a new game, the choice in the game

int SlotOfRow(int row) { return row < 8 ? row + 1 : row == 8 ? -1 : 0; }

class Saves : public ui::Page {
public:
    Saves() {
        Read();
        int slot = coopcfg::GetInt("connect", "load_slot", 0);
        m_first = slot >= 1 && slot <= 8 ? slot - 1 : slot == -1 ? 8 : 9;
        m_shown = m_first;
    }
    int FirstFocus() const override { return m_first; }

    void Frame(ui::Ui& ui) override {
        widgets::Screen(ui, TR(L"Сохранения", L"Saves"), Pic::Back7, TR(L"Enter или щелчок - выбрать",
                                                            L"Enter or click - select"));
        std::vector<std::pair<std::wstring, std::wstring>> list, sizes;
        for (int r = 0; r < kRows; ++r) {
            int slot = SlotOfRow(r);
            std::wstring label = r < 8 ? TR(L"Слот ", L"Slot ") + std::to_wstring(slot) : saves::SlotLabel(slot, m_slots);
            std::wstring value;
            if (r < 8) {
                const saves::Slot& s = m_slots[r];
                value = !s.exists ? TR(L"Пусто", L"Empty") : s.title.empty() ? L" " : Utf8ToWide(s.title);
            }
            if (value.empty()) value = L" ";
            // a long title does not widen the rows, so the details beside them have room (they ran past the window's edge,
            // 09.12): the row draws it smaller
            sizes.push_back({label, widgets::Fit(ui, style::kItem, value, 470)});
            list.push_back({std::move(label), std::move(value)});
        }
        const float x = 30, top = 136, w = widgets::RowsWidth(ui, sizes), h = ui.ItemHeight();
        int current = coopcfg::GetInt("connect", "load_slot", 0);
        for (int r = 0; r < kRows; ++r) {
            int slot = SlotOfRow(r);
            bool usable = r >= 8 || m_slots[r].exists;
            Colour c = slot == current ? colour::kWhite : 0;  // the one the host loads now
            if (ui.Row(list[r].first, list[r].second, x, top + r * h, w, c) == 2 && usable) {
                coopcfg::SetInt("connect", "load_slot", slot);
                ui.Back();
            }
        }
        if (ui.Focus() < kRows) m_shown = ui.Focus();
        Details(ui, std::max(740.0f, x + w + 40), 404);
        if (!m_message.empty()) ui.g.Text(style::kBody, 90, ui.H - 64, m_message, colour::kSelected);
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 120)) ui.Back();
    }

private:
    void Read() {
        const std::wstring& dir = game::CurrentDir();
        m_slots = saves::List(game::UserFiles(dir));
        m_versions.clear();
        for (int n = 1; n <= 8; ++n) m_versions.push_back(saves::Versions(n, game::UserFiles(dir)));
    }

    // what the row under the cursor holds, with the copies of the slot's earlier states: a choice puts one back
    void Details(ui::Ui& ui, float x, float y) {
        auto& g = ui.g;
        float w = std::min(480.0f, ui.W - 40 - x);
        if (w < 200 || m_shown >= 8) return;
        const saves::Slot& s = m_slots[m_shown];
        const std::wstring& dir = game::CurrentDir();
        g.Text(style::kCard, x, y, widgets::Fit(ui, style::kCard, saves::SlotLabel(s.number, m_slots), w), colour::kGray);
        y += g.LineHeight(style::kCard) + 6;
        if (s.exists) {
            y += g.Wrapped(style::kLabel, x, y, w, TR(L"Сохранено ", L"Saved ") + saves::When(s.time), colour::kNormal) + 6;
            std::vector<std::wstring> partners = saves::Partners(s.number, game::UserFiles(dir), dir);
            if (!partners.empty()) {
                std::wstring names;
                for (auto& p : partners) names += (names.empty() ? L"" : L", ") + p;
                y += g.Wrapped(style::kBody, x, y, w, TR(L"Профили напарников: ",
                                                         L"Partner profiles: ") + names, colour::kGray) + 8;
            }
        }
        const std::vector<saves::Copy>& copies = m_versions[m_shown];
        if (copies.empty()) return;
        g.Text(style::kLabel, x, y, TR(L"Резервные копии", L"Backups"), colour::kSelected);
        y += g.LineHeight(style::kLabel) + 8;
        for (size_t i = 0; i < copies.size() && i < 3; ++i) {
            if (ui.Link(TR(L"Восстановить: ", L"Restore: ") + saves::When(copies[i].time), x, y)) {
                bool ok = saves::Restore(copies[i], s.number, game::UserFiles(dir), dir);
                m_message = ok ? TR(L"Слот ", L"Slot ") + std::to_wstring(s.number) + TR(L" восстановлен. Прежнее сохранение тоже есть в копиях.",
                                                            L" is restored. The previous save is among the backups "
                                                            L"too.")
                               : TR(L"Не удалось восстановить копию.", L"Could not restore the backup.");
                Read();
                ui.Again();
                return;
            }
            y += g.LineHeight(style::kSmall) + 12;
        }
    }

    std::vector<saves::Slot> m_slots;
    std::vector<std::vector<saves::Copy>> m_versions;
    int m_first = 0, m_shown = 0;
    std::wstring m_message;
};

}  // namespace

std::unique_ptr<ui::Page> MakeSaves() { return std::make_unique<Saves>(); }

}  // namespace coop::launcher::pages
