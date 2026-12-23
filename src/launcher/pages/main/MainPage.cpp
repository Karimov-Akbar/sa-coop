#include "pages/main/MainPage.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <iterator>
#include <random>

#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/release/Releases.h"
#include "features/update/Update.h"
#include "shared/lib/i18n/Lang.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

constexpr float kStatusW = 436;  // the bar over «Начать игру» in the left column

// The characters of the loading screens, cut out as PNGs of 2x, where the design's Figma frames «01 Главная»,
// «01 Главная-1» ... «01 Главная-7» put them (10.12): in the bottom right corner, two of them 40 px off the edge.
// One at a time: every 15 s another one, chosen at random, dissolves in over a second.
struct Hero {
    Pic pic;
    float right, w, h;  // canvas px: the gap to the window's right edge, the size
};
constexpr Hero kHeroes[] = {
    {Pic::Screen11, 0, 520, 651},  {Pic::Screen15, 0, 581, 651}, {Pic::Screen07, 40, 389, 647}, {Pic::Screen09, 40, 404, 651},
    {Pic::Screen14, 0, 584, 652},  {Pic::Screen01, 0, 520, 651}, {Pic::Screen02, 0, 520, 651},  {Pic::Screen04, 0, 448, 651},
};
constexpr int kHeroCount = (int)std::size(kHeroes);
constexpr uint64_t kHeroStays = 15000, kHeroFades = 1000;  // ms
int g_fixedHero = -1;                                       // FixHeroes

std::wstring Mb(uint64_t bytes) {
    return std::to_wstring((bytes + (1 << 19)) >> 20) + TR(L" МБ", L" MB");
}

void RelaunchAsAdmin() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    if ((INT_PTR)ShellExecuteW(nullptr, L"runas", self, nullptr, nullptr, SW_SHOWNORMAL) > 32) ExitProcess(0);
}

class Main : public ui::Page {
public:
    Main() : m_rng(g_fixedHero >= 0 ? (unsigned)g_fixedHero : std::random_device{}()) {
        m_hero = g_fixedHero >= 0 ? g_fixedHero % kHeroCount : (int)(m_rng() % kHeroCount);
    }
    int FirstFocus() const override { return 2; }  // «Начать игру»: Enter starts as soon as the launcher opens
    uint64_t FrameAt() const override { return m_next >= 0 ? GetTickCount64() + 15 : m_heroAt; }
    void Shown() override {  // back from a page over it: the character stays a whole wait again
        if (m_next < 0) m_heroAt = GetTickCount64() + kHeroStays;
    }
    bool Busy() const override {
        return update::Working() || m_bannerUntil > GetTickCount64() || release::Status() == release::State::Loading;
    }

    void Frame(ui::Ui& ui) override {
        update::Tick();
        auto& g = ui.g;
        const float W = ui.W, H = ui.H;
        // The user's final design (10.12, Figma frame 30-4086). On the right the Vinewood picture stretched into a 3:2 box
        // in the top corner (his concept took it from the site, which shows it so) and over it, in the bottom corner,
        // a character of the loading screens (kHeroes). The menu in one row, the logo under it.
        g.Picture(Pic::Back8, W - 482, 0, 482, 321, true);
        Heroes(ui);
        std::wstring settings = TR(L"Настройки", L"Options");
        if (ui.Item(settings, 0, 25)) ui.Go(ui::PageId::Settings);
        if (ui.Item(TR(L"Помощь", L"Help"), ui.ItemWidth(settings) + 1.5f, 25)) ui.Go(ui::PageId::Help);
        g.Picture(Pic::Logo, 60, 155, 360, 107);

        update::Status up = update::Get();
        const game::Check& game = game::Current();
        std::wstring problem = Problem(game);

        // the start, or what the player must do first
        bool working = up.phase == update::Phase::Working;
        std::wstring startLabel = TR(L"Начать игру", L"Start game");
        ui::PageId startTo = ui::PageId::Start;
        if (game::CurrentDir().empty() || !game.files || game.exeKind == game::Exe::Missing || game.exeKind == game::Exe::Other) {
            startLabel = TR(L"Выбрать папку", L"Choose a folder"), startTo = ui::PageId::Folders;
        } else if (game.mod.empty()) {
            startLabel = TR(L"Установить", L"Install"), startTo = ui::PageId::Install;
        }
        // The left column: the menu at the top, the logo and the news under it, the bar and the start at the bottom
        float sx = 60, sy = H - 76;
        // the third item of the keyboard's way (the cursor starts on it): drawn before the bar's links
        bool canStart = startTo != ui::PageId::Start || (!working && problem.empty());
        if (ui.Item(startLabel, sx, sy, canStart)) ui.Go(startTo);
        Bar(ui, up, problem, 60, sy - 62);
        // the news: the newest release's list, as the site shows it
        if (const release::Release* r = release::Latest()) {
            std::vector<std::wstring> items;
            for (auto& i : release::Titles(*r, i18n::Current() != i18n::Lang::Ru)) items.push_back(Utf8ToWide(i));
            std::wstring title = TR(L"Что нового в ", L"What's new in ") + Utf8ToWide(r->version);
            if (widgets::News(ui, 60, 302, 460, title, items)) ui.Go(ui::PageId::Updates);
        }
        if (up.phase == update::Phase::Done && !m_bannerShown) {
            m_bannerShown = true;
            m_bannerUntil = GetTickCount64() + 4500;
            ui::Play(ui::Sound::Mission);
        }
        if (m_bannerUntil > GetTickCount64()) Banner(ui, up);
        // no key hint here: the corner is the picture's side (the user's layout of 09.12)
    }

private:
    void Heroes(ui::Ui& ui) {
        uint64_t now = GetTickCount64();
        if (m_next < 0 && now >= m_heroAt) {
            if (now - m_heroAt >= kHeroFades) m_heroAt = now + kHeroStays;  // back from minimized: a whole wait first
            else m_next = (m_hero + 1 + (int)(m_rng() % (kHeroCount - 1))) % kHeroCount;  // any but the one shown
        }
        float t = m_next < 0 ? 0 : (float)(now - m_heroAt) / kHeroFades;
        if (t >= 1) m_hero = m_next, m_next = -1, m_heroAt = now + kHeroStays;
        const Hero& a = kHeroes[m_hero];
        float ax = ui.W - a.right - a.w, ay = ui.H - a.h;
        if (m_next < 0) return ui.g.Picture(a.pic, ax, ay, a.w, a.h);
        const Hero& b = kHeroes[m_next];
        t = t * t * (3 - 2 * t);  // eased at both ends
        ui.g.Mix(a.pic, ax, ay, a.w, a.h, b.pic, ui.W - b.right - b.w, ui.H - b.h, b.w, b.h, t);
    }

