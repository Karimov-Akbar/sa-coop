#include "pages/start/StartPage.h"

#include "entities/game/Game.h"
#include "entities/settings/Settings.h"
#include "features/launch/Launch.h"
#include "shared/lib/i18n/Lang.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

class Start : public ui::Page {
public:
    int FirstFocus() const override { return 1; }  // «Создать игру»: the folder is set already as a rule

    void Frame(ui::Ui& ui) override {
        widgets::Screen(ui, TR(L"Начать игру", L"Start game"), Pic::Back3, TR(L"Enter или щелчок - выбрать", L"Return or click - select"));
        auto& s = settings::Get();
        const settings::Folder* f = settings::Current();
        std::wstring label = TR(L"Папка игры", L"Game folder"), name = f ? f->name : TR(L"Не выбрана", L"Not chosen");
        name = widgets::Fit(ui, style::kItem, name, widgets::ValueRoom(ui, 30, label));  // the row stays clear of the picture
        int change = ui.Row(label, name, 30, 136, widgets::RowsWidth(ui, {{label, name}}));
        if (change == 2) {
            ui.Go(ui::PageId::Folders);
        } else if (change && s.folders.size() > 1) {
            int n = (int)s.folders.size();
            settings::Use(s.folders[(s.current + change + n) % n].path);
            game::Recheck();
            m_error.clear();
        }

        const float step = ui.ItemHeight() + 14;  // their names say it all: no line under them
        float y = 214;
        if (ui.Item(TR(L"Создать игру", L"Host a game"), 30, y)) ui.Go(ui::PageId::Host);
        y += step;
        if (ui.Item(TR(L"Подключиться", L"Join a game"), 30, y)) ui.Go(ui::PageId::Join);
        y += step;
        if (ui.Option(TR(L"Играть одному", L"Play alone"),
                      TR(L"Окно SA:COOP в игре открывается клавишей F9.", L"In the game F9 opens the SA:COOP window."), 30, y)) {
            m_error = launch::Start(launch::Mode::Solo);
            if (m_error.empty()) launch::AfterStart(ui);
        }
        if (!m_error.empty()) ui.g.Text(style::kBody, 90, ui.H - 154, m_error, colour::kError);
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
    }

private:
    std::wstring m_error;
};

}  // namespace

std::unique_ptr<ui::Page> MakeStart() { return std::make_unique<Start>(); }

}  // namespace coop::launcher::pages
