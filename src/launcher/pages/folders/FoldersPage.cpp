#include "pages/folders/FoldersPage.h"

#include <windows.h>

#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/settings/Settings.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/shell/Shell.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

class Folders : public ui::Page {
public:
    Folders() { Read(); }
    int FirstFocus() const override { return settings::Get().current >= 0 ? settings::Get().current : 0; }

    void Frame(ui::Ui& ui) override {
        widgets::Screen(ui, TR(L"Папки игры", L"Game folders"), Pic::Back7,
                        TR(L"Enter или щелчок - выбрать, Delete - убрать из списка",
                           L"Enter or click - select, Delete - remove from the list"));
        auto& s = settings::Get();
        const float step = ui.ItemHeight() + ui.g.LineHeight(style::kBody) + 14;
        float y = 136;
        for (size_t i = 0; i < s.folders.size() && i < m_checks.size(); ++i) {
            const game::Check& c = m_checks[i];
            // a long path keeps its end, clear of the picture in the corner
            std::wstring line = widgets::Fit(ui, style::kBody, s.folders[i].path, ui.W - 384 - 90 - 380, true);
            Colour colour = colour::kDim;
            if (!c.files) line += TR(L" · игры нет", L" · no game"), colour = colour::kError;
            else if (c.exeKind == game::Exe::Other) line += TR(L" · нужна версия 1.0 US",
                                                            L" · needs version 1.0 US"), colour = colour::kError;
            else line += (c.modern64 ? L" · sa_modern x64" : L" · 1.0 US") +
                         (c.mod.empty() ? TR(L" · без мода", L" · no mod") : TR(L" · мод ", L" · mod ") + Utf8ToWide(c.mod));
            if (ui.Option(widgets::Fit(ui, style::kItem, s.folders[i].name, ui.W - 384 - 90 - 40), line, 30, y, colour)) {
                settings::Use(s.folders[i].path);
                game::Recheck();
                ui.Back();
            }
            if (ui.Focus() == ui.Count() - 1 && ui.In().key == VK_DELETE) {
                settings::Remove((int)i);
                game::Recheck();
                Read();
                ui.Again();
                return;
            }
            if ((int)i == s.current) ui.g.Picture(Pic::Cross, 30, y, 48, 78);  // the current one keeps its cross
            y += step;
        }
        if (s.folders.empty()) ui.g.Text(style::kBody, 90, 150, TR(L"Папок пока нет. Добавьте папку с игрой.",
                                                            L"There are no folders yet. Add your game folder."), colour::kDim);
        if (!m_error.empty()) ui.g.Text(style::kBody, 90, ui.H - 154, m_error, colour::kError);
        if (ui.Item(TR(L"Добавить папку", L"Add a folder"), 30, ui.H - 180)) Add(ui);
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
    }

private:
    void Read() {
        m_checks.clear();
        for (auto& f : settings::Get().folders) m_checks.push_back(game::Inspect(f.path));
    }

    void Add(ui::Ui& ui) {
        std::wstring path = shell::PickFolder(game::CurrentDir());
        if (path.empty()) return;
        if (!game::Inspect(path).files) {
            m_error = TR(L"В этой папке нет игры. Выберите папку, где лежит gta_sa.exe.",
                         L"There is no game in this folder. Choose the folder with gta_sa.exe.");
            return;
        }
        m_error.clear();
        settings::Use(path);
        game::Recheck();
        Read();
        ui.Again();
    }

    std::vector<game::Check> m_checks;
    std::wstring m_error;
};

}  // namespace

std::unique_ptr<ui::Page> MakeFolders() { return std::make_unique<Folders>(); }

}  // namespace coop::launcher::pages
