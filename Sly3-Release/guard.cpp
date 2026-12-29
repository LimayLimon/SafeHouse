// The guards and NPCs (class 0x38 family): their per-frame update, state mask, kind table, targets and detector.
// See guard.h. Reference: Sly2-Reference/Sly2-Release/game/m_205E70.cpp, m_205E70_p3.cpp, m_20B840_p3.cpp (the watchers),
// m_203948_p3.cpp / m_2040F8.cpp (STEP's update and heading), m_14F030_p3.cpp / m_153FF8_p3.cpp (the detector).

#include "pcguest3.h"
#include "debugmenu.h"
#include "guard.h"
#include "aicarm3.h"
#include "airide3.h"
#include "game/sly3.h"
#include "game/task3.h"
#include "game/scptgame3.h"
#include "worldglobals.h"
#include "transition.h"
#include "pocket.h"
#include "po.h"
#include "aipursuit.h"

#include "activate.h"
#include "actanim.h"
#include "aijobs.h"
#include "animfind.h"
#include "asega.h"
#include "brx.h"
#include "bsp.h"
#include "clock.h"
#include "crv.h"
#include "detect.h"
#include "objmethod.h"
#include "ref.h"
#include "smrun.h"
#include "spliceobj.h"
#include "so.h"
#include "sw.h"
#include "task.h"
#include "update.h"
#include "xf.h"
#include "vecmat.h"
#include "stepphys.h"
#include "jt.h"

#include "cls.h"
#include "outfit3.h"
#include "gang.h"
#include "pe.h"
#include "sound.h"

#include <cfloat>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <memory>
#include <unordered_map>

glm::mat3 BuildRotateVectorsMatrix(const glm::vec3& vecA, const glm::vec3& vecB);  // mat.h (0x11BA08)
namespace
{
std::unordered_map<const LO*, std::unique_ptr<GUARD>>& Map()
{
    static std::unordered_map<const LO*, std::unique_ptr<GUARD>> s_map;
    WORLD_TABLE_LOCAL(s_map);   // (PC: moved aside while a kept world loads, worldglobals.h)
    return s_map;
}
std::vector<GUARD*>& ActiveGuards()
{
    static std::vector<GUARD*> guards;
    WORLD_TABLE_LOCAL(guards);   // (PC: moved aside while a kept world loads, worldglobals.h)
    return guards;
}
std::unordered_map<LO*, std::vector<LO*>>& GuardManagers()
{
    static std::unordered_map<LO*, std::vector<LO*>> managers;
    WORLD_TABLE_LOCAL(managers);   // (PC: moved aside while a kept world loads, worldglobals.h)
    return managers;
}
void TraceGuardLife(const GUARD* guard, const char* action)
{
    static const char* selected = std::getenv("SLY2N_GUARDLIFETRACE");
    if (!selected || (std::string(selected) != "all" && std::atoi(selected) != guard->palo->oid)) return;
    std::printf("guard life: t %.9g oid %d clone %d %s inworld %d active %d kind %d mode %d locks %d since %.9g live %zu\n",
                g_clock.t, guard->palo->oid, guard->palo->iclone, action, guard->palo->fInWorld,
                FLoActive(guard->palo), guard->palo->st, guard->n1000, guard->cActivationLocks,
                guard->tFF8, ActiveGuards().size());
}
constexpr float T_MODE_8 = 10.0f, T_MODE_34 = 30.0f, T_MODE_21 = 5.0f;  // D_002C3D40..48
constexpr float S_TARGET_NEAR = 1500.0f;               // D_002C3D04
const glm::vec3 AXIS_Z(0.0f, 0.0f, 1.0f);

glm::vec3 PosOf(const LO* plo) { return PosAi(plo); }

// the object record's world matrix (vt slot 31: ALO +0x60's +0x40)
glm::mat3 MatOf(const GUARD* pg)
{
    XF* pxf = pg->palo->apxfRef[2] ? pg->palo->apxfRef[2] : (pg->palo->axf.empty() ? nullptr : pg->palo->axf[0].get());
    return pxf ? glm::mat3(pxf->matWorld) : glm::mat3(1.0f);
}
}  // namespace

glm::vec3 PosAi(const LO* plo)
{
    if (plo && FCidDerivedFrom(plo->Cid(), S3CID(0x30)))
    {
        const ALO* palo = static_cast<const ALO*>(plo);
        if (palo->apxfRef[2]) return glm::vec3(palo->apxfRef[2]->matWorld[3]);
    }
    return plo ? PosLoWorld(plo) : glm::vec3(0.0f);
}

GUARD* PguardFromLo(LO* plo)
{
    auto it = Map().find(plo);
    return it == Map().end() ? nullptr : it->second.get();
}
bool FLoGuard(const LO* plo) { return plo && FCidDerivedFrom(plo->Cid(), S3CID(0x38)); }
GUARD* PguardNew(ALO* palo)
{
    auto& p = Map()[palo];
    p = std::make_unique<GUARD>();
    p->palo = palo;
    p->stack.pguard = p.get();
    p->move.pguard = p.get();
    p->watchA.pguard = p.get();
    p->watchB.pguard = p.get();
    return p.get();
}
void ResetEndedJobs();  // (aijob.cpp)
void ResetGuards()
{
    g_pguard3F = nullptr;  // orig: 0x20E068 clears the world's Carmelita (D_002DD648).
    ResetEndedJobs();  // (the ended jobs before their guards)
    ActiveGuards().clear();
    GuardManagers().clear();
    // Concurrent response controllers belong to their guards. Unlink them
    // while the world's transform records still exist, before clearing jobs.
    for (auto& [object, guard] : Map()) DeleteCtrl(&guard->pctrlF0C);
    Map().clear();  // release jobs/listeners before their detectors
    ResetGuardDetectors();
    ResetRide3();   // (the ride links' riders: airide3.h)
    extern ALO* g_paloLaunched;  // launcher.cpp (debug): the old world's thrown object is gone with it
    g_paloLaunched = nullptr;
    // the playable Carmelitas' player indices (aicarm3.h), before the load: a world started at a task whose script makes
    // her the character at once (SCPT 0x13 in the start's task activation, e.g. a turf war wave restarted from its
    // checkpoint) registers her during the load, which a reset after it (split3's world hook, before s3-ai round 18) lost:
    // her job ran with the pad but SteerCarm3 skipped her (no index), so she could aim and shoot but not walk
    ResetCarm3();
}
std::vector<GUARD*> ApguardAll()
{
    std::vector<GUARD*> a;
    for (auto& [plo, pg] : Map()) a.push_back(pg.get());
    return a;
}

// orig: 0x002079E0, after 0x1F3EA8 including child registration.
void OnGuardRegistered(LO* plo)
{
    GUARD* guard = PguardFromLo(plo);
    if (!guard) guard = PguardNew(static_cast<ALO*>(plo));
    auto& active = ActiveGuards();
    if (std::find(active.begin(), active.end(), guard) == active.end()) active.push_back(guard);
    guard->tFF8 = FLT_MAX;
    TraceGuardLife(guard, "register");
}

// orig: 0x002079A0, after 0x1F3E00 including child unregistration.
void OnGuardUnregistered(LO* plo)
{
    GUARD* guard = PguardFromLo(plo);
    if (!guard) guard = PguardNew(static_cast<ALO*>(plo));
    auto& active = ActiveGuards();
    active.erase(std::remove(active.begin(), active.end(), guard), active.end());
    guard->tFF8 = g_clock.t;
    TraceGuardLife(guard, "unregister");
}
const std::vector<GUARD*>& ApguardActive() { return ActiveGuards(); }
void ImportGuardActiveList(const std::vector<GUARD*>& guards) { ActiveGuards() = guards; }

// orig: 0x0020B438 / 0x0020B478. SetLoSt queues the root; it does not change the guard's AI state.
void LockGuardActivation(GUARD* guard)
{
    if (guard->cActivationLocks == 0) SetLoSt(g_psw, guard->palo, 1);
    ++guard->cActivationLocks;
    TraceGuardLife(guard, "lock");
}
// orig: 0x0020B478
void UnlockGuardActivation(GUARD* guard)
{
    if (--guard->cActivationLocks == 0) SetLoSt(g_psw, guard->palo, 0);
    TraceGuardLife(guard, "unlock");
}

