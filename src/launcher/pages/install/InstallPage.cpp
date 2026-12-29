#include "pages/install/InstallPage.h"

#include <windows.h>

#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/release/Releases.h"
#include "entities/settings/Settings.h"
#include "features/update/Update.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/shell/Shell.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

std::wstring Gb(uint64_t bytes) {
    if (bytes < (1ull << 30)) return std::to_wstring(bytes >> 20) + TR(L" МБ", L" MB");
    return std::to_wstring((bytes + (1ull << 29)) >> 30) + TR(L" ГБ", L" GB");
}

class Install : public ui::Page {
public:
    Install() : m_found(!game::CurrentDir().empty()) { m_path = game::CurrentDir(); }
    // «Установить» when the folder is right (the field, the link and four rows before it), the folder's link otherwise
    int FirstFocus() const override { return game::CurrentDir().empty() ? 1 : 6; }
    bool Busy() const override { return update::Working() || release::Status() == release::State::Loading; }

    void Frame(ui::Ui& ui) override {
        auto& g = ui.g;
        widgets::Screen(ui, TR(L"Установка", L"Installation"), Pic::Back8, TR(L"Enter или щелчок - выбрать",
                                                            L"Enter or click - select"));
        update::Status up = update::Get();
        bool working = up.phase == update::Phase::Working;
        if (ui.Field(TR(L"Папка игры", L"Game folder"), m_path, 90, 148, 640, 260, TR(L"Папка с gta_sa.exe", L"The folder with gta_sa.exe")))
            Choose(m_path);
        float fieldBottom = 148 + g.LineHeight(style::kLabel) + 6 + g.LineHeight(style::kInput) + 15;
        if (ui.Link(TR(L"Выбрать папку", L"Choose a folder"), 760, 186) && !working) {
            std::wstring picked = shell::PickFolder(m_path);
            if (!picked.empty()) m_path = picked, Choose(picked);
        }
        const game::Check& c = game::Current();
        const std::wstring& dir = game::CurrentDir();
        std::wstring note = !m_error.empty() ? m_error
                            : dir.empty()    ? TR(L"Игра не найдена. Выберите папку, где лежит gta_sa.exe.",
                                                  L"Game not found. Choose the folder with gta_sa.exe.")
                            : m_found        ? TR(L"Лаунчер сам нашёл эту папку. Вы можете выбрать другую.",
                                                  L"The launcher found this folder by itself. You can choose another "
                                                  L"one.")
                                             : TR(L"Папка выбрана.", L"The folder has been chosen.");
        g.Text(style::kBody, 90, fieldBottom, note, m_error.empty() && !dir.empty() ? colour::kDim : colour::kError);

        // what the folder holds
        std::wstring exe = c.exeKind == game::Exe::Us10          ? L"1.0 US"
                           : c.exeKind == game::Exe::Us10Compact ? TR(L"1.0 US, сжатый exe", L"1.0 US, compact exe")
                           : c.exeKind == game::Exe::Modern64    ? L"sa_modern x64"
                           : c.exeKind == game::Exe::Other       ? TR(L"Нужна 1.0 US", L"1.0 US is required")
                                                                 : TR(L"Нет", L"None");
        std::wstring loader = c.modern64 ? L"SA-COOP-x64" : (c.loader == game::Loader::Present ? TR(L"Есть", L"Found") : TR(L"Будет установлен",
                                                            L"Will be installed"));
        std::wstring samp = c.samp ? TR(L"Есть, в SA-MP мод отключается", L"Found, the mod is off in SA-MP") : TR(L"Нет", L"No");
        std::wstring space = dir.empty() ? L"-" : Gb(c.freeBytes);
        const std::wstring labels[] = {TR(L"Версия игры", L"Game version"), TR(L"Загрузчик ASI", L"ASI loader"), L"SA-MP",
                                       TR(L"Свободно на диске", L"Free disk space")};
        const std::wstring values[] = {exe, loader, samp, space};
        const Colour colours[] = {c.exeKind == game::Exe::Us10 || c.exeKind == game::Exe::Us10Compact || c.exeKind == game::Exe::Modern64 ? (Colour)0 : colour::kError, 0,
                                  c.samp ? colour::kGold : (Colour)0, !dir.empty() && c.freeBytes < (1ull << 30) ? colour::kError : (Colour)0};
        float w = widgets::RowsWidth(ui, {{labels[0], values[0]}, {labels[1], values[1]}, {labels[2], values[2]}, {labels[3], values[3]}});
        for (int i = 0; i < 4; ++i) ui.Row(labels[i], values[i], 30, 252 + i * ui.ItemHeight(), w, colours[i]);

        const release::Release* r = release::Latest();
        // a mod as new as the release (or a test build newer) is in already: nothing to put in
        bool current = !c.mod.empty() && c.mod != "?" && r && release::Compare(c.mod, r->version) >= 0;
        bool can = !dir.empty() && c.files && (c.exeKind == game::Exe::Us10 || c.exeKind == game::Exe::Us10Compact || c.exeKind == game::Exe::Modern64) && !working && !current;
        std::wstring item = c.mod.empty() ? TR(L"Установить", L"Install") : current ? TR(L"Установлено", L"Installed") : TR(L"Обновить", L"Update");
        if (ui.Item(item, 30, 456, can)) {
            m_error.clear();
            if (game::Running(dir)) m_error = TR(L"Сначала закройте игру.", L"Close the game first.");
            else update::Run(false);
        }
        if (working) {
            widgets::Status(ui, 90, 503, 436, TR(L"Установка ", L"Installing ") + Utf8ToWide(up.latest), colour::kSelected,
                            up.total ? std::to_wstring(up.done >> 20) + TR(L" из ", L" of ") + std::to_wstring(up.total >> 20) + TR(L" МБ", L" MB") : L"",
                            up.total ? (float)up.done / (float)up.total : 0.02f);
        } else if (up.phase == update::Phase::Failed) {
            g.Text(style::kBody, 90, 503, up.error, colour::kError);
            if (up.needsAdmin && ui.Link(TR(L"Запустить от администратора", L"Run as administrator"), 90, 530)) shell::Restart(true);
        } else if (current) {
            g.Text(style::kBody, 90, 503, TR(L"Мод ", L"The mod ") + Utf8ToWide(c.mod) + TR(L" уже установлен в этой папке.",
                                                            L" is already installed in this folder."), colour::kDim);
        } else if (r) {
            g.Text(style::kBody, 90, 503,
                   TR(L"Будет скачано ", L"Download size: ") + std::to_wstring((r->zipSize + (1 << 19)) >> 20) +
                       TR(L" МБ: мод, паки скинов и голоса.", L" MB: the mod, skin packs and voices."),
                   colour::kDim);
        } else if (release::Status() == release::State::Loading) {
            g.Text(style::kBody, 90, 503, TR(L"Узнаём последнюю версию на GitHub...",
                                             L"Checking GitHub for the latest version..."), colour::kDim);
        } else {
            g.Text(style::kBody, 90, 503, TR(L"Нет связи с GitHub.", L"No connection to GitHub."), colour::kError);
        }
        // the mod is in: the main screen takes over (the banner of the installation is there)
        if (up.phase == update::Phase::Done && !game::Current().mod.empty()) ui.Open(ui::PageId::Main);
        if (ui.Item(ui.root ? TR(L"Выход", L"Exit") : TR(L"Назад", L"Back"), 30, ui.H - 110)) {
            if (ui.root) ui.Request(ui::Window::Close);
            else ui.Back();
        }
    }


private:
    void Choose(const std::wstring& typed) {
        std::wstring path = Trim(WideToUtf8(typed)).empty() ? L"" : typed;
        if (path.empty()) return;
        if (path.back() != L'\\') path += L'\\';
        game::Check c = game::Inspect(path);
        if (!c.files) {
            m_error = TR(L"В этой папке нет игры. Выберите папку, где лежит gta_sa.exe.",
                         L"There is no game in this folder. Choose the folder with gta_sa.exe.");
            return;
        }
        m_error.clear();
        m_found = false;
        settings::Use(path);
        game::Recheck();
        m_path = game::CurrentDir();
    }

    std::wstring m_path, m_error;
    bool m_found = false;
};

}  // namespace

std::unique_ptr<ui::Page> MakeInstall() { return std::make_unique<Install>(); }

}  // namespace coop::launcher::pages
