// See aicarm3.h. Ported from the Sly 3 decomp (orig3 addresses in the comments).

#include "copsmap3.h"
#include "game/trigger3.h"
#include "aicarm3.h"
#include "pcguest3.h"
#include "pccharacter.h"
#include "pcloader.h"
#include <cctype>
#include <string>
#include <array>
#include <random>
#include <unordered_set>

#include "aijobs.h"
#include "activate.h"
#include "alo.h"
#include "animfind.h"
#include "so.h"
#include "asega.h"
#include "actanim.h"
#include "clock.h"
#include "guard.h"
#include "glob.h"
#include "jump.h"
#include "lo.h"
#include "marker.h"
#include "objmethod.h"
#include "po.h"
#include "smrun.h"
#include "activate.h"
#include "projectile.h"
#include "splitscreen3.h"
#include "sound.h"
#include "screenrt.h"
#include "hud.h"
#include "step.h"
#include "stepphys.h"
#include "sw.h"
#include "vtnative.h"
#include "xf.h"
#include "cm.h"
#include "cplcy.h"
#include "disc.h"
#include "detect.h"
#include "damage.h"
#include "aipursuit.h"
#include "eval.h"
#include "actor.h"
#include "pe.h"
#include "game/sly3.h"
#include "game/task3.h"
#include "eval.h"
#include "frame.h"
#include "sidebag.h"
#include "proc.h"
#include "cmworld.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

void RevealWorldMarkers();
float VzDoubleJump(float vz, float g);

int NRandInRange(int nLow, int nHigh);                       // util.h (orig 0x11D3F8; orig3 0x11E8F0)
void BindLoPartsTable3(ALO* palo, int c, uint32_t vaTable);   // loaders.cpp
void SetBindPartsFromTemplate3(bool f);                       // loaders.cpp
glm::vec3 VelBallisticLaunch(float gPitch, const glm::vec3& posStart, const glm::vec3& pos, const glm::vec3& accel);   // launcher.cpp (orig3 0x212480)
glm::mat3 BuildLookAtMatrixZ(const glm::vec3& vec);   // mat.h (orig3 0x11CBA0)

namespace
{
bool FPrint() { static const bool s_f = std::getenv("SLY3_CARMPRINT") != nullptr; return s_f; }

// the guard's +0x130 (the player index) by object
std::unordered_map<const LO*, int> s_mpiplayer;
const LO* s_ploEnhancedPlayer=nullptr;
uint32_t s_serialEnhanced=0, s_serialEnhancedShots=0;
// Separate lazy pools: a menu switch never changes an already-launched shot.
enum { ENH_FAST, ENH_SLOW, ENH_PLAYABLE, ENH_CHARGED, ENH_SHOT_COUNT };
struct ENHSHOTPOOL {
    std::vector<ALO*> shots;
    bool tried=false;
    const char* status="Not loaded";
};
std::array<ENHSHOTPOOL,ENH_SHOT_COUNT> s_enhancedPools;
int s_iEnhancedProjectile=ENH_FAST;
bool s_mixedMissile=false;
std::array<int,20> s_mixedDeck{};
size_t s_mixedCursor=20;
std::mt19937 s_mixedRng{0x65CA35u};
int MixedMissileType(){
    if(s_mixedCursor==s_mixedDeck.size()){
        s_mixedDeck.fill(ENH_SLOW);
        std::fill_n(s_mixedDeck.begin(),13,ENH_FAST);
        std::shuffle(s_mixedDeck.begin(),s_mixedDeck.end(),s_mixedRng);
        s_mixedCursor=0;
    }
    return s_mixedDeck[s_mixedCursor];
}
constexpr const char* s_enhancedShotNames[]={"NPC fast","NPC slow","Playable normal","Playable charged"};
constexpr const char* s_enhancedGroupNames[]={"carmelitamissilefast","carmelitamissileslow","carmelitamissileplayable","carmelitamissileplayablecharged"};
int s_enhancedRunTrim=150;
int s_enhancedWalkTrim=75;
std::string s_enhancedRunSync="Run to measure clip";
bool s_enhancedAnimations=true;
bool s_enhancedPursuit=true;
int s_animChoice[5]={0,0,0,0,0}; // jump, inspect, detect, hurt, preview
constexpr int s_animJump[]={8861,696,8876}, s_animInspect[]={8921,8907},
    s_animDetect[]={1998,8859}, s_animHurt[]={8891,455},
    s_animPreview[]={8882,8923,8880,8834,8861,696,8876,8907,8921,8859,1998,8888,8891,455,8818,8810,8830,8832,806,8853,8855};
int s_animPreviewPending=-1;
std::string s_poseStatus="Not active",s_shotPoseStatus="Shoot to test";
const char* s_poseLookupReason="clip not found";
std::vector<std::string> s_poseHistory;
void RecordPose(const std::string& msg){
    if(std::find(s_poseHistory.begin(),s_poseHistory.end(),msg)!=s_poseHistory.end())return;
    if(s_poseHistory.size()>=24)s_poseHistory.erase(s_poseHistory.begin());
    s_poseHistory.push_back(msg);
}
std::string PoseResult(int oid,ASEGA* a){
    int n=0,top=0;
    if(a&&!a->fRetracted)for(CTRLASEG* c=a->pctrlFirst;c;c=c->pnextAsega){
        ++n;if(c->pxf&&c->pxf->pctrlFirst==c)++top;
    }
    return "ASEG "+std::to_string(oid)+": "+std::to_string(top)+"/"+std::to_string(n)+" active channels";
}
std::vector<std::string> s_enhancedShotScan, s_enhancedShotOther;
uint32_t s_carmNpcTraceSerial=0;
std::vector<std::string> s_carmNpcTrace;
void SyncNpcTrace3(SW* psw)
{
    const uint32_t serial=psw?psw->serial:0;
    if(serial!=s_carmNpcTraceSerial){s_carmNpcTraceSerial=serial;s_carmNpcTrace.clear();}
}
std::unordered_map<const LO*, std::vector<LO*>> s_mpShotTargets;

const bool s_fRegisterShotTargets = [] {
    // EOPID 1548 supplies up to 32 targets for Carmelita's aim (orig3 0x1628C8).
    RegisterObjectMethod3(0x10EFF0, [](LO* plo, const std::vector<CRef>& args) {
        auto& targets = s_mpShotTargets[plo];
        targets.clear();
        for (const CPair* entry = args.empty() ? nullptr : args[0].m_ppair.get();
             entry && targets.size() < 32; entry = entry->m_ppairNext.get())
            if (const CRef& ref = entry->m_ref; ref.m_tagk == TAGK_Basic && FBasicLive(ref.m_pbasic))
                if (auto* target = dynamic_cast<LO*>(ref.m_pbasic)) targets.push_back(target);
        if (FPrint()) std::printf("carm3: %d authored shot targets %zu\n", plo->oid, targets.size());
        return CRef(TAGK_Void);
    });
    return true;
}();
struct CARMPOWER { int kind = -1; int meter = 0; };
std::unordered_map<const LO*, CARMPOWER> s_mppower;   // (orig3 the guard's +0x18B0 and SO +0x174)

// orig3: her +0x1884 target box (0x162108: +0x8 the state -1, +0x18 3000 the range to lock on, +0x1C 4000 the range to
// keep it, +0x20 0.5 s to lock, +0x24 1 s out of sight to lose it; +0x0 the target, +0x4 her (the camera's owner), +0x14
// the box's screen object (option 1414, Sly 3 EOPID 1542 +0x1898)): the charged shot's lock-on (power-up 0x33)
struct CARMBOX
{
    LO* ptarget = nullptr;   // +0x0
    int state = -1;          // +0x8
    float tState = 0.0f;     // +0xC
    float tSeen = 0.0f;      // +0x10
};
std::unordered_map<const LO*, CARMBOX> s_mpbox;

// the pad's buttons as the game reads them (the PADCTL's grfbtn: the decomp's masks, 0x1A7A80)
constexpr uint32_t BTN3_R1 = 0x08, BTN3_L1 = 0x04, BTN3_Triangle = 0x10, BTN3_Circle = 0x20, BTN3_Cross = 0x40,
                   BTN3_Square = 0x80, BTN3_L3 = 0x200;

// orig3 D_00317530: the feet's forward in the heading's frame (read from the ELF; the moves' velocities are -speed x it)
glm::vec3 VecForward()
{
    static const glm::vec3 s_v = [] {
        glm::vec3 v;
        for (int i = 0; i < 3; ++i)
        {
            const uint32_t u = g_disc.U32Elf(0x317530 + 4u * uint32_t(i));
            std::memcpy(&v[i], &u, 4);
        }
        return v;
    }();
    return s_v;
}

LO* PloPartAt(ALO* palo, uint32_t ib3)
{
    for (const auto& [ib, plo] : palo->apart)
        if (ib == (FN3_TAG | ib3) || ib == ib3) return plo;
    return nullptr;
}

// orig3 0x1611B0: the run's speed: with the robber (the global player D_00370AC0, Sly) in the world (his +0x28 bit 56:
// Sly 3's "in the world" bit, scene.h's inherited, not Sly 2's removed bit) 800 + 0.075 x her distance from him, kept
// in 850..1100 (she catches up from afar); else 850. (Round 9: natively it was 850 always, bit 56 read as Sly 2's.)
// PC teams: the nearest robber.
float SRun(const LO* ploHer)
{
    if (FCarmEnhancedPlayer3(ploHer)) return 600.0f;
    if (!ploHer || !g_psw) return 850.0f;
    LO* ploRobber = nullptr;
    float d = 1e30f;
    for (int i = 0; i < split3::CView(); i += 2)
        if (LO* plo = split3::PloPlayer(g_psw, i); plo && plo->fInWorld && (FGuestPlayer3(plo)||FCidDerivedFrom(plo->Cid(), S3CID(0x34))))
            if (const float dk = glm::length(PosLoWorld(plo) - PosLoWorld(ploHer)); dk < d) d = dk, ploRobber = plo;
    if (!ploRobber)
    {
        ploRobber = PloPoCurrent(g_psw);
        if (!ploRobber || !ploRobber->fInWorld || ploRobber == ploHer) return 850.0f;
        d = glm::length(PosLoWorld(ploRobber) - PosLoWorld(ploHer));
    }
    return std::clamp(800.0f + 0.075f * d, 850.0f, 1100.0f);
}

// the stick's world heading in the player's view (orig3 0x168108 on the player's camera 0x1F4A80: po.cpp's
// UpdatePadctl already turned it by the seat's view camera)
float RadStick(const PADCTL* ppc) { return ppc ? ppc->radJoy : 0.0f; }
float UStick(const PADCTL* ppc) { return ppc ? ppc->uJoy : 0.0f; }
float CarmRunSpeedScale(const LO* p) {return FCarmEnhancedPlayer3(p)?1.f:cops3::GSpeedScale(p);}
float GEnhancedMissileSpeed(const LO* p)
{
    // Sly 3's option 509 lives at +0x240 (Sly 2 +0x260).
    float speed=800.f;uint32_t bits;std::memcpy(&bits,&speed,4);
    bits=p->U32Field3(0,0x240,bits);std::memcpy(&speed,&bits,4);
    return std::isfinite(speed)&&speed>0.f?speed:800.f;
}

// Private shuffle bag: exactly seven fast and three slow picks per ten aimed shots,
// without consuming the original game's random stream.
std::mt19937 s_enhShotRng{0xCA4E11u};
std::array<int,10> s_enhShotDeck{};
size_t s_iEnhShot=s_enhShotDeck.size();
int OidNextEnhancedAimedShot()
{
    if(s_iEnhShot==s_enhShotDeck.size()){
        s_enhShotDeck={8855,8855,8855,8855,8855,8855,8855,8853,8853,8853};
        std::shuffle(s_enhShotDeck.begin(),s_enhShotDeck.end(),s_enhShotRng);
        s_iEnhShot=0;
    }
    return s_enhShotDeck[s_iEnhShot++];
}
ASEG* PasegEnhancedOwned(ALO* p,int oid)
{
    s_poseLookupReason="clip not found";
    auto candidate=[&](LO* lo)->ASEG*{
        if(!lo||lo->oid!=oid||lo->Cid()!=S3CID(0x6D))return nullptr;
        s_poseLookupReason="no compatible pose channels";
        auto* clip=static_cast<ASEG*>(lo);
        const ASEGD* pd=PasegdOf(clip);
        if(!pd||!std::isfinite(pd->tMax)||pd->tMax<=0.03f)return nullptr;
        for(const ASEGCHN& ch:pd->achn){
            ALO* target=nullptr; XF* xf=nullptr;
            if(FEnhancedPoseTarget(clip,p,ch,&target,&xf))return clip;
        }
        return nullptr;
    };
    if(ASEG* a=candidate(PloFindSwChild(p,oid)))return a;
    std::vector<LO*> roots;
    for(LO* node=p;node&&roots.size()<16;node=node->ploCloneOf)roots.push_back(node);
    // Same actor group found by the Animation Lab: the native Venice template.
    if(LO* root=PloKeptFind(3,28,sly3::CID_CARMELITA))roots.push_back(root);
    for(SW* sw:{g_psw,PswKeptWorld(3)})if(sw)
        for(LO* lo:AploOfOid(sw,oid))
            for(LO* root:roots)
                if(FLoInParentChain(lo,root))
                    if(ASEG* a=candidate(lo))return a;
    return nullptr;
}
float TEnhancedShotMarker(ASEG* clip,bool* authored)
{
    const ASEGD* pd=PasegdOf(clip);
    for(const ASEGEV& ev:pd->aaev[1])
        if(ev.kind==11&&ev.an[0]==0x2AA&&std::isfinite(ev.t)&&ev.t>=0.f&&ev.t<=pd->tMax){
            *authored=true;return ev.t;
        }
    // An NPC clip can have a script rather than the playable Fire message. Do
    // not execute it or guess its opcode. Use a provisional clip-relative time.
    *authored=false;return std::min(0.25f,pd->tMax*0.35f);
}


}  // namespace

