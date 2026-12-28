#include "pcguest3.h"
#include "activate.h"
#include "pcloader.h"
#include "projectile.h"
#include "sound.h"
#include "pe.h"
#include "alo.h"
#include <vector>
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
constexpr std::array<int,2> EmergencyIdles{145493,145496};
constexpr int Walk=145490, Forward=8938, Back=8940,
    Left=8942, Right=8944, Die=9170, Leap=25221, Song=145527, Punch=148055, Area=148058;
struct State {
    SW* world=nullptr; unsigned serial=0; LO* actor=nullptr;
    ASEGA* pose=nullptr; int clip=-1; unsigned previous=0;
    bool aiming=false, selecting=false, flight=false, hit=false, valid=false;
    int attack=0, lastIdle=-1; float attackTime=0, attackEnd=0, heading=0, jumpEnd=0;
    glm::vec3 dest{0.f},oldGravity{0.f};
    float flightStart=0.f;
    std::vector<int> unavailable;
    std::vector<float> waveTimes; size_t waveNext=0;
    glm::vec3 songDir{1.f,0.f,0.f};
} s;
struct WaveSlot { ALO* shot=nullptr; LO* effect=nullptr; };
struct WavePool { SW* world=nullptr; unsigned serial=0; LO* guest=nullptr; std::vector<WaveSlot> slots; } waves;
bool Live() { return g_psw && s.world==g_psw && s.serial==g_psw->serial && s.actor; }
bool FUsableClip(ASEG* a,ALO* p){
    const auto* d=PasegdOf(a);
    if(!d||!std::isfinite(d->tMax)||d->tMax<0.03f)return false;
    for(const auto& ch:d->achn){
        ALO* target=nullptr;XF* xf=nullptr;
        if(FEnhancedPoseTarget(a,p,ch,&target,&xf))return true;
    }
    return false;
}
ASEG* Find(ALO* p, int id) {
    if(std::find(s.unavailable.begin(),s.unavailable.end(),id)!=s.unavailable.end())return nullptr;
    for(int oid: {sly3::OidFromUsa(id),id}) {
        for(LO* q:AploOfOid(g_psw,oid)) {
            if(!q||q->Cid()!=sly3::CID_ASEG||!FLoInParentChain(q,p)) continue;
            auto* a=static_cast<ASEG*>(q);
            if(FUsableClip(a,p))return a;
        }
    }
    // Animation resources can be shared or flagged removed in the source group.
    // The usual native clone omits these. Resolve exact local IDs, require
    // transform compatibility with this copy, then attach a script-free clone.
    SW* origin=g_psw;
    const int iw=IwrecOfPcCopy(p);
    if(iw>=0)origin=PswKeptWorld(iw);
    if(origin)for(int oid:{sly3::OidFromUsa(id),id}){
        const auto candidates=AploOfOid(origin,oid);
        for(LO* q:candidates){
            if(!q||q->Cid()!=sly3::CID_ASEG||q->ploCloneOf||q==p)continue;
            if(!FUsableClip(static_cast<ASEG*>(q),p))continue;
            LO* own=PloPcCloneNativeEncounter(s.world,q,p);
            if(own&&own->Cid()==sly3::CID_ASEG&&FLoInParentChain(own,p)&&
               FUsableClip(static_cast<ASEG*>(own),p)){
                std::printf("guest animation: bound shared %d to owned copy\n",id);
                return static_cast<ASEG*>(own);
            }
            break;
        }
    }
    s.unavailable.push_back(id);
    std::printf("guest animation: %d unavailable or incompatible\n",id);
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
    return std::find(IdleClips.begin(),IdleClips.end(),id)!=IdleClips.end()||
           std::find(EmergencyIdles.begin(),EmergencyIdles.end(),id)!=EmergencyIdles.end();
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
    for(int id:EmergencyIdles){
        if(!Find(p,id))continue;
        if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
        if(Pose(p,id,false)){s.lastIdle=id;return true;}
    }
    return false;
}
void StepIdle(ALO* p) {
    if(!IsIdle(s.clip)||!s.pose||FAsegaRetracted(s.pose)){StartIdle(p);return;}
    if(const auto* d=PasegdOf(s.pose->paseg);d&&s.pose->t>=d->tMax)StartIdle(p);
}
glm::vec3 Dir(float h){ return {std::cos(h),std::sin(h),0.f}; }
// Clone only the installed standalone projectile and its private effect, never a mission script.
LO* OwnedIn(SW* sw,LO* root,int oid){
    if(!sw||!root)return nullptr;
    for(LO* q:AploOfOid(sw,oid))
        if(q&&FLoInParentChain(q,root))return q;
    return nullptr;
}
void PrepareWaves(SW* sw,LO* actor){
    if(waves.world==sw&&waves.serial==sw->serial&&waves.guest==actor)return;
    waves={}; waves.world=sw;waves.serial=sw->serial;waves.guest=actor;
    LO* source=actor->ploCloneOf; SW* origin=sw;
    const int iw=IwrecOfPcCopy(actor);
    if(iw>=0)origin=PswKeptWorld(iw);
    if(!origin||!source)return;
    LO* proxy=OwnedIn(origin,source,sly3::OidFromUsa(145337));
    if(!proxy||proxy->Cid()!=sly3::CID_PROXY)return;
    const auto it=origin->mpproxy.find(proxy);
    if(it==origin->mpproxy.end()||it->second.iwe<0||
       size_t(it->second.iwe)>=origin->awe.size())return;
    const WE& we=origin->awe[size_t(it->second.iwe)];
    if(we.cloLoaded!=1||we.aplo.empty())return;
    LO* tmpl=we.aplo.front();
    if(!tmpl||!FCidDerivedFrom(tmpl->Cid(),S3CID(0x4F)))return;
    const int fxid=OidGuestWaveEffect3(tmpl);
    LO* fx=OwnedIn(origin,tmpl,fxid);
    if(!fx)fx=OwnedIn(origin,source,fxid);
    // A group-local PE is also valid if unique. Never use a placed global instance.
    if(!fx&&fxid>=0){
        for(LO* q:AploOfOid(origin,fxid)){
            if(!q||q->igrp!=tmpl->igrp||!FPeOneShot(q))continue;
            if(fx){fx=nullptr;break;} fx=q;
        }
    }
    for(int k=0;k<8;++k){
        LO* q=PloPcCloneNativeEncounter(sw,tmpl);
        if(!q||!FCidDerivedFrom(q->Cid(),S3CID(0x4F)))break;
        q->fRemoveAtStart=false;
        PrepareGuestWaveSlot3(static_cast<ALO*>(q));
        LO* effect=OwnedIn(sw,q,fxid);
        if(!effect&&FPeOneShot(fx))effect=PloPcCloneNativeEncounter(sw,fx,static_cast<ALO*>(q));
        if(!FPeOneShot(effect))effect=nullptr;
        if(q->fInWorld)RemoveLo(sw,q);
        waves.slots.push_back({static_cast<ALO*>(q),effect});
    }
    std::printf("guest song: %zu independent projectiles, effect %d\n",waves.slots.size(),fx?fx->oid:-1);
}
void EmitWave(ALO* p){
    for(auto& slot:waves.slots){
        if(!slot.shot||slot.shot->fInWorld)continue;
        glm::vec3 origin=PosAloCenter(p)+s.songDir*100.f;
        if(LO* marker=OwnedIn(s.world,p,sly3::OidFromUsa(145343));marker){
            const auto v=PosLoWorld(marker);
            if(glm::length(v-PosAloCenter(p))<600.f)origin=v+s.songDir*35.f;
        }
        FLaunchGuestWave3(slot.shot,p,slot.effect,origin,s.songDir);
        return;
    }
    std::printf("guest song: wave skipped (no free installed projectile)\n");
}
void StopSong(){
    if(s.attack!=Song)return;
    StopGuestSongVoice3(s.actor);
    RetractAsegaPp(&s.pose);
    s.clip=-1;s.attack=0;s.waveTimes.clear();s.waveNext=0;
}
void StartSong(ALO* p,const PADCTL* pad){
    PrepareWaves(s.world,p);
    s.waveTimes.clear();s.waveNext=0;
    const auto* d=PasegdOf(s.pose->paseg);
    if(d){
        for(const auto& ev:d->aaev[1])
            if(ev.kind==12&&(ev.an[0]==sly3::OidFromUsa(26425)||ev.an[0]==26425)&&
               std::isfinite(ev.t)&&ev.t>=0.f&&ev.t<=d->tMax)
                s.waveTimes.push_back(ev.t);
        // Fallback timing is original and deliberately conservative; only use if the marker is absent.
        if(s.waveTimes.empty()&&d->tMax>0.f){
            s.waveTimes.push_back(d->tMax*.45f);
            std::printf("guest song: launch marker missing; one provisional wave\n");
        }
        std::sort(s.waveTimes.begin(),s.waveTimes.end());
    }
    const glm::vec3 v=pad->matCam[0];
    const float len=glm::length(v);
    s.songDir=std::isfinite(len)&&len>.01f?v/len:Dir(s.heading);
    FPlayGuestSongVoice3(p,PosAloCenter(p));
    std::printf("guest song: %zu launches scheduled\n",s.waveTimes.size());
}
void AttackHit(ALO* p,int kind) {
    // Conservative original test hit volumes; no authored hit scripts, projectiles
    // or effects are reproduced. NPC-only until the PvP contract is verified.
    const float range=kind==Area?300.f:360.f;
    const int amount=kind==Area?18:15;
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
bool FGuestIdleReady3(){return Live()&&s.pose&&IsIdle(s.clip);}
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
    const bool idle=StartIdle(pg->palo);
    if(!idle)std::printf("guest animation: no compatible idle; controller remains enabled\n");
    return true;
}
void EndGuestPlayer3(SW* sw){
    StopGuestSongVoice3(s.actor);
    if(Live()&&sw==s.world){StopSong(); for(auto& slot:waves.slots)if(slot.shot&&slot.shot->fInWorld)RemoveLo(sw,slot.shot);if(s.flight)SetAloGravity(static_cast<ALO*>(s.actor),s.oldGravity);RetractAsegaPp(&s.pose);}
    s={};
}
bool StepGuestPlayer3(GUARD* pg) {
    if(!pg||!FGuestPlayer3(pg->palo)) return false;
    ALO* p=pg->palo;
    if(pg->n33C<=0){StopSong();Pose(p,Die,false);return true;}
    const PADCTL* pad=PpadctlOfSo3(p);
    if(!pad||pad->nControl!=1||FDebugMenuOpen()) {StopSong();s.previous=pad?pad->grfbtn:0;if(!s.flight)SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});return true;}
    const unsigned down=pad->grfbtn, press=down&~s.previous, release=s.previous&~down;
    s.previous=down;
    if(press&Aim) s.aiming=!s.aiming;
    if(s.attack==Song&&(!(down&Attack)||!s.aiming||(press&(Jump|Roll))))StopSong();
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
            if(id==Song){SetGuardHeading(pg,s.heading);StartSong(p,pad);}
        }
    }
    if(s.attack==Song){
        if(!floor||!s.pose||FAsegaRetracted(s.pose)){StopSong();}
        else{
            UpdateGuestSongVoice3(p,PosAloCenter(p));
            const auto* d=PasegdOf(s.pose->paseg);
            if(!d)StopSong();
            else{
                while(s.waveNext<s.waveTimes.size()&&s.waveTimes[s.waveNext]<=s.pose->t){
                    ++s.waveNext;EmitWave(p);
                }
                if(s.pose->t>=d->tMax)StopSong();
                else{SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});return true;}
            }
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
