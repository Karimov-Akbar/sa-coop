#pragma once
#include <vector>
#include "app/router/Router.h"

namespace coop::launcher::app {

constexpr const wchar_t* kWindowClass = L"SACOOPLauncher";

// The launcher's window without the frame of Windows (its own buttons and title band), resizable from 960x540, and its
// message loop. Returns the exit code.
int RunWindow(Router& router);

// Draws one pass of the router's top page into a PNG of w x h pixels and returns whether it was written (tests).
// A page into a PNG without a window (tests); events: input passes before the picture, as the window would make them
bool RenderShot(Router& router, int w, int h, const wchar_t* png, const std::vector<ui::Input>& events = {});

}  // namespace coop::launcher::app