// orig: 0x0020B500. The generic postload has already run 0x1A5C48. Capture the complete class list once.
void PostLoadGuardManager(LO* plo)
{
    const auto find = g_splicegame.pfnFindObjectsByClass;
    // orig3: 0x002572B8 passes the Sly 3 STEPGUARD 0x3A (Sly 2's 0x38 is PANDA_KING in Sly 3)
    const int count = find ? find(0x605, S3CID(0x38), nullptr, 0, nullptr) : 0;
    std::vector<BASIC*> found(count);
    if (find) find(0x405, S3CID(0x38), nullptr, count, found.data());
    auto& guards = GuardManagers()[plo];
    guards.clear();
    guards.reserve(count);
    for (BASIC* object : found) guards.push_back(static_cast<LO*>(object));
}
namespace
{
// orig: 0x0020B590. Inactive mode-1 guards return to their pool; mode-2 guards restart patrol.
void UpdateGuardManager(LO* plo)
{
    if (PFNUPDATE base = PfnUpdateOrig(0x1A5E28)) base(plo);
    const auto it = GuardManagers().find(plo);
    if (it == GuardManagers().end()) return;
    for (LO* object : it->second)
    {
        GUARD* guard = PguardFromLo(object);
        if (!guard || !object->fInWorld || !(g_clock.t - guard->tFF8 > 0.25f)) continue;
        TraceGuardLife(guard, "cleanup");
        switch (guard->n1000)
        {
        case 1: RemoveLo(g_psw, object); break;
        case 2:
            if (auto* job = static_cast<JOBREACT*>(PjobFind(guard, 0x9C)))
            {
                AIMSG message{};
                message.k = 1;
                job->React(message);
            }
            // orig: 0x00153FF8: reset state/time directly, without detector notifications.
            if (guard->pdet)
                for (DETENTRY& entry : guard->pdet->ae)
                {
                    entry.st = 0;
                    entry.t8 = g_clock.t;
                }
            break;
        default: break;
        }
        guard->tFF8 = FLT_MAX;
        TraceGuardLife(guard, "cleaned");
    }
}
struct INITGUARDMANAGER
{
    INITGUARDMANAGER() { RegisterLoUpdate(0x20B590, UpdateGuardManager); }
} s_initGuardManager;
}

// ---- the heading (STEP's) ----

// orig: 0x00204660
void SetGuardHeading(GUARD* pg, float rad) { SetStepPhysHeading(pg->palo, rad); }

glm::vec3 PosGuardProbe(const GUARD* pg)
{
    if (pg->fProbeRam) return glm::vec3(pg->posProbe);
    const STEPPHYS& s = St(pg);
    ALO* palo = pg->palo;
    if (s.isoeCustom >= 0 && size_t(s.isoeCustom) < palo->asoe.size())
    {
        const auto& apos = palo->asoe[s.isoeCustom].geomWorld.apos;
        if (s.iposProbe0 >= 0 && size_t(s.iposProbe0) < apos.size()) return apos[s.iposProbe0];
    }
    return PosAi(palo);
}
// orig: 0x00204740
float RadGuardHeading(GUARD* pg)
{
    const glm::mat3 m = MatOf(pg);
    return std::atan2(m[0][1], m[0][0]);
}

// orig: 0x00209818
void SetMoveHeading(MOVEREF* pm, float rad)
{
    if (pm->fHeadingLocked == 0) SetGuardHeading(pm->pguard, rad);
}

// ---- the state mask ----

// orig: 0x00209870 (then 0x1F1900: the reward giver's mode, pocket.cpp: no glow / pickpocket while alerted)
void SetGuardStateMask(GUARD* pg, uint64_t grf)
{
    pg->grfState = grf;
    UpdatePocketMode(pg->palo);  // 0x1F1900
}

// orig: 0x00204F78 for a guard (climb.cpp's PairActorWith): the guard and the nearest ancestor of the object with an
// attachment (the object when it is an ALO, else its parent) overlap (f: their contacts ignored) or not (0x133A38)
static void PairGuardWith(GUARD* pg, LO* plo, bool f)
{
    ALO* pso = nullptr;
    if (plo) pso = FIsLoDerivedFrom(plo, S3CID(0x30)) ? static_cast<ALO*>(plo) : plo->paloParent;
    while (pso && !Poxa(pso)) pso = pso->paloParent;
    OXA* poxa = Poxa(pg->palo);
    if (poxa && pso && Poxa(pso)) UpdateSwPox(poxa, Poxa(pso), f ? 1 : 2);
    MarkAloDirty(pg->palo);  // 0x1F4BF8
}

// orig: 0x0020B2A8 (the kind-2 player's landing on its related object, 0x20C2F8 state 3): the guard moves on it: a
// ladder (cid 0xB) 1 with its place along the ladder, a chair (0xD) 0 likewise, a bar (0x13 in state 3) 2, a 0x27 3;
// the guard and the object's attached ancestor overlap from then on (the arena's lip does not push a guard off its
// ladder); a ladder's place is the nearest to the guard's hands (+0xF90)
void AttachGuardMove(GUARD* pg, LO* plo, int n)
{
    pg->ploMove = plo;
    pg->nMoveKind = n;
    const bool fLadder = FIsLoDerivedFrom(plo, S3CID(0xB));
    if (fLadder || FIsLoDerivedFrom(plo, S3CID(0xD)))
    {
        pg->kMove = fLadder ? 1 : 0;
        if (const CRV* pcrv = PcrvFromLo(plo))
        {
            float s = 0.0f;
            // 0x1E6F60 from the hands (+0xF90) on a ladder, the guard on a chair
            const glm::vec3 posFrom = fLadder && pg->ploF90 ? PosLoWorld(pg->ploF90) : PosAi(pg->palo);
            NearestCrvAll(pcrv, posFrom, nullptr, nullptr, nullptr, &s, nullptr);
            pg->sMove = s;
        }
        PairGuardWith(pg, plo, true);
    }
    else if (FIsLoDerivedFrom(plo, S3CID(0x13)) && plo->U32Field(0, 0x124, 0) == 3)  // (+0x124: the bar's kind)
    {
        pg->kMove = 2;
        if (std::getenv("SLY2N_JOBPRINT"))
        {
            const glm::vec3 h = pg->ploF90 ? PosLoWorld(pg->ploF90) : glm::vec3(0.0f), b = PosLoWorld(plo), a = PosAi(pg->palo);
            std::fprintf(stderr, "guardbar: t %.3f guard %d on %d hands %d (%.1f %.1f %.1f) bar (%.1f %.1f %.1f) guard (%.1f %.1f %.1f)\n",
                         g_clock.t, pg->palo->oid, plo->oid, pg->ploF90 ? pg->ploF90->oid : -1, h.x, h.y, h.z, b.x, b.y, b.z, a.x, a.y, a.z);
        }
        PairGuardWith(pg, plo, true);
    }
    else if (FIsLoDerivedFrom(plo, S3CID(0x27)))
    {
        pg->kMove = 3;
        PairGuardWith(pg, plo, true);
    }
    else pg->ploMove = nullptr;
}

// orig: 0x0020B210 (the move's object let go: the pair undone, walking again)
void DetachGuardMove(GUARD* pg)
{
    if (0 <= pg->kMove && pg->kMove <= 3) PairGuardWith(pg, pg->ploMove, false);
    pg->ploMove = nullptr;
    pg->kMove = -1;
}