namespace
{
LO* PscreenBox(LO* plo)
{
    LO* p = plo && g_psw ? PloFindSwObjectByOid(g_psw, OID(plo->U32Field3(0, 0x1898, 0xFFFFFFFFu))) : nullptr;
    return p && FCidDerivedFrom(p->Cid(), S3CID(0x7E)) ? p : nullptr;   // (a SCREENOBJ: Sly 3 0x9E)
}

// her view's picture in the 640 x 480 canvas (the camera's rectangle +0x150 / +0x160): in the two-player screen mode her
// band's view box hole as the HUD draws it (hud.h abox2p, 640 x 448 units), else the whole canvas
void RectBox(const LO* plo, float* px0, float* py0, float* px1, float* py1)
{
    const int i = IPlayerCarm3(plo);
    *px0 = 0.0f, *px1 = 640.0f, *py0 = 0.0f, *py1 = 480.0f;
    if (!g_psw || g_psw->nScreenMode3 != 2 || (i != 0 && i != 1)) return;
    const CHud::BOX2P& b = g_hud.abox2p[i];
    if (b.frame < 0 || b.hole.z <= b.hole.x) { *py0 = 240.0f * float(i), *py1 = 240.0f * float(i + 1); return; }
    constexpr float ky = 480.0f / 448.0f;
    *px0 = b.hole.x, *px1 = b.hole.z, *py0 = b.hole.y * ky, *py1 = b.hole.w * ky;
}

const CM& CmCarm(const LO* plo) { return split3::CmView(std::max(0, IPlayerCarm3(plo))); }

// orig3: 0x162698: the box's state; the screen object's parts: 1 aiming (slot 53 on 0x3BE, placed in her camera's
// rectangle (0x2643D0), part 0x3D8 started at fraction 0), 2 locked (0x3D5 / 0x3D6); leaving 1 / 2 resets them; -1 / 0:
// hidden (slot 54)
void SetBoxState(LO* plo, CARMBOX& b, int state)
{
    if (state == b.state) return;
    LO* pscr = PscreenBox(plo);
    if (pscr && b.state == 1) ResetScreenObjPart(pscr, 0x3D8);
    if (pscr && b.state == 2) { ResetScreenObjPart(pscr, 0x3D5); ResetScreenObjPart(pscr, 0x3D6); }
    if (FPrint()) std::printf("carm3: %d target box %d -> %d (target %d, screen %d)\n", plo->oid, b.state, state, b.ptarget ? b.ptarget->oid : -1, pscr ? pscr->oid : -1);
    b.state = state;
    b.tState = g_clock.t;
    if (state == 1)
    {
        b.tSeen = g_clock.t;
        if (pscr)
        {
            // (PC: as the aim's HUD (SetAim): drawn above the two-player frame 3325, which hid it under its view box)
            if (g_psw && g_psw->nScreenMode3 == 2)
                if (LO* pframe = PloFindSwObjectByOid(g_psw, 3325); pframe && NScreenObjPrio(pscr) <= NScreenObjPrio(pframe))
                    SetScreenObjPrio(pscr, NScreenObjPrio(pframe) + 1);
            ShowScreenObj(pscr, 0x3BE);
            SelectScreenObjPart(pscr, 0x3D8);   // (0x262450: the group having the part plays it)
            SetScreenObjFraction(pscr, 0x3D8, 0.0f);
        }
    }
    else if (state == 2)
    {
        if (pscr) { SelectScreenObjPart(pscr, 0x3D5); SelectScreenObjPart(pscr, 0x3D6); }
    }
    else if (pscr) HideScreenObj(pscr);
}

// orig3: 0x162060: the target is in the world (bit 56), not knocked out (a PO's vt slot 81 2; the class 0x66: never)
bool FBoxTargetValid(const CARMBOX& b)
{
    LO* pt = b.ptarget;
    if (!pt || !pt->fInWorld) return false;
    static const auto s_pfnStatus = reinterpret_cast<int (*)(LO*)>(PvNativeFn(0x140F70));   // (vt slot 81)
    if (FCidDerivedFrom(pt->Cid(), S3CID(0x31))) return !(s_pfnStatus && s_pfnStatus(pt) == 2);
    return true;
}

// orig3: 0x161DF8: the target seen from her camera: its sphere of radius r in the view (0x167F60), within gMax of the
// camera, and of four points around it (r toward the camera, r up / down, r to the side) one at least not hidden from
// the camera by the world's solids (0x25CF18 / 0x165000)
bool FBoxTargetSeen(const LO* plo, const CARMBOX& b, float r, float gMax)
{
    const CM& cm = CmCarm(plo);
    const glm::vec3 pos = PosLoWorld(b.ptarget);
    const glm::vec3 q = ConvertCmWorldToScreen(&cm, pos);
    if (q.z <= -r) return false;
    const float m = q.z > 1.0f ? r / q.z : r;   // (the sphere's margin on the screen, roughly)
    if (std::fabs(q.x) > 1.0f + m / cm.xScreenRange || std::fabs(q.y) > 1.0f + m / cm.yScreenRange) return false;
    if (gMax < glm::length(pos - cm.pos)) return false;
    std::vector<SOE*> apsoe;
    if (g_psw)
        for (LO* p : g_psw->mpcidaplo[S3CID(0x31)])
            if (p && p->fInWorld && p != b.ptarget && p != plo)
                for (SOE& soe : static_cast<ALO*>(p)->asoe)
                    if (!soe.f48) apsoe.push_back(&soe);
    const glm::vec3 up = glm::vec3(cm.mat[2]);
    glm::vec3 dir = cm.pos - pos;
    dir = glm::length(dir) > 1e-4f ? glm::normalize(dir) : glm::vec3(1.0f, 0.0f, 0.0f);
    glm::vec3 side = glm::cross(up, dir);
    side = glm::length(side) > 1e-4f ? glm::normalize(side) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 c = pos + dir * r;
    const glm::vec3 apos[4] = {c, c + up * r, c - up * r, c + side * r};
    for (const glm::vec3& p : apos)
    {
        LSG lsg;
        if (!PsoeHitTestLineObjects(0, cm.pos, p, apsoe, &lsg)) return true;
    }
    return false;
}

// orig3: 0x162148: the box's update (from the power-up's 0x15FE68 while the charged shot is held): 0 -> 1 when the target
// is valid and seen within 3000 (radius 5); 1 -> 2 after 0.5 s, -> 0 when not seen for 1 s or invalid; 2 -> 0 likewise;
// while 1 / 2 the target seen within 4000 (radius 50) keeps it
void UpdateBox(LO* plo, CARMBOX& b)
{
    int state;
    do
    {
        state = b.state;
        switch (state)
        {
        case 0:
            if (FBoxTargetValid(b) && FBoxTargetSeen(plo, b, 5.0f, 3000.0f)) SetBoxState(plo, b, 1);
            break;
        case 1:
            if (!FBoxTargetValid(b)) SetBoxState(plo, b, 0);
            else if (g_clock.t - b.tSeen > 1.0f) SetBoxState(plo, b, 0);
            else if (g_clock.t - b.tState > 0.5f) SetBoxState(plo, b, 2);
            break;
        case 2:
            if (!FBoxTargetValid(b) || g_clock.t - b.tSeen > 1.0f) SetBoxState(plo, b, 0);
            break;
        default: break;
        }
    } while (b.state != state);
    if ((b.state == 1 || b.state == 2) && FBoxTargetSeen(plo, b, 50.0f, 4000.0f)) b.tSeen = g_clock.t;
}

// orig3: 0x162370 (her draw, slot 21 0x161CD0 -> 0x162678, in the box's states 1 / 2): the box around the target on the
// screen: the target's centre and the 8 corners of its box ({+-50, +-50, 100 / -50} in its frame) projected through her
// camera; the scale by the corners' spread x 0.015 in [0.25, 1.25]; aiming (1) it closes in from the view's centre at
// scale 3.5 over the 0.5 s; the point held inside the view's rectangle (0x262848: the root scaled and moved)
void PlaceBox(LO* plo, const CARMBOX& b)
{
    LO* pscr = PscreenBox(plo);
    if (!pscr || !b.ptarget || b.state < 1 || b.state > 2) return;
    const CM& cm = CmCarm(plo);
    float x0, y0, x1, y1;
    RectBox(plo, &x0, &y0, &x1, &y1);
    auto toRect = [&](const glm::vec3& w) {
        const glm::vec3 q = ConvertCmWorldToScreen(&cm, w);
        return glm::vec2(x0 + (q.x * 0.5f + 0.5f) * (x1 - x0), y0 + (0.5f - q.y * 0.5f) * (y1 - y0));
    };
    const glm::mat4 m = sly3::MatLoWorld3(b.ptarget);
    glm::vec2 pos = toRect(glm::vec3(m[3]));
    glm::vec2 vMin(FLT_MAX), vMax(-FLT_MAX);
    static const glm::vec3 s_acorner[8] = {{50, 50, 100}, {50, -50, 100}, {-50, 50, 100}, {-50, -50, 100},
                                          {50, 50, -50}, {50, -50, -50}, {-50, 50, -50}, {-50, -50, -50}};
    for (const glm::vec3& c : s_acorner)
    {
        const glm::vec2 v = toRect(glm::vec3(m * glm::vec4(c, 1.0f)));
        vMin = glm::min(vMin, v);
        vMax = glm::max(vMax, v);
    }
    float gScale = std::clamp(glm::length(vMin - vMax) * 0.015f, 0.25f, 1.25f);
    if (b.state == 1)
    {
        const glm::vec2 posCenter = toRect(cm.pos + glm::vec3(cm.mat[0]) * 1000.0f);   // (0x1622C0 of the origin: the view's centre)
        const float t = std::clamp((g_clock.t - b.tState) / 0.5f, 0.0f, 1.0f);
        pos = pos * t + posCenter * (1.0f - t);
        gScale = (1.0f - t) * 3.5f + t * gScale;
    }
    pos.x = float(std::clamp(int(pos.x), int(x0), int(x1)));
    pos.y = float(std::clamp(int(pos.y), int(y0), int(y1)));
    SetScreenObjRootXY(pscr, true, gScale, pos.x, pos.y);
    if (static const bool s_f = std::getenv("SLY3_CARMBOXPRINT") != nullptr; s_f)
        std::printf("carm3: box %d state %d at %.1f %.1f scale %.2f (rect %.0f %.0f %.0f %.0f) screen state %d prio %d\n", pscr->oid, b.state, pos.x, pos.y,
                    gScale, x0, y0, x1, y1, NScreenObjState(pscr), NScreenObjPrio(pscr));
}
}  // namespace


JOBCARM3::~JOBCARM3()
{
    ClearEnhancedPose();
}
void JOBCARM3::ClearEnhancedPose()
{
    RetractAsegaPp(&pasegaEnhancedBody);
    oidEnhancedBody=-1;
    oidEnhancedGesture=-1;
    enhancedPendingAim=-1;
    enhancedHighPhase=0;
}
void JOBCARM3::CancelEnhancedGesture()
{
    if (oidEnhancedGesture<0) return;
    oidEnhancedGesture=-1;
    RetractAsegaPp(&pasegaEnhancedBody);
    oidEnhancedBody=-1;
}
void JOBCARM3::StartEnhancedGesture(int oid)
{
    CancelEnhancedGesture();
    oidEnhancedGesture=oid;
    tEnhancedGesture=g_clock.t;
}
namespace {
LO* OtherFreeRoamPlayer(LO* self)
{
    if (!g_psw || !split3::FFreeRoam() || !self) return nullptr;
    for(int i=0;i<2;++i)
        if(split3::PloPlayer(g_psw,i)==self) return split3::PloPlayer(g_psw,1-i);
    return nullptr;
}
bool LivePursuitPlayer(LO* p)
{
    if(!p||!p->fInWorld||p->fRemoved||NPlayerStatus77(p)==2) return false;
    if(ACTOR* a=PactorFromLo(p)) {
        const int* hp=DmgCounterOf(a);
        if(hp&&DmgCapacityOf(a)>0) return *hp>0;
    }
    if(GUARD* pg=PguardFromLo(p);pg&&pg->n338>0) return pg->n33C>0;
    return true;
}
bool SeesPursuitPlayer(GUARD* pg, LO* p, bool acquire)
{
    if(!pg||!LivePursuitPlayer(p))return false;
    const glm::vec3 d=PosLoWorld(p)-PosLoWorld(pg->palo);
    const float r=std::hypot(d.x,d.y);
    // The handheld character may not have its NPC flashlight volume enabled.
    // Use a manual field of view with the original hidden/LOS/smoke tests.
    if(glm::length(d)>(acquire?4500.f:6000.f))return false;
    if(r>0.01f) {
        const float h=St(pg).radHeading;
        const float dot=(std::cos(h)*d.x+std::sin(h)*d.y)/r;
        if(dot<(acquire?0.7660444f:0.3420201f))return false; // 40 / 70 degrees
    }
    return FCarmPursuitVisible3(pg->palo,p);
}
}
void JOBCARM3::EndEnhancedPursuit(bool inspect)
{
    if(!pursuitTarget)return;
    pursuitTarget=nullptr;
    pursuitLost=pursuitFar=0.f;
    pursuitSearching=false;
    // The inspection is a single cancellable visual, never a delayed command.
    if(inspect && s_enhancedAnimations && pguard && st>=0 && st<=4 &&
       stGun==-1 && !enhancedHighPhase && !FPcCarmContextSelecting(pguard->palo))
        StartEnhancedGesture(s_animInspect[s_animChoice[1]]);
}
void JOBCARM3::UpdateEnhancedPursuit()
{
    if(!pguard)return;
    LO* other=OtherFreeRoamPlayer(pguard->palo);
    if(pursuitTarget && (!s_enhancedPursuit || other!=pursuitTarget ||
       !LivePursuitPlayer(other) || pguard->n33C<=0 || st==14 || st<0))
        EndEnhancedPursuit(pguard->n33C>0 && st>=0 && st<=4);
    float desired=600.f;
    const float dt=std::max(0.f,g_clock.dt);
    if(pursuitTarget) {
        const float d=glm::length(PosLoWorld(other)-PosLoWorld(pguard->palo));
        pursuitFar=d>6000.f ? pursuitFar+dt : 0.f;
        const bool seen=SeesPursuitPlayer(pguard,other,false);
        pursuitLost=seen?0.f:pursuitLost+dt;
        pursuitSearching=!seen;
        if(pursuitLost>=8.f || pursuitFar>=3.f) EndEnhancedPursuit(true);
        else desired=std::clamp(800.f+0.075f*d,850.f,1100.f);
    }
    // Smooth both the catch-up acceleration and the return to normal running.
    pursuitSpeed+=std::clamp(desired-pursuitSpeed,-650.f*dt,650.f*dt);
}
bool FCarmEnhancedPursuitEnabled3(){return s_enhancedPursuit;}
void ToggleCarmEnhancedPursuit3(){s_enhancedPursuit=!s_enhancedPursuit;}
static JOBCARM3* PjobEnhancedPursuit3()
{
    if(!FCarmEnhancedPlayer3(s_ploEnhancedPlayer))return nullptr;
    GUARD* pg=PguardFromLo(const_cast<LO*>(s_ploEnhancedPlayer));
    return pg?dynamic_cast<JOBCARM3*>(PjobFind(pg,CID_JOBCARM3)):nullptr;
}
void CancelCarmEnhancedPursuitFor3(const LO* actor)
{
    if(!actor)return;
    if(auto* job=PjobEnhancedPursuit3()){
        if(actor==s_ploEnhancedPlayer){job->EndEnhancedPursuit(false);job->pursuitSpeed=600.f;}
        else if(actor==job->pursuitTarget)job->EndEnhancedPursuit(true);
    }
}
int NCarmEnhancedPursuitOf3(const LO* target)
{
    if(!s_enhancedPursuit||!target||!split3::FFreeRoam())return 0;
    const auto* job=PjobEnhancedPursuit3();
    return job&&job->pursuitTarget==target&&OtherFreeRoamPlayer(const_cast<LO*>(s_ploEnhancedPlayer))==target
        ? (job->pursuitSearching?2:1):0;
}
const char* PchzCarmEnhancedPursuit3()
{
    const auto* job=PjobEnhancedPursuit3();
    if(!job||!job->pursuitTarget)return "Normal";
    return job->pursuitSearching?"Searching":"Pursuing";
}
void JOBCARM3::UpdateEnhancedPose()
{
    if(!pguard||!FCarmEnhancedPlayer3(pguard->palo)||!s_enhancedAnimations){
        if(pasegaEnhancedBody||oidEnhancedBody!=-1)ClearEnhancedPose();
        return;
    }
    ALO* p=pguard->palo;
    int oid=-1; bool loop=false;
    const bool selecting=FPcCarmContextSelecting(p);
    const bool idle=(st==0||st==2)&&!enhancedHighPhase;
    // Keep the gesture pose under the upper-body overlay until the shot ends.
    if(idle && oidEnhancedGesture>=0 && stGun!=-1 && !enhancedHighPhase) {
        if(pasegaEnhancedBody && !FAsegaRetracted(pasegaEnhancedBody)) SetAsegaSpeed(pasegaEnhancedBody,0.f);
        return;
    }
    // Gestures are one-shots, cancelled by movement, damage, firing or jump.
    if(!idle)oidEnhancedGesture=-1;
    if(idle&&!selecting&&oidEnhancedGesture<0&&s_animPreviewPending>=0){oidEnhancedGesture=s_animPreviewPending;s_animPreviewPending=-1;tEnhancedGesture=g_clock.t;}
    if(oidEnhancedGesture>=0){
        bool finished=false;
        if(oidEnhancedBody==oidEnhancedGesture){
            const auto* data=pasegaEnhancedBody&&pasegaEnhancedBody->paseg?PasegdOf(pasegaEnhancedBody->paseg):nullptr;
            finished=!pasegaEnhancedBody||FAsegaRetracted(pasegaEnhancedBody)||
                pasegaEnhancedBody->svt<=0.f||(data&&pasegaEnhancedBody->t>=data->tMax-0.01f);
        }
        if(g_clock.t-tEnhancedGesture>0.15f&&(finished||g_clock.t-tEnhancedGesture>12.f))
            CancelEnhancedGesture();
        else oid=oidEnhancedGesture;
    }
    if(enhancedHighPhase) {oid=s_animJump[s_animChoice[0]];loop=false;}
    if(oid<0)switch(st){
        case 0: if(g_clock.t-tSt<2.f){oid=8880;}break;
        case 2: if(!FPcCarmContextSelecting(p)&&int(std::max(0.f,g_clock.t-tSt)/5.f)%2==0){oid=8923;loop=true;}break;
        case 3: oid=8882;loop=true;break;
        case 11: oid=8834;break;
        case 12: case 13: case 20: oid=s_animHurt[s_animChoice[3]];break;
        case 14: oid=8832;break;
        case 16: oid=8818;loop=true;break;
        case 19: oid=s_animJump[s_animChoice[0]];break;
        default: break; // native run, jump, aim-walk and fall
    }
    if(oid<0){
        if(pasegaEnhancedBody)RetractAsegaPp(&pasegaEnhancedBody);
        oidEnhancedBody=-1;s_poseStatus="Native movement";
        return;
    }
    const bool changed=oid!=oidEnhancedBody||(!enhancedHighPhase&&oidEnhancedGesture<0&&tEnhancedBodyState!=tSt);
    const bool retrigger=oidEnhancedGesture==oid&&tEnhancedGesture==g_clock.t;
    if(!changed&&!retrigger&&pasegaEnhancedBody&&!pasegaEnhancedBody->fRetracted){
        if(oid==8882)SetAsegaSpeed(pasegaEnhancedBody,float(s_enhancedWalkTrim)/100.f);
        if(enhancedHighPhase==1) {
            if(pasegaEnhancedBody->t>=enhancedHighTakeoff) SetAsegaTime(pasegaEnhancedBody,0,enhancedHighTakeoff,0.f);
        } else if(enhancedHighPhase==2) {
            const float elapsed=std::max(0.f,g_clock.t-tSt);
            const float flight=std::max(0.25f,enhancedHighDuration);
            const float approach=std::min(enhancedHighContact-enhancedHighApproach,flight*0.45f);
            const float main=flight-approach;
            float target=elapsed<main?enhancedHighTakeoff+(enhancedHighApproach-enhancedHighTakeoff)*elapsed/main:
                enhancedHighApproach+(enhancedHighContact-enhancedHighApproach)*std::clamp((elapsed-main)/std::max(0.01f,approach),0.f,1.f);
            target=std::min(target,enhancedHighContact-0.01f);
            SetAsegaSpeed(pasegaEnhancedBody,std::clamp((target-pasegaEnhancedBody->t)/std::max(0.001f,g_clock.dt),0.f,3.f));
        } else if(enhancedHighPhase==3) {
            if(pasegaEnhancedBody->t>=enhancedHighEnd-0.01f || !FGuardFloor(pguard)) {enhancedHighPhase=0;RetractAsegaPp(&pasegaEnhancedBody);oidEnhancedBody=-1;return;}
        }
        s_poseStatus=PoseResult(oid,pasegaEnhancedBody);
        return;
    }
    if(!changed&&!retrigger&&g_clock.t<tEnhancedBodyRetry)return;
    const bool soft=loop && pasegaEnhancedBody && oidEnhancedBody!=oid && stGun==-1;
    oidEnhancedBody=oid;tEnhancedBodyState=tSt;tEnhancedBodyRetry=g_clock.t+1.f;
    RetractAsegaPp(&pasegaEnhancedBody);
    ASEG* clip=PasegEnhancedOwned(p,oid);
    if(clip){
        ApplyAsegCur(clip,p,0.f,oid==8882?float(s_enhancedWalkTrim)/100.f:1.f,1|(loop?8:0x20)|ASEGAPL_ShotVisual|ASEGAPL_EnhancedBody,&pasegaEnhancedBody);
        if(pasegaEnhancedBody&&pasegaEnhancedBody->pctrlFirst&&pasegaEnhancedBody->svt>0.f){
            if(soft) SetAsegaSeekTime(pasegaEnhancedBody,g_clock.t+0.12f);
            if(enhancedHighPhase==1){
                const auto* pd=PasegdOf(clip);
                enhancedHighEnd=pd->tMax;
                enhancedHighTakeoff=std::min(0.25f,pd->tMax*0.18f);
                enhancedHighApproach=pd->tMax*0.73f;enhancedHighContact=pd->tMax*0.88f;
                float a=-1.f,b=-1.f,c=-1.f;
                for(const auto& events:pd->aaev) for(const auto& ev:events) if(ev.kind==11){if(ev.an[0]==0x22)a=ev.t;if(ev.an[0]==0x23)b=ev.t;if(ev.an[0]==0x24)c=ev.t;}
                if(a>=0.f&&a<=1.2f&&a+0.02f<b&&b+0.02f<c&&c<=pd->tMax){enhancedHighTakeoff=a;enhancedHighApproach=b;enhancedHighContact=c;}
            }
            s_poseStatus=PoseResult(oid,pasegaEnhancedBody);
            RecordPose(s_poseStatus);
            std::printf("enhanced pose: %s\n",s_poseStatus.c_str());
            return;
        }
        RetractAsegaPp(&pasegaEnhancedBody);
        s_poseLookupReason="no active controller";
    }
    s_poseStatus="ASEG "+std::to_string(oid)+": "+s_poseLookupReason+" / native";
    RecordPose(s_poseStatus);
    std::printf("enhanced pose: %s\n",s_poseStatus.c_str());
}

