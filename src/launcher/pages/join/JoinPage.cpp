#include "pages/join/JoinPage.h"

#include <windows.h>

#include <algorithm>
#include <utility>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/util/Util.h"
#include "entities/coop-config/CoopConfig.h"
#include "entities/game/Game.h"
#include "features/games/Games.h"
#include "features/invite-link/InviteLink.h"
#include "features/launch/Launch.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/shell/Shell.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

bool IsCode(const std::string& s) {
    nat::Endpoint ep;
    uint64_t secret;
    return nat::ParseInviteCode(s, ep, secret);
}

bool IsAddress(const std::string& s) {
    nat::Endpoint ep;
    return nat::Endpoint::Parse(s.find(':') == std::string::npos ? s + ":7788" : s, ep);
}

const wchar_t* BadLink() { return TR(L"Эта ссылка не работает. Попросите у хоста новую.",
                                     L"This link does not work. Ask the host for a new one."); }

constexpr float kRowH = 40;
const float kCols[] = {220, 0, 150, 80};  // host, mission (the rest), players, language: the kit's «Game row»

class Join : public ui::Page {
public:
    Join() {
        const wchar_t* pasted = TR(L"Вставлено из буфера обмена", L"Pasted from the clipboard");
        std::string clip = Trim(WideToUtf8(shell::ClipboardText())), link = invitelink::Take();
        lobby::Game game;
        if (!link.empty()) {  // opened in the browser, which has asked the player already: the request goes by itself (15.12)
            if (lobby::ParseLink(link, m_link) == 1) m_byLink = m_askNow = true;
            else m_error = BadLink();
        } else if (lobby::ParseLink(clip, game) == 1) {  // alone or in the message it was copied with
            m_address = Utf8ToWide(lobby::Link(game)), m_from = pasted;
        } else if (IsCode(clip) || IsAddress(clip)) {
            m_address = Utf8ToWide(clip), m_from = pasted;
        } else {
            m_address = Utf8ToWide(coopcfg::Get("connect", "host"));
            if (m_address == L"127.0.0.1") m_address.clear();  // the mod's default: nobody joins it
        }
        if (m_byLink) return;  // no list on that page
        games::Refresh();
        m_refreshed = GetTickCount64();
    }
    ~Join() override { games::Forget(); }
    int FirstFocus() const override { return m_address.empty() ? 0 : 2; }  // a pasted code: Enter joins at once
    bool Busy() const override { return games::Status() == games::State::Loading || games::Asked() == games::Answer::Waiting; }

    void Frame(ui::Ui& ui) override {
        auto& g = ui.g;
        widgets::Screen(ui, TR(L"Подключиться", L"Join a game"), Pic::Back6, TR(L"Enter или щелчок - выбрать",
                                                            L"Enter or click - select"));
        if (m_byLink) return ByLink(ui);
        if (GetTickCount64() - m_refreshed > 20000 && games::Asked() != games::Answer::Waiting) {
            games::Refresh();
            m_refreshed = GetTickCount64();
        }
        bool enter = ui.Field(TR(L"Код или адрес", L"Code or address"), m_address, 90, 148, 480, 256,
                              L"XXXXX-XXXXX-XXXXX-XXXXX");
        enter |= ui.Field(TR(L"Пароль", L"Password"), m_password, 620, 148, 280, 32, TR(L"Нет", L"None"));
        float under = 148 + g.LineHeight(style::kLabel) + 6 + g.LineHeight(style::kInput) + 9 + 6;
        if (m_from) g.Text(style::kBody, 90, under, m_from, colour::kDim);
        if (ui.Item(TR(L"Подключиться", L"Join"), 30, 252) || enter) Connect(ui);
        if (!m_error.empty()) g.Wrapped(style::kBody, 90, 300, std::min(820.0f, ui.W - 130), m_error, colour::kError);

        List(ui, 30, 392, ui.W - 130);
        Request(ui, ui.H - 122);
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 80)) ui.Back();
    }

