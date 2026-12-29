// The job classes of the guards' patrols and reactions. See aijobs.h.
// Reference: Sly2-Reference/Sly2-Release/game/m_174898.cpp (0x9C, 0x9D, 0x9E, 0xAA), m_174B28_p3.cpp (0xA7, 0xAA),
// m_171228_p3.cpp (0xA9), m_17D360_p3.cpp (0xBA, 0xC0).

#include "jt.h"
#include "game/sly3.h"
#include "aijobs.h"
#include "debugmenu.h"
#include "aipassword3.h"
#include "aicarm3.h"
#include "airide3.h"
#include "game/scptrun3.h"
#include "game/scptgame3.h"
#include "game/task3.h"
#include "game/trigger3.h"
#include "game/guru3.h"
#include "game/suck3.h"
#include "util.h"
#include "rumble.h"
#include "gang.h"
#include "po.h"
#include "task.h"
#include "aichase.h"
#include "actor.h"
#include "navlink.h"
#include "aipursuit.h"
#include "aihit.h"
#include "ainoise.h"

#include "activate.h"
#include "actanim.h"
#include "animfind.h"
#include "brx.h"
#include "asega.h"
#include "clock.h"
#include "detect.h"
#include "guard.h"
#include "lo.h"
#include "nav.h"
#include "so.h"
#include "smrun.h"
#include "stepphys.h"
#include "step.h"
#include "crv.h"
#include "worldaccess.h"
#include "xf.h"
#include "xfmath.h"
#include "mat.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>

void EnsureScptAlarm(LO* pscpt, int n);  // scpt.cpp: orig 0x1E0020