// orig: 0x00209890
void AddGuardState(GUARD* pg, int n)
{
    const uint64_t m = GrfStateBit(n);
    SetGuardStateMask(pg, pg->grfState | m);
    // orig3: 0x252E40 sends the Sly 3 state index (the scripts' numbers): the AI's Sly 2 index is translated
    // (guard3.cpp); a state with no Sly 3 index sends no event (a Sly 2 number would read as another Sly 3 state)
    const int n3 = IstateGuard3FromIstate2(n);
    if (n3 >= 0)
    {
        CRef aref[2];
        aref[0].SetS32(n3);
        aref[1].SetS32(-1);
        HandleLoSpliceEvent(pg->palo, 7, false, 2, aref);  // vt slot 3: (self, added state, removed state)
    }
    // Original 0x2C3D98: test the added bit after the script, even if it was already in the state mask.
    static constexpr int anStateEvent[2][2] = {{3, 20}, {12, 22}};
    for (const auto& entry : anStateEvent)
        if (m & GrfStateBit(entry[0]))
        {
            // orig3: 0x252E40's switch: Sly 3 state 3 (Sly 2's 3) broadcasts 0x14 and 0x12 (Sly 2's 12) 0x16 through
            // 0x1854C8 with the guard: the task scripts' "a guard is alerted" (v_interpol's caught). Sly 3's codes are
            // the same numbers; Code3FromCode2 has no row for them, so the copied call reached no Sly 3 task.
            if (FScripts3Active()) Broadcast3(entry[1], pg->palo);
            else BroadcastTaskEvent(g_psw, entry[1], pg->palo);
        }
}

// orig: 0x00209970
void RemoveGuardState(GUARD* pg, int n)
{
    SetGuardStateMask(pg, pg->grfState & ~GrfStateBit(n));
    const int n3 = IstateGuard3FromIstate2(n);  // (orig3 0x252FC0: Sly 3's index, as AddGuardState)
    if (n3 >= 0)
    {
        CRef aref[2];
        aref[0].SetS32(-1);
        aref[1].SetS32(n3);
        HandleLoSpliceEvent(pg->palo, 7, false, 2, aref);
    }
    // orig3: 0x252FC0's switch: Sly 3 state 3 going broadcasts 0x15, 0x12 (Sly 2's 12) 0x17 through 0x1854C8 with the
    // guard (the alert / sighting ended; Sly 2's 0x209970 sent nothing). The case 0x44 (vt slot 54 of the guard's
    // +0x168 when option 264 (+0x2F0) is 2, as 0x252E40's slot 56) is not ported: state 0x44 is only added by the Sly
    // 3 job 0xF1 (0x1353F0 / 0x135468), which has no native port, and the +0x168 object is not identified.
    if (FScripts3Active())
    {
        if (n == 3) Broadcast3(0x15, pg->palo);
        else if (n == 12) Broadcast3(0x17, pg->palo);
    }
}

// orig: 0x00209AD0
KINDE* PkindeBest(GUARD* pg, uint64_t mask)
{
    uint64_t m = 0;
    // (orig 0x30 indices; natively 64: Sly 3's playable Carmelita's states take Sly 2 indices 47..57 (guard3.cpp), which
    // stand for Sly 3 indices below 0x30 (her moves) or above (0x42). No other guard sets an index above 46, so for them
    // the lowest set index is the same.)
    for (int k = 0; k < 64; ++k)
    {
        m = GrfStateBit(k);
        if (mask & m) break;
    }
    int best = 0;
    KINDE* pbest = nullptr;
    for (KINDE& e : pg->akinde)
    {
        // orig 0x209A28: the number of bits of a when they are all in b
        const uint64_t x = e.mask & mask;
        int r = 0;
        if (x == e.mask)
            for (uint64_t y = x; y; y &= y - 1) ++r;
        if (r != 0 && (e.mask & m) != 0 && best < r)
        {
            best = r;
            pbest = &e;
        }
    }
    return pbest;
}

// orig: 0x00209278
void PlayKinde(KINDE* pe, GUARD* pg, int grf, float g)
{
    switch (pe->k)
    {
    case 0:
        if (pe->plo) ApplyAseg(static_cast<ASEG*>(pe->plo), pg->palo, g, 1.0f, grf, &pe->pasega);
        break;
    case 1:
        if (pe->plo) pe->psma = PsmaApplySm(static_cast<SM*>(pe->plo), pg->palo, -1, grf);  // orig 0x1F0198
        break;
    case 2:
        // the kind-2 player on the guard's +0xDB0 (0x20BF80)
        StartK2(pe->pk2, pg->palo, grf, &pg->k2play);
        pe->pvState = &pg->k2play;
        break;
    case 3:
        pe->pvState = &pg->k3play;
        StartK3(pe->pk3, pg->palo, grf, &pg->k3play);  // 0x20C948
        break;
    default: return;
    }
}

// orig: 0x00209360
void StopKinde(KINDE* pe)
{
    switch (pe->k)
    {
    case 0: RetractAsegaPp(&pe->pasega); break;  // 0x130B18 (and the handle released)
    case 2: if (pe->pvState) StopK2(static_cast<K2PLAY*>(pe->pvState)); break;  // 0x20C080
    case 3: if (pe->pvState) StopK3(static_cast<K3PLAY*>(pe->pvState)); break;  // 0x20CA48
    case 1:
        if (pe->psma)
        {
            RetractSma(pe->psma);
            pe->psma = nullptr;
        }
        break;
    default: break;
    }
}

// orig: 0x00209430
bool FKindeDone(const KINDE* pe)
{
    if (!pe) return true;
    switch (pe->k)
    {
    case 0: return !pe->pasega || FAsegaRetracted(pe->pasega);
    case 2: return !pe->pvState || FK2Done(static_cast<const K2PLAY*>(pe->pvState));  // 0x20C0D8
    case 3: return FK3Done(static_cast<const K3PLAY*>(pe->pvState));  // 0x20CA98
    case 1:
        if (!pe->psma) return true;
        if (FSmaRetracted(pe->psma)) return true;
        return !pe->psma->pasega;  // (+0x30 clear)
    default: return true;
    }
}

// orig: 0x00209130 (the 0x15E938 kind 4 find around the guard)
void ResolveKinde(KINDE* pe, GUARD* pg)
{
    if (pe->k == 3) { ResolveK3(pe->pk3, pg->palo); return; }  // 0x20C7E0
    if (pe->k == 2 && pe->pk2) return;
    LO* po = PloFindSwNearest(pg->palo, pe->oid);
    // (PC, split screen's teams: a copy of a guard made while the world runs (a second Carmelita) lacks the template's
    // ASEGs / SMs (they left the world at its start; a copy skips removed children): the template's, shared)
    LO* const ptmpl = pg->palo ? pg->palo->ploCloneOf : nullptr;
    if (ptmpl && (!po || (po != pg->palo && !FLoInParentChain(po, pg->palo) && FLoInParentChain(po, ptmpl) == false)))
        if (LO* pt = PloFindSwNearest(ptmpl, pe->oid)) po = pt;
    if (std::getenv("SLY3_KINDEPRINT") && ptmpl)
        std::printf("kinde: copy %d oid %d -> %d (cid 0x%X)%s\n", pg->palo->oid, pe->oid, po ? po->oid : -1, po ? po->Cid() : 0,
                    po && FLoInParentChain(po, ptmpl) ? " (template's)" : "");
    if (!po)
    {
        pe->k = -1;
        return;
    }
    if (FCidDerivedFrom(po->Cid(), S3CID(0x6D)) && po->Cid() == S3CID(0x6D))
    {
        bool f22 = false;
        for (const ASEGEV& ev : PasegdOf(static_cast<ASEG*>(po))->aaev[1])
            if (ev.kind == 11 && ev.an[0] == EVK2_TAKEOFF) f22 = true;  // orig3: 0x254C00 (0x136880(aseg, 0x3D))
        if (f22)
        {
            pe->k = 2;  // the kind-2 object (0x20C010 / 0x20BD78 / 0x20BD88)
            pe->pk2 = Pk2Resolve(pg, po);
            if (!pe->pk2) pe->k = -1;
            if (pe->grf == -1) pe->grf = 0;
        }
        else
        {
            pe->plo = po;
            pe->k = 0;
        }
    }
    else if (po->Cid() == S3CID(0x6F))
    {
        pe->k = 1;
        pe->plo = po;
        if (pe->grf == -1) pe->grf = 0;
    }
    else if (po->Cid() == S3CID(0x80))
    {
        pe->pk2 = Pk2Resolve(pg, po);
        pe->k = pe->pk2 ? 2 : -1;
        // Keep the resolved class-0x95 object for its navigation jump limits (PAL 0x259850).
        pe->plo = pe->pk2 ? po : nullptr;
        if (pe->grf == -1) pe->grf = 0;
    }
    else pe->k = -1;
}

