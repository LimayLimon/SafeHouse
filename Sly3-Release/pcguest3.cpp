#include "pcguest3.h"
#include "activate.h"
#include "ai.h"
#include "aijobs.h"
#include "animfind.h"
#include "asega.h"
#include "clock.h"
#include "debugmenu.h"
#include "guard.h"
#include "po.h"
#include "regionids.h"
#include "so.h"
#include "sw.h"
#include "game/sly3.h"
#include <algorithm>
#include <array>
#include <random>
#include <cmath>
#include <cstdio>

namespace {
constexpr unsigned Aim=0x10, Jump=0x20, Roll=0x40, Attack=0x80, Run=8;
// Only clip references supplied by the user; resolve from the owned installed group.
constexpr std::array<int,3> IdleClips{152281,152282,152283};
constexpr int Walk=145490, Forward=8938, Back=8940,
    Left=8942, Right=8944, Die=9170, Leap=25221, Song=145527, Punch=148055, Area=148058;
struct State {
    SW* world=nullptr; unsigned serial=0; LO* actor=nullptr;
    ASEGA* pose=nullptr; int clip=-1; unsigned previous=0;
    bool aiming=false, selecting=false, flight=false, hit=false, valid=false;
    int attack=0, lastIdle=-1; float attackTime=0, attackEnd=0, heading=0, jumpEnd=0;
    glm::vec3 dest{0.f},oldGravity{0.f};
    float flightStart=0.f;
} s;
bool Live() { return g_psw && s.world==g_psw && s.serial==g_psw->serial && s.actor; }
ASEG* Find(ALO* p, int id) {
    for(int oid: {sly3::OidFromUsa(id),id}) {
        for(LO* q:AploOfOid(g_psw,oid)) {
            if(!q||q->Cid()!=sly3::CID_ASEG||!FLoInParentChain(q,p)) continue;
            auto* a=static_cast<ASEG*>(q);
            auto* d=PasegdOf(a);
            if(!d||!std::isfinite(d->tMax)||d->tMax<0.03f) continue;
            for(const auto& ch:d->achn) {
                ALO* target=nullptr; XF* xf=nullptr;
                if(FEnhancedPoseTarget(a,p,ch,&target,&xf)) return a;
            }
        }
    }
    return nullptr;
}
bool Pose(ALO* p,int id,bool loop) {
    if(s.clip==id&&s.pose&&!FAsegaRetracted(s.pose)) return true;
    auto* a=Find(p,id);
    if(!a) return false;
    RetractAsegaPp(&s.pose);
    s.clip=id;
    ApplyAsegCur(a,p,0.f,1.f,1|(loop?8:0x20)|ASEGAPL_ShotVisual|ASEGAPL_EnhancedBody,&s.pose);
    return s.pose!=nullptr;
}
bool IsIdle(int id) {
    return std::find(IdleClips.begin(),IdleClips.end(),id)!=IdleClips.end();
}
bool StartIdle(ALO* p) {
    static std::mt19937 rng{0xE14A};
    auto choices=IdleClips;
    std::shuffle(choices.begin(),choices.end(),rng);
    // Previous choice is a fallback only when no other installed clip is usable.
    const auto previous=std::find(choices.begin(),choices.end(),s.lastIdle);
    if(previous!=choices.end())std::rotate(previous,previous+1,choices.end());
    for(int id:choices){
        if(!Find(p,id))continue;
        if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
        // Hold the authored end frame; StepGuest selects again only at that boundary.
        if(Pose(p,id,false)){s.lastIdle=id;return true;}
    }
    return false;
}
void StepIdle(ALO* p) {
    if(!IsIdle(s.clip)||!s.pose||FAsegaRetracted(s.pose)){StartIdle(p);return;}
    if(const auto* d=PasegdOf(s.pose->paseg);d&&s.pose->t>=d->tMax)StartIdle(p);
}
glm::vec3 Dir(float h){ return {std::cos(h),std::sin(h),0.f}; }
void AttackHit(ALO* p,int kind) {
    // Conservative original test hit volumes; no authored hit scripts, projectiles
    // or effects are reproduced. NPC-only until the PvP contract is verified.
    const float range=kind==Song?1250.f:kind==Area?300.f:360.f;
    const int amount=kind==Song?12:kind==Area?18:15;
    const glm::vec3 origin=PosAloCenter(p), facing=Dir(s.heading);
    for(GUARD* pg:ApguardAll()) {
        if(!pg||!pg->palo||pg->palo==p||!pg->palo->fInWorld||pg->palo->fRemoved||pg->n33C<=0) continue;
        if(pg->palo==PloPoCurrent(g_psw)||FLoInParentChain(pg->palo,p)) continue;
        const glm::vec3 d=PosAloCenter(pg->palo)-origin;
        const float h=std::hypot(d.x,d.y);
        if(h>range||std::abs(d.z)>160.f) continue;
        if(kind!=Area&&h>1.f&&glm::dot(d,facing)/h<0.8f) continue;
        if(!FGuestClearLine3(origin,PosAloCenter(pg->palo))) continue;
        CTMSG c;
        c.ploSender=p; c.ploReceiver=pg->palo; c.grfFilter=0x800;
        c.nState=amount; c.pos=PosAloCenter(pg->palo); c.vec=facing*180.f;
        PaloAcceptContact(&c);
    }
}
}
bool FGuestPlayer3(const LO* p){return p&&Live()&&p==s.actor;}
bool FGuestAim3(){return Live()&&s.aiming;}
bool FGuestJumpSelect3(){return Live()&&s.selecting;}
bool FGuestJumpTarget3(glm::vec3* target){if(!target||!FGuestJumpSelect3()||!s.valid)return false;*target=s.dest;return true;}
bool BeginGuestPlayer3(SW* sw,LO* p){
    if(!sw||!p||!PguardFromLo(p)) return false;
    if(Live()) return false;
    s={}; s.world=sw;s.serial=sw->serial;s.actor=p;
    auto* pg=PguardFromLo(p);
    s.heading=St(pg).radHeading;
    ClearJobs(pg);
    pg->ploTarget=nullptr;
    return StartIdle(pg->palo);
}
void EndGuestPlayer3(SW* sw){
    if(Live()&&sw==s.world){if(s.flight)SetAloGravity(static_cast<ALO*>(s.actor),s.oldGravity);RetractAsegaPp(&s.pose);}
    s={};
}
bool StepGuestPlayer3(GUARD* pg) {
    if(!pg||!FGuestPlayer3(pg->palo)) return false;
    ALO* p=pg->palo;
    if(pg->n33C<=0){Pose(p,Die,false);return true;}
    const PADCTL* pad=PpadctlOfSo3(p);
    if(!pad||pad->nControl!=1||FDebugMenuOpen()) {s.previous=pad?pad->grfbtn:0;if(!s.flight)SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});return true;}
    const unsigned down=pad->grfbtn, press=down&~s.previous, release=s.previous&~down;
    s.previous=down;
    if(press&Aim) s.aiming=!s.aiming;
    const float cam=std::atan2(pad->matCam[0].y,pad->matCam[0].x);
    const float u=std::clamp(pad->uJoy,0.f,1.f);
    const bool floor=FGuardFloor(pg);
    const float t=g_clock.t;
    if(s.aiming&&!s.attack&&!s.flight) s.heading=cam;
    if(!s.aiming&&u>0.15f&&!s.attack&&!s.flight) s.heading=pad->radJoy;
    if((press&Jump)&&floor&&!s.flight) {s.selecting=true;s.attack=0;}
    if(s.selecting){
        const float h=u>0.15f?pad->radJoy:cam;
        const glm::vec3 start=PosGuardProbe(pg);
        s.dest=start+Dir(h)*(450.f+u*750.f);
        glm::vec3 velocity(0.f);float duration=0.f;
        const float gravity=2275.f;
        s.valid=FDropOnGround(&s.dest,600.f,-800.f,false)&&
            FPlanGuestJump3(start,&s.dest,&velocity,&duration,gravity);
        if(release&Jump){
            s.selecting=false;
            if(s.valid&&floor&&Psost(p)){
                s.oldGravity=Psost(p)->dvGravity;
                SetAloGravity(p,{0.f,0.f,-gravity});
                SetAloVelocityTo(p,velocity);s.flight=true;s.flightStart=t;s.jumpEnd=t+duration+0.6f;
                s.heading=h;SetGuardHeading(pg,h);Pose(p,Leap,false);
            }
        }
        if(s.selecting){SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});return true;}
    }
    if(s.flight){
        if(t<s.jumpEnd && (!floor||t-s.flightStart<0.2f)) return true;
        if(!floor)return true; // do not restore ground gravity in mid-air
        SetAloGravity(p,s.oldGravity);s.flight=false;
    }
    if((press&(Attack|Roll))&&!s.attack&&floor){
        int id=(press&Roll)?Area:(s.aiming?Song:Punch);
        if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
        if(Pose(p,id,false)){
            s.attack=id;s.hit=false;s.attackTime=t;
            s.attackEnd=t+std::clamp(PasegdOf(s.pose->paseg)->tMax,0.3f,8.f);
        }
    }
    if(s.attack){
        if(!s.hit&&t>=s.attackTime+(s.attackEnd-s.attackTime)*0.45f){
            s.hit=true;AttackHit(p,s.attack);
        }
        if(t<s.attackEnd){SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});return true;}
        s.attack=0;
    }
    SetGuardHeading(pg,s.heading);
    const float speed=(down&Run)?600.f:260.f;
    const glm::vec3 v=Dir(pad->radJoy)*(u>0.15f?speed*u:0.f);
    SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});
    if(!floor){Pose(p,Leap,false);return true;}
    if(u<0.15f){
        StepIdle(p);
    }else{
        int id=(down&Run)?Forward:Walk;
        if(s.aiming){
            const float a=std::remainder(pad->radJoy-s.heading,6.2831853f);
            if(std::abs(a)>2.35619f)id=Back;
            else if(a>0.785398f)id=Left;
            else if(a<-0.785398f)id=Right;
            else id=Forward;
        }
        if(!Pose(p,id,true)) Pose(p,Forward,true);
    }
    return true;
}