namespace
{
constexpr float S_JOB_AHEAD = 100.0f;           // D_002BE634: the follower's look-ahead
constexpr float SV_FOLLOW = 500.0f;             // D_002BE630: the steered point's speed
constexpr float AG_FOLLOW_SPEED[3] = {200.0f, -0.5f, 0.0f};  // D_002BE640: by the distance to the path point
constexpr float G_FOLLOW_LO = 0.0f, G_FOLLOW_HI = 150.0f;    // D_002BE650 / D_002BE654
constexpr float K_SPRING_V = 7.5f, K_SPRING_X = 30.0f;      // D_002BE658 / D_002BE65C
constexpr float DZ_AVOID = 250.0f;              // D_002BE660
constexpr float T_PREDICT = 0.5f;               // D_002BE664
constexpr float S_PUSH = 200.0f, K_PUSH = 10000.0f;         // D_002BE668 / D_002BE66C
constexpr float S_TURN = 350.0f, K_TURN = 6000.0f;          // D_002BE670 / D_002BE674
constexpr float AG_TURN[3] = {0.5f, -1.0f, 0.0f};           // D_002BE680
constexpr float S_KEEP = 1.0f;                  // D_002BE690
constexpr float T_STUCK = 1.5f;                 // D_002BE694
constexpr float AG_SPEED[3] = {0.5f, 0.00333333341f, 0.0f};  // D_002BE6A0
constexpr float S_MOVED = 25.0f;                // D_002BE6B0
constexpr float G_CLAMP_LO = 0.0f, G_CLAMP_HI = 1.0f;        // D_002BBB60 / D_002BBB64
constexpr float S_RANGE_A = 25.0f, S_RANGE_B = 60.0f, S_RANGE_C = 100.0f;  // D_002BE624 / 628 / 62C
constexpr float T_WAIT17_LO = 3.0f, T_WAIT17_HI = 5.0f;     // D_002BE618 / 61C
constexpr float T_RESEARCH = 5.0f;              // D_002BE758
constexpr float S_SHORTCUT = 50.0f;             // D_002BE75C
constexpr float S_PATHEND = 10.0f;              // D_002BE7B8
constexpr float S_STEP_3A = 100.0f, S_STEP = 250.0f;  // D_002BE7BC / D_002BE7C0 (class 0x3A, the others)
constexpr float S_STEP_MIN = 5.0f;              // D_002BE7C4
const glm::vec3 AXIS_Z(0.0f, 0.0f, 1.0f);
const glm::vec3 AXIS_X(1.0f, 0.0f, 0.0f);

glm::vec3 PosGuard(const GUARD* pg) { return PosAi(pg->palo); }
float DistXy(const glm::vec3& a, const glm::vec3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
glm::vec3 Horiz(const glm::vec3& v) { return v - AXIS_Z * glm::dot(v, AXIS_Z); }
glm::vec3 UnitOr(const glm::vec3& v, const glm::vec3& vDefault)
{
    const float l = glm::length(v);
    return l < 1e-4f ? vDefault : v / l;
}
float Poly2(const float* a, float x) { return a[0] + x * (a[1] + x * a[2]); }
float Clamp(float g, float lo, float hi) { return g < lo ? lo : (hi < g ? hi : g); }
float SStart(const CRV* p) { return p->as.empty() ? 0.0f : p->as.front(); }  // 0x1E6620

// the guard's region and its record (orig ALO +0xE8 -> +0xDC (0x1C0D70's record) -> +0x10 the region)
NAVREGION* PregionOfGuard(GUARD* pg) { return PregionAt(PosGuard(pg), false); }

// 0x1E6F60: the path's distance nearest pos
float SNearest(const CRV* pcrv, const glm::vec3& pos)
{
    float s = 0;
    NearestCrvAll(pcrv, pos, nullptr, nullptr, nullptr, &s, &AXIS_Z);
    return s;
}
// 0x1E7380: the same searching from s
float SNearestFrom(const CRV* pcrv, const glm::vec3& pos, float s0, glm::vec3* ppos = nullptr, glm::vec3* pdir = nullptr)
{
    float s = 0;
    NearestCrvS(pcrv, pos, s0, ppos, pdir, nullptr, &s, &AXIS_Z);
    return s;
}
// 0x1E7B38: b - a on the path (a closed one by the shorter way)
float DsCrv(const CRV* pcrv, float a, float b)
{
    float d = b - a;
    if (!pcrv->fClosed) return d;
    const float l = SLengthCrv(pcrv);
    if (l * 0.5f < d) d -= l;
    else if (d < l * -0.5f) d += l;
    return d;
}
}  // namespace

// orig: 0x001C1EC0
glm::vec3 PosGoal(const GOAL& goal, const glm::vec3& posFrom)
{
    if (goal.pcrv)
    {
        glm::vec3 pos(0.0f);
        NearestCrvAll(goal.pcrv, posFrom, &pos, nullptr, nullptr, nullptr, &AXIS_Z);
        return pos;
    }
    if (goal.plo) return PosAi(goal.plo);
    return glm::vec3(goal.pos);
}

// ---- 0x9C: the reactions ----

// orig: 0x001766D8
void JOBREACT::Init() { msg.k = -1; }

// orig: 0x00176708 (orig3: 0x19A238, the same C in the Sly 3 decomp)
void JOBREACT::Enter()
{
    AIMSG m;
    m.k = 0;
    React(m);
}

namespace
{
// orig 0x177DC0
bool FSameMsg(const AIMSG& a, const AIMSG& b)
{
    if (a.k != b.k) return false;
    switch (a.k)
    {
    case 9: case 10: case 11: return a.n1C == b.n1C;
    case 2: case 3: case 4: case 5: case 6: case 13: case 14: case 18: case 21: return a.plo == b.plo && a.n == b.n;
    default: return true;
    }
}
}  // namespace

// orig: 0x00176750
void JOBREACT::React(const AIMSG& m)
{
    if ((m.k==3||m.k==4||m.k==13||m.k==18||m.k==22||m.k==23) &&
        FGuardIgnoresCarmelita3(pguard->palo,m.plo)) return;
    if (FSameMsg(m, msg)) return;
    static const bool s_fDebug = std::getenv("SLY2N_HITDEBUG") != nullptr;
    if (s_fDebug)
        std::printf("react: t %.3f guard %d message %d (was %d)\n", g_clock.t, pguard->palo->oid, m.k, msg.k);
    // orig3 0x19A2D0: leaving Sly 3's message 17 (native 24, the settle 0xE5) lets go of the contacts the guard holds
    // (0x240DB0 -> 0x25DEF8: the world's held records by this receiver), as JOBB1::Exit (aihit.cpp)
    if (msg.k == 24 && pguard && pguard->palo)
    {
        auto& a = g_physw.actmRecent;
        a.erase(std::remove_if(a.begin(), a.end(), [&](const CTMSG& r) { return r.paloAccepted == pguard->palo; }), a.end());
    }
    EndChildJob(&pchild);
    msg = m;
    tMsg = g_clock.t;
    bool fClear38C = false;
    auto job = [&](CID cid) { return PjobPush(pguard, cid); };
    switch (m.k)
    {
    case 5:
    {
        fClear38C = true;
        auto* o = static_cast<JOBSCRIPT*>(job(0xA9));
        o->SetTarget(static_cast<CMDLIST*>(m.plo), 1, nullptr);
        o->Enter();
        break;
    }
    case 1: fClear38C = true; job(0xAA)->Enter(); break;
    case 3:
    {
        auto* o = static_cast<JOBMOVE*>(job(0x9D));
        o->nAnim = 0xB;
        o->ploFace = m.plo;
        o->Enter();
        break;
    }
    case 2:
    {
        fClear38C = true;
        auto* o = static_cast<JOBINVESTIGATE*>(job(0xAB));
        o->SetNoise(dynamic_cast<NOISE*>(m.plo));
        o->Enter();
        break;
    }
    case 4:
    {
        auto* o = static_cast<JOBPURSUE*>(job(0xA5));
        o->ptarget = m.plo;
        o->Enter();
        break;
    }
    case 7:
    {
        auto* o = static_cast<JOBB1*>(job(0xB1));
        o->ploOwner = m.plo;
        o->Enter();
        break;
    }
    case 9: case 10: case 11:
    {
        auto* o = static_cast<JOBHIT*>(job(m.k == 9 ? 0xA1 : m.k == 10 ? 0xA2 : 0xA3));
        o->hit = m.hit;
        if (m.k == 11) fClear38C = true;
        o->Enter();
        break;
    }
    case 14:
    {
        // Carmelita's chase on the message's graph (aichase.cpp)
        auto* o = static_cast<JOBCHASE*>(job(0xB6));
        o->pgraph = dynamic_cast<CHASEGRAPH*>(m.plo);
        o->Enter();
        break;
    }
    case 15:
    {
        // (orig3 0x19A2D0 case 18: the job 0xD7 with the guard's +0x1164 (the list) and +0x1190 (the object))
        auto* o = static_cast<JOBPROX*>(job(0xAE));
        o->plist = pguard->plo108C;
        o->ploTarget = pguard->plo1190;
        o->Enter();
        break;
    }
    case 6:
    {
        auto* o = static_cast<JOBB0*>(job(0xB0));
        o->ploHolder = m.plo;  // (+0x3C = the reaction's +0x40, the message's argument)
        o->Enter();
        break;
    }
    case 18:
    {
        auto* o = static_cast<JOBBD*>(job(0xBD));
        o->ploFrom = m.plo;
        o->tLeft = m.g;
        o->Enter();
        break;
    }
    case 19:
    {
        // orig3 0x19A2D0 case 19: the ridden guard's job 0xE8 (airide3.h), its +0x38 the rider on its link (0x1A29B0 of
        // the guard's +0x11C8), null without one (the job takes a rider when one gets on, 0x1F6250); SLY3_REACT19NAV=1:
        // Sly 2's way back (0xBF) without a rider, as before s3fix5-ai
        LO* pr = PloGuardRider3(pguard);
        if (pr || !std::getenv("SLY3_REACT19NAV"))
        {
            auto* o = static_cast<JOBRIDE3*>(job(CID_JOBRIDE3));
            o->ploRider = pr;
            o->Enter();
            break;
        }
        auto* o = static_cast<JOBNAVPOINT*>(job(0xBF));
        o->goal.pos = pguard->pos4B0;  // orig: 0x00176750, saved supported position
        o->Enter();
        break;
    }
    case 16:
    {
        // orig 0x176750: the station (0xB7) with the guard's +0xF68 / +0xF70
        fClear38C = true;
        auto* o = static_cast<JOBSTATION*>(job(0xB7));
        o->plo = pguard->ploF68;
        o->pos = pguard->posF70;
        o->Enter();
        break;
    }
    case 13:  // orig 0x176750: the boss's fight (0xB4) at the message's object
    {
        auto* o = static_cast<JOBB4*>(job(0xB4));
        o->ptarget = m.plo;
        o->Enter();
        break;
    }
    case 20:
    {
        // orig3 0x19A2D0 case 20: a playable Carmelita's own job 0xE9 (aicarm3.h)
        job(CID_JOBCARM3)->Enter();
        break;
    }
    case 22:
    {
        // orig3 0x19A2D0 case 22: the job 0xEB with its +0x3C the message's argument. (s3fix-ai2) Not Sly 2's JOBB4
        // whatever its Init's twin: 0xEB's update 0x133B08 walks the guard's +0x1764 spot table (a friendly guard, +0x2F0
        // 2: 0x257EF8 turns the kinds 1 / 4 into 22) through the jobs 0xED / 0xEC / 0xF1 / 0xCB / 0xC9. +0x1764 is only
        // ever set to null in Sly 3 (0x257EC8's three callers: 0x133E78, 0x16D1B8, the reset 0x251000), so 0x257EF8 is
        // always false and the case, 0xEB and its jobs are unreachable in the retail game; kept as before
        auto* o = static_cast<JOBB4*>(job(0xB4));
        o->ptarget = m.plo;
        o->Enter();
        break;
    }
    case 21:
    {
        // orig3 0x19A2D0 case 21: the trigger reaction (0xEA) with its +0x38 the message's trigger (the message 0x13 of
        // 0x257A70: OnTriggerGuardEnter3)
        auto* o = static_cast<JOBTRIGREACT3*>(job(CID_JOBTRIGREACT3));
        o->ptrig = m.plo;
        o->Enter();
        break;
    }
    case 23:
    {
        // orig3 0x19A2D0 case 23: the password check (0xE7) of the disguised player
        auto* o = static_cast<JOBPASSWORD3*>(job(CID_JOBPASSWORD3));
        o->ploTarget = m.plo;
        o->Enter();
        break;
    }
    case 24:
    {
        // Retail reaction 17 starts the settle job at the supported point selected by water recovery.
        auto* settle = static_cast<JOBSETTLE3*>(job(CID_JOBSETTLE3));
        settle->goal.pos = pguard->pos4B0;
        settle->Enter();
        break;
    }
    case 17:
    {
        auto* o = static_cast<JOBMOVE*>(job(0x9E));
        o->nAnim = 0x1A;
        o->ploFace = m.plo;
        o->Enter();
        tWait = g_clock.t + GRandInRange(T_WAIT17_LO, T_WAIT17_HI);
        break;
    }
    default:
    {
        // TODO(ai): the other reactions' jobs (4 0xA5, 2 0xAB, 9..11 0xA1..0xA3 hits, 8 0xAF, 7 0xB1, 12 0xB2,
        // 13 0xB4, 14 0xB6, 15 0xAE, 16 0xB7, 18 0xBD, 19 0xBF)
        static const CID s_acid[20] = {0, 0, 0xAB, 0, 0xA5, 0, 0xB0, 0xB1, 0xAF, 0xA1, 0xA2, 0xA3, 0xB2, 0xB4, 0xB6, 0xAE, 0xB7, 0, 0xBD, 0xBF};
        if (m.k > 0 && m.k < 20 && s_acid[m.k])
        {
            if (m.k == 2 || m.k == 11 || m.k == 16) fClear38C = true;
            job(s_acid[m.k])->Enter();
        }
        break;
    }
    }
    if (fClear38C) pguard->plo38C = nullptr;  // orig 0x208540(actor, 0)
}

// Sly 3's reaction kinds against the native (Sly 2) ones kept in this code: 1..12 and 19 the same; Sly 3's 13 (the
// chase) = 14, 14 (the station) = 16, 15 (the stand with its wait) = 17, 16 (0xE3, Sly 2's 0xBD) = 18, 18 (the prox
// list) = 15; Sly 3-only: 17 (0xE5) = 24, 20 (0xE9: a playable Carmelita), 21 (0xEA), 22 (0xEB), 23 (0xE7: the
// password check), ported: 20, 21 (s3fix-ai2), 22 (as Sly 2's JOBB4: unreachable in Sly 3, see JOBREACT::React), 23.

// orig3 0x238AD0 on the reaction: its child job is done (natively each job's own test)
bool JOBREACT::FChildDone() const
{
    AIJOB* pc = pchild;
    if (!pc) return false;
    if (auto* p = dynamic_cast<JOBPASSWORD3*>(pc)) return p->fDone != 0;
    if (auto* p = dynamic_cast<JOBTRIGREACT3*>(pc)) return p->FDone();   // (0x16E6C0(-1) -> 0x238AB8)
    if (dynamic_cast<JOBCARM3*>(pc)) return false;   // (the playable Carmelita's job lasts while she has the pad)
    if (auto* p = dynamic_cast<JOBRIDE3*>(pc)) return p->st == -1;   // (0x1F6148(-1) -> 0x238AB8)
    if (auto* p = dynamic_cast<JOBSCRIPT*>(pc)) return p->FDone();
    if (auto* p = dynamic_cast<JOBB0*>(pc)) return p->FDone();
    if (auto* p = dynamic_cast<JOBNAVPOINT*>(pc)) return p->FDone();
    if (auto* p = dynamic_cast<JOBSETTLE3*>(pc)) return p->FDone();
    if (auto* p = dynamic_cast<JOBBD*>(pc)) return p->st == -1;          // (0x17DE40)
    if (auto* p = dynamic_cast<JOBPURSUE*>(pc)) return p->st == -1;      // (0x175810)
    if (auto* p = dynamic_cast<JOBPROX*>(pc)) return p->st == -1;        // (orig3 0x163C10(-1) -> 0x238AB8)
    if (auto* p = dynamic_cast<JOBINVESTIGATE*>(pc)) return p->st == -1; // (0x172550)
    if (auto* p = dynamic_cast<JOBMOVE*>(pc)) return p->st == 1;         // (0x174FB8: the moves, hits, sleep, stand)
    return false;
}

// orig3 0x19AF98: the target's reaction by its relation (0x253EE8): 3 (an immediate class) Sly 3's 16 (native 18)
// with 5..7 s; 2 (hostile) 3 unless pursuing it already; 0 (a disguise that passed) the spotted line; 1 (a disguise to
// check) 23, the password check. False: no reaction.
bool JOBREACT::FTargetReaction3(AIMSG* pm)
{
    GUARD* pg = pguard;
    int k = -1;
    LO* po = PloGuardTarget3(pg, &k);
    switch (k)
    {
    case 3:
        pm->k = 18;
        pm->plo = po;
        pm->g = GRandInRange(5.0f, 7.0f);  // (0x254640)
        return true;
    case 2:
        if (msg.k != 4 || msg.plo != po)
        {
            pm->k = 3;
            pm->plo = po;
            return true;
        }
        return false;
    case 0:
        // a guard that passed the disguise greets it once it sees it again (the world dialog table's entry 5, one each
        // 5 s, while no line plays and the game is not paused: 0x248858 / 0x1A9478)
        if (pg->fPassed11BC && po && FCidDerivedFrom(po->Cid(), S3CID(0x34)) && g_clock.t - pg->tLine11C4 > 5.0f &&
            !GuardField3(pg, 0x11C0) && !FDialogPlaying(-1) && !FGamePausedForAi() && !PloPasswordGuard3(po) && pg->pdet)
            for (const DETENTRY& e : pg->pdet->ae)
                if (e.plo == po && g_clock.t - e.t8 < 0.5f)
                {
                    const int id = IdWorldDialog3(5, GuardField3(pg, 0x2F0, 0) != 0);
                    if (id != -1)
                        if (CSndVoice* p = PsndStartDialog(id, 0, pg->palo)) p->SetSource(pg->palo);
                    pg->tLine11C4 = g_clock.t;
                    break;
                }
        return false;
    case 1:
        // (the player's +0x218: on the ground; the world has a dialog table)
        if (po && !PloPasswordGuard3(po) && StepPhysOf(static_cast<ALO*>(po)).pxpFloor && FWorldDialogTable3())
        {
            pm->plo = po;
            pm->k = 23;
            return true;
        }
        return false;
    default:
        return false;
    }
}

// orig: 0x00177618 (orig3: 0x19A948, Sly 3's rules: below)
void JOBREACT::Update()
{
    AIJOB::Update();
    GUARD* pg = pguard;
    static const bool s_fDebug = std::getenv("SLY2N_NOISEDEBUG") != nullptr;
    if (s_fDebug) std::fprintf(stderr, "react update guard %d msg %d lock %d busy %d\n", pg->palo->oid, msg.k, cLock, pg->fFA8 != 0 || pg->fF94 != 0);
    auto busy = [&]() { return pg->fFA8 != 0 || pg->fF94 != 0; };  // 0x177D20 (orig3 0x19AED0)
    // orig3 0x19AF20: a list for the prox reaction (+0x1164 non-zero) and its object (+0x1190) in the world (any guard)
    auto prox = [&]() { return pg->n108C != 0 && pg->plo1190 && pg->plo1190->fInWorld; };
    while (!FJobDone(this))
    {
        // orig3 0x19A948 FContinue: a rider on the guard's ride link (0x19AF68) -> 19 (job 0xE8, airide3.h), from Sly 3's
        // kinds 1..4, 8, 10, 12, 14, 15 (native 1..4, 8, 10, 12, 16, 17)
        if (msg.k != 19 && (msg.k == 1 || msg.k == 2 || msg.k == 3 || msg.k == 4 || msg.k == 8 || msg.k == 10 || msg.k == 12 ||
                            msg.k == 16 || msg.k == 17) && PloGuardRider3(pg))
        {
            AIMSG m19;
            m19.k = 19;
            React(m19);
        }
        if (FJobDone(this)) break;
        if ((msg.k==3||msg.k==4||msg.k==13||msg.k==18||msg.k==22||msg.k==23) &&
            FGuardIgnoresCarmelita3(pg->palo,msg.plo)) {AIMSG patrol;patrol.k=1;React(patrol);break;}
        const AIMSG saved = msg;
        AIMSG m = msg;
        switch (msg.k)
        {
        case 0:
            m = AIMSG();
            m.k = 1;
            React(m);
            break;
        case 1: case 16: case 17:
        {
            if (busy()) m.k = 12;
            else if (prox()) m.k = 15;
            else if (FTargetReaction3(&m)) {}
            else if (LO* pn = PloGuardInterest(pg, nullptr))
            {
                m.plo = pn;
                m.k = 2;
            }
            else if (msg.k == 17 && g_clock.t < tWait) m.k = 17;
            else if (pg->ploF68 && pg->ploF68->fInWorld) m.k = 16;  // (0x19AEF8: +0x10D8 in the world)
            else m.k = 1;
            React(m);
            break;
        }
        case 2:
        {
            if (busy()) m.k = 12;
            else if (prox()) m.k = 15;
            else if (FTargetReaction3(&m)) {}
            else
            {
                auto* pj = dynamic_cast<JOBINVESTIGATE*>(pchild);
                LO* pcur = pj ? pj->pnoise : nullptr;
                LO* pnext = PloGuardInterest(pg, pcur);
                if (pnext != pcur)
                {
                    if (pj) pj->SetNoise(dynamic_cast<NOISE*>(pnext));
                }
                else if (FChildDone()) m.k = 1;
            }
            React(m);
            break;
        }
        case 3:
            if (busy()) m.k = 12;
            else if (FChildDone())
            {
                m.k = 4;   // (Sly 2's class 0x3B took 13 here; Sly 3 does not)
                m.plo = msg.plo;
            }
            React(m);
            break;
        case 4:
            if (busy()) m.k = 12;
            else if (prox()) m.k = 15;
            else if (FChildDone()) m.k = 1;
            else FTargetReaction3(&m);
            React(m);
            break;
        case 12:
            if (!busy())
            {
                m = AIMSG();
                m.k = 1;
                React(m);
            }
            break;
        case 8:
            // the sleep over: a noise at the guard (0x156B98 / 0x173E00, the fixed template 0) investigated
            if (FChildDone())
            {
                m = AIMSG();
                m.k = 2;
                NOISE* pn = PnoiseNew(PtmplNoiseFixed(0), PosAi(pg->palo), pg->palo);
                m.plo = pn;
                React(m);
                if (pn) RemoveNoise(pn);  // 0x156780: the noise only for this guard (audit 2026-11 A5)
            }
            break;
        case 7:
            if (auto* pj = dynamic_cast<JOBB1*>(pchild); pj && pj->st == 1)
            {
                if (pj->stLaunch == -1)
                {
                    SendHit(50, pj->ploOwner);   // (orig3 0x19A948 case 7 -> 0x255AE0: a fatal 50)
                    if (msg.k == 7) NextReaction();
                }
                else if (pj->stLaunch == 3) NextReaction();
            }
            break;
        case 23:
            // the password check over: passed -> the next reaction, else the pursuit of the player
            if (FChildDone())
            {
                auto* pj = dynamic_cast<JOBPASSWORD3*>(pchild);
                if (pj && pj->fPassed) NextReaction();
                else
                {
                    m = AIMSG();
                    m.k = 4;
                    m.plo = pj ? pj->ploTarget : msg.plo;
                    React(m);
                }
            }
            break;
        case 5: case 6: case 9: case 10: case 15: case 18: case 19: case 21: case 22: case 24:
            if (FChildDone()) NextReaction();
            break;
        default:   // 11, 14 (Sly 3's 13), 20
            break;
        }
        if (FSameMsg(msg, saved)) return;
    }
}

// (0x176BE8, the hits: aihit.cpp)

// ---- 0x9D / 0x9E: moves ----

// orig: 0x00174920 (orig3: 0x131568, the same code in Sly 3)
void JOBMOVE::Init()
{
    nAnim = 0;
    st = -1;
}

// orig: 0x00174950
void JOBMOVE::Enter()
{
    AddGuardState(pguard, nAnim);
    if (static const bool s_f = std::getenv("SLY2N_MOVEDEBUG") != nullptr; s_f)
    {
        std::fprintf(stderr, "move enter 0x%X guard %d states 0x%llx (anim %d); entries:", cid, pguard->palo->oid,
                     (unsigned long long)pguard->grfState, nAnim);
        for (const KINDE& e : pguard->akinde) std::fprintf(stderr, " [k %d oid %d mask 0x%llx]", e.k, e.oid, (unsigned long long)e.mask);
        std::fprintf(stderr, "\n");
    }
    if (!pkinde)
    {
        pkinde = PkindeBestOfGuard(pguard);
        if (!pkinde)
        {
            if (static const bool s_f = std::getenv("SLY2N_MOVEDEBUG") != nullptr; s_f)
            {
                std::fprintf(stderr, "move job 0x%X guard %d: no kind entry for states 0x%llx (anim %d); entries:", cid,
                             pguard->palo->oid, (unsigned long long)pguard->grfState, nAnim);
                for (const KINDE& e : pguard->akinde) std::fprintf(stderr, " [k %d oid %d mask 0x%llx]", e.k, e.oid, (unsigned long long)e.mask);
                std::fprintf(stderr, "\n");
            }
            SetMoveState(1);
            return;
        }
    }
    SetMoveState(0);
}

// orig3 0x131610 restores the motion kind in effect at move entry. A swimming ride sets its owned moves to angular motion.
static int NMoveDefaultMotion(const JOBMOVE& job)
{
    const GUARD* pg = job.pguard;
    return job.pparent && job.pparent->cid == CID_JOBRIDE3 && GuardField3(pg, 0x11CC) == 3
        && pg->palo->U32Field3(0, 0x1B8, 0) == 1 ? 1 : 0;
}

// orig: 0x001749C0
void JOBMOVE::SetMoveState(int n)
{
    if (st == n) return;
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    if (n == 0)
    {
        pg->move.pjob = this;  // orig 0x209788
        float g = 0.0f;
        // a walk started right after another (the gait's phase kept: +0xFF0 / +0xFF4)
        if (pkinde->k == 0 && FGuardState(pg, 9) && g_clock.t == pg->tGaitFF4 && pkinde->plo)
            g = PasegdOf(static_cast<ASEG*>(pkinde->plo))->tMax * pg->uGaitFF0;
        PlayKinde(pkinde, pg, pkinde->grf | 1, g);
    }
    else if (n == 1)
    {
        UnlockJob(this);
        if (pkinde)
        {
            if (pkinde->k == 0 && FGuardState(pg, 9) && pkinde->pasega)
            {
                pg->uGaitFF0 = pkinde->pasega->t / PasegdOf(pkinde->pasega->paseg)->tMax;
                pg->tGaitFF4 = g_clock.t;
            }
            StopKinde(pkinde);
            pkinde = nullptr;
            // orig 0x209790: the move cleared (its job +0x0 and the heading lock +0x4: a clip cut between its events
            // 0x25 / 0x26, e.g. a strike interrupted by a hit, leaves no lock behind (R05: Dimitri unable to turn and
            // shoot after his third teleport; R07: every later hit knocked the guard back along the stale heading)),
            // the actor's +0x190.. motion stopped and the object woken (0x1F5078)
            pg->move.pjob = nullptr;
            pg->move.fHeadingLocked = 0;
            St(pg).vecVel = glm::vec3(0.0f);
            WakeAlo(pg->palo);
        }
        St(pg).nMotion = NMoveDefaultMotion(*this);
    }
}

// orig: 0x00174B28 (orig3: 0x131770, the same C in the Sly 3 decomp)
void JOBMOVE::Exit()
{
    AIJOB::Exit();
    SetMoveState(1);
    RemoveGuardState(pguard, nAnim);
}

// orig: 0x00174B68
void JOBMOVE::Update()
{
    AIJOB::Update();
    int s;
    do
    {
        s = st;
        static const bool s_fDebug = std::getenv("SLY2N_MOVEDEBUG") != nullptr;
        if (s_fDebug)
            std::fprintf(stderr, "move job 0x%X guard %d st %d kinde %p k %d asega %p (%d t %.4f) done %d clock %.4f\n", cid, pguard->palo->oid, st,
                         (void*)pkinde, pkinde ? pkinde->k : -9, pkinde ? (void*)pkinde->pasega : nullptr,
                         pkinde && pkinde->pasega && pkinde->pasega->paseg ? pkinde->pasega->paseg->oid : -1,
                         pkinde && pkinde->pasega ? pkinde->pasega->t : -1.0f, FKindeDone(pkinde), g_clock.t);
        if (s_fDebug)
        {
            const glm::vec3 p = PosLoWorld(pguard->palo), v = VelAloPos(pguard->palo);
            std::fprintf(stderr, "   at %.2f %.2f %.2f vel %.1f %.1f %.1f\n", p.x, p.y, p.z, v.x, v.y, v.z);
        }
        if (s == 0 && FKindeDone(pkinde)) SetMoveState(1);
    } while (s != st);
}

// orig: 0x00174F08 (slot 11)
void JOBMOVE::Steer()
{
    AIJOB::Steer();
    if (st == 0) SteerByKinde(pkinde, pguard);
    else St(pguard).vecVel = glm::vec3(0.0f);
    if (!ploFace) return;
    const glm::vec3 d = PosAi(ploFace) - PosGuard(pguard);
    SetMoveHeading(&pguard->move, std::atan2(d.y, d.x));
}

// orig: 0x00174EA0
int JOBMOVE::State()
{
    if (pkinde && pkinde->k == 2)
    {
        // orig 0x174EA0: full STEP contacts before take-off and after landing; flight keeps only bit 1.
        const auto* pk = static_cast<const K2PLAY*>(pkinde->pvState);
        return pk && (pk->st == 0 || pk->st == 3 || pk->st == 4) ? 7 : 1;
    }
    return AIJOB::State();
}

// orig: 0x00209518: the ASEGA a kind entry plays (an ASEG's own; an SM's transition +0x30; a directional player's +0x24)
ASEGA* PasegaOfKinde(const KINDE* pe)
{
    if (!pe) return nullptr;
    switch (pe->k)
    {
    case 0: return pe->pasega;
    case 1: return pe->psma ? pe->psma->pasega : nullptr;
    case 3: return pe->pvState ? static_cast<K3PLAY*>(pe->pvState)->pasega : nullptr;
    // TODO(ai): kind 2's player +0x38 (K2PLAY::pasega, decomp 0x209518). Returning it makes JOBMOVE::Message take the
    // kind-2 clips' events and breaks job 2:1852's start (jobrecheck: 1852 / 1857 differ at t 2.04): find
    // which event (0x27 lock without its 0x28?) before enabling it
    default: return nullptr;
    }
}

// orig: 0x00174BD0 (message 9: the events of the entry's animation)
// (s3-gadgets) orig3 0x131850: the same handler with Sly 3's event ids (Sly 2's in brackets): 0x17F the push (0x15E),
// 0x40 / 0x41 the heading lock +0x1B4 on / off (0x25 / 0x26), 0x44 the step's motion kind +0x1B8 = 1 (0x29), 0x46 = 2
// (new: no rotation control), 0x45 / 0x47 back to the job's +0x44 (0x2A: 0), 0x42 / 0x43 the job locked / unlocked
// (0x27 / 0x28), 0x4C the pursuit's rumble (0x2F), 0x51 / 0x52 the hit's rumble / shake (0x34 / 0x35), 0x53 the body
// entries (0x36). The cases tested Sly 2's ids, which Sly 3's clips never send: no guard animation event did anything.
// SLY3_GUARDEVPRINT=1 prints the events that arrive.
int JOBMOVE::Message(int msg, void* pm)
{
    if (msg != 9) return 0;
    const ASEGMSG9* pev = static_cast<const ASEGMSG9*>(pm);
    if (static const bool s_fPrint = std::getenv("SLY3_GUARDEVPRINT") != nullptr; s_fPrint && pguard && pguard->palo)
        std::printf("guard event: guard %d job 0x%X event 0x%X t %.3f mine %d\n", pguard->palo->oid, cid, pev->n, g_clock.t,
                    int(pkinde && pev->pasega && PasegaOfKinde(pkinde) == pev->pasega));
    if (!pkinde) return 0;
    if (!pev->pasega || PasegaOfKinde(pkinde) != pev->pasega) return 0;
    GUARD* pg = pguard;
    switch (pev->n)
    {
    case 0x45: case 0x47: St(pg).nMotion = NMoveDefaultMotion(*this); return 1;
    case 0x46: St(pg).nMotion = 2; return 1;
    case 0x42: LockJob(this); return 1;
    case 0x40: case 0x41:
        if (std::getenv("SLY2N_BOSSPRINT") && pg->palo)
            std::printf("heading lock: guard %d job 0x%X event 0x%X clip %d t %.3f (clip t %.3f)\n", pg->palo->oid, cid, pev->n,
                        pev->pasega->paseg ? pev->pasega->paseg->oid : -1, g_clock.t, pev->t);
        pg->move.fHeadingLocked = pev->n == 0x40 ? 1 : 0;  // (0x2097C8 / 0x2097D8)
        if (std::getenv("SLY2N_HITDIR"))
            std::printf("hitdir lock: t %.3f guard %d %p job 0x%X anim %d locked %d\n", g_clock.t, pg->palo->oid, (void*)pg, cid, nAnim,
                        pg->move.fHeadingLocked);
        return 1;
    case 0x43: UnlockJob(this); return 1;
    case 0x44: St(pg).nMotion = 1; return 1;
    case 0x4C:
    {
        // the pursuit's (0xA5) target is the current player: the pad's rumble (0x187E28 kind 8, 1 s)
        const JOBPURSUE* pjp = static_cast<const JOBPURSUE*>(PjobFind(pg, 0xA5));
        if (pjp && g_psw && pjp->ptarget && pjp->ptarget == PloPoCurrent(g_psw)) TriggerJoyRumbleRumk(8, 1.0f, "guard event 0x2F");
        return 0;
    }
    case 0x51: case 0x52:
    {
        // the last hit (0xA0's) came from the current player (or one of its parents: 0x1A6AF8), and that is Murray
        // (D_002F7900): 0x34 the pad's rumble (0x187E28 kind 3, 0.15 s), 0x35 the camera's shake (0x14F750: TODO)
        LO* pcur = g_psw ? PloPoCurrent(g_psw) : nullptr;
        const JOBHIT* pjh = static_cast<const JOBHIT*>(PjobFind(pg, 0xA0));
        const MURRAY* pm = PmurrayGlobal();
        if (pjh && pcur && FLoInParentChain(pjh->hit.psource, pcur) && pm && pm->palo == pcur && pev->n == 0x51)
            TriggerJoyRumbleRumk(3, 0.150000006f, "guard event 0x34");
        return 0;
    }
    case 0x53: SetAloEntryMode(pg->palo, 2); return 0;  // (its body entries hit: the guard's own 0x20000 contact)
    case 0x17F:
    {
        // a push: 0x204E38 (the clip's root velocity, channel kind 1, at the event's time); +0x190 its negation, the
        // velocity it in the heading's frame (+0x1B0 rows, vt slot 35)
        glm::vec4 v(0.0f);
        if (!FAsegaRetracted(pev->pasega))
            if (const ASEGCHN* pchn = PchnFindAseg(pev->pasega->paseg, pg->palo, 1, true))
                if (pchn->ptrkp) pchn->ptrkp->Eval(nullptr, &v, pev->t, pev->pasega->svt);
        St(pg).vecVel = -glm::vec3(v);
        SetAloVelocityTo(pg->palo, St(pg).matHeading * glm::vec3(v));
        if (std::getenv("SLY2N_MOVEDEBUG"))
            std::fprintf(stderr, "move job 0x%X guard %d push at clip t %.4f (event %.4f) clock %.4f v %.1f %.1f %.1f\n", cid, pg->palo->oid,
                         pev->pasega->t, pev->t, g_clock.t, v.x, v.y, v.z);
        return 1;
    }
    default: return 0;
    }
}

// orig: 0x00174FC8 (orig3: 0x131B80, the same C in the Sly 3 decomp)
void JOBSTAND::Init()
{
    JOBMOVE::Init();
    nAnim = 2;
}

// orig: 0x00174FF8
void JOBSTAND::Enter()
{
    JOBMOVE::Enter();
    GUARD* pg = pguard;
    if (FGuardState(pg, 1))
    {
        SetGuardResponse(pg, nullptr, nullptr, glm::vec3(0.0f)); // orig: 0x20AB68
        // TODO(ai): 0x153FF8 (the detector)
        if (pg->ploFCC) ploFace = pg->ploFCC;
    }
    if (pg->palo->apxfRef[0]) SetXfMode(pg->palo, pg->palo->apxfRef[0], 1);
    if (!ploFace && pg->palo->apxfRef[1]) SetXfMode(pg->palo, pg->palo->apxfRef[1], 1);
}

// orig: 0x00175090 (orig3: 0x131C48, the same C in the Sly 3 decomp)
void JOBSTAND::Exit()
{
    JOBMOVE::Exit();
    GUARD* pg = pguard;
    if (pg->palo->apxfRef[0]) SetXfMode(pg->palo, pg->palo->apxfRef[0], 2);
    if (ploFace) return;
    if (pg->palo->apxfRef[1]) SetXfMode(pg->palo, pg->palo->apxfRef[1], 2);
}

// orig: 0x001750E0 (0x29 / 0x2A with the rotation record's mode as well) (orig3: 0x131C98, Sly 3's ids 0x44 / 0x45)
int JOBSTAND::Message(int msg, void* pm)
{
    if (msg == 9 && pkinde)
    {
        const ASEGMSG9* pev = static_cast<const ASEGMSG9*>(pm);
        if (pev->pasega && PasegaOfKinde(pkinde) == pev->pasega)
        {
            GUARD* pg = pguard;
            if (pev->n == 0x44)
            {
                St(pg).nMotion = 1;
                if (PxfRot(pg->palo)) SetXfMode(pg->palo, PxfRot(pg->palo), 2);
                return 1;
            }
            if (pev->n == 0x45)
            {
                St(pg).nMotion = NMoveDefaultMotion(*this);
                if (!ploFace && PxfRot(pg->palo)) SetXfMode(pg->palo, PxfRot(pg->palo), 1);
                return 1;
            }
        }
    }
    return JOBMOVE::Message(msg, pm);
}

// ---- 0xA6 common path follower (0xA7 guards, 0xA8 player actors) ----
namespace
{
ALO* PaloFollow(const JOBFOLLOW* p) { return p->pactor ? p->pactor->palo : p->pguard->palo; }
const CRV* PcrvFollowOwn(const JOBFOLLOW* p) { return p->pactor ? &p->pactor->crv294 : &p->pguard->crv294; }
glm::vec3 PosFollow(const JOBFOLLOW* p) { return PosAi(PaloFollow(p)); }
}


// orig: 0x00178E98 (0x177E80)
void JOBFOLLOW::Init()
{
    fFirst = 1;
    s = -1.0f;
    sArrive = S_RANGE_C;
    sNear = S_RANGE_A;
    sFar = S_RANGE_B;
    st = -1;
    sStart = -1.0f;
    nWay = 0;
    kMove = 9;
    tLeft = T_STUCK;
    uSpeed = 1.0f;
}

// orig: 0x00177EF0
void JOBFOLLOW::Enter()
{
    pos = glm::vec4(PosFollow(this), 0.0f);
    const float g = std::max(S_RANGE_C, sArrive);
    sArrive = g;
    sFar = std::min(S_RANGE_B, g);
    sNear = std::min(S_RANGE_A, g * 0.25f);
    SetState(0);
}

// orig: 0x00178CD8 + 0x001791C8
void JOBFOLLOW::SetState(int n)
{
    const int old = st;
    if (n == old) return;
    st = n;
    tSt = g_clock.t;
    if (st < 0) return;
    if (st < 2)
    {
        if (static_cast<unsigned>(old) < 2) return;
        EndChildJob(&pchild);
        auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
        o->nAnim = kMove;
        if (kMove == 8) o->ploFace = ploArg;
        o->Enter();
        posMoved = glm::vec4(PosFollow(this), 0.0f);
        tLeft = T_STUCK;
    }
    else if (st < 5)
    {
        if (old == 2 || old == 4 || old == 3) return;
        EndChildJob(&pchild);
        auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9E));
        o->ploFace = ploArg;
        o->Enter();
    }
}

// orig: 0x00178D00 (an actor's follower: orig3 0x1D8AC0, within +0x44 of the path's last point in xy with no open-curve
// test (posEnd: JOBACTORFOLLOW::Follow); SLY3_FOLLOWA8=1: Sly 2's)
bool JOBFOLLOW::FArrived() const
{
    static const bool s_fOld = std::getenv("SLY3_FOLLOWA8") != nullptr;
    if (pactor && !s_fOld) return DistXy(PosFollow(this), glm::vec3(posEnd)) <= sArrive;
    if (!fOpen) return false;
    return DistXy(PosFollow(this), glm::vec3(posEnd)) <= sArrive;
}