// orig: 0x00209618 (0x204E38 / 0x204ED8: the root channel's velocity at the ASEGA's time, kinds 1 / 6)
void SteerByKinde(KINDE* pe, GUARD* pg)
{
    glm::vec4 vel(0.0f), rot(0.0f);
    auto root = [&](ASEGA* pasega, int k) {
        glm::vec4 v(0.0f);
        if (pasega && !FAsegaRetracted(pasega))
            if (const ASEGCHN* pchn = PchnFindAseg(pasega->paseg, pg->palo, k, true))
                if (pchn->ptrkp) pchn->ptrkp->Eval(nullptr, &v, pasega->t, pasega->svt);
        return v;
    };
    if (pe->k == 0) {
        vel = root(pe->pasega, 1);
        rot = root(pe->pasega, 6);
    }
    else if (pe->k == 1)
    {
        ASEGA* pasega = pe->psma ? pe->psma->pasega : nullptr;
        vel = root(pasega, 1);
        rot = root(pasega, 6);
    }
    else if (pe->k == 2 && pe->pvState)
    {
        // the kind-2 player's update, and outside the flight its animation's root velocity
        K2PLAY* pk = static_cast<K2PLAY*>(pe->pvState);
        UpdateK2(pk);
        // (a ballistic hop stays held by its constraint until state 4)
        if (!(pk->st == 1 || pk->st == 2 || pk->st == 4) && !(pk->st == 3 && pk->fBallistic)) vel = root(pk->pasega, 1);
    }
    else if (pe->k == 3 && pe->pvState)
        vel = static_cast<K3PLAY*>(pe->pvState)->vel;  // the original +0xE20 player's +0x10
    if (pg->pscaleFC4) vel *= pg->pscaleFC4->pxf->mat[0][0];
    if (static const bool s_f = std::getenv("SLY2N_STEERDEBUG") != nullptr; s_f)
    {
        const ASEGA* pa = pe->k == 0 ? pe->pasega : nullptr;
        // (the AI code: the heading (STEP's, the model's) and the position, to see the motion against the heading)
        const glm::vec3 posAi = PosAi(pg->palo);
        std::fprintf(stderr, "steer guard %d head %.2f/%.2f pos %.0f %.0f %.0f k %d aseg %d t %.3f chn1 %d chn6 %d vel %.1f %.1f %.1f\n",
                     pg->palo->oid, St(pg).radHeading, RadGuardHeading(pg), posAi.x, posAi.y, posAi.z, pe->k,
                     pa && pa->paseg ? pa->paseg->oid : -1, pa ? pa->t : -1.0f,
                     pa ? PchnFindAseg(pa->paseg, pg->palo, 1, true) != nullptr : -1,
                     pa ? PchnFindAseg(pa->paseg, pg->palo, 6, true) != nullptr : -1, vel.x, vel.y, vel.z);
    }
    St(pg).posTarget = rot;
    St(pg).vecVel = glm::vec3(vel) * -1.0f;
}

// ---- targets ----

// orig: 0x002087E8 / 0x002089F0 / 0x00208B38: target class-list membership.
bool FTargetClass(const std::vector<int>& classes, const LO* plo)
{
    for (int cid : classes)
        if (FCidDerivedFrom(plo->Cid(), cid)) return true;
    return false;
}

// orig: 0x00206EB0 (0x206D48 tests the five special guard families).
// orig3: 0x2513D0: Sly 3 renumbered the modes; the AI keeps Sly 2's numbers (callers: aihit, guardphys, gadget,
// carry), paired by their effects in 0x2514D8 / timeouts in 0x2517C0: Sly 2 8 / 13 = Sly 3 0xE / 0x10 (the half
// scale, 10 s), 14 = 0x16 (frozen: the clip's speed 0), 21 = 0x14 (the reaction kick, 5 s), 34 / 37 = 0xC / 0xF (30 s),
// 11 = 10 (the extractor's pull). Sly 3's class lists (Sly 3 class ids): 0xC / 0xF not class 0x3B (D_003498F8, one
// entry), 10 not 0x3B / 0x3C / 0x3D, 0x14 not 0x3D. (The block on the script job 0xD3's +0x48 is the native
// JOBSCRIPT's fFromReact.)
bool FGuardModeAllowed(GUARD* pg, int n)
{
    if (n == -1) return true;
    if (FGuardState(pg, 7)) return false;
    if (auto* job = dynamic_cast<JOBSCRIPT*>(PjobFind(pg, 0xA9)); job && job->fFromReact) return false;
    auto is = [&](int cid) { return FCidDerivedFrom(pg->palo->Cid(), cid); };
    switch (n)
    {
    case 8: case 13: case 14: return true;
    case 21: return !is(0x3D);
    case 34: case 37: return !is(0x3B);
    case 11: return !(is(0x3B) || is(0x3C) || is(0x3D));
    default: return false;
    }
}

// orig: 0x00207030: assign the new mode/time before ending the old effect and
// starting the new one. Repeated requests do not extend the timer.
void SetGuardMode(GUARD* pg, int n)
{
    if (static const bool s_fPrint = std::getenv("SLY2N_GUARDMODE") != nullptr; s_fPrint)  // (debug: every request)
        std::printf("guardmode: %d (%p) %d -> %d allowed %d frame t %.3f\n", pg->palo ? pg->palo->oid : -1, static_cast<void*>(pg), pg->nMode, n,
                    n == pg->nMode ? -1 : int(FGuardModeAllowed(pg, n)), g_clock.t);
    if (n == pg->nMode || !FGuardModeAllowed(pg, n)) return;
    const int old = pg->nMode;
    pg->nMode = n;
    pg->tMode = g_clock.t;
    switch (old)
    {
    case 8: case 13:
        // (orig3 0x2514D8: back to +0x11E0, the guard's own scale; Sly 2's 1)
        if (pg->pscaleFC4) SetCtrlPos(pg->pscaleFC4, glm::vec4(pg->gScale3, pg->gScale3, pg->gScale3, 0.0f));
        break;
    case 34: case 37:
        // (orig3 0x2514D8 0xC / 0xF: the guard's effect (+0x17C8) stopped (0x203030, vt slot 2). Sly 2's guard-vs-guard
        // targeting (class 0x38 pushed as a target, the special classes excluded) is not in Sly 3: gone.)
        if (pg->ppeMode3) StopTriggeredPe(pg->ppeMode3, pg->palo);
        pg->ppeMode3 = nullptr;
        break;
    case 14:
        if (auto* move = dynamic_cast<JOBMOVE*>(PjobFind(pg, 0x9D)))
            if (ASEGA* animation = PasegaOfKinde(move->pkinde))
                SetAsegaAsegSpeed(animation, animation->paseg->svt);
        break;
    case 21:
        if (auto* reaction = dynamic_cast<JOBREACT*>(PjobFind(pg, 0x9C)); reaction && reaction->msg.k == 18 &&
            reaction->msg.plo == PloPoCurrent(g_psw) && reaction->msg.g == FLT_MAX)
            reaction->NextReaction();
        break;
    }
    switch (n)
    {
    case 8: case 13:
        if (pg->pscaleFC4) SetCtrlPos(pg->pscaleFC4, glm::vec4(0.5f, 0.5f, 0.5f, 0.0f)); // D_002C3D30
        // (s3fix-ai2) orig3 0xE / 0x10: then the world's sound 0 started at the guard (0x2459F8(0) -> 0x244F08(.., guard))
        PsndStartSound(0, 1.0f, 0, pg->palo);
        break;
    case 34: case 37:
        // (s3fix-ai2) orig3 0xC / 0xF: Bentley's effect (D_0036B250 = Sly 2's D_002DD5BC, his part +0x19C0, oid 639)
        // started on the guard (0x1FE728(.., 1), vt slot 1, its +0x14 / +0x60 the guard: it follows him) until the mode
        // ends; no target classes in Sly 3
        if (BENTLEY* pb = PbentleyGlobal(); pb && pb->palo && !pg->ppeMode3)
            for (const auto& [ib, ppe] : pb->palo->apart)
                if (ib == (FN3_TAG | 0x19C0) && ppe)
                {
                    TriggerPe(ppe, pg->palo);
                    pg->ppeMode3 = ppe;
                    break;
                }
        break;
    case 14:
        if (auto* move = dynamic_cast<JOBMOVE*>(PjobFind(pg, 0x9D)))
            if (ASEGA* animation = PasegaOfKinde(move->pkinde)) SetAsegaAsegSpeed(animation, 0.0f);
        St(pg).vecVel = glm::vec3(0.0f);
        break;
    case 21:
        if (auto* reaction = dynamic_cast<JOBREACT*>(PjobFind(pg, 0x9C)))
            switch (reaction->msg.k)
            {
            case 1: case 2: case 3: case 4: case 12: case 16: case 17: case 18:
                reaction->NextReaction();
                break;
            }
        break;
    }
}


