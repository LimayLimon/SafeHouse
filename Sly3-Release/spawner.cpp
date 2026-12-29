// The spawners (cid 0x77, 0x173158..0x1749C0): guards brought into the world around the player, out of the
// camera's sight, from streaming proxies (sources kind 0: a proxy; 2: a point where one of the spawner's proxies
// is placed; 1: a path (TODO(actors): its 0x71 follower objects, 0x1E6648 / 0x1E6F10)).
// Native: the spawn point without the ground ray (0x173610, TODO(physics)).

#include "activate.h"
#include "debugmenu.h"
#include "game/sly3.h"
#include "ai.h"
#include "aipursuit.h"
#include "detect.h"
#include "brx.h"
#include "clock.h"
#include "cls.h"
#include "cm.h"
#include "aijobs.h"
#include "crv.h"
#include "guard.h"
#include "nav.h"
#include "objmethod.h"
#include "po.h"
#include "pickup.h"
#include "so.h"
#include "sw.h"
#include "splitscreen3.h"
#include "update.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

int NRandom();                                  // xfmath.h (0x11D3C0)
// (the AI harnesses import the reference's guards but not the spawners' slots: they pause the spawners)
bool g_fSpawnersPaused = false;
float GRandInRange(float gLow, float gHigh);    // xfmath.h (0x11D448)

