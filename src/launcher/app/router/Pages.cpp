#include "app/router/Router.h"
#include "pages/folders/FoldersPage.h"
#include "pages/help/HelpPage.h"
#include "pages/host/HostPage.h"
#include "pages/install/InstallPage.h"
#include "pages/join/JoinPage.h"
#include "pages/main/MainPage.h"
#include "pages/network/NetworkPage.h"
#include "pages/saves/SavesPage.h"
#include "pages/settings/SettingsPage.h"
#include "pages/start/StartPage.h"
#include "pages/updates/UpdatesPage.h"

namespace coop::launcher::app {

std::unique_ptr<ui::Page> MakePage(ui::PageId id) {
    switch (id) {
    case ui::PageId::Start: return pages::MakeStart();
    case ui::PageId::Host: return pages::MakeHost();
    case ui::PageId::Saves: return pages::MakeSaves();
    case ui::PageId::Join: return pages::MakeJoin();
    case ui::PageId::Settings: return pages::MakeSettings();
    case ui::PageId::Updates: return pages::MakeUpdates();
    case ui::PageId::Help: return pages::MakeHelp();
    case ui::PageId::Install: return pages::MakeInstall();
    case ui::PageId::Network: return pages::MakeNetwork();
    case ui::PageId::Folders: return pages::MakeFolders();
    case ui::PageId::Main:
    default: return pages::MakeMain();
    }
}

}  // namespace coop::launcher::app
