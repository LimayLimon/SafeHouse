#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include "slai_apotheosis.h"
namespace slai_appearance {
// Session-only visual experiment; does not change SlaiNet, collision, or saves.
struct Color { const char* name; int hue; };
inline constexpr std::array<Color,9> colors{{
    {"Crimson", 355}, {"Gold", 43}, {"Emerald", 130}, {"Turquoise", 175},
    {"Blue", 215}, {"Violet", 275}, {"Magenta", 315}, {"Orange", 25}, {"White (desaturate)", 360}
}};
enum class Mode { Off, BlueOnly, AllColors };
struct Settings {
    bool enabled=false;
    bool apotheosisGlow=true;
    int scale=130, color=0, strength=100;
    Mode mode=Mode::BlueOnly;
};
inline Settings settings;
inline const char* modeName(Mode mode) {
    switch(mode){case Mode::BlueOnly:return "Blue / cyan";case Mode::AllColors:return "Whole model (colors)";default:return "Off";}
}
// Integer-valued float (exact in IEEE-754): zero disables; 361 hues including white,
// 101 intensity steps; high field selects blue-only or all chromatic pixels.
inline bool visible() { return settings.enabled||slai_apotheosis::state.active(); }
// Preview codes are below 100000. A positive high field marks the form's
// pulsing emissive rim, leaving the original recolor code in the low field.
// All combined integer values fit exactly in a float (max < 6.5 million).
inline constexpr int glowField=100000;
inline float recolorCode(float gameTime=0.f) {
    if(slai_apotheosis::state.active()){
        const int base=1+colors[0].hue+361*100;
        if(!settings.apotheosisGlow)return float(base);
        const float phase=std::isfinite(gameTime)?std::fmod(gameTime,2.4f)*6.283185307f/2.4f:0.f;
        const int pulse=std::clamp(int(std::lround((0.55f+0.45f*std::sin(phase))*63.f)),0,63);
        return float(base+glowField*(pulse+1));
    }
    if(!settings.enabled || settings.mode==Mode::Off || settings.strength<=0) return 0.f;
    const int hue=colors[std::clamp(settings.color,0,int(colors.size())-1)].hue;
    const int strength=std::clamp(settings.strength,0,100);
    return float(1+hue+361*(strength+101*(settings.mode==Mode::AllColors?1:0)));
}
inline float scale() { if(slai_apotheosis::state.active())return slai_apotheosis::visualScale; return settings.enabled?float(std::clamp(settings.scale,100,140))/100.f:1.f; }
inline void reset(){settings=Settings{};}
}
