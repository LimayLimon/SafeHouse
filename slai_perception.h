#pragma once
#include <algorithm>
#include <cmath>
namespace slai_perception {
struct Point {float x,y,z;};
inline bool finite(Point p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
// Ground-light sprites can be quads, strips or skinned meshes. Use the
// illuminated ellipse INSCRIBED in the projected mesh bounds, not the quad corners.
struct Footprint {
    Point center{};
    float rx=0,ry=0,angle=0;
    bool valid()const{return finite(center)&&std::isfinite(rx)&&std::isfinite(ry)&&std::isfinite(angle)&&rx>=10&&ry>=10&&rx<=2000&&ry<=2000;}
    bool contains(Point feet)const{
        if(!valid()||!finite(feet)||std::abs(feet.z-center.z)>100.f)return false;
        const float dx=feet.x-center.x,dy=feet.y-center.y;
        const float c=std::cos(angle),s=std::sin(angle);
        const float x=(c*dx+s*dy)/rx,y=(-s*dx+c*dy)/ry;
        return x*x+y*y<=1.f;
    }
};
struct Exposure {
    float seconds=0;
    void step(bool inside,float dt){seconds=inside?std::min(5.f,seconds+std::clamp(dt,0.f,0.1f)):0.f;}
    int level()const{return seconds>=4.f?3:seconds>=1.f?2:seconds>0.f?1:0;}
};
// An interruption may be useful, but must not take over a close fight.
inline bool combatReward(bool heal,int hp,int maxHp,float targetRange,float rewardRange,bool active){
    if(heal)return hp<maxHp&&(active||hp*100<=maxHp*55||targetRange>450.f)&&rewardRange<=650.f;
    return targetRange>=550.f&&rewardRange<=220.f;
}
// Shared movement envelope for all improvised surface searches, not just
// the last ballistic test. Actual apex must allow clearance above landing.
constexpr float maxAscent=1000.f,maxSpan=1600.f,maxDrop=450.f,maxApex=1180.f,maxFlight=3.6f;
// Unauthored surfaces must fit the configured contextual jump envelope.
inline bool naturalSurface(float dz,float span){return std::isfinite(dz)&&std::isfinite(span)&&dz>=-maxDrop&&dz<=maxAscent&&span>=60.f&&span<=maxSpan;}
// An active aggressor matters even with a full wallet. Failed approach,
 // low health or unavailable attacks favor retreat rather than passive wandering.
enum class Response {None,Engage,Retreat};
inline Response threatResponse(bool danger,bool liveTarget,bool stalled,bool canFight,bool scared,int hp,int maxHp){
    if(!danger)return Response::None;
    if(!liveTarget||stalled||!canFight||scared||maxHp<=0||hp*100<maxHp*35)return Response::Retreat;
    return Response::Engage;
}
inline bool reachableRewardHeight(float dz,float range){
    return std::isfinite(dz)&&std::isfinite(range)&&std::abs(dz)<=1800.f&&range<=2000.f;
}
inline float rewardCost(float distance,float dz,bool heal,int hp,int maxHp){
    const float urgency=heal&&maxHp>0?(hp*100<=maxHp*55?1000.f:550.f):0.f;
    return distance+0.35f*std::abs(dz)-urgency;
}
inline bool boundedArc(float vz,float gravity,float flight,float maxApex,float maxTime){
    return std::isfinite(vz)&&std::isfinite(gravity)&&std::isfinite(flight)&&gravity>0&&vz>=0&&flight>0&&flight<=maxTime&&vz*vz/(2.f*gravity)<=maxApex;
}
}