// orig: 0x00178D90
void JOBFOLLOW::Follow(const CRV* p, int fRev)
{
    fReverse = fRev;
    pcrv = p;
    if (0.0f <= sStart)
    {
        s = SNearestFrom(p, PosFollow(this), sStart);
        sStart = -1.0f;
    }
    else s = SNearest(p, PosFollow(this));
    if (p->fClosed)
    {
        fOpen = 0;
        return;
    }
    fOpen = 1;
    sEnd = fReverse ? SStart(p) : SLengthCrv(p);
    glm::vec3 q;
    EvalCrvS(p, sEnd, &q, nullptr);
    posEnd = glm::vec4(q, 0.0f);
}

// orig: 0x001792E8
bool JOBFOLLOW::FStuck() const
{
    if (st >= 2 || st < 0) return false;
    return tLeft < 0.0f;
}

// orig: 0x00177F78
void JOBFOLLOW::Steer177F78()
{
    ALO* palo = PaloFollow(this);
    const glm::vec3 posSelf = PosFollow(this);
    // the actor's region entry's region (ALO +0xE8 -> +0xDC -> +0x10, kept by the ALO's update 0x1F36E0)
    const REGENT* pregentSelf = Pregent(palo);
    NAVREGION* preg = pregentSelf && pregentSelf->nGenNav == NGenNav() ? pregentSelf->preg : nullptr;
    if (!preg) preg = PregionAt(posSelf, false);  // (not placed yet, e.g. a harness's imported world)
    bool fRev = fReverse != 0;
    glm::vec3 posPath, dirPath;
    {
        const float g = fRev ? s - S_JOB_AHEAD : s + S_JOB_AHEAD;
        const float t = SWrapCrv(pcrv, g);
        const float s0 = s;
        s = SNearestFrom(pcrv, posSelf, t, &posPath, &dirPath);  // (0x1E7380 writes +0x34)
        static const int s_oidDebug = std::getenv("SLY2_AI_DEBUG") ? std::atoi(std::getenv("SLY2_AI_DEBUG")) : -1;
        if (palo->oid == s_oidDebug)
            std::fprintf(stderr, "follow %d: s %.3f -> t %.3f -> %.3f (crv %s closed %d n %zu len %.1f) pos %.1f %.1f %.1f path %.1f %.1f\n",
                         palo->oid, s0, t, s, pcrv == PcrvFollowOwn(this) ? "own" : "world", pcrv->fClosed, pcrv->apos.size(),
                         SLengthCrv(pcrv), posSelf.x, posSelf.y, posSelf.z, posPath.x, posPath.y);
    }
    if (st == 1 || st == 4)
    {
        fRev = nWay != 2;
        const float g = fRev ? sOther - S_JOB_AHEAD : sOther + S_JOB_AHEAD;
        const float t = SWrapCrv(pcrvOther, g);
        sOther = SNearestFrom(pcrvOther, posSelf, t, &posPath, &dirPath);
    }
    dirPath = UnitOr(Horiz(dirPath), AXIS_X);
    float gAhead;
    {
        const float d = DistXy(posPath, posSelf);
        sTarget = d;
        const float g = Clamp(Poly2(AG_FOLLOW_SPEED, d), G_FOLLOW_LO, G_FOLLOW_HI);
        gAhead = fRev ? -g : g;
    }
    float sv;
    glm::vec3 posGoal, dirGoal;
    // (orig3 0x1D8140: a free run (+0xA0) neither stops at the arrival nor clamps at the path's end)
    if (!fFree && FArrived())
    {
        sv = 0.0f;
        dirGoal = AXIS_X;
        posGoal = posSelf;
    }
    else
    {
        sv = SV_FOLLOW;
        if (st == 1 || st == 4)
        {
            posGoal = posPath + dirPath * gAhead;
            dirGoal = dirPath;
        }
        else if (static_cast<unsigned>(st) < 5)
        {
            if (pcrv == PcrvFollowOwn(this))
            {
                const float lo = -s;
                const float hi = SLengthCrv(pcrv) - s;
                const float step = fFree ? gAhead : Clamp(gAhead, lo, hi);
                if (gAhead != step) sv = 0.0f;
                posGoal = posPath + dirPath * step;
                dirGoal = dirPath;
            }
            else
            {
                float t;
                if (pcrv->fClosed) t = SWrapCrv(pcrv, s + gAhead);
                else
                {
                    const float lo = -s;
                    const float hi = SLengthCrv(pcrv) - s;
                    const float step = Clamp(gAhead, lo, hi);
                    if (gAhead != step) sv = 0.0f;
                    t = s + step;
                }
                EvalCrvS(pcrv, t, &posGoal, &dirGoal);
            }
        }
    }
    if (fRev) dirGoal = -dirGoal;
    const glm::vec3 velGoal = dirGoal * sv;
    if (fFirst)
    {
        vel = glm::vec4(velGoal, 0.0f);
        pos = glm::vec4(posGoal, 0.0f);
        fFirst = 0;
    }
    // the spring toward the point
    glm::vec3 acc = (velGoal - glm::vec3(vel)) * K_SPRING_V + (posGoal - glm::vec3(pos)) * K_SPRING_X;
    // pushed apart from the other actors on the region (its members +0x118: their predicted positions) and turned
    // around them
    if (!fNoAvoid && preg)
    {
        // (the actor's own entry: its REGENT; the harnesses' imported lists: by object)
        float rSelf = pregentSelf ? pregentSelf->sRadius : 0.0f, mSelf = pregentSelf ? pregentSelf->gMass : 0.0f;
        bool fSelf = pregentSelf != nullptr;
        for (const auto& m : preg->amember)
            if (m.plo == palo && !m.pre) rSelf = m.r, mSelf = m.m, fSelf = true;  // (a harness's imported entry)
        const size_t cmember = preg->amember.size();
        for (size_t imember = 0; imember < cmember && imember < preg->amember.size(); ++imember)
        {
            const NAVREGION::MEMBER& mm = preg->amember[imember];
            const NAVREGION::MEMBER m{mm.plo, mm.pre ? mm.pre->dz : mm.dz, mm.pre ? mm.pre->sRadius : mm.r,
                                     mm.pre ? mm.pre->gMass : mm.m, mm.pre};
            if (m.r == 0.0f || m.m == 0.0f || !m.plo || m.plo == palo || !fSelf) continue;
            glm::vec3 q = PosAi(m.plo);
            q.z += m.dz;
            glm::vec3 v7 = posSelf - q;
            if (DZ_AVOID < std::fabs(v7.z)) continue;
            glm::vec3 ov(0.0f);
            if (FCidDerivedFrom(m.plo->Cid(), S3CID(0x30))) ov = VelAloPos(static_cast<ALO*>(m.plo));  // vt slot 33
            const glm::vec3 pred = q + ov * T_PREDICT;
            const glm::vec3 v4 = glm::vec3(pos) - pred;
            v7 = Horiz(v7);
            const glm::vec3 b = Horiz(v4);
            // 0x11EE08: the point of the segment v7 - b nearest the origin
            glm::vec3 c;
            {
                const glm::vec3 d = b - v7;
                float t = glm::dot(-v7, d) / glm::dot(d, d);
                if (!(t >= 0.0f)) t = 0.0f;
                else if (1.0f < t) t = 1.0f;
                c = v7 + d * t;
            }
            const float len = glm::length(c);
            const glm::vec3 cu = UnitOr(c, AXIS_X);
            const float gap = std::max(0.0f, (len - m.r) - rSelf);
            const float ratio = m.m / (m.m + mSelf);
            static const int s_oidDbgM = std::getenv("SLY2_AI_DEBUG") ? std::atoi(std::getenv("SLY2_AI_DEBUG")) : -1;
            if (palo->oid == s_oidDbgM)
                std::fprintf(stderr, "follow %d member %d at %.1f %.1f %.1f r %.0f m %.0f gap %.1f\n", palo->oid, m.plo->oid, q.x, q.y, q.z,
                             m.r, m.m, gap);
            if (gap < S_PUSH)
            {
                const float a = gap / S_PUSH;
                acc += cu * ((ratio * (1.0f - a)) * K_PUSH);
            }
            if (!(gap < S_TURN)) continue;
            float f5 = 1.0f - gap / S_TURN;
            const glm::vec3 dir = UnitOr(v7, AXIS_X);
            const float dd = glm::dot(dir, StepPhysOf(palo).matHeading[0]);
            f5 *= Clamp(Poly2(AG_TURN, dd), G_CLAMP_LO, G_CLAMP_HI);
            if (f5 == 0.0f) continue;
            const glm::vec3 side = glm::cross(AXIS_Z, dirGoal);
            if (pcrv != PcrvFollowOwn(this) && glm::dot(cu, side) < 0.0f) f5 = -f5;
            acc += glm::cross(cu, AXIS_Z) * ((ratio * f5) * K_TURN);
        }
    }
    const float dt = g_clock.dt;
    acc = Horiz(acc);
    const glm::vec3 v0(vel), p0(pos);
    glm::vec3 v1 = v0 + acc * dt;
    glm::vec3 p1 = p0 + v0 * dt + acc * (dt * (dt * 0.5f));
    if (!fNoAvoid && preg)
    {
        glm::vec3 q;
        if (FKeepOnNav(preg, p1, &q))
        {
            const glm::vec3 c = Horiz(q - p1);
            const float l = glm::length(c);
            const glm::vec3 n = UnitOr(c, AXIS_X);
            if (S_KEEP < l)
            {
                const float d = glm::dot(v1, n);
                p1 = q;
                if (d < 0.0f) v1 = v1 - n * d;
            }
        }
    }
    if (static const char* s_sz = std::getenv("SLY2N_STEERPRINT"); s_sz && (st == 1 || st == 4) && palo->oid == std::atoi(s_sz))
        std::printf("steer %d t %.3f st %d way %d sOther %.1f/%.1f self %.0f %.0f path %.0f %.0f dir %.2f %.2f ahead %.1f goal %.0f %.0f pos %.0f %.0f -> %.0f %.0f\n",
                    palo->oid, g_clock.t, st, nWay, sOther, pcrvOther ? SLengthCrv(pcrvOther) : 0.0f, posSelf.x, posSelf.y, posPath.x, posPath.y,
                    dirPath.x, dirPath.y, gAhead, posGoal.x, posGoal.y, p0.x, p0.y, p1.x, p1.y);
    pos = glm::vec4(p1, 0.0f);
    vel = glm::vec4(v1, 0.0f);
}

// orig: 0x001789F8
void JOBFOLLOW::Update1789F8()
{
    AIJOB::Update();
    Steer177F78();
    const glm::vec3 posSelf = PosFollow(this);
    int s0;
    do
    {
        s0 = st;
        switch (s0)
        {
        case 0: case 2: case 3:
        {
            if (!fNoAvoid)
            {
                NAVREGION* preg = PregionAt(PosFollow(this), false);
                NAVPOLY* ppoly = nullptr;
                nWay = NNavWay(posSelf, preg, pcrv, fReverse == 0 ? 1 : 0, &ppoly, &g60, s);
                pcrvOther = ppoly ? ppoly->pcrv : nullptr;
                if (static const char* s_sz = std::getenv("SLY2N_PATHSTEPPRINT"); s_sz && ppoly && PaloFollow(this)->oid == std::atoi(s_sz))
                    std::fprintf(stderr, "follow %d t %.3f st %d way %d poly %d (cid 0x%X kind %d) at %.0f %.0f %.0f\n", PaloFollow(this)->oid, g_clock.t, st, nWay,
                                 ppoly->plo ? ppoly->plo->oid : -1, ppoly->plo ? ppoly->plo->Cid() : 0, ppoly->kind, posSelf.x, posSelf.y, posSelf.z),
                    ppoly->plo && ppoly->plo->paloParent && std::fprintf(stderr, "  owner %d cid 0x%X at %.0f %.0f %.0f box %.0f %.0f .. %.0f %.0f\n", ppoly->plo->paloParent->oid,
                                 ppoly->plo->paloParent->Cid(), PosLoWorld(ppoly->plo->paloParent).x, PosLoWorld(ppoly->plo->paloParent).y, PosLoWorld(ppoly->plo->paloParent).z,
                                 ppoly->posMin.x, ppoly->posMin.y, ppoly->posMax.x, ppoly->posMax.y);
                switch (nWay)
                {
                case 3: case 4: SetState(3); break;
                case 1: case 2:
                {
                    const float sNow = SNearest(pcrvOther, posSelf);
                    const float d = DsCrv(pcrvOther, sNow, g60);
                    if (80.0f < std::fabs(d))
                    {
                        sOther = sNow;
                        SetState(1);
                    }
                    else nWay = 0;
                    break;
                }
                default: break;
                }
            }
            if (nWay == 0)
            {
                const float r = st != 0 ? sFar : sNear;
                const float d = DistXy(posSelf, glm::vec3(pos));
                SetState(r < d ? 0 : 2);
            }
            break;
        }
        case 1: case 4:
        {
            // (the polygon's object alive (bit 60), its +0x1D8 owner none)
            if (!pcrvOther) SetState(0);
            else if (std::fabs(DsCrv(pcrvOther, sOther, g60)) < 80.0f) SetState(0);
            else
            {
                const float r = st != 1 ? sFar : sNear;
                const float d = DistXy(posSelf, glm::vec3(pos));
                SetState(r < d ? 1 : 4);
            }
            break;
        }
        default: break;
        }
    } while (st != s0);
}

// orig3: 0x001D89B0: the base update, the step 0x1D8140, then the state by the radius around the steered point: the near
// one in state 0, the far one else; outside 0 (moving), inside 1 (natively 2). Sly 3 routes round the polygons when the
// path is built (NavPathCrv3), so it has no nav-way states (Sly 2's 0x1789F8 states 1 / 3 / 4, NNavWay)
void JOBFOLLOW::Update89B0()
{
    AIJOB::Update();
    Steer177F78();
    const glm::vec3 posSelf = PosFollow(this);
    int s0;
    do
    {
        s0 = st;
        const float r = st == 0 ? sNear : sFar;
        SetState(r < DistXy(posSelf, glm::vec3(pos)) ? 0 : 2);
    } while (st != s0);
}

// orig: 0x00178EE0 (orig3: 0x1D8BF0 = 0x1D89B0, then the drive; SLY3_FOLLOWA7=1: Sly 2's update 0x1789F8)
void JOBFOLLOW::Update()
{
    static const bool s_fOld = std::getenv("SLY3_FOLLOWA7") != nullptr;
    if (s_fOld) Update1789F8();
    else Update89B0();
    if (static const char* s_sz = std::getenv("SLY2N_FOLLOWPRINT"); s_sz && pguard && pguard->palo && pguard->palo->oid == std::atoi(s_sz))
        std::printf("follow %d t %.3f s %.2f st %d arrive %.1f near %.1f far %.1f target %.2f pos %.2f %.2f vel %.2f %.2f end %.2f %.2f open %d\n",
                    pguard->palo->oid, g_clock.t, s, st, sArrive, sNear, sFar, sTarget, pos.x, pos.y, vel.x, vel.y, posEnd.x, posEnd.y, fOpen);
    if (static_cast<unsigned>(st) >= 2) return;
    const glm::vec3 posSelf = PosGuard(pguard);
    const glm::vec3 d = Horiz(glm::vec3(pos) - posSelf);
    const float dist = std::sqrt(d.x * d.x + d.y * d.y);
    const float sp20 = Clamp(Poly2(AG_SPEED, dist), G_CLAMP_LO, G_CLAMP_HI);
    JOBMOVE* pmove = pchild && FJobCidDerivedFrom2(pchild->cid, 0x9D) ? static_cast<JOBMOVE*>(pchild) : nullptr;
    KINDE* pe = pmove ? pmove->pkinde : nullptr;
    if (pe && pe->k == 0)
    {
        if (pe->pasega) SetAsegaSpeed(pe->pasega, uSpeed * sp20);
        SetMoveHeading(&pguard->move, std::atan2(d.y, d.x));
    }
    else if (pe && pe->k == 3)
    {
        // orig 0x178EE0: the path offset in the actual object's frame; the first authored clip's mean
        // horizontal speed scales it before the directional player selects a clip (0x20CB28).
        auto* pk = static_cast<K3PLAY*>(pe->pvState);
        if (pk && pe->pk3)
        {
            const XF* px = pguard->palo->apxfRef[2];
            const glm::mat3 m = px ? glm::mat3(px->matWorld) : glm::mat3(1.0f);
            const glm::vec3 local = glm::transpose(m) * d;
            const glm::vec4 v = pe->pk3->ae[0].vel;
            const float speed = (uSpeed * sp20) * std::sqrt(v.x * v.x + v.y * v.y);
            const float len = std::sqrt(glm::dot(local, local));
            const glm::vec3 dir = len < 1e-4f ? glm::vec3(0.0f) : local * (1.0f / len);
            SelectK3(pk, dir * speed);
            if (pk->pasega) SetAsegaSpeed(pk->pasega, sp20);
        }
    }
    const glm::vec3 e = posSelf - glm::vec3(posMoved);
    if (S_MOVED < glm::length(e))
    {
        tLeft = T_STUCK;
        posMoved = glm::vec4(posSelf, 0.0f);
    }
    else tLeft = tLeft - g_clock.dt;
}

// ---- 0xA9: a command list ----

// orig: 0x00171228
void JOBSCRIPT::Init() { AddGuardState(pguard, 0x21); }

// orig: 0x00171398
void JOBSCRIPT::Exit()
{
    AIJOB::Exit();
    UnlockJob(this);
    SetTarget(nullptr, 0, nullptr);
    RemoveGuardState(pguard, 0x21);
}

// orig: 0x00171258
void JOBSCRIPT::SetTarget(CMDLIST* pl, int fFrom, const SAVEDSCRIPT* ps)
{
    if (pl == pcmdlist) return;
    if (pcmdlist)
    {
        EndChildJob(&pchild);
        Script(3);
        pframe.reset();  // 0x256EE0 / 0x2580A8, after the old stop handler
        psidebag.reset();
        ploNear = nullptr;
        pcmd = nullptr;
        fRunning = 0;
        fFromReact = 0;
        RestoreKind3();  // (s3-ai-4) orig3 0x1978D0
    }
    pcmdlist = pl;
    if (!pl) return;
    pframe = pl->pframe;  // 0x256EE0, before the new start handler
    Script(2);
    fFromReact = fFrom;
    if (ps && ps->pcmd)
    {
        pcmd = ps->pcmd;
        psaved = ps;
        ploNear = ps->plo;
    }
    else
    {
        ploNear = pcmdlist;
        pcmd = pcmdlist->PcmdFirst();  // 0x171338: the list after the start handler
    }
    if (std::getenv("SLY2N_SCPTPRINT") && pcmdlist)
    {
        std::fprintf(stderr, "ai: list %d of guard %d:", pcmdlist->oid, pguard && pguard->palo ? pguard->palo->oid : -1);
        for (const auto& pc : pcmdlist->acmd) std::fprintf(stderr, " [op %d oid %d]", pc->op, pc->oid);
        std::fprintf(stderr, "\n");
    }
    if (pcmd) Execute(pcmd);
    psaved = nullptr;
}

// orig: 0x001713E8
void JOBSCRIPT::Update()
{
    AIJOB::Update();
    // (PC safety net, not in the original: a list that loops back through instant commands only (a marker seek with
    // nothing that runs, e.g. v_ext's heist guard 140133 on list 2465) spun here forever inside one frame; after 256
    // commands the list goes on next frame, noted once)
    int cstep = 0;
    while (pcmd)
    {
        if (FRunning()) return;
        if (++cstep > 32)
        {
            static bool s_fNoted = false;
            if (!s_fNoted) std::fprintf(stderr, "sly3: a guard's command list %d loops without a running command (yielded)\n",
                                        pcmdlist ? pcmdlist->oid : -1);
            s_fNoted = true;
            return;
        }
        CMD* pnext = pcmdlist ? pcmdlist->PcmdNext(pcmd) : nullptr;
        pcmd = pnext;
        if (!pnext) return;
        Execute(pnext);
    }
}

void JOBSCRIPT::SetState(int) {}

// orig: 0x00171C98 (the command cursor; 0x1711F0 finds the first matching kind-9 marker) (orig3: 0x198348, the same C in the Sly 3 decomp)
void JOBSCRIPT::SeekMarker(OID oid)
{
    if (!pcmdlist) return;
    if (fRunning)
    {
        EndChildJob(&pchild);
        fRunning = 0;
    }
    pcmd = nullptr;
    for (const auto& p : pcmdlist->acmd)
        if (p->op == 9 && p->oid == oid)
        {
            pcmd = p.get();
            break;
        }
}

// orig: 0x001715B8
LO* JOBSCRIPT::PloNear(OID oid)
{
    // 0x15E938(G, near ? 4 : 5, oid, near)
    return ploNear ? PloFindSwNearest(ploNear, oid) : PloFindSwAny(oid);
}

