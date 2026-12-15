#pragma once
#include <algorithm>
#include <cmath>
namespace slai_perception {
struct Point {float x,y,z;};
inline bool finite(Point p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
// Vertical projection onto a real ground-light triangle; reject another floor.
inline bool inside(Point p,Point a,Point b,Point c){
    if(!finite(p)||!finite(a)||!finite(b)||!finite(c))return false;
    const float d=(b.y-c.y)*(a.x-c.x)+(c.x-b.x)*(a.y-c.y);
    if(std::abs(d)<0.01f)return false;
    const float u=((b.y-c.y)*(p.x-c.x)+(c.x-b.x)*(p.y-c.y))/d;
    const float v=((c.y-a.y)*(p.x-c.x)+(a.x-c.x)*(p.y-c.y))/d;
    const float w=1-u-v;
    return u>=-0.001f&&v>=-0.001f&&w>=-0.001f&&std::abs(p.z-(u*a.z+v*b.z+w*c.z))<=45.f;
}
struct Exposure {
    float seconds=0;
    // Only uninterrupted presence in the illuminated footprint escalates.
    void step(bool inside,float dt){seconds=inside?std::min(5.f,seconds+std::clamp(dt,0.f,0.1f)):0.f;}
    int level()const{return seconds>=4.f?3:seconds>=1.f?2:seconds>0.f?1:0;}
};
}