// Wolves and hopping vampires share class 0x3D. Identify the wolf by
// its resource group, with an episode-scoped fallback for streamed rows.
bool FGuardIgnoresCarmelita3(const LO* enemy, const LO* target)
{
    if (!enemy || !target || enemy->Cid()!=0x3D ||
        (target->Cid()!=sly3::CID_CARMELITA && !FCarmEnhancedPlayer3(target))) return false;
    auto wolfGroup=[](const LO* p){
        if(!g_psw||!p)return false;
        for(int i:{p->igrp,p->ichannel})
            if(i>=0&&size_t(i)<g_psw->awe.size() &&
               g_psw->awe[size_t(i)].StrName().find("npc_wolf")!=std::string::npos) return true;
        return false;
    };
    return wolfGroup(enemy)||wolfGroup(enemy->ploNsRow)||wolfGroup(enemy->ploCloneOf)||
           IepisodeCur()==sly3::EP_Holland;
}

// (0x20A408 PloGuardInterest: ainoise.cpp)

namespace
{
// orig: 0x0014B290 (class 0x3F's vt slot 88: the base's in its state 0x24, else +0x390 when in the world, else the
// detector's live entries by rank (a player 0, a guard of class 0x3A 1, others 2), then by distance (the current
// target's: -400 + 0.8 d, 0x2BD4B0))
LO* PloGuardTarget3F(GUARD* pg)
{
    if (pg->ploTarget && pg->ploTarget->fInWorld && !FGuardIgnoresCarmelita3(pg->palo,pg->ploTarget)) return pg->ploTarget;
    LO* best = nullptr;
    if (!pg->pdet) return nullptr;
    float sBest = FLT_MAX;  // (0x2A4EE8)
    int rankBest = 999;
    const glm::vec3 pos = PosOf(pg->palo);
    for (const DETENTRY& e : pg->pdet->ae)
    {
        LO* cand = e.plo;
        if (!e.st || !cand || !cand->fInWorld || FGuardIgnoresCarmelita3(pg->palo,cand)) continue;
        const int rank = (PloDebugEnhancedOriginal3(cand)||FCidDerivedFrom(cand->Cid(), S3CID(0x34))) ? 0 : FCidDerivedFrom(cand->Cid(), S3CID(0x3A)) ? 1 : 2;
        float d = glm::length(pos - PosOf(cand));
        if (cand == pg->plo38C) d = -400.0f + d * (0.8f + d * 0.0f);
        if (rank < rankBest || (rank == rankBest && d < sBest))
        {
            rankBest = rank;
            sBest = d;
            best = cand;
        }
    }
    return best;
}
LO* PloGuardTargetBase(GUARD* pg);
}  // namespace

// orig: 0x002082D0 (vt slot 88; class 0x3F's 0x14B290)
LO* PloGuardTarget(GUARD* pg)
{
    if(LO* target=PloDebugGlobalAggroTarget3(pg->palo))return target;
    if (pg->palo->pcls && pg->palo->pcls->PfnOrig(88) == 0x14B290 && !FGuardState(pg, 0x24)) return PloGuardTarget3F(pg);
    return PloGuardTargetBase(pg);
}

namespace
{
LO* PloGuardTargetBase(GUARD* pg)
{
    LO* cur = pg->ploTarget;
    if (cur && cur->fInWorld && !FGuardIgnoresCarmelita3(pg->palo,cur)) return cur;
    LO* best = nullptr;
    float bestDistance = FLT_MAX;
    if (!pg->pdet) return nullptr;
    const glm::vec3 pos = PosOf(pg->palo);
    for (const DETENTRY& e : pg->pdet->ae)
    {
        LO* cand = e.plo;
        if (!cand || FGuardIgnoresCarmelita3(pg->palo,cand)) continue;
        const bool guest=PloDebugEnhancedOriginal3(cand)!=nullptr;
        if(guest&&(pg->nMode==0x22||pg->nMode==0x25))continue;
        auto relationClass=[](LO* x){
            LO* prior=PloDebugEnhancedOriginal3(x);
            return prior?prior:x;
        };
        if (!e.st)
        {
            if (pg->nMode != 0x22 && pg->nMode != 0x25) continue;
            if (!FCidDerivedFrom(cand->Cid(), S3CID(0x38))) continue;
        }
        if (FTargetClass(pg->acid3AC, relationClass(cand))) continue;
        if (FTargetClass(pg->acid3C4, relationClass(cand))) return cand;
        float distance = glm::length(pos - PosOf(cand));
        if (cand == pg->plo38C) distance = -400.0f + distance * 0.8f;  // 0x2C3D70
        if (pg->nMode == 0x22 || pg->nMode == 0x25)
            if (FCidDerivedFrom(cand->Cid(), S3CID(0x38))) distance = -500.0f + distance * 0.8f;  // 0x2C3D80
        if (FTargetClass(pg->acid398, relationClass(cand)))
        {
            if (best && !FTargetClass(pg->acid398, relationClass(best)))
            {
                bestDistance = distance;
                best = cand;
                continue;
            }
        }
        else if (best && FTargetClass(pg->acid398, relationClass(best))) continue;
        if (distance < bestDistance)
        {
            bestDistance = distance;
            best = cand;
        }
    }
    return best;
}
}  // namespace

int GuardField3(const GUARD* pg, uint32_t ib, int nDefault)
{
    return pg && pg->palo ? static_cast<int>(pg->palo->U32Field(0, ib, static_cast<uint32_t>(nDefault))) : nDefault;
}

namespace
{
// orig3 0x257F28: charmed (Sly 3's modes 0xC / 0xF = the native (Sly 2) 0x22 / 0x25: SetGuardMode 0x2514D8 / 0x207030)
bool FGuardCharmed3(const GUARD* pg) { return pg->nMode == 0x22 || pg->nMode == 0x25; }
}  // namespace

// orig3: 0x002544E0
int KGuardRelation3(GUARD* pg, LO* plo)
{
    if (!plo || plo == pg->palo || FGuardIgnoresCarmelita3(pg->palo,plo)) return -1;
    if (FGuardCharmed3(pg))
    {
        if(PloDebugEnhancedOriginal3(plo))return 0; // the controlled guest is a player, not a fellow AI guard
        // a charmed guard fights the other guards (class 0x3A) that are not 0x3B's (0x251368: the table 0x3498F8 = {0x3B})
        if (FCidDerivedFrom(plo->Cid(), S3CID(0x38)) && !FCidDerivedFrom(plo->Cid(), S3CID(0x3B))) return 2;
        return 0;
    }
    // Preserve the authored class exclusions of the gang member that was
    // replaced, not those of the guest's NPC class.
    LO* relationClass=PloDebugEnhancedOriginal3(plo);
    if(!relationClass)relationClass=plo;
    if (FTargetClass(pg->acid3AC, relationClass)) return 0;   // +0x3B4 / +0x3B8 (Sly 2's +0x3A8: the excluded classes)
    if (FTargetClass(pg->acid3C4, relationClass)) return 3;   // +0x3CC / +0x3D0 (Sly 2's +0x3C0: the immediate ones)
    if (GuardField3(pg, 0x11B8)||PloDebugEnhancedOriginal3(plo)) return 2;          // option 509 (EOPID 382): always hostile
    if (!FCidDerivedFrom(plo->Cid(), S3CID(0x34))) return 2;
    // a disguised player (0x156D48) whom no guard pursues (its target record's guards, +0x1160 +0x28)
    if (FPlayerDisguised3(plo))
    {
        const TARGETREC* pt = PtargetrecFind(plo);
        if (!pt || pt->apguard.empty())
            return GuardField3(pg, 0x11C0) == -1 || pg->fPassed11BC == 1 ? 0 : 1;
    }
    return 2;
}