namespace
{
struct SOURCE  // orig 0x1C bytes at +0x54
{
    int kind = 0;
    OID oid = -1;
    LO* plo = nullptr;
    LO* plist = nullptr;  // +0xC (kind 1: its command list, a move along the path)
    bool fBusy = false;   // +0x14
    float tUntil = 0.0f;  // +0x18
    float tAggroUntil = 0.0f;
};
struct SLOT  // orig 0x30 bytes at +0x60
{
    LO* plo = nullptr;    // the guard
    float tTime = 0.0f;   // +0x04
    float tWait = 0.0f;   // +0x08
    float tAggroReady = 0.0f;
    SOURCE* psrc = nullptr;  // +0x0C
    int k = 0;            // +0x10
    glm::vec3 pos{0.0f};  // +0x20
    LO* pproxy = nullptr; // (native: the proxy whose row the guard is, at its spawn: CheckSlots)
};
struct SPAWNER
{
    std::vector<SOURCE> asrc;      // methods 1324..1326
    std::vector<OID> aoidProxy;    // 1328 (+0x90, 8 at most)
    std::vector<LO*> aproxy;
    std::vector<glm::vec3> apos{glm::vec3(0.0f)};  // 1333 (+0x98, 16 at most; the load 0x1731B8 puts the origin first)
    std::vector<SLOT> aslot;       // +0x60 (+0x5C of them)
    int cUsed = 0;                 // +0x58
    float sPlanar = 5500.0f;       // +0x80
    float sCameraMax = 3.4028235e38f;  // (Sly 3 +0xA8, option 1504: 0x198ED8's planar distance from the camera)
    float dtDelay = 2.5f;          // (Sly 3 +0x98: the wait after a spawn)
    int fEdge = 1, fRange = 1, fOcclusion = 1;  // +0x84..+0x8C
    float dtWaitFar = 30.0f, dtUntilFar = 50.0f;  // +0xA0 / +0xA4
    float tNext = 0.0f;            // +0xA8
    int nMode = 0;                 // +0xAC
    glm::vec3 posLast{0.0f};       // +0x70
    glm::vec3 posLastExtra{0.0f};  // PC free roam only
    bool afSpawned[2]{false,false};
    int iNextSeat = 0;
};
std::unordered_map<const LO*, SPAWNER> s_mpspawner;

// A path's AI record (orig 0x1E9C30 / 0x1E9C88: 0x9C bytes at the path's +0x180): the spans of the path off the
// AI regions (sampled every 50, D_002C367C: no region under the sample, a different region than the sample before,
// or off the region's triangles). (0x1EA000's update against the regions' stamps is not done: the reference's
// spawner paths keep +0x10 = the loaded spans, stamp -1.)
struct PATHREC
{
    std::vector<std::pair<float, float>> aseg;    // +0x4 / +0x8: the loaded spans
    std::vector<std::pair<float, float>> aseg10;  // +0xC / +0x10: the spans in use (0x1EA000 adds the polygons')
    std::vector<NAVREGION*> apreg;                // +0x90 / +0x94: the regions under the path
    int n98 = -1;                                 // +0x98: the stamp of the last update
};
std::unordered_map<const LO*, PATHREC> s_mppathrec;

// orig 0x001E9C88
PATHREC& Pathrec(LO* plo, const CRV* pcrv)
{
    auto it = s_mppathrec.find(plo);
    if (it != s_mppathrec.end()) return it->second;
    PATHREC& rec = s_mppathrec[plo];
    const float tStart = pcrv->as.empty() ? 0.0f : pcrv->as.front();  // 0x1E6620
    const float tEnd = SLengthCrv(pcrv);                               // 0x1E6648
    glm::vec3 pos(0.0f);
    EvalCrvS(pcrv, tStart, &pos, nullptr);
    NAVREGION* pregPrev = PregionAt(pos, false);
    int iOpen = -1;
    float tPrev = tStart;
    for (float t = tStart; t < tEnd; t += 50.0f)
    {
        EvalCrvS(pcrv, t, &pos, nullptr);
        NAVREGION* preg = PregionAt(pos, false);
        if (preg && std::find(rec.apreg.begin(), rec.apreg.end(), preg) == rec.apreg.end() && rec.apreg.size() < 64)
            rec.apreg.push_back(preg);
        const bool fOff = !preg || preg != pregPrev || ItriNav(preg, pos, 0) < 0;  // (0x1C0920 = 0x1BF110 on +0xE0)
        if (fOff)
        {
            if (iOpen < 0 && rec.aseg.size() < 0x40)
            {
                rec.aseg.emplace_back(tPrev, 0.0f);
                iOpen = static_cast<int>(rec.aseg.size()) - 1;
            }
        }
        else if (iOpen >= 0)
        {
            rec.aseg[static_cast<size_t>(iOpen)].second = t;
            iOpen = -1;
        }
        tPrev = t;
        pregPrev = preg;
    }
    if (iOpen >= 0) rec.aseg[static_cast<size_t>(iOpen)].second = tEnd;
    const size_t c = rec.aseg.size();
    if (c >= 2 && pcrv->fClosed && rec.aseg[0].first == tStart && rec.aseg[c - 1].second == tEnd)
    {
        const float gA = rec.aseg[c - 1].first - tEnd, gB = rec.aseg[0].second + tEnd;
        rec.aseg[0].first = gA;
        rec.aseg[c - 1].second = gB;
    }
    rec.aseg10 = rec.aseg;
    rec.n98 = -1;
    if (std::getenv("SLY2N_SPAWNDEBUG"))
    {
        std::fprintf(stderr, "path %d: %zu off spans", plo->oid, c);
        for (const auto& seg : rec.aseg) std::fprintf(stderr, " (%.1f %.1f)", seg.first, seg.second);
        std::fprintf(stderr, "\n");
    }
    return rec;
}

// orig 0x001EA3B0: the span containing g, if any (orig3: 0x2320A0, the same C in the Sly 3 decomp)
bool FInPathSpan(const PATHREC& rec, float g)
{
    for (const auto& seg : rec.aseg10)
        if (seg.first <= g && g <= seg.second) return true;
    return false;
}

SPAWNER& Spawner(LO* plo) { return s_mpspawner[plo]; }
float G(const LO* plo, uint32_t ib, float g)
{
    uint32_t u;
    std::memcpy(&u, &g, 4);
    u = plo->U32Field(0, ib, u);
    std::memcpy(&g, &u, 4);
    return g;
}
int N(const LO* plo, uint32_t ib, int n) { return static_cast<int>(plo->U32Field(0, ib, static_cast<uint32_t>(n))); }
float DistXY(const glm::vec3& a, const glm::vec3& b) { return glm::length(glm::vec2(a - b)); }

// orig 0x00173A18: the player's position, else the camera's
glm::vec3 PosCenter()
{
    if (LO* p = PloPoCurrent(g_psw)) return PosLoWorld(p);
    return g_cm.pos;
}

// Do not change the original minigames' population logic. Wait until the
// second free-roam camera actually exists (CmView otherwise returns g_cm).
bool FSpawnSplit()
{
    return split3::FFreeRoam() && split3::CView() >= 2 &&
        &split3::CmView(1) != &g_cm;
}
LO* PloSpawnSeat(int i)
{
    LO* p = split3::PloPlayer(g_psw,i);
    if (!p || !p->fInWorld || p->fRemoved || FCidDerivedFrom(p->Cid(),0x45)) return nullptr;
    if (GUARD* pg = PguardFromLo(p); pg && pg->n338>0 && pg->n33C<=0) return nullptr;
    if (NPlayerStatus77(p)==2) return nullptr;
    return p;
}
float GNearestSpawnSeatXY(const glm::vec3& point, const glm::vec3& fallback)
{
    if (!FSpawnSplit()) return DistXY(point,fallback);
    float d = 1e30f;
    for (int i=0;i<2;++i)
        if (LO* p=PloSpawnSeat(i)) d=std::min(d,DistXY(point,PosLoWorld(p)));
    return d;
}
glm::vec3 PosNearestSpawnSeat(const glm::vec3& point)
{
    glm::vec3 best=PosCenter();
    if (!FSpawnSplit()) return best;
    float d=1e30f;
    for(int i=0;i<2;++i)
        if(LO* p=PloSpawnSeat(i)) {
            const glm::vec3 q=PosLoWorld(p);
            const float g=DistXY(point,q);
            if(g<d) { d=g; best=q; }
        }
    return best;
}

// orig 0x00173588 / 0x0014F308: the point in the camera's screen box of half-size r (orig3: 0x198CF0, the same code in Sly 3)
bool FInScreen(const glm::vec3& v, float r) { return v.z > 0.0001f && -r < v.x && v.x < r && -r < v.y && v.y < r; }
glm::vec3 PosScreen(const CM& cam, const glm::vec3& pos)
{
    const glm::vec3 d = pos - cam.pos;
    const float z = glm::dot(d, cam.mat[0]);
    const float x = -glm::dot(d, cam.mat[1]) / (z * std::max(cam.xScreenRange, 1e-4f));
    const float y = glm::dot(d, cam.mat[2]) / (z * std::max(cam.yScreenRange, 1e-4f));
    return glm::vec3(x, y, z);
}

// orig 0x001B44D8: the occluders of the spawn test: the geometry entries (flag bit 48 clear) of the objects on
// D_003E0714, the class list of class 0x31 (SO: the world's own geometry, oid 1, two objects in Paris; the
// reference's list holds nothing else). Props and actors never hide a spawn point.
std::vector<SOE*> s_apsoeOcclude;
void CollectOccluders()
{
    s_apsoeOcclude.clear();
    if (!g_psw) return;
    for (LO* plo : g_psw->mpcidaplo[S3CID(0x31)])
        for (SOE& soe : static_cast<ALO*>(plo)->asoe)
            if (!soe.f48) s_apsoeOcclude.push_back(&soe);
}

// orig 0x00173768: 0 a point the player could see (or too far), 1 just off the screen, 2 beyond the planar range,
// 3 hidden behind something
int NHiddenImpl(const SPAWNER& sp, const CM& cam, const glm::vec3& pos, float sDistance);
int NHidden(const SPAWNER& sp, const CM& cam, const glm::vec3& pos, float sDistance, int iSeat)
{
    int n = NHiddenImpl(sp, cam, pos, sDistance);
    // A native candidate hidden for the selected seat must not pop into the
    // other player's picture. A point out of the other camera's frustum is
    // safe; do NOT require the original near-camera spawn ring in both views.
    if (n && FSpawnSplit())
    {
        const CM& other=split3::CmView(1-iSeat);
        if (FInScreen(PosScreen(other,pos),1.25f))
        {
            LSG lsg;
            if (!sp.fOcclusion || !PsoeHitTestLineObjects(0,other.pos,
                pos+glm::vec3(0.f,0.f,100.f),s_apsoeOcclude,&lsg)) n=0;
        }
    }
    static const bool s_f = std::getenv("SLY2N_SPAWNDEBUG") && std::atoi(std::getenv("SLY2N_SPAWNDEBUG")) >= 2;
    if (s_f) std::fprintf(stderr, "   hidden [%.0f, %.0f, %.0f] -> %d\n", pos.x, pos.y, pos.z, n);
    return n;
}
int NHiddenImpl(const SPAWNER& sp, const CM& cam, const glm::vec3& pos, float sDistance)
{
    const glm::vec3 d = pos - cam.pos;
    if (sDistance * 0.8f < glm::length(d)) return 0;
    // (Sly 3, orig3 0x198ED8: option 1504 at +0xA8, FLT_MAX unless set: a point farther than that from the camera in
    // the plane is never hidden; the turf war's hub spawners 93224 / 139448 have 4000, 93167 5000)
    if (sp.sCameraMax < glm::length(glm::vec2(d))) return 0;
    const glm::vec3 s = PosScreen(cam,pos);
    if (s.z < 500.0f) return 0;
    if (!FInScreen(s, 1.7f)) return 0;
    if (sp.fEdge && !FInScreen(s, 1.25f)) return 1;
    if (sp.fRange && sp.sPlanar < glm::length(glm::vec2(d))) return 2;
    if (sp.fOcclusion)
    {
        // the line from the camera to the point 100 up (D_002BE5C8) through 0x1B44D8's entries
        const glm::vec3 posRaised = pos + glm::vec3(0.0f, 0.0f, 100.0f);
        LSG lsg;
        if (PsoeHitTestLineObjects(0, cam.pos, posRaised, s_apsoeOcclude, &lsg)) return 3;
    }
    return 0;
}

// Experimental pressure uses only native spawn paths/placements and a
// conservative visibility test shared by all live cameras. A rejected
// candidate never causes a forced spawn in front of a player.
constexpr float kAggroSwarmerNear=2200.f, kAggroGuardNear=3500.f, kAggroFar=7000.f;
bool FAggroHidden(const SPAWNER& sp,const glm::vec3& point,float near)
{
    const int count=FSpawnSplit()?2:1;
    const float distance=GNearestSpawnSeatXY(point,PosCenter());
    if(!std::isfinite(distance)||distance<near||distance>kAggroFar)return false;
    for(int i=0;i<count;++i){
        const CM& cam=count==2?split3::CmView(i):g_cm;
        const glm::vec3 center=point+glm::vec3(0.f,0.f,130.f);
        const glm::vec3 d=center-cam.pos;
        if(glm::length(d)<near*.65f)return false;
        // An entire conservative actor-sized sphere must be off-camera,
        // or every sampled ray must be behind solid map geometry.
        if(glm::dot(d,cam.mat[0])<-240.f||!FInsideCmPlanes(&cam,d,240.f))continue;
        if(!sp.fOcclusion)return false;
        const glm::vec3 side=cam.mat[1]*140.f;
        for(const auto& sample:{point+glm::vec3(0.f,0.f,40.f),
                                center,center+side,center-side,
                                point+glm::vec3(0.f,0.f,270.f)}){
            LSG lsg;
            if(!PsoeHitTestLineObjects(0,cam.pos,sample,s_apsoeOcclude,&lsg))return false;
        }
    }
    return true;
}
LO* PloAggroProxyRow(LO* proxy)
{
    // >=3: never steal a row that is still in the world, even if inactive.
    LO* row=proxy?PloProxyFreeRow(g_psw,proxy,3):nullptr;
    return FDebugGlobalAggroSpawnCandidate3(row)?row:nullptr;
}
float GAggroNear(LO* row)
{
    return FDebugGlobalAggroGroundGuard3(row)?kAggroGuardNear:kAggroSwarmerNear;
}
bool FAggroSpawnPoints(const SPAWNER& sp,const glm::vec3& pos,const glm::mat3& mat,float near)
{
    if(!FAggroHidden(sp,pos,near))return false;
    for(const auto& d:sp.apos) if(!FAggroHidden(sp,pos+mat*d,near))return false;
    return true;
}

// orig 0x00173928: a slot freed (k 0: the guard removed; 1: put away, the place kept for 30 s) (orig3 0x199118: first
// no longer the guard's listener (0x13BD88); k 2: the guard left the world by itself (its message 1 / 3, 0x199F80))
void ReleaseSlot(SPAWNER& sp, SLOT& slot, int k, bool fKeep)
{
    if (slot.plo) RemoveLoListener(slot.plo, &sp);
    if (std::getenv("SLY2N_SPAWNDEBUG") && slot.plo)
    {
        const glm::vec3 p = PosLoWorld(slot.plo);
        std::fprintf(stderr, "spawner: slot released (k %d) guard %d at %.0f %.0f %.0f, last drawn %.2f, t %.2f\n", k, slot.plo->oid, p.x, p.y, p.z, slot.tTime, g_clock.t);
    }
    slot.k = k;
    // Keep the native cooldown fields intact. Fast refill only matters
    // while Global Aggro is enabled and a native row is actually free.
    slot.tAggroReady=g_clock.t+(k==1?2.5f:1.f);
    if(slot.psrc&&!fKeep)slot.psrc->tAggroUntil=slot.tAggroReady;
    if (k == 0 || k == 2)
    {
        slot.tWait = g_clock.t;
        if (k == 0 && slot.plo) RemoveLo(g_psw, slot.plo);  // vt slot 9
        if (!fKeep && slot.psrc) slot.psrc->tUntil = g_clock.t;
    }
    else
    {
        slot.tWait = g_clock.t + sp.dtWaitFar;
        slot.pos = slot.plo ? PosNearestSpawnSeat(PosLoWorld(slot.plo)) : PosCenter();
        if (!fKeep && slot.psrc) slot.psrc->tUntil = g_clock.t + sp.dtUntilFar;
    }
    slot.plo = nullptr;
    slot.pproxy = nullptr;
    if (slot.psrc) slot.psrc->fBusy = false;
    slot.psrc = nullptr;
    --sp.cUsed;
}

// The guard's +0x84 (its glob set's +4): the clock stored by RenderGlob (0x168638 at 0x1687C4) once the whole
// sphere passed the camera's tests (the caller's frustum, then VU0 0x38's distance fade != 0), i.e. the last time
// it was drawn. Natively (headless runs draw nothing) the same tests on the camera the frame was drawn with,
// at the previous frame's time.
float TGuardLastDrawn(LO* plo, float tWas)
{
    if (!FCidDerivedFrom(plo->Cid(), S3CID(0x30)) || !FLoActive(plo)) return tWas;
    ALO* palo = static_cast<ALO*>(plo);
    if (!palo->pglobset) return tWas;
    const glm::mat4 mat = palo->apxfRef[2] ? palo->apxfRef[2]->matWorld : glm::mat4(1.0f);  // (ALO +0x60)
    const glm::vec3 center=glm::vec3(mat*glm::vec4(palo->pglobset->posCenter,1.f));
    const int count=FSpawnSplit()?2:1;
    for(int i=0;i<count;++i)
    {
        const CM& cam=i==0?g_cm:split3::CmView(i);
        const glm::vec3 dpos=center-cam.pos;
        if (FInsideCmPlanes(&cam,dpos,palo->pglobset->sRadius) &&
            UCmSphereDistanceFade(&cam,dpos,palo->sRadius)!=0.f)
            return std::max(tWas,g_clock.t-g_clock.dt);
    }
    return tWas;
}

// orig 0x00173D18
void CheckSlots(SPAWNER& sp, const glm::vec3& pos, bool aggro)
{
    for (SLOT& slot : sp.aslot)
    {
        if (!slot.plo)
        {
            if (slot.k == 1 && 3500.0f < GNearestSpawnSeatXY(slot.pos, pos))
            {
                slot.k = 0;
                slot.tWait = g_clock.t;
            }
        }
        else if (slot.pproxy && PproxyOfInstance(slot.plo) != slot.pproxy)
        {
            // (native: the guard's row was taken by another proxy (AttachProxy's detach, then the new owner's attach in
            // the same frame, so it never looked out of the world here): e.g. Ep5's scripted guard 46470 (proxy 50186,
            // SCPT 3887's commands) is the instance spawner 46464 had spawned; taking the slot over later removed the
            // scripted guard and 3885 never ended. The slot is let go without removing the guard.)
            if (std::getenv("SLY2N_SPAWNDEBUG"))
                std::fprintf(stderr, "spawner: slot's guard %d taken by proxy %d, t %.2f\n", slot.plo->oid,
                             PproxyOfInstance(slot.plo) ? PproxyOfInstance(slot.plo)->oid : -1, g_clock.t);
            RemoveLoListener(slot.plo, &sp);
            slot.plo = nullptr;
            ReleaseSlot(sp, slot, 0, false);
        }
        else if (GUARD* pg = PguardFromLo(slot.plo); pg && pg->f330)
            ReleaseSlot(sp, slot, 1, false);  // (+0x330: knocked out, its place kept)
        else if (!slot.plo->fInWorld || !slot.psrc || !slot.psrc->plo || !slot.psrc->plo->fInWorld)
            ReleaseSlot(sp, slot, 0, false);
        else
        {
            slot.tTime = TGuardLastDrawn(slot.plo, slot.tTime);  // (orig: max with the guard's +0x84)
            // (Sly 3 orig3 0x1995B8: a guard not drawn for 8 s is taken back)
            // Keep active pursuers that are still nearby, even behind a wall.
            // Far or inactive guards retain the native retirement rule.
            if (8.0f < g_clock.t - slot.tTime &&
                !(aggro&&FLoActive(slot.plo)&&GNearestSpawnSeatXY(PosLoWorld(slot.plo),pos)<=kAggroFar))
                ReleaseSlot(sp, slot, 0, false);
        }
    }
}

// orig 0x00173E78: a free slot whose wait is over (the longest waiting), else the occupied one whose guard is the
// oldest (4 s at least, D_002BE5E0), not ploExcept
SLOT* PslotChoose(SPAWNER& sp, const LO* ploExcept, const LO* ploExcept2 = nullptr, bool aggro=false)
{
    if(aggro){
        SLOT* best=nullptr;
        for(SLOT& slot:sp.aslot)
            if(!slot.plo&&slot.tAggroReady<=g_clock.t&&(!best||slot.tAggroReady<best->tAggroReady))best=&slot;
        return best;
    }
    float t4 = g_clock.t - 4.0f;
    float t8 = g_clock.t;
    SLOT* pBest = nullptr;
    for (SLOT& slot : sp.aslot)
    {
        if (slot.plo)
        {
            if (slot.plo == ploExcept || slot.plo == ploExcept2) continue;
            if (pBest && !pBest->plo) continue;
            if (t4 <= slot.tTime) continue;
            t4 = slot.tTime;
        }
        else
        {
            if (t8 <= slot.tWait) continue;
            t8 = slot.tWait;
        }
        pBest = &slot;
    }
    return pBest;
}

// orig 0x00173F18: the nearest source 1500 away whose points are all hidden from the camera
SOURCE* PsrcChoose(SPAWNER& sp, const glm::vec3& pos, const CM& cam, int iSeat,
                   glm::vec3* ppos, glm::mat3* pmat, int* pfFlip, bool aggro=false)
{
    *pfFlip = 0;
    CollectOccluders();  // (0x1B44D8)
    float sSmallest = 3.4028235e38f;
    for (LO* p : sp.aproxy) sSmallest = std::min(sSmallest, p->sRadius);
    if (static const bool s_f = std::getenv("SLY2N_SPAWNDEBUG") && std::atoi(std::getenv("SLY2N_SPAWNDEBUG")) >= 3; s_f)
        for (LO* p : sp.aproxy) std::fprintf(stderr, "   proxy %d (cid 0x%X) radius %.0f\n", p->oid, p->Cid(), p->sRadius);
    // Avoid selecting a source which cannot supply a legal guard row.
    // Shared sources must be safe for the largest eligible enemy category.
    float dynamicNear=0.f;
    if(aggro)for(LO* proxy:sp.aproxy)
        if(LO* row=PloAggroProxyRow(proxy))dynamicNear=std::max(dynamicNear,GAggroNear(row));
    float sBest = aggro?kAggroFar:3.4028235e38f;
    SOURCE* psrcBest = nullptr;
    for (SOURCE& src : sp.asrc)
    {
        if (src.fBusy || g_clock.t < (aggro?src.tAggroUntil:src.tUntil)) continue;
        if (!src.plo || !src.plo->fInWorld) continue;
        float near=1500.f;
        if(aggro){
            if(src.kind==0){
                LO* row=PloAggroProxyRow(src.plo);
                if(!row)continue;
                near=GAggroNear(row);
            }else{
                if(dynamicNear==0.f)continue;
                near=dynamicNear;
            }
        }
        // (debug: SLY2N_SPAWNSKIP=,oid,: those sources never chosen)
        if (static const char* s_sz = std::getenv("SLY2N_SPAWNSKIP"); s_sz && std::strstr(s_sz, ("," + std::to_string(src.oid) + ",").c_str())) continue;
        if (src.kind == 1)
        {
            // a path: Sly 3's points (orig3 0x198A50 at the start: every 1000 along the path from 0, (int)(length * 0.001)
            // of them, those outside its off-region spans 0x2320A0; each with the path's direction 0x22E330, the
            // source's +0x14 / +0x18), the nearest 1500 away whose spawn points are all hidden, facing along the path
            // (away from the camera's view: flipped when the path runs towards it). Sly 2 (0x173F18) drew a point
            // every 200 at random; the turf war's hub spawner 93224 found spots Sly 3 never has.
            const CRV* pcrv = PcrvFromLo(src.plo);
            if (!pcrv) continue;
            const PATHREC& rec = Pathrec(src.plo, pcrv);
            const float stride=aggro?500.f:1000.f;
            const int c = aggro?static_cast<int>(SLengthCrv(pcrv)/stride):static_cast<int>(SLengthCrv(pcrv)*.001f);
            for (int j = 0; j < c; ++j)
            {
                const float sAlong = stride * static_cast<float>(j);
                if (FInPathSpan(rec, sAlong)) continue;
                glm::vec3 posCand(0.0f), dir(1.0f, 0.0f, 0.0f);
                EvalCrvS(pcrv, sAlong, &posCand, &dir);
                if (static const bool s_f4 = std::getenv("SLY2N_SPAWNDEBUG") && std::atoi(std::getenv("SLY2N_SPAWNDEBUG")) >= 4; s_f4)
                    std::fprintf(stderr, "   path %d point %d at %.0f %.0f %.0f dir %.3f %.3f %.3f\n", src.oid, j, posCand.x, posCand.y, posCand.z, dir.x, dir.y, dir.z);
                const float s = DistXY(pos, posCand);
                if (s < near || sBest < s ||
                    (FSpawnSplit() && GNearestSpawnSeatXY(posCand,pos)<near)) continue;
                const bool fOpposite = glm::dot(cam.mat[0], dir) < 0.0f;
                if (!fOpposite) dir = -dir;
                const float rad = std::atan2(dir.y, dir.x);
                const glm::mat3 mat = glm::mat3(std::cos(rad), std::sin(rad), 0.0f, -std::sin(rad), std::cos(rad), 0.0f, 0.0f, 0.0f, 1.0f);
                bool f = !aggro || FAggroSpawnPoints(sp,posCand,mat,near);
                if(!aggro)for (const glm::vec3& d : sp.apos)
                    if (!NHidden(sp,cam,posCand + mat * d,sSmallest,iSeat)) { f = false; break; }
                if (!f) continue;
                sBest = s;
                psrcBest = &src;
                *pfFlip = fOpposite;
                *ppos = posCand;
                *pmat = mat;
            }
            continue;
        }
        if (src.kind != 0 && src.kind != 2) continue;
        const float sRadius = src.kind == 0 ? src.plo->sRadius : sSmallest;
        const glm::vec3 posCand = PosLoWorld(src.plo);
        const glm::mat3 mat = glm::mat3(src.plo->Cid() >= 0 && FCidDerivedFrom(src.plo->Cid(), S3CID(3)) ? static_cast<LOX*>(src.plo)->mat : glm::mat4(1.0f));
        const float s = DistXY(pos, posCand);
        if (s < near || sBest < s ||
                    (FSpawnSplit() && GNearestSpawnSeatXY(posCand,pos)<near)) continue;
        bool f = !aggro || FAggroSpawnPoints(sp,posCand,mat,near);
        if(!aggro)for (const glm::vec3& d : sp.apos)
            if (!NHidden(sp,cam,posCand + mat * d,sRadius,iSeat)) { f = false; break; }
        if (!f) continue;
        sBest = s;
        psrcBest = &src;
        *ppos = posCand;
        *pmat = mat;
    }
    return psrcBest;
}

// orig 0x00174490: the guard of the source (kind 0: its proxy's instance; 2: one of the spawner's proxies put there)
LO* PloSpawn(SPAWNER& sp, SOURCE* psrc, const glm::vec3& pos, const glm::mat3& mat, int fFlip, bool aggro=false)
{
    LO* plo = nullptr;
    if (psrc->kind == 0){
        if(!aggro)plo=PloAttachProxy(g_psw,psrc->plo,2);
        else if(LO* row=PloAggroProxyRow(psrc->plo);row&&FAggroSpawnPoints(sp,pos,mat,GAggroNear(row)))
            plo=PloAttachProxy(g_psw,psrc->plo,3);
    }
    else
    {
        // the place dropped onto the ground (0x173610, D_002BE5F0), the proxies in the game's random order
        // (NRandInRange 0x11D3F8 (orig3 0x11E8F0 (0, n - 1) = NRandom() % n): each swapped with one at random)
        glm::vec3 posGround = pos;
        const bool grounded=FDropOnGround(&posGround, 100.0f, -350.0f, true);
        if(aggro&&!grounded)return nullptr;
        std::vector<LO*> a = sp.aproxy;
        const int n = static_cast<int>(a.size());
        for (int j = 0; j < n; ++j) std::swap(a[static_cast<size_t>(j)], a[static_cast<size_t>(NRandom() % n)]);
        // (test aid: SLY2N_SPAWNFIRST="oid[,oid..]": those proxies tried first, in that order, so a comparison with
        // the reference can start with the same guards when the two games' random states differ)
        if (static const char* s_sz = std::getenv("SLY2N_SPAWNFIRST"); s_sz)
            for (const char* q = s_sz; q && *q; q = std::strchr(q, ',') ? std::strchr(q, ',') + 1 : nullptr)
            {
                const OID oid = std::atoi(q);
                auto it = std::find_if(a.begin(), a.end(), [&](LO* p) { return p->oid == oid; });
                if (it != a.end()) std::rotate(a.begin(), it, it + 1);
            }
        const glm::vec3& pos = posGround;
        for (LO* p : a)
        {
            if(aggro){
                LO* row=PloAggroProxyRow(p);
                if(!row||!FAggroSpawnPoints(sp,pos,mat,GAggroNear(row)))continue;
            }
            // vt slots 30 / 29 by the proxy's class (the proxies are ALOs or LOXes: a static_cast to LOX wrote over an
            // ALO's record list (worlds 14 / 32), the physics port)
            if (ALO* pa = dynamic_cast<ALO*>(p))
            {
                // (orig3 0x199D48: the position (vt slot 34) before the rotation (35))
                SetAloPos(pa, pos);       // 0x1F40A0
                SetAloRotation(pa, mat);  // 0x1F42E0
            }
            else if (LOX* px = dynamic_cast<LOX*>(p))
            {
                px->mat = glm::mat4(mat);
                px->mat[3] = glm::vec4(pos, 1.0f);
            }
            plo = PloAttachProxy(g_psw, p, aggro?3:2);
            if (std::getenv("SLY2N_SPAWNDEBUG")) std::fprintf(stderr, "  proxy %d -> %d\n", p->oid, plo ? plo->oid : -1);
            if (plo) break;
        }
        if (psrc->kind == 1 && plo)
        {
            // a path's guard: its walk along it (the list's move, in the found direction) as its patrol, its reactions
            // told (-1, then 1: the patrol)
            if (auto* pl = dynamic_cast<CMDLIST*>(psrc->plist))
                if (CMD* pc = pl->PcmdFirst()) pc->n8 = fFlip;
            if (GUARD* pg = PguardFromLo(plo))
            {
                pg->pcmdlistPatrol = dynamic_cast<CMDLIST*>(psrc->plist);
                if (auto* pj = static_cast<JOBREACT*>(PjobFind(pg, 0x9C)))
                {
                    AIMSG m;
                    m.k = -1;
                    pj->React(m);
                    m.k = 1;
                    pj->React(m);
                }
            }
        }
    }
    if (plo)
        if (GUARD* pg = PguardFromLo(plo)) pg->n1000 = 1;  // (+0x1000: placed by a spawner)
    return plo;
}

// orig 0x00173A68 (vt slot 16)
void UpdateSpawner(LO* p)
{
    if (g_fSpawnersPaused) return;
    if (p->tNextUpdate <= g_clock.t) HandleLoSpliceEvent(p, 1, true, 0, nullptr);
    SPAWNER& sp = Spawner(p);
    const bool fSplit=FSpawnSplit();
    const bool aggro=FDebugGlobalAggro3();
    // Wait for both cameras before any aggressive spawn in split.
    if(aggro&&split3::FFreeRoam()&&!fSplit)return;
    // In solo (and the original minigames), preserve the original safehouse
    // rule. In free roam, one player's location must not disable the other.
    if (!fSplit)
        if (LO* pme=PloPoCurrent(g_psw); pme && FCidDerivedFrom(pme->Cid(),0x45))
        {
            for (SLOT& slot:sp.aslot) if(slot.plo) ReleaseSlot(sp,slot,0,false);
            return;
        }
    const glm::vec3 center=PosCenter();
    CheckSlots(sp,center,aggro);
    if (g_clock.t < sp.tNext) return;
    sp.tNext=g_clock.t+(aggro?.65f:1.f);
    const bool full=sp.cUsed>=static_cast<int>(sp.aslot.size());
    if(aggro&&full)return;
    // Each seat uses its own center, camera, pursuit mode and movement
    // threshold. The native source and slot pools stay shared/limited.
    LO* players[2]={(fSplit||aggro)?PloSpawnSeat(0):PloPoCurrent(g_psw),fSplit?PloSpawnSeat(1):nullptr};
    TARGETREC* pursuits[2]={nullptr,nullptr};
    const LO* except[2]={nullptr,nullptr};
    for(int i=0;i<(fSplit?2:1);++i)
        if(players[i])
            if(TARGETREC* t=PtargetrecFind(players[i]);t&&!t->apguard.empty())
            {
                pursuits[i]=t;
                if(t->apguard.size()==1&&t->apguard[0]) except[i]=t->apguard[0]->palo;
            }
    SLOT* pslot=nullptr;
    SOURCE* psrc=nullptr;
    TARGETREC* ptrec=nullptr;
    glm::vec3 posSpawn(0.f),pos(0.f);
    glm::mat3 matSpawn(1.f);
    int fFlip=0,iSeat=0;
    const CM* cam=&g_cm;
    for(int attempt=0;attempt<(fSplit?2:1);++attempt)
    {
        const int i=fSplit?(sp.iNextSeat+attempt)%2:0;
        if((fSplit||aggro)&&!players[i]) continue;
        const glm::vec3 q=players[i]?PosLoWorld(players[i]):center;
        const glm::vec3& prev=i==0?sp.posLast:sp.posLastExtra;
        if(!aggro&&full && (!fSplit||sp.afSpawned[i]) && DistXY(q,prev)<300.f) continue;
        TARGETREC* t=pursuits[i];
        if(!aggro&&t && (sp.nMode==0 || (sp.nMode==1 && 2.f<g_clock.t-t->t0))) continue;
        SLOT* slot=PslotChoose(sp,except[i],fSplit?except[1-i]:nullptr,aggro);
        if(!slot) continue;
        const CM& view=fSplit?split3::CmView(i):g_cm;
        if(std::getenv("SLY2N_SPAWNDEBUG"))
        {
            int cIn=0;
            for(const SOURCE& src:sp.asrc) cIn+=src.plo&&src.plo->fInWorld;
            std::fprintf(stderr,"spawner %d: seat=%d t=%.3f slot=1 sources=%d player=%.0f %.0f camera=%.0f %.0f %.0f\n",
                p->oid,i+1,g_clock.t,cIn,q.x,q.y,view.pos.x,view.pos.y,view.pos.z);
        }
        SOURCE* src=PsrcChoose(sp,q,view,i,&posSpawn,&matSpawn,&fFlip,aggro);
        if(!src) continue;
        pslot=slot;psrc=src;ptrec=t;pos=q;iSeat=i;cam=&view;
        break;
    }
    if(!psrc||!pslot) return;
    // Keep solo's original last-position timing. In split this is recorded
    // only after a successful spawn so a failed proxy can be retried.
    if(!fSplit) sp.posLast=pos;
    if (pslot->plo) ReleaseSlot(sp, *pslot, 0, true);  // (an occupied slot taken over: its guard removed)
    LO* plo = PloSpawn(sp, psrc, posSpawn, matSpawn, fFlip,aggro);
    if (!plo) return;
    if(fSplit)
    {
        (iSeat==0?sp.posLast:sp.posLastExtra)=pos;
        sp.afSpawned[iSeat]=true;
        sp.iNextSeat=1-iSeat;
    }
    if (FCidDerivedFrom(plo->Cid(), S3CID(0x30)))
        FadeInSpawnedAlo3(static_cast<ALO*>(plo));
    else
        AddLo(g_psw, plo);
    if (ptrec)
        if (GUARD* pg = PguardFromLo(plo))
            if (pg->pdet)
                if (DETENTRY* pe = PdetentryFind(pg->pdet, ptrec->plo)) SetDetentryState(pg->pdet, pe, 2);  // (0x154038)
    if (std::getenv("SLY2N_SPAWNDEBUG"))
        std::fprintf(stderr, "spawner %d: guard %d (cid 0x%X) from source %d kind %d at %.0f %.0f %.0f, t %.2f flip %d facing %.3f %.3f cam %.3f %.3f %.3f\n", p->oid, plo->oid,
                     plo->Cid(), psrc->oid, psrc->kind, posSpawn.x, posSpawn.y, posSpawn.z, g_clock.t, fFlip, matSpawn[0].x, matSpawn[0].y,
                     cam->mat[0].x, cam->mat[0].y, cam->mat[0].z);
    pslot->plo = plo;
    // (orig3 0x199D48's end: the spawner as the guard's listener, 0x13BD00; its slot 5 0x199F80: the message 1 (out of the
    // world) or 3 from a step guard (0x3A) frees the guard's slot, 0x1990D0 / 0x199118(k 2))
    if (static const bool s_fPoll = std::getenv("SLY3_SPAWNPOLL") != nullptr; !s_fPoll)
        AddLoListener(plo, &sp, [p, plo](int msgk, void*) {
            if (msgk != 1 && msgk != 3) return;
            if (!FCidDerivedFrom(plo->Cid(), S3CID(0x38))) return;
            auto it = s_mpspawner.find(p);
            if (it == s_mpspawner.end()) return;
            for (SLOT& slot : it->second.aslot)
                if (slot.plo == plo)
                {
                    if (std::getenv("SLY2N_SPAWNDEBUG")) std::fprintf(stderr, "spawner %d: guard %d's message %d frees its slot, t %.2f\n", p->oid, plo->oid, msgk, g_clock.t);
                    ReleaseSlot(it->second, slot, 2, false);
                    return;
                }
        });
    pslot->pproxy = PproxyOfInstance(plo);
    pslot->tTime = g_clock.t;
    pslot->psrc = psrc;
    ++sp.cUsed;
    psrc->fBusy = true;
    sp.tNext = std::max(sp.tNext, g_clock.t + (aggro?std::min(sp.dtDelay,1.f):sp.dtDelay));
    if(aggro)std::printf("global aggro: spawner %d slot %d/%zu filled, actor %d\n",p->oid,sp.cUsed,sp.aslot.size(),plo->oid);  // (Sly 3: +0x98, 2.5 in the data seen)
    CRef ref;
    ref.SetBasic(plo);
    HandleLoSpliceEvent(p, 0x1C, false, 1, &ref);  // its script: the new guard (orig3 0x1992D8: vt slot 3 with 0x1C; Sly 2 0x19)
}

struct INITSPAWNER
{
    INITSPAWNER()
    {
        RegisterLoUpdate(0x173A68, UpdateSpawner);
        // the load's setters 1324..1326 (sources of kinds 0 / 1 / 2), 1328 (the proxies), 1333 (the points)
        RegisterObjectSetter(1324, [](LO* plo, const CRef& r) { if (Spawner(plo).asrc.size() < 0x80) Spawner(plo).asrc.push_back(SOURCE{0, r.m_n}); });
        RegisterObjectSetter(1325, [](LO* plo, const CRef& r) { if (Spawner(plo).asrc.size() < 0x80) Spawner(plo).asrc.push_back(SOURCE{1, r.m_n}); });
        RegisterObjectSetter(1326, [](LO* plo, const CRef& r) { if (Spawner(plo).asrc.size() < 0x80) Spawner(plo).asrc.push_back(SOURCE{2, r.m_n}); });
        RegisterObjectSetter(1328, [](LO* plo, const CRef& r) { if (Spawner(plo).aoidProxy.size() < 8) Spawner(plo).aoidProxy.push_back(r.m_n); });
        RegisterObjectSetter(1333, [](LO* plo, const CRef& r) { if (Spawner(plo).apos.size() < 16) Spawner(plo).apos.push_back(r.GetVector()); });
    }
} s_initspawner;
}