PADCTL* JOBCARM3::Ppad() const { return pguard ? PpadctlOfSo3(pguard->palo) : nullptr; }

// orig3: 0x15F7A8 (the base's Init; +0x30 / +0x38 / +0x40 / +0x70 -1; the guard's state 0x42 added: her player kind
// entries {0x42, n}; natively Sly 2's index 57, guard3.cpp)
void JOBCARM3::Init()
{
    AIJOB::Init();
    st = -1;
    stGun = -1;
    stAim = -1;
    if (pguard) AddGuardState(pguard, IstateGuard2FromIstate3(0x42));
}

// orig3: 0x15F7F0: the ground watcher off (0x259D10 on +0x4B0), the aim mode (0 free in the two-player games, else 1),
// the machine's first state (2 standing free, 0 standing aimed)
void JOBCARM3::Enter()
{
    AIJOB::Enter();
    GUARD* pg = pguard;
    if (!pg) return;
    // (her parts: the post-load 0x15F490's 0x1C8970(4, 0x344088): +0x17D4 the shot's ASEG, +0x17D8 / +0x17DC the charge,
    // +0x17E0..: natively bound here on first use)
    // (a copy made while the world runs (split screen's teams): the template's shot / charge clips, shared)
    if (!PloPartAt(pg->palo, 0x17D4) && !PloPartAt(pg->palo, 0x17DC))
    {
        SetBindPartsFromTemplate3(pg->palo->ploCloneOf != nullptr);
        BindLoPartsTable3(pg->palo, 4, 0x344088);
        SetBindPartsFromTemplate3(false);
    }
    if (FPrint())
        for (int i = 0; i < 4; ++i)
        {
            const uint32_t va = 0x344088 + 12u * uint32_t(i);
            LO* pp = PloPartAt(pg->palo, g_disc.U32Elf(va + 8));
            std::printf("carm3: part row grf 0x%X id %d +0x%X -> %d cid 0x%X\n", g_disc.U32Elf(va), int(g_disc.U32Elf(va + 4)),
                        g_disc.U32Elf(va + 8), pp ? pp->oid : -1, pp ? pp->Cid() : 0);
        }
    tFloorLast = g_clock.t;
    ++pg->watchA.cOff3;
    pg->watchA.fOn = 0;
    SetAim(FCarmEnhancedPlayer3(pg->palo) || (g_psw && g_psw->nScreenMode3 == 2) ? 0 : 1);
    SetState(stAim == 0 ? 2 : 0);
    if (FPrint())
        std::printf("carm3: %d enters (player %d, aim %d, parts shot %d charge %d / %d, forward %.2f %.2f %.2f)\n", pg->palo->oid,
                    IPlayerCarm3(pg->palo), stAim, PloPartAt(pg->palo, 0x17D4) ? PloPartAt(pg->palo, 0x17D4)->oid : -1,
                    PloPartAt(pg->palo, 0x17D8) ? PloPartAt(pg->palo, 0x17D8)->oid : -1,
                    PloPartAt(pg->palo, 0x17DC) ? PloPartAt(pg->palo, 0x17DC)->oid : -1, VecForward().x, VecForward().y, VecForward().z);
}

// orig3: 0x15F898: the machine, the gun and the aim reset, the watcher back on
void JOBCARM3::Exit()
{
    EndEnhancedPursuit(false);pursuitSpeed=600.f;
    ClearEnhancedPose();
    AIJOB::Exit();
    if(pguard&&FCarmEnhancedPlayer3(pguard->palo)) CancelPcCarmEnhancedContext(pguard->palo);
    SetState(-1);
    SetGun(-1);
    SetAim(-1);
    if (pguard && pguard->watchA.cOff3 > 0 && --pguard->watchA.cOff3 == 0) pguard->watchA.fOn = 1;   // (0x259D50)
    if (pguard) RemoveGuardState(pguard, IstateGuard2FromIstate3(0x42));   // (0x252FC0)
    fSteer = fHeading = false;
}

// orig3: 0x15FCA8: the aim toggle (0x15FCF8), the pad (0x1600F0), the gun (0x161380); (the power-ups 0x15FE68 and the
// pickups 0x161140: not ported)
void JOBCARM3::Update()
{
    AIJOB::Update();
    PADCTL* ppc = Ppad();
    if (pguard && FGuardFloor(pguard)) tFloorLast = g_clock.t;
    if(pguard && FCarmEnhancedPlayer3(pguard->palo)) {
        ALO* p=pguard->palo;
        LO* water=pguard->watchB.plo;
        const bool wet=water && FCidDerivedFrom(water->Cid(),S3CID(0x30)) && FAloContainsPoint(static_cast<ALO*>(water),PosLoWorld(p));
        if(!wet && FGuardFloor(pguard) && st>=0 && st<=4){posEnhancedSafe=PosLoWorld(p);radEnhancedSafe=St(pguard).radHeading;fEnhancedSafe=true;}
        if(wet && fEnhancedSafe){
            EndEnhancedPursuit(false);pursuitSpeed=600.f;CancelEnhancedGesture();
            CancelPcCarmEnhancedContext(p);SetGun(-1);SetState(stAim==1?0:2);
            const float h=radEnhancedSafe;
            const float mat[9]={std::cos(h),std::sin(h),0.f,-std::sin(h),std::cos(h),0.f,0.f,0.f,1.f};
            sly3::PlaceLo3(p,mat,posEnhancedSafe+glm::vec3(0.f,0.f,15.f));
            SetAloVelocityTo(p,glm::vec3(0.f));SetGuardHeading(pguard,h);tFloorLast=g_clock.t;
            return;
        }
    }
    // (the aim zone's forced state, applied once the camera's cut has passed: SetAim below)
    if (nZonePending != -1 && pguard && g_psw && !g_cm.fCut)
    {
        if (LO* pz = PloFindSwObjectByOid(g_psw, OID(pguard->palo->U32Field3(0, 0x17E8, 0xFFFFFFFFu)))) SetZoneForced(pz, nZonePending);
        nZonePending = -1;
    }
    // 0x15FCF8: Triangle switches the aim mode
    const bool enhancedInput=FCarmEnhancedPlayer3(pguard?pguard->palo:nullptr);
    if(enhancedInput){
        UpdateEnhancedPursuit();
        // Gestures are direct commands: latest press replaces the prior clip.
        // Consume once here, not in the visual update; contextual selection keeps its own inputs.
        if(ppc && st>=0 && st<=4 && !enhancedHighPhase && !FPcCarmContextSelecting(pguard->palo)) {
            const bool rt=GrfPadctlTakePressed(ppc,0x2,0.15f)!=0;
            const bool lt=GrfPadctlTakePressed(ppc,0x1,0.15f)!=0;
            const bool dpad=GrfPadctlTakePressed(ppc,0xF000,0.15f)!=0;
            if(rt) {
                if(pursuitTarget) EndEnhancedPursuit(true);
                else {
                    LO* other=OtherFreeRoamPlayer(pguard->palo);
                    if(s_enhancedPursuit && SeesPursuitPlayer(pguard,other,true)){
                        pursuitTarget=other;pursuitLost=pursuitFar=0.f;pursuitSearching=false;
                    }
                    if(s_enhancedAnimations&&stGun==-1) StartEnhancedGesture(s_animDetect[s_animChoice[2]]);
                }
            } else if(s_enhancedAnimations&&stGun==-1){
                if(lt)StartEnhancedGesture(s_animInspect[s_animChoice[1]]);
                else if(dpad)StartEnhancedGesture(8888);
            }
        }
    }
    const bool poseBusy=enhancedInput&&(enhancedHighPhase||st==11);
    if (ppc && GrfPadctlTakePressed(ppc, BTN3_Triangle, 0.0f)) {
        if(poseBusy) enhancedPendingAim=(enhancedPendingAim>=0?enhancedPendingAim:stAim)==1?0:1;
        else { if(enhancedInput)CancelEnhancedGesture(); SetAim(stAim == 1 ? 0 : 1); }
    }
    if(enhancedInput&&!poseBusy&&enhancedPendingAim>=0){
        const int aim=enhancedPendingAim;enhancedPendingAim=-1;SetAim(aim);
    }
    if (pguard) KeepCarmFlashlightOff3(pguard->palo);
    // Enhanced reserves L1/LB for its melee action. Keep the retail power-up
    // input unchanged for native missions and all other player-controlled Carmelitas.
    if (!FCarmEnhancedPlayer3(pguard?pguard->palo:nullptr)) UsePower();
    UpdatePad();
    if (!FCarmEnhancedPlayer3(pguard?pguard->palo:nullptr) ||
        (!FPcCarmContextSelecting(pguard->palo)&&!FPcCarmContextFlight(pguard->palo))) UpdateGun();
}

// orig3: 0x15FE68 (the held power-up, L1 pressed with power in the meter, in a state that allows it): 0x32 the super
// jump (state 8; from 0..4, 11, 15), 0x33 the charged shot (gun 4, the gun idle; from 0..11, 19), cost 0x22 each; 0x34
// (state 0x11: to the robber, 0x15FB28 / 0x15FBD8) and 0x35 (a hit on the other player, 0x240CB0) cost 100 (from 0..4).
// At 0 the power-up is gone (0x161C60(-1)).
void JOBCARM3::UsePower()
{
    if (!pguard) return;
    auto it = s_mppower.find(pguard->palo);
    if (it == s_mppower.end() || it->second.kind == -1 || it->second.meter <= 0) return;
    CARMPOWER& pw = it->second;
    // (the target box's update while the charged shot is held, before the button: 0x162148; its draw 0x162370)
    if (pw.kind == 0x33)
    {
        CARMBOX& b = s_mpbox[pguard->palo];
        UpdateBox(pguard->palo, b);
        PlaceBox(pguard->palo, b);
    }
    PADCTL* ppc = Ppad();
    if (!ppc || !GrfPadctlPressedWithin(ppc, BTN3_L1, 0.0f)) return;
    bool fOk = false;
    switch (pw.kind)
    {
    case 0x32: fOk = (st >= 0 && st <= 4) || st == 11 || st == 15; break;
    case 0x33: fOk = stGun == -1 && ((st >= 0 && st <= 11) || st == 19); break;
    case 0x34: case 0x35: fOk = st >= 0 && st < 5; break;
    default: break;
    }
    if (!fOk) return;
    // 0x35 (the hit, orig3 0x15FE68's last case): a contact from her to the robber (the global player D_00370AC0: in the
    // two-player game Sly; PC teams: the nearest robber), not while he is hurt (his vt slot 81), made by 0x240CB0 with
    // the contact bytes 0x800000 and the amount 0x172268(0) = 0: no health lost, his hit reaction (the loot drops)
    LO* ploHit = nullptr;
    if (pw.kind == 0x35)
    {
        float dBest = 1e30f;
        for (int i = 0; i < split3::CView(); i += 2)
            if (LO* plo = split3::PloPlayer(g_psw, i); plo && FCidDerivedFrom(plo->Cid(), S3CID(0x34)))
            {
                const float d = glm::length(PosLoWorld(plo) - PosLoWorld(pguard->palo));
                if (d < dBest) dBest = d, ploHit = plo;
            }
        if (!ploHit && g_psw) ploHit = PloPoCurrent(g_psw);
        static const auto s_pfnStatus = reinterpret_cast<int (*)(LO*)>(PvNativeFn(0x140F70));   // (vt slot 81)
        if (!ploHit || (s_pfnStatus && s_pfnStatus(ploHit) != 0)) return;
    }
    GrfPadctlTakePressed(ppc, BTN3_L1, 0.0f);
    if (pw.kind == 0x32) SetState(8);
    else if (pw.kind == 0x33) SetGun(4);
    else if (pw.kind == 0x34) SetState(17);
    else
    {
        CTMSG ctm;
        ctm.ploSender = pguard->palo;
        ctm.ploReceiver = ploHit;
        ctm.grfFilter = 0x800000;
        ctm.nState = 0;
        ctm.pos = PosLoWorld(ploHit);
        PaloAcceptContact(&ctm);   // (0x240A28's offer)
    }
    pw.meter = std::max(0, pw.meter - (pw.kind == 0x34 || pw.kind == 0x35 ? 0x64 : 0x22));
    if (FPrint()) std::printf("carm3: %d power-up 0x%X used, meter %d\n", pguard->palo->oid, pw.kind, pw.meter);
    if (pw.meter <= 0)
    {
        SetCarmPowerKind3(pguard->palo, pw.kind, -1);   // (0x161C60(-1))
        pw.kind = -1;
    }
}

