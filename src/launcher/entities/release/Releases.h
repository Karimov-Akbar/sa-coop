#pragma once
#include <vector>

#include "entities/release/Release.h"

namespace coop::launcher::release {

enum class State { Loading, Ready, Failed };

// The releases of SA:COOP from GitHub, fetched at start and when their page opens (an answer holds for ten minutes); the
// last answer is kept on disk, so the news show at once and without a connection.
void Fetch();
State Status();
const std::vector<Release>& All();
const Release* Latest();

}  // namespace coop::launcher::release