// orig: 0x00171468
bool JOBSCRIPT::FRunning()
{
    if (!fRunning) return false;
    switch (pcmd->op)
    {
    case 6:
        if (pguard->kMove == -1)
        {
            if (pchild && static_cast<JOBPATHSTEP*>(pchild)->FDone()) fRunning = 0;
        }
        else if (pguard->kMove == 0)
        {
            if (pchild && static_cast<JOBRAIL*>(pchild)->FDone()) fRunning = 0;  // orig: 0x17CE30
        }
        else if (pguard->kMove == 1)
        {
            if (pchild && static_cast<JOBLADDER*>(pchild)->FDone()) fRunning = 0;  // orig: 0x17D188
        }
        break;
    case 7:
        // (Sly 3 0x197A60: the arrival ends the command; Sly 2's turn to the goal's facing (SetMoveHeading +0x48) is gone)
        if (pchild && static_cast<JOBGOTO*>(pchild)->NArrived()) fRunning = 0;
        break;
    case 5:
        if (pcmd->g8 < g_clock.t - tCmd) fRunning = 0;
        break;
    case 13: case 14:
        if (pchild && static_cast<JOBMOVE*>(pchild)->st == 1) fRunning = 0;  // 0x174FB8
        break;
    default: break;
    }
    if (!fRunning)
    {
        EndChildJob(&pchild);
        RestoreKind3();  // (s3-ai-4) orig3 0x197B7C
    }
    return fRunning != 0;
}

// orig3: 0x001983A8 (Sly 3 only; ops 6 / 7's clip word): the guard's kind entry of the state (Sly 3's index) replaced
// by the object with the flags while the command runs; the replaced oid / flags kept (an entry of kind 2 or more keeps
// the oid kept before) for 0x198490
void JOBSCRIPT::OverrideKind3(int istate3, OID oid, int grf)
{
    const int i2 = IstateGuard2FromIstate3(istate3);
    if (i2 < 0 || i2 >= 64) return;
    const uint64_t mask = GrfStateBit(i2);
    KINDE* pe = nullptr;
    for (KINDE& e : pguard->akinde)
        if (e.mask == mask) pe = &e;  // 0x255418 (the exact mask; none: nothing replaced)
    if (!pe) return;
    if (pe->k == 0 || pe->k == 1) oidKindSaved = pe->plo ? pe->plo->oid : pe->oid;
    else if (pe->k == -1) oidKindSaved = pe->oid;
    istateKindSaved = i2;
    grfKindSaved = pe->grf;
    SetGuardKindeResolved(pguard, mask, oid, grf);  // 0x2534C0
}

// orig3: 0x00198490 (from SetTarget and FRunning's end): the replaced entry put back
void JOBSCRIPT::RestoreKind3()
{
    if (istateKindSaved == -1) return;
    SetGuardKindeResolved(pguard, GrfStateBit(istateKindSaved), oidKindSaved, grfKindSaved);
    oidKindSaved = -1;
    grfKindSaved = 0;
    istateKindSaved = -1;
}

namespace
{
// orig: 0x001710F8 (0x171AF8 with the guard's position): an object's place and heading for a command: none, the
// guard's place; a path (cid 0xA), its point nearest the guard and its direction there; else its position and its
// matrix's x row
void GetCmdAim(GUARD* pg, LO* po, glm::vec3* ppos, float* prad)
{
    const glm::vec3 posG = PosAi(pg->palo);
    glm::vec3 pos = posG;
    float rad = 0.0f;
    if (po && FIsLoDerivedFrom(po, S3CID(0xA)))
    {
        glm::vec3 dir(1.0f, 0.0f, 0.0f);
        if (const CRV* pcrv = PcrvFromLo(po)) NearestCrvAll(pcrv, posG, &pos, &dir, nullptr, nullptr);
        rad = std::atan2(dir.y, dir.x);
    }
    else if (po)
    {
        pos = PosAi(po);
        if (FIsLoDerivedFrom(po, S3CID(0x30)))
        {
            const glm::mat4 m = MatJtLo(po);  // vt slot 31 (the object record +0x60)
            rad = std::atan2(m[0][1], m[0][0]);
        }
        else if (const LOX* plox = dynamic_cast<const LOX*>(po))
        {
            const glm::mat4 m = plox->pxf ? plox->pxf->matWorld * plox->mat : plox->mat;
            rad = std::atan2(m[0][1], m[0][0]);
        }
    }
    if (ppos) *ppos = pos;
    if (prad) *prad = rad;
}

// orig: 0x00171B60: the guard placed there facing rad, still (0x20B210: its kind's mover reset (TODO(ai): kinds 1 /
// 3's 0x204F78); slots 29 / 30 position and rotation, 35 / 36 the velocities zero)
void PlaceGuard(GUARD* pg, const glm::vec3& pos, float rad)
{
    ALO* palo = pg->palo;
    // The command gives the object position; SetStepPos derives the floor point from vecBase.
    if (STEP* pstep = PstepFromLo(palo)) SetStepPos(pstep, pos);
    else SetAloPos(palo, pos);
    SetStepPhysHeading(palo, rad);  // 0x204660
    if (STEP* pstep = PstepFromLo(palo)) SetStepRotation(pstep, St(pg).matHeading);
    else SetAloRotation(palo, St(pg).matHeading);
    SetAloVelocityTo(palo, glm::vec3(0.0f));
    SetAloAngVelocityTo(palo, glm::vec3(0.0f));
}
}  // namespace

// ---- 0xAE: class 0x3C's command list near Sly ----

namespace
{
// orig 0x2E1E40: the game's Sly (the first loaded class-0x35 object)
LO* PloSly()
{
    if (!g_psw) return nullptr;
    for (LO* p : g_psw->mpcidaplo[S3CID(0x35)])
        if (!p->ploCloneOf) return p;
    return nullptr;
}
}  // namespace

// orig: 0x001BA560 (orig3: the job 0xD7 adds state 55 = native 37)
void JOBPROX::Init()
{
    AIJOB::Init();
    st = -1;
    AddGuardState(pguard, 0x25);
}
// orig: 0x001BA598 (orig3: 0x1638F8: state 1, waiting for the object to come near; Sly 2 started in 0)
void JOBPROX::Enter()
{
    AIJOB::Enter();
    SetProxState(1);
}
// orig: 0x001BA5C8
void JOBPROX::Exit()
{
    SetProxState(-1);
    AIJOB::Exit();
    RemoveGuardState(pguard, 0x25);
}
namespace
{
// a guard's option field (orig3 STEPGUARD options 486..492, EOPIDs 359..365: the guard's own words, which a script's
// option set changes at any time; natively the object's option field, Sly 3's init 0x250868 values as defaults)
float GGuardProx(GUARD* pg, uint32_t ib, float gDefault)
{
    if (!pg->palo) return gDefault;
    uint32_t u;
    std::memcpy(&u, &gDefault, 4);
    u = pg->palo->U32Field(0, ib, u);
    float g;
    std::memcpy(&g, &u, 4);
    return g;
}
// orig3: 0x11FB88 on the object's position in the guard's frame (0x1C9428(0, guard, pos)): within the cylinder {radius
// +ib, z lo +ib+4, z hi +ib+8} around the guard (inner +0x1178 {600, -300, 300}, outer +0x1184 {1300, -500, 500})
bool FProxInside(GUARD* pg, LO* plo, uint32_t ib, const float agDefault[3])
{
    if (!plo || !pg->palo) return false;
    const glm::mat4 m = sly3::MatLoWorld3(pg->palo);
    const glm::vec3 q = glm::vec3(glm::inverse(m) * glm::vec4(glm::vec3(sly3::MatLoWorld3(plo)[3]), 1.0f));
    const float r = GGuardProx(pg, ib, agDefault[0]);
    if (r < glm::length(glm::vec2(q))) return false;
    return !(q.z < GGuardProx(pg, ib + 4, agDefault[1]) || GGuardProx(pg, ib + 8, agDefault[2]) < q.z);
}
const float c_agProxInner[3] = {600.0f, -300.0f, 300.0f};
const float c_agProxOuter[3] = {1300.0f, -500.0f, 500.0f};
}  // namespace

// orig: 0x001BA828 (orig3: 0x163C10: leaving 0 saves the list's place (0x1982C8 into the guard's +0x1168); 0 runs the
// list (0xD3 with it and the place), 1 stands facing the object (0xCA with +0x3C), -1 the job done (0x238AB8))
void JOBPROX::SetProxState(int n)
{
    if (n == st) return;
    GUARD* pg = pguard;
    if (st == 0 && pchild) static_cast<JOBSCRIPT*>(pchild)->Save(&pg->saved1090);  // 0x171C18
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    if (std::getenv("SLY2N_PROXPRINT"))  // (debug: the proximity job's states: 0 near (the list), 1 away, -1 done)
        std::fprintf(stderr, "prox %d (%p world %d): state %d t %.3f target %d wait %.2f distance %.0f\n", pg->palo ? pg->palo->oid : -1,
                     (void*)pg->palo, pg->palo ? int(pg->palo->fInWorld) : -1, n, g_clock.t,
                     ploTarget ? ploTarget->oid : -1, GGuardProx(pg, 0x1174, 7.0f),
                     ploTarget && pg->palo ? glm::length(PosAi(pg->palo) - PosAi(ploTarget)) : -1.0f);
    if (n == 0)
    {
        auto* o = static_cast<JOBSCRIPT*>(PjobPush(pg, 0xA9));
        o->SetTarget(dynamic_cast<CMDLIST*>(plist), 0, &pg->saved1090);
        o->Enter();
    }
    else if (n == 1)
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9E));
        o->ploFace = ploTarget;
        o->Enter();
    }
}
// orig: 0x001BA608 (orig3: 0x163968): 0 (running the list) -> 1 once the object leaves the outer cylinder, -1 when the
// list is done; 1 -> 0 once it is within the inner one, else after the wait (+0x1174) the task broadcast 0x52 with the
// guard (the follow / tail mission's "lost him") and the job over. While running the list in Sly 3's state 14 (native
// 9) the follow speed is the curve +0x11A0 prescaled by 1 / the outer radius (0x11EAD0) at the xy distance, clamped
// by +0x11B0, given to the follower (0xF0 +0xB4, native 0xA7 uSpeed) or the rail (0xDF +0x38, native 0xB8)
void JOBPROX::Update()
{
    AIJOB::Update();
    GUARD* pg = pguard;
    while (!FJobDone(this))
    {
        const int prior = st;
        if (st == 0)
        {
            if (!FProxInside(pg, ploTarget, 0x1184, c_agProxOuter)) SetProxState(1);
            else if (auto* p = dynamic_cast<JOBSCRIPT*>(pchild); p && p->FDone()) SetProxState(-1);   // (0x238AD0)
        }
        else if (st == 1)
        {
            if (FProxInside(pg, ploTarget, 0x1178, c_agProxInner)) SetProxState(0);
            else if (GGuardProx(pg, 0x1174, 7.0f) <= g_clock.t - tSt)
            {
                Broadcast3(0x52, pg->palo);
                SetProxState(-1);
            }
        }
        if (prior == st) break;
    }
    if (st == 0 && FGuardState(pg, 9) && ploTarget)
    {
        const float s = GGuardProx(pg, 0x1184, c_agProxOuter[0]);
        const float k = s != 0.0f ? 1.0f / s : 0.0f;
        const float c0 = GGuardProx(pg, 0x11A0, 2.35f), c1 = GGuardProx(pg, 0x11A4, -0.67f) * k,
                    c2 = GGuardProx(pg, 0x11A8, 0.02f) * k * k;
        const float d = glm::length(glm::vec2(PosAi(pg->palo) - PosAi(ploTarget)));
        float g = c0 + d * (c1 + d * c2);
        const float gLo = GGuardProx(pg, 0x11B0, 1.75f), gHi = GGuardProx(pg, 0x11B4, 2.15f);
        g = g < gLo ? gLo : (gHi < g ? gHi : g);
        if (auto* pf = static_cast<JOBFOLLOW*>(PjobFind(pg, 0xA7))) pf->uSpeed = g;
        else if (auto* rail = static_cast<JOBRAIL*>(PjobFind(pg, 0xB8))) rail->uSpeed = g;
    }
}

// ---- 0xBE: across a link between regions; 0xBF: to a way-point ----

namespace
{
// orig 0x001C1FA0: the guard's floor probe (+0x218) within r (xy) of the record's point seen from it (always for
// class 0x40)
bool FNearRecord(const GOAL& g, GUARD* pg, float r)
{
    if (FIsLoDerivedFrom(pg->palo, S3CID(0x40))) return true;
    const glm::vec3 a = PosGuardProbe(pg);
    const glm::vec3 b = PosGoal(g, a);
    return glm::length(glm::vec2(a - b)) <= r;
}
}  // namespace

// orig 0x0017D608: the point moved up to the first surface the line from it to 5000 above (D_002BE750 0 / D_002BE754
// 5000) meets in the world's geometry (0x1B44D8)
bool FSnapPosToSurfaceAbove(glm::vec3* ppos)
{
    std::vector<SOE*> apsoe;
    if (g_psw)
        for (LO* plo : g_psw->mpcidaplo[S3CID(0x31)])
            for (SOE& soe : static_cast<ALO*>(plo)->asoe)
                if (!soe.f48) apsoe.push_back(&soe);
    LSG lsg;
    if (!PsoeHitTestLineObjects(0, *ppos + AXIS_Z * 0.0f, *ppos + AXIS_Z * 5000.0f, apsoe, &lsg)) return false;
    *ppos = lsg.pos1;
    return true;
}

// orig: 0x0017E3A0
void JOBLINK::Init()
{
    AIJOB::Init();
    st = -1;
    AddGuardState(pguard, 0x2C);  // 0x209890
}

// orig: 0x0017E3D8: locked, then the first record after the begin (the guard is at the begin)
void JOBLINK::Enter()
{
    AIJOB::Enter();
    LockJob(this);
    NextRecord();
}

// orig: 0x0017E410
void JOBLINK::Exit()
{
    AIJOB::Exit();
    SetState(-1);
    UnlockJob(this);
    RemoveGuardState(pguard, 0x2C);  // 0x209970
}

// orig: 0x0017E580: the next record (the link's +0x50 count), else done (-1, unlocked)
void JOBLINK::NextRecord()
{
    ++irec;
    if (plink && irec < static_cast<int>(plink->agoal.size()))
    {
        SetState(-1);
        SetState(0);
        return;
    }
    SetState(-1);
    UnlockJob(this);
}

// orig: 0x0017E6B0
void JOBLINK::SetState(int n)
{
    if (n == st) return;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    if (std::getenv("SLY2N_GOTODEBUG"))
        std::printf("joblink: t %.3f guard %d link %d kind %d rec %d state %d at %.0f %.0f %.0f\n", g_clock.t, pg->palo->oid,
                    plink ? plink->plo->oid : -1, plink ? plink->kind : -1, irec, n, PosAi(pg->palo).x, PosAi(pg->palo).y, PosAi(pg->palo).z);
    if (!plink || irec < 0 || irec >= static_cast<int>(plink->agoal.size())) return;
    const GOAL& rec = plink->agoal[static_cast<size_t>(irec)];
    switch (n)
    {
    case 0:
        if (plink->kind == 0)
        {
            // walked: the guard's own path (+0x294) straight to the record's point, a deadline of its xy length / 75
            // (at least 2 s, D_002BE7B0 / D_002BE7B4); the follower's +0x40 1, its arrival +0x64 10
            auto* o = static_cast<JOBFOLLOW*>(PjobPush(pg, 0xA7));
            CRV* b = &pg->crv294;
            const glm::vec3 pos = PosAi(pg->palo);
            const glm::vec3 q = PosGoal(rec, pos);
            const float len = glm::length(glm::vec2(pos - q));
            const float g = len / 75.0f;
            tEnd = g_clock.t + (g < 2.0f ? 2.0f : g);
            b->crvk = 0;
            b->fClosed = 0;
            b->apos = {pos, q};
            b->ag = {0.0f, 1.0f};
            RecalcCrv(b, glm::mat4(1.0f));  // 0x1E6180
            o->fNoAvoid = 1;
            o->sArrive = 10.0f;
            o->Follow(b, 0);
            o->Enter();
        }
        else if (plink->kind == 1)
        {
            // orig 0x17E628: jumped: the use job to the record's point (+0x68 1)
            auto* o = static_cast<JOBUSE*>(PjobPush(pg, 0xAC));
            o->nExtra = 1;
            o->pos = PosGoal(rec, PosAi(pg->palo));
            o->Enter();
        }
        break;
    case 1:
    {
        auto* o = static_cast<JOBNAVPOINT*>(PjobPush(pg, 0xBF));
        o->goal = rec;
        o->Enter();
        break;
    }
    default: break;
    }
}

// orig: 0x0017E458
void JOBLINK::Update()
{
    AIJOB::Update();
    if (st == -1) return;  // 0x17E570
    GUARD* pg = pguard;
    if (!plink) return;
    switch (st)
    {
    case 1:
        if (pchild && static_cast<JOBNAVPOINT*>(pchild)->FDone()) NextRecord();
        break;
    case 0:
        if (plink->kind == 1)
        {
            if (pchild && static_cast<JOBMOVE*>(pchild)->st == 1)  // 0x174FB8
            {
                if (FNearRecord(plink->agoal[static_cast<size_t>(irec)], pg, 25.0f)) NextRecord();  // 0x17E5F0
                else SetState(1);
            }
        }
        else if (plink->kind == 0)
        {
            if (tEnd < g_clock.t) SetState(1);
            else
            {
                // the guard's area region (ALO +0xE8 -> +0xDC -> +0x10, kept by 0x1F36E0 / 0x1F37C8 from 0x1C0D70 at
                // its position) is the link's end region and the follower arrived (0x178D00)
                NAVREGION* preg = PregionAt(PosAi(pg->palo), true);
                if (preg == plink->pregionEnd && pchild && static_cast<JOBFOLLOW*>(pchild)->FArrived()) NextRecord();
            }
        }
        break;
    default: break;
    }
}

// orig: 0x0017E888
void JOBNAVPOINT::Init()
{
    AIJOB::Init();
    AddGuardState(pguard, 0x2D);  // 0x209890
}

// orig: 0x0017E8B8
void JOBNAVPOINT::Enter()
{
    AIJOB::Enter();
    Start();
}

// orig: 0x0017E8E8
void JOBNAVPOINT::Exit()
{
    AIJOB::Exit();
    RemoveGuardState(pguard, 0x2D);  // 0x209970
}

// orig: 0x0017E918
void JOBNAVPOINT::Update()
{
    AIJOB::Update();
    GUARD* pg = pguard;
    if (pg->grfFE8 & 1)
    {
        if (pchild && static_cast<JOBMOVE*>(pchild)->st == 1 && !FNearRecord(goal, pg, 25.0f)) Start();
    }
    else if (!FNearRecord(goal, pg, 25.0f)) Start();
}

// orig: 0x0017E9B0: the point seen from the guard dropped on what is under it (0x173610 from 150 above to 250 below,
// any slope), else snapped up (0x17D608); walked to with the use job (+0x68 1) when the guard can (+0xFE8 bit 1),
// else the guard put there (its mover reset 0x20B210, vt slot 29 with its base +0x240 off, still: slots 35 / 36)
void JOBNAVPOINT::Start()
{
    EndChildJob(&pchild);
    GUARD* pg = pguard;
    glm::vec3 u = PosGoal(goal, PosAi(pg->palo));
    const glm::vec3 u0 = u;
    if (!FDropOnGround(&u, 150.0f, -250.0f, true)) FSnapPosToSurfaceAbove(&u);
    if (std::getenv("SLY2N_GOTODEBUG"))
        std::printf("navpoint: t %.3f guard %d from %.0f %.0f %.0f to %.0f %.0f %.0f (dropped %.0f %.0f %.0f) fe8 %x\n", g_clock.t, pg->palo->oid,
                    PosAi(pg->palo).x, PosAi(pg->palo).y, PosAi(pg->palo).z, u0.x, u0.y, u0.z, u.x, u.y, u.z, pg->grfFE8);
    if (pg->grfFE8 & 1)
    {
        auto* o = static_cast<JOBUSE*>(PjobPush(pg, 0xAC));
        o->pos = u;
        o->nExtra = 1;
        o->Enter();
    }
    else
    {
        DetachGuardMove(pg);  // 0x20B210
        SetAloPos(pg->palo, u - glm::vec3(St(pg).vecBase));
        SetAloVelocityTo(pg->palo, glm::vec3(0.0f));
        SetAloAngVelocityTo(pg->palo, glm::vec3(0.0f));
    }
}

// orig: 0x0017EAE8: the use job done (when walked) and within 25
bool JOBNAVPOINT::FDone() const
{
    if (pguard->grfFE8 & 1)
        if (!pchild || static_cast<JOBMOVE*>(pchild)->st != 1) return false;
    return FNearRecord(goal, pguard, 25.0f);
}

// ---- Sly 3's 0xE5: taken to a point (the goto's state 5) ----

// orig3: 0x001D9CA8 (the guard's state 0x3E on: natively Sly 2's way-point state 0x2D, as 0xBF had)
void JOBSETTLE3::Init()
{
    AIJOB::Init();
    AddGuardState(pguard, 0x2D);
    mode = -1;
    tMode = 0;
    fStarted = false;
}

// orig3: 0x001D9CE0 -> 0x1D9E70: the point (0x1C03A0: a fixed point stays where it is), mode 0 when the guard walks
void JOBSETTLE3::Enter()
{
    AIJOB::Enter();
    const glm::vec3 pos = PosGoal(goal, PosAi(pguard->palo));
    // The optional actor can really fall off a roof or into water, but
    // must not glide through the air to its previous safe floor.
    SetMode(!FDebugEncounterActor(pguard->palo) && (pguard->grfFE8 & 1) ? 0 : 1, pos);
}

void JOBSETTLE3::Exit()
{
    AIJOB::Exit();
    RemoveGuardState(pguard, 0x2D);
}