// orig3: 0x15FB28: the place of the power-up 0x34: with the robber (D_00370AC0) in the world (bit 56) a place of his safe
// ground (+0xA20, 0x1C0B70 with the flags 5: a floor he stood on, not on top of him, taken off his list; 0x1C03A0); none
// (or no robber in the world): her own place (0x1C9428: her position in the world). PC teams: the nearest robber.
glm::vec3 JOBCARM3::PosThrowTarget()
{
    ALO* palo = pguard->palo;
    XF* pxf = PxfPos(palo);
    const glm::vec3 posHer = pxf ? glm::vec3(pxf->matWorld[3]) : PosAloCenter(palo);
    if (LO* ploRobber = PloRobberNearest(palo))
        if (ACTOR* pa = PactorFromLo(ploRobber))
        {
            glm::vec3 pos;
            if (FTakeSafePlaceAway3(pa, &pos)) return pos;
            return PosLoWorld(ploRobber);   // (0x15FB28: the robber's vt slot 36 place when his list gives none)
        }
    return posHer;
}

// orig3: 0x15FBD8 (her clip's event 0x62 in state 0x11): she is put at the place (vt slot 34 with the place less her
// base +0x260), facing the robber (0x11C8C0 by the heading 0x1205C8 to him), her view's camera cut (0x166548)
void JOBCARM3::ArriveThrow()
{
    ALO* palo = pguard->palo;
    const glm::vec3 pos = posThrow - glm::vec3(St(pguard).vecBase);
    float h = St(pguard).radHeading;
    if (LO* ploRobber = PloRobberNearest(palo))
    {
        const glm::vec3 d = PosLoWorld(ploRobber) - posThrow;
        if (d.x != 0.0f || d.y != 0.0f) h = std::atan2(d.y, d.x);
    }
    const float mat[9] = {std::cos(h), std::sin(h), 0.0f, -std::sin(h), std::cos(h), 0.0f, 0.0f, 0.0f, 1.0f};
    sly3::PlaceLo3(palo, mat, pos);
    SetAloVelocityTo(palo, glm::vec3(0.0f));
    SetGuardHeading(pguard, h);
    radHeading = h;
    tFloorLast = g_clock.t;
    if (const int iview = IPlayerCarm3(palo); iview >= 0) CutCm(const_cast<CM*>(&split3::CmView(iview)));
    if (FPrint()) std::printf("carm3: %d arrives at %.0f %.0f %.0f facing %.2f\n", palo->oid, pos.x, pos.y, pos.z, h);
}

// the robber the power-ups aim at: the original's global player D_00370AC0 (Sly, player 1's character); PC teams: the
// nearest robber in the world
LO* PloRobberNearest(const LO* ploHer)
{
    if (!g_psw || !ploHer) return nullptr;
    LO* pbest = nullptr;
    float dBest = 1e30f;
    for (int i = 0; i < split3::CView(); i += 2)
        if (LO* plo = split3::PloPlayer(g_psw, i); plo && plo != ploHer && plo->fInWorld && (FGuestPlayer3(plo)||FCidDerivedFrom(plo->Cid(), S3CID(0x34))))
            if (const float d = glm::length(PosLoWorld(plo) - PosLoWorld(ploHer)); d < dBest) dBest = d, pbest = plo;
    if (!pbest)
        if (LO* plo = PloPoCurrent(g_psw); plo && plo != ploHer && plo->fInWorld) pbest = plo;
    return pbest;
}

// orig3: 0x2BC1C8 / 0x2BC238 (a shuffled set: the next one, the set shuffled again (0x2BC2xx's ShuffleArray: each place
// swapped with a random one, then the first not the last one handed out) when all were handed out)
int NNextShuffled3(std::vector<int>& a, int& cursor)
{
    auto shuffle = [&]() {
        const int c = int(a.size());
        if (c < 3) return;
        const int last = c - 1;
        const int prev = a[size_t(last)];
        for (int i = 0; i < c; ++i) std::swap(a[size_t(i)], a[size_t(NRandInRange(0, last))]);
        if (a[0] == prev) std::swap(a[0], a[size_t(NRandInRange(1, last))]);
    };
    if (a.empty()) return -1;
    if (cursor < 0) { shuffle(); cursor = 0; }   // (the set's first shuffle, 0x2BC0A8)
    if (cursor >= int(a.size())) { shuffle(); cursor = 0; }
    return a[size_t(cursor++)];
}

namespace
{
// +0x18AC: her shuffled power-ups (0x15F3D8: {50, 51, 52, 53})
struct CARMBAG { std::vector<int> a{0x32, 0x33, 0x34, 0x35}; int cursor = -1; };
std::unordered_map<const LO*, CARMBAG> s_mpbag;
}  // namespace

// orig3: 0x161BE0 (Carmelita's vt slot 90: a power-up taken, the pickup's option 947, 0x10A4A0): in her player kind (her
// guard state 0x42: a pad drives her) the next of her shuffled four, her meter full (0x1F4438(+0x178, 100)), the kind
// set (0x161C60). Returns the kind (-1: not a player).
int GiveCarmPowerup3(LO* plo)
{
    if (!plo || IPlayerCarm3(plo) < 0) return -1;
    CARMBAG& b = s_mpbag[plo];
    const int kind = NNextShuffled3(b.a, b.cursor);
    SetCarmPower3(plo, kind, 100);
    if (FPrint()) std::printf("carm3: %d (player %d) takes the power-up 0x%X\n", plo->oid, IPlayerCarm3(plo) + 1, kind);
    return kind;
}

void SetCarmPower3(LO* plo, int kind, int meter)
{
    if (!plo) return;
    const int kindOld = s_mppower.count(plo) ? s_mppower[plo].kind : -1;
    s_mppower[plo] = CARMPOWER{kind, std::clamp(meter, 0, 100)};
    SetCarmPowerKind3(plo, kindOld, kind);
}

// orig3: 0x161C60: the power-up's kind changed: leaving the charged shot (0x33) puts the target box away (-1); taking it
// aims the box at the robber (D_00370AC0) in its state 0
void SetCarmPowerKind3(LO* plo, int kindOld, int kind)
{
    if (kindOld == kind) return;
    CARMBOX& b = s_mpbox[plo];
    if (kindOld == 0x33) SetBoxState(plo, b, -1);
    if (kind == 0x33)
    {
        b.ptarget = PloRobberNearest(plo);
        SetBoxState(plo, b, 0);
    }
}

int KindCarmPower3(const LO* plo)
{
    const auto it = s_mppower.find(plo);
    return it != s_mppower.end() && it->second.meter > 0 ? it->second.kind : -1;
}

// the child's done test (orig3 0x238AD0: natively the reaction's per job)
static bool FChildDoneCarm(const AIJOB* pc)
{
    if (!pc) return true;
    if (auto* p = dynamic_cast<const JOBMOVE*>(pc)) return p->st == 1;
    return false;
}

// PAL 0x250958. A press just above a landing surface is left for the
// grounded input buffer. A drop into empty space still allows a second jump.
static bool FCarmFloorSoon(GUARD* pg)
{
    const SOST* ps = Psost(pg->palo);
    if (!ps) return false;
    constexpr float dt = 0.075f;
    const float h = (St(pg).vecBase.z + dt * VelAloPos(pg->palo).z) + 0.5f * dt * dt * ps->dvGravity.z;
    glm::vec3 pos = PosLoWorld(pg->palo);
    return h <= 0.0f && FDropOnGround(&pos, 0.0f, h, false);
}

static bool FCarmJumpState(int st) { return (st >= 5 && st <= 10) || st == 19; }

// orig3: 0x1612D0: her position (vt slot 36's) inside one of the world's sight-blocking shapes (the list SW +0x470C:
// class 0x14, Sly 2's 0x17, added by its slot 25 0x27F490: e.g. the Smoke Bomb's cloud; 0x27F258 the point test)
bool JOBCARM3::FInShape17() const
{
    if (!pguard || !g_psw) return false;
    ALO* palo = pguard->palo;
    XF* pxf = PxfPos(palo);
    const glm::vec3 pos = pxf ? glm::vec3(pxf->matWorld[3]) : PosAloCenter(palo);
    for (LO* plo : g_psw->mpcidaplo[S3CID(0x17)])
        if (plo && plo->Cid() == S3CID(0x17) && plo->fInWorld && FPointInShape(plo, pos)) return true;
    return false;
}

// orig3: 0x1600F0
void JOBCARM3::UpdatePad()
{
    PADCTL* ppc = Ppad();
    if (!ppc) return;
    GUARD* pg = pguard;
    // L3 plays the sound and reveals the job markers (orig3 0x160138 and 0x160158).
    if (GrfPadctlTakePressed(ppc, BTN3_L3, 0.15f))
    {
        PsndStartSound(0x2A);
        RevealWorldMarkers();
    }
    float z = UStick(ppc);
    const bool enhanced=FCarmEnhancedPlayer3(pg->palo);
    const uint32_t kickButton=enhanced?BTN3_L1:BTN3_Square;
    const bool enhancedRun=enhanced&&(ppc->grfbtn&BTN3_R1)!=0;
    const float enhancedGait=enhancedRun?pursuitSpeed:300.f;
    if(enhanced)
    {
        ALO* p=pg->palo;
        const bool circleHeld=(ppc->grfbtn&BTN3_Circle)!=0;
        const bool circleEdge=circleHeld&&!fEnhancedCircleHeld;
        fEnhancedCircleHeld=circleHeld;
        const bool ground=(st>=0&&st<=4)||st==18||((st==11||st==12||st==13||st==20)&&FGuardFloor(pg));
        if(enhancedHighPhase==1){
            if(!ground||!FGuardFloor(pg)){enhancedHighPhase=0;CancelPcCarmEnhancedContext(p);}
            else if((pasegaEnhancedBody&&pasegaEnhancedBody->t>=enhancedHighTakeoff)||g_clock.t-tSt>1.3f){
                const bool targeted=FPcCarmEnhancedContextArmed(p);
                SetState(19);
                if(targeted&&!PcCarmEnhancedContextLaunch(p)){enhancedHighPhase=0;SetState(2);SetAloVelocityTo(p,glm::vec3(0.f));return;}
                if(!targeted){if(const SOST* ps=Psost(p);ps&&ps->dvGravity.z<0.f){auto v=VelAloPos(p);v.z=std::sqrt(-2.f*ps->dvGravity.z*580.f);SetAloVelocityTo(p,v);}}
                enhancedHighPhase=2;enhancedHighDuration=TcarmEnhancedFlight3(p);
                if(enhancedHighDuration<=0.f){const SOST* ps=Psost(p);enhancedHighDuration=ps&&ps->dvGravity.z<0.f?2.f*VelAloPos(p).z/-ps->dvGravity.z:1.f;}
                if(pasegaEnhancedBody)SetAsegaTime(pasegaEnhancedBody,0,enhancedHighTakeoff,1.f);
                fSteer=false;fHeading=false;return;
            }else{fSteer=true;vecVel=glm::vec3(0.f);fHeading=false;return;}
        }
        if(enhancedHighPhase==3){if(!ground||!FGuardFloor(pg)||z>0.2f)enhancedHighPhase=0;else {fSteer=true;vecVel=glm::vec3(0.f);fHeading=false;return;}}
        if(FPcCarmContextFlight(p))
        {
            if(st!=19 || (g_clock.t-tSt>0.35f&&FGuardFloor(pg)&&VelAloPos(p).z<=0.f))
            {
                CancelPcCarmEnhancedContext(p);
                if(st==19&&FGuardFloor(pg))SetState(stAim==1?0:2);
            }
            else {fSteer=false;fHeading=false;return;}
        }
        if(FPcCarmContextSelecting(p) && !ground) CancelPcCarmEnhancedContext(p);
        if(ground && !FPcCarmContextSelecting(p) && (GrfPadctlTakePressed(ppc,BTN3_Circle,0.15f) || (split3::FFreeRoam() && circleEdge)))
        {
            if(PcCarmContextBegin(p))
            {
                enhancedPendingAim=-1;SetGun(-1);SetAim(0);SetState(2); // preserve gesture during selection
                if(split3::FFreeRoam()) std::printf("enhanced carm: split Circle selection started\n");
            }
        }
        if(FPcCarmContextSelecting(p))
        {
            const bool cancel=GrfPadctlTakePressed(ppc,BTN3_Cross,0.f)!=0;
            const int result=NPcCarmContextPoll(p,(ppc->grfbtn&BTN3_Circle)!=0,cancel,z,RadStick(ppc));
            if(result==2)
            {
                CancelEnhancedGesture();enhancedPendingAim=-1;SetGun(-1);
                if(s_enhancedAnimations){SetState(18);enhancedHighPhase=1;enhancedHighTakeoff=0.25f;fSteer=true;vecVel=glm::vec3(0.f);fHeading=false;return;}
                const bool targeted=FPcCarmEnhancedContextArmed(p);
                SetState(19);
                // The old Circle+Cross jump uses the native high-jump state; the contextual
                // path substitutes only the validated initial velocity, not its animation.
                if(targeted && !PcCarmEnhancedContextLaunch(p))
                {
                    SetState(stAim==1?0:2);
                    SetAloVelocityTo(p,glm::vec3(0.f));
                }
                else if(!targeted)
                {
                    if(const SOST* ps=Psost(p);ps && ps->dvGravity.z<0.f)
                    {
                        glm::vec3 v=VelAloPos(p);
                        v.z=std::sqrt(-2.f*ps->dvGravity.z*580.f);
                        SetAloVelocityTo(p,v);
                    }
                }
                fSteer=false;fHeading=false;return;
            }
            fSteer=true;vecVel=glm::vec3(0.f);fHeading=false;
            return;
        }
    }
    // A small stick movement rotates the character in a gesture; a larger
    // movement cancels it. This comes AFTER the contextual jump selection.
    const bool turnOnly=enhanced&&oidEnhancedGesture>=0&&(st==0||st==2)&&z>0.f&&z<=0.2f;
    if(turnOnly)z=0.f;
    if(enhanced&&z>0.2f)CancelEnhancedGesture();
    int old;
    int guard = 0;
    do
    {
        old = st;
        switch (old)
        {
        case 0: case 1: case 2: case 3: case 4:
            // PAL 0x250A30: an unsupported step becomes a fall after 0.1 s.
            if (g_clock.t - tFloorLast > 0.1f) { SetState(10); break; }
            if (FInShape17()) { SetState(16); break; }
            if (GrfPadctlTakePressed(ppc, BTN3_Cross, 0.15f)) { SetState(5); break; }
            if (GrfPadctlTakePressed(ppc, kickButton, 0.15f)) { SetState(11); break; }
            if (!enhanced && GrfPadctlTakePressed(ppc, BTN3_Circle, 0.15f)) { SetState(18); break; }
            if (z > 0.0f)
            {
                if (stAim == 1) SetState(1);
                else SetState((enhanced ? enhancedRun : z > 0.7f) ? 4 : 3);
            }
            else SetState(stAim == 1 ? 0 : 2);
            break;
        case 5: case 6: case 7: case 8: case 9: case 10: case 19:
            // PAL 0x132AA0: ignore the lingering launch contact for 150 ms
            // on a normal jump. The double jump and fall can land at once.
            if ((old == 7 || old == 10 || g_clock.t - tSt > 0.15f) && FGuardFloor(pg)) { SetState(stAim == 1 ? 0 : 2); break; }
            if (old != 7 && GrfPadctlPressedWithin(ppc, BTN3_Cross, 0.0f) && !FCarmFloorSoon(pg) &&
                GrfPadctlTakePressed(ppc, BTN3_Cross, 0.0f)) { SetState(7); break; }
            if (GrfPadctlTakePressed(ppc, kickButton, 0.15f)) { SetState(11); break; }
            break;
        case 11:
            if (g_clock.t - tFloorLast <= 0.1f && GrfPadctlTakePressed(ppc, BTN3_Cross, 0.15f)) { SetState(5); break; }
            if (FChildDoneCarm(pchild) || g_clock.t - tSt > 2.0f) SetState(stAim == 1 ? 0 : 2);
            break;
        case 12: case 13: case 17:
            if (FChildDoneCarm(pchild) || g_clock.t - tSt > 3.0f) SetState(stAim == 1 ? 0 : 2);
            break;
        case 14: break;   // (knocked out: the clip's event 0x32B ends it, Message)
        case 15: SetState(0); break;
        case 16:
            // (0x1612D0: inside a sight-blocking shape, e.g. Sly's Smoke Bomb cloud: its move 0x1D until she is out)
            if (!FInShape17()) { SetState(0); break; }
            if (g_clock.t - tFloorLast > 0.1f) SetState(10);
            break;
        case 18:
            if (g_clock.t - tFloorLast > 0.1f) { SetState(10); break; }
            if (FInShape17()) { SetState(16); break; }
            if (fCircleUp && GrfPadctlTakePressed(ppc, BTN3_Cross, 0.15f)) { SetState(19); break; }
            if (fCircleUp && g_clock.t - tSt > 1.0f) SetState(stAim == 1 ? 0 : 2);
            break;
        case 20:
            if (0.5f < g_clock.t - tSt) SetState(0);
            break;
        default: break;
        }
    } while (st != old && ++guard < 8);
    // the feet and the heading (applied after the move's steering: SteerCarm3)
    fSteer = fHeading = false;
    const glm::vec3 fwd = VecForward();
    const CM& cm = CmCarm(pg->palo);
    auto faceView = [&] {
        fHeading = true;
        radHeading = std::atan2(cm.mat[0].y, cm.mat[0].x);
    };
    switch (st)
    {
    case 3:
        fHeading = true;
        radHeading = RadStick(ppc);
        fSteer = true;
        vecVel = fwd * (-300.0f * CarmRunSpeedScale(pguard->palo));   // (copsmap3.h: the sprint power-up)
        break;
    case 4:
        fHeading = true;
        radHeading = RadStick(ppc);
        fSteer = true;
        vecVel = fwd * (-(enhanced?enhancedGait:SRun(pguard->palo)*CarmRunSpeedScale(pguard->palo)));
        break;
    case 1:
    case 11:
    {
        // PAL 0x160680 / 0x160794. Aimed movement faces the camera's forward
        // vector even when strafing. The feet move in the stick's direction.
        if (st == 11 && stAim == 0)
        {
            fHeading = z > 0.0f;
            radHeading = RadStick(ppc);
            fSteer = true;
            vecVel = fwd * (-z * (enhanced?enhancedGait:800.f));
            break;
        }
        faceView();
        const float g = RadStick(ppc);
        const float d = std::remainder(g - radHeading, 2.0f * float(M_PI));
        const float c = std::cos(d), s = std::sin(d);
        const float speed = st == 11 ? z * (enhanced?enhancedGait:800.f) :
            (enhanced?enhancedGait:SRun(pg->palo)*CarmRunSpeedScale(pg->palo)) *
            (0.8f + 0.2f * std::max(c, 0.0f));
        const glm::vec3 v(fwd.x * c - fwd.y * s, fwd.x * s + fwd.y * c, fwd.z);
        fSteer = true;
        vecVel = v * -speed;
        // PAL 0x1608B0 feeds the same local direction to her gait player.
        auto* move = dynamic_cast<JOBMOVE*>(pchild);
        if (st == 1 && move && move->pkinde && move->pkinde->k == 3 && move->pkinde->pvState)
            SelectK3(static_cast<K3PLAY*>(move->pkinde->pvState), -vecVel);
        break;
    }
    case 18:
        if (!fCircleUp && !(ppc->grfbtn & BTN3_Circle)) fCircleUp = 1;
        break;
    case 5: case 6: case 7: case 8: case 9: case 10: case 19:
    {
        const glm::vec3 v = VelAloPos(pg->palo);
        if (std::hypot(v.x, v.y) > 200.0f)
        {
            fHeading = true;
            radHeading = std::atan2(v.y, v.x);
        }
        [[fallthrough]];
    }
    case 0: case 12:
        // PAL 0x160628 overrides the jump job's heading in the follow
        // policy (camera +0x300, policy +8 == 2). Scripted views keep theirs.
        if (stAim == 1 && cm.ccpr > 0 && dynamic_cast<const CPFOLLOW*>(cm.acpr[0].pcplcy)) faceView();
        if (FCarmJumpState(st)) SteerJump(ppc);
        break;
    default: break;
    }
    if(turnOnly&&(st==0||st==2)){
        fHeading=true;radHeading=RadStick(ppc);
        fSteer=true;vecVel=glm::vec3(0.f);
    }
}