    static std::wstring Problem(const game::Check& c) {
        if (game::CurrentDir().empty() || !c.files) return TR(L"Игра не найдена", L"Game not found");
        if (c.exeKind == game::Exe::Other) return TR(L"Нужна GTA SA 1.0 US", L"GTA SA 1.0 US is required");
        if (c.inModloader) return TR(L"Уберите coop.asi из modloader", L"Remove coop.asi from modloader");
        return L"";
    }

    void Bar(ui::Ui& ui, const update::Status& up, const std::wstring& problem, float x, float y) {
        const game::Check& game = game::Current();
        std::wstring version = game.mod.empty() ? L"" : TR(L"Версия ", L"Version ") + Utf8ToWide(game.mod);
        if (!problem.empty()) {
            widgets::Status(ui, x, y, kStatusW, problem, colour::kError, L"", -1);
            return;
        }
        float top = y;
        switch (up.phase) {
        case update::Phase::Working:
            widgets::Status(ui, x, y, kStatusW,
                            (up.install ? TR(L"Установка ", L"Installing ") : TR(L"Обновление ", L"Updating to ")) + Utf8ToWide(up.latest),
                            colour::kSelected, up.total ? Mb(up.done) + TR(L" из ", L" of ") + Mb(up.total) : L"",
                            up.total ? (float)up.done / (float)up.total : 0.02f);
            break;
        case update::Phase::Failed:
            top = widgets::Status(ui, x, y, kStatusW, up.error, colour::kError, L"", -1);
            if (up.needsAdmin) {
                if (ui.Link(TR(L"Запустить от администратора", L"Run as administrator"), x, top - 30)) RelaunchAsAdmin();
            } else if (ui.Link(TR(L"Повторить", L"Try again"), x, top - 30)) {
                update::Run(false);
            }
            break;
        case update::Phase::Available:
            top = widgets::Status(ui, x, y, kStatusW, TR(L"Вышла версия ", L"Version ") + Utf8ToWide(up.latest) + TR(L"", L" is out"),
                                  colour::kSelected, version, 0);
            if (!game.mod.empty() && ui.Link(TR(L"Обновить", L"Update"), x, top - 30)) update::Run(false);
            break;
        default:
            widgets::Status(ui, x, y, kStatusW, game.mod.empty() ? TR(L"Мод не установлен",
                                                            L"Mod not installed") : TR(L"Всё готово", L"All set"),
                            game.mod.empty() ? colour::kError : colour::kSelected, version, game.mod.empty() ? 0 : 1);
        }
    }

    void Banner(ui::Ui& ui, const update::Status& up) {
        auto& g = ui.g;
        float cx = ui.W / 2, y = 250;
        g.Text(style::kPassed, cx, y, TR(L"Миссия пройдена!", L"Mission passed!"), colour::kGold, Edge::Bold, Align::Center);
        y += g.LineHeight(style::kPassed) + 6;
        g.Text(style::kPrice, cx, y, L"SA:COOP " + Utf8ToWide(up.latest) + (up.install ? TR(L" установлен", L" installed") : TR(L" обновлён", L" updated")),
               colour::kWhite, Edge::Bold, Align::Center);
        y += g.LineHeight(style::kPrice) + 6;
        g.Text(style::kPriceSmall, cx, y, TR(L"Респект +", L"Respect +"), colour::kWhite, Edge::Bold, Align::Center);
    }

    bool m_bannerShown = false;
    ULONGLONG m_bannerUntil = 0;
    std::minstd_rand m_rng;
    int m_hero = 0, m_next = -1;                      // kHeroes: shown, dissolving in (-1: none)
    uint64_t m_heroAt = GetTickCount64() + kHeroStays;  // the next change; during one, when it began
};

}  // namespace

std::unique_ptr<ui::Page> MakeMain() { return std::make_unique<Main>(); }

void FixHeroes(int n) { g_fixedHero = n; }

}  // namespace coop::launcher::pages
