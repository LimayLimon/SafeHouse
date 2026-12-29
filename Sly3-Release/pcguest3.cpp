#include "pcguest3.h"
#include "activate.h"
#include "actanim.h"
#include "breakable.h"
#include "worldaccess.h"
#include "pcloader.h"
#include "enhancedloader3.h"
#include "projectile.h"
#include "sound.h"
#include "pe.h"
#include "trail.h"
#include "alo.h"
#include "bone.h"
#include "crv.h"
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ai.h"
#include "aijobs.h"
#include "animfind.h"
#include "asega.h"
#include "clock.h"
#include "cm.h"
#include "debugmenu.h"
#include "disc.h"
#include "detect.h"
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
#include <cstdlib>

namespace {
constexpr unsigned Aim=0x10, Jump=0x20, Roll=0x40, Attack=0x80, Run=8;
// Only clip references supplied by the user; resolve from the owned installed group.
constexpr std::array<int,3> IdleClips{152281,152282,152283};
constexpr std::array<int,2> EmergencyIdles{145493,145496};
// Separate inspection pilot. Uses only references to locally installed clips.
constexpr std::array<int,2> TsaoIdle{76330,76329};
constexpr int TsaoWalk=9156, TsaoRun=8938, TsaoBack=8940, TsaoLeft=8942, TsaoRight=8944,
    TsaoJump=74775, TsaoAirDash=74777, TsaoSpin=74782, TsaoDash=74786, TsaoFire=70243, TsaoAim=8880, TsaoDie=9170;
constexpr int EctoHurt=56538,EctoIdle=25194,EctoMeleeA=46694,EctoMeleeB=56525,EctoPetard=56523,EctoBomb=56529,EctoWalk=9156;
// Baron: only the user's supplied IDs, resolved against installed resources.
constexpr int BaronIdle=98415, BaronJump=696, BaronDie=46843, BaronHurt=455,
    BaronHook=96218, BaronPunch=96220, BaronRoll=96222, BaronStomp=96216;
// In the submitted PAL npc_baron, 96216 is the three-impact clip:
// authored impact FX at frames 50, 65 and 80. 96326 is not in this world.
constexpr unsigned BaronStompButton=2; // PS2 R2
constexpr float BaronJumpSpan=1000.f, BaronJumpRise=600.f, BaronJumpApex=800.f;
struct BaronSensor { ALO* owner=nullptr; int tag=0; };
constexpr int Walk=145490, Forward=8938, Back=8940,
    Left=8942, Right=8944, Die=9170, Leap=25221, Song=145527, Punch=148055, Area=148058;
struct State {
    SW* world=nullptr; unsigned serial=0; LO* actor=nullptr; LO* originalPlayer=nullptr;
    ASEGA* pose=nullptr; int clip=-1; unsigned previous=0;
    bool aiming=false, selecting=false, flight=false, hit=false, valid=false;
    bool tsao=false, ecto=false, baron=false, tsaoAir=false, tsaoGravity=false;
    bool ectoPendingHit=false, ectoReacting=false, ectoStrike=false;
    int ectoMelee=0, ectoHp=90; size_t ectoEvent=0; float ectoReactEnd=0.f;
    float tsaoTakeoff=0.f;
    std::vector<BaronSensor> baronSensors;
    std::vector<float> baronStomps;
    size_t baronEvent=0,baronNext=0;
    int baronHp=400;
    bool baronPendingHit=false,baronReacting=false;
    float baronReactUntil=0.f,baronRollHeading=0.f;
    glm::vec3 baronRollOrigin{0.f};
    int attack=0, lastIdle=-1; float attackTime=0, attackEnd=0, heading=0, jumpEnd=0;
    glm::vec3 dest{0.f},oldGravity{0.f};
    float flightStart=0.f, flightDuration=0.f, scanAfter=0.f;
    glm::vec3 flightOrigin{0.f},flightRoot{0.f},flightVel{0.f},rollOldGravity{0.f};
    float rollStarted=0.f,rollZ=0.f;
    float selectHeading=0.f, selectPitch=0.f, recoveryAfter=0.f, safeAfter=0.f;
    glm::vec2 cursor{0.f};
    glm::vec3 safeRoot{0.f}, cursorPreview{0.f};
    bool safe=false;
    std::vector<LO*> propHits, guardHits, tsaoFx, idleStatusFx;
    size_t idleFxObjectCount=0;
    float idleFxScanAfter=0.f;
    LO* scriptHud=nullptr;
    float tsaoPrevPose=0.f;
    bool rollLaunched=false,rollAirborne=false;
    bool flightAirborne=false;
    unsigned punchHits=0;
    std::vector<int> unavailable;
    std::vector<float> waveTimes; size_t waveNext=0;
    glm::vec3 songDir{1.f,0.f,0.f};
} s;
struct WaveSlot { ALO* shot=nullptr; LO* effect=nullptr; };
struct WavePool { SW* world=nullptr; unsigned serial=0; LO* guest=nullptr; std::vector<WaveSlot> slots; };
WavePool wavePools[2];
WavePool ectoPools[2];
WavePool& WaveSlots(){return wavePools[s.tsao?1:0];}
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
bool FEctoMelee(int id){return id==EctoMeleeA||id==EctoMeleeB;}
int EctoStrikeTag(){return sly3::OidFromUsa(56359);}
std::array<int,2> GuestClipIds(int id){
    if(s.baron){
        // The user read these IDs from the European Animation Lab. In this
        // range PAL added six objects; mapping PAL IDs as USA would choose
        // the wrong clip (e.g. 96218 -> 96224, a completely different move).
        const int regional=(!g_disc.FEuropeanBuild()&&id>=64736&&id<140120)?id-6:id;
        return {regional,regional};
    }
    return {sly3::OidFromUsa(id),s.ecto?sly3::OidFromUsa(id):id};
}
ASEG* Find(ALO* p, int id) {
    if(std::find(s.unavailable.begin(),s.unavailable.end(),id)!=s.unavailable.end())return nullptr;
    for(int oid:GuestClipIds(id)) {
        for(LO* q:AploOfOid(g_psw,oid)) {
            if(!q||q->Cid()!=sly3::CID_ASEG||!FLoInParentChain(q,p)) continue;
            auto* a=static_cast<ASEG*>(q);
            if(FUsableClip(a,p))return a;
        }
    }
    // Animation resources can be shared or flagged removed in the source group.
    // The usual native clone omits these. Resolve exact local IDs, require
    // transform compatibility with this copy, then attach a script-free clone.
    SW* origin=PswEnhancedResourceOrigin3(g_psw,p);
    if(origin)for(int oid:GuestClipIds(id)){
        const auto* source=p->ploCloneOf;
        std::vector<LO*> candidates;
        if(source){
            if(LO* owned=PloEnhancedScopedResource3(origin,source,oid,sly3::CID_ASEG))candidates.push_back(owned);
            // Preserve the local alternate-costume path that has already
            // been tested. Foreign copies never search a conflicting world.
            const bool octAttack=!s.tsao&&!s.ecto&&!s.baron&&(id==Punch||id==Area);
            if(IwrecOfPcResource3(p)<0||octAttack)
                for(const auto& item:origin->aploAll){
                    LO* q=item.get();
                    if(q->oid!=oid||q->Cid()!=sly3::CID_ASEG||q->ploCloneOf)continue;
                    if(octAttack&&IwrecOfPcResource3(p)>=0&&
                       !FLoInParentChain(q,source)&&q->igrp!=source->igrp)continue;
                    if(std::find(candidates.begin(),candidates.end(),q)==candidates.end())candidates.push_back(q);
                }
        }
        for(LO* q:candidates){
            if(!q||q->Cid()!=sly3::CID_ASEG||q->ploCloneOf||q==p)continue;
            if(s.baron&&p->ploCloneOf&&!FLoInParentChain(q,p->ploCloneOf))continue;
            if(!FUsableClip(static_cast<ASEG*>(q),p))continue;
            LO* own=PloPcCloneNativeEncounter(s.world,q,p);
            if(own&&own->Cid()==sly3::CID_ASEG&&FLoInParentChain(own,p)&&
               FUsableClip(static_cast<ASEG*>(own),p)){
                std::printf("guest animation: bound shared %d to owned copy\n",id);
                return static_cast<ASEG*>(own);
            }
            // The melee takes are shared with an alternate costume. If the
            // script-free clone did not retain the clip, the source take can
            // still drive this actor: EnhancedBody resolves only owned bones.
            const bool octAttack=!s.tsao&&!s.ecto&&!s.baron&&(id==Punch||id==Area);
            if(((s.ecto&&FEctoMelee(id))||octAttack)&&p->ploCloneOf&&
               (FLoInParentChain(q,p->ploCloneOf)||(octAttack&&q->igrp>=0&&q->igrp==p->ploCloneOf->igrp))){
                std::printf("guest attack: using compatible source clip %d (oid %d)\n",id,q->oid);
                return static_cast<ASEG*>(q);
            }
            break;
        }
    }
    s.unavailable.push_back(id);
    std::printf("guest animation: %d unavailable or incompatible (actor %d source %d)\n",id,p->oid,IwrecOfPcResource3(p));
    return nullptr;
}
void PrepareTsaoClipFx(ALO* p,ASEG* a);
bool Pose(ALO* p,int id,bool loop) {
    if(s.clip==id&&s.pose&&!FAsegaRetracted(s.pose)) return true;
    auto* a=Find(p,id);
    if(!a) return false;
    RetractAsegaPp(&s.pose);
    s.clip=id;
    // Octavio also needs his authored one-shot effects (including their SFX)
    // when an attack clip was resolved from the retained world.
    if(s.tsao||s.ecto||s.baron||id==Punch||id==Area||id==Song)PrepareTsaoClipFx(p,a);
    ApplyAsegCur(a,p,0.f,1.f,1|(loop?8:0x20)|ASEGAPL_ShotVisual|ASEGAPL_EnhancedBody,&s.pose);
    return s.pose!=nullptr;
}
bool IsIdle(int id) {
    if(s.baron)return id==BaronIdle;
    if(s.ecto)return id==EctoIdle;
    if(s.tsao)return std::find(TsaoIdle.begin(),TsaoIdle.end(),id)!=TsaoIdle.end();
    return std::find(IdleClips.begin(),IdleClips.end(),id)!=IdleClips.end()||
           std::find(EmergencyIdles.begin(),EmergencyIdles.end(),id)!=EmergencyIdles.end();
}
bool StartIdle(ALO* p) {
    if(s.baron)return Pose(p,BaronIdle,true);
    if(s.ecto)return Pose(p,EctoIdle,true);
    if(s.tsao){
        // Play each available authored idle once, holding the end frame
        // until StepIdle advances. Prefer the other clip on every entry.
        const size_t first=s.lastIdle==TsaoIdle[0]?1u:0u;
        for(size_t i=0;i<TsaoIdle.size();++i){
            const int id=TsaoIdle[(first+i)%TsaoIdle.size()];
            if(!Find(p,id))continue;
            if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
            if(Pose(p,id,false)){s.lastIdle=id;return true;}
        }
        return false;
    }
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
void PrepareTsaoClipFx(ALO* p,ASEG* a){
    const auto* d=PasegdOf(a);
    LO* src=p->ploCloneOf;
    SW* origin=PswEnhancedResourceOrigin3(s.world,p);
    if(!d||!src||!origin)return;
    for(const auto& events:d->aaev)for(const auto& ev:events){
        if(ev.kind!=17||ev.an[0]<0||OwnedIn(s.world,p,ev.an[0]))continue;
        LO* q=OwnedIn(origin,src,ev.an[0]);
        if(!FPeOneShot(q)||FPcSourceIdleStatusFx3(origin,q,src))continue;
        ALO* local=q->paloParent==src?p:q->paloParent?
            dynamic_cast<ALO*>(OwnedIn(s.world,p,q->paloParent->oid)):nullptr;
        if(!local)continue;
        PloPcCloneNativeEncounter(s.world,q,local);
    }
}
void SetTsaoFx(LO* q,bool on){
    if(!q)return;
    if(on){
        q->fRemoveAtStart=false;
        if(!q->fInWorld)AddLo(s.world,q);
        SetLoVisible(s.world,q,true);
    }else if(q->fInWorld)RemoveLo(s.world,q);
}
void ClearTsaoFx(){for(auto* q:s.tsaoFx)SetTsaoFx(q,false);}
void HideGuestIdleStatusFx(){
    // Enhanced guests have their own damage transitions, not the NPC's
    // sleeping/dazed AI jobs. Never apply this to the actual NPC encounter.
    if(!s.world||!s.actor)return;
    if(s.idleFxObjectCount!=s.world->aploAll.size()||g_clock.t>=s.idleFxScanAfter){
        s.idleStatusFx=APcImportedIdleStatusFx3(s.world,s.actor);
        s.idleFxObjectCount=s.world->aploAll.size();
        s.idleFxScanAfter=g_clock.t+.5f;
    }
    HidePcImportedIdleStatusFx3(s.world,s.actor,s.idleStatusFx);
}
// Ecto's installed NPC uses a native variant selection step to show its
// body. The independent guest deliberately does not execute this NPC script.
// Choose the ordinary Venice firecracker variant's *mesh groups* only.
// The source PAL group metadata confirms these groups are loaded hidden.
// The numbers below are USA IDs; convert through the existing region table.
// Do not show the other costumes, attack props, or hidden daze effects.
void EnsureEctoBody3(ALO* p,bool report=false){
    if(!s.ecto||p!=s.actor||!p->pglobset)return;
    constexpr std::array<int,3> body{56362,56378,56469};
    constexpr std::array<int,8> other{56372,56375,56347,56277,56263,56282,56287,56292};
    int found=0,restored=0;
    for(int id:body){
        id=sly3::OidFromUsa(id);
        const auto& groups=p->pglobset->aglob;
        if(std::none_of(groups.begin(),groups.end(),[&](const GLOB& g){return g.n0==id&&!g.fNoMesh;}))continue;
        ++found;
        if(!FAloGlobShown(p,id,false)){
            ShowAloGlobs(p,id,true);
            ++restored;
        }
    }
    for(int id:other){
        id=sly3::OidFromUsa(id);
        const auto& groups=p->pglobset->aglob;
        if(std::any_of(groups.begin(),groups.end(),[&](const GLOB& g){
            return g.n0==id&&FAloGlobShown(p,id,!(g.grfGroup&0x800));
        }))ShowAloGlobs(p,id,false);
    }
    if(report)std::printf("Ecto body: %d/3 native mesh groups found, %d restored (player clone only)\n",found,restored);
}
// Bring across the exact variant children and launch locators from the
// installed template; no story scripts or external actor pointers.
void PrepareEctoParts(ALO* p){
    LO* src=p->ploCloneOf;
    SW* origin=PswEnhancedResourceOrigin3(s.world,p);
    if(!src||!origin)return;
    auto ensure=[&](auto&& self,int id)->LO*{
        if(LO* q=OwnedIn(s.world,p,id))return q;
        auto* raw=OwnedIn(origin,src,id);
        if(!raw||!raw->paloParent)return nullptr;
        if(!FCidDerivedFrom(raw->Cid(),S3CID(0x30))&&!FCidDerivedFrom(raw->Cid(),S3CID(3)))return nullptr;
        auto* parent=raw->paloParent==src?p:dynamic_cast<ALO*>(self(self,raw->paloParent->oid));
        return parent?PloPcCloneNativeEncounter(s.world,raw,parent):nullptr;
    };
    int count=0;
    for(int id:{56392,56441,56470,56406}){
        if(LO* q=ensure(ensure,sly3::OidFromUsa(id))){
            SetTsaoFx(q,true);
            if(auto* a=dynamic_cast<ALO*>(q))a->gFade=1.f;
            ++count;
        }
    }
    for(int id:{56474,25063})ensure(ensure,sly3::OidFromUsa(id));
    // Both melee clips refer to temporary native weapon/trail objects.
    // Keep them available but off until their own clip event.
    for(int id:{56464,46497,35083,56257,56251,56261}){
        if(LO* q=ensure(ensure,sly3::OidFromUsa(id)))SetTsaoFx(q,false);
    }
    // Preserve native inverse binds, but relocate every source bone to the
    // player's own hierarchy. Never use another swarmer's transform.
    std::unordered_map<const XF*,XF*> map;
    std::unordered_set<const XF*> own;
    std::vector<ALO*> alos;
    for(auto& obj:s.world->aploAll){
        LO* q=obj.get();
        if(!FLoInParentChain(q,p))continue;
        auto* a=dynamic_cast<ALO*>(q);
        auto* original=dynamic_cast<const ALO*>(q->ploCloneOf);
        if(!a||!original)continue;
        alos.push_back(a);
        for(size_t i=0;i<a->axf.size();++i){
            own.insert(a->axf[i].get());
            if(i<original->axf.size())map.emplace(original->axf[i].get(),a->axf[i].get());
        }
    }
    auto remap=[&](XF*& q){if(auto it=map.find(q);it!=map.end())q=it->second;};
    unsigned fixed=0,missing=0;
    for(auto* a:alos){
        for(auto& x:a->axf){remap(x->pxfRef);remap(x->pxfOrigin);}
        for(auto*& x:a->apxfRef)remap(x);
        for(auto& part:a->apartxf)remap(part.second);
        if(!a->pglobset)continue;
        auto* original=static_cast<const ALO*>(a->ploCloneOf);
        const auto* rest=PaabindOfAlo(original);
        if(!rest)rest=PaabindKept(original);
        const auto* cur=PaabindOfAlo(a);
        if(!cur)continue;
        auto bindings=*cur;
        for(size_t i=0;i<bindings.size()&&i<a->pglobset->aglob.size();++i){
            const auto& g=a->pglobset->aglob[i];
            for(size_t j=0;j<bindings[i].size()&&j<g.abone.size();++j){
                auto& b=bindings[i][j];
                const GLOBBONEBIND* r=rest&&i<rest->size()&&j<(*rest)[i].size()?&(*rest)[i][j]:nullptr;
                if(r)if(auto it=map.find(r->pxfBone);it!=map.end()){
                    b=*r;b.pxfBone=it->second;++fixed;continue;
                }
                if(auto* target=dynamic_cast<ALO*>(OwnedIn(s.world,p,g.abone[j].oid))){
                    if(auto* x=PxfFindAlo(target,g.abone[j].ibone);x&&own.contains(x)&&r&&r->pxfBone){
                        b=*r;b.pxfBone=x;++fixed;continue;
                    }
                }
                if(!b.pxfBone||!own.contains(b.pxfBone)){
                    ++missing;
                    // Do not attach an unresolved bone to an unrelated
                    // transform; keep this group on its own actor root
                    // with a root-relative rest transform if available.
                    const XF* dstRoot=PxfPos(p);
                    const XF* srcRoot=PxfPos(static_cast<ALO*>(src));
                    if(r&&r->pxfBone&&dstRoot&&srcRoot){
                        b.matBind=glm::inverse(srcRoot->matWorld)*r->pxfBone->matWorld*r->matBind;
                        b.pxfBone=dstRoot;
                    }else {b.matBind=glm::mat4(1.f);b.pxfBone=dstRoot;}
                }
            }
        }
        SetAloBoneBindings(a,bindings);
    }
    std::printf("Ecto variant: %d/4 objects, %u local bones, %u unresolved\n",count,fixed,missing);
}
void PrepareTsaoParts(ALO* p){
    LO* src=p->ploCloneOf;
    SW* origin=PswEnhancedResourceOrigin3(s.world,p);
    if(!src||!origin)return;
    const int delta=src->oid-68943;
    auto id=[&](int n){return n>64730?n+delta:n;};
    auto part=[&](int n,int cid)->LO*{
        if(auto* q=OwnedIn(s.world,p,id(n));q&&q->Cid()==cid)return q;
        auto* raw=OwnedIn(origin,src,id(n));
        if(!raw||raw->Cid()!=cid)return nullptr;
        ALO* parent=p;
        if(raw->paloParent!=src){
            if(!raw->paloParent)return nullptr;
            parent=dynamic_cast<ALO*>(OwnedIn(s.world,p,raw->paloParent->oid));
            if(!parent)return nullptr;
        }
        LO* q=PloPcCloneNativeEncounter(s.world,raw,parent);
        return q&&FLoInParentChain(q,p)?q:nullptr;
    };
    if(auto* shield=dynamic_cast<ALO*>(part(74669,0x2f))){
        shield->fRemoveAtStart=false;
        if(!shield->fInWorld)AddLo(s.world,shield);
        shield->gFade=1.f;SetLoVisible(s.world,shield,true);
        if(shield->pglobset)for(const auto& g:shield->pglobset->aglob)
            ShowAloGlobs(shield,g.n0,g.n0==id(74696)||g.n0==id(74679));
    }
    for(int n:{74621,7703,25153,74692,74690,47781}){
        auto* q=part(n,n==74621?0x2f:0x76);
        if(!q)continue;
        if(auto* tr=dynamic_cast<TRAIL*>(q);tr&&tr->follow&&!FLoInParentChain(tr->follow,p)){
            auto* local=OwnedIn(s.world,p,tr->follow->oid);
            if(!local){SetTsaoFx(q,false);continue;}
            tr->follow=local;
        }
        s.tsaoFx.push_back(q);
    }
    ClearTsaoFx();
    std::printf("Tsao: %zu owned accessory effects\n",s.tsaoFx.size());
}
void UpdateTsaoFx(){
    const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
    for(auto* q:s.tsaoFx){
        bool on=false;
        if(d){
            for(const auto& ev:d->aaev[0])if((ev.kind==7||ev.kind==8)&&ev.an[0]==q->oid)on=ev.kind==7;
            for(const auto& ev:d->aaev[1])if((ev.kind==7||ev.kind==8)&&ev.an[0]==q->oid&&ev.t<=s.pose->t)on=ev.kind==7;
        }
        if(on!=q->fInWorld)SetTsaoFx(q,on);
    }
}
void PrepareWaves(SW* sw,LO* actor){
    auto& waves=WaveSlots();
    if(waves.world==sw&&waves.serial==sw->serial&&waves.guest==actor)return;
    waves={}; waves.world=sw;waves.serial=sw->serial;waves.guest=actor;
    LO* source=actor->ploCloneOf; SW* origin=PswEnhancedResourceOrigin3(sw,actor);
    if(!origin||!source)return;
    LO* proxy=OwnedIn(origin,source,s.tsao?9628:sly3::OidFromUsa(145337));
    if(!proxy||proxy->Cid()!=sly3::CID_PROXY)return;
    const auto it=origin->mpproxy.find(proxy);
    if(it==origin->mpproxy.end()||it->second.iwe<0||
       size_t(it->second.iwe)>=origin->awe.size())return;
    const WE& we=origin->awe[size_t(it->second.iwe)];
    if(we.cloLoaded!=1||we.aplo.empty())return;
    if(s.tsao){
        std::string name=we.StrName();
        if(name.starts_with("FK$X"))name.erase(0,4);
        if(name!="chi_ammo")return;
    }
    LO* tmpl=we.aplo.front();
    if(s.tsao&&(!tmpl||tmpl->oid!=9628||tmpl->Cid()!=0x5a))return;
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
    for(int k=0;k<(s.tsao?16:8);++k){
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
    auto& waves=WaveSlots();
    for(auto& slot:waves.slots){
        if(!slot.shot||slot.shot->fInWorld)continue;
        glm::vec3 origin=PosAloCenter(p)+s.songDir*100.f;
        if(LO* marker=!s.tsao?OwnedIn(s.world,p,sly3::OidFromUsa(145343)):nullptr;marker){
            const auto v=PosLoWorld(marker);
            if(glm::length(v-PosAloCenter(p))<600.f)origin=v+s.songDir*35.f;
        }
        FLaunchGuestWave3(slot.shot,p,slot.effect,origin,s.songDir,s.tsao);
        return;
    }
    std::printf("guest song: wave skipped (no free installed projectile)\n");
}
void PrepareEctoAmmo(ALO* actor,bool bomb){
    auto& pool=ectoPools[bomb?1:0];SW* sw=s.world;
    if(pool.world==sw&&pool.serial==sw->serial&&pool.guest==actor&&!pool.slots.empty())return;
    pool={};pool.world=sw;pool.serial=sw->serial;pool.guest=actor;
    LO* source=actor->ploCloneOf;SW* origin=PswEnhancedResourceOrigin3(sw,actor);
    if(!origin||!source)return;
    const std::string name=bomb?"ground_flower_throw_ammo":"knife_ammo";
    const WE* found=nullptr;
    auto matches=[&](const WE& we){
        std::string n=we.StrName();if(n.starts_with("FK$X"))n.erase(0,4);
        return n==name&&we.cloLoaded>0&&!we.aplo.empty();
    };
    if(LO* proxy=OwnedIn(origin,source,bomb?24955:sly3::OidFromUsa(56476))){
        auto it=origin->mpproxy.find(proxy);
        if(it!=origin->mpproxy.end()&&it->second.iwe>=0&&size_t(it->second.iwe)<origin->awe.size()){
            const auto& we=origin->awe[size_t(it->second.iwe)];if(matches(we))found=&we;
        }
    }
    if(!found)for(const auto& we:origin->awe)if(matches(we)){found=&we;break;}
    LO* tmpl=nullptr;
    if(found)for(size_t i=0;i<std::min(size_t(found->cloLoaded),found->aplo.size());++i){
        LO* q=found->aplo[i];
        if(q&&FCidDerivedFrom(q->Cid(),S3CID(0x4F))&&!q->ploCloneOf){tmpl=q;break;}
    }
    if(!tmpl){std::printf("Ecto ammo %s: native group unavailable\n",name.c_str());return;}
    const int fxid=OidGuestWaveEffect3(tmpl);
    LO* fx=OwnedIn(origin,tmpl,fxid);if(!fx)fx=OwnedIn(origin,source,fxid);
    for(int k=0;k<(bomb?4:12);++k){
        auto* q=dynamic_cast<ALO*>(PloPcCloneNativeEncounter(sw,tmpl));if(!q)break;
        q->fRemoveAtStart=false;PrepareGuestWaveSlot3(q);
        LO* effect=OwnedIn(sw,q,fxid);if(!effect&&FPeOneShot(fx))effect=PloPcCloneNativeEncounter(sw,fx,q);
        if(!FPeOneShot(effect))effect=nullptr;
        if(q->fInWorld)RemoveLo(sw,q);pool.slots.push_back({q,effect});
    }
    std::printf("Ecto ammo %s: %zu slots\n",name.c_str(),pool.slots.size());
}
void EmitEctoAmmo(ALO* p,bool bomb){
    PrepareEctoAmmo(p,bomb);auto& pool=ectoPools[bomb?1:0];
    LO* marker=OwnedIn(s.world,p,bomb?25063:sly3::OidFromUsa(56474));
    glm::mat4 mat(1.f);bool valid=false;
    if(auto* m=dynamic_cast<ALO*>(marker)){UpdateAloXfWorlds(m);mat=MatWorldOfAlo(m);valid=true;}
    else if(marker&&FCidDerivedFrom(marker->Cid(),S3CID(3))){
        if(marker->paloParent)UpdateAloXfWorlds(marker->paloParent);
        mat=MatWorldLox(marker);valid=true;
    }
    const glm::vec3 origin(mat[3]); glm::vec3 dir(mat[0]);
    if(!valid||!std::isfinite(glm::length(origin-PosAloCenter(p)))||glm::length(origin-PosAloCenter(p))>700.f||!std::isfinite(glm::length(dir))||glm::length(dir)<.01f){
        std::printf("Ecto: authored launch marker unavailable or misplaced\n");return;
    }
    dir=glm::normalize(dir);
    // The aimed bomb uses the player's current heading at the authored
    // release event. Keep the native launch angle and origin; only the
    // horizontal direction is steered. The petards retain their native arc.
    if(bomb){
        const float h=std::hypot(dir.x,dir.y);
        if(h>.001f&&std::isfinite(s.heading))
            dir=Dir(s.heading)*h+glm::vec3(0.f,0.f,dir.z);
    }
    for(auto& slot:pool.slots)if(!slot.shot->fInWorld){
        const bool ok=FLaunchGuestBallistic3(slot.shot,p,slot.effect,origin,dir*(bomb?700.f:1700.f),bomb?3.f:0.f,bomb?40:0);
        std::printf("Ecto: %s launch %s\n",bomb?"bomb":"petard",ok?"ok":"failed");return;
    }
    std::printf("Ecto: no available native projectile\n");
}
void EctoEvent(ALO* p,const ASEGEV& ev){
    // Ecto's petard clip already contains its own jump pose. A sound event
    // must not add a separate physics launch or replace the actor's gravity.
    // Keep the authored projectile events on the animation timeline.
    if(ev.kind==12){
        if(s.attack==EctoPetard&&ev.an[0]==sly3::OidFromUsa(58065))EmitEctoAmmo(p,false);
        if(s.attack==EctoBomb&&ev.an[0]==26424)EmitEctoAmmo(p,true);
    }
    if(ev.kind>=13&&ev.kind<=16){
        ALO* target=ev.an[0]==-1?p:dynamic_cast<ALO*>(OwnedIn(s.world,p,ev.an[0]));
        if(!target)return;
        if((ev.kind==13||ev.kind==14)&&target->pglobset){
            if(std::any_of(target->pglobset->aglob.begin(),target->pglobset->aglob.end(),[&](const GLOB& g){return g.n0==ev.an[1];}))
                ShowAloGlobs(target,ev.an[1],ev.kind==13);
        }
        if(ev.kind==15||ev.kind==16){
            if(FEctoMelee(s.attack)&&target==p&&ev.an[1]==EctoStrikeTag()){
                // The NPC strike's filter targets player receivers; the
                // player-owned strike uses the same authored hit volume,
                // but submits compatible contacts to hostile NPCs.
                s.ectoStrike=ev.kind==15;
                SetAloSoesByTag(p,ev.an[1],false);
            }else SetAloSoesByTag(target,ev.an[1],ev.kind==15);
        }
    }
    if(ev.kind==7||ev.kind==8){
        LO* q=OwnedIn(s.world,p,ev.an[0]);
        if(q&&q!=p&&ev.an[0]!=35074&&
           (FCidDerivedFrom(q->Cid(),S3CID(0x30))||q->Cid()==sly3::CID_PE)){
            if(ev.kind==7)if(auto* a=dynamic_cast<ALO*>(q))a->gFade=1.f;
            SetTsaoFx(q,ev.kind==7);
        }
    }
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
// Each attack window offers one ordinary hit to each reachable, intact prop.
// The existing receiver handles damage stages, debris, loot and script conditions.
void HitAttackProps(ALO* p,int kind,const glm::vec3& origin,const glm::vec3& facing,float range){
    const auto props=AploOfClass(s.world,S3CID(0x62));
    for(LO* prop:props){
        if(!prop||!prop->fInWorld||prop->fRemoved||FLoInParentChain(prop,p)||!FBreakableIntact(prop))continue;
        if(std::find(s.propHits.begin(),s.propHits.end(),prop)!=s.propHits.end())continue;
        auto* body=static_cast<ALO*>(prop);
        glm::vec3 contact=PosAloCenter(body);
        // Use the nearest part of the actual collision volume, not the
        // origin of tall lamps or large crates; require a bounded volume.
        if(const OXA* ox=Poxa(body);ox&&ox->pso==body&&ox->sRadius<1500.f)
            contact=glm::clamp(origin,ox->posMin,ox->posMax);
        const glm::vec3 d=contact-origin;
        const float h=std::hypot(d.x,d.y);
        if(h>range||std::abs(d.z)>(kind==Punch?145.f:300.f))continue;
        if(kind==Punch) {
            const glm::vec3 bodyPos=PosAloCenter(p);
            if(glm::dot(contact-bodyPos,facing)<-25.f ||
               !FGuestCombatClear3(bodyPos,contact,p,prop))continue;
        }
        // Feet-level strike, ignoring the recipient's own collider.
        if(!FGuestCombatClear3(origin,contact,p,prop))continue;
        unsigned filter=0;
        for(unsigned k:{2u,0x100u,0x800u})
            if(GrfAloXpBytes(body,k)&2u){filter=k;break;}
        if(!filter)continue;
        CTMSG c{};
        c.ploSender=p;c.ploReceiver=body;c.grfFilter=filter;
        c.nState=1;c.pos=contact;
        const glm::vec3 push=h>1.f?glm::vec3(d.x/h,d.y/h,0.f):facing;
        c.vec=(kind==Area?push:facing)*180.f;
        const bool accepted=PaloAcceptContact(&c)==body;
        if(accepted)s.propHits.push_back(prop);
        if(std::getenv("SLY3_GUEST_TARGETDBG"))
            std::printf("guest prop: %d kind %d accepted %d\n",prop->oid,kind,int(accepted));
    }
}
// Preserve Ecto's native strike attachment, extents and damage instead of
// letting the NPC-only sensor filter reject other guards and breakables.
void EctoMeleeHit(ALO* p){
    const SOE* sensor=nullptr;
    for(const auto& e:p->asoe)if(e.tag==EctoStrikeTag()){sensor=&e;break;}
    XF* xf=sensor?sensor->pxf:PxfFindAlo(p,5);
    if(!xf||!xf->palo||!FLoInParentChain(xf->palo,p))return;
    UpdateAloXfWorlds(xf->palo);
    const glm::mat4 mat=xf->matWorld;
    // The local sensor has an elongated weapon volume. Use its loaded
    // geometry, or the verified native attachment and radius if omitted.
    glm::vec3 localMin(-9.f,-27.f,-27.f),localMax(155.f,27.f,27.f);
    if(sensor&&!sensor->geomLocal.apos.empty()){
        localMin=glm::vec3(1e9f);localMax=glm::vec3(-1e9f);
        for(const auto& v:sensor->geomLocal.apos){localMin=glm::min(localMin,v);localMax=glm::max(localMax,v);}
    }
    glm::vec3 start(mat*glm::vec4(localMin.x,0.f,0.f,1.f));
    glm::vec3 end(mat*glm::vec4(localMax.x,0.f,0.f,1.f));
    if(!std::isfinite(glm::length(end-start))||glm::length(end-start)>350.f||
       glm::length(start-PosAloCenter(p))>400.f)return;
    const float radius=std::max(30.f,std::max(std::abs(localMin.y),std::abs(localMax.y)));
    const glm::vec3 facing=Dir(s.heading);
    const int amount=sensor&&sensor->state?std::abs(int(sensor->state)):10;
    auto hit=[&](ALO* body,bool prop){
        if(!body||body==p||!body->fInWorld||body->fRemoved||FLoInParentChain(body,p))return;
        auto& hits=prop?s.propHits:s.guardHits;
        if(std::find(hits.begin(),hits.end(),body)!=hits.end())return;
        const OXA* ox=Poxa(body);
        glm::vec3 center=PosAloCenter(body),contact=center;
        // Test the swept length of the actual weapon against the receiver
        // volume. This covers the full ten-frame contact window, not a
        // radial attack centered on the actor.
        float best=1e9f;
        for(int i=0;i<=8;++i){
            const glm::vec3 a=glm::mix(start,end,float(i)/8.f);
            const glm::vec3 b=ox&&ox->pso==body&&ox->sRadius<1500.f?glm::clamp(a,ox->posMin,ox->posMax):center;
            const float distance=glm::length(a-b);
            if(distance<best){best=distance;contact=b;}
        }
        if(best>radius+((ox&&ox->pso==body)?15.f:50.f))return;
        if(!FGuestCombatClear3(PosAloCenter(p),contact,p,body))return;
        unsigned filter=0;
        for(unsigned k:{2u,0x100u,0x800u})
            if(GrfAloXpBytes(body,k)&(prop?2u:0x3Eu)){filter=k;break;}
        if(!filter)return;
        CTMSG c{};c.ploSender=p;c.ploReceiver=body;c.grfFilter=filter;
        c.nState=prop?1:amount;c.pos=contact;c.vec=facing*180.f;
        if(PaloAcceptContact(&c)==body)hits.push_back(body);
    };
    for(GUARD* pg:ApguardAll())if(pg&&pg->n33C>0&&pg->palo!=s.originalPlayer)hit(pg->palo,false);
    for(LO* prop:AploOfClass(s.world,S3CID(0x62)))
        if(prop&&FBreakableIntact(prop))hit(static_cast<ALO*>(prop),true);
}
glm::vec3 GuestFeet(GUARD* pg);

// A native strike sensor is enabled only on the authored clip timeline.
// Read its installed geometry and damage, but dispatch to the ordinary
// player-compatible receiver filter; the original boss is never altered.
void BaronSensorsOff(ALO*){
    for(const auto& active:s.baronSensors)if(active.owner)SetAloSoesByTag(active.owner,active.tag,false);
    s.baronSensors.clear();
    s.baronStomps.clear();s.baronEvent=0;s.baronNext=0;
}
void BaronEvent(ALO* p,const ASEGEV& ev){
    if(ev.kind==7||ev.kind==8){
        // Only the authored, actor-owned sword/fist trail. Other scripted
        // add/remove events are not executed in free roam.
        LO* q=OwnedIn(s.world,p,ev.an[0]);
        if(q&&q!=p&&q->Cid()==0x76){
            if(ev.kind==7){
                if(std::find(s.tsaoFx.begin(),s.tsaoFx.end(),q)==s.tsaoFx.end())s.tsaoFx.push_back(q);
                SetTsaoFx(q,true);
            }else SetTsaoFx(q,false);
        }
        return;
    }
    if(ev.kind!=15&&ev.kind!=16)return;
    auto* a=ev.an[0]==-1?p:dynamic_cast<ALO*>(OwnedIn(s.world,p,ev.an[0]));
    if(!a)return;
    const int tag=ev.an[1];
    // Never enable the NPC-only strike filter as well as manual contacts.
    const bool valid=std::any_of(a->asoe.begin(),a->asoe.end(),[&](const SOE& e){
        return e.tag==tag&&e.id!=0&&e.state!=0;
    });
    if(!valid)return;
    SetAloSoesByTag(a,tag,false);
    auto matches=[&](const BaronSensor& e){return e.owner==a&&e.tag==tag;};
    if(ev.kind==15){
        if(std::none_of(s.baronSensors.begin(),s.baronSensors.end(),matches))
            s.baronSensors.push_back({a,tag});
    }else s.baronSensors.erase(std::remove_if(s.baronSensors.begin(),s.baronSensors.end(),matches),s.baronSensors.end());
}
void BaronNativeHit(ALO* p){
    for(const auto& active:s.baronSensors)for(const auto& sensor:active.owner->asoe){
        if(sensor.tag!=active.tag||!sensor.id||!sensor.state)continue;
        if(!sensor.pxf||!sensor.pxf->palo||!FLoInParentChain(sensor.pxf->palo,p))continue;
        UpdateAloXfWorlds(sensor.pxf->palo);
        const glm::mat4 m=sensor.pxf->matWorld;
        glm::vec3 lo(m[3]),hi(m[3]);
        if(!sensor.geomLocal.apos.empty()){
            lo=glm::vec3(1e9f);hi=glm::vec3(-1e9f);
            for(const auto& v:sensor.geomLocal.apos){
                const glm::vec3 w(m*glm::vec4(v,1.f));
                lo=glm::min(lo,w);hi=glm::max(hi,w);
            }
        }else{
            const float radius=std::clamp(sensor.sRadius,0.f,400.f);
            lo-=glm::vec3(radius);hi+=glm::vec3(radius);
        }
        const glm::vec3 center=(lo+hi)*.5f;
        if(!std::isfinite(glm::length(center))||glm::length(center-PosAloCenter(p))>700.f||
           glm::length(hi-lo)>900.f)continue;
        auto hit=[&](ALO* body,bool prop){
            if(!body||body==p||body==s.originalPlayer||!body->fInWorld||body->fRemoved||FLoInParentChain(body,p))return;
            auto& seen=prop?s.propHits:s.guardHits;
            if(std::find(seen.begin(),seen.end(),body)!=seen.end())return;
            glm::vec3 contact=PosAloCenter(body);
            if(const OXA* ox=Poxa(body);ox&&ox->pso==body&&ox->sRadius<1500.f)
                contact=glm::clamp(center,ox->posMin,ox->posMax);
            if(glm::length(contact-glm::clamp(contact,lo,hi))>45.f)return;
            if(!FGuestCombatClear3(PosAloCenter(p),contact,p,body))return;
            unsigned filter=0;
            for(unsigned k:{2u,0x100u,0x800u})
                if(GrfAloXpBytes(body,k)&(prop?2u:0x3Eu)){filter=k;break;}
            if(!filter)return;
            CTMSG c{};c.ploSender=p;c.ploReceiver=body;c.grfFilter=filter;
            c.nState=prop?1:(s.attack==BaronHook?25:s.attack==BaronPunch?10:std::abs(int(sensor.state)));c.pos=contact;c.vec=Dir(s.heading)*180.f;
            if(PaloAcceptContact(&c)==body)seen.push_back(body);
        };
        for(GUARD* pg:ApguardAll())if(pg&&pg->n33C>0)hit(pg->palo,false);
        for(LO* prop:AploOfClass(s.world,S3CID(0x62)))
            if(prop&&FBreakableIntact(prop))hit(static_cast<ALO*>(prop),true);
    }
}
float BaronSpeed(GUARD* pg,int id){
    if(auto* a=Find(pg->palo,id)){
        glm::vec4 vel(0.f);
        if(FAsegRootVelocity(a,pg->palo,&vel)||
           (pg->palo->ploCloneOf&&FAsegRootVelocity(a,static_cast<ALO*>(pg->palo->ploCloneOf),&vel))){
            const float v=glm::length(glm::vec2(vel));
            if(std::isfinite(v)&&v>10.f&&v<4000.f)return v;
        }
    }
    // Verified PAL root track displacements / authored durations; not
    // unrelated AI surround distances. Runtime clip data wins when present.
    switch(id){
    case 9156:return 180.f;
    case Forward:return 310.375f;
    case Back:case Right:return 320.f;
    case Left:return 320.25f;
    case BaronRoll:return 300.f;
    default:return 0.f;
    }
}
// Normalize the native roll root trajectory to a 300-unit total, NOT
// a 300 u/s command. Collision handling remains with normal guard physics.
float BaronRollMotion(GUARD* pg){
    if(!s.pose||!s.pose->paseg)return 0.f;
    const auto* d=PasegdOf(s.pose->paseg);
    const float dt=g_clock.dt;
    if(!d||d->tMax<=0.f||!std::isfinite(dt)||dt<=0.f)return 0.f;
    const float t0=std::clamp(s.pose->t,0.f,d->tMax);
    const float t1=std::min(d->tMax,t0+dt*std::max(0.f,s.pose->svt));
    float p0=t0/d->tMax,p1=t1/d->tMax;
    auto* a=s.pose->paseg;
    const auto* ch=PchnFindAseg(a,pg->palo,1,true);
    if(!ch&&pg->palo->ploCloneOf)ch=PchnFindAseg(a,static_cast<ALO*>(pg->palo->ploCloneOf),1,true);
    if(ch&&ch->ptrkp){
        glm::vec4 first(0.f),last(0.f),v0(0.f),v1(0.f);
        ch->ptrkp->Eval(&first,nullptr,0.f,1.f);
        ch->ptrkp->Eval(&last,nullptr,d->tMax,1.f);
        const float span=last.x-first.x;
        if(std::isfinite(span)&&span>1.f){
            ch->ptrkp->Eval(&v0,nullptr,t0,1.f);
            ch->ptrkp->Eval(&v1,nullptr,t1,1.f);
            if(std::isfinite(v0.x)&&std::isfinite(v1.x)){
                p0=std::clamp((v0.x-first.x)/span,0.f,1.f);
                p1=std::clamp((v1.x-first.x)/span,0.f,1.f);
            }
        }
    }
    const glm::vec3 dir=Dir(s.baronRollHeading);
    const float travelled=glm::dot(PosLoWorld(pg->palo)-s.baronRollOrigin,dir);
    if(!std::isfinite(travelled))return 0.f;
    // Do not catch up through an obstruction or overshoot the distance.
    const float remaining=std::max(0.f,300.f-std::max(0.f,travelled));
    const float step=std::clamp((p1-p0)*300.f,0.f,remaining);
    return step/dt;
}
float BaronAttackMotion(GUARD* pg){
    if(!s.pose||!s.pose->paseg)return 0.f;
    auto* a=s.pose->paseg;
    const auto* ch=PchnFindAseg(a,pg->palo,1,true);
    if(!ch&&pg->palo->ploCloneOf)ch=PchnFindAseg(a,static_cast<ALO*>(pg->palo->ploCloneOf),1,true);
    if(!ch||!ch->ptrkp)return s.attack==BaronRoll?BaronSpeed(pg,BaronRoll):0.f;
    const float end=PasegdOf(a)->tMax;
    const float dt=std::min(1.f/60.f,end-s.pose->t);
    if(dt<=0.f)return 0.f;
    glm::vec4 v0(0.f),v1(0.f);
    ch->ptrkp->Eval(&v0,nullptr,s.pose->t,1.f);
    ch->ptrkp->Eval(&v1,nullptr,s.pose->t+dt,1.f);
    const float v=(v1.x-v0.x)/dt*s.pose->svt;
    return std::isfinite(v)?std::clamp(v,-1400.f,1400.f):0.f;
}
void AttackHit(ALO* p,int kind) {
    // Separate contacts at each hit window. Use native accepted melee kinds,
    // one contact per NPC per window, and never bypass terrain or HP handling.
    const float range=s.baron?230.f:s.tsao?(kind==Area?350.f:300.f):(kind==Area?440.f:420.f);
    const int amount=s.baron?15:s.tsao?(kind==Area?25:20):(kind==Area?30:10);
    const glm::vec3 origin=PosAloCenter(p), facing=Dir(s.heading);
    if(auto* pg=PguardFromLo(p)) {
        const glm::vec3 feet=GuestFeet(pg);
        if(s.baron) HitAttackProps(p,Area,feet+glm::vec3(0,0,50),facing,230.f);
        else if(s.tsao) HitAttackProps(p,kind,feet+glm::vec3(0,0,85)+(kind==Area?glm::vec3(0.f):facing*125.f),facing,kind==Area?350.f:180.f);
        else if(kind==Area) HitAttackProps(p,kind,feet+glm::vec3(0,0,85),facing,540.f);
        else {
            // Strike near the animated fist at the actual impact window, not
            // every prop in the much larger enemy hit radius ahead of us.
            glm::vec3 point=feet+glm::vec3(0,0,115)+facing*135.f;
            if(pg->pxfStrikeHand && pg->pxfStrikeHand->palo &&
               FLoInParentChain(pg->pxfStrikeHand->palo,p)) {
                UpdateAloXfWorlds(pg->pxfStrikeHand->palo);
                const glm::vec3 hand(pg->pxfStrikeHand->matWorld[3]);
                if(glm::length(hand-feet)<420.f && glm::dot(hand-feet,facing)>25.f)
                    point=hand;
            }
            HitAttackProps(p,kind,point,facing,135.f);
        }
    }
    const auto guards=ApguardAll();
    for(GUARD* pg:guards) {
        if(!pg||!pg->palo||pg->palo==p||!pg->palo->fInWorld||pg->palo->fRemoved||pg->n33C<=0) continue;
        if(pg->palo==PloPoCurrent(g_psw)||FLoInParentChain(pg->palo,p)) continue;
        if((s.tsao||s.baron)&&std::find(s.guardHits.begin(),s.guardHits.end(),pg->palo)!=s.guardHits.end())continue;
        const glm::vec3 d=PosAloCenter(pg->palo)-origin;
        const float h=std::hypot(d.x,d.y);
        if(h>range||std::abs(d.z)>(s.baron?145.f:260.f)) continue;
        if(kind!=Area&&h>1.f&&glm::dot(d,facing)/h<0.40f) continue;
        if(!FGuestCombatClear3(origin,PosAloCenter(pg->palo),p,pg->palo)) continue;
        unsigned filter=0;
        for(unsigned k:{2u,0x100u,0x800u})
            if(GrfAloXpBytes(pg->palo,k)&0x3E){filter=k;break;}
        if(!filter)continue;
        CTMSG c;
        c.ploSender=p;c.ploReceiver=pg->palo;c.grfFilter=filter;
        c.nState=amount;c.pos=PosAloCenter(pg->palo);
        const glm::vec3 push=h>1.f?glm::vec3(d.x/h,d.y/h,0.f):facing;
        c.vec=(kind==Area?push:facing)*180.f;
        const int before=pg->n33C;
        PaloAcceptContact(&c);
        if(s.tsao||s.baron)s.guardHits.push_back(pg->palo);
        if(std::getenv("SLY3_GUEST_TARGETDBG"))std::printf("guest hit: %d kind %d filter %x HP %d -> %d\n",pg->palo->oid,kind,filter,before,pg->n33C);
    }
}
glm::vec3 GuestFeet(GUARD* pg){
    glm::vec3 q=PosGuardProbe(pg);
    if(FGuardFloor(pg)){
        const float z=St(pg).posFloor.z;
        if(std::isfinite(z)&&std::abs(z-q.z)<240.f)q.z=z;
    }
    return q;
}
void RollImpact(GUARD* pg){
    AttackHit(pg->palo,Area);
    const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
    if(!d)return;
    std::vector<LO*> fired;
    for(const auto& ev:d->aaev[1]){
        if(ev.kind!=17||ev.t<d->tMax*.45f)continue;
        LO* effect=OwnedIn(s.world,pg->palo,ev.an[0]);
        if(!effect||!FPeOneShot(effect)||std::find(fired.begin(),fired.end(),effect)!=fired.end())continue;
        fired.push_back(effect);
        FTriggerPeGuestFrozen3(effect,pg->palo,GuestFeet(pg),glm::mat3(1.f));
    }
}
void FinishRoll(ALO* p){
    if(s.rollLaunched)SetAloGravity(p,s.rollOldGravity);
    s.rollLaunched=false;s.rollAirborne=false;s.attack=0;
}
void CancelAttack(ALO* p){
    if(s.baron){BaronSensorsOff(p);ClearTsaoFx();s.guardHits.clear();s.propHits.clear();}
    if(s.ecto){s.ectoStrike=false;s.guardHits.clear();s.propHits.clear();SetAloSoesByTag(p,EctoStrikeTag(),false);ShowAloGlobs(p,sly3::OidFromUsa(56459),false);ShowAloGlobs(p,sly3::OidFromUsa(56463),false);for(int id:{56464,46497,35083,56257,56251,56261})if(LO* q=OwnedIn(s.world,p,sly3::OidFromUsa(id)))SetTsaoFx(q,false);}
    if(s.tsao){ClearTsaoFx();s.waveTimes.clear();s.waveNext=0;}
    if(s.attack==Song){StopSong();return;}
    if(s.attack==Area)FinishRoll(p);
    s.attack=0;
    RetractAsegaPp(&s.pose);s.clip=-1;
}
// Only use the bank belonging to this guest, never a global ID fallback.
void PlayGuestJumpSfx(ALO* p,bool landing){
    if(!p||!p->fInWorld||!FGuestPlayer3(p)||s.baron)return; // Baron keeps only its authored clip sound
    const int id=s.ecto?(landing?283:265):(landing?206:825);
    CSnd* snd=PsndNewGuestBank3(p,id);
    if(!snd){
        if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest jump: origin SFX %d unavailable\n",id);
        return;
    }
    // Both authored events are short effects; refuse looping substitutions.
    if(snd->Kind()==2){
        snd->Stop(0.0f);
        if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest jump: refused looping SFX %d\n",id);
        return;
    }
    snd->SetPosition(PosAloCenter(p));
    snd->SetFalloff(landing?500.f:200.f,landing?5000.f:4000.f);
    snd->SetVolume(landing?1.f:.6f);
    snd->SetPitch(0.f);
    snd->SetDoppler(0.f);
    if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest jump: %s SFX %d\n",landing?"landing":"takeoff",id);
}
bool ScanJump(GUARD* pg,const glm::vec2& cursor,float pitch,glm::vec3& goal){
    const glm::vec3 start=GuestFeet(pg);
    const float r=glm::length(cursor);
    s.cursorPreview=start+glm::vec3(cursor,0.f);
    if(r<120.f)return false;
    const glm::vec2 dir=cursor/r;
    struct Candidate{glm::vec3 q;float score;};
    std::vector<Candidate> candidates;
    for(float adjust:{0.f,-100.f,100.f,-200.f}){
        const float span=std::clamp(r+adjust,120.f,s.baron?BaronJumpSpan:2000.f);
        for(float band:{s.baron?BaronJumpRise:1500.f,s.baron?300.f:950.f,s.baron?150.f:400.f,0.f,-400.f}){
            glm::vec3 q=start+glm::vec3(dir*span,band);
            if(!FDropOnGround(&q,0.f,-550.f,false)||q.z-start.z>(s.baron?BaronJumpRise:1500.f)||q.z-start.z< -650.f)continue;
            const float wantedZ=std::clamp(pitch*span,-650.f,s.baron?BaronJumpRise:1500.f);
            const float score=std::abs(adjust)*2.f+std::abs(q.z-start.z-wantedZ);
            if(std::none_of(candidates.begin(),candidates.end(),[&](const Candidate& c){return glm::length(c.q-q)<20.f;}))
                candidates.push_back({q,score});
        }
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.score<b.score;});
    if(!candidates.empty())s.cursorPreview=candidates.front().q;
    unsigned tested=0;
    for(auto c:candidates){
        if(++tested>6)break;
        glm::vec3 vel;float duration;
        if(FPlanGuestJump3(start,&c.q,&vel,&duration,2275.f,s.baron?BaronJumpSpan:2000.f,s.baron?BaronJumpRise:1500.f,s.baron?BaronJumpApex:2000.f)){goal=c.q;return true;}
    }
    return false;
}
// Only these two live attack clips get interruption resistance. This is
// not invulnerability: all accepted hits still go through native HP handling.
bool FEctoThrowActive(){
    return s.ecto&&(s.attack==EctoPetard||s.attack==EctoBomb)&&
        s.clip==s.attack&&s.pose&&!FAsegaRetracted(s.pose);
}
// Enter before reading movement/aim/jump inputs, so none of these can
// replace the knockdown clip until the actor has actually stood up.
bool StepEctoReaction(GUARD* pg,const PADCTL* pad){
    ALO* p=pg->palo;
    if(FEctoThrowActive()){
        // Consume any HP change from a path that did not call the contact
        // hook. Never defer the knockdown until after the throw.
        s.ectoHp=pg->n33C;s.ectoPendingHit=false;
        return false;
    }
    if(pg->n33C<s.ectoHp&&!s.ectoReacting)s.ectoPendingHit=true;
    s.ectoHp=pg->n33C;
    if(s.ectoPendingHit){
        s.ectoPendingHit=false;
        CancelAttack(p);
        if(s.flight){SetAloGravity(p,s.oldGravity);s.flight=false;s.flightAirborne=false;}
        s.selecting=false;s.valid=false;
        s.ectoReacting=false;s.ectoReactEnd=0.f;
        if(Pose(p,EctoHurt,false)){
            const auto* d=PasegdOf(s.pose->paseg);
            if(d&&std::isfinite(d->tMax)&&d->tMax>0.f){
                s.ectoReacting=true;
                // The cursor is authoritative; this is only an escape if
                // the animation is unexpectedly stalled or retracted.
                s.ectoReactEnd=g_clock.t+d->tMax+0.5f;
            }
        }
        if(!s.ectoReacting){RetractAsegaPp(&s.pose);s.clip=-1;}
    }
    if(!s.ectoReacting)return false;
    const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
    if(!d||s.clip!=EctoHurt||FAsegaRetracted(s.pose)||s.pose->t>=d->tMax||g_clock.t>=s.ectoReactEnd){
        s.ectoReacting=false;s.ectoReactEnd=0.f;
        RetractAsegaPp(&s.pose);s.clip=-1;
        return false;
    }
    s.previous=pad?pad->grfbtn:0;
    SetAloVelocityTo(p,{0,0,VelAloPos(p).z});
    return true;
}
void RecoverGuest(GUARD* pg){
    ALO* p=pg->palo;
    CancelAttack(p);
    if(s.baron){s.baronPendingHit=false;s.baronReacting=false;s.baronReactUntil=0.f;s.baronHp=pg->n33C;}
    if(s.ecto){
        s.ectoPendingHit=false;s.ectoReacting=false;s.ectoReactEnd=0.f;s.ectoHp=pg->n33C;
    }
    if(s.flight||s.tsaoGravity)SetAloGravity(p,s.oldGravity);
    s.tsaoGravity=false;
    s.flight=false;s.flightAirborne=false;s.selecting=false;s.valid=false;s.aiming=false;s.tsaoAir=false;
    pg->watchB.plo=nullptr;
    SetAloPos(p,s.safeRoot);SetAloVelocityTo(p,{0,0,0});
    s.recoveryAfter=g_clock.t+.6f;
    StepIdle(p);
}

// Tsao profile: verified attack-event timings; no story AI or mission script.
bool StepTsaoPilot(GUARD* pg,const PADCTL* pad)
{
    ALO* p=pg->palo;
    const unsigned down=pad->grfbtn, press=down&~s.previous;
    s.previous=down;
    const bool floor=FGuardFloor(pg);
    const float t=g_clock.t, u=std::clamp(pad->uJoy,0.f,1.f);
    const float cam=std::atan2(pad->matCam[0].y,pad->matCam[0].x);
    if(press&Aim){s.aiming=!s.aiming;if(s.attack)CancelAttack(p);}
    if(s.tsaoAir && floor && t-s.tsaoTakeoff>.18f && VelAloPos(p).z<=60.f){
        s.tsaoAir=false;
        if(s.tsaoGravity)SetAloGravity(p,s.oldGravity);
        s.tsaoGravity=false;
    }
    if((press&Jump)&&floor&&!s.tsaoAir&&Psost(p)){
        if(s.attack)CancelAttack(p);
        if(s.clip==TsaoJump){RetractAsegaPp(&s.pose);s.clip=-1;}
        if(Pose(p,TsaoJump,false)){
            s.tsaoAir=true;s.tsaoTakeoff=t;
            s.oldGravity=Psost(p)->dvGravity;s.tsaoGravity=true;
            constexpr float gravity=1650.f, takeoff=1100.f;
            SetAloGravity(p,{0.f,0.f,-gravity});
            const auto v=VelAloPos(p);
            SetAloVelocityTo(p,{v.x,v.y,takeoff});
            if(s.pose)if(const auto* d=PasegdOf(s.pose->paseg))
                SetAsegaSpeed(s.pose,std::clamp(d->tMax/(2.f*takeoff/gravity),.55f,1.30f));
            return true;
        }
    }
    const bool air=s.tsaoAir||!floor;
    if(!s.attack){
        if(s.aiming)s.heading=cam;
        else if(u>.15f)s.heading=pad->radJoy;
        SetGuardHeading(pg,s.heading);
        int id=-1;
        if((press&Attack))id=air?TsaoAirDash:(s.aiming?TsaoFire:TsaoDash);
        else if((press&Roll)&&!air)id=TsaoSpin;
        if(id>=0){
            if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
            if(Pose(p,id,false)){
                s.attack=id;s.attackEnd=t+std::clamp(PasegdOf(s.pose->paseg)->tMax,.05f,8.f)+.08f;
                s.tsaoPrevPose=0.f;s.guardHits.clear();s.propHits.clear();
                s.waveTimes.clear();s.waveNext=0;
                if(id==TsaoFire){
                    PrepareWaves(s.world,p);
                    const auto* d=PasegdOf(s.pose->paseg);
                    for(const auto& ev:d->aaev[1])
                        if(ev.kind==12&&ev.an[0]==14028&&std::isfinite(ev.t)&&ev.t>=0.f&&ev.t<=d->tMax)
                            s.waveTimes.push_back(ev.t);
                    std::sort(s.waveTimes.begin(),s.waveTimes.end());
                    std::printf("Tsao: %zu fire events\n",s.waveTimes.size());
                }
            }
        }
    }
    if(s.attack){
        const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
        if(!d||FAsegaRetracted(s.pose)){CancelAttack(p);}
        else{
            const float cursor=s.pose->t;
            UpdateTsaoFx();
            if(s.attack==TsaoFire){
                s.heading=cam;SetGuardHeading(pg,s.heading);
                const auto v=pad->matCam[0];const float len=glm::length(v);
                s.songDir=std::isfinite(len)&&len>.01f?v/len:Dir(s.heading);
                while(s.waveNext<s.waveTimes.size()&&cursor>=s.waveTimes[s.waveNext]){
                    ++s.waveNext;EmitWave(p);
                }
            }else{
                const float start=s.attack==TsaoDash?2.f/3.f:s.attack==TsaoSpin?.95f:11.f/12.f;
                const float end=s.attack==TsaoDash?7.f/6.f:s.attack==TsaoSpin?1.25f:d->tMax;
                if(cursor>=start&&s.tsaoPrevPose<=end)AttackHit(p,s.attack==TsaoSpin?Area:Punch);
                const float stride=cursor>=start&&cursor<=end?(s.attack==TsaoDash?600.f:s.attack==TsaoAirDash?650.f:0.f):0.f;
                const auto v=Dir(s.heading)*stride;
                SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});
            }
            s.tsaoPrevPose=cursor;
            if(t>=s.attackEnd||cursor>=d->tMax)CancelAttack(p);
            else {if(s.attack==TsaoFire)SetAloVelocityTo(p,{0,0,VelAloPos(p).z});return true;}
        }
    }
    const float speed=air?((down&Run)?520.f:420.f):((down&Run)?600.f:260.f);
    const auto v=Dir(pad->radJoy)*(u>.15f?speed*u:0.f);
    const auto current=VelAloPos(p);
    if(air){
        const float k=1.f-std::exp(-5.f*std::clamp(g_clock.dt,0.f,.10f));
        const auto smooth=glm::mix(glm::vec2(current),glm::vec2(v),k);
        SetAloVelocityTo(p,{smooth.x,smooth.y,current.z});
        if(s.clip!=TsaoJump)Pose(p,TsaoJump,false);
        return true;
    }
    SetAloVelocityTo(p,{v.x,v.y,current.z});
    if(u<.15f){
        if(!s.aiming||!Pose(p,TsaoAim,true))StepIdle(p);
    }else{
        int id=(down&Run)?TsaoRun:TsaoWalk;
        if(s.aiming){
            const float a=std::remainder(pad->radJoy-s.heading,6.2831853f);
            id=std::abs(a)>2.35619f?TsaoBack:a>.785398f?TsaoLeft:a<-.785398f?TsaoRight:TsaoRun;
        }
        if(!Pose(p,id,true))Pose(p,TsaoRun,true);
    }
    return true;
}
}
void SetGuestScriptHud3(LO* p){if(Live()&&(s.tsao||s.baron))s.scriptHud=p;}
bool FGuestScriptHud3(const LO* p){return p&&Live()&&(s.tsao||s.baron)&&s.scriptHud==p;}
bool FGuestBaron3(const LO* p){return p&&Live()&&s.baron&&p==s.actor;}
static bool FBaronReactionPlaying(){
    if(!s.baronReacting||s.clip!=BaronHurt||!s.pose||FAsegaRetracted(s.pose)||g_clock.t>=s.baronReactUntil)return false;
    const auto* d=PasegdOf(s.pose->paseg);
    return d&&s.pose->t<d->tMax;
}
bool FGuestBaronDamageProtected3(const LO* p){
    // Reserve protection immediately when HP is lost, before another
    // contact can arrive in the same frame. Only the actual hurt take
    // extends the window; no protection during attacks, roll or flight.
    return FGuestBaron3(p)&&!s.flight&&(s.baronPendingHit||FBaronReactionPlaying());
}
void NoteGuestBaronDamage3(const LO* p,int oldHp,int newHp){
    if(!FGuestBaron3(p))return;
    if(newHp<=0){
        s.baronPendingHit=false;s.baronReacting=false;s.baronReactUntil=0.f;
        return;
    }
    if(newHp<oldHp&&!s.flight&&!FBaronReactionPlaying())s.baronPendingHit=true;
}
bool FGuestEcto3(const LO* p){return p&&Live()&&s.ecto&&p==s.actor;}
bool FGuestEctoDamageProtected3(const LO* p){
    return FGuestEcto3(p)&&!FEctoThrowActive()&&(s.ectoPendingHit||s.ectoReacting);
}
void NoteGuestEctoDamage3(const LO* p,int oldHp,int newHp){
    if(!FGuestEcto3(p))return;
    if(FEctoThrowActive()){
        // HP has already been updated by the guard receiver. Record it here
        // so the next frame (including a completed attack) cannot mistake
        // this hit for a new knockdown. Lethal HP still takes the death path.
        s.ectoHp=newHp;s.ectoPendingHit=false;
        return;
    }
    if(newHp<oldHp&&newHp>0&&!s.ectoReacting)s.ectoPendingHit=true;
}
bool FGuestPlayer3(const LO* p){return p&&Live()&&p==s.actor;}
LO* PloGuestPlayer3(){return Live()?s.actor:nullptr;}
LO* PloGuestOriginalPlayer3(){return Live()?s.originalPlayer:nullptr;}
bool FGuestIdleReady3(){return Live()&&s.pose&&IsIdle(s.clip);}
bool FGuestAim3(){return Live()&&s.aiming;}
bool FGuestJumpSelect3(){return Live()&&s.selecting;}
bool FGuestJumpTarget3(glm::vec3* target){if(!target||!FGuestJumpSelect3()||!s.valid)return false;*target=s.dest;return true;}
bool FGuestJumpCursor3(glm::vec3* target){if(!target||!FGuestJumpSelect3())return false;*target=s.valid?s.dest:s.cursorPreview;return true;}
bool BeginGuestPlayer3(SW* sw,LO* p,LO* originalPlayer,bool tsao,bool ecto,bool baron){
    if(!sw||!p||!PguardFromLo(p)||!originalPlayer||p==originalPlayer) return false;
    if(Live()) return false;
    s={}; s.world=sw;s.serial=sw->serial;s.actor=p;s.originalPlayer=originalPlayer;s.tsao=tsao;s.ecto=ecto;s.baron=baron;
    auto* pg=PguardFromLo(p);
    s.heading=St(pg).radHeading;
    s.safeRoot=PosLoWorld(pg->palo);s.safe=true;
    ClearJobs(pg);
    pg->ploTarget=nullptr;
    if(tsao)PrepareTsaoParts(pg->palo);
    if(baron){
        s.baronHp=pg->n33C;
        // The script-free clone must never use live NPC strike volumes.
        for(int id:{BaronHook,BaronPunch,BaronRoll,BaronStomp}){
            if(auto* a=Find(pg->palo,id))if(const auto* d=PasegdOf(a))
                for(const auto& list:d->aaev)for(const auto& ev:list)if(ev.kind==15)BaronEvent(pg->palo,ev);
        }
        BaronSensorsOff(pg->palo);
        std::printf("Baron native speeds: walk %.1f, forward %.1f\n",BaronSpeed(pg,9156),BaronSpeed(pg,Forward));
    }
    if(ecto){
        s.ectoHp=pg->n33C;
        CancelAttack(pg->palo);PrepareEctoParts(pg->palo);EnsureEctoBody3(pg->palo,true);
    }
    s.idleStatusFx=APcImportedIdleStatusFx3(sw,p);
    HideGuestIdleStatusFx();
    std::printf("guest %d: %zu owned idle status decorations hidden\n",p->oid,s.idleStatusFx.size());
    const bool idle=StartIdle(pg->palo);
    HideGuestIdleStatusFx();
    if(!idle)std::printf("guest animation: no compatible idle; controller remains enabled\n");
    if((tsao||ecto||baron) && !idle){ClearTsaoFx();RetractAsegaPp(&s.pose);s={};return false;}
    return true;
}
void EndGuestPlayer3(SW* sw){
    StopGuestSongVoice3(s.actor);
    if(Live()&&sw==s.world){
        RestoreGuestDetectorTargets3(s.actor);
        StopSong();
        auto* p=static_cast<ALO*>(s.actor);
        if(s.rollLaunched)FinishRoll(p);
        if(s.tsao)ClearTsaoFx();
        if(s.baron)CancelAttack(p);
        if(s.ecto){CancelAttack(p);for(auto& pool:ectoPools)if(pool.world==sw&&pool.serial==sw->serial&&pool.guest==s.actor)for(auto& slot:pool.slots)if(slot.shot&&slot.shot->fInWorld)RemoveLo(sw,slot.shot);}
        auto& waves=WaveSlots();
        if(waves.world==sw&&waves.serial==sw->serial&&waves.guest==s.actor)
            for(auto& slot:waves.slots)if(slot.shot&&slot.shot->fInWorld)RemoveLo(sw,slot.shot);
        if(s.flight||s.tsaoGravity)SetAloGravity(p,s.oldGravity);
        if(auto* pg=PguardFromLo(p))pg->watchB.plo=nullptr;
        if(p->fInWorld)SetAloVelocityTo(p,{0,0,0});
        RetractAsegaPp(&s.pose);
    }
    s={};
}
bool StepGuestPlayer3(GUARD* pg) {
    if(!pg||!FGuestPlayer3(pg->palo)) return false;
    ALO* p=pg->palo;
    HideGuestIdleStatusFx();
    if(s.ecto)EnsureEctoBody3(p);
    if(pg->n33C<=0){
        if(s.ecto){s.ectoPendingHit=false;s.ectoReacting=false;s.ectoReactEnd=0.f;}
        if(s.baron){s.baronPendingHit=false;s.baronReacting=false;s.baronReactUntil=0.f;}
        if(s.attack)CancelAttack(p);if(s.baron)SetAloVelocityTo(p,{0,0,VelAloPos(p).z});Pose(p,s.baron?BaronDie:s.tsao?TsaoDie:Die,false);return true;
    }
    // Native water entry is latched by HandleGuardMessage; this controller
    // returns before the normal AI water job. Recover only this instance.
    const glm::vec3 feet=GuestFeet(pg);
    if(s.safe&&(pg->watchB.plo||FGuestWet3(feet))&&g_clock.t>=s.recoveryAfter){
        RecoverGuest(pg);return true;
    }
    if(FGuardFloor(pg)&&!s.flight&&!s.rollLaunched&&g_clock.t>=s.recoveryAfter&&g_clock.t>=s.safeAfter&&!FGuestWet3(feet)){
        s.safeAfter=g_clock.t+.15f;
        glm::vec3 dry=feet;
        if(FGuestFooting3(&dry)&&std::abs(dry.z-feet.z)<80.f){
            s.safeRoot=PosLoWorld(p)+(dry-feet);s.safe=true;
        }
    }
    const PADCTL* pad=PpadctlOfSo3(p);
    if(s.ecto&&StepEctoReaction(pg,pad))return true;
    if(s.baron){
        if(s.baronReacting&&!FBaronReactionPlaying()){
            s.baronReacting=false;s.baronReactUntil=0.f;CancelAttack(p);
        }
        // Also detect an HP change made by other engine paths.
        if(pg->n33C<s.baronHp&&!s.baronReacting&&!s.flight)s.baronPendingHit=true;
        s.baronHp=pg->n33C;
        if(s.baronPendingHit){
            s.baronPendingHit=false;
            if(!s.flight&&!s.baronReacting){
                CancelAttack(p);s.selecting=false;s.valid=false;
                if(Pose(p,BaronHurt,false)&&s.pose&&PasegdOf(s.pose->paseg)){
                    s.baronReacting=true;
                    s.baronReactUntil=g_clock.t+PasegdOf(s.pose->paseg)->tMax/std::max(.1f,std::abs(s.pose->svt))+.1f;
                }
            }
        }
        if(FBaronReactionPlaying()){
            SetAloVelocityTo(p,{0,0,VelAloPos(p).z});s.previous=pad?pad->grfbtn:0;return true;
        }
        if(s.baronReacting){
            s.baronReacting=false;s.baronReactUntil=0.f;CancelAttack(p);
        }
    }
    if(!pad||pad->nControl!=1||FDebugMenuOpen()) {if((s.tsao||s.ecto||s.baron)&&s.attack)CancelAttack(p);else StopSong();s.selecting=false;s.previous=pad?pad->grfbtn:0;if(!s.flight)SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});return true;}
    if(s.tsao)return StepTsaoPilot(pg,pad);
    const unsigned down=pad->grfbtn, press=down&~s.previous, release=s.previous&~down;
    s.previous=down;
    if((press&Aim)&&!s.selecting&&!s.flight) s.aiming=!s.aiming;
    if(!s.ecto&&s.attack==Song&&(!(down&Attack)||!s.aiming||(press&(Jump|Roll))))StopSong();
    const float cam=std::atan2(pad->matCam[0].y,pad->matCam[0].x);
    const float u=std::clamp(pad->uJoy,0.f,1.f);
    const bool floor=FGuardFloor(pg);
    const float t=g_clock.t;
    if((press&Jump)&&floor&&!s.flight&&!s.rollLaunched) {
        if(s.attack)CancelAttack(p);
        s.selecting=true;s.valid=false;s.scanAfter=0.f;
        s.selectHeading=s.heading;
        s.selectPitch=pad->matCam[0].z;
        s.cursor=glm::vec2(Dir(cam))*650.f;
        s.cursorPreview=feet+glm::vec3(s.cursor,0.f);
    }
    if(s.selecting){
        if((press&Roll)||!floor){s.selecting=false;s.valid=false;StepIdle(p);return true;}
        SetGuardHeading(pg,s.selectHeading);
        SetAloVelocityTo(p,{0.f,0.f,VelAloPos(p).z});
        StepIdle(p);
        // Left stick moves a persistent world-space cursor relative to the
        // camera, independently of the actor. Neutral stick keeps the spot.
        if(!(release&Jump)&&u>.20f){
            s.cursor+=glm::vec2(Dir(pad->radJoy))*((u-.20f)/.80f)*1150.f*std::clamp(g_clock.dt,0.f,.10f);
            const float r=glm::length(s.cursor);
            const float cap=s.baron?BaronJumpSpan:2000.f;
            if(r>cap)s.cursor*=cap/r;
        }
        if(!(release&Jump)&&t>=s.scanAfter&&(u>.20f||s.scanAfter==0.f||std::abs(pad->matCam[0].z-s.selectPitch)>.08f)){
            s.selectPitch=pad->matCam[0].z;
            s.valid=ScanJump(pg,s.cursor,s.selectPitch,s.dest);
            s.scanAfter=t+.15f;
        }
        if(release&Jump){
            s.selecting=false;
            glm::vec3 velocity, target=s.dest;float duration=0.f;
            const glm::vec3 screen=ConvertCmWorldToScreen(&g_cm,target+glm::vec3(0,0,12));
            const bool visible=screen.z>1.f&&std::abs(screen.x)<.98f&&std::abs(screen.y)<.98f;
            // Do not choose a different surface on release, nor launch from
            // a red/off-screen cursor.
            if(s.valid&&visible&&Psost(p)&&FPlanGuestJump3(GuestFeet(pg),&target,&velocity,&duration,2275.f,s.baron?BaronJumpSpan:2000.f,s.baron?BaronJumpRise:1500.f,s.baron?BaronJumpApex:2000.f)&&glm::length(target-s.dest)<30.f){
                s.dest=target;
                s.flightOrigin=GuestFeet(pg);s.flightRoot=PosLoWorld(p);s.flightVel=velocity;
                s.oldGravity=Psost(p)->dvGravity;
                SetAloGravity(p,{0.f,0.f,-2275.f});
                SetAloVelocityTo(p,velocity);s.flight=true;s.flightStart=t;
                s.flightDuration=duration;s.jumpEnd=t+duration+0.6f;
                s.flightAirborne=false;
                s.heading=std::atan2(velocity.y,velocity.x);SetGuardHeading(pg,s.heading);Pose(p,s.baron?BaronJump:Leap,false);
                PlayGuestJumpSfx(p,false);
            }
            return true;
        }
        return true;
    }
    if(s.aiming&&!s.attack&&!s.flight) s.heading=cam;
    if(!s.aiming&&u>0.15f&&!s.attack&&!s.flight) s.heading=pad->radJoy;
    if(s.flight){
        const float elapsed=t-s.flightStart;
        const glm::vec3 now=GuestFeet(pg);
        const float span=glm::length(glm::vec2(now-s.flightOrigin));
        if(!floor||now.z>s.flightOrigin.z+30.f)s.flightAirborne=true;
        if(elapsed>0.20f&&s.flightAirborne&&floor&&VelAloPos(p).z<=60.f){
            // Correct only small, clear, supported errors on the intended
            // surface. Never teleport across a wall or onto a different roof.
            glm::vec3 target=s.dest;
            const glm::vec3 error=target-now;
            if(glm::length(glm::vec2(error))<=95.f&&std::abs(error.z)<=50.f&&
               FGuestFooting3(&target)&&FGuestCombatClear3(now+glm::vec3(0,0,75),target+glm::vec3(0,0,75),p,nullptr))
                SetAloPos(p,PosLoWorld(p)+(target-now));
            SetAloGravity(p,s.oldGravity);s.flight=false;
            SetAloVelocityTo(p,{0,0,VelAloPos(p).z});
            if(s.flightAirborne)PlayGuestJumpSfx(p,true);
            s.flightAirborne=false;
        }else if(elapsed>s.flightDuration+1.5f||span>(s.baron?BaronJumpSpan+150.f:2200.f)||now.z>s.flightOrigin.z+(s.baron?BaronJumpApex+100.f:2100.f)||now.z<s.flightOrigin.z-1500.f){
            // A blocked or runaway flight returns to its last verified takeoff.
            SetAloPos(p,s.flightRoot);SetAloVelocityTo(p,{0,0,0});
            SetAloGravity(p,s.oldGravity);s.flight=false;s.flightAirborne=false;
        }else{
            // Do not continue drifting beyond the selected destination.
            const glm::vec2 remaining(s.dest-now);
            const float left=std::max(.08f,s.flightDuration-elapsed);
            glm::vec2 v=remaining/left;
            const float maxSpeed=glm::length(glm::vec2(s.flightVel))*1.15f+25.f;
            const float speed=glm::length(v);
            if(speed>maxSpeed)v*=maxSpeed/speed;
            if(glm::length(remaining)<12.f)v=glm::vec2(0.f);
            if(!FGuestCombatClear3(now+glm::vec3(0,0,80),now+glm::vec3(v*std::clamp(g_clock.dt,0.f,.1f),80),p,nullptr))v=glm::vec2(0.f);
            SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});
            return true;
        }
    }
    if(s.baron){
        if(s.aiming&&s.attack!=BaronRoll){s.heading=cam;SetGuardHeading(pg,s.heading);}
        if(!s.attack&&floor&&(press&(Attack|Roll|BaronStompButton))){
            const int id=(press&BaronStompButton)?BaronStomp:(press&Roll)?BaronRoll:s.aiming?BaronPunch:BaronHook;
            if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
            if(Pose(p,id,false)){
                s.attack=id;s.baronEvent=0;s.baronNext=0;s.guardHits.clear();s.propHits.clear();
                s.baronSensors.clear();s.baronStomps.clear();s.attackTime=t;
                if(id==BaronRoll){
                    if(u>.15f)s.heading=pad->radJoy;
                    s.baronRollHeading=s.heading;s.baronRollOrigin=PosLoWorld(p);
                }
                SetGuardHeading(pg,s.heading);
                if(const auto* d=PasegdOf(s.pose->paseg)){
                    for(const auto& e:d->aaev[0])BaronEvent(p,e);
                    if(id==BaronStomp){
                        // Prefer the three authored sensor-on events; if no
                        // triple is present, use the three ordered effect cues.
                        const int effect=g_disc.FEuropeanBuild()?96228:96222;
                        for(const auto& e:d->aaev[1])if(e.kind==17&&e.an[0]==effect&&e.t>=0.f&&e.t<=d->tMax&&
                            (s.baronStomps.empty()||e.t-s.baronStomps.back()>.12f))s.baronStomps.push_back(e.t);
                        if(s.baronStomps.size()!=3){
                            // The verified PAL take lasts 130 frames. Use
                            // the three measured relative timings if a local
                            // edition changes its effect references.
                            s.baronStomps={d->tMax*(50.f/130.f),d->tMax*(65.f/130.f),d->tMax*(80.f/130.f)};
                            std::printf("Baron R2: using measured PAL landing timings\n");
                        }
                        std::printf("Baron R2: hits at %.3f %.3f %.3f\n",s.baronStomps[0],s.baronStomps[1],s.baronStomps[2]);
                    }
                }
            }
        }
        if(s.attack){
            const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
            if(d&&s.pose&&!FAsegaRetracted(s.pose)){
                while(s.baronEvent<d->aaev[1].size()&&d->aaev[1][s.baronEvent].t<=s.pose->t){
                    const auto& ev=d->aaev[1][s.baronEvent++];
                    BaronEvent(p,ev);
                    if(s.attack!=BaronStomp&&s.attack!=BaronRoll)BaronNativeHit(p);
                }
                if(s.attack==BaronStomp){
                    while(s.baronNext<s.baronStomps.size()&&s.baronStomps[s.baronNext]<=s.pose->t){
                        ++s.baronNext;s.guardHits.clear();s.propHits.clear();AttackHit(p,Area);
                    }
                }else if(s.attack!=BaronRoll)BaronNativeHit(p);
                if(s.pose->t<d->tMax&&t-s.attackTime<d->tMax/std::max(.1f,std::abs(s.pose->svt))+1.f){
                    if(s.attack==BaronRoll){s.heading=s.baronRollHeading;SetGuardHeading(pg,s.heading);}
                    const float speed=s.attack==BaronStomp?0.f:s.attack==BaronRoll?BaronRollMotion(pg):BaronAttackMotion(pg);
                    const auto v=Dir(s.heading)*speed;
                    SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});return true;
                }
            }
            CancelAttack(p);
        }
        SetGuardHeading(pg,s.heading);
        int id=(down&Run)?Forward:9156;
        if(s.aiming){
            const float a=std::remainder(pad->radJoy-s.heading,6.2831853f);
            id=std::abs(a)>2.35619f?Back:a>.785398f?Left:a<-.785398f?Right:Forward;
        }
        const bool running=!s.aiming&&(down&Run);
        const float speed=running?700.f:BaronSpeed(pg,id);
        const auto v=Dir(pad->radJoy)*(u>.15f?speed*u:0.f);
        SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});
        if(!floor)Pose(p,BaronJump,false);
        else if(u<.15f){if(!s.aiming||!Pose(p,8880,true))StepIdle(p);}
        else {
            if(!Pose(p,id,true))Pose(p,Forward,true);
            if(s.pose&&!FAsegaRetracted(s.pose)){
                const float rate=running?700.f/std::max(1.f,BaronSpeed(pg,Forward)):1.f;
                if(s.pose->svtLocal!=rate)SetAsegaSpeed(s.pose,rate);
            }
        }
        return true;
    }
    if(s.ecto){
        // Aim remains live while playing an aimed throw or petard pose.
        // Camera yaw drives the turn, feet remain fixed during the attack.
        if(s.aiming&&!s.flight){
            if(s.attack){
                const float delta=std::remainder(cam-s.heading,6.28318530718f);
                const float turn=6.f*std::clamp(g_clock.dt,0.f,.10f);
                if(std::isfinite(delta))s.heading+=std::clamp(delta,-turn,turn);
            }
            SetGuardHeading(pg,s.heading);
        }
        if((press&(Attack|Roll))&&!s.attack&&floor){
            int id=(press&Roll)?EctoPetard:s.aiming?EctoBomb:(s.ectoMelee++%2?EctoMeleeB:EctoMeleeA);
            if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
            bool ok=Pose(p,id,false);
            if(!ok&&(id==EctoMeleeA||id==EctoMeleeB)){
                id=id==EctoMeleeA?EctoMeleeB:EctoMeleeA;ok=Pose(p,id,false);
            }
            if(ok){
                s.attack=id;s.ectoEvent=0;s.ectoStrike=false;s.guardHits.clear();s.propHits.clear();s.attackTime=t;SetGuardHeading(pg,s.heading);
                if(const auto* d=PasegdOf(s.pose->paseg))for(const auto& ev:d->aaev[0])EctoEvent(p,ev);
                std::printf("Ecto attack: clip %d started\n",id);
            }else std::printf("Ecto attack: requested clip %d unavailable\n",id);
        }
        if(s.attack){
            const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
            if(d&&s.pose&&!FAsegaRetracted(s.pose)){
                while(s.ectoEvent<d->aaev[1].size()&&d->aaev[1][s.ectoEvent].t<=s.pose->t)
                    EctoEvent(p,d->aaev[1][s.ectoEvent++]);
                if(s.ectoStrike)EctoMeleeHit(p);
                if(s.pose->t<d->tMax){SetAloVelocityTo(p,{0,0,VelAloPos(p).z});return true;}
                for(const auto& ev:d->aaev[2])EctoEvent(p,ev);
            }
            CancelAttack(p);
        }
    }
    if(!s.ecto&&(press&(Attack|Roll))&&!s.attack&&floor){
        int id=(press&Roll)?Area:(s.aiming?Song:Punch);
        if(s.clip==id){RetractAsegaPp(&s.pose);s.clip=-1;}
        if(Pose(p,id,false)){
            s.attack=id;s.hit=false;s.attackTime=t;s.punchHits=0;s.rollLaunched=false;s.rollAirborne=false;s.propHits.clear();
            SetGuardHeading(pg,s.heading);
            s.attackEnd=t+std::clamp(PasegdOf(s.pose->paseg)->tMax,0.3f,8.f);
            if(id==Song){SetGuardHeading(pg,s.heading);StartSong(p,pad);}
        }
    }
    if(s.attack==Song){
        if(!floor||!s.pose||FAsegaRetracted(s.pose)){StopSong();}
        else{
            // Aim can change during the held attack without moving the feet.
            // Each wave snapshots the current facing at launch.
            const float delta=std::remainder(cam-s.heading,6.28318530718f);
            const float turn=3.5f*std::clamp(g_clock.dt,0.f,.10f);
            s.heading+=std::clamp(delta,-turn,turn);
            SetGuardHeading(pg,s.heading);
            const glm::vec3 aim=pad->matCam[0];
            const float len=glm::length(aim);
            if(std::isfinite(len)&&len>.01f) {
                const float z=std::clamp(aim.z/len,-1.f,1.f);
                s.songDir=Dir(s.heading)*std::sqrt(std::max(0.f,1.f-z*z))+glm::vec3(0,0,z);
            }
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
    if(s.attack==Punch){
        const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
        const float phase=d&&d->tMax>0.f?std::clamp(s.pose->t/d->tMax,0.f,1.f):1.f;
        constexpr std::array<float,4> windows{.48f,.58f,.68f,.78f};
        while(s.punchHits<windows.size()&&phase>=windows[s.punchHits]){
            ++s.punchHits;s.propHits.clear();AttackHit(p,Punch);
        }
        if(phase<1.f&&floor){
            // Authored advance begins around frame 60/140, ends at 120/140.
            const bool advancing=phase>=.43f&&phase<=.86f;
            const float stride=advancing?600.f:0.f;
            // Faster steps only while the authored run/strike is advancing;
            // keep the windup and recovery at their original rate.
            const float animRate=advancing?1.15f:1.f;
            if(s.pose&&!FAsegaRetracted(s.pose)&&s.pose->svtLocal!=animRate)
                SetAsegaSpeed(s.pose,animRate);
            const auto v=Dir(s.heading)*stride;
            SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});return true;
        }
        if(s.pose&&!FAsegaRetracted(s.pose))SetAsegaSpeed(s.pose,1.f);
        s.attack=0;
    }else if(s.attack==Area){
        const auto* d=s.pose?PasegdOf(s.pose->paseg):nullptr;
        const float phase=d&&d->tMax>0.f?std::clamp(s.pose->t/d->tMax,0.f,1.f):1.f;
        if(!s.hit&&!s.rollLaunched&&phase>=.16f&&floor&&Psost(p)){
            s.rollOldGravity=Psost(p)->dvGravity;s.rollZ=GuestFeet(pg).z;
            s.rollStarted=t;s.rollLaunched=true;
            const float hop=std::clamp((d?d->tMax:1.f)*.55f,.5f,.95f);
            SetAloGravity(p,{0,0,-2275.f});
            const glm::vec3 v=Dir(s.heading)*180.f;
            SetAloVelocityTo(p,{v.x,v.y,2275.f*hop*.5f});return true;
        }
        if(s.rollLaunched){
            const float elapsed=t-s.rollStarted;
            if(!floor||GuestFeet(pg).z>s.rollZ+30.f)s.rollAirborne=true;
            if(floor&&elapsed>.22f&&VelAloPos(p).z<=60.f&&(s.rollAirborne||phase>=.70f)){
                if(!s.hit){s.hit=true;RollImpact(pg);}
                FinishRoll(p);SetAloVelocityTo(p,{0,0,VelAloPos(p).z});
                if(phase<1.f){s.attack=Area;s.hit=true;}
            }else if(elapsed>3.0f){FinishRoll(p);}
            else return true;
        }else if(!s.hit&&phase>=.80f&&floor){s.hit=true;RollImpact(pg);}
        if(s.attack&&phase<1.f){SetAloVelocityTo(p,{0,0,VelAloPos(p).z});return true;}
        if(s.attack)FinishRoll(p);
    }
    SetGuardHeading(pg,s.heading);
    float speed=(down&Run)?600.f:260.f;
    if(s.ecto){
        int id=(down&Run)?Forward:EctoWalk;
        if(s.aiming){const float a=std::remainder(pad->radJoy-s.heading,6.2831853f);id=std::abs(a)>2.35619f?Back:a>.785398f?Left:a<-.785398f?Right:Forward;}
        if(auto* clip=Find(p,id)){glm::vec4 v0(0.f);if(FAsegRootVelocity(clip,p,&v0)){const float v=glm::length(glm::vec2(v0));if(std::isfinite(v)&&v>10.f&&v<2000.f)speed=v;}}
    }
    const glm::vec3 v=Dir(pad->radJoy)*(u>0.15f?speed*u:0.f);
    SetAloVelocityTo(p,{v.x,v.y,VelAloPos(p).z});
    if(!floor){Pose(p,Leap,false);return true;}
    if(u<0.15f){
        if(!s.ecto||!s.aiming||!Pose(p,TsaoAim,true))StepIdle(p);
    }else{
        int id=(down&Run)?Forward:(s.ecto?EctoWalk:Walk);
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