// PAL 0x133388, 0x132438, 0x133568. The jump job steers the horizontal
// velocity independently of the direction the character is facing.
void JOBCARM3::SteerJump(const PADCTL* ppc)
{
    const float u = UStick(ppc);
    if (stJumpStick == 0)
    {
        if (u > 0.9f) { stJumpStick = 1; tJumpStick = g_clock.t; }
        else if (g_clock.t - tJumpStick > 0.07f) fBrakeJump = true;
    }
    else if (stJumpStick == 1 && u < 0.9f)
    {
        if (g_clock.t - tJumpStick < 0.3f) fBrakeJump = true;
        stJumpStick = 2;
    }
    const float rad = RadStick(ppc);
    glm::vec3 target = glm::vec3(std::cos(rad), std::sin(rad), 0.0f) * (sJumpSpeed * u);
    const float facing = fHeading ? radHeading : St(pguard).radHeading;
    fSteer = true;
    vecVel = -glm::vec3(std::cos(rad - facing), std::sin(rad - facing), 0.0f) * (sJumpSpeed * u);

    ALO* palo = pguard->palo;
    const glm::vec3 v = VelAloPos(palo);
    const float speed = std::hypot(v.x, v.y);
    const glm::vec3 dir = speed > 0.0001f ? glm::vec3(v.x, v.y, 0.0f) / speed : glm::vec3(1, 0, 0);
    const float forward = glm::dot(target, dir);
    if (!fBrakeJump && st != 9 && forward < speed && forward > -0.25f * speed)
        target = cmm::LimitVectorLength(target + dir * (speed - forward), sJumpSpeed);
    vecJumpTarget = target;
}

// PAL 0x257BB0 (USA 0x257548) runs the STEP motion followed by the
// active job's acceleration. The solver clears acceleration before this
// slot, so a force applied directly in UpdatePad would be discarded.
static void UpdateGuardMotion3(ALO* palo)
{
    UpdateStepPhysMotion(palo);
    if (s_mpiplayer.empty() || IPlayerCarm3(palo) < 0 || g_clock.dt <= 0.0f) return;
    GUARD* pg = PguardFromLo(palo);
    auto* job = pg ? static_cast<JOBCARM3*>(PjobFind(pg, CID_JOBCARM3)) : nullptr;
    if (!job || !FCarmJumpState(job->st)) return;
    if(FCarmEnhancedPlayer3(palo)&&PcCarmContextMotion(palo))return;
    const glm::vec3 v = VelAloPos(palo);
    const float speed = std::hypot(v.x, v.y);
    const glm::vec3 dir = speed > 0.0001f ? glm::vec3(v.x, v.y, 0.0f) / speed : glm::vec3(1, 0, 0);
    const glm::vec3& target = job->vecJumpTarget;
    const float along = glm::dot(target, dir);
    const bool starting = g_clock.t - job->tSt < 0.15f;
    const float gain = starting ? 1.0f / g_clock.dt : 2.5f;
    const float brake = !starting && along < speed ? 3.5f : gain;
    glm::vec3 accel = dir * (brake * (along - speed)) + (target - dir * along) * gain;
    if (v.z < -750.0f) accel.z = -2.0f * (v.z + 750.0f);
    AccelAloPos(palo, accel);
}
NATIVEFN3(0x257548, UpdateGuardMotion3);

