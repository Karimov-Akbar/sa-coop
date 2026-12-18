#pragma once
#include <string>

namespace coop::launcher::shell {

// The folder chooser of Windows; empty when the player closes it. The path ends with a backslash.
std::wstring PickFolder(const std::wstring& start = L"");
void Open(const std::wstring& urlOrPath);   // a link in the browser, a folder in Explorer
void ShowInExplorer(const std::wstring& file);
bool Restart(bool asAdmin);                  // starts the launcher again (elevated when asked) and returns true
std::wstring ClipboardText();                // one line of the clipboard's text, trimmed; empty when there is none

}  // namespace coop::launcher::shell
