#include "pages/settings/SettingsPage.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "common/lib/util/Util.h"
#include "entities/coop-config/CoopConfig.h"
#include "entities/game/Game.h"
#include "entities/settings/Settings.h"
#include "shared/lib/i18n/Lang.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

enum class Section { Game, Voice, Keys, Launcher, Count };
enum class Kind { Row, Field, Bars, Key };

struct Line {
    std::wstring label, value;
    Kind kind = Kind::Row;
    float level = 0;  // Bars
    int key = 0;      // Key: its virtual key
};

std::wstring OnOff(bool on) { return on ? TR(L"Вкл.", L"On") : TR(L"Выкл.", L"Off"); }
std::wstring PressKey() { return TR(L"Нажмите клавишу", L"Press a key"); }

std::wstring KeyName(int vk) {
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::wstring(1, (wchar_t)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    if (vk == VK_MBUTTON) return TR(L"Колесо мыши", L"Mouse wheel");
    if (vk == VK_XBUTTON1 || vk == VK_XBUTTON2) return vk == VK_XBUTTON1 ? L"Mouse 4" : L"Mouse 5";
    static const int kExtended[] = {VK_INSERT, VK_DELETE, VK_HOME, VK_END, VK_PRIOR, VK_NEXT, VK_LEFT, VK_RIGHT, VK_UP,
                                    VK_DOWN,   VK_RCONTROL, VK_RMENU, VK_DIVIDE, VK_NUMLOCK};
    bool extended = std::find(std::begin(kExtended), std::end(kExtended), vk) != std::end(kExtended);
    UINT scan = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    wchar_t name[64];
    if (scan && GetKeyNameTextW((LONG)(scan << 16 | (extended ? 1u << 24 : 0)), name, 64) > 0) return name;
    return L"#" + std::to_wstring(vk);
}

// the screen's sizes Windows offers (32 bits), the smallest first; 0x0 the game's own
std::vector<std::pair<int, int>> ScreenSizes() {
    std::vector<std::pair<int, int>> out{{0, 0}};
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i)
        if (dm.dmBitsPerPel == 32 && dm.dmPelsWidth >= 800 && dm.dmPelsHeight >= 600) out.push_back({(int)dm.dmPelsWidth, (int)dm.dmPelsHeight});
    std::sort(out.begin() + 1, out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<std::wstring> Microphones() {
    std::vector<std::wstring> out;
    for (UINT i = 0, n = waveInGetNumDevs(); i < n && i < 32; ++i) {
        WAVEINCAPSW caps{};
        out.push_back(waveInGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? caps.szPname : L"#" + std::to_wstring(i));
    }
    return out;
}

// the mod's keys: [keys] chat, enter_as_passenger, player_list, skins and the voice's push_to_talk_key
struct KeyEntry {
    const char* section;
    const char* key;
    int def;
};
const KeyEntry kKeys[] = {{"keys", "chat", 'T'}, {"keys", "enter_as_passenger", 'G'}, {"keys", "player_list", VK_F2},
                          {"keys", "skins", VK_F4}, {"voice", "push_to_talk_key", 'B'}};

class Settings : public ui::Page {
public:
    Settings() : m_sizes(ScreenSizes()), m_mics(Microphones()) { ReadName(); }
    bool Capturing() const override { return m_capture >= 0; }
    bool Busy() const override { return Capturing(); }
    void Shown() override { ReadName(); }

    void Frame(ui::Ui& ui) override {
        if (m_nameDir != game::CurrentDir()) ReadName();
        widgets::Screen(ui, TR(L"Настройки", L"Options"), Pic::Back5,
                        Capturing()                    ? TR(L"Нажмите клавишу, Esc - отмена", L"Press a key, Esc - cancel")
                        : m_section == Section::Keys ? TR(L"Enter - назначить клавишу", L"Enter - set the key")
                                                     : TR(L"Стрелки влево и вправо - изменить", L"Left and right arrows - change"));
        bool consumed = Capturing() && ui.In().key;  // the key just set must not start another capture (Enter)
        if (Capturing()) Capture(ui);
        std::vector<Line> lines = Build(ui);
        std::vector<std::pair<std::wstring, std::wstring>> sizes;
        float barsW = 0;  // a bars row: its label, the bars and the gaps (a stand-in text was wider and pushed the note down)
        for (size_t i = 0; i < lines.size(); ++i) {
            const Line& l = lines[i];
            if (l.kind == Kind::Bars) barsW = std::max(barsW, ui.g.Width(style::kItem, l.label) + ui.BarsWidth() + 168);
            else sizes.push_back({l.label, m_capture == (int)i ? PressKey() : l.value});  // the row is as wide as what it shows
        }
        const float x = 30, top = 136, w = std::max(widgets::RowsWidth(ui, sizes), std::ceil(barsW)), h = ui.ItemHeight();
        for (size_t i = 0; i < lines.size(); ++i) {
            Line& l = lines[i];
            float y = top + i * h;
            switch (l.kind) {
            case Kind::Row:
                if (int c = ui.Row(l.label, l.value, x, y, w)) Change((int)i, c, ui);
                break;
            case Kind::Field:
                ui.RowField(l.label, m_name, x, y, w, 20);
                if (m_name != m_nameWritten) {
                    coopcfg::Set("player", "name", WideToUtf8(m_name));
                    m_nameWritten = m_name;
                }
                break;
            case Kind::Bars:
                if (ui.Bars(l.label, l.level, x, y, w)) Level((int)i, l.level);
                break;
            case Kind::Key: {
                bool here = m_capture == (int)i;
                Colour c = here ? colour::kWhite : Duplicate(l.key) ? colour::kError : 0;
                std::wstring value = here ? PressKey() : l.value;
                if (ui.Row(l.label, value, x, y, w, c) == 2 && !Capturing() && !consumed) m_capture = (int)i, m_keyError.clear();
                break;
            }
            }
        }
        float bottom = top + lines.size() * h;
        if (!m_keyError.empty()) ui.g.Text(style::kBody, 90, bottom + 10, m_keyError, colour::kError);
        Notes(ui, x, w, bottom, std::min(ui.Focus(), (int)lines.size()), lines);
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
    }

private:
    // [game] name_tags: 0 nothing over the players' heads, 1 the name and the bars, 2 the bars alone
    static int Tags() { return coopcfg::Get("game", "name_tags") == "2" ? 2 : coopcfg::GetBool("game", "name_tags", true) ? 1 : 0; }

    void ReadName() {
        m_nameDir = game::CurrentDir();
        m_name = m_nameWritten = Utf8ToWide(coopcfg::Get("player", "name", "Player"));
    }

    std::vector<Line> Build(ui::Ui& ui) {
        const wchar_t* const sections[] = {TR(L"Игра", L"Game"), TR(L"Голос", L"Voice"), TR(L"Клавиши", L"Keys"), TR(L"Лаунчер", L"Launcher")};
        std::vector<Line> out;
        out.push_back({TR(L"Раздел", L"Section"), sections[(int)m_section]});
        auto row = [&](std::wstring label, std::wstring value) { out.push_back({std::move(label), std::move(value)}); };
        switch (m_section) {
        case Section::Game: {
            out.push_back({TR(L"Ник", L"Nickname"), m_name, Kind::Field});
            row(TR(L"Язык", L"Language"), Utf8ToWide(i18n::Name(i18n::Current())));
            bool windowed = coopcfg::GetBool("game", "windowed", false), borderless = coopcfg::GetBool("game", "borderless", false);
            row(TR(L"Экран", L"Screen"), !windowed ? TR(L"Полный экран", L"Full screen") : borderless ? TR(L"Без рамки", L"Borderless") : TR(L"В окне", L"Windowed"));
            int sw = coopcfg::GetInt("game", "width", 0), sh = coopcfg::GetInt("game", "height", 0);
            row(TR(L"Разрешение", L"Resolution"), sw > 0 && sh > 0 ? std::to_wstring(sw) + L"x" + std::to_wstring(sh) : TR(L"Как в игре",
                                                            L"As in the game"));
            row(TR(L"Заставки", L"Intro videos"), coopcfg::GetBool("game", "skip_intro", true) ? TR(L"Пропускать", L"Skip") : TR(L"Показывать", L"Show"));
            row(TR(L"Над головами", L"Above players"), Tags() == 2   ? TR(L"Только здоровье", L"Health only")
                                                    : Tags() == 1 ? TR(L"Ник и здоровье", L"Name and health")
                                                                  : TR(L"Ничего", L"Nothing"));
            bool blip = coopcfg::GetBool("game", "partner_blip", true), arrow = coopcfg::GetBool("game", "partner_arrow", true);
            row(TR(L"Метки игроков",
                   L"Player markers"), !blip ? TR(L"Нет", L"None") : arrow ? TR(L"Стрелки", L"Arrows") : TR(L"Точки", L"Dots"));
            row(TR(L"GPS к метке", L"GPS to the marker"), OnOff(coopcfg::GetBool("game", "gps", true)));
            break;
        }
        case Section::Voice: {
            row(TR(L"Голосовой чат", L"Voice chat"), OnOff(coopcfg::GetBool("voice", "enabled", true)));
            bool always = coopcfg::GetBool("voice", "always_on", false), toggle = coopcfg::GetBool("voice", "toggle", false);
            row(TR(L"Режим", L"Mode"), always ? TR(L"Всегда", L"Always") : toggle ? TR(L"Нажать клавишу", L"Press the key") : TR(L"Удерживать клавишу",
                                                            L"Hold the key"));
            int key = coopcfg::GetInt("voice", "push_to_talk_key", 'B');
            out.push_back({TR(L"Клавиша", L"Key"), KeyName(key), Kind::Key, 0, key});
            const wchar_t* const proximity[] = {TR(L"Не меняется",
                                                   L"Same volume"), TR(L"Тише вдали",
                                                            L"Quieter far away"), TR(L"До 60 м", L"Up to 60 m")};
            int p = std::clamp(coopcfg::GetInt("voice", "proximity", 1), 0, 2);
            row(TR(L"Громкость вдали", L"At a distance"), proximity[p]);
            int mic = coopcfg::GetInt("voice", "mic_device", -1);
            row(TR(L"Микрофон", L"Microphone"), mic >= 0 && mic < (int)m_mics.size() ? m_mics[mic] : TR(L"По умолчанию", L"Default"));
            out.push_back({TR(L"Громкость", L"Volume"), L"", Kind::Bars, std::clamp(coopcfg::GetFloat("voice", "volume", 1) / 2, 0.0f, 1.0f)});
            out.push_back({TR(L"Чувствительность", L"Sensitivity"), L"", Kind::Bars, std::clamp(coopcfg::GetFloat("voice", "mic_gain", 1) / 2, 0.0f, 1.0f)});
            break;
        }
        case Section::Keys: {
            const wchar_t* labels[] = {TR(L"Чат", L"Chat"), TR(L"Сесть пассажиром",
                                                            L"Enter as a passenger"), TR(L"Игроки", L"Players"),
                                       TR(L"Скины", L"Skins"), TR(L"Голос", L"Voice")};
            for (int i = 0; i < 5; ++i) {
                int key = coopcfg::GetInt(kKeys[i].section, kKeys[i].key, kKeys[i].def);
                out.push_back({labels[i], KeyName(key), Kind::Key, 0, key});
            }
            break;
        }
        case Section::Launcher: {
            const settings::Folder* f = settings::Current();
            const auto& s = settings::Get();
            std::wstring folder = TR(L"Папка игры", L"Game folder");
            row(folder, f ? f->name.c_str() : TR(L"Не выбрана", L"Not chosen"));
            row(TR(L"Обновлять мод", L"Update the mod"), s.autoUpdate ? TR(L"Автоматически",
                                                            L"Automatically") : TR(L"Спрашивать",
                                                            L"Ask first"));
            row(TR(L"После запуска", L"After launch"), s.after == settings::After::Minimize ? TR(L"Свернуть", L"Minimize")
                                                          : s.after == settings::After::Close   ? TR(L"Закрыть", L"Close")
                                                                                                : TR(L"Оставить", L"Keep open"));
            row(TR(L"Статус в Discord", L"Discord status"), OnOff(coopcfg::GetBool("discord", "enabled", true)));
            row(TR(L"Вход через Steam", L"Join through Steam"), OnOff(coopcfg::GetBool("steam", "enabled", true)));
            row(TR(L"Звуки меню", L"Menu sounds"), OnOff(s.sounds));
            out.push_back({TR(L"Громкость", L"Volume"), L"", Kind::Bars, s.volume});
            break;
        }
        default: break;
        }
        return out;
    }

    // a row changed: +1 / -1 with the keys, 2 with Enter or a click
    void Change(int row, int c, ui::Ui& ui) {
        int step = c == -1 ? -1 : 1;
        if (row == 0) {
            int n = (int)Section::Count;
            m_section = (Section)(((int)m_section + step + n) % n);
            m_capture = -1, m_keyError.clear();
            ui.Again();
            return;
        }
        auto toggle = [](const char* section, const char* key, bool def) { coopcfg::SetBool(section, key, !coopcfg::GetBool(section, key, def)); };
        switch (m_section) {
        case Section::Game:
            switch (row) {
            case 2: {
                i18n::Use(i18n::Next(i18n::Current(), step));  // the launcher speaks the mod's language
                coopcfg::Set("player", "language", i18n::Code(i18n::Current()));
                break;
            }
            case 3: {
                int mode = !coopcfg::GetBool("game", "windowed", false) ? 0 : coopcfg::GetBool("game", "borderless", false) ? 2 : 1;
                mode = (mode + step + 3) % 3;
                coopcfg::SetBool("game", "windowed", mode != 0);
                coopcfg::SetBool("game", "borderless", mode == 2);
                break;
            }
            case 4: {
                std::pair<int, int> now{coopcfg::GetInt("game", "width", 0), coopcfg::GetInt("game", "height", 0)};
                int at = (int)(std::find(m_sizes.begin(), m_sizes.end(), now) - m_sizes.begin()), n = (int)m_sizes.size();
                if (at >= n) at = 0;
                auto next = m_sizes[(at + step + n) % n];
                coopcfg::SetInt("game", "width", next.first);
                coopcfg::SetInt("game", "height", next.second);
                break;
            }
            case 5: toggle("game", "skip_intro", true); break;
            case 6: coopcfg::SetInt("game", "name_tags", (Tags() + step + 3) % 3); break;
            case 7: {
                bool blip = coopcfg::GetBool("game", "partner_blip", true), arrow = coopcfg::GetBool("game", "partner_arrow", true);
                int mode = !blip ? 0 : arrow ? 2 : 1;
                mode = (mode + step + 3) % 3;
                coopcfg::SetBool("game", "partner_blip", mode != 0);
                if (mode) coopcfg::SetBool("game", "partner_arrow", mode == 2);
                break;
            }
            case 8: toggle("game", "gps", true); break;
            }
            break;
        case Section::Voice:
            switch (row) {
            case 1: toggle("voice", "enabled", true); break;
            case 2: {
                int mode = coopcfg::GetBool("voice", "always_on", false) ? 2 : coopcfg::GetBool("voice", "toggle", false) ? 1 : 0;
                mode = (mode + step + 3) % 3;
                coopcfg::SetBool("voice", "always_on", mode == 2);
                coopcfg::SetBool("voice", "toggle", mode == 1);
                break;
            }
            case 4: coopcfg::SetInt("voice", "proximity", (std::clamp(coopcfg::GetInt("voice", "proximity", 1), 0, 2) + step + 3) % 3); break;
            case 5: {
                int n = (int)m_mics.size() + 1;  // -1 the default one
                coopcfg::SetInt("voice", "mic_device", (coopcfg::GetInt("voice", "mic_device", -1) + 1 + step + n) % n - 1);
                break;
            }
            }
            break;
        case Section::Launcher: {
            auto& s = settings::Get();
            switch (row) {
            case 1: {
                if (c == 2) return ui.Go(ui::PageId::Folders);
                int n = (int)s.folders.size();
                if (n > 1) {
                    settings::Use(s.folders[(s.current + step + n) % n].path);
                    game::Recheck();
                }
                return;
            }
            case 2: s.autoUpdate = !s.autoUpdate; break;
            case 3: s.after = (settings::After)(((int)s.after + step + 3) % 3); break;
            case 4: return toggle("discord", "enabled", true);  // the mod's: coop.ini
            case 5: return toggle("steam", "enabled", true);
            case 6:
                s.sounds = !s.sounds;
                ui::SetSoundOn(s.sounds);
                break;
            }
            settings::Save();
            break;
        }
        default: break;
        }
    }

    void Level(int row, float level) {
        if (m_section == Section::Voice) coopcfg::SetFloat("voice", row == 6 ? "volume" : "mic_gain", level * 2);
        if (m_section == Section::Launcher && row == 7) {
            settings::Get().volume = level;
            ui::SetVolume(level);
            settings::Save();
        }
    }

    // the key being set: the next key pressed, Esc leaves it as it was; F9 and U are the mod's own
    void Capture(ui::Ui& ui) {
        int vk = ui.In().key;
        if (!vk) return;
        int row = m_capture;
        m_capture = -1;
        if (vk == VK_ESCAPE) return;
        if (vk == VK_F9 || vk == 'U') {
            m_keyError = TR(L"Клавиши F9 и U уже открывают окна мода. Выберите другую.",
                            L"F9 and U already open the mod's windows. Choose another key.");
            return;
        }
        const KeyEntry& k = m_section == Section::Voice ? kKeys[4] : kKeys[row - 1];
        coopcfg::SetInt(k.section, k.key, vk);
        ui::Play(ui::Sound::Select);
        ui.Again();
    }

    // one key for two actions of the mod
    bool Duplicate(int key) const {
        int same = 0;
        for (const KeyEntry& k : kKeys) same += coopcfg::GetInt(k.section, k.key, k.def) == key;
        return same > 1;
    }

    void Notes(ui::Ui& ui, float x, float w, float bottom, int focus, const std::vector<Line>& lines) {
        const wchar_t* text = nullptr;
        if (focus == 0) text = TR(L"Стрелки влево и вправо открывают другие разделы: голос, клавиши, лаунчер.", L"The left and right arrows open the other sections: voice, keys, launcher.");
        else if (m_section == Section::Game && focus == 3) text = TR(L"Без рамки: игра идёт в окне на весь экран. Так удобнее "
                                                            L"переключаться на другие программы.",
                                                            L"Borderless: the game runs in a full-screen window, so "
                                                            L"it is easier to switch to other programs.");
        else if (m_section == Section::Game && focus == 4) text = TR(L"«Как в игре»: разрешение берётся из настроек самой игры.",
                                                            L"\"As in the game\": the resolution comes from the "
                                                            L"game's own settings.");
        else if (m_section == Section::Voice && focus == 4) text = TR(L"Чем дальше напарник, тем тише его голос. С настройкой "
                                                            L"«До 60 м» его не слышно дальше 60 метров и из другого "
                                                            L"помещения.",
                                                            L"The farther away a partner is, the quieter their voice. "
                                                            L"With \"Up to 60 m\" you do not hear them from farther "
                                                            L"away or from another interior.");
        else if (m_section == Section::Voice && focus == 2) text = TR(L"«Удерживать клавишу»: микрофон работает, пока клавиша "
                                                            L"зажата. «Нажать клавишу»: первое нажатие включает "
                                                            L"микрофон, второе выключает.",
                                                            L"\"Hold the key\": the microphone works while the key is "
                                                            L"held. \"Press the key\": the first press turns the "
                                                            L"microphone on, the second one turns it off.");
        else if (m_section == Section::Keys) text = TR(L"F9 открывает окно SA:COOP, U открывает анимации. Эти клавиши "
                                                       L"изменить нельзя.",
                                                       L"F9 opens the SA:COOP window, U opens the animations. These "
                                                       L"keys cannot be changed.");
        else if (m_section == Section::Launcher && focus == 4) text = TR(L"Друзья в Discord видят, что вы играете в SA:COOP.", L"Friends in Discord see that you play SA:COOP.");
        else if (m_section == Section::Launcher && focus == 5) text = TR(L"Хост приглашает друга через Steam, и игра друга "
                                                            L"подключается сама. В это время в профиле Steam видна "
                                                            L"игра «Spacewar».",
                                                            L"The host invites a friend through Steam, and the "
                                                            L"friend's game joins by itself. Meanwhile the Steam "
                                                            L"profile shows the game \"Spacewar\".");
        else if (m_section == Section::Launcher && focus == 2) text = TR(L"«Автоматически»: новая версия ставится при запуске "
                                                            L"лаунчера, если игра закрыта. «Спрашивать»: только после "
                                                            L"нажатия «Обновить».",
                                                            L"\"Automatically\": a new version is installed when the "
                                                            L"launcher starts and the game is closed. \"Ask first\": "
                                                            L"only after you press \"Update\".");
        else if (m_section != Section::Launcher) text = TR(L"Изменения вступят в силу при следующем запуске игры.",
                                                           L"Changes take effect the next time the game starts.");
        if (!text) return;
        std::wstring title = focus < (int)lines.size() ? lines[focus].label : lines[0].label;
        widgets::NoteBeside(ui, x, w, bottom + (m_keyError.empty() ? 0 : 30), title, text);
    }

    Section m_section = Section::Game;
    std::vector<std::pair<int, int>> m_sizes;
    std::vector<std::wstring> m_mics;
    std::wstring m_name, m_nameWritten, m_nameDir, m_keyError;
    int m_capture = -1;
};

}  // namespace

std::unique_ptr<ui::Page> MakeSettings() { return std::make_unique<Settings>(); }

}  // namespace coop::launcher::pages
