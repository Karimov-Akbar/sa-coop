#pragma once
// The road route to the map target on the radar while driving (Gps.cpp).
#include <cstdint>
#include <map>

#include "shared/game/Types.h"

namespace coop::gps {

// Waypoints' hook of CRadar::DrawBlips calls it before the blips, so the route lies under them. remote: the other
// players' waypoint the route goes to when this player has none of its own (the one set last), null for none;
// remoteColour: the colour its player chose for its mark, null for none (a red route).
void DrawRoute(const game::CVector2D* remote, const game::CRGBA* remoteColour);
#ifdef COOP_TESTBOT
// Test-only: find a route between two points and return its geometry summary (nodes 0 when none).
struct DebugRouteStats {
    int nodes = 0;
    float firstX = 0, firstY = 0, lastX = 0, lastY = 0;
    float maxStep = 0, totalLength = 0;
};
DebugRouteStats DebugRoute(float fromX, float fromY, float fromZ, float toX, float toY);
int DebugRouteSize(float fromX, float fromY, float fromZ, float toX, float toY);
#endif

}  // namespace coop::gps
