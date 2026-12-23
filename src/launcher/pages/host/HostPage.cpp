#include "pages/host/HostPage.h"

#include <algorithm>

#include "common/api/lobby/Lobby.h"
#include "common/lib/util/Util.h"
#include "entities/coop-config/CoopConfig.h"
#include "entities/game/Game.h"
#include "entities/saves/Saves.h"
#include "features/launch/Launch.h"
#include "shared/lib/i18n/Lang.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

std::wstring OnOff(bool on) { return on ? TR(L"Вкл.", L"On") : TR(L"Выкл.", L"Off"); }
std::wstring Allowed(bool on) { return on ? TR(L"Можно", L"Allowed") : TR(L"Нельзя", L"Not allowed"); }

class Host : public ui::Page {
public:
    Host() {
        Shown();
        m_password = Utf8ToWide(coopcfg::Get("connect", "password"));
        m_written = m_password;
    }
    int FirstFocus() const override { return 8; }  // «Создать сервер»: the options stay from the last game
    void Shown() override { m_slots = saves::List(game::UserFiles(game::CurrentDir())); }

    void Frame(ui::Ui& ui) override {
        widgets::Screen(ui, TR(L"Создать игру", L"Host a game"), Pic::Back2, TR(L"Стрелки влево и вправо - изменить", L"Left and right arrows - change"));
        int slot = coopcfg::GetInt("connect", "load_slot", 0);
        int players = std::clamp(coopcfg::GetInt("connect", "max_players", 2), 2, 4);
        bool listed = coopcfg::GetBool("lobby", "public", false);
        std::string language = coopcfg::Get("lobby", "language");
        if (!lobby::KnownLanguage(language)) language = i18n::Code(i18n::Current());
        bool fire = coopcfg::GetBool("connect", "friendly_fire", false);
        bool life = coopcfg::GetBool("connect", "shared_life", false);
        bool tp = coopcfg::GetBool("connect", "partner_teleport", true);
        bool cheats = coopcfg::GetBool("connect", "partner_cheats", true);

        const std::wstring labels[] = {TR(L"Сохранение", L"Save"),           TR(L"Игроков", L"Players"),
                                       TR(L"Пароль", L"Password"),           TR(L"В списке игр", L"In the games list"),
                                       TR(L"Урон по напарнику", L"Friendly fire"), TR(L"Общая жизнь", L"Shared life"),
                                       TR(L"/tp и /tphere", L"/tp and /tphere"), TR(L"Чит-коды", L"Cheat codes")};
        const std::wstring values[] = {saves::SlotLabel(slot, m_slots),
                                       std::to_wstring(players),
                                       m_password.empty() ? TR(L"Нет", L"None") : m_password,
                                       listed ? Utf8ToWide(lobby::LanguageName(language)) : TR(L"Не показывать", L"Hidden"),
                                       OnOff(fire),
                                       OnOff(life),
                                       Allowed(tp),
                                       cheats ? TR(L"Можно", L"Allowed") : TR(L"Запрещены всем", L"Off for everyone")};
        std::vector<std::pair<std::wstring, std::wstring>> list;
        for (int i = 0; i < 8; ++i) list.push_back({labels[i], values[i]});
        const float x = 30, top = 140, w = widgets::RowsWidth(ui, list), h = ui.ItemHeight();

        if (int c = ui.Row(labels[0], values[0], x, top, w); c == 2) ui.Go(ui::PageId::Saves);
        else if (c) coopcfg::SetInt("connect", "load_slot", NextSlot(slot, c));
        if (int c = ui.Row(labels[1], values[1], x, top + h, w)) coopcfg::SetInt("connect", "max_players", (players - 2 + (c == -1 ? 2 : 1)) % 3 + 2);
        ui.RowField(labels[2], m_password, x, top + 2 * h, w, 32, TR(L"Нет", L"None"));
        if (m_password != m_written) {
            coopcfg::Set("connect", "password", WideToUtf8(m_password));
            m_written = m_password;
        }
        if (int c = ui.Row(labels[3], values[3], x, top + 3 * h, w)) SetListed(listed, language, c == -1 ? -1 : 1);
        if (ui.Row(labels[4], values[4], x, top + 4 * h, w)) coopcfg::SetBool("connect", "friendly_fire", !fire);
        if (ui.Row(labels[5], values[5], x, top + 5 * h, w)) coopcfg::SetBool("connect", "shared_life", !life);
        if (ui.Row(labels[6], values[6], x, top + 6 * h, w)) coopcfg::SetBool("connect", "partner_teleport", !tp);
        if (ui.Row(labels[7], values[7], x, top + 7 * h, w)) coopcfg::SetBool("connect", "partner_cheats", !cheats);

        if (ui.Item(TR(L"Создать сервер", L"Create the server"), 30, ui.H - 180)) {
            m_error = launch::Start(launch::Mode::Host);
            if (m_error.empty()) launch::AfterStart(ui);
        }
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
        if (!m_error.empty()) ui.g.Text(style::kBody, 90, ui.H - 226, m_error, colour::kError);

        // a note only where the row's name does not say it all (the players' rule: no obvious hints)
        const wchar_t* const notes[] = {
            TR(L"Перед каждой игрой лаунчер делает копию ваших сохранений. Нажмите Enter, чтобы открыть список слотов "
               L"и вернуть копию.",
               L"The launcher copies your saves before each game. Press Enter to open the slots and restore a copy."),
            TR(L"Вместе с вами.", L"Including you."),
            TR(L"Без пароля войдёт любой, у кого есть код.", L"Without a password anyone with the code can join."),
            TR(L"Игру увидят все в списке, рядом будет указан ваш язык. Войдут только те, кого вы примете клавишей Y.",
               L"Everyone sees your game in the list with your language next to it. Only players you accept with Y "
               L"can join."),
            nullptr,
            TR(L"Если напарник погибнет, ваша сюжетная миссия провалится.", L"If a partner dies, your story mission fails."),
            TR(L"Команды чата: /tp перемещает вас к игроку, /tphere перемещает его к вам.",
               L"Chat commands: /tp teleports you to a player, /tphere teleports them to you."),
            TR(L"Запрет действует и на вас.", L"This applies to you too.")};
        int focus = ui.Focus();
        if (focus >= 0 && focus < 8 && notes[focus])
            widgets::NoteBeside(ui, x, w, top + 8 * h, labels[focus], notes[focus]);
    }

private:
    // hidden, then each language the game can be listed in (#223), in turn
    static void SetListed(bool listed, const std::string& language, int step) {
        const std::string first = lobby::kLanguages[0], last = std::end(lobby::kLanguages)[-1];
        bool hide = listed && language == (step > 0 ? last : first);
        if (!hide) coopcfg::Set("lobby", "language", listed ? lobby::NextLanguage(language, step) : step > 0 ? first : last);
        if (hide || !listed) coopcfg::SetBool("lobby", "public", !hide);
    }

    // the saves there are, a new game and the choice in the game's menu, in turn
    int NextSlot(int slot, int step) const {
        std::vector<int> order;
        for (const saves::Slot& s : m_slots)
            if (s.exists) order.push_back(s.number);
        order.push_back(-1);
        order.push_back(0);
        int at = (int)(std::find(order.begin(), order.end(), slot) - order.begin());
        int n = (int)order.size();
        if (at >= n) at = step > 0 ? -1 : 0;
        return order[(at + (step > 0 ? 1 : -1) + n) % n];
    }

    std::vector<saves::Slot> m_slots;
    std::wstring m_password, m_written, m_error;
};

}  // namespace

std::unique_ptr<ui::Page> MakeHost() { return std::make_unique<Host>(); }

}  // namespace coop::launcher::pages