// orig3: 0x001D9EF0
void JOBSETTLE3::SetMode(int n, const glm::vec3& pos)
{
    if (n == mode) return;
    EndChildJob(&pchild);
    mode = n;
    tMode = g_clock.t;
    fStarted = true;
    GUARD* pg = pguard;
    if (std::getenv("SLY2N_GOTODEBUG"))
        std::printf("settle3: t %.3f guard %d mode %d at %.0f %.0f %.0f to %.0f %.0f %.0f (base %.0f %.0f %.0f probe z %.0f)\n", g_clock.t, pg->palo->oid, n,
                    PosAi(pg->palo).x, PosAi(pg->palo).y, PosAi(pg->palo).z, pos.x, pos.y, pos.z, St(pg).vecBase.x,
                    St(pg).vecBase.y, St(pg).vecBase.z, PosGuardProbe(pg).z);
    if (n == 0)
        posFrom = PosAi(pg->palo) + glm::vec3(St(pg).vecBase);  // (the feet: the point is on the floor)
    else if (n == 1)
    {
        // 0x256DF0 (the mover detached), slot 34 the position, slots 40 / 41 the velocities zero
        DetachGuardMove(pg);
        SetAloPos(pg->palo, pos - glm::vec3(St(pg).vecBase));
        SetAloVelocityTo(pg->palo, glm::vec3(0.0f));
        SetAloAngVelocityTo(pg->palo, glm::vec3(0.0f));
        mode = -1;  // (Sly 3: the job is done once put there: its update's case 1 sets -1 at once)
    }
}

// orig3: 0x001D9D58: mode 0 until the move ends (at most 0.7 s), then done
void JOBSETTLE3::Update()
{
    AIJOB::Update();
    if (mode != 0) return;
    GUARD* pg = pguard;
    const glm::vec3 pos = PosGoal(goal, PosAi(pg->palo));
    const float u = std::min(1.0f, (g_clock.t - tMode) / 0.7f);
    const glm::vec3 p = posFrom + (pos - posFrom) * u;
    SetAloPos(pg->palo, p - glm::vec3(St(pg).vecBase));
    SetAloVelocityTo(pg->palo, glm::vec3(0.0f));
    if (u >= 1.0f) SetMode(-1, pos);
}

// ---- Sly 3's 0xEA: the trigger reaction (s3fix-ai2, audit4 AI-16 / AI-18) ----

// orig3: 0x0016E5A0 (Sly 3 state 0xC meanwhile)
void JOBTRIGREACT3::Init()
{
    AIJOB::Init();
    AddGuardState(pguard, IstateGuard2FromIstate3(0xC));
    st = -1;
    fStarted = false;
}

// orig3: 0x0016E5D8
void JOBTRIGREACT3::Enter()
{
    AIJOB::Enter();
    fStarted = true;
    SetState(NSide());
}

// orig3: 0x0016E610
void JOBTRIGREACT3::Exit()
{
    AIJOB::Exit();
    SetState(-1);
    RemoveGuardState(pguard, IstateGuard2FromIstate3(0xC));
}

// orig3: 0x0016E8D8: the side (-1: none) by the trigger's kind and the guard's +0x1144 flags
int JOBTRIGREACT3::NSide() const
{
    if (!ptrig || !pguard || !pguard->palo) return -1;
    const uint32_t grf = static_cast<uint32_t>(GuardField3(pguard, 0x1144, 0));
    const glm::mat4 m = sly3::MatLoWorld3(ptrig);
    const glm::vec3 posTrig(m[3]), posGuard = PosAi(pguard->palo);
    // (0x119EA8: the plane through the trigger's position with the row as its normal; the guard's signed distance)
    auto dist = [&](int irow) {
        const glm::vec3 n(m[irow]);
        return glm::dot(n, posGuard) - glm::dot(n, posTrig);
    };
    switch (static_cast<int>(sly3::NTriggerKind17(ptrig)))
    {
    case 0:
        if ((grf & 0x60) == 0x60) return dist(2) > 0.0f ? 2 : 3;
        if (grf & 0x20) return 2;
        if (grf & 0x40) return 3;
        return -1;
    case 1:
        if ((grf & 0x180) == 0x180)
        {
            bool f = dist(1) < 0.0f;
            const float rad = St(pguard).radHeading;   // (the guard's x row: its facing)
            if (glm::dot(posGuard - posTrig, glm::vec3(std::cos(rad), std::sin(rad), 0.0f)) < 0.0f) f = !f;
            return f ? 1 : 0;
        }
        if (grf & 0x100) return 1;
        if (grf & 0x80) return 0;
        return -1;
    default: return -1;
    }
}

// orig3: 0x0016E6C0: sides 0..3 play Sly 3's states 8..11: the best entry for the guard's states and that one; kind 0 a
// move (0xC9 with the state), kind 2 Sly 3's 0xCB mode 7 at the entry's distance (the kind object's +0x58, KIND2::s1C)
// behind the guard (natively the move with the kind-2 player's target there); else (or no entry) done
void JOBTRIGREACT3::SetState(int n)
{
    if (st == n) return;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    if (n >= 0 && n < 4)
    {
        const int istate = IstateGuard2FromIstate3(8 + n);
        KINDE* pe = istate >= 0 ? PkindeBest(pg, pg->grfState | GrfStateBit(istate)) : nullptr;
        if (pe && (pe->k == 0 || pe->k == 2))
        {
            auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9D));
            o->nAnim = istate;
            o->pkinde = pe;
            o->Enter();
            if (pe->k == 2 && pe->pvState)
            {
                K2PLAY* pk = static_cast<K2PLAY*>(pe->pvState);
                const float s = pk->ptuning ? pk->ptuning->s1C : 0.0f;
                const float rad = St(pg).radHeading + 3.14159265f;
                pk->fBallistic = 1;
                SetK2Target(pk, PosAi(pg->palo) + glm::vec3(std::cos(rad) * s, std::sin(rad) * s, 0.0f));
            }
            if (static const bool s_f = std::getenv("SLY3_TRIGREACTPRINT") != nullptr; s_f)
                std::printf("trigreact3: guard %d trigger %d side %d state %d kind %d oid %d t %.3f\n", pg->palo->oid,
                            ptrig ? ptrig->oid : -1, n, 8 + n, pe->k, pe->oid, g_clock.t);
            return;
        }
        st = -1;
        return;
    }
}

// orig3: 0x0016E650: the move's end ends the job
void JOBTRIGREACT3::Update()
{
    AIJOB::Update();
    if (st >= 0 && st < 4 && pchild && static_cast<JOBMOVE*>(pchild)->st == 1) SetState(-1);
}

// orig3: 0x00257A70: a guard entered a class-0x17 trigger: its +0x1144 flags for the trigger's kind, not hit / held
// (Sly 3 states 5 / 6 / 0x23 / 7), aware of the trigger's object (0x255D78 with no state mask: natively FGuardSurprised,
// its Sly 2 twin), its record of the kind with the fewest mask bits shared with the trigger's mask (0x2579A0), the
// record's next draw (0x257CB0): 1 offers the message 0x13 (natively MSG_TRIGREACT3) with the trigger to its jobs
void OnTriggerGuardEnter3(LO* plo, LO* ptrig, int k, uint32_t mask, LO* psource)
{
    GUARD* pg = PguardFromLo(plo);
    if (!pg || !pg->palo || !ptrig) return;
    const uint32_t grf = static_cast<uint32_t>(GuardField3(pg, 0x1144, 0));
    const uint32_t m = k == 0 ? (grf & 0x60) : k == 1 ? (grf & 0x180) : 0;
    static const bool s_fPrint = std::getenv("SLY3_TRIGREACTPRINT") != nullptr;
    if (s_fPrint)
        std::printf("trigreact3: guard %d entered trigger %d kind %d mask 0x%X flags 0x%X records %zu t %.3f\n", plo->oid,
                    ptrig->oid, k, mask, grf, pg->avolreact3.size(), g_clock.t);
    if (!m) return;
    static const bool s_fForce = std::getenv("SLY3_TRIGREACTFORCE") != nullptr;   // (debug: no state / awareness / draw test)
    if (s_fForce) { OfferJobMessage(pg, MSG_TRIGREACT3, ptrig); return; }
    for (int n3 : {5, 6, 0x23, 7})
        if (FGuardState(pg, IstateGuard2FromIstate3(n3))) return;
    if (psource && FGuardSurprised(pg, psource, 0)) return;
    VOLREACT3* pbest = nullptr;
    int cbest = INT_MAX;
    for (VOLREACT3& r : pg->avolreact3)
        if (r.k == k && (r.mask & mask))
        {
            const int c = __builtin_popcount(r.mask);   // (0x2BF698)
            if (c < cbest)
            {
                pbest = &r;
                cbest = c;
            }
        }
    if (!pbest || pbest->abag.empty()) return;
    const int d = pbest->abag[std::size_t(pbest->ibag++)];
    if (pbest->ibag >= int(pbest->abag.size())) pbest->ibag = 0;
    if (s_fPrint) std::printf("trigreact3: guard %d draw %d\n", plo->oid, d);
    if (d == 1) OfferJobMessage(pg, MSG_TRIGREACT3, ptrig);
}

// orig3: 0x00257B80: the record's bag: by the suck g, (1 - g) of the second pair and g of the first, 32 draws in all
// (each pair entry's share rounded, 0x2A3510), shuffled (0x11E8F0)
void DealVolReact3(VOLREACT3* pr)
{
    const float g = GSuck3();
    pr->abag.clear();
    for (int i = 0; i < 2; ++i)
    {
        const float w = (1.0f - g) * pr->aw10[i] + g * pr->aw8[i];
        const int c = static_cast<int>(std::lround(w * 32.0f));
        for (int j = 0; j < c && pr->abag.size() < 32; ++j) pr->abag.push_back(i);
    }
    // (PC: the shuffle draws from its own stream, not the game's (0x11E8F0): the records are dealt at load and at every
    // guard reset in 22 worlds, and the game's draws taken there moved every later random choice; e.g. the survey's
    // ep1_turf2 then lost Sly to a guard the reference's route never meets)
    static uint32_t s_seed = 0x2578D8u;
    for (std::size_t k = 0; k < pr->abag.size(); ++k)
    {
        s_seed = s_seed * 1664525u + 1013904223u;
        std::swap(pr->abag[k], pr->abag[std::size_t((s_seed >> 8) % uint32_t(pr->abag.size()))]);
    }
    pr->ibag = 0;
}

// ---- Sly 3's 0xF2: the pursuit's lost state (s3fix-ai2, audit4 AI-18) ----

// orig3: 0x001A58D0
void JOBLOST3::Init()
{
    AIJOB::Init();
    st = -1;
}
// orig3: 0x001A5900
void JOBLOST3::Enter()
{
    AIJOB::Enter();
    SetState(0);
}
// orig3: 0x001A5930
void JOBLOST3::Exit()
{
    AIJOB::Exit();
    SetState(-1);
}
// orig3: 0x001A59C8
void JOBLOST3::SetState(int n)
{
    if (st == n) return;
    if (st == 0) UnlockJob(this);   // (0x238A38)
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    if (n == 0)
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9D));
        // (a Guru target riding (+0x15F8): the entry of Sly 3's 0x41 | 0x13)
        if (ptarget && sly3::FIsGuru3(ptarget) && ptarget->U32Field(0, 0x15F8, 0) != 0)
            o->pkinde = PkindeBest(pg, GrfStateBit(IstateGuard2FromIstate3(0x41)) | GrfStateBit(IstateGuard2FromIstate3(0x13)));
        o->nAnim = IstateGuard2FromIstate3(0x13);
        o->Enter();
        if (pg->pdet)   // (0x1703C8(detector, target, 0))
            if (DETENTRY* pe = PdetentryFind(pg->pdet, ptarget)) SetDetentryState(pg->pdet, pe, 0);
        SetGuardPursued(pg, nullptr);   // (0x2541F8(guard, 0))
        LockJob(this);                   // (0x2389C0)
    }
}
// orig3: 0x001A5960
void JOBLOST3::Update()
{
    AIJOB::Update();
    if (st == 0 && pchild && static_cast<JOBMOVE*>(pchild)->st == 1) SetState(-1);
}

// ---- 0xAF: asleep ----

// orig: 0x0017A4B0
void JOBSLEEP::Init()
{
    JOBMOVE::Init();
    nAnim = 0x10;
    stSleep = -1;
}
// orig: 0x0017A4E8: the detector forgets (0x153FF8: every entry back to state 0 at now) and the sleep's noise held
// at the guard (0x156C80(SW, 1, ...) -> 0x156BE0: SW +0x4024's template (707) into +0x35C, held (vt slot 1))
void JOBSLEEP::Enter()
{
    JOBMOVE::Enter();
    SetSleepState(0);
    GUARD* pg = pguard;
    if (pg->pdet)
        for (DETENTRY& e : pg->pdet->ae)
        {
            e.st = 0;
            e.t8 = g_clock.t;
        }
    SetHeldNoise(&pnoise, PtmplNoiseFixed(1), PosAi(pg->palo), pg->palo);  // 0x156BE0
    // (Sly 3, orig3 0x16D388 JOBSLEEP Enter: the tasks' event 0xF with the guard, as the hit jobs send it: e.g. a job
    // module's s20 (15) counts a dart's hit)
    if (FScripts3Active() && !std::getenv("SLY3_HITBCAST0"))
    {
        void Broadcast3(int code, LO* plo);   // game/task3.h
        Broadcast3(0xF, pg->palo);
    }
}
// orig: 0x0017A558: the noise let go (0x156C80(SW, -1): 0x156780 and its vt slot 2)
void JOBSLEEP::Exit()
{
    JOBMOVE::Exit();
    SetSleepState(-1);
    SetHeldNoise(&pnoise, nullptr, glm::vec3(0.0f), nullptr);  // 0x156BE0
}
// orig: 0x0017A5B0: 0 asleep (the entry's state machine to 0x44) for GRandInRange(+0xE7C, +0xE80); 1 waking (0x43)
void JOBSLEEP::SetSleepState(int n)
{
    if (n == stSleep) return;
    stSleep = n;
    gSt = static_cast<float>(n);
    GUARD* pg = pguard;
    if (n == 0)
    {
        if (pkinde && pkinde->k == 1 && pkinde->psma) SetSmaGoal(pkinde->psma, 0x61);  // (orig3 0x16D480: 0x239CE8 with 0x61; Sly 2 0x44)
        tWake = g_clock.t + GRandInRange(pg->gE7C, pg->gE80);
    }
    else if (n == 1)
    {
        if (pkinde && pkinde->k == 1 && pkinde->psma) SetSmaGoal(pkinde->psma, 0x60);  // (orig3: 0x60; Sly 2 0x43)
    }
    if (std::getenv("SLY2N_HITDEBUG"))
        std::printf("sleep: t %.3f guard %d state %d (wake at %.3f) entry kind %d sma %p\n", g_clock.t, pg->palo->oid, n, tWake,
                    pkinde ? pkinde->k : -9, pkinde ? (void*)pkinde->psma : nullptr);
    if (!pkinde && n == 0 && std::getenv("SLY2N_SLEEPDBG"))  // (debug: the guard's entries with the state 0x10 bit)
        for (const KINDE& e : pg->akinde)
            if (e.mask & GrfStateBit(0x10))
                std::printf("sleepdbg guard %d entry k %d oid %d mask 0x%llX (state 0x%llX)\n", pg->palo->oid, e.k, e.oid,
                            static_cast<unsigned long long>(e.mask), static_cast<unsigned long long>(pg->grfState));
}
// orig: 0x0017A670: the noise kept at the guard (+0x35C's +0x20); held, it does not expire (natively: its time
// renewed while held, the reference count's effect)
void JOBSLEEP::Update()
{
    JOBMOVE::Update();
    int s;
    do
    {
        s = stSleep;
        if (s == 0 && tWake < g_clock.t) SetSleepState(1);
    } while (stSleep != s);
    if (std::getenv("SLY2N_SLEEPDBG") && pkinde && pkinde->psma)
    {
        SMA* p = pkinde->psma;
        std::printf("sleepdbg t %.3f guard %d cur %d goal %d next %d asega %p aseg %d t %.3f svt %.2f\n", g_clock.t, pguard->palo->oid, p->ismsCur, p->ismsGoal,
                    p->ismsNext, (void*)p->pasega, p->pasega && p->pasega->paseg ? p->pasega->paseg->oid : -1, p->pasega ? p->pasega->t : -1.0f,
                    p->pasega ? p->pasega->svt : 0.0f);
    }
    if (pnoise && FNoiseLive(pnoise))
    {
        pnoise->pos20 = PosAi(pguard->palo);
        pnoise->t = g_clock.t;
    }
}

// ---- 0xAC: the use of an object ----

// orig: 0x00179F70
void JOBUSE::Init()
{
    JOBMOVE::Init();
    nAnim = 15;
    fDrop3 = -1;
}

// orig: 0x00173610: pos dropped onto what is under it (the line from pos + gHigh up to pos + gLow up through the world's
// still solid entries (0x20FAA0 with 0x20FA50, 0x14CC58)): false when nothing is hit (or, unless fAny, it is steeper
// than 0.7)
bool FDropOnGround(glm::vec3* ppos, float gHigh, float gLow, bool fAny)
{
    const glm::vec3 a = *ppos + AXIS_Z * gHigh, b = *ppos + AXIS_Z * gLow;
    const glm::vec3 mn = glm::min(a, b), mx = glm::max(a, b);
    std::vector<SOE*> apsoe;
    for (OXA* poxa : g_physw.apoxaActive)
    {
        if (mx.x < poxa->posMin.x || poxa->posMax.x < mn.x || mx.y < poxa->posMin.y || poxa->posMax.y < mn.y ||
            mx.z < poxa->posMin.z || poxa->posMax.z < mn.z)
            continue;
        for (SOE* psoe : poxa->apsoe)
        {
            if (psoe->f48 || !psoe->palo) continue;
            if (!FAloStill(psoe->palo)) continue;  // (0x20FA50: vt slot 62)
            if (apsoe.size() < 0x100) apsoe.push_back(psoe);
        }
    }
    static const bool s_fDbg = std::getenv("SLY3_DROPDEBUG") != nullptr;  // (debug: the drop's candidates and hit)
    if (s_fDbg)
    {
        std::fprintf(stderr, "drop at %.0f %.0f %.0f: %zu soes (still)", ppos->x, ppos->y, ppos->z, apsoe.size());
        int cNotStill = 0;
        for (OXA* poxa : g_physw.apoxaActive)
            if (!(mx.x < poxa->posMin.x || poxa->posMax.x < mn.x || mx.y < poxa->posMin.y || poxa->posMax.y < mn.y || mx.z < poxa->posMin.z || poxa->posMax.z < mn.z))
                for (SOE* psoe : poxa->apsoe)
                    if (psoe->palo && !psoe->f48 && !FAloStill(psoe->palo)) { ++cNotStill; std::fprintf(stderr, " notstill %d(cid 0x%X)", psoe->palo->oid, psoe->palo->Cid()); }
        std::fprintf(stderr, " notstill %d\n", cNotStill);
    }
    if (apsoe.empty()) return false;
    LSG lsg;
    const bool fHit = PsoeHitTestLineObjects(1, a, b, apsoe, &lsg);
    if (s_fDbg) std::fprintf(stderr, "  hit %d t0 %.3f z %.0f\n", int(fHit), fHit ? lsg.t0 : -1.0f, fHit ? lsg.pos0.z : 0.0f);
    if (!fHit || lsg.t0 == 0.0f) return false;  // (grf 1; y.f40 == 0)
    if (!fAny && lsg.plane0.z < 0.7f) return false;
    *ppos = lsg.pos0;
    return true;
}
// (for scpt.cpp: SCPT 0x2A's target point, 0x173610)
bool FDropPointOnGround(glm::vec3* ppos, float gHigh, float gLow) { return FDropOnGround(ppos, gHigh, gLow, false); }

// orig: 0x0017A468: the place less the guard's third record's local offset (+0x60 -> +0x30) and its hands' point
// (+0xF90's LOX local place +0x90) turned by the use's frame: where the guard goes for its hands to be at the place
static void OffsetUseByHands(JOBUSE* p)
{
    GUARD* pg = p->pguard;
    XF* pxf = pg->palo->apxfRef[2];
    LOX* plox = dynamic_cast<LOX*>(pg->ploF90);
    if (!pxf && plox) pxf = plox->pxf;
    if (pxf) p->pos -= glm::vec3(pxf->mat[3]);
    if (plox) p->pos -= p->mat * glm::vec3(plox->mat[3]);
}

