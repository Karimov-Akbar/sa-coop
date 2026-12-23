#include "pages/network/NetworkPage.h"

#include <algorithm>

#include "features/netcheck/NetCheck.h"
#include "shared/lib/i18n/Lang.h"
#include "widgets/chrome/Chrome.h"

namespace coop::launcher::pages {

using namespace gfx;

namespace {

Colour Of(netcheck::Mark m) {
    switch (m) {
    case netcheck::Mark::Good: return colour::kSelected;
    case netcheck::Mark::Warn: return colour::kGold;
    case netcheck::Mark::Bad: return colour::kError;
    default: return colour::kNormal;
    }
}

class Network : public ui::Page {
public:
    Network() { netcheck::Run(); }
    int FirstFocus() const override { return 6; }  // «Проверить снова», after the six rows
    bool Busy() const override { return netcheck::Running(); }

    void Frame(ui::Ui& ui) override {
        widgets::Screen(ui, TR(L"Проверка связи",
                               L"Connection check"), Pic::Back3, TR(L"Enter или щелчок - выбрать",
                                                            L"Enter or click - select"));
        netcheck::Result r = netcheck::Get();
        const netcheck::Item* items[] = {&r.internet, &r.upnp, &r.firewall, &r.outer, &r.tools, &r.zerotier};
        const std::wstring labels[] = {TR(L"Интернет", L"Internet"),         TR(L"Порт через UPnP", L"Port through UPnP"),
                                       TR(L"Брандмауэр", L"Firewall"),       TR(L"Внешний IP", L"External IP"),
                                       TR(L"VPN и zapret", L"VPN and zapret"), TR(L"Узел ZeroTier", L"ZeroTier node")};
        std::vector<std::pair<std::wstring, std::wstring>> list;
        for (int i = 0; i < 6; ++i) list.push_back({labels[i], items[i]->mark == netcheck::Mark::Wait ? L"..." : items[i]->value});
        const float x = 30, top = 136, w = widgets::RowsWidth(ui, list);
        for (int i = 0; i < 6; ++i) ui.Row(labels[i], list[i].second, x, top + i * ui.ItemHeight(), w, Of(items[i]->mark));
        // the result right of the rows under the picture (under them it ran into «Проверить снова», 09.12)
        float nx = x + w + 40, nw = std::min(470.0f, ui.W - 40 - nx), ny = 420;
        if (nw < 300) nx = 90, nw = 640, ny = top + 6 * ui.ItemHeight() + 24;
        if (r.done) {
            ny += widgets::Note(ui, nx, ny, nw, TR(L"Итог", L"Result"), r.summary) + 12;
            if (r.canAllow && ui.Link(TR(L"Разрешить в брандмауэре", L"Allow in the firewall"), nx, ny)) {
                if (netcheck::AllowServer()) m_asked = true;
            }
            if (m_asked) ui.g.Wrapped(style::kBody, nx, ny + 30, nw, TR(L"Подтвердите запрос Windows, потом проверьте ещё раз.",
                                                            L"Confirm the Windows prompt, then check again."), colour::kDim);
        } else {
            ui.g.Wrapped(style::kBody, nx, ny, nw, TR(L"Проверяем. Это займёт до 20 секунд.",
                                                      L"Checking. This takes up to 20 seconds."), colour::kDim);
        }
        if (ui.Item(TR(L"Проверить ещё раз", L"Check again"), 30, ui.H - 160, !netcheck::Running())) {
            m_asked = false;
            netcheck::Run();
        }
        if (ui.Item(TR(L"Назад", L"Back"), 30, ui.H - 110)) ui.Back();
    }

private:
    bool m_asked = false;
};

}  // namespace

std::unique_ptr<ui::Page> MakeNetwork() { return std::make_unique<Network>(); }

}  // namespace coop::launcher::pages