// orig3: 0x00253EE8
LO* PloGuardTarget3(GUARD* pg, int* pk)
{
    if(LO* target=PloDebugGlobalAggroTarget3(pg->palo)){if(pk)*pk=2;return target;}
    LO* best = nullptr;
    int kBest = -1;
    if (pg->ploTarget && pg->ploTarget->fInWorld && !FGuardIgnoresCarmelita3(pg->palo,pg->ploTarget))  // +0x3B0 (Sly 2's +0x390)
    {
        best = pg->ploTarget;
        kBest = 2;
    }
    else
    {
        struct E { LO* plo; int n4; };
        std::vector<E> ae;
        if (FGuardCharmed3(pg))
        {
            // every guard in the world (0x17E208(SW, 0x105, 0x3A, 0, 16)) but itself
            BASIC* apb[16] = {};
            const int c = g_splicegame.pfnFindObjectsByClass ? g_splicegame.pfnFindObjectsByClass(0x105, S3CID(0x38), nullptr, 16, apb) : 0;
            for (int i = 0; i < c && i < 16; ++i)
                if (LO* plo = dynamic_cast<LO*>(apb[i]); plo && plo != pg->palo) ae.push_back(E{plo, 0});
        }
        else if (pg->pdet)
            for (const DETENTRY& e : pg->pdet->ae)
                if (e.st && e.plo) ae.push_back(E{e.plo, e.n4});   // (the entry's +8 state on, its +4 rank)
        float gBest = FLT_MAX;
        int dBest = 999;
        const glm::vec3 pos = PosOf(pg->palo);
        for (const E& e : ae)
        {
            if (!e.plo->fInWorld || FGuardIgnoresCarmelita3(pg->palo,e.plo)) continue;
            const int k = KGuardRelation3(pg, e.plo);
            if (k < kBest) continue;
            if (k == kBest && dBest < e.n4) continue;
            float g = glm::length(pos - PosOf(e.plo));
            if (e.plo == pg->plo38C) g = -400.0f + g * (0.8f + g * 0.0f);  // (0x327400; +0x3AC = Sly 2's +0x38C)
            if (kBest < k || e.n4 < dBest || g < gBest)
            {
                best = e.plo;
                dBest = e.n4;
                kBest = k;
                gBest = g;
            }
        }
    }
    if (pk) *pk = kBest;
    return best;
}

// ---- the watchers (0x20B840 module) ----

namespace
{
// orig 0x20D108
void SetWatchA(WATCHA* p, int n)
{
    if (p->st == n) return;
    p->st = n;
    p->t = g_clock.t;
    if (n == 2)
    {
        CTMSG contact;
        contact.ploSender = p->pguard->palo;
        contact.ploReceiver = p->pguard->palo;
        contact.grfFilter = 0x4000;
        contact.nState = 0;
        contact.fGuardFall3 = true;
        PaloAcceptContact(&contact);  // orig: 0x001F7598
    }
}
// orig 0x20D020: off the ground with nothing below any of the five probes
bool FWatchA(WATCHA* p)
{
    GUARD* pg = p->pguard;
    if (FGuardFloor(pg)) return false;
    if (pg->kMove != -1) return false;
    if (!pg->f4A0) return false;
    if (FGuardState(pg, 0x13)) return false;
    // orig: 0x002C3E00 / 0x002C3E50: five local probes, 100 above to 600 below.
    static const glm::vec3 offsets[] = {{0, 0, 0}, {100, 0, 0}, {-100, 0, 0}, {0, 100, 0}, {0, -100, 0}};
    for (const glm::vec3& offset : offsets)
    {
        const glm::vec3 pos = PosJtConvert(pg->palo, nullptr, offset);
        const glm::vec3 a = pos + glm::vec3(0, 0, 100), b = pos - glm::vec3(0, 0, 600);
        std::vector<SOE*> entries;
        for (OXA* attachment : g_physw.apoxaActive)
        {
            if (pos.x < attachment->posMin.x || attachment->posMax.x < pos.x ||
                pos.y < attachment->posMin.y || attachment->posMax.y < pos.y ||
                a.z < attachment->posMin.z || attachment->posMax.z < b.z) continue;
            for (SOE* entry : attachment->apsoe)
            {
                if (!entry->palo) continue;
                // orig: 0x0020CFC0, then 0x0020FA50 / 0x0020FA10.
                // Class59 surfaces participate even with their sensor flag.
                const bool special = entry->f48 && FCidDerivedFrom(entry->palo->Cid(), S3CID(0x59));
                if (!special && (entry->f48 || (attachment->grf & 4) || !FAloStill(entry->palo))) continue;
                if (entries.size() < 0x100) entries.push_back(entry);
            }
        }
        LSG hit;
        if (PsoeHitTestLineObjects(1, a, b, entries, &hit) && hit.t0 != 0.0f) return false;
    }
    return true;
}
// orig 0x20CE70
void UpdateWatchA(WATCHA* p)
{
    // PAL 0x25A0A8 also checks the disable count. A flight ending can enable
    // the local watcher while the mission script still holds it disabled.
    if (!p->fOn || p->cOff3 > 0) return;
    const bool f = FWatchA(p);
    int k;
    do
    {
        k = p->st;
        if (k == 0) { if (f) SetWatchA(p, 1); }
        else if (k == 1)
        {
            if (!f) SetWatchA(p, 0);
            else if (0.1f < g_clock.t - p->t && !FGuardBusy76(p->pguard)) SetWatchA(p, 2);  // orig slot76(0x4000)
        }
        else if (k == 2) { if (!f) SetWatchA(p, 0); }
    } while (p->st != k);
}
// The retail water initializer (0x280430) provides these when a volume omits the options.
constexpr uint32_t kWaterHitKind3 = 0x2000;
constexpr uint32_t kWaterHitAmount3 = 10;

// State 2 sends the watched water's contact. Sly 3's 0x259F88 reads kind, amount and knockout from the volume.
void SetWatchB(WATCHB* p, int n)
{
    if (n == p->st) return;
    p->st = n;
    p->t = g_clock.t;
    if (n != 2) return;
    ALO* pw = static_cast<ALO*>(p->plo);
    ALO* po = p->pguard->palo;
    CTMSG ctm;
    ctm.ploSender = pw;
    ctm.ploReceiver = po;
    if (FScripts3Active())
    {
        ctm.grfFilter = pw->U32Field3(0, 0x160, kWaterHitKind3);
        ctm.nState = static_cast<int>(pw->U32Field3(0, 0x164, kWaterHitAmount3));
        ctm.fKill3 = static_cast<int>(pw->U32Field3(0, 0x168));
    }
    else
    {
        ctm.grfFilter = pw->U32Field(0, 0x188, 0x2000);
        ctm.nState = static_cast<int>(pw->U32Field(0, 0x184, static_cast<uint32_t>(-10)));
    }
    ctm.pos = PosLoWorld(po);  // 0x1A62E8
    ctm.vec = VelAloPos(po);   // vt slot 33
    PaloAcceptContact(&ctm);   // 0x1F7598
}

// State 0 waits for a falling guard to enter the water. State 1 waits for the guard to accept
// the contact, and state 2 resets when the guard becomes busy or leaves the water.
void UpdateWatchB(WATCHB* p)
{
    if (!p->fOn) return;
    GUARD* pg = p->pguard;
    int k;
    do
    {
        k = p->st;
        switch (k)
        {
        case 0:
            if (p->plo && FCidDerivedFrom(p->plo->Cid(), S3CID(0x30)) && FAloContainsPoint(static_cast<ALO*>(p->plo), PosLoWorld(pg->palo)) &&
                VelAloPos(pg->palo).z < 0.0f)
                SetWatchB(p, 1);
            break;
        case 1:
            if (!p->plo) SetWatchB(p, 0);
            else if (g_clock.t - p->t > 0.0f && !FGuardBusy76(pg)) SetWatchB(p, 2);
            break;
        case 2:
            if (!p->plo || FGuardBusy76(pg)) SetWatchB(p, 0);
            break;
        }
    } while (p->st != k);
}
}  // namespace

