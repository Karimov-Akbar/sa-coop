#pragma once
// The interface's languages. A text stands in the code in Russian and in English, TR("Подключиться", "Connect"); the other
// languages are tables by the English text, one file each in common/config/texts, so a text left without a translation
// shows in English. tools/i18n_check.py finds such texts and the ones whose %s do not match.
#include <string>
#include <string_view>

namespace coop::i18n {

enum class Lang { Ru, En, Pt, Es, Zh, Id, Pl, De, Uk, Tr, Fr, Count };

Lang Current();
void Use(Lang lang);

const char* Code(Lang lang);                // "pt": [player] language of coop.ini
const char* Name(Lang lang);                // "Português", as its speakers write it (UTF-8)
Lang FromCode(std::string_view code);       // of coop.ini, no matter the case; one this version does not know: English
Lang Next(Lang lang, int step);             // round the list
Lang OfSystem(unsigned short langId);       // Windows' LANGID

// The macro TR calls it with literals: the pointer given back lives as long as the program.
const char* Tr(const char* ru, const char* en) __attribute__((format_arg(1), format_arg(2)));
const wchar_t* Tr(const wchar_t* ru, const wchar_t* en);
// The server's own lines come ready in Russian and English, its names and numbers in them already: in another language the
// line is found by its English form. One of an unknown form stays in English.
std::string FromServer(const std::string& ru, const std::string& en);

// Chinese has no spaces: a line may end between its characters, but not before a comma or after an opening bracket.
bool MayBreak(wchar_t before, wchar_t after);
bool Ideograph(wchar_t c);

}  // namespace coop::i18n
