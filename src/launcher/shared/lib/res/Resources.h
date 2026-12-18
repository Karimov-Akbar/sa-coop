#pragma once
#include <string_view>

namespace coop::launcher::res {

// The bytes of an RCDATA resource of the exe (launcher.rc), empty when it is missing.
std::string_view Bytes(const wchar_t* name);

}  // namespace coop::launcher::res