// orig3: 0x160960: the old state left, the child job ended, the new one's move (JOBMOVE 0xC9 by state index)
void JOBCARM3::SetState(int n)
{
    if (st == n && n != 13) return;
    if(pguard&&FCarmEnhancedPlayer3(pguard->palo)){
        if(n<0||n==14){EndEnhancedPursuit(false);pursuitSpeed=600.f;}
        if(n<0||n>=5||n==1||n==3||n==4)CancelEnhancedGesture();
    }
    if(pguard && FCarmEnhancedPlayer3(pguard->palo) &&
       ((FPcCarmContextFlight(pguard->palo) && n!=19) || (n>=5 && n!=18 && n!=19) || n<0))
        CancelPcCarmEnhancedContext(pguard->palo);
    if(enhancedHighPhase==2 && st==19 && (n==0||n==2) && pguard && FGuardFloor(pguard)){
        enhancedHighPhase=3;
        if(pasegaEnhancedBody)SetAsegaTime(pasegaEnhancedBody,0,enhancedHighContact,1.f);
        else enhancedHighPhase=0;
    }else if(enhancedHighPhase && n!=18 && n!=19 && enhancedHighPhase!=3)enhancedHighPhase=0;
    if (st == 18) fCircleUp = 0;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    if (!pguard) return;
    auto move = [&](int nAnim3) {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
        o->nAnim = IstateGuard2FromIstate3(nAnim3);   // (the AI code's numbers: guard3.cpp)
        o->Enter();
    };
    // PAL 0x160C68..0x160DA8. The override at +0x7C / +0x80 specifies
    // height and horizontal distance. Job 0xCB supplies the velocity and
    // gravity while the kind-2 player supplies the clip and contact state.
    auto jump = [&](int nAnim3, float height, float distance, float gravity = -2275.0f) {
        ALO* palo = pguard->palo;
        glm::vec3 v = VelAloPos(palo);
        const float dz = PosGuardProbe(pguard).z - St(pguard).posFloor.z;
        if (n == 7)
        {
            v.z = VzDoubleJump(v.z, gravity);   // PAL 0x1331C4
            sJumpSpeed = 515.0f;
        }
        else if (height > 0.0f)
        {
            v.z = std::max(v.z, std::sqrt(std::max(0.0f, 2.0f * gravity * (dz - height))));
            sJumpSpeed = distance / std::sqrt(-8.0f * height / gravity);   // PAL 0x133080
        }
        else sJumpSpeed = 800.0f;   // fall (mode 6) keeps job 0xCB's default at PAL 0x131DF0
        stJumpStick = 0;
        tJumpStick = g_clock.t;
        fBrakeJump = false;
        // (debug: SLY3_CARMSTANDJUMP=1 the round-3 stand's move in the air)
        static const bool s_fStand = std::getenv("SLY3_CARMSTANDJUMP") != nullptr;
        if (s_fStand) { move(1); SetAloVelocityTo(palo, v); return; }
        auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
        o->nAnim = IstateGuard2FromIstate3(nAnim3);
        o->Enter();
        if (o->pkinde && o->pkinde->k == 2 && o->pkinde->pvState)
        {
            K2PLAY* pk = static_cast<K2PLAY*>(o->pkinde->pvState);
            pk->fBallistic = 0;
            if (pk->st == 0 && pk->ptuning)
            {
                if (pk->pasega) SetAsegaTime(pk->pasega, 0, pk->ptuning->t22, 1.0f);
                if (XF* pxf = PxfPos(palo)) SetK2Target(pk, glm::vec3(pxf->matWorld[3]));
                SetK2State(pk, 1);
            }
            // PAL 0x1330AC. Keep the flight until a floor contact. Leaving
            // this child restores the original gravity through StopK2.
            pk->tArrive = pk->tEnd = FLT_MAX;
            if (height > 0.0f) SetAloGravity(palo, glm::vec3(0.0f, 0.0f, gravity));
        }
        SetAloVelocityTo(palo, v);
        if (FPrint()) std::printf("carm3: air move 0x%X -> %d kind %d st %d speed %.2f vz %.2f dz %.2f\n", nAnim3, o->nAnim,
                                 o->pkinde ? o->pkinde->k : -9, o->st, sJumpSpeed, v.z, dz);
    };
    switch (n)
    {
    case 2: move(1); break;
    case 0: move(2); break;
    case 20: SetGun(-1); move(2); break;
    case 1: move(13); break;
    case 3: move(14); break;
    case 4: move(15); break;
    case 11: SetGun(-1); move(3); break;
    case 18: SetGun(-1); move(0x19); break;
    case 5: case 6: jump(0x15, 215.0f, 450.0f); break;
    case 7: jump(0x17, 315.0f, 450.0f); break;
    case 8: jump(0x18, 1200.0f, 2000.0f, -2275.0f * 0.75f); break;
    case 19: jump(0x1A, 900.0f, 1200.0f); break;
    case 9: case 10: jump(0x16, 0.0f, 0.0f); break;   // fall without a launch
    case 12: case 13: SetGun(-1); move(7); break;
    case 14:
        SetGun(-1);
        move(0x1E);
        // The global knock-out notification can start a scripted restart.
        // In free roam wait for the local death clip's 0x32B (or health watchdog).
        if (!(split3::FFreeRoam() &&
              (split3::PloPlayer(g_psw,0)==pguard->palo || split3::PloPlayer(g_psw,1)==pguard->palo)))
            Broadcast3(0x10, pguard->palo);   // native knock-out notification
        break;
    case 15: SetGun(-1); move(0x1B); break;
    case 16: SetGun(-1); move(0x1D); break;
    case 17:
    {
        // (the power-up 0x34) her move 0x1C; the place she goes to (0x15FB28), the effect +0x18B4 (option 1415, a PE)
        // put there out of its parent with no turn (0x1C7A00 / vt slots 34 / 35) and started (0x1FE728(pe, 1))
        SetGun(-1);
        move(0x1C);
        posThrow = PosThrowTarget();
        LO* ppe = g_psw ? PloFindSwObjectByOid(g_psw, OID(pguard->palo->U32Field3(0, 0x18B4, 0xFFFFFFFFu))) : nullptr;
        if (ppe && FCidDerivedFrom(ppe->Cid(), S3CID(0x30)))
        {
            ALO* pape = static_cast<ALO*>(ppe);
            if (pape->paloParent) SetAloParent(pape, nullptr, nullptr, 0);
            const float mat[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            sly3::PlaceLo3(ppe, mat, posThrow);
            TriggerPe(ppe);
        }
        if (FPrint()) std::printf("carm3: %d power-up 0x34 to %.0f %.0f %.0f (effect %d)\n", pguard->palo->oid, posThrow.x, posThrow.y, posThrow.z, ppe ? ppe->oid : -1);
        break;
    }
    default: break;
    }
    if (FPrint()) std::printf("carm3: %d state %d (t %.2f)\n", pguard->palo->oid, n, g_clock.t);
}

// orig3: 0x15FD58: the aim mode; 1: the aim's HUD (+0x17E4, a screen object) placed in her player's camera's rectangle
// (0x262770), shown (vt slot 56) on its part 0x3BE (0x262B60, the handle +0x70), hidden (slot 54) when it ends; the aim's
// camera zone +0x17E8 (option 1416, Sly 3 EOPID 1544) forced on for her player's camera (0x273E48: the camera's list of
// forced zones), off when the aim ends (0x273ED0). Natively the zone's forced state (SetZoneForced) once the camera's cut
// has passed: Sly 3's list is read by the camera after the cut, so the aim camera starts from the view it takes over
// (the reference, --warp 3:2163, vblanks 1900..4200: the aim camera's pan 0.7656 / tilt -0.164 / distance 380, kept
// through her deaths; natively the forced zone at the load's cut took the zone's mid tilt 0.53 and her facing: a high
// camera looking down). One player only (the two-player views keep their own cameras; the aim is off there).
void JOBCARM3::SetAim(int n)
{
    if (stAim == n) return;
    LO* phud = pguard && g_psw ? PloFindSwObjectByOid(g_psw, OID(pguard->palo->U32Field3(0, 0x17E4, 0xFFFFFFFFu))) : nullptr;
    if (phud && !FCidDerivedFrom(phud->Cid(), S3CID(0x7E))) phud = nullptr;   // (a SCREENOBJ: Sly 3 0x9E)
    // (debug: SLY3_CARMNOAIMZONE=1 the zone left alone, as before round 22)
    const bool fZone = pguard && g_psw && g_psw->nScreenMode3 != 2 && !std::getenv("SLY3_CARMNOAIMZONE") &&
                       PloFindSwObjectByOid(g_psw, OID(pguard->palo->U32Field3(0, 0x17E8, 0xFFFFFFFFu)));
    if (FPrint()) std::printf("carm3: aim %d -> %d zone %d\n", stAim, n, fZone ? 1 : 0);
    if (stAim == 1 && fZone) nZonePending = 0;
    if (n == -1 && nZonePending != -1)
    {
        // (the job's exit: no update follows; at once)
        if (fZone) SetZoneForced(PloFindSwObjectByOid(g_psw, OID(pguard->palo->U32Field3(0, 0x17E8, 0xFFFFFFFFu))), 0);
        nZonePending = -1;
    }
    if (stAim == 1 && phud)
    {
        HideScreenObj(phud);
        idAimPart = -1;
    }
    stAim = n;
    if (n == 1 && fZone) nZonePending = 1;
    tAim = g_clock.t;
    if (n == 1 && phud && !FCarmEnhancedPlayer3(pguard?pguard->palo:nullptr))
    {
        // (the camera's rectangle: the original's two-player views are player 1's top half and player 2's bottom half;
        // one player: the whole screen)
        const int iplayer = pguard ? IPlayerCarm3(pguard->palo) : -1;
        if (g_psw->nScreenMode3 == 2 && (iplayer == 0 || iplayer == 1)) SetScreenObjRootRect3(phud, 0, 240 * iplayer, 640, 240 * (iplayer + 1));
        else SetScreenObjRootRect3(phud, 0, 0, 640, 480);
        // (PC: the two-player frame (Cops and Robbers' 3325, priority over the aim's) hid the aim's brackets under its
        // view box's hole; the aim drawn above it)
        if (g_psw->nScreenMode3 == 2)
            if (LO* pframe = PloFindSwObjectByOid(g_psw, 3325); pframe && NScreenObjPrio(phud) <= NScreenObjPrio(pframe))
                SetScreenObjPrio(phud, NScreenObjPrio(pframe) + 1);
        ShowScreenObj(phud, -1);
        SelectScreenObjPartHandle(phud, 0x3BE, &idAimPart);
    }
}

namespace
{
bool FEnhancedSlowShotAllowed(const JOBCARM3& j)
{
    if (!j.pguard || !j.Ppad() || j.stAim != 1 || j.st != 0 ||
        UStick(j.Ppad()) > 0.f || !FGuardFloor(j.pguard)) return false;
    const glm::vec3 v = VelAloPos(j.pguard->palo);
    return glm::length(glm::vec2(v.x,v.y)) < 20.f;
}
}
// orig3: 0x161380: the gun (R1): pressed with the gun ready (+0x17EC: 0x1FBEA0) -> 0 the shot; held -> 1 the charge
// (the SM +0x17DC to its state 0x32A) -> 2 charged; let go -> 3 the charged shot; the shot's end -> -1. Not while the
// machine plays a strike, a hit or a fall (11..18, 20).
void JOBCARM3::UpdateGun()
{
    // The slow seated pose must never survive movement, even on a frame
    // on which the native gun state would otherwise be skipped.
    if (fEnhancedShotClip && FCarmEnhancedPlayer3(pguard ? pguard->palo : nullptr)) {
        ASEGA* a = static_cast<ASEGA*>(pasegaShot);
        if (a && a->paseg && a->paseg->oid == 8853 && !FEnhancedSlowShotAllowed(*this)) {
            const bool pending = !fEnhancedShotFired && !FAsegaRetracted(a);
            SetGun(-1);
            // A pending shot resumes as a mobile shot; already fired means
            // only the remaining pose is canceled, never a second projectile.
            if (pending && !(st >= 11 && (st < 19 || st == 20))) SetGun(0);
            return;
        }
    }
    if (st >= 11 && (st < 19 || st == 20)) return;
    PADCTL* ppc = Ppad();
    if (!ppc || !pguard) return;
    // Square/X is the shoot button only for Enhanced; RB now modifies gait.
    const uint32_t fireButton=FCarmEnhancedPlayer3(pguard->palo)?BTN3_Square:BTN3_R1;
    int old;
    int guard = 0;
    do
    {
        old = stGun;
        switch (old)
        {
        case -1:
            if (GrfPadctlTakePressed(ppc, fireButton, 0.25f)) SetGun(0);
            break;
        case 1:
            if (!(ppc->grfbtn & fireButton)) SetGun(-1);
            else if (psmaCharge && OidSmaCur(static_cast<SMA*>(psmaCharge)) == 0x32A) SetGun(2);
            break;
        case 2:
            if (!(ppc->grfbtn & fireButton)) SetGun(3);
            break;
        case 0: case 3: case 4:
            if(fEnhancedShotClip)
            {
                ASEGA* a=static_cast<ASEGA*>(pasegaShot);
                if(!a||FAsegaRetracted(a)){SetGun(-1);break;}
                if(!fEnhancedShotFired&&a->t+0.0001f>=tEnhancedShotFire){
                    fEnhancedShotFired=true;  // set before launch: no duplicate on re-entry
                    Fire();
                }
                if(pasegaShot==a&&(a->t+0.0001f>=tEnhancedShotEnd||g_clock.t-tGun>tEnhancedShotTimeout))SetGun(-1);
            }
            else if (!pasegaShot || FAsegaRetracted(static_cast<ASEGA*>(pasegaShot))) SetGun(-1);
            break;
        default: break;
        }
    } while (stGun != old && ++guard < 8);
}

// orig3: 0x1614E8
void JOBCARM3::SetGun(int n)
{
    if (stGun == n || !pguard) return;
    const int oldGun=stGun;
    stGun = n;
    if(n==-1 && oldGun!=-1 && FCarmEnhancedPlayer3(pguard->palo) && oidEnhancedGesture>=0){
        oidEnhancedGesture=-1;
        RetractAsegaPp(&pasegaEnhancedBody);
        oidEnhancedBody=-1;
    }
    tGun = g_clock.t;
    fEnhancedShotClip=false;
    fEnhancedShotFired=false;
    tEnhancedShotFire=tEnhancedShotEnd=tEnhancedShotTimeout=0.f;
    ALO* palo = pguard->palo;
    SMA** ppsma = reinterpret_cast<SMA**>(&psmaCharge);
    ASEGA** ppasega = reinterpret_cast<ASEGA**>(&pasegaShot);
    switch (n)
    {
    case -1:
        if (*ppsma) ClearSmaHandle(ppsma);
        if (*ppasega) RetractAsegaPp(ppasega);
        break;
    case 0: case 3: case 4:
        if(n==0&&FCarmEnhancedPlayer3(palo)&&s_enhancedAnimations)
        {
            const bool slowAllowed=FEnhancedSlowShotAllowed(*this);
            const int preferred=stAim==1?(slowAllowed?OidNextEnhancedAimedShot():8855):806;
            ASEG* clip=PasegEnhancedOwned(palo,preferred);
            if(!clip&&stAim==1&&slowAllowed)clip=PasegEnhancedOwned(palo,preferred==8855?8853:8855);
            if(!clip&&stAim==1&&!slowAllowed)clip=PasegEnhancedOwned(palo,806);
            if(clip)
            {
                bool authored=false;
                tEnhancedShotFire=TEnhancedShotMarker(clip,&authored);
                tEnhancedShotEnd=PasegdOf(clip)->tMax;
                ClearSmaHandle(ppsma);
                fEnhancedShotClip=true;
                ApplyAsegCur(clip,palo,0.f,clip->oid==806?0.65f:1.f,1|0x20|ASEGAPL_ShotVisual,ppasega);
                if(*ppasega&&(*ppasega)->pctrlFirst&&std::isfinite((*ppasega)->svt)&&(*ppasega)->svt>0.001f)
                {
                    s_shotPoseStatus=PoseResult(clip->oid,*ppasega);RecordPose(s_shotPoseStatus);
                    tEnhancedShotTimeout=std::max(2.f,tEnhancedShotEnd/(*ppasega)->svt+0.75f);
                    std::printf("enhanced carm: shot ASEG %d (chosen %d), fire %.3f / %.3f s [%s]\n",
                        clip->oid,preferred,tEnhancedShotFire,tEnhancedShotEnd,authored?"native marker":"estimated marker");
                    break;
                }
                // Failed/paused alternate: cleanly use the original gun animation.
                RetractAsegaPp(ppasega);fEnhancedShotClip=false;
            }
            s_shotPoseStatus="ASEG "+std::to_string(preferred)+": unavailable / native fallback";RecordPose(s_shotPoseStatus);
            std::printf("enhanced carm: shot ASEG %d unavailable; native fallback\n",preferred);
        }
        if (LO* paseg = PloPartAt(palo, 0x17D4))
        {
            ClearSmaHandle(ppsma);
            ApplyAsegCur(static_cast<ASEG*>(paseg), palo, 0.0f, 1.0f, 1, ppasega);   // (0x137588)
        }
        else SetGun(-1);
        break;
    case 1:
        if (LO* psm = PloPartAt(palo, 0x17DC); psm && PloPartAt(palo, 0x17D8))
        {
            RetractAsegaPp(ppasega);
            ReplaceSmaHandle(static_cast<SM*>(psm), palo, 0x329, 1, ppsma);   // (0x23AAE8)
            SetSmaGoal(*ppsma, 0x32A);
        }
        else SetGun(-1);
        break;
    default: break;
    }
    if (FPrint()) std::printf("carm3: %d gun %d\n", palo->oid, n);
}

// orig3: 0x15F918 (natively the ASEG events come as message 9 {asega, t, n}: Sly 3's 10 {.., data[2]}): 0x2AA the shot
// (0x161610); (0x32B the death's end, 0x62 a power-up's throw: their states are not ported)
int JOBCARM3::Message(int msg, void* pm)
{
    if (msg == 9 && pm)
    {
        const ASEGMSG9* pev = static_cast<const ASEGMSG9*>(pm);
        if (FPrint() && st == 14) std::printf("carm3: %d event 0x%X in state 14\n", pguard ? pguard->palo->oid : -1, pev->n);
        if (pev->n == 0x2AA)
        {
            if(pguard&&FCarmEnhancedPlayer3(pguard->palo)){
                // Pose-only clips launch from UpdateGun, never from their native scripts.
                // The original fallback clip retains its native message but only once.
                if(fEnhancedShotClip||fEnhancedShotFired||!(stGun==0||stGun==3||stGun==4))return 1;
                fEnhancedShotFired=true;
            }
            Fire();
            return 1;
        }
        if (pev->n == 0x32B && st == 14)   // (her knock-out's end: the death broadcast; the job's owner places her again)
        {
            if (!split3::FFreeRoamDeath(pguard->palo)) Broadcast3(12, pguard->palo);
            return 1;
        }
        if (pev->n == 0x62 && st == 17)    // (the power-up 0x34's clip: she arrives, 0x15FBD8)
        {
            ArriveThrow();
            return 1;
        }
        return 0;
    }
    if (msg == 12 && pguard)
    {
        // a hit (orig3 message 18; natively the guard's hit handler FAcceptContactGuard lowered her health already):
        // at 0 knocked out; else in the two-player games (0x36DBE0 == 2) her hit reaction 12 (move 7, as message 15's
        // 13), elsewhere stunned 20 (after 0x1C11E0 took her to her safe place: not ported, the turf war's)
        if (st != 14) SetState(pguard->n33C <= 0 ? 14 : g_psw && g_psw->nScreenMode3 == 2 ? 12 : 20);
        return 1;
    }
    return AIJOB::Message(msg, pm);
}

namespace
{
// orig3: 0x212D50: an object launched from where it is at a point: into the world, its constraints free (0x23EBF8 /
// 0x23EC98), out of its parent keeping its place (0x1C7A00(0, 3)), no spin; a HOMINGMISS (Sly 3 0x5C) at its launch
// speed (+0x240) along its own x, an ACCMISS (0x5B) at it along the line facing it (0x11CBA0), any other ballistically
// (0x212480 with the pitch share 0.5 under its gravity); a MISSILE (0x5A) gets the point as its target (vt slot 82)
void LaunchShot3(ALO* pp, const glm::vec3& posAim,bool enhancedPool=false)
{
    const glm::vec3 posStart = PosLoWorld(pp);
    if (!pp->fInWorld) AddLo(g_psw, pp);
    SetAloCnstrLin(pp, 0);
    SetAloCnstrAng(pp, 0);
    SetAloParent(pp, nullptr, nullptr, 3);
    SetAloAngVelocityTo(pp, glm::vec3(0.0f));
    float gSpeed = 800.0f;   // (0x1B1DB8's default for the missiles; option 509 when loaded)
    {
        uint32_t bits;
        std::memcpy(&bits, &gSpeed, 4);
        const uint32_t u = pp->U32Field3(0, 0x260, bits);
        std::memcpy(&gSpeed, &u, 4);
    }
    if(enhancedPool)gSpeed=GEnhancedMissileSpeed(pp);
    if (FCidDerivedFrom(pp->Cid(), S3CID(0x52))) {
        if(enhancedPool){
            const glm::vec3 d=posAim-posStart;const float len=glm::length(d);
            const glm::vec3 v=(len>0.0001f?d/len:VecForward())*gSpeed;
            SetAloRotation(pp,BuildLookAtMatrixZ(v));
            SetAloVelocityTo(pp,v);
        }else SetAloVelocity(pp, glm::vec3(gSpeed, 0.0f, 0.0f));
    }
    else if (FCidDerivedFrom(pp->Cid(), S3CID(0x51)))
    {
        const glm::vec3 d = posAim - posStart;
        const float l = glm::length(d);
        const glm::vec3 v = (l < 0.0001f ? VecForward() : d / l) * gSpeed;
        SetAloVelocityTo(pp, v);
        SetAloRotation(pp, BuildLookAtMatrixZ(v));
    }
    else
    {
        const SOST* ps = Psost(pp);
        SetAloVelocityTo(pp, VelBallisticLaunch(0.5f, posStart, posAim, ps ? ps->dvGravity : glm::vec3(0.0f)));
    }
    if (FCidDerivedFrom(pp->Cid(), S3CID(0x50)))
    {
        using PFN = void (*)(ALO*, LO*, const glm::vec3&);
        if (PFN pfn = PfnVt<PFN>(pp, 78)) pfn(pp, nullptr, posAim);
    }
}
}  // namespace

void LaunchPcLegacyCarmShot3(ALO* pp, const glm::vec3& posAim) { LaunchShot3(pp, posAim); }

// orig3: 0x161610: the gun's projectile (+0x17EC for the plain shot 0, +0x17F0 / +0x17F4 the charged ones 3 / 4) taken from
// its pool (0x1FBE30), its owner (+0x1E8) her, launched (0x212D50) at the aim point 0x1619F8: the target (0x161720) a
// quarter second ahead; none: 4000 ahead of her (free aim) or of her camera (aimed)
void JOBCARM3::Fire()
{
    if (!pguard || !g_psw) return;
    const uint32_t ib = stGun == 3 ? 0x17F0 : stGun == 4 ? 0x17F4 : 0x17EC;
    ALO* palo = pguard->palo;
    // The authored object references resolve relative to Carmelita. In m_ext,
    // an ape's projectile proxy has the same object ID as her own proxy.
    LO* pproxy = PloFindSwNearest(palo, OID(palo->U32Field3(0, ib, 0xFFFFFFFFu)));
    if (!pproxy && ib != 0x17EC) pproxy = PloFindSwNearest(palo, OID(palo->U32Field3(0, 0x17EC, 0xFFFFFFFFu)));
    const bool enhanced=FCarmEnhancedPlayer3(palo);
    const bool mixed=enhanced&&s_mixedMissile;
    const int shotType=mixed?MixedMissileType():s_iEnhancedProjectile;
    auto& pool=s_enhancedPools[size_t(shotType)];
    const bool custom=enhanced&&s_serialEnhancedShots==g_psw->serial&&!pool.shots.empty();
    LO* po=nullptr;
    if(custom){
        for(ALO* shot:pool.shots)if(!shot->fInWorld){po=shot;break;}
        if(!po)return; // never mix types when the chosen pool is occupied
        // Same per-instance reset as the engine uses when it acquires a pooled projectile.
        using RESET=void(*)(LO*,LO*);
        if(RESET reset=PfnVt<RESET>(po,26))reset(po,nullptr);
    }else{
        // During loading or when an explicitly chosen non-normal resource is missing,
        // suppress the shot rather than silently testing a different projectile.
        if(enhanced&&shotType!=ENH_PLAYABLE)return;
        if(enhanced){
            const OID normal=OID(palo->U32Field3(0,0x17EC,0xFFFFFFFFu));
            pproxy=PloFindSwNearest(palo,normal);
        }
        po=pproxy?PloAcquireProxyObject(g_psw,pproxy,false):nullptr;
    }
    if (!po || !FCidDerivedFrom(po->Cid(), S3CID(0x30)))
    {
        if (FPrint()) std::printf("carm3: %d shot: no projectile (proxy %d)\n", palo->oid, pproxy ? pproxy->oid : -1);
        return;
    }
    ALO* pp = static_cast<ALO*>(po);
    SetProjectileLauncher(pp, palo);   // (object +0x1E8 = her)
    // 0x1619F8: the aim point
    glm::vec3 posAim;
    const auto itBox = s_mpbox.find(palo);
    if (stGun == 4 && itBox != s_mpbox.end() && itBox->second.state == 2 && itBox->second.ptarget)
        posAim = glm::vec3(sly3::MatLoWorld3(itBox->second.ptarget)[3]);   // (0x161610: the charged shot at the locked box's target)
    else if (LO* pt = PloShotTarget())
        posAim = PosLoWorld(pt) + (FCidDerivedFrom(pt->Cid(), S3CID(0x30)) ? VelAloPos(static_cast<ALO*>(pt)) * 0.25f : glm::vec3(0.0f));
    else if (stAim == 0)
    {
        const float rad = St(pguard).radHeading;
        posAim = PosLoWorld(palo) + glm::vec3(std::cos(rad), std::sin(rad), 0.0f) * 4000.0f;
    }
    else
    {
        // 0x167838(her view's camera, (0, 0, 4000)): the point 4000 along the view
        const int iview = std::max(0, IPlayerCarm3(palo));
        const CM& cm = split3::CmView(iview);
        posAim = cm.pos + glm::vec3(cm.mat[0]) * 4000.0f;
    }
    {
        // (PC: a hub where her projectiles' proxy is not near her (the other hubs' Carmelita for copsmap3.h: the pool
        // puts the shot at the world's origin) the shot starts at her gun's height in front of her)
        const glm::vec3 posHer = PosLoWorld(palo);
        if (custom || glm::length(PosLoWorld(pp) - posHer) > 600.0f)
        {
            const float rad = St(pguard).radHeading;
            const float mat[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            sly3::PlaceLo3(pp, mat, posHer + glm::vec3(std::cos(rad), std::sin(rad), 0.0f) * 60.0f + glm::vec3(0.0f, 0.0f, 20.0f));
        }
    }
    LaunchShot3(pp,posAim,enhanced);
    // Keep a finite safety lifetime for standalone clones. Allow the slower
    // and homing variants a longer window; authored impact/expiry still wins.
    if(custom)ExpireProjectileIn(pp,shotType==ENH_FAST?2.5f:6.f);
    if(mixed)++s_mixedCursor;
    if (FPrint()) std::printf("carm3: %d shot %d (cid 0x%X, proxy %d) from %.0f %.0f %.0f toward %.0f %.0f %.0f v %.0f %.0f %.0f\n", palo->oid,
                              po->oid, po->Cid(), pproxy?pproxy->oid:-1, PosLoWorld(pp).x, PosLoWorld(pp).y, PosLoWorld(pp).z, posAim.x, posAim.y,
                              posAim.z, VelAloPos(pp).x, VelAloPos(pp).y, VelAloPos(pp).z);
}

// orig3: 0x161720: the closest authored target in range, or the closest PO other than Carmelita and friendly guards.
// (+0x187C: Sly 3 EOPID 1549, 6000 by default) and 150 away at least, within 0.3 rad up / down and 0.2 rad of her heading
// (aimed: within +-0.4 of the view)
LO* JOBCARM3::PloShotTarget()
{
    if (!pguard || !g_psw) return nullptr;
    ALO* palo = pguard->palo;
    const glm::vec3 pos = PosLoWorld(palo);
    float gMax = 6000.0f;
    for (const OPT& o : palo->aopt)
        if (o.eopid == 1549 && !o.aval.empty() && o.aval[0].ag[0] > 0.0f) gMax = o.aval[0].ag[0];
    const float radYaw = St(pguard).radHeading;
    LO* pBest = nullptr;
    const auto consider = [&](LO* p) {
        const glm::vec3 d = PosLoWorld(p) - pos;
        const float l = glm::length(d);
        if (l > gMax || l < 150.0f) return;
        if (stAim == 1)
        {
            // Aimed shots use the view cone, including targets above Carmelita.
            const CM& cm = split3::FActive() ? split3::CmView(std::max(0, IPlayerCarm3(palo))) : g_cm;
            const glm::vec3 q = ConvertCmWorldToScreen(&cm, PosLoWorld(p));
            if (q.z < 0.0f || std::fabs(q.x) > 0.4f || std::fabs(q.y) > 0.4f) return;
        }
        else
        {
            const float radPitch = std::atan2(d.z, glm::length(glm::vec2(d)));
            const float radDir = std::atan2(d.y, d.x);
            const bool enhanced=FCarmEnhancedPlayer3(palo);
            if (std::fabs(radPitch) > (enhanced?0.65f:0.3f) || std::fabs(std::remainder(radDir - radYaw, 2.0f * float(M_PI))) > (enhanced?0.85f:0.2f)) return;
        }
        gMax = l;
        pBest = p;
    };
    if (const auto it = s_mpShotTargets.find(palo); it != s_mpShotTargets.end() && !it->second.empty())
    {
        for (LO* p : it->second)
            if (FBasicLive(p) && p->fInWorld) consider(p);
        return pBest;
    }
    for (int cid = 0; cid < int(g_psw->mpcidaplo.size()); ++cid)
    {
        if (g_psw->mpcidaplo[size_t(cid)].empty() || !FCidDerivedFrom(cid, 0x32)) continue;
        for (LO* p : g_psw->mpcidaplo[size_t(cid)])
        {
            if (p == palo || !p->fInWorld) continue;
            if (FCidDerivedFrom(p->Cid(), 0x3A))
            {
                // (+0x2F0, option 264: 2 friendly; as set at run time, else as loaded)
                bool fFriend = p->U32Field3(0, 0x2F0, 0) == 2;
                for (const OPT& o : p->aopt)
                    if (o.eopid == 264 && !o.aval.empty() && o.aval[0].n == 2) fFriend = true;
                if (fFriend) continue;
            }
            consider(p);
        }
    }
    return pBest;
}

namespace {
void SyncEnhancedCarmRunClip(JOBCARM3* job,GUARD* pg)
{
    if(!job||!pg||!FCarmEnhancedPlayer3(pg->palo)||!job->fSteer||(job->st!=4&&job->st!=1))return;
    const float desired=std::hypot(job->vecVel.x,job->vecVel.y);
    // A held contextual selection leaves the character standing. Do not slow unrelated clips.
    if(desired<100.f)return;
    const auto* move=dynamic_cast<const JOBMOVE*>(job->pchild);
    if(!move||!move->pkinde)return;
    ASEGA* anim=PasegaOfKinde(move->pkinde);
    if(!anim||FAsegaRetracted(anim)||!anim->paseg)return;
    const ASEGD* data=PasegdOf(anim->paseg);
    const ASEGCHN* root=PchnFindAseg(anim->paseg,pg->palo,1,true);
    float base=0.f;
    if(data&&root&&root->ptrkp&&data->tMax>0.001f){
        glm::vec4 a(0.f),b(0.f);
        root->ptrkp->Eval(&a,nullptr,0.f,1.f);
        root->ptrkp->Eval(&b,nullptr,data->tMax,1.f);
        base=std::hypot(b.x-a.x,b.y-a.y)/data->tMax;
        if(pg->pscaleFC4&&pg->pscaleFC4->pxf)
            base*=std::abs(pg->pscaleFC4->pxf->mat[0][0]);
    }
    const float authored=anim->svtAseg*anim->svtSuck;
    if(!std::isfinite(authored)||authored<=0.01f)return; // preserve frozen states
    const bool measured=std::isfinite(base)&&base>=100.f;
    // The native free run's minimum is 850. Fallback only for clips without root travel.
    float local=measured?desired/(base*authored):desired/850.f;
    if(job->st==4||desired>350.f)local*=float(s_enhancedRunTrim)/100.f;
    else if(!measured)local=1.f;
    local=std::clamp(local,0.25f,2.0f);
    if(std::abs(anim->svtLocal-local)>0.005f)SetAsegaSpeed(anim,local);
    if(job->st==4||desired>350.f){
        char b[96];
        std::snprintf(b,sizeof(b),"ASEG %d | %s %.0f | %.0f%%",anim->paseg->oid,measured?"root":"ref",measured?base:850.f,100.f*anim->svt);
        s_enhancedRunSync=b;
    }
}
}
void SteerCarm3(GUARD* pg)
{
    if (!pg || !pg->palo || IPlayerCarm3(pg->palo) < 0) return;
    JOBCARM3* p = nullptr;
    for (const auto& pj : pg->stack.ajob)
        if (pj->cid == CID_JOBCARM3) p = static_cast<JOBCARM3*>(pj.get());
    if (!p) return;
    if (p->fHeading) SetGuardHeading(pg, p->radHeading);
    if (p->fSteer) St(pg).vecVel = p->vecVel;
    SyncEnhancedCarmRunClip(p,pg);
    p->UpdateEnhancedPose();
    if (static int s_c = 0; FPrint() && (++s_c % 30) == 0)
    {
        const glm::vec3 v = VelAloPos(pg->palo), pos = PosLoWorld(pg->palo);
        std::printf("carm3: steer st %d want %.2f heading %.2f vecVel %.0f %.0f %.0f vel %.0f %.0f %.0f at %.0f %.0f %.0f stick %.2f u %.2f\n", p->st,
                    p->radHeading, St(pg).radHeading, St(pg).vecVel.x, St(pg).vecVel.y, St(pg).vecVel.z, v.x, v.y, v.z, pos.x, pos.y,
                    pos.z, p->Ppad() ? p->Ppad()->radJoy : 0.0f, p->Ppad() ? p->Ppad()->uJoy : 0.0f);
    }
}

void SetCarmPlayer3(LO* plo, int iplayer)
{
    if (!plo) return;
    const int iOld = IPlayerCarm3(plo);
    if (iOld == iplayer) return;
    GUARD* pg = PguardFromLo(plo);
    JOBREACT* pj = pg ? static_cast<JOBREACT*>(PjobFind(pg, 0x9C)) : nullptr;
    // orig3 0x162810: the reaction told 0 (back to its AI) before the pad goes, 0x14 (this job: reaction kind 20) after
    // it comes
    // (+0x130: the player index the scripts read as the SO's option 313, Sly 3 EOPID 941; -1 none)
    plo->SetField3(0, 0x130, static_cast<uint32_t>(iplayer));
    if (iplayer == -1)
    {
        s_mpiplayer.erase(plo);
        if (pj)
        {
            AIMSG m;
            m.k = 1;
            pj->React(m);
        }
        return;
    }
    s_mpiplayer[plo] = iplayer;
    SetCarmFlashlightOff3(plo);   // (her flashlight off while a person plays her: the original's s1414 #f, see below)
    if (pj)
    {
        AIMSG m;
        m.k = 20;
        pj->React(m);
    }
    if (FPrint()) std::printf("carm3: %d takes player %d's pad (reaction job %p)\n", plo->oid, iplayer, (void*)pj);
}

bool FCarmEnhancedPlayer3(const LO* p)
{
    return p && p==s_ploEnhancedPlayer && g_psw && g_psw->serial==s_serialEnhanced &&
        IPlayerCarm3(p)==0 && p->fInWorld && !p->fRemoved &&
        PloPoCurrent(g_psw)==p && (!split3::FActive() || split3::FFreeRoam());
}
void SetCarmEnhancedPlayer3(LO* p)
{
    // Called after EnablePo and before the native reaction enters: the
    // reaction's first SetAim now sees this profile, not ordinary Carmelita.
    if(!p||!p->ploCloneOf||!g_psw||PloPoCurrent(g_psw)!=p||NPoEnabled(p)!=1)return;
    if(LO* hud=PloFindSwObjectByOid(g_psw,OID(p->U32Field3(0,0x17E4,0xFFFFFFFFu)));
        hud&&FCidDerivedFrom(hud->Cid(),S3CID(0x7E)))HideScreenObj(hud);
    s_ploEnhancedPlayer=p;s_serialEnhanced=g_psw->serial;
    s_iEnhShot=s_enhShotDeck.size();
    s_poseStatus="Move to test";s_shotPoseStatus="Shoot to test";s_poseHistory.clear();s_animPreviewPending=-1;
    if(PckwsKeptWorld(3)==PCKWS_None){
        SetPcKeptWorldKeys(3,2409,2413);RequestPcKeptWorld(3);
    }
    if(s_serialEnhancedShots!=s_serialEnhanced)
    {
        s_serialEnhancedShots=s_serialEnhanced;s_enhancedPools={};
        s_enhancedShotScan.clear();s_enhancedRunSync="Run to measure clip";
    }
}
void ClearCarmEnhancedPlayer3(const LO* p)
{
    if(p!=s_ploEnhancedPlayer)return;
    CancelPcCarmEnhancedContext(p);
    if(g_psw&&g_psw->serial==s_serialEnhanced){
        if(auto* pg=PguardFromLo(const_cast<LO*>(p)))
            if(auto* job=static_cast<JOBCARM3*>(PjobFind(pg,CID_JOBCARM3)))job->SetAim(-1);
        if(LO* hud=PloFindSwObjectByOid(g_psw,OID(p->U32Field3(0,0x17E4,0xFFFFFFFFu)));
            hud&&FCidDerivedFrom(hud->Cid(),S3CID(0x7E)))HideScreenObj(hud);
    }
    if(g_psw&&s_serialEnhancedShots==g_psw->serial)
        for(auto& pool:s_enhancedPools)for(ALO* shot:pool.shots)if(shot->fInWorld)RemoveLo(g_psw,shot);
    s_ploEnhancedPlayer=nullptr;
}
namespace {
std::string NormalizedMissileGroup(const WE& we)
{
    std::string name;
    for(unsigned char c:we.StrName())
        if(std::isalnum(c))name+=char(std::tolower(c));
    return name;
}
bool FEnhancedMissileGroup(const WE& we,int type)
{
    // Names verified in the user's v_ext world export. Match exact normalized suffix
    // rather than numbers alone, so other editions can use different OIDs.
    const std::string name=NormalizedMissileGroup(we);
    return name.ends_with(s_enhancedGroupNames[type]);
}
bool FOwnedMissileProxy(const LO* proxy,const LO* source)
{
    if(!proxy||!source)return false;
    if(FLoInParentChain(proxy,source))return true;
    // Some loaded proxies have a namespace owner rather than a parent.
    if(proxy->ploNs==source || proxy->ploNsRow==source)return true;
    for(const LO* ns:{proxy->ploNs,proxy->ploNsRow})
        if(ns&&FLoInParentChain(ns,source))return true;
    return false;
}
struct ENHSHOTMATCH { LO* exact=nullptr; int rank=0; bool ambiguous=false; };
ENHSHOTMATCH ScanEnhancedMissiles(SW* psw,LO* source,const char* where,int type)
{
    ENHSHOTMATCH match;
    if(!psw)return match;
    std::unordered_set<int> ownedGroups;
    for(const auto& [proxy,stream]:psw->mpproxy)
        if(FOwnedMissileProxy(proxy,source)&&stream.iwe>=0&&stream.iwe<int(psw->awe.size()))
            ownedGroups.insert(stream.iwe);
    for(size_t i=0;i<psw->awe.size();++i)
    {
        const WE& we=psw->awe[i];
        const bool owned=ownedGroups.count(int(i))!=0,exact=FEnhancedMissileGroup(we,type);
        const int groupRank=exact?(owned?2:1):0;
        bool have=false;
        for(int j=0;j<we.cloLoaded&&j<int(we.aplo.size());++j)
        {
            LO* obj=we.aplo[size_t(j)];
            if(!obj||!FCidDerivedFrom(obj->Cid(),S3CID(0x4F)))continue;
            have=true;
            const float speed=GEnhancedMissileSpeed(obj);
            char detail[180];
            std::snprintf(detail,sizeof(detail),"%s %s | OID %d | %.0f u/s%s",where,we.StrName().c_str(),obj->oid,speed,owned?" | NPC":"");
            std::printf("enhanced carm: projectile candidate %s\n",detail);
            if(exact||owned)s_enhancedShotScan.emplace_back(detail);
            else if(s_enhancedShotOther.size()<16)s_enhancedShotOther.emplace_back(detail);
            const int rank=FCidDerivedFrom(obj->Cid(),(type==ENH_CHARGED?S3CID(0x52):S3CID(0x51)))?groupRank:0;
            if(rank>match.rank){match={obj,rank,false};}
            else if(rank>0&&rank==match.rank&&match.exact!=obj)match.ambiguous=true;
        }
        if(!have&&(exact||owned)){
            char detail[160];
            std::snprintf(detail,sizeof(detail),"%s %s | no loaded projectile (instances %d)%s",where,we.StrName().c_str(),we.cinst,owned?" | NPC":"");
            std::printf("enhanced carm: %s\n",detail);
            // Non-projectile NPC proxy groups are irrelevant; keep the exact name even if unloaded.
            if(exact)s_enhancedShotScan.emplace_back(detail);
        }
    }
    return match;
}
}
bool FCarmEnhancedMixedMissile3(){return s_mixedMissile;}
void ToggleCarmEnhancedMixedMissile3(){s_mixedMissile=!s_mixedMissile;s_mixedCursor=s_mixedDeck.size();}
const char* PchzCarmEnhancedShots3(){
    if(!s_mixedMissile)return s_enhancedPools[size_t(s_iEnhancedProjectile)].status;
    static std::string status;
    status=std::string("Fast: ")+s_enhancedPools[ENH_FAST].status+" | Slow: "+s_enhancedPools[ENH_SLOW].status;
    return status.c_str();
}
const char* PchzCarmEnhancedShotMode3(){return s_enhancedShotNames[s_iEnhancedProjectile];}
void StepCarmEnhancedShotMode3(int dir)
{
    s_iEnhancedProjectile=(s_iEnhancedProjectile+(dir>0?1:ENH_SHOT_COUNT-1))%ENH_SHOT_COUNT;
    s_enhancedShotScan.clear();
}
int NCarmEnhancedWalkTrim3(){return s_enhancedWalkTrim;}
void StepCarmEnhancedWalkTrim3(int dir){s_enhancedWalkTrim=std::clamp(s_enhancedWalkTrim+(dir>0?5:-5),40,150);}
void ResetCarmEnhancedWalkTrim3(){s_enhancedWalkTrim=75;}
int NCarmEnhancedRunTrim3(){return s_enhancedRunTrim;}
void StepCarmEnhancedRunTrim3(int dir){s_enhancedRunTrim=std::clamp(s_enhancedRunTrim+(dir>0?5:-5),70,200);}
void ResetCarmEnhancedRunTrim3(){s_enhancedRunTrim=150;}
const char* PchzCarmEnhancedRunSync3(){return s_enhancedRunSync.c_str();}
bool FCarmEnhancedAnimations3(){return s_enhancedAnimations;}
void ToggleCarmEnhancedAnimations3(){s_enhancedAnimations=!s_enhancedAnimations;s_animPreviewPending=-1;s_poseStatus=s_enhancedAnimations?"Move to test":"Native overrides off";}
namespace {
const int* AnimChoices(int role,int& n){
    switch(role){
        case 0:n=3;return s_animJump;
        case 1:n=2;return s_animInspect;
        case 2:n=2;return s_animDetect;
        case 3:n=2;return s_animHurt;
        default:n=int(std::size(s_animPreview));return s_animPreview;
    }
}
}
const char* PchzCarmEnhancedAnimChoice3(int role){
    static std::string label[5];
    if(role<0||role>4)return "";
    int n=0;auto* a=AnimChoices(role,n);
    label[role]="ASEG "+std::to_string(a[s_animChoice[role]]);
    return label[role].c_str();
}
void StepCarmEnhancedAnimChoice3(int role,int dir){
    if(role<0||role>4)return;
    int n=0;AnimChoices(role,n);
    s_animChoice[role]=(s_animChoice[role]+(dir>0?1:n-1))%n;
}
void PreviewCarmEnhancedAnim3(){if(s_enhancedAnimations)s_animPreviewPending=s_animPreview[s_animChoice[4]];}
const char* PchzCarmEnhancedPoseStatus3(){return s_poseStatus.c_str();}
const char* PchzCarmEnhancedShotStatus3(){return s_shotPoseStatus.c_str();}
const std::vector<std::string>& AStrCarmEnhancedPoseHistory3(){return s_poseHistory;}
const std::vector<std::string>& AStrCarmEnhancedShotScan3(){return s_enhancedShotScan;}
static void PrepareEnhancedShotType(SW* psw,LO* source,int type)
{
    auto& pool=s_enhancedPools[size_t(type)];
    if(!psw||!FCarmEnhancedPlayer3(s_ploEnhancedPlayer)||pool.tried)return;
    pool.status="Searching selected projectile...";
    if(PckwsKeptWorld(3)==PCKWS_Loading)return;
    s_enhancedShotScan.clear();s_enhancedShotOther.clear();
    auto current=ScanEnhancedMissiles(psw,source,"MAP",type);
    LO* tmpl=current.ambiguous?nullptr:current.exact;
    if(!tmpl || current.rank<2)
    {
        SetPcKeptWorldKeys(3,2409,2413);RequestPcKeptWorld(3);
        if(PckwsKeptWorld(3)==PCKWS_Loading)return;
        if(SW* kept=PswKeptWorld(3);kept&&kept!=psw)
        {
            LO* keptSource=PloKeptFind(3,28,sly3::CID_CARMELITA);
            auto backup=ScanEnhancedMissiles(kept,keptSource,"TEMPLATE",type);
            if(!backup.ambiguous&&backup.exact&&(!tmpl||backup.rank>current.rank))tmpl=backup.exact;
        }
    }
    pool.tried=true;
    if(tmpl)
        for(int i=0;i<12;++i)
            if(LO* p=PloPcCloneIntoWorld(psw,tmpl,false);p&&FCidDerivedFrom(p->Cid(),S3CID(0x4F)))
                pool.shots.push_back(static_cast<ALO*>(p));
    if(pool.shots.empty())
        pool.status=type==ENH_PLAYABLE?"Native normal proxy":(tmpl?"Clone failed; select another":"Unavailable; select another");
    else pool.status="Ready";
    if(s_enhancedShotScan.empty())s_enhancedShotScan.emplace_back("No selected/NPC-owned projectile found");
    if(pool.shots.empty())
        s_enhancedShotScan.insert(s_enhancedShotScan.end(),s_enhancedShotOther.begin(),s_enhancedShotOther.end());
    std::printf("enhanced carm: %s: %s (%zu, template oid %d)\n",s_enhancedShotNames[type],pool.status,pool.shots.size(),tmpl?tmpl->oid:-1);
}
void PrepareCarmEnhancedShots3(SW* psw,LO* source){
    if(s_mixedMissile){PrepareEnhancedShotType(psw,source,ENH_FAST);PrepareEnhancedShotType(psw,source,ENH_SLOW);}
    else PrepareEnhancedShotType(psw,source,s_iEnhancedProjectile);
}
bool FCarmEnhancedAimPointer3(glm::vec2& ndc,bool& locked){
    if(!FCarmEnhancedPlayer3(s_ploEnhancedPlayer))return false;
    GUARD* pg=PguardFromLo(const_cast<LO*>(s_ploEnhancedPlayer));
    auto* job=pg?static_cast<JOBCARM3*>(PjobFind(pg,CID_JOBCARM3)):nullptr;
    if(!job||job->stAim!=1)return false;
    ndc=glm::vec2(0.f);locked=false;
    if(LO* target=job->PloShotTarget()){
        const glm::vec3 q=ConvertCmWorldToScreen(&g_cm,PosLoWorld(target));
        if(q.z>0.f&&std::abs(q.x)<1.f&&std::abs(q.y)<1.f){ndc=glm::vec2(q.x,q.y);locked=true;}
    }
    return true;
}
const std::vector<std::string>& AStrCarmNpcLaunches3()
{
    SyncNpcTrace3(g_psw);
    return s_carmNpcTrace;
}
void ObserveCarmNpcLaunch3(SW* psw,const LO* launcher,const ALO* shot,float speed)
{
    if(!psw||psw!=g_psw||!launcher||!shot||!FCidDerivedFrom(shot->Cid(),S3CID(0x4F)))return;
    // The launcher method 508 receives the real object fired by the NPC's script.
    // Only accept a launcher parent/namespace belonging to the Carmelita NPC.
    auto findOwner=[](const LO* p)->const LO*{
        for(int depth=0;p&&depth<32;++depth,p=p->paloParent)
            if(FCidDerivedFrom(p->Cid(),sly3::CID_CARMELITA))return p;
        return nullptr;
    };
    const LO* owner=findOwner(launcher);
    if(!owner)owner=findOwner(launcher->ploNs);
    if(!owner)owner=findOwner(launcher->ploNsRow);
    if(!owner||IPlayerCarm3(owner)>=0||FCarmEnhancedPlayer3(owner))return;
    SyncNpcTrace3(psw);
    const LO* tmpl=nullptr;
    std::string group="(group unknown)";
    // Find actual projectile membership in the authored group's instance rows.
    for(const WE& we:psw->awe)
    {
        if(we.cloLoaded<=0)continue;
        const auto it=std::find(we.aplo.begin(),we.aplo.end(),shot);
        if(it==we.aplo.end())continue;
        const size_t slot=size_t(it-we.aplo.begin())%size_t(we.cloLoaded);
        if(slot<we.aplo.size())tmpl=we.aplo[slot];
        group=we.StrName();
        break;
    }
    if(!tmpl)tmpl=shot->ploCloneOf?shot->ploCloneOf:shot;
    // Exact match by template and NPC, not by an assumed group name.
    char desc[240];
    std::snprintf(desc,sizeof(desc),"%s | OID %d | CID 0x%X | %.0f u/s | NPC %d | L%d",
        group.c_str(),tmpl->oid,shot->Cid(),speed,owner->oid,launcher->oid);
    if(std::find(s_carmNpcTrace.begin(),s_carmNpcTrace.end(),desc)==s_carmNpcTrace.end()){
        if(s_carmNpcTrace.size()>=12)s_carmNpcTrace.erase(s_carmNpcTrace.begin());
        s_carmNpcTrace.emplace_back(desc);
        std::printf("CARM NPC REAL SHOT: %s | fired instance %d | world serial %u\n",
            desc,shot->oid,psw->serial);
    }
}
int IPlayerCarm3(const LO* plo)
{
    const auto it = s_mpiplayer.find(plo);
    return it == s_mpiplayer.end() ? -1 : it->second;
}

// ---- her flashlight (user report, round 9) ----
// The original has no code for it: Carmelita's own splice (block 28, module 0; the turf war's Carmelita 147604 the same
// with her own groups) binds her sidebag option 1839 at her load (s0: (addo self 1839 (lambda (on) (s1414 self on)))). Its
// s1414 with #t shows her flashlight (option 111 of the mesh groups 8699 / 8697 / 8620: the beam's projected volumes and
// the lamp) and puts its sight shapes in the world (method 41 of 8701, a SHAPE, and 8683, a LOX: the cone her detector
// sees through); with #f it hides the groups (112) and takes the shapes out (42). Her reset (event 17) calls it by her kind
// (option 1824): on for the guard kinds 891 / 14058 (single player's patrols and chases), off for 14059..14062, her
// playable kinds (the turf war's, Cops and Robbers' 14062). Natively a player Carmelita whose kind is a guard's (another
// hub's own Carmelita in the PC rounds, a copy) kept it on. Now every Carmelita that takes a pad gets s1414 #f, and again
// when a reset of hers turned it back on (the groups / shapes it changed are watched while she has the pad).
namespace
{
struct FLASH
{
    bool fApplied = false;
    std::vector<int32_t> agrp;    // the groups the call hid
    std::vector<LO*> aplo;        // the objects it took out of the world
};
std::unordered_map<const LO*, FLASH> s_mpflash;
const LO* s_ploEnhancedFlash = nullptr;
bool s_fEnhancedFlash = true;
constexpr int s_anEnhancedGroups[] = {8699, 8697, 8620};

void CollectOwned(LO* plo, std::vector<LO*>& aplo, int depth = 0)
{
    if (!plo || depth > 4) return;
    for (LO* pc : plo->aploOwned)
        if (pc)
        {
            aplo.push_back(pc);
            CollectOwned(pc, aplo, depth + 1);
        }
}

// Only mesh groups actually present on the clone/its owned clones, not the NPC.
int ApplyEnhancedFlash(LO* plo, bool fOn)
{
    if (!plo || !plo->ploCloneOf) return 0;
    std::vector<LO*> aplo{plo};
    CollectOwned(plo, aplo);
    std::vector<int> groups(std::begin(s_anEnhancedGroups),std::end(s_anEnhancedGroups));
    if (const auto it=s_mpflash.find(plo); it!=s_mpflash.end())
        for (int id:it->second.agrp)
            if (std::find(groups.begin(),groups.end(),id)==groups.end()) groups.push_back(id);
    int n = 0;
    for (LO* p : aplo)
    {
        if (!p || !p->ploCloneOf || !FCidDerivedFrom(p->Cid(), S3CID(0x30))) continue;
        ALO* pa = static_cast<ALO*>(p);
        if (!pa->pglobset) continue;
        for (int id : groups)
            if (std::any_of(pa->pglobset->aglob.begin(), pa->pglobset->aglob.end(), [id](const GLOB& g) { return g.n0 == id; }))
            {
                ++n;
                const auto it = std::find_if(pa->aglobShown.begin(), pa->aglobShown.end(), [id](const auto& a){return a.first==id;});
                if (it == pa->aglobShown.end() || it->second != fOn) ShowAloGlobs(pa, id, fOn);
            }
    }
    return n;
}
// her s1414 called with (her, fOn): found through the procedure of option 1839 (her own, else her template's: a copy's
// cloned sidebag still closes over the template, so s1414 is called with the copy itself)
bool FCallFlashlight(LO* plo, bool fOn)
{
    CRef ref;
    LO* pfrom = plo;
    while (pfrom && !(pfrom->psidebag && pfrom->psidebag->FFindBinding(1839, &ref) && ref.m_tagk == TAGK_Proc && ref.m_pproc))
        pfrom = pfrom->ploCloneOf;
    if (!pfrom) return false;
    CRef* p1414 = ref.m_pproc->m_pframe ? ref.m_pproc->m_pframe->PrefFindBinding(SYMID(1414), 1) : nullptr;
    CRef a[2];
    a[0].SetBasic(plo);
    a[1].SetBool(fOn);
    if (p1414 && p1414->m_tagk == TAGK_Proc) RefApply(*p1414, 2, a, nullptr);
    else if (pfrom == plo) RefApply(ref, 1, &a[1], nullptr);
    else return false;
    return true;
}

// (debug: SLY3_CARMFLASHLIGHT=1 the old way: a player Carmelita keeps her kind's flashlight)
bool FKeepFlashlight() { static const bool s_f = std::getenv("SLY3_CARMFLASHLIGHT") != nullptr; return s_f; }
}  // namespace

int SetCarmEnhancedFlash3(LO* plo, bool fOn)
{
    if (!plo || !plo->ploCloneOf || IPlayerCarm3(plo) != 0) return 0;
    s_ploEnhancedFlash = plo;
    s_fEnhancedFlash = fOn;
    return ApplyEnhancedFlash(plo, fOn);
}
void ClearCarmEnhancedFlash3(const LO* plo)
{
    if (s_ploEnhancedFlash == plo) s_ploEnhancedFlash = nullptr;
}

void SetCarmFlashlightOff3(LO* plo)
{
    if (!plo || FKeepFlashlight() || !FCidDerivedFrom(plo->Cid(), S3CID(0x30))) return;
    ALO* palo = static_cast<ALO*>(plo);
    FLASH& f = s_mpflash[plo];
    const auto aglobBefore = palo->aglobShown;
    std::vector<LO*> aploOwned;
    CollectOwned(plo, aploOwned);
    std::vector<uint8_t> afIn;
    for (LO* p : aploOwned) afIn.push_back(p->fInWorld ? 1 : 0);
    if (!FCallFlashlight(plo, false)) return;
    f.fApplied = true;
    for (const auto& [n, fShown] : palo->aglobShown)
    {
        if (fShown) continue;
        bool fWas = true;
        for (const auto& [n0, f0] : aglobBefore)
            if (n0 == n) fWas = f0;
        if (fWas && std::find(f.agrp.begin(), f.agrp.end(), n) == f.agrp.end()) f.agrp.push_back(n);
    }
    for (size_t i = 0; i < aploOwned.size(); ++i)
        if (afIn[i] && !aploOwned[i]->fInWorld && std::find(f.aplo.begin(), f.aplo.end(), aploOwned[i]) == f.aplo.end())
            f.aplo.push_back(aploOwned[i]);
    if (FPrint())
        std::printf("carm3: %d flashlight off (%zu groups, %zu objects out)\n", plo->oid, f.agrp.size(), f.aplo.size());
}

// while she has a pad: the call again when it has not run yet (her splice not bound at the pad's arrival) or a reset of
// hers (event 17 by her kind) showed the flashlight again
void KeepCarmFlashlightOff3(LO* plo)
{
    if (plo && plo == s_ploEnhancedFlash && IPlayerCarm3(plo) == 0)
    {
        ApplyEnhancedFlash(plo, s_fEnhancedFlash);
        return;
    }
    if (!plo || FKeepFlashlight() || IPlayerCarm3(plo) < 0 || !FCidDerivedFrom(plo->Cid(), S3CID(0x30))) return;
    auto it = s_mpflash.find(plo);
    bool fAgain = it == s_mpflash.end() || !it->second.fApplied;
    if (!fAgain)
    {
        for (int32_t n : it->second.agrp) fAgain = fAgain || FAloGlobShown(static_cast<ALO*>(plo), n, false);
        for (LO* p : it->second.aplo) fAgain = fAgain || p->fInWorld;
    }
    if (fAgain) SetCarmFlashlightOff3(plo);
}

void ClearCarmShotTargets3(const LO* plo) { s_mpShotTargets.erase(plo); }

void ResetCarm3()
{
    s_ploEnhancedFlash = nullptr;
    CancelPcCarmEnhancedContext(s_ploEnhancedPlayer);
    s_ploEnhancedPlayer=nullptr;s_serialEnhanced=s_serialEnhancedShots=0;
    s_enhancedPools={};s_enhancedShotScan.clear();s_enhancedRunSync="Run to measure clip";
    s_mpiplayer.clear();
    s_mppower.clear();
    s_mpflash.clear();
    s_mpbag.clear();
    s_mpbox.clear();
    s_mpShotTargets.clear();
}

namespace { bool s_fEnhancedInstakill = false; }
bool FCarmEnhancedInstakill3() { return s_fEnhancedInstakill; }
void ToggleCarmEnhancedInstakill3() { s_fEnhancedInstakill = !s_fEnhancedInstakill; }