// ---- the update ----

// orig 0x207288: the timed modes left (0x207030(p, -1))
void UpdateGuardTimedMode(GUARD* pg)
{
    float lim;
    switch (pg->nMode)
    {
    case 8: case 13: lim = T_MODE_8; break;
    case 34: case 37: lim = T_MODE_34; break;
    case 21: lim = T_MODE_21; break;
    default: return;
    }
    if (lim < g_clock.t - pg->tMode)
        SetGuardMode(pg, -1);
}

// orig 0x206900
void RefreshGuardTargets(GUARD* pg)
{
    static const uint64_t s_mask = [] {
        uint64_t m = 0;
        for (int n : {5, 6, 0x17, 7, 0x10, 1, 0x16, 0x2A}) m |= GrfStateBit(n);
        return m;
    }();
    if (pg->grfState & s_mask) return;
    // orig3 USA 0x25120C / PAL 0x251874: the forgetful guards clear a passed password when their
    // detector no longer sees the current player. The Sly 3 perception mask also excludes ridden guards.
    if (pg->fPassed11BC && FScripts3Active() && pg->pdet && GuardField3(pg, 0x11C0) == 1 &&
        !FGuardState(pg, IstateGuard2FromIstate3(0x41)))
    {
        const DETENTRY* entry = PdetentryFind(pg->pdet, PloPoCurrent(g_psw));
        if (entry && entry->st == 0) pg->fPassed11BC = 0;
    }
    if (pg->pdet && !pg->acid398.empty() && g_splicegame.pfnFindObjectsByClass)
    {
        struct CANDIDATE { float distance; LO* plo; int st; float t8; };
        std::vector<CANDIDATE> candidates;
        std::vector<float> slotSeenTimes;
        for (const DETENTRY& entry : pg->pdet->ae) slotSeenTimes.push_back(entry.tC);
        const size_t firstGenerated = pg->pdet->ae.size() - std::min(pg->pdet->ae.size(), size_t(pg->c3A4));
        for (int cid : pg->acid398)
        {
            BASIC* objects[256];
            const int count = g_splicegame.pfnFindObjectsByClass(0x505, cid, nullptr, 256, objects);
            for (int i = 0; i < count; ++i)
            {
                LO* other = static_cast<LO*>(objects[i]);
                if (other == pg->palo || FGuardIgnoresCarmelita3(pg->palo,other)) continue;
                const glm::vec3 delta = PosOf(pg->palo) - PosOf(other);
                const float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y);
                if (!(distance < S_TARGET_NEAR) || candidates.size() >= 64) continue;
                CANDIDATE candidate{distance, other, -1, 0.0f};
                for (size_t j = firstGenerated; j < pg->pdet->ae.size(); ++j)
                    if (pg->pdet->ae[j].plo == other)
                    {
                        candidate.st = pg->pdet->ae[j].st;
                        candidate.t8 = pg->pdet->ae[j].t8;
                        break;
                    }
                candidates.push_back(candidate);
            }
        }
        // orig: 0x002068D8 comparator, passed to 0x2338C0. Equal-distance
        // ordering depends on the sort implementation and is not a parity claim.
        std::qsort(candidates.data(), candidates.size(), sizeof(CANDIDATE), [](const void* a, const void* b) {
            return static_cast<const CANDIDATE*>(a)->distance < static_cast<const CANDIDATE*>(b)->distance ? -1 : 1;
        });
        pg->pdet->ae.resize(firstGenerated);
        pg->c3A4 = 0;
        for (const CANDIDATE& candidate : candidates)
        {
            // orig: 0x002085D0 with the nonzero class pointer: append without
            // deduplication, after the authored targets; the table holds eight.
            if (pg->pdet->ae.size() >= 8) continue;
            DETENTRY entry;
            entry.plo = candidate.plo;
            entry.t8 = g_clock.t;
            // 0x2085D0 initializes only +0/+4/+8 in the destination inline
            // slot. Its +0xC first-seen time stays with that slot, rather than
            // following the target whose state/time are restored below.
            if (pg->pdet->ae.size() < slotSeenTimes.size()) entry.tC = slotSeenTimes[pg->pdet->ae.size()];
            if (candidate.st != -1) { entry.st = candidate.st; entry.t8 = candidate.t8; }
            pg->pdet->ae.push_back(entry);
            ++pg->c3A4;
        }
    }
    if (pg->pdet) UpdateDetector(pg->pdet);
    RefreshGuardTargetrec(pg);  // (the +0x3CC record's timer, aipursuit.cpp)
}

extern ALO* g_paloLaunched;  // launcher.cpp (debug)
extern int g_cLaunchedFrames;

// orig: 0x00207350
void UpdateGuard(GUARD* pg)
{
    if (PFNUPDATE pfn = PfnUpdateOrig(0x1F36E0)) pfn(pg->palo);  // the ALO's update (0x203FC0's base)
    // TODO(physics): 0x203E08 (the mesh pair's point velocities)
    UpdateStepPhysTurn(pg->palo);
    if (!pg->palo->fInWorld) return;
    if (StepGuestPlayer3(pg)) return; // independent experimental controller
    if (pg->nMode == 0xE) return;
    if (static const int s_oid = std::getenv("SLY2N_GUARDWATCH") ? std::atoi(std::getenv("SLY2N_GUARDWATCH")) : 0; s_oid && pg->palo->oid == s_oid)
    {  // (debug: a guard's target, state mask and mode every 20 updates)
        static std::unordered_map<const GUARD*, int> s_mpc;  // (per instance: proxies share an oid)
        if (s_mpc[pg]++ % 20 == 0)
        {
            const glm::vec3 pos = PosOf(pg->palo);
            const glm::vec3 posT = pg->plo38C ? PosOf(pg->plo38C) : glm::vec3(0.0f);
            const glm::vec3 vF = St(pg).vecVel, vA = VelAloPos(pg->palo);
            std::printf("guardwatch: %d %p t %.3f at %.0f %.0f %.0f target %d mask %llx mode %d splice %d at %.0f %.0f %.0f det %zu kmove %d floor %d feet %.0f %.0f %.0f vel %.0f %.0f %.0f\n", s_oid, static_cast<const void*>(pg), g_clock.t, pos.x, pos.y, pos.z,
                        pg->ploTarget ? pg->ploTarget->oid : -1, static_cast<unsigned long long>(pg->grfState), pg->nMode,
                        pg->plo38C ? pg->plo38C->oid : -1, posT.x, posT.y, posT.z, pg->pdet ? pg->pdet->ae.size() : 0, pg->kMove,
                        int(FGuardFloor(pg)), vF.x, vF.y, vF.z, vA.x, vA.y, vA.z);
        }
    }
    // (debug: SLY3_GUARDSTATE="T:OID:N": at the game time T the first guard OID found gets the Sly 2 state N once, e.g.
    // 12 (Sly 3's 0x12, the investigation's start) to test the alert broadcast 0x16 and the job's caught path)
    if (static const char* s_sz = std::getenv("SLY3_GUARDSTATE"); s_sz)
    {
        static bool s_fDone = false;
        float t = 0; int oid = -1, n = -1;
        if (!s_fDone && std::sscanf(s_sz, "%f:%d:%d", &t, &oid, &n) == 3 && pg->palo->oid == oid && g_clock.t >= t)
        {
            s_fDone = true;
            std::printf("guardstate: t %.3f guard %d %p state %d added\n", g_clock.t, oid, (void*)pg, n);
            AddGuardState(pg, n);
        }
    }
    UpdateGuardTimedMode(pg);
    RefreshGuardTargets(pg);
    // orig: 0x00207350: finish the concurrent response before updating jobs.
    if (pg->ploF00 && FKindeDone(&PactionOf(pg->ploF00, pg)->kinde))
        SetGuardResponse(pg, nullptr, nullptr, glm::vec3(0.0f));
    if (pg->pctrlF0C) UpdateGuardActionAim(pg);
    // the giver: while its prize is ready (+0x48C), the next prize again (0x1F1CF8: a key whose task became available
    // gets its reward readied, e.g. Ep6's Carmelita once 2905 is available)
    if (pg->plo494 && PocketOf(pg->palo).fReady) NextPocketPrize(pg->palo);
    UpdateWatchA(&pg->watchA);
    UpdateWatchB(&pg->watchB);
    UpdateJobs(pg);
    static const bool s_fHitDebug = std::getenv("SLY2N_HITDEBUG") != nullptr;  // (debug: the stacks that change)
    static float s_tThrown = -1.0f;
    if (s_fHitDebug && g_paloLaunched && g_cLaunchedFrames > 0 && s_tThrown != g_clock.t)
    {
        s_tThrown = g_clock.t;
        --g_cLaunchedFrames;
        const glm::vec3 p = PosAloCenter(g_paloLaunched), v = VelAloPos(g_paloLaunched);
        std::printf("thrown: t %.3f %d at %.1f %.1f %.1f vel %.1f %.1f %.1f inworld %d upd %d\n", g_clock.t, g_paloLaunched->oid, p.x, p.y, p.z,
                    v.x, v.y, v.z, g_paloLaunched->fInWorld, g_paloLaunched->iupd);
    }
    if (s_fHitDebug)
    {
        std::string s;
        char sz[32];
        for (const auto& pj : pg->stack.ajob) { std::snprintf(sz, sizeof sz, " %X", pj->cid); s += sz; }
        static std::unordered_map<GUARD*, std::string> s_mp;
        if (s_mp[pg] != s) std::printf("stack: t %.3f guard %d %p%s\n", g_clock.t, pg->palo->oid, (void*)pg->palo, s.c_str());
        s_mp[pg] = s;
    }
    if (pg->move.pjob) pg->move.pjob->Steer();  // orig 0x2097E0 (vt slot 11)
    SteerCarm3(pg);   // (Sly 3's playable Carmelita, aicarm3.h: her pad's feet and heading after the move's steering)
    SteerRide3(pg);   // (Sly 3's ridden guard, airide3.h)
    if (pg->pasega34C && FAsegaRetracted(pg->pasega34C)) RetractAsegaPp(&pg->pasega34C);
    if ((pg->f4A4 || pg->fRecover3) && FGuardFloor(pg)) pg->pos4B0 = glm::vec4(PosGuardProbe(pg), 1.0f);
    PrintStepDebug(&St(pg));
}


