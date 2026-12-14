#pragma once
#include <algorithm>
#include <cmath>

namespace slai_activation {
constexpr float enter_radius = 1500.f;
constexpr float leave_radius = 1800.f;
constexpr float pickup_enter_radius = 2000.f;
constexpr float pickup_leave_radius = 2300.f;
constexpr float refresh_seconds = .25f;
constexpr float refresh_motion = 150.f;
inline bool IsPickupClass(int cid) { return cid == 0x5B || cid == 0x5D; }
inline bool Within(float distance, float native_radius, bool active, bool pickup = false, float scale = 1.f) {
    if (!std::isfinite(distance) || distance < 0.f || !(native_radius > 0.f)) return false;
    const float cap = pickup ? (active ? pickup_leave_radius : pickup_enter_radius)
                             : (active ? leave_radius : enter_radius);
    return distance < std::min(native_radius, cap*std::clamp(scale,1.f,1.4f));
}
// Prefer the local drop region only when Slai is nearby and appreciably closer
// than the actual player. No attribution of the kill is assumed.
inline bool PreferLocalDrop(float slaiDistance, float playerDistance, bool hasPlayer) {
    return std::isfinite(slaiDistance) && slaiDistance >= 0.f &&
           slaiDistance < pickup_enter_radius &&
           (!hasPlayer || (std::isfinite(playerDistance) && slaiDistance + 100.f < playerDistance));
}
inline bool Refresh(bool was, bool now, bool new_world, float elapsed, float motion) {
    return was != now || (now && (new_world || elapsed < 0.f || elapsed >= refresh_seconds || motion >= refresh_motion));
}
}
