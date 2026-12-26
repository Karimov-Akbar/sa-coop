#include "pages/help/HelpPage.h"

#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/release/Releases.h"
#include "features/logs/Logs.h"
#include "features/update/Update.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/shell/Shell.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

constexpr wchar_t kSite[] = L"https://karimov-akbar.github.io/sa-coop-landing/";

class Help : public ui::Page {
public:
    bool Busy() const override { return update::Working(); }

    void Frame(ui::Ui& ui) override {
        auto& g = ui.g;
        widgets::Screen(ui, TR(L"Помощь", L"Help"), Pic::Back4, TR(L"Enter или щелчок - выбрать", L"Enter or click - select"));
        const float step = ui.ItemHeight() + g.LineHeight(style::kBody) + 14;
        float y = 136;
        if (ui.Option(TR(L"Собрать логи", L"Collect logs"),
                      TR(L"Сохраняет архив с логами на рабочий стол. Приложите его к сообщению об ошибке.",
                         L"Saves an archive with the logs to the desktop. Attach it to your bug report."),
                      30, y)) {
            std::wstring zip = logs::Collect();
            if (zip.empty()) {
                Say(TR(L"Логов нет: вы ещё не запускали игру с модом.",
                       L"There are no logs: you have not run the game with the mod yet."), colour::kError);
            } else {
                Say(TR(L"Готово: архив «",
                       L"Done: the archive \"") + zip.substr(zip.find_last_of(L'\\') + 1) + TR(L"» на рабочем столе.",
                                                            L"\" is on the desktop."),
                    colour::kSelected);
                shell::ShowInExplorer(zip);
            }
        }
        y += step;
        if (ui.Option(TR(L"Проверить связь", L"Check the connection"),
                      TR(L"Показывает, сможет ли друг войти к вам по коду и что этому мешает.",
                         L"Shows whether a friend can join you by code and what is in the way."),
                      30, y))
            ui.Go(ui::PageId::Network);
        y += step;
        if (ui.Option(TR(L"Проверить файлы", L"Check files"),
                      TR(L"Находит повреждённые файлы мода и скачивает их заново.",
                         L"Finds damaged mod files and downloads them again."),
                      30, y))
            Verify();
        y += step;
        if (ui.Option(TR(L"Вопросы и ответы", L"Questions and answers"), TR(L"Открывает сайт мода.",
                                                            L"Opens the mod's website."), 30, y))
            shell::Open(std::wstring(kSite) + L"faq");
        y += step;
        if (ui.Option(TR(L"Сообщество", L"Community"), TR(L"Telegram, GitHub, LibertyCity и YouTube.", L"Telegram, GitHub, LibertyCity and YouTube."), 30, y))
            shell::Open(std::wstring(kSite) + L"community");

        update::Status up = update::Get();
        if (m_verifying && up.phase == update::Phase::Working) {
            widgets::Status(ui, 90, ui.H - 170, 436, TR(L"Проверка файлов", L"Checking files"), colour::kSelected,
                            up.total ? std::to_wstring(up.done >> 20) + TR(L" из ", L" of ") + std::to_wstring(up.total >> 20) + TR(L" МБ", L" MB") : L"",
                            up.total ? (float)up.done / (float)up.total : 0.02f);
        } else if (m_verifying && (up.phase == update::Phase::Done || up.phase == update::Phase::Failed)) {
            m_verifying = false;
            if (up.phase == update::Phase::Failed) Say(up.error, colour::kError);
            else if (up.files) Say(TR(L"Исправлено файлов: ",
                                      L"Files repaired: ") + std::to_wstring(up.files) + L".", colour::kSelected);
            else Say(TR(L"Все файлы мода в порядке.", L"All the mod's files are fine."), colour::kSelected);
        }
        if (!m_message.empty()) g.Text(style::kBody, 90, ui.H - 154, m_message, m_colour);
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
    }

private:
    void Say(std::wstring text, Colour c) { m_message = std::move(text), m_colour = c; }

    void Verify() {
        const game::Check& c = game::Current();
        const release::Release* latest = release::Latest();
        if (update::Working()) return;
        if (c.mod.empty()) return Say(TR(L"Мод не установлен.", L"The mod is not installed."), colour::kError);
        if (!latest) return Say(TR(L"Нет связи с GitHub.", L"No connection to GitHub."), colour::kError);
        if (c.mod != "?" && release::Compare(c.mod, latest->version) > 0)
            return Say(TR(L"У вас версия новее, чем на GitHub (", L"Your version is newer than the one on GitHub (") + Utf8ToWide(latest->version) +
                           TR(L"). Лаунчер не будет её менять.", L"). The launcher will not change it."),
                       colour::kSelected);
        if (game::Running(game::CurrentDir())) return Say(TR(L"Закройте игру и сервер.",
                                                            L"Close the game and the server."), colour::kError);
        m_message.clear();
        m_verifying = true;
        update::Run(true);
    }

    std::wstring m_message;
    Colour m_colour = colour::kSelected;
    bool m_verifying = false;
};

}  // namespace

std::unique_ptr<ui::Page> MakeHelp() { return std::make_unique<Help>(); }

}  // namespace coop::launcher::pages