// orig: 0x001746B8 (slot 12): after the base OnRemove, remove every occupied
// guard slot and release its source. Keep the slots and sources for a later add.
void OnRemoveSpawner(LO* plo)
{
    const auto it = s_mpspawner.find(plo);
    if (it == s_mpspawner.end()) return;  // the original's slot array can still be null
    SPAWNER& sp = it->second;
    for (SLOT& slot : sp.aslot)
        if (slot.plo) ReleaseSlot(sp, slot, 0, false);
}

// orig 0x001733F8 (vt slot 15, after the base): the sources' objects (kind 1: a 0x71 list moving along the path,
// 0x170C50), the slots
void StartSpawner(SW* psw, LO* plo)
{
    SPAWNER& sp = Spawner(plo);
    sp.sPlanar = G(plo, 0x80, 5500.0f);
    sp.sCameraMax = G(plo, 0xA8, 3.4028235e38f);  // (Sly 3 option 1504, no Sly 2 twin: stored at Sly 3's offset)
    sp.dtDelay = G(plo, 0x98, 2.5f);
    sp.fEdge = N(plo, 0x84, 1);
    sp.fRange = N(plo, 0x88, 1);
    sp.fOcclusion = N(plo, 0x8C, 1);
    sp.dtWaitFar = G(plo, 0xA0, 30.0f);
    sp.dtUntilFar = G(plo, 0xA4, 50.0f);
    sp.nMode = N(plo, 0xAC, 0);
    sp.aslot.assign(static_cast<size_t>(std::max(0, N(plo, 0x5C, 0))), SLOT{});
    sp.posLastExtra=glm::vec3(0.f);
    sp.afSpawned[0]=sp.afSpawned[1]=false;
    sp.iNextSeat=0;
    for (SOURCE& src : sp.asrc)
    {
        src.plo = PloFindSwObjectByOid(psw, src.oid);  // (0x15E938 kind 5)
        if (src.kind != 1) continue;
        // a path source: a command list (0x13E3C8(0x71, 0, 0x2CB, -1); orig3 0x150690(0x86, 0, 0x322, -1), in the world) of one move along the path
        // {n8 1, nC -1} (0x170C50: op 6)
        if (auto* pl = static_cast<CMDLIST*>(PloNew(S3CID(0x71), psw, nullptr, 0x322, -1)))
        {
            if (CMD* pc = PcmdAppend(pl, 6, src.oid))
            {
                pc->n8 = 1;
                pc->nC = -1;
            }
            src.plist = pl;
        }
    }
    if (std::getenv("SLY2N_SPAWNDEBUG"))
        std::fprintf(stderr, "spawner %d: %zu sources, %zu proxies, %zu points, %zu slots, mode %d, camera range %g, delay %g\n", plo->oid, sp.asrc.size(),
                     sp.aoidProxy.size(), sp.apos.size(), sp.aslot.size(), sp.nMode, sp.sCameraMax, sp.dtDelay);
    sp.aproxy.clear();
    for (OID oid : sp.aoidProxy)
        if (std::getenv("SLY2N_SPAWNDEBUG") && !PloFindSwObjectByOid(psw, oid)) std::fprintf(stderr, "spawner %d: proxy %d not found\n", plo->oid, oid);
        else if (LO* p = PloFindSwObjectByOid(psw, oid))
        {
            sp.aproxy.push_back(p);
            if (std::getenv("SLY2N_SPAWNDEBUG")) std::fprintf(stderr, "spawner %d: proxy %d (cid 0x%X)\n", plo->oid, oid, p->Cid());
        }
}

