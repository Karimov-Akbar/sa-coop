#pragma once

#include <cstddef>
#include <cstring>

namespace coop::missions {

// CMessages puts a text's numbers into its "~1~" (InsertNumberInString 0x69DE90, up to 11 characters for -2147483648)
// and the keys' names into its "~k~~ACTION~" (InsertPlayerControlKeysInString 0x69E160) in stack buffers of 400 with no
// bound (AddMessageWithNumber 0x69E360, Display 0x69EFC0), CHud::SetHelpMessage in its own of 400. A text from the
// network of 133 "~1~" wrote 1463 bytes over a return address (audit 09.12). Its worst case must fit. A key's name is
// the player's own (its GXT, its controls): 32 past the shortest token ("~k~~GO_LEFT~") is room for any.
inline bool FitsGameText(const char* t) {
    size_t len = strlen(t), numbers = 0, keys = 0;
    for (size_t i = 0; i + 2 < len; ++i)  // overlapping ones too: never fewer than the game finds
        if (t[i] == '~' && t[i + 2] == '~') numbers += t[i + 1] == '1', keys += t[i + 1] == 'k';
    return numbers <= 6 && len + 8 * numbers + 32 * keys < 400;
}

}  // namespace coop::missions