// orig: 0x00179FA0: the object's place and heading (a path: its point nearest the guard and its direction), by its
// class the state bits for the move and its orientation; the move entered with those bits; the guard turned to the
// place; the kind-2 driver told (TODO(ai): 0x20C6F8 with the kind-2 movers); the job locked
void JOBUSE::Enter()
{
    GUARD* pg = pguard;
    const uint64_t mask = GrfStateBit(0x1B) | GrfStateBit(0x27) | GrfStateBit(0x28) | GrfStateBit(0x29);
    const uint64_t grfOld = pg->grfState & mask;
    pg->grfState &= ~mask;
    uint64_t grfActive = 0;
    if (std::getenv("SLY2N_JOBPRINT") && ploTarget)
        std::fprintf(stderr, "jobuse: guard %d t %.3f drop %d target %d cid 0x%X state %d at %.0f %.0f %.0f guard %.0f %.0f %.0f\n", pg->palo ? pg->palo->oid : -1, g_clock.t, fDrop3,
                     ploTarget->oid, ploTarget->Cid(), ploTarget->nState, PosAi(ploTarget).x, PosAi(ploTarget).y, PosAi(ploTarget).z,
                     PosAi(pg->palo).x, PosAi(pg->palo).y, PosAi(pg->palo).z);
    if (std::getenv("SLY2N_JOBPRINT") && ploTarget && FCidDerivedFrom(ploTarget->Cid(), S3CID(3)) && static_cast<LOX*>(ploTarget)->pxf && g_psw)
    {
        const XF* pxfT = static_cast<LOX*>(ploTarget)->pxf;
        for (int cid = 0; cid < int(g_psw->mpcidaplo.size()); ++cid)
            if (FCidDerivedFrom(cid, S3CID(0x30)))
                for (LO* p : g_psw->mpcidaplo[size_t(cid)])
                    for (size_t i = 0; i < static_cast<ALO*>(p)->axf.size(); ++i)
                        if (static_cast<ALO*>(p)->axf[i].get() == pxfT)
                            std::fprintf(stderr, "jobuse:   xf of %d cid 0x%X record %zu at %.0f %.0f %.0f vel %.1f %.1f %.1f inworld %d\n", p->oid, p->Cid(), i,
                                         PosAi(p).x, PosAi(p).y, PosAi(p).z, VelAloPos(static_cast<ALO*>(p)).x, VelAloPos(static_cast<ALO*>(p)).y,
                                         VelAloPos(static_cast<ALO*>(p)).z, int(p->fInWorld));
    }
    if (std::getenv("SLY2N_JOBPRINT") && ploTarget)
        for (ALO* pa = ploTarget->paloParent; pa; pa = pa->paloParent)
            std::fprintf(stderr, "jobuse:   parent %d cid 0x%X at %.0f %.0f %.0f vel %.1f %.1f %.1f inworld %d\n", pa->oid, pa->Cid(), PosAi(pa).x,
                         PosAi(pa).y, PosAi(pa).z, VelAloPos(pa).x, VelAloPos(pa).y, VelAloPos(pa).z, int(pa->fInWorld));
    if (ploTarget)
    {
        float rad = 0.0f;
        float sCurve = 0.0f;  // (the place's distance along a path: a ladder's frame below)
        if (FIsLoDerivedFrom(ploTarget, S3CID(0xA)))
        {
            glm::vec3 dir(1.0f, 0.0f, 0.0f);
            if (const CRV* pcrv = PcrvFromLo(ploTarget)) NearestCrvAll(pcrv, PosAi(pg->palo), &pos, &dir, nullptr, &sCurve);
            rad = std::atan2(dir.y, dir.x);
        }
        else
        {
            pos = PosAi(ploTarget);
            if (FIsLoDerivedFrom(ploTarget, S3CID(0x30)))
            {
                const glm::mat4 m = MatJtLo(ploTarget);  // vt slot 31 (the object record +0x60)
                rad = std::atan2(m[0][1], m[0][0]);
            }
        }
        if (FIsLoDerivedFrom(ploTarget, S3CID(13)))
        {
            // a chair: facing away from it unless reversed
            grfActive |= GrfStateBit(0x1B);
            if (!fReverse) rad = RadNormalize(rad + 3.1415927f);
            fBasis = 1;
            mat = glm::mat3(glm::rotate(glm::mat4(1.0f), rad, AXIS_Z));
        }
        else if (FIsLoDerivedFrom(ploTarget, S3CID(0x27)))
            grfActive |= GrfStateBit(0x29);
        else if (FIsLoDerivedFrom(ploTarget, S3CID(11)))
        {
            // a ladder / pipe (the Ep4 Contessa's drain pipe 77380, R50): its frame at the place (0x1C3500, up it
            // unless reversed), the place moved so the guard's hands land on it (0x17A468)
            grfActive |= GrfStateBit(0x27);
            fBasis = 1;
            mat = MatPipeFrame(ploTarget, fReverse != 0, sCurve);
            OffsetUseByHands(this);
        }
        else if (FIsLoDerivedFrom(ploTarget, S3CID(0x13)) && ploTarget->U32Field(0, 0x124, 0) == 3)
        {
            // a bar of kind 3 (the hooks Bison climbs in Ep7's 32:3234): its x row and z (0x11B830), the place moved
            // so the guard's hands land on it (0x17A468)
            grfActive |= GrfStateBit(0x28);
            fBasis = 1;
            mat = BuildLookAtMatrix(glm::vec3(MatJtLo(ploTarget)[0]), AXIS_Z);
            OffsetUseByHands(this);
        }
        else
        {
            // 0x173610 (D_002BE6B8); Sly 3's 0x131E10: 0x198D78(pos, 100, -350) only with the command's drop flag
            if (fDrop3 < 0) FDropOnGround(&pos, 100.0f, -150.0f, true);
            else if (fDrop3) FDropOnGround(&pos, 100.0f, -350.0f, true);
            ploTarget = nullptr;
        }
    }
    pg->grfState |= grfActive;
    JOBMOVE::Enter();
    pg->grfState &= ~grfActive;
    pg->grfState |= grfOld;
    if (pkinde)
    {
        if (pg->kMove == -1 || pg->kMove == 0 || pg->kMove == 3)
        {
            const glm::vec3 d = pos - PosAi(pg->palo);
            SetMoveHeading(&pg->move, std::atan2(d.y, d.x));  // 0x209818
        }
        else if (pg->kMove == 2 && pg->ploMove && !pg->move.fHeadingLocked)
        {
            // on a bar: the heading's frame (0x209840) along the bar's x row, its y toward the place: the place less the
            // guard (0x179FA0's vsub home - current; R56: the reverse turned Bison's frame upside down for every jump up
            // his Ep7 hooks, 32:3234)
            const glm::vec3 d = pos - PosAi(pg->palo);
            StepPhysOf(pg->palo).matHeading = BuildLookAtMatrix(glm::vec3(MatJtLo(pg->ploMove)[0]), d);
        }
        if (pkinde->k == 2 && pkinde->pvState)
        {
            // the driver (the kind-2 player): its related object, kind, ballistic flag and target (0x20C6F8)
            K2PLAY* pk = static_cast<K2PLAY*>(pkinde->pvState);
            pk->fBallistic = nExtra;
            pk->ploRelated = ploTarget;
            pk->kind = fReverse;
            SetK2Target(pk, pos);
        }
    }
    LockJob(this);
}

// orig: 0x0017A3D0
void JOBUSE::Exit()
{
    JOBMOVE::Exit();
    UnlockJob(this);
}

// orig: 0x0017A400: with its orientation, still moving, and the driver's kind-2 step 2 or more (from the flight's
// end): the heading's frame set to it unless the heading is locked (0x209840). Natively only for a ladder / pipe
// (R50): with chairs (0xD) and bars it changed Neyla's chair hops in Ep3 (12:2214, progression ep3_neyla_secret
// stalled at her list 60243's op 7 103040); those keep the native heading until compared with the reference
void JOBUSE::Update()
{
    JOBMOVE::Update();
    if (fBasis && ploTarget && FIsLoDerivedFrom(ploTarget, S3CID(11)) && st == 0 && pkinde && pkinde->k == 2 && pkinde->pvState &&
        static_cast<const K2PLAY*>(pkinde->pvState)->st >= 2 && !pguard->move.fHeadingLocked)
        St(pguard).matHeading = mat;
}

// orig: 0x001715F0
void JOBSCRIPT::Execute(CMD* c)
{
    GUARD* pg = pguard;
    if (std::getenv("SLY2N_SCPTPRINT"))
        std::fprintf(stderr, "ai: guard %d command op %d oid %d n8 %d n10 %d g14 %g kind3 %d direct3 %d list %d t %.9g\n",
                     pg->palo ? pg->palo->oid : -1, c->op, c->oid, c->n8, c->n10, c->g14, c->oidKind3, c->fDirect3,
                     pcmdlist ? pcmdlist->oid : -1, g_clock.t);
    switch (c->op)
    {
    case 0: ploNear = PloNear(c->oid); break;
    case 1:
        pg->tWaitA0 = c->g8;
        pg->tWaitA1 = c->gC;
        break;
    case 2:
        pg->tWaitB0 = c->g8;
        pg->tWaitB1 = c->gC;
        break;
    case 3:
    {
        // a look: placed at the near object, facing as it does (0x171AF8, 0x171B60)
        glm::vec3 pos;
        float rad;
        GetCmdAim(pg, PloNear(c->oid), &pos, &rad);
        // orig3 0x197C08 case 3: with n8 the place dropped onto what is under it first (0x198D78(pos, 100, -350)),
        // then the guard's vt slot 43 with the heading's matrix at it (STEPGUARD 0x257678: the mover detached
        // 0x256DF0, then 0x24F6F8: its base +0x260 taken off in the matrix's frame, so its feet stand at the place;
        // floor contact cleared, still). Natively (Sly 2's 0x171B60) the origin went to the place with no drop: list
        // 2498's op 3 left Octavio 139536 (v_ext's boss) 143 below the stage (the reference: on it at z 193.26), and he
        // walked off into canal 30387 (audit 5 CORE5-01). SLY3_CMDPLACE2=1: the old placement.
        static const bool s_fOldPlace = std::getenv("SLY3_CMDPLACE2") != nullptr;
        if (s_fOldPlace || !PstepFromLo(pg->palo)) PlaceGuard(pg, pos, rad);
        else
        {
            if (c->n8) FDropOnGround(&pos, 100.0f, -350.0f, true);
            glm::mat4 m(1.0f);
            const float cs = std::cos(rad), sn = std::sin(rad);   // (0x11C8C0: the rotation about z by rad)
            m[0] = glm::vec4(cs, sn, 0.0f, 0.0f);
            m[1] = glm::vec4(-sn, cs, 0.0f, 0.0f);
            m[3] = glm::vec4(pos, 1.0f);
            DetachGuardMove(pg);
            TeleportAloMat(pg->palo, m, nullptr);
        }
        if (std::getenv("SLY2N_CMDPLACE"))
        {
            const glm::vec3 base(St(pg).vecBase);
            const glm::vec3 actual = PosAi(pg->palo);
            const XF* px = PxfPos(pg->palo);
            const glm::vec3 root = px ? glm::vec3(px->matWorld[3]) : actual;
            std::fprintf(stderr,
                         "cmdplace t %.6f oid %d alias %d list %d target %d kind %d base %.3f %.3f %.3f "
                         "requested %.3f %.3f %.3f actual %.3f %.3f %.3f root %.3f %.3f %.3f heading %.6f\n",
                         g_clock.t, pg->palo->oid, pg->palo->oidInstance, pcmdlist ? pcmdlist->oid : -1,
                         c->oid, pg->kMove, base.x, base.y, base.z, pos.x, pos.y, pos.z,
                         actual.x, actual.y, actual.z, root.x, root.y, root.z, rad);
        }
        break;
    }
    case 4:
        Script(4, c->oid);  // event4 argument type6, the command's inline word
        break;
    case 5:
    {
        // orig3: 0x197C08 case 5: a stand (0xCA) unlinked, or held (0xE2 = Sly 2's 0xBB) on a link of kind 2; Sly 2's
        // kind 3 hold (0xBC) is gone. Then, when one started, the guard turned to the facing of the object +0x4
        // (0x198250 -> 0x24E878 SetGuardHeading)
        const int k = pg->kMove;
        bool f = false;
        if (k == -1) { PjobPush(pg, 0x9E)->Enter(); f = true; }
        else if (k == 2) { PjobPush(pg, 0xBB)->Enter(); f = true; }
        // (on by default since s3-ai round 12: the decomp turns unconditionally; the ep1_follow loss seen with it in round
        // 11 was the guard launched off its stand point (the goto's Sly 2 jump fallback, now Sly 3's job 0xE5), the same
        // with or without the turn. SLY3_OP5FACE=0 turns it off, for comparisons)
        static const bool s_fFace = !(std::getenv("SLY3_OP5FACE") && std::getenv("SLY3_OP5FACE")[0] == '0');
        if (f && s_fFace)
            if (LO* po = PloNear(c->oid))
            {
                float rad = 0.0f;
                GetCmdAim(pg, po, nullptr, &rad);
                SetGuardHeading(pg, rad);
            }
        fRunning = 1;
        break;
    }
    case 6:
    {
        LO* po = PloNear(pcmd->oid);
        if (!po) break;
        if (pg->kMove == -1)
        {
            auto* o = static_cast<JOBPATHSTEP*>(PjobPush(pg, 0xC0));
            o->ploPath = po;
            o->pcrv = PcrvFromLo(po);
            o->fForward = c->n8;
            // (s3-ai-4) Sly 3 (0x197C08 op 6): the flag is the command's inverted fifth argument (+0x14 -> +0x58)
            o->fFromReact = c->fDirect3 >= 0 ? c->fDirect3 : fFromReact;
            // TODO(ai): 0x1E9C30 (the path's AI record) when not from the reactions
            if (psaved) o->s = psaved->g;
            if (c->nC != -1) o->plo50 = PloNear(c->nC);
            if (c->oidKind3 != -1) OverrideKind3(14, c->oidKind3, 8);  // (s3-ai-4) orig3 0x197F00
            o->Enter();
        }
        else if (pg->kMove == 0)
        {
            auto* rail = static_cast<JOBRAIL*>(PjobPush(pg, 0xB8));
            rail->SetDirection(c->n8);  // orig: 0x1715F0 -> 0x17CDB8, before Enter
            rail->Enter();
        }
        else if (pg->kMove == 1)
        {
            // a ladder / pipe (0x17D110 before Enter)
            auto* ladder = static_cast<JOBLADDER*>(PjobPush(pg, 0xB9));
            ladder->SetDirection(c->n8);
            ladder->Enter();
        }
        fRunning = 1;
        break;
    }
    case 7:
    {
        GOAL goal;
        if (pcmd->oid == -1)
        {
            goal.pos = pcmd->ppos8 ? *pcmd->ppos8 : glm::vec4(0.0f);
            radFace = pcmd->gC;
        }
        else if (LO* po = PloNear(pcmd->oid))
        {
            GetCmdAim(pg, po, nullptr, &radFace);  // (0x171AF8: the object's facing into +0x48; Sly 3 has none)
            if (FIsLoDerivedFrom(po, S3CID(0xA))) goal.pcrv = PcrvFromLo(po);
            else goal.plo = po;
        }
        if (pg->kMove == -1)
        {
            auto* o = static_cast<JOBGOTO*>(PjobPush(pg, 0xBA));
            o->SetGoal(goal);
            if (c->n10 != -1) o->plo = PloNear(c->n10);
            // (s3-ai-4) Sly 3 (0x197C08 op 7, job 0xE1): the move's clip for state 14 (+0x14), the radius (+0x10 ->
            // +0x90) and the direct flag from the command's inverted fifth argument (+0x18 -> +0xA0), not the script's
            // "from the reactions": v_ext's chase list 2126 walks Carmelita around the dock's wall over the navigation
            // mesh (the reference passes 140623 at the wall's gap; direct, she walked into the wall)
            if (c->oidKind3 != -1) OverrideKind3(14, c->oidKind3, 8);
            o->gB0 = c->g14;
            o->fDirect = c->fDirect3 >= 0 ? c->fDirect3 : fFromReact;
            o->Enter();
        }
        fRunning = 1;
        break;
    }
    case 9: break;  // a label
    case 10:
        // orig 0x1711F0: go to the list's first label (op 9) of this id; the update continues after it
        if (pcmdlist)
            for (const auto& p : pcmdlist->acmd)
                if (p->op == 9 && p->oid == c->oid)
                {
                    pcmd = p.get();
                    break;
                }
        break;
    case 11: LockJob(this); break;
    case 12: UnlockJob(this); break;
    case 13:
    {
        // the use of an object (0xAC: its object, reversed by the word, +0x68 1)
        auto* o = static_cast<JOBUSE*>(PjobPush(pg, 0xAC));
        o->ploTarget = PloNear(pcmd->oid);
        o->nExtra = 1;
        o->fReverse = c->n8;
        if (c->fDirect3 >= 0) o->fDrop3 = c->nC;   // (orig3 0x197C08 case 13: job 0xCB +0xC8 = the command's +0xC)
        o->Enter();
        fRunning = 1;
        break;
    }
    case 14:
    {
        // orig: 0x2090D0 / 0x209130: reset the kind payload, retaining its playing handles, then resolve it.
        kinde50.k = -1;
        kinde50.oid = c->oid;
        kinde50.plo = nullptr;
        kinde50.pk2 = nullptr;
        kinde50.pk3 = nullptr;
        kinde50.grf = c->n8;
        ResolveKinde(&kinde50, pg);
        // orig3: 0x197C08 case 14: the move runs for the link kinds -1 .. 2 (+0x10F0 < 3 and >= -1), not only unlinked
        if (pg->kMove >= -1 && pg->kMove < 3)
        {
            auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9D));
            o->pkinde = &kinde50;
            o->Enter();
            fRunning = 1;
        }
        if (std::getenv("SLY2N_SCPTPRINT"))
            std::fprintf(stderr, "ai: guard %d command14 kind %d oid %d flags %d running %d child %X t %.9g list %d\n",
                         pg->palo ? pg->palo->oid : -1, kinde50.k, kinde50.plo ? kinde50.plo->oid : kinde50.oid,
                         kinde50.grf, fRunning, pchild ? pchild->cid : 0, g_clock.t, pcmdlist ? pcmdlist->oid : -1);
        break;
    }
    case 8:
        // orig 0x1715F0 case 8: an ASEG (near c->oid) applied on its own objects from 0 at speed 1 (0x12F9B8); natively
        // dropped with a warning before (audit 2026-11 A6)
        if (LO* p = PloNear(c->oid); p && FCidDerivedFrom(p->Cid(), S3CID(0x6D)))
            ApplyAseg(static_cast<ASEG*>(p), nullptr, 0.0f, 1.0f, 0, nullptr);
        break;
    case 16:
        // (s3fix-ai2) orig3 0x197C08 case 16: the guard turned to its home heading (+0x340 = Sly 2's +0x310); the home
        // list's second command (0x250BD8's 0x1975C8, guardstart.cpp)
        SetGuardHeading(pg, pg->radHome);
        break;
    case 15:
        // an alarm of a script object (0x1E0020 on the near object c->oid with the alarm c->n8)
        // orig3: 0x197C08 case 15: 0x2261A0 on the object c->n4 (a Sly 3 SCPT: its alarm list +0x64 / +0x68, at most
        // 16, no duplicates) with the word +0x8. E.g. v_ext's follow 2242: list 2244 sets SCPT 2243's alarm 139577, which
        // the script's 0x0E waits for (disguise 2357: 2359 -> 2358's 139896); natively Sly 2's SCPT alarm was set
        if (LO* po = PloNear(c->oid))
        {
            if (SCPT3* ps = FScripts3Active() ? PscptOfLo3(po) : nullptr) SetScptAlarm3(ps, c->n8, true);
            else EnsureScptAlarm(po, c->n8);
        }
        break;
    default:
    {
        // (ops 17 / 18: Sly 3's jobs 0xED / 0xEC on the near object; their builders (EOPIDs 744 / 745, thunks 0x108760 /
        // 0x1087E8) are called by no world's options or scripts (s3fix-ai2: every world's splice and load methods))
        static bool s_afWarned[19] = {};
        if (c->op >= 0 && c->op < 19 && !s_afWarned[c->op])
            std::fprintf(stderr, "ai: command %d not ported\n", c->op);
        if (c->op >= 0 && c->op < 19) s_afWarned[c->op] = true;
        break;
    }
    }
    tCmd = g_clock.t;
}

// orig: 0x00171C18 (orig3: 0x1982C8, the same C in the Sly 3 decomp)
void JOBSCRIPT::Save(SAVEDSCRIPT* p)
{
    const int k = pguard->kMove;
    if (k == -1)
    {
        p->pcmd = pcmd;
        p->plo = ploNear;
        if (pcmd && pcmd->op == 6 && pchild) p->g = static_cast<JOBPATHSTEP*>(pchild)->s;
    }
    else if (k >= -1 && k < 2) *p = SAVEDSCRIPT{};
}

// ---- 0xAA: waiting between patrols ----

// orig: 0x00179A58
void JOBWAIT::Init()
{
    st = -1;
    tA = FLT_MAX;
    tB = FLT_MAX;
    AddGuardState(pguard, 0x1E);
}