void ResetSpawners()
{
    s_mpspawner.clear();
    s_mppathrec.clear();
}

// orig 0x001EA3B0 on a path's AI record (0x1E9C30 at its +0x180): the off-region span containing g (for the guards'
// path steps, 0x17ECF0), false when none
// orig 0x0014C9F8 with k 0: the union of two sorted span lists (at most cMax)
std::vector<std::pair<float, float>> UnionSpans(const std::vector<std::pair<float, float>>& a1,
                                                const std::vector<std::pair<float, float>>& a2, size_t cMax)
{
    std::vector<std::pair<float, float>> out;
    size_t j1 = 0, j2 = 0;
    int i1 = 0, i2 = 0;
    bool fPrev = false;
    float gIn = 0.0f;
    auto at = [](const std::pair<float, float>& p, int i) { return i ? p.second : p.first; };
    while (j1 < a1.size() || j2 < a2.size())
    {
        const float g1 = j1 < a1.size() ? at(a1[j1], i1) : FLT_MAX;
        const float g2 = j2 < a2.size() ? at(a2[j2], i2) : FLT_MAX;
        float g;
        if (g1 <= g2)
        {
            g = g1;
            i1 = 1 - i1;
            if (i1 == 0) ++j1;
        }
        else
        {
            g = g2;
            i2 = 1 - i2;
            if (i2 == 0) ++j2;
        }
        const bool fIn = 1 <= i1 + i2;
        if (fIn != fPrev)
        {
            if (fIn) gIn = g;
            else
            {
                if (out.size() >= cMax + 1) break;
                out.emplace_back(gIn, g);
            }
        }
        fPrev = fIn;
    }
    if (out.size() > cMax) out.resize(cMax);
    return out;
}

