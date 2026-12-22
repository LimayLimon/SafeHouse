#pragma once
#include <algorithm>
namespace slai_apotheosis {
enum class Mode { Off, Timed, Manual };
inline constexpr float duration=30.f, visualScale=2.0f;
inline constexpr int baseHP=1000, damagePercent=200, vampPercent=50;
struct State {
    Mode mode=Mode::Off;
    float rage=0.f, remaining=0.f, quiet=0.f;
    bool lowBonus=false;
    bool active() const { return mode!=Mode::Off; }
    void add(float amount) {
        if(active())return;
        rage=std::clamp(rage+amount,0.f,100.f);quiet=5.f;
    }
    void start(Mode m) { mode=m;remaining=m==Mode::Timed?duration:0.f; rage=0.f;quiet=0.f;lowBonus=false; }
    void tick(float dt) {
        if(mode==Mode::Timed)remaining=std::max(0.f,remaining-dt);
        else if(mode==Mode::Off){quiet=std::max(0.f,quiet-dt);if(quiet<=0.f)rage=std::max(0.f,rage-2.f*dt);}
    }
    bool ready() const {return !active()&&rage>=100.f;}
    bool expired() const {return mode==Mode::Timed&&remaining<=0.f;}
};
inline State state;
// Map temporary HP into the unchanged v1 persistent profile. Never round a
// living character to zero or write a four-digit capacity to the normal save.
inline int mapHP(int hp,int from,int to){
    if(hp<=0||from<=0||to<=0)return 0;
    return std::clamp((hp*to+from/2)/from,1,to);
}
}