// orig: 0x00170E90 (the saved place re-found: over the list's place (3 / 7) and path (6) commands, the one nearest
// pos, the 11 / 12 markers skipping, the 0 commands switching the near object (from the list itself); a path searched
// from the saved distance when it is the saved command; *psaved overwritten when one is found; audit 2026-11 A4)
void RefindSavedScript(CMDLIST* plist, const glm::vec3& pos, SAVEDSCRIPT* psaved)
{
    if (!plist) return;
    auto near = [](LO* pcur, OID oid) -> LO* { return pcur ? PloFindSwNearest(pcur, oid) : PloFindSwAny(oid); };
    LO* pcur = plist;
    bool fStopped = false;
    float best = FLT_MAX;  // D_002A52B0
    SAVEDSCRIPT choice;
    bool fChosen = false;
    glm::vec3 hit = pos;
    for (const auto& up : plist->acmd)
    {
        CMD* c = up.get();
        switch (c->op)
        {
        case 11: fStopped = true; break;
        case 12: fStopped = false; break;
        case 3: case 7:
        {
            if (fStopped) break;
            if (c->oid != -1)
            {
                // 0x1710F8: a path's point nearest pos, else the object's position
                LO* po = near(pcur, c->oid);
                if (po && FIsLoDerivedFrom(po, S3CID(0xA)))
                {
                    if (const CRV* pcrv = PcrvFromLo(po)) NearestCrvAll(pcrv, pos, &hit, nullptr, nullptr, nullptr);
                }
                else hit = po ? PosAi(po) : pos;
            }
            else if (c->ppos8) hit = glm::vec3(*c->ppos8);
            const float d = glm::length(pos - hit);
            if (d < best)
            {
                best = d;
                choice.pcmd = c;
                choice.plo = pcur;
                fChosen = true;
            }
            break;
        }
        case 6:
        {
            if (fStopped) break;
            LO* po = near(pcur, c->oid);
            const CRV* pcrv = po ? PcrvFromLo(po) : nullptr;
            if (!pcrv) break;
            float value = 0.0f;
            if (psaved && psaved->pcmd == c) NearestCrvS(pcrv, pos, psaved->g, &hit, nullptr, nullptr, &value);  // 0x1E7380 (no filter)
            else NearestCrvAll(pcrv, pos, &hit, nullptr, nullptr, &value);                                      // 0x1E6F60
            const float d = glm::length(pos - hit);
            if (d < best)
            {
                best = d;
                choice.pcmd = c;
                choice.g = value;
                choice.plo = pcur;
                fChosen = true;
            }
            break;
        }
        case 0: pcur = near(pcur, c->oid); break;
        default: break;
        }
    }
    if (psaved && fChosen) *psaved = choice;
}

// orig: 0x00179AA0
void JOBWAIT::Enter()
{
    GUARD* pg = pguard;
    if (pg->pcmdlistPatrol) pcmdlist = pg->pcmdlistPatrol;
    else if (pg->grfFE8 & 2) pcmdlist = pg->pcmdlistHome;
    else
    {
        pcmdlist = nullptr;
        SetWaitState(2);
        return;
    }
    if (pg->saved2DC.pcmd) RefindSavedScript(pcmdlist, PosAi(pg->palo), &pg->saved2DC);  // 0x170E90
    SetWaitState(pg->fFC8 || FGamePausedForAi() ? 3 : 0);  // (0x209098)
}

// orig: 0x00179B60
void JOBWAIT::Exit()
{
    SetWaitState(-1);
    AIJOB::Exit();
    RemoveGuardState(pguard, 0x1E);
}

// orig: 0x00179D30
void JOBWAIT::SetWaitState(int n)
{
    if (n == st) return;
    if (st == 0 && pchild) static_cast<JOBSCRIPT*>(pchild)->Save(&pguard->saved2DC);
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    if (static const char* s_sz = std::getenv("SLY2N_PATHSTEPPRINT"); s_sz && pg->palo && pg->palo->oid == std::atoi(s_sz))
        std::fprintf(stderr, "wait %d t %.3f state %d at %.0f %.0f %.0f\n", pg->palo->oid, g_clock.t, n, PosAi(pg->palo).x, PosAi(pg->palo).y,
                     PosAi(pg->palo).z);
    if (n == 1 || n == 2)
    {
        PjobPush(pg, 0x9E)->Enter();
        // orig 0x179EF8: the next wait's end from the range +0x2D4
        if (!(tB < FLT_MAX))
        {
            if (pg->tWaitB0 == FLT_MAX) tB = FLT_MAX;
            else tB = g_clock.t + GRandInRange(pg->tWaitB0, pg->tWaitB1);
        }
        tA = FLT_MAX;
    }
    else if (n == 0)
    {
        auto* o = static_cast<JOBSCRIPT*>(PjobPush(pg, 0xA9));
        o->SetTarget(pcmdlist, 0, &pg->saved2DC);
        o->Enter();
        if (!(tA < FLT_MAX))
        {
            if (pg->tWaitA0 == FLT_MAX) tA = FLT_MAX;
            else tA = g_clock.t + GRandInRange(pg->tWaitA0, pg->tWaitA1);
        }
        tB = FLT_MAX;
        if (static const char* s_sz = std::getenv("SLY2N_PATHSTEPPRINT"); s_sz && pg->palo && pg->palo->oid == std::atoi(s_sz))
            std::fprintf(stderr, "wait %d t %.3f run until %.3f (range %.2f..%.2f, stand %.2f..%.2f)\n", pg->palo->oid, g_clock.t, tA, pg->tWaitA0,
                         pg->tWaitA1, pg->tWaitB0, pg->tWaitB1);
    }
    else if (n == 3)
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9E));
        o->nAnim = 1;  // (+0x3C: the alarmed stand)
        o->Enter();
    }
}

// orig: 0x00179BA0
void JOBWAIT::Update()
{
    AIJOB::Update();
    const bool c = pguard->fFC8 != 0 || FGamePausedForAi();  // orig 0x209098
    while (!FJobDone(this))
    {
        const int s0 = st;
        switch (s0)
        {
        case 1:
            if (c) SetWaitState(3);
            else if (tB < g_clock.t) SetWaitState(0);
            break;
        case 2:
            if (c) SetWaitState(3);
            break;
        case 0:
            if (c) SetWaitState(3);
            else if (tA < g_clock.t) SetWaitState(1);
            else if (pchild && static_cast<JOBSCRIPT*>(pchild)->FDone())
            {
                pcmdlist = nullptr;  // (+0x40: no list any more)
                SetWaitState(2);
            }
            break;
        case 3:
            if (!c) SetWaitState(pcmdlist ? 1 : 2);
            break;
        default: break;
        }
        if (st == s0) break;
    }
}

// ---- 0xBA: go to ----

// orig: 0x0017D360 (orig3: 0x1D76E8, the same C in the Sly 3 decomp)
void JOBGOTO::Init()
{
    nAnim = -1;
    tSearch = -FLT_MAX;
    st = -1;
    nSerial = 0;  // TODO(ai): the world BSP's polygon serial (+0x28)
}

// orig: 0x0017D3B0
void JOBGOTO::Enter()
{
    if (nAnim != -1) AddGuardState(pguard, nAnim);
    SetState(4);
    Search();
}

// orig: 0x0017D408
void JOBGOTO::Exit()
{
    AIJOB::Exit();
    SetState(-1);
    if (nAnim != -1) RemoveGuardState(pguard, nAnim);
}

// orig: 0x0017D450
void JOBGOTO::SetState(int n)
{
    const int old = st;
    if (n == old) return;
    if (!(static_cast<unsigned>(n) < 3 && old >= 0 && old < 3)) EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    switch (n)
    {
    case 4:
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9E));
        o->ploFace = plo;
        o->Enter();
        break;
    }
    case 1: case 2:
    {
        auto* o = static_cast<JOBFOLLOW*>(pchild);
        if (!o)
        {
            o = static_cast<JOBFOLLOW*>(PjobPush(pg, 0xA7));
            o->ploArg = plo;
            o->fNoAvoid = fDirect;
            int k = 9;
            if (plo && !fAC && (pg->grfFE8 & 4)) k = 8;
            o->kMove = k;
            o->Follow(&pg->crv294, 0);
            o->Enter();
        }
        else o->Follow(&pg->crv294, 0);
        // (orig3 0x1D77E0: the free run in state 1 when the path step's goal was not clamped, +0x94 -> follower +0xA0)
        static const bool s_fNoFree = std::getenv("SLY3_GOTONOFREE") != nullptr;   // (debug: no free run)
        o->fFree = fFree && n == 1 && !s_fNoFree;
        break;
    }
    case 3:
    {
        // the link's job (0xBE) on the path's first link
        auto* o = static_cast<JOBLINK*>(PjobPush(pg, 0xBE));
        o->plink = anode.empty() ? nullptr : static_cast<NAVLINK*>(anode.front());
        o->Enter();
        break;
    }
    case 5:
    {
        // orig3 0x1D77E0 case 5: Sly 3's job 0xE5 with the point (Sly 2: 0xBF, a jump there)
        auto* o = static_cast<JOBSETTLE3*>(PjobPush(pg, CID_JOBSETTLE3));
        o->goal = goalFallback;
        o->Enter();
        break;
    }
    default: break;
    }
}

// orig: 0x0017D8A8
void JOBGOTO::Target17D8A8()
{
    anode.clear();
    goalCur = goal;
    if (fDirect) return;
    const glm::vec3 posSelf = PosAi(pguard->palo);
    const glm::vec3 v = PosGoal(goal, posSelf);
    NAVREGION* q = PregionAt(posSelf, false);
    NAVREGION* r = PregionAt(v, false);
    bool fFail = false;
    if (static const bool s_fDbg = std::getenv("SLY2N_GOTODEBUG") != nullptr; s_fDbg)
    {
        std::printf("goto target: t %.3f guard %d region %d -> %d (%.0f %.0f %.0f -> %.0f %.0f %.0f)\n", g_clock.t, pguard->palo->oid,
                    q && q->pmesh ? q->pmesh->oid : -1, r && r->pmesh ? r->pmesh->oid : -1, posSelf.x, posSelf.y, posSelf.z, v.x, v.y, v.z);
        static bool s_fLinks = false;
        if (!s_fLinks)
        {
            s_fLinks = true;
            for (NAVLINK* pl : AplinkWorld())
                std::printf("  link %d %d->%d kind %d allowed %d recs %zu\n", pl->plo->oid, pl->pregionBegin && pl->pregionBegin->pmesh ? pl->pregionBegin->pmesh->oid : -1,
                            pl->pregionEnd && pl->pregionEnd->pmesh ? pl->pregionEnd->pmesh->oid : -1, pl->kind, FNavLinkAllowed(pl, pguard) ? 1 : 0, pl->agoal.size());
        }
    }
    if (!r) fFail = true;
    else if (r != q)
    {
        // 0x1C21D8: the links over the regions to the target's (else, with +0xC0, to a region holding it: the goal
        // its nearest walkable point there, 0x1C0940)
        std::vector<NAVLINK*> apl;
        int n = CNavLinkPath(pguard, v, true, 1, &apl);
        if (n <= 0)
        {
            if (!fC0) fFail = true;
            else
            {
                n = CNavLinkPath(pguard, v, false, 1, &apl);
                if (!n) fFail = true;
                else
                {
                    NAVREGION* e = q;
                    if (!apl.empty() && apl[0]) e = apl.back()->pregionEnd;
                    else apl.clear();
                    glm::vec3 posNear(0.0f);
                    goalCur.pcrv = nullptr;
                    goalCur.plo = nullptr;
                    if (e && FNavPoint(e, v, &posNear, 1)) goalCur.pos = glm::vec4(posNear, 0.0f);
                }
            }
        }
        for (NAVLINK* pl : apl)
            if (pl) anode.push_back(pl);
    }
    if (fFail && std::getenv("SLY2N_GOTODEBUG"))
    {
        std::printf("goto: t %.3f guard %d no way from region %d to %d (%.0f %.0f %.0f -> %.0f %.0f %.0f)\n", g_clock.t, pguard->palo->oid,
                    q && q->pmesh ? q->pmesh->oid : -1, r && r->pmesh ? r->pmesh->oid : -1, posSelf.x, posSelf.y, posSelf.z, v.x, v.y, v.z);
        for (NAVLINK* pl : AplinkWorld())
            if (pl->pregionBegin == q)
                std::printf("  link %d %d->%d kind %d allowed %d\n", pl->plo->oid, q->pmesh ? q->pmesh->oid : -1,
                            pl->pregionEnd && pl->pregionEnd->pmesh ? pl->pregionEnd->pmesh->oid : -1, pl->kind, FNavLinkAllowed(pl, pguard) ? 1 : 0);
    }
    if (fFail)
    {
        goalCur.pos = glm::vec4(posSelf, 0.0f);
        goalCur.pcrv = nullptr;
        goalCur.plo = nullptr;
    }
}

// orig: 0x0017DA28 (Sly 3 USA 0x1D7D10 uses the live +0x1144 movement capabilities)
void JOBGOTO::Search()
{
    if (st == -1) return;
    if (!(GuardField3(pguard, 0x1144) & 2)) return;
    if (FJobDone(this)) return;
    SetState(0);
    Target17D8A8();
    GOAL g;
    int k;
    if (anode.empty())
    {
        g = goalCur;
        k = 1;
    }
    else
    {
        // the first link's begin; near its walked segment already: the link's job 0xBE (3)
        NAVLINK* pl = static_cast<NAVLINK*>(anode.front());
        g = pl->agoal.empty() ? goalCur : pl->agoal.front();
        k = 2;
        if (pl->kind == 0)
        {
            const glm::vec3 pos = PosAi(pguard->palo);
            const glm::vec3 a = pl->posBegin, b = pl->posEnd;
            const glm::vec3 d = b - a;
            const float dd = glm::dot(d, d);
            const float t = dd > 1e-6f ? glm::dot(pos - a, d) / dd : -1.0f;  // 0x11EE08
            if (0.0f < t && t < 1.0f)
            {
                const glm::vec3 c = a + d * t;
                if (glm::length(glm::vec2(c - pos)) < 50.0f && std::fabs(c.z - pos.z) < 300.0f) k = 3;
            }
        }
    }
    if (k > 0 && k < 3)
    {
        CRV* b = &pguard->crv294;
        const glm::vec3 posSelf = PosAi(pguard->palo);
        const glm::vec3 q = PosGoal(g, posSelf);
        // orig3 0x1D7D10: the path record 0x1EF038 in the guard's region (none when direct: straight); a failed search is
        // Sly 3's 5-unit stub (arrived at once), with no fallback state (Sly 2's 5: its jump job; SLY3_FOLLOWA7=1)
        static const bool s_fOld = std::getenv("SLY3_FOLLOWA7") != nullptr;
        NAVREGION* e = fDirect ? nullptr : PregionAt(posSelf, false);
        if (s_fOld)
        {
            if (fDirect)
            {
                b->crvk = 0;
                b->fClosed = 0;
                b->apos = {posSelf, q};
                b->ag = {0.0f, 1.0f};
                RecalcCrv(b, glm::mat4(1.0f));
            }
            else if (!e || !FNavPathCrv(e, posSelf, q, b))
            {
                k = 5;
                goalFallback = g;
            }
        }
        else NavPathCrv3(e, posSelf, q, b);
    }
    if (static const char* s_sz = std::getenv("SLY2N_PATHSTEPPRINT"); s_sz && pguard->palo && pguard->palo->oid == std::atoi(s_sz))
    {
        const glm::vec3 p = PosAi(pguard->palo), q = PosGoal(g, p);
        std::fprintf(stderr, "goto search %d t %.3f state %d links %zu at %.0f %.0f %.0f to %.0f %.0f %.0f direct %d\n", pguard->palo->oid, g_clock.t, k,
                     anode.size(), p.x, p.y, p.z, q.x, q.y, q.z, fDirect);
    }
    SetState(k);
    tSearch = g_clock.t;
    nSerial = 0;
}

// orig: 0x0017DCB8 (orig3: 0x1D7F90, the same code in Sly 3)
int JOBGOTO::NArrived() const
{
    if (st != 1) return 0;
    return pchild && static_cast<JOBFOLLOW*>(pchild)->FArrived() ? st : 0;
}

// orig: 0x0017DCF8
bool JOBGOTO::FStuck() const
{
    if (st >= 3 || st <= 0) return false;
    return pchild && static_cast<JOBFOLLOW*>(pchild)->st == 3;  // 0x178D80
}

// orig: 0x0017DD38 (orig3: 0x1D7FD0, the same C in the Sly 3 decomp)
void JOBGOTO::SetGoal(const GOAL& g)
{
    goal = g;
    tSearch = -FLT_MAX;
    Search();
}

// orig: 0x0017D6C8 (Sly 3 USA reads +0x1144 at 0x1D79E4)
void JOBGOTO::Update()
{
    AIJOB::Update();
    if (!(GuardField3(pguard, 0x1144) & 2)) return;
    while (!FJobDone(this))
    {
        const int s0 = st;
        switch (s0)
        {
        case 1: case 2:
        {
            auto* t = static_cast<JOBFOLLOW*>(pchild);
            if (s0 == 2 && t && t->FArrived()) SetState(3);
            else if (T_RESEARCH < g_clock.t - tSearch /* || the world's polygons changed (+0xA4) */) Search();
            else if (t && t->FStuck())
            {
                // the shortcut at the path's end (5)
                goalFallback = GOAL{};
                glm::vec3 p;
                EvalCrvS(t->pcrv, std::min(SLengthCrv(t->pcrv), t->s + S_SHORTCUT), &p, nullptr);
                // (orig3 0x1D79C0: the z of 0x250600, the guard's cached floor point: natively its feet, the position plus
                // its base +0x260; Sly 2 took the body's probe vertex, which rises and falls with the clip)
                // (and as z, not as w: vec4(p, z) had put it in w, so the path's height was used)
                p.z = PosAi(pguard->palo).z + St(pguard).vecBase.z;
                goalFallback.pos = glm::vec4(p, 0.0f);
                if (std::getenv("SLY2N_GOTODEBUG"))
                    std::printf("goto stuck: t %.3f guard %d s %.0f len %.0f -> %.0f %.0f %.0f\n", g_clock.t, pguard->palo->oid, t->s,
                                SLengthCrv(t->pcrv), goalFallback.pos.x, goalFallback.pos.y, goalFallback.pos.z);
                SetState(5);
            }
            break;
        }
        case 3:
            // the link crossed (0x17E570: its state -1): searched again from the new region
            if (!pchild || static_cast<JOBLINK*>(pchild)->st == -1) Search();
            break;
        case 5:
            // the point reached (orig3 0x1D79C0: 0x238AD0, the child's own done test)
            if (!pchild || static_cast<JOBSETTLE3*>(pchild)->FDone()) Search();
            break;
        default: break;
        }
        if (s0 == st) break;
    }
}

// ---- 0xC0: steps along a path ----
bool FPathSpanAt(LO* ploPath, const CRV* pcrv, float g, float* pgMin, float* pgMax);  // spawner.cpp
void UpdatePathSpans(LO* ploPath, const CRV* pcrv);  // spawner.cpp (0x1EA000)

// orig: 0x0017EB48
void JOBPATHSTEP::Init()
{
    s = -1.0f;
    AddGuardState(pguard, 0x2E);
}

// orig: 0x0017EB88
void JOBPATHSTEP::Enter()
{
    const glm::vec3 posSelf = PosAi(pguard->palo);
    glm::vec3 q;
    if (0.0f <= s) s = SNearestFrom(pcrv, posSelf, s, &q);
    else
    {
        float sN = 0;
        NearestCrvAll(pcrv, posSelf, &q, nullptr, nullptr, &sN, &AXIS_Z);
        s = sN;
    }
    pos = glm::vec4(q, 0.0f);
    auto* o = static_cast<JOBGOTO*>(PjobPush(pguard, 0xBA));
    o->plo = plo50;
    o->fAC = n54;
    o->fDirect = fFromReact;
    Step(true);
    o->Enter();
}

// orig: 0x0017EC80
void JOBPATHSTEP::Exit()
{
    AIJOB::Exit();
    RemoveGuardState(pguard, 0x2E);
}

// orig: 0x0017ECB0 (orig3: 0x157648, the same C in the Sly 3 decomp)
void JOBPATHSTEP::Update()
{
    AIJOB::Update();
    if (pchild && static_cast<JOBGOTO*>(pchild)->NArrived()) Step(false);
}

// orig: 0x0017ECF0
void JOBPATHSTEP::Step(bool fForce)
{
    // (orig3 0x1D9500: 100 when the guard's option 264 (+0x2F0) is 1 or 2, else 250; Sly 2 took 100 for class 0x3A,
    // which every Sly 3 guard is; SLY3_PATHSTEP2=1: Sly 2's rule)
    static const bool s_fStep2 = std::getenv("SLY3_PATHSTEP2") != nullptr;
    const int k2F0 = GuardField3(pguard, 0x2F0, 0);
    float d = s_fStep2 ? (pguard->palo->Cid() == S3CID(0x3A) || FCidDerivedFrom(pguard->palo->Cid(), S3CID(0x3A)) ? S_STEP_3A : S_STEP)
                       : (0 < k2F0 && k2F0 < 3 ? S_STEP_3A : S_STEP);
    if (!fForward) d = -d;
    float t = s + d;
    bool fClamped = false;
    if (!pcrv->fClosed)
    {
        const float c = Clamp(t, SStart(pcrv), SLengthCrv(pcrv));
        fClamped = c != t;
        t = c;
    }
    else t = SWrapCrv(pcrv, t);
    if (!fFromReact)
    {
        // the path's AI record (0x1EA000: kept as loaded; 0x1EA3B0): a step into an off-region span goes on to
        // the span's far end (its end going forward, its start going back), wrapped
        float gMin = 0.0f, gMax = 0.0f;
        UpdatePathSpans(ploPath, pcrv);
        if (FPathSpanAt(ploPath, pcrv, t, &gMin, &gMax)) t = SWrapCrv(pcrv, fForward ? gMax : gMin);
    }
    if (!fForce && std::fabs(s - t) < S_STEP_MIN) return;
    if (static const char* s_sz = std::getenv("SLY2N_PATHSTEPPRINT"); s_sz && pguard->palo && pguard->palo->oid == std::atoi(s_sz))
    {
        if (fForce && std::getenv("SLY2N_PATHSAMPLE"))
        {
            std::fprintf(stderr, "  path crvk %d closed %d points %zu guard at %.1f %.1f %.1f\n", pcrv->crvk, pcrv->fClosed, pcrv->apos.size(),
                         PosAi(pguard->palo).x, PosAi(pguard->palo).y, PosAi(pguard->palo).z);
            for (size_t i = 0; i < pcrv->apos.size(); ++i)
            {
                const glm::vec3 w = glm::vec3(pcrv->mat * glm::vec4(glm::vec3(pcrv->apos[i]), 1.0f));
                std::fprintf(stderr, "  ctl %zu g %.1f s %.1f at %.0f %.0f %.0f\n", i, pcrv->ag[i], SFromCrvG(pcrv, pcrv->ag[i]), w.x, w.y, w.z);
            }
        }
        if (fForce && std::getenv("SLY2N_PATHSAMPLE"))
            for (float g = 0.0f; g < SLengthCrv(pcrv); g += 250.0f)
            {
                glm::vec3 q;
                EvalCrvS(pcrv, g, &q, nullptr);
                std::fprintf(stderr, "  path s %.0f at %.0f %.0f %.0f\n", g, q.x, q.y, q.z);
            }
        glm::vec3 q;
        EvalCrvS(pcrv, t, &q, nullptr);
        std::fprintf(stderr, "pathstep %d t %.3f path %d fwd %d react %d s %.1f -> %.1f (len %.1f closed %d) goal %.0f %.0f %.0f\n", pguard->palo->oid,
                     g_clock.t, ploPath ? ploPath->oid : -1, fForward, fFromReact, s, t, SLengthCrv(pcrv), pcrv->fClosed, q.x, q.y, q.z);
    }
    s = t;
    glm::vec3 q;
    EvalCrvS(pcrv, t, &q, nullptr);
    pos = glm::vec4(q, 0.0f);
    GOAL g;
    g.pos = pos;
    if (pchild)
    {
        static_cast<JOBGOTO*>(pchild)->fFree = !fClamped;   // (orig3 0x1D9500: the go-to's +0x94)
        static_cast<JOBGOTO*>(pchild)->SetGoal(g);
    }
}