private:
    // an invite link's page: no form and no list, only how its request goes
    void ByLink(ui::Ui& ui) {
        if (std::exchange(m_askNow, false)) Ask(m_link);
        ui.g.Text(style::kLabel, 90, 148, TR(L"Приглашение по ссылке", L"Invite link"), colour::kDim);
        if (m_error.empty()) Request(ui, 178);
        else ui.g.Wrapped(style::kBody, 90, 178, std::min(820.0f, ui.W - 130), m_error, colour::kError);
        if (!m_byLink) return ui.Again();  // the game starts: the form for the next time
        if (games::Asked() != games::Answer::Waiting && ui.Item(TR(L"Попробовать ещё раз", L"Try again"), 30, 252)) {
            m_askNow = true;
            ui.Again();
        }
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 80)) ui.Back();
    }

    void Connect(ui::Ui& ui) {
        std::string address = Trim(WideToUtf8(m_address));
        if (address.empty()) return void(m_error = TR(L"Вставьте код или адрес.", L"Paste the code or the address."));
        if (int link = lobby::ParseLink(address, m_link)) {  // the field takes a link too, when the browser did not open it
            if (link < 0) return void(m_error = BadLink());
            m_byLink = m_askNow = true;
            return ui.Again();
        }
        if (nat::IsOldInviteCode(address))
            return void(m_error = TR(L"Это код от старой версии мода. Попросите хоста обновить мод.",
                                     L"This code is from an older version of the mod. Ask the host to update the mod."));
        Start(ui, address, WideToUtf8(m_password));
    }

    void Ask(const games::Game& game) {
        // the host's yes would go to a launcher that cannot start the game
        if (game::Running(game::CurrentDir()))
            return void(m_error = TR(L"Игра уже запущена. Подключиться можно в самой игре, в окне F9.",
                                     L"The game is already running. Join from the F9 window in the game."));
        if (game::CurrentDir().empty() || game::Current().mod.empty())
            return void(m_error = TR(L"Мод не установлен.", L"The mod is not installed."));
        m_error.clear();
        games::Ask(game, coopcfg::Get("player", "name", "Player"));
        ui::Play(ui::Sound::Select);
    }

    void Start(ui::Ui& ui, const std::string& address, const std::string& password, bool listed = false) {
        m_error = launch::Start(launch::Mode::Join, address, password, listed);
        if (!m_error.empty()) return ui.Again();  // after the host's yes nothing else draws the page again
        m_byLink = false;
        launch::AfterStart(ui);
    }

    void List(ui::Ui& ui, float x, float y, float w) {
        auto& g = ui.g;
        g.Text(style::kCard, x + 60, y, TR(L"Открытые игры", L"Open games"), colour::kGray);
        if (ui.Link(TR(L"Обновить", L"Refresh"), x + w, y + 2, Align::Right)) {
            games::Refresh();
            m_refreshed = GetTickCount64();
        }
        y += 36;
        const wchar_t* heads[] = {TR(L"Хост", L"Host"), TR(L"Миссия", L"Mission"), TR(L"Игроки", L"Players"), TR(L"Язык", L"Language")};
        float mission = w - 60 - kCols[0] - kCols[2] - kCols[3];
        float cx = x + 60;
        for (int i = 0; i < 4; ++i) {
            g.Text(style::kLabel, cx, y, heads[i], colour::kDim);
            cx += i == 1 ? mission : kCols[i];
        }
        y += 24;
        std::vector<games::Game> list = games::List();
        if (list.empty()) {
            const wchar_t* empty = games::Status() == games::State::Loading ? TR(L"Загружаем список...", L"Loading the list...")
                                   : games::Status() == games::State::Failed ? TR(L"Не удалось загрузить список: нет связи с его сервером.",
                                                            L"Could not load the list: no connection to its server.")
                                                                             : TR(L"Открытых игр пока нет.",
                                                            L"There are no open games yet.");
            g.Text(style::kBody, x + 60, y + 8, empty, colour::kDim);
            return;
        }
        int rows = std::max(1, (int)((ui.H - 150 - y) / kRowH));
        m_top = std::clamp(m_top - (int)ui.In().wheel, 0, std::max(0, (int)list.size() - rows));
        for (int i = m_top; i < (int)list.size() && i < m_top + rows; ++i) {
            const games::Game& game = list[i];
            ui::Rect r{x, y, w, kRowH};
            bool chosen = ui.Area(r);
            bool focused = ui.Focus() == ui.Count() - 1;  // Area took the last index
            if (focused) g.Picture(Pic::Cross, x, y - 3, 48 * kRowH / 45.4f, 78 * kRowH / 45.4f);
            Colour c = !game.Compatible() ? colour::kNormal : focused ? colour::kSelected : colour::kGray;
            float tx = x + 60, ty = y + 9;
            g.Clip(tx, y, kCols[0] - 12, kRowH);
            g.Text(style::kCard, tx, ty, Utf8ToWide(game.host), c);
            g.Unclip();
            tx += kCols[0];
            std::wstring what = game.Compatible() ? Utf8ToWide(game.mission.empty() ? "-" : game.mission)
                                                  : TR(L"Другая версия мода: ",
                                                       L"Different mod version: ") + Utf8ToWide(game.modVersion);
            g.Clip(tx, y, mission - 12, kRowH);
            g.Text(style::kBody, tx, ty - 1, what, c);
            g.Unclip();
            tx += mission;
            g.Text(style::kCard, tx, ty, std::to_wstring(game.players) + TR(L" из ", L" of ") + std::to_wstring(game.max), c);
            tx += kCols[2];
            g.Text(style::kCard, tx, ty, Utf8ToWide(lobby::LanguageTag(game.language)), c);
            if (chosen && game.Compatible() && games::Asked() != games::Answer::Waiting) {
                if (game.players >= game.max) m_error = TR(L"В этой игре нет свободных мест.", L"This game is full.");
                else Ask(game);
            }
            y += kRowH;
        }
    }

    // the answer of the host asked: its code starts the game at once
    void Request(ui::Ui& ui, float y) {
        std::wstring host = m_byLink ? TR(L"Хост", L"The host") : Utf8ToWide(games::AskedHost());  // an invite link names nobody
        std::wstring line;
        Colour c = colour::kSelected;
        switch (games::Asked()) {
        case games::Answer::None: return;
        case games::Answer::Waiting:
            line = m_byLink ? TR(L"Заявка отправлена. Игра откроется, когда хост вас впустит.",
                                 L"The request has been sent. The game will open when the host lets you in.")
                            : TR(L"Заявка отправлена. Ждём ответа хоста ",
                                 L"The request has been sent. Waiting for the host ") + host + L".";
            break;
        case games::Answer::Yes: {
            std::string code = games::Code(), password = games::Password();
            games::Forget();
            ui::Play(ui::Sound::Start);
            Start(ui, code, password, !m_byLink);
            return;
        }
        case games::Answer::No:
            line = host + TR(L" отклонил вашу заявку.", L" declined your request."), c = colour::kError;
            break;
        case games::Answer::Silent:
            line = host + (m_byLink ? TR(L" не ответил. Попробуйте ещё раз или попросите код.",
                                         L" did not answer. Try again or ask for the code.")
                                    : TR(L" не ответил. Возможно, он сейчас на миссии.",
                                         L" did not answer. They may be on a mission."));
            c = colour::kError;
            break;
        }
        ui.g.Text(style::kBody, 90, y, line, c);
    }

    lobby::Listed m_link;  // an invite link's game
    bool m_byLink = false, m_askNow = false;
    std::wstring m_address, m_password, m_error;
    const wchar_t* m_from = nullptr;  // where the field's text came from, when not from coop.ini
    ULONGLONG m_refreshed = 0;
    int m_top = 0;
};

}  // namespace

std::unique_ptr<ui::Page> MakeJoin() { return std::make_unique<Join>(); }

}  // namespace coop::launcher::pages
