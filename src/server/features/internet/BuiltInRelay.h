#pragma once
// The TURN relay every server takes when server.ini names none ("turn =" empty; "turn = off" takes none). Its spec, as
// TurnRelay reads it, is a string literal in TurnSpec.inc next to this file. That file is not in the repository (the
// relay's password would be public): the build of a release writes it from a secret. Without it there is no built-in
// relay.
namespace coop::server {

// in angle brackets: a file the build writes, not one of the sources
#if __has_include(<features/internet/TurnSpec.inc>)
inline constexpr const char kBuiltInTurn[] =
#include <features/internet/TurnSpec.inc>
    ;
#else
inline constexpr const char kBuiltInTurn[] = "";
#endif

}  // namespace coop::server