// orig: 0x0017EEB8
bool JOBPATHSTEP::FAtEnd() const
{
    if (pcrv->fClosed) return false;
    const float g = fForward ? SLengthCrv(pcrv) : SStart(pcrv);
    return !(S_PATHEND < std::fabs(s - g));
}

// orig: 0x0017EE78 (orig3: 0x1577C0, the same C in the Sly 3 decomp)
bool JOBPATHSTEP::FDone()
{
    if (!FAtEnd()) return false;
    return pchild && static_cast<JOBGOTO*>(pchild)->NArrived();
}

// ---- 0xBD: away from an object ----

namespace
{
constexpr float T_BD_CHOOSE = 0.5f;      // D_002BE760
constexpr float S_BD_GOAL_NEAR = 150.0f; // D_002BE764
constexpr float S_BD_FROM_NEAR = 300.0f; // D_002BE768
constexpr float S_BD_RAY = 500.0f;       // D_002BE76C
constexpr float A_RAD_BD_RAY[16] = {0.0f, 0.15f, -0.15f, 0.3f, -0.3f, 0.6f, -0.6f, 1.0f, -1.0f, 1.5f, -1.5f, 2.0f, -2.0f, 2.5f, -2.5f, 3.14f};  // D_002BE770
float SDistXY(const glm::vec3& a, const glm::vec3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
}

// orig: 0x0017DD70 (orig3: 0x1344A0, the same code in Sly 3)
void JOBBD::Init()
{
    AIJOB::Init();
    AddGuardState(pguard, 0x2B);
    st = -1;
}

// orig: 0x0017DDA8
// (s3fix-ai2) orig3 0x17F9B8 (Sly 3's 0xE3): the state 0 only; Sly 2's SetGuardPursued(the object) is gone
void JOBBD::Enter()
{
    AIJOB::Enter();
    SetState(0);
}

// orig: 0x0017DDE8: the detector forgets (0x153FF8), nothing pursued, state 0x2B removed
// (s3fix-ai2) orig3 0x17F9E8: the detector forgets (0x170360), the state 0x3C (= 0x2B) removed; no pursued object to
// let go (the enter set none)
void JOBBD::Exit()
{
    AIJOB::Exit();
    SetState(-1);
    GUARD* pg = pguard;
    if (pg->pdet)
        for (DETENTRY& e : pg->pdet->ae)
        {
            e.st = 0;
            e.t8 = g_clock.t;
        }
    RemoveGuardState(pg, 0x2B);
}

// orig: 0x0017E278
void JOBBD::SetState(int n)
{
    if (n == st) return;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    switch (n)
    {
    case 0:
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
        o->nAnim = 0xB;
        o->ploFace = ploFrom;
        o->Enter();
        break;
    }
    case 1:
    {
        auto* o = static_cast<JOBGOTO*>(PjobPush(pguard, 0xBA));
        o->fC0 = 1;
        o->nAnim = 0x1C;
        ChooseAway();
        o->Enter();
        break;
    }
    case 2:
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9E));
        o->nAnim = 1;
        o->Enter();
        break;
    }
    }
}

// orig: 0x0017E0E0: of 16 rays of 500 around the direction away from the object (the walkable area's points,
// 0x1C0B50), the one farthest from it becomes the goto's goal (else the goal's current point)
void JOBBD::ChooseAway()
{
    tChoose = g_clock.t;
    auto* pgoto = static_cast<JOBGOTO*>(pchild);
    if (!pgoto) return;
    const glm::vec3 a = PosAi(ploFrom), b = PosAi(pguard->palo);
    const glm::vec3 d = b - a;
    NAVREGION* preg = PregionAt(b, false);  // (the guard's +0xE8 +0xDC +0x10)
    float best = 0.0f;
    const float rad = std::atan2(d.y, d.x);
    glm::vec3 r = PosGoal(pgoto->goal, b);
    for (float radOff : A_RAD_BD_RAY)
    {
        const glm::vec3 s = b + cmm::SetVectorCylind(rad + radOff, S_BD_RAY, 0.0f);  // 0x11E1A0
        glm::vec3 hit(0.0f);
        const bool fHit = preg && FKeepOnNav(preg, s, &hit);
        if (static bool s_fPolys = std::getenv("SLY2N_AWAYDBG") != nullptr; s_fPolys && preg)
        {
            s_fPolys = false;
            std::printf("  region mesh %d: %zu poly slots\n", preg->pmesh ? reinterpret_cast<LO*>(preg->pmesh)->oid : -1, preg->apoly.size());
            for (const NAVPOLY* pp : preg->apoly)
                if (pp && pp->posMax.x > -2500 && pp->posMin.x < -500 && pp->posMax.y > 5300 && pp->posMin.y < 7000)
                    std::printf("  poly %d (%.0f %.0f)..(%.0f %.0f) pts %zu\n", pp->plo ? pp->plo->oid : -1, pp->posMin.x, pp->posMin.y, pp->posMax.x, pp->posMax.y,
                                pp->aposWorld.size());
        }
        if (std::getenv("SLY2N_AWAYDBG"))
            std::printf("  ray %.2f (%.0f %.0f) -> %d (%.1f %.1f %.1f) d %.1f\n", radOff, s.x, s.y, int(fHit), hit.x, hit.y, hit.z, SDistXY(hit, a));
        if (fHit)
        {
            const float g = SDistXY(hit, a);
            if (g > best)
            {
                best = g;
                r = hit;
            }
        }
    }
    if (std::getenv("SLY2N_HITDEBUG"))
        std::printf("away: t %.3f guard %d from (%.0f %.0f) at (%.0f %.0f) region %p -> (%.1f %.1f %.1f) best %.1f\n", g_clock.t, pguard->palo->oid, a.x, a.y, b.x, b.y,
                    (void*)preg, r.x, r.y, r.z, best);
    GOAL x;
    x.pos = glm::vec4(r, 0.0f);
    pgoto->SetGoal(x);  // 0x17DD38
}

// orig: 0x0017DE50
void JOBBD::Update()
{
    AIJOB::Update();
    GUARD* pg = pguard;
    while (!FJobDone(this))
    {
        const int s = st;
        switch (st)
        {
        case 0:
            if (pchild && static_cast<JOBMOVE*>(pchild)->st == 1) SetState(1);  // (0x174FB8)
            break;
        case 1:
            if (FGuardStill(pg)) SetState(2);
            else
            {
                tLeft -= g_clock.dt;
                if (tLeft <= 0.0f)
                {
                    LO* o = PloGuardTarget(pg);  // (vt slot 88)
                    if (o == ploFrom && FTargetClass(pg->acid3C4, o)) tLeft = GRandInRange(5.0f, 7.0f);  // 0x208B38 / 0x208BB0
                    else SetState(-1);
                }
            }
            break;
        case 2:
            if (!FGuardStill(pg)) SetState(1);
            break;
        }
        if (st == s) break;
    }
    if (st == 1 && pchild && g_clock.t - tChoose > T_BD_CHOOSE)
    {
        const glm::vec3 posG = PosAi(pg->palo);
        const glm::vec3 q = PosGoal(static_cast<JOBGOTO*>(pchild)->goal, posG);
        if (SDistXY(posG, q) < S_BD_GOAL_NEAR || SDistXY(posG, PosAi(ploFrom)) < S_BD_FROM_NEAR) ChooseAway();
    }
}

// orig: 0x0017CAC8
void JOBRAIL::Init()
{
    AIJOB::Init();
    st = -1;
    uSpeed = 1.0f;
    AddGuardState(pguard, 0x1B);
}
// orig: 0x0017CB10
void JOBRAIL::Enter() { AIJOB::Enter(); SetRailState(0); }
// orig: 0x0017CB40
void JOBRAIL::Exit()
{
    AIJOB::Exit();
    SetRailState(-1);
    RemoveGuardState(pguard, 0x1B);
}
// orig: 0x0017CD00
void JOBRAIL::SetRailState(int n)
{
    if (st == n) return;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    if (n == 0 || n == 1)
    {
        auto* move = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
        move->nAnim = n == 0 ? 9 : 2;
        move->Enter();
    }
}
// orig: 0x0017CDB8 (orig3: 0x1DA6F0, the same C in the Sly 3 decomp)
void JOBRAIL::SetDirection(int forward)
{
    const CRV* curve = PcrvFromLo(pguard->ploMove);
    if (!curve || curve->as.empty()) return;
    sGoal = forward ? SLengthCrv(curve) : curve->as.front();
    pguard->nMoveKind = pguard->sMove < sGoal;
    SetRailState(0);
}
// orig: 0x0017CE30
bool JOBRAIL::FDone() const { return std::fabs(pguard->sMove - sGoal) < 50.0f; }
// Sly 3 USA 0x1DA4F0 advances the rail coordinate using the guard's animation-driven speed.
void JOBRAIL::Update()
{
    AIJOB::Update();
    int previous;
    do
    {
        previous = st;
        if (st == 0)
        {
            GUARD* guard = pguard;
            const CRV* curve = PcrvFromLo(guard->ploMove);
            if (!curve) return;
            guard->nMoveKind = guard->sMove < sGoal;
            const float distance = St(guard).vecVel.x * g_clock.dt;
            guard->sMove = SWrapCrv(curve, guard->sMove + (guard->nMoveKind ? -distance : distance));
            if (FDone()) SetRailState(1);
            else
            {
                glm::vec3 direction;
                EvalCrvS(curve, guard->sMove, nullptr, &direction);
                if (!guard->nMoveKind) direction = -direction;
                SetGuardHeading(guard, std::atan2(direction.y, direction.x));
                if (auto* move = dynamic_cast<JOBMOVE*>(pchild))
                    if (ASEGA* animation = PasegaOfKinde(move->pkinde)) SetAsegaSpeed(animation, uSpeed);
            }
        }
    } while (st != previous);
}

// ---- 0xB9: climbing a ladder / pipe (kind 1) ----

// orig: 0x0017CE68
void JOBLADDER::Init()
{
    AIJOB::Init();
    st = -1;
    AddGuardState(pguard, 0x27);
}
// orig: 0x0017CEA0 (orig3: 0x1D8110, the same code in Sly 3)
void JOBLADDER::Enter()
{
    AIJOB::Enter();
    SetLadderState(0);
}
// orig: 0x0017CED0
void JOBLADDER::Exit()
{
    AIJOB::Exit();
    SetLadderState(-1);
    RemoveGuardState(pguard, 0x27);
}
// orig: 0x0017D058: 0 climbing (the move in state 9), 1 at the goal (the move in state 2, the speed reset)
void JOBLADDER::SetLadderState(int n)
{
    if (st == n) return;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    if (n == 0 || n == 1)
    {
        auto* move = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
        move->nAnim = n == 0 ? 9 : 2;
        move->Enter();
        if (n == 1) gSpeed = 0.0f;
    }
}
// orig: 0x0017D110: the goal the curve's end (forward) or start (orig3: 0x1DA388, the same C in the Sly 3 decomp)
void JOBLADDER::SetDirection(int forward)
{
    const CRV* curve = PcrvFromLo(pguard->ploMove);
    if (curve) sGoal = forward ? SLengthCrv(curve) : SStart(curve);
    pguard->nMoveKind = pguard->sMove < sGoal;
    SetLadderState(0);
}
// orig: 0x0017D188
bool JOBLADDER::FDone() const { return std::fabs(pguard->sMove - sGoal) < 50.0f; }
// orig: 0x0017CF10: while climbing, the place moved toward the goal at the move's speed (the step's velocity's z,
// +0x198, its sign by the direction: D_002DFB7C), eased (0x11D018 with {|speed|, 0, 0.1}); then the heading's frame
// the pipe's at the place, up it when climbing forward (0x1C3500 into +0x1B0)
void JOBLADDER::Update()
{
    AIJOB::Update();
    GUARD* guard = pguard;
    const CRV* curve = PcrvFromLo(guard->ploMove);
    if (!curve) return;
    int previous;
    do
    {
        previous = st;
        if (st == 0)
        {
            if (FDone()) SetLadderState(1);
            else
            {
                guard->nMoveKind = guard->sMove < sGoal;
                const float vz = St(guard).vecVel.z;
                const float target = guard->nMoveKind ? -vz : vz;
                const SMP smp{std::fabs(target), 0.0f, 0.1f};
                gSpeed = GSmooth(gSpeed, target, g_clock.dt, &smp, nullptr);
                guard->sMove = SWrapCrv(curve, guard->sMove + gSpeed * g_clock.dt);
            }
        }
    } while (st != previous);
    St(guard).matHeading = MatPipeFrame(guard->ploMove, guard->nMoveKind != 0, guard->sMove);
}

std::unique_ptr<AIJOB> PjobNewKind(CID cid)
{
    switch (cid)
    {
    case 0x9C: return std::make_unique<JOBREACT>();
    case 0x9D: return std::make_unique<JOBMOVE>();
    case 0x9E: return std::make_unique<JOBSTAND>();
    case 0xAF: return std::make_unique<JOBSLEEP>();
    case 0xBD: return std::make_unique<JOBBD>();
    case 0xB0: return std::make_unique<JOBB0>();
    case 0xB1: return std::make_unique<JOBB1>();
    case 0xA7: return std::make_unique<JOBFOLLOW>();
    case 0xA9: return std::make_unique<JOBSCRIPT>();
    case 0xAA: return std::make_unique<JOBWAIT>();
    case 0xBA: return std::make_unique<JOBGOTO>();
    case 0xC0: return std::make_unique<JOBPATHSTEP>();
    case 0xAC: return std::make_unique<JOBUSE>();
    case 0xAE: return std::make_unique<JOBPROX>();
    case 0xB6: return std::make_unique<JOBCHASE>();
    case 0xB8: return std::make_unique<JOBRAIL>();
    case 0xB9: return std::make_unique<JOBLADDER>();
    case 0xBB: case 0xBC:
    {
        auto p = std::make_unique<JOBHOLD>();
        p->nState = cid == 0xBB ? 0x28 : 0x29;
        return p;
    }
    case 0xBE: return std::make_unique<JOBLINK>();
    case 0xBF: return std::make_unique<JOBNAVPOINT>();
    case 0xB7: return std::make_unique<JOBSTATION>();
    case CID_JOBPASSWORD3: return std::make_unique<JOBPASSWORD3>();   // (Sly 3's 0xE7: aipassword3.cpp)
    case CID_JOBCARM3: return std::make_unique<JOBCARM3>();           // (Sly 3's 0xE9: aicarm3.cpp)
    case CID_JOBRIDE3: return std::make_unique<JOBRIDE3>();           // (Sly 3's 0xE8: airide3.cpp)
    case CID_JOBSETTLE3: return std::make_unique<JOBSETTLE3>();       // (Sly 3's 0xE5)
    case CID_JOBTRIGREACT3: return std::make_unique<JOBTRIGREACT3>(); // (Sly 3's 0xEA)
    case CID_JOBLOST3: return std::make_unique<JOBLOST3>();           // (Sly 3's 0xF2)
    default: return PjobNewPursuit(cid);  // (aipursuit.cpp)
    }
}

// ---- 0xBB / 0xBC: held on a bar / a 0x27 ----

// orig: 0x0017D1C0 / 0x0017D2B0
void JOBHOLD::Init()
{
    AIJOB::Init();
    AddGuardState(pguard, nState);  // 0x209890
}

// orig: 0x0017D1F0 / 0x0017D2E0: a stand (0x9D, state index 2); 0xBB: the heading's frame (+0x1B0) along the bar's x
// row (0x11B830 with z)
void JOBHOLD::Enter()
{
    AIJOB::Enter();
    auto* o = static_cast<JOBMOVE*>(PjobPush(pguard, 0x9D));
    o->nAnim = 2;
    o->Enter();
    if (nState == 0x28 && pguard->ploMove)
        StepPhysOf(pguard->palo).matHeading = BuildLookAtMatrix(glm::vec3(MatJtLo(pguard->ploMove)[0]), AXIS_Z);
}

// orig: 0x0017D280 / 0x0017D330
void JOBHOLD::Exit()
{
    AIJOB::Exit();
    RemoveGuardState(pguard, nState);  // 0x209970
}

// ---- 0xB7: the guard's station ----

// orig: 0x0017C638
void JOBSTATION::Init()
{
    AIJOB::Init();
    st = -1;
    AddGuardState(pguard, 0x26);  // 0x209890
}

// orig: 0x0017C6A0
void JOBSTATION::Enter()
{
    AIJOB::Enter();
    SetState(0);
}

// orig: 0x0017C670
void JOBSTATION::Exit()
{
    AIJOB::Exit();
    RemoveGuardState(pguard, 0x26);  // 0x209970
}

// orig: 0x0017C928
void JOBSTATION::SetState(int n)
{
    if (n == st) return;
    EndChildJob(&pchild);
    st = n;
    tSt = g_clock.t;
    GUARD* pg = pguard;
    if (std::getenv("SLY2N_GOTODEBUG"))
        std::printf("jobstation: t %.3f guard %d station %d state %d\n", g_clock.t, pg->palo->oid, plo ? plo->oid : -1, n);
    if (!plo) return;
    switch (n)
    {
    case 0:
    {
        auto* o = static_cast<JOBGOTO*>(PjobPush(pg, 0xBA));
        posLast = PosLoWorld(plo);
        o->fC0 = 1;
        GOAL g;
        g.pos = glm::vec4(PosJtConvert(plo, nullptr, glm::vec3(pos)), 0.0f);  // 0x1A6F00
        o->SetGoal(g);  // 0x17DD38
        o->plo = plo;
        o->Enter();
        break;
    }
    case 1:
    {
        auto* o = static_cast<JOBGOTO*>(PjobPush(pg, 0xBA));
        posLast = PosLoWorld(plo);
        o->fC0 = 1;
        o->plo = plo;
        o->fAC = 1;
        GOAL g;
        g.pos = glm::vec4(posLast, 0.0f);
        o->SetGoal(g);
        o->nAnim = 0x1C;
        o->Enter();
        break;
    }
    case 2:
    {
        auto* o = static_cast<JOBMOVE*>(PjobPush(pg, 0x9E));
        o->ploFace = plo;
        o->nAnim = 1;
        o->Enter();
        break;
    }
    default: break;
    }
}

// orig: 0x0017C6D0
void JOBSTATION::Update()
{
    AIJOB::Update();
    GUARD* pg = pguard;
    if (!plo) return;
    const glm::vec3 posObj = PosLoWorld(plo);
    const float dist = glm::length(glm::vec2(posObj - PosLoWorld(pg->palo)));
    while (!FJobDone(this))
    {
        const int prior = st;
        switch (st)
        {
        case 0:
            if (FGuardStill(pg)) SetState(2);
            else if (1000.0f < dist) SetState(1);
            else if (250.0f < glm::length(glm::vec2(posLast - posObj)))
            {
                posLast = posObj;
                GOAL g;
                g.pos = glm::vec4(PosJtConvert(plo, nullptr, glm::vec3(pos)), 0.0f);
                if (pchild) static_cast<JOBGOTO*>(pchild)->SetGoal(g);
            }
            break;
        case 1:
            if (FGuardStill(pg)) SetState(2);
            else if (dist < 700.0f) SetState(0);
            else if (250.0f < glm::length(glm::vec2(posLast - posObj)))
            {
                posLast = posObj;
                GOAL g;
                g.pos = glm::vec4(posObj, 0.0f);
                if (pchild) static_cast<JOBGOTO*>(pchild)->SetGoal(g);
            }
            break;
        case 2:
            if (!FGuardStill(pg)) SetState(0);
            break;
        default: break;
        }
        if (prior == st) return;
    }
}