// orig 0x001EA000: when a region under the path changed (its polygons: +0x114 past the record's +0x98), the spans
// inside the polygons met along the path (sampled every 50) joined to the loaded spans
void UpdatePathrec(PATHREC& rec, const CRV* pcrv)
{
    size_t k = 0;
    for (; k < rec.apreg.size(); ++k)
        if (rec.n98 < rec.apreg[k]->nStamp) break;
    if (k >= rec.apreg.size()) return;
    std::vector<std::pair<float, float>> aseg;
    const float tStart = pcrv->as.empty() ? 0.0f : pcrv->as.front();  // 0x1E6620
    const float tEnd = SLengthCrv(pcrv);                               // 0x1E6648
    for (float t = tStart; t < tEnd; t += 50.0f)
    {
        glm::vec3 pos;
        EvalCrvS(pcrv, t, &pos, nullptr);
        if (NAVPOLY* pp = PpolyAtPoint(pos))
        {
            CRV* pc = const_cast<CRV*>(pcrv);
            const int fSave = pc->fClosed;
            pc->fClosed = 0;
            float segStart = 0.0f, segEnd = 0.0f;
            if (NNavPathLeavesPoly(pp, pcrv, false, &segStart, t) == 3) segStart = tStart;
            if (NNavPathLeavesPoly(pp, pcrv, true, &segEnd, t) == 3) segEnd = tEnd;
            pc->fClosed = fSave;
            // (the spans it overlaps replaced; one beginning before it extended)
            size_t i = aseg.size();
            bool fNew = true;
            while (i > 0)
            {
                if (aseg[i - 1].second < segStart) break;
                --i;
                if (aseg[i].first < segStart)
                {
                    fNew = false;
                    break;
                }
            }
            size_t c = i + 1;
            if (c >= 17) c = i;
            if (i >= aseg.size()) aseg.resize(i + 1);
            if (fNew) aseg[i].first = segStart;
            aseg[i].second = segEnd;
            aseg.resize(c);
            t = segEnd;
        }
    }
    std::vector<std::pair<float, float>> a = UnionSpans(aseg, rec.aseg, 0x10);
    if (a.size() >= 2 && pcrv->fClosed && a[0].first == tStart && a.back().second == tEnd)
    {
        const float gA = a.back().first - tEnd, gB = a[0].second + tEnd;
        a[0].first = gA;
        a.back().second = gB;
    }
    rec.aseg10 = a;
    rec.n98 = NNextNavStamp();
    if (std::getenv("SLY2N_SPAWNDEBUG"))
    {
        std::fprintf(stderr, "path update: %zu spans", a.size());
        for (const auto& seg : a) std::fprintf(stderr, " (%.1f %.1f)", seg.first, seg.second);
        std::fprintf(stderr, "\n");
    }
}

// orig 0x001EA000 on a path's record (the guards' path step 0x17ECF0, before 0x1EA3B0)
void UpdatePathSpans(LO* ploPath, const CRV* pcrv)
{
    if (!ploPath || !pcrv) return;
    UpdatePathrec(Pathrec(ploPath, pcrv), pcrv);
}

bool FPathSpanAt(LO* ploPath, const CRV* pcrv, float g, float* pgMin, float* pgMax)
{
    if (!ploPath || !pcrv) return false;
    for (const auto& seg : Pathrec(ploPath, pcrv).aseg10)
        if (seg.first <= g && g <= seg.second)
        {
            *pgMin = seg.first;
            *pgMax = seg.second;
            return true;
        }
    return false;
}

// orig 0x001B44D8 for the other callers (the boss's aim 0x155FB0): the occluders, collected now
const std::vector<SOE*>& ApsoeOccluders()
{
    CollectOccluders();
    return s_apsoeOcclude;
}