// orig: 0x002064D8 (the guards' vt slot 12, after the ALO's 0x1F2D48 (activate.cpp OnRemove): out of the world, the
// pursued object cleared (0x208540 with 0), the job stack emptied (0x1EECD0 on +0x26C) and the +0x34C ASEGA retracted
// (0x130658)). The ballroom people of 11:1990 go through it when their walk's fade-out ends (0x1F36E0 -> vt slot 9
// 0x1A5630 -> slot 12), the director adding them again later.
void OnRemoveGuard(LO* plo)
{
    GUARD* pg = PguardFromLo(plo);
    if (!pg) return;
    SetGuardPursued(pg, nullptr);
    ClearJobs(pg);
    RetractAsegaPp(&pg->pasega34C);
}


namespace
{
void UpdateGuardLo(LO* plo)
{
    if (GUARD* pg = PguardFromLo(plo)) UpdateGuard(pg);
    else if (PFNUPDATE pfn = PfnUpdateOrig(0x1F36E0)) pfn(plo);
}
// orig: 0x0014FAF8 (class 0x40's update, the Ep4 Contessa): the guards' update, then while walking (+0xF80 -1)
// on a floor (+0x208) the heading frame fitted to it (0x205910 with D_002BD940 {-200, 200} and D_002BD910)
static void UpdateGuard40(LO* plo)
{
    UpdateGuardLo(plo);
    GUARD* pg = PguardFromLo(plo);
    if (!pg || pg->kMove != -1 || !FGuardFloor(pg)) return;
    static const glm::vec3 s_apos[3] = {{150.0f, 0.0f, -140.0f}, {-75.0f, 130.0f, -140.0f}, {-75.0f, -130.0f, -140.0f}};
    FitStepToFloor(pg->palo, -200.0f, 200.0f, 3, s_apos);
}

// orig: 0x002075D0 (vt slot 5 of the guards: messages; the base 0x1C3E20 is TODO(world)), then the jobs (0x1EED78);
// class 0x3F's 0x14B218 after it: a strike (0xB) on itself makes the striker seen (0x154038 state 1)
bool HandleGuardMessage(LO* plo, int msg, void* pv)
{
    GUARD* pg = PguardFromLo(plo);
    if (!pg) return false;
    // The native water update sends 4 and 5 for enter and leave. Sly 3's 0x252440 watches water
    // that applies damage or knocks the guard out, including water with zero damage and a knockout flag.
    if ((msg == 4 || msg == 5) && pv)
    {
        LO* const* pm = static_cast<LO* const*>(pv);
        if (pm[1] == plo)
        {
            if (msg == 4 && pm[0])
            {
                const bool affectsGuard = FScripts3Active()
                    ? pm[0]->U32Field3(0, 0x164, kWaterHitAmount3) != 0 || pm[0]->U32Field3(0, 0x168) != 0
                    : pm[0]->U32Field(0, 0x184, static_cast<uint32_t>(-10)) != 0;
                if (affectsGuard) pg->watchB.plo = pm[0];
            }
            else if (msg == 5 && pm[0] == pg->watchB.plo) pg->watchB.plo = nullptr;
        }
    }
    // the kind-2 player's take-off (its ASEGA's listener 0x20C290: the event 0x22)
    if (msg == 9 && pv)
    {
        const ASEGMSG9* pev = static_cast<const ASEGMSG9*>(pv);
        if (pev->pasega && pev->pasega == pg->k2play.pasega && pev->n == EVK2_TAKEOFF) SetK2State(&pg->k2play, 1);
    }
    OfferJobMessage(pg, msg, pv);
    // Original ASEGA notification visits its owning guard before the directional player's listener.
    if (msg == 9 && pv) OnK3Event(&pg->k3play, static_cast<const ASEGMSG9*>(pv));  // 0x20CAA8
    if (plo->pcls && plo->pcls->PfnOrig(5) == 0x14B218 && !FGuardState(pg, 0x24) && msg == 0xB && pv)
    {
        LO* const* pm = static_cast<LO* const*>(pv);
        if (pm[0] == plo && pg->pdet)
            if (DETENTRY* pe = PdetentryFind(pg->pdet, pm[1])) SetDetentryState(pg->pdet, pe, 1);
    }
    // orig3: 0x15F5D8 (Carmelita 0x3C's vt slot 5, after the guards' 0x252440): a contact accepted on her (Sly 3's
    // message 0xC = native 0xB {receiver, sender}) makes the sender seen (0x1703C8 state 1) unless she is in Sly 3's
    // state 0x36
    if (FCidDerivedFrom(plo->Cid(), 0x3C) && msg == 0xB && pv && !FGuardState(pg, IstateGuard2FromIstate3(0x36)))
    {
        LO* const* pm = static_cast<LO* const*>(pv);
        if (pm[0] == plo && pg->pdet)
            if (DETENTRY* pe = PdetentryFind(pg->pdet, pm[1])) SetDetentryState(pg->pdet, pe, 1);
    }
    return true;
}

struct INITGUARDS
{
    INITGUARDS()
    {
        RegisterLoUpdate(0x207350, UpdateGuardLo);
        RegisterLoUpdate(0x14FAF8, UpdateGuard40);
        RegisterLoMessageHandler(HandleGuardMessage);
        // Sly 3's 0x251A58 toggles the recovery record. Octavio enables it when his fight begins.
        RegisterObjectSetter3(354, [](LO* plo, const CRef& value) {
            if (GUARD* pg = PguardFromLo(plo))
            {
                const bool enabled = value.m_tagk == TAGK_Bool ? value.m_bool : value.RefCoerceS32().m_n != 0;
                if (pg->fRecover3 != enabled) pg->pos4B0 = glm::vec4(0.0f);
                pg->fRecover3 = enabled;
            }
        });
        // The disc loader and script setter both use EOPID 926 rather than a direct field write.
        RegisterObjectSetter3(926, [](LO* plo, const CRef& value) {
            plo->SetField3(0, 0x164, static_cast<uint32_t>(value.RefCoerceS32().m_n));
        });
    }
} s_initguards;
}  // namespace
