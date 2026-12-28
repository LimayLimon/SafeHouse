// Sly 3's tasks and jobs (task3.h).

#include "../copsmap3.h"
#include "../splitscreen3.h"
#include "../duel3.h"
#include "../galleon3.h"
#include "task3.h"
#include "suck3.h"
#include "scptgame3.h"
#include "../challenge3.h"

#include "cond3.h"
#include "trigger3.h"
#include "sly3.h"

#include "../activate.h"
#include "../booty.h"
#include "../po.h"
#include "../actor.h"
#include "../animfind.h"
#include "../brx.h"
#include "../disc.h"
#include "../modsave.h"
#include "../smrun.h"
#include "../sm.h"
#include "../savedata.h"
#include "../jobend3.h"
#include "../skipcut.h"
#include "../jt.h"
#include "../joy.h"
#include "../gauge3.h"
#include "../outfit3.h"
#include "../shop.h"
#include "../task.h"
#include "../sw.h"
#include "../savedata.h"
#include "../frontend.h"
#include "../objmethod.h"
#include "../transition.h"
#include "../update.h"
#include "../cls.h"
#include "../lo.h"
#include "../regionids.h"

#include <algorithm>
#include <functional>
#include <bit>
#include <cstdio>
#include <cassert>
#include <cstdlib>
#include <map>

TASKS3 g_tasks3;
TASKHOST3 g_taskhost3;
GAMETASKS3 g_gametasks3;

namespace
{
std::map<OID, TASK3*> s_mpoidtask;
std::map<OID, JOB3*> s_mpoidjob;
bool s_fPrint = false;

const OPT* PoptFind(const LO* plo, int eopid)
{
    for (const OPT& o : plo->aopt)
        if (o.eopid == eopid && !o.aval.empty()) return &o;
    return nullptr;
}
int NOpt(const LO* plo, int eopid, int nDefault)
{
    const OPT* p = PoptFind(plo, eopid);
    return p ? p->aval[0].n : nDefault;
}

float TNow() { return g_taskhost3.pfnTime ? g_taskhost3.pfnTime() : 0.0f; }

void Log(const char* sz, const TASK3* p, int n)
{
    if (s_fPrint) std::printf("task3: %s %d -> %d (state %d)\n", sz, p ? p->oid : -1, n, p ? p->nState : -1);
}

// The change's mode and context written into the task and its job for a call, restored after (the original's
// stack save of +0xFC / +0x100 and the job's +0xF0 / +0xF4)
struct CMODE3
{
    TASK3* ptask;
    JOB3* pjob;
    int nModeTask = 0, nModeJob = 0;
    void* ploTask = nullptr;
    void* ploJob = nullptr;
    CMODE3(TASK3* p, int nMode, void* plo) : ptask(p), pjob(p ? p->pjob : nullptr)
    {
        if (ptask) { nModeTask = ptask->nMode; ploTask = ptask->ploContext; ptask->nMode = nMode; ptask->ploContext = plo; }
        if (pjob) { nModeJob = pjob->nMode; ploJob = pjob->ploContext; pjob->nMode = nMode; pjob->ploContext = plo; }
    }
    ~CMODE3()
    {
        if (pjob) { pjob->nMode = nModeJob; pjob->ploContext = ploJob; }
        if (ptask) { ptask->nMode = nModeTask; ptask->ploContext = ploTask; }
    }
};

// orig3: 0x1880F0: the task reacts (its +0x40 clear and the change not a restore, mode 3)
bool FTaskLive(const TASK3* p) { return p->f40 == 0 && p->nMode != 3; }

// vt slot 3 (0x1C86B8) on the task's object: the message msg with no arguments
void Message3(TASK3* p, int msg)
{
    if (g_taskhost3.pfnMessage) g_taskhost3.pfnMessage(p, msg);
}

// ---- the progress (the save's values at the task's paths: 0x2BC010 read / 0x2BC050 write on 0x468D30)
bool FReadProgress(const std::vector<int16_t>& akey, int* pn)
{
    if (akey.empty()) return false;
    const CRef r = RefGetProgressKey(akey);
    if (r.m_tagk == TAGK_S32) *pn = r.m_n;
    else if (r.m_tagk == TAGK_Bool) *pn = r.m_bool ? 1 : 0;
    else if (r.m_tagk == TAGK_F32) *pn = int(r.m_g);
    else return false;
    return true;
}
int NProgress3(const std::vector<int16_t>& akey)
{
    int n = 0;
    return FReadProgress(akey, &n) ? n : 0;
}
void WriteProgressS32(const std::vector<int16_t>& akey, int n)
{
    if (akey.empty()) return;
    CRef r;
    r.SetS32(n);
    FSetProgressKey(akey, r);
}
void WriteProgressBool(const std::vector<int16_t>& akey, bool f)
{
    if (akey.empty()) return;
    CRef r;
    r.SetBool(f);
    FSetProgressKey(akey, r);
}

}  // namespace
// orig3: 0x188A38 FTaskDoneJh: unloaded (-1), the saved flag; else done (state 2 or 3)
bool FTaskDone3(const TASK3* p)
{
    if (p->nState == -1)
    {
        // (PC, mod packages: a custom task without a save key of its own: its state from the slot's side file, modsave.h)
        if (p->akeyState.empty() && g_disc.FCustomTasks())
            if (int n = -1; FModTaskState(p->oid, &n)) return n >= 2;
        return NProgress3(p->akeyDoneBool) != 0;
    }
    return p->nState >= 2;
}
namespace
{

// orig3: 0x187D30 Task_SaveVars (the job's save, not in its modes 1 / 2): its count +0x7C, "is_complete" (0x187CD0:
// its last task done), its float +0xA8. Without it no job was ever complete in the save and the chooser opened no
// episode.
void SaveJobVars3(JOB3* pj)
{
    if (!pj || pj->nMode == 1 || pj->nMode == 2) return;
    WriteProgressS32(pj->akeyCount, pj->f7c);
    WriteProgressBool(pj->akeyDoneBool, FJobDone3(pj));
    if (!pj->akeyReal.empty())
    {
        CRef r;
        r.SetF32(pj->gA8);
        FSetProgressKey(pj->akeyReal, r);
    }
}

// orig3: 0x188DE0 Task_SaveState (not in the modes 1 / 2: a restore, a reload): the counts, the done flag, the
// state, the abandoned flag cleared, then the job's Task_SaveVars 0x187D30
void SaveTask3(TASK3* p)
{
    if (p->nMode == 1 || p->nMode == 2 || p->nState == -1) return;
    // (PC, mod packages: a custom task without a save key of its own keeps its state in the slot's side file, modsave.h)
    if (p->akeyState.empty() && g_disc.FCustomTasks()) FSetModTaskState(p->oid, p->nState);
    WriteProgressS32(p->akeyActivated, p->cActivated);
    WriteProgressS32(p->akeyDone, p->cDone);
    WriteProgressBool(p->akeyDoneBool, FTaskDone3(p));
    WriteProgressS32(p->akeyState, p->nState);
    WriteProgressBool(p->akeyAbandoned, false);
    SaveJobVars3(p->pjob);
}

// ---- the broadcasts' messages (0x14 {code, object}: Task_Notify 0x189DF8 / JobOnEvent 0x186730 / the listeners)
void MessageArgs3(LO* plo, int msg, int n, LO* ploArg)
{
    if (plo && g_taskhost3.pfnMessageArgs) g_taskhost3.pfnMessageArgs(plo, msg, n, ploArg);
}

// orig3: 0x188A20 FIsTaskCurrent (SW +0x4048)
}  // namespace
bool FIsTaskCurrent(const TASK3* p) { return g_tasks3.ptaskActive == p; }
// orig3: 0x187CB8 FIsMissionCurrent (SW +0x4044)
bool FIsJobCurrent(const JOB3* p) { return g_tasks3.pjobCur == p; }
namespace
{

// orig3: 0x18AA48 (SW +0x4044 and GAME +0x1498: the job's oid; when it changes TrackJt 0x1B67C0(SW, 0, 0, 0): every
// tracked interaction target dropped, its aura faded out over 0.5 s (jt.cpp DropJtTrack))
void SetJobCur3(JOB3* p)
{
    if (p != g_tasks3.pjobCur) DropJtTrack();
    g_tasks3.pjobCur = p;
    g_gametasks3.oidJob = p ? p->oid : -1;
}
// orig3: 0x18AAB8 (SW +0x4048, GAME +0x149C)
void SetTaskActive3(TASK3* p)
{
    g_tasks3.ptaskActive = p;
    g_gametasks3.oidTask = p ? p->oid : -1;
}
// orig3: 0x18AAE0 (SW +0x404C, GAME +0x14A0)
void SetTaskCur3(TASK3* p)
{
    g_tasks3.ptaskCur = p;
    g_gametasks3.oidChk = p ? p->oid : -1;
}

// orig3: 0x189008: every prerequisite done (state >= 2), or available (1) with its +0x5C set
bool FTaskPrereqsDone(const TASK3* p)
{
    for (const TASK3* px : p->aprereq)
        if (px->nState < 2 &&
            !(px->nState == 1 && px->plo && px->plo->U32Field3(0, 0x5C, 0))) return false;  // EOPID 1398
    return true;
}

// orig3: 0x186338 (from JobSwitch 0x186248): the job becomes the current one, the broadcast 0x25 (TODO(sly3): its
// other effects: the job's objects / HUD, 0x186338's 728 bytes)
// (SW +0x407C / +0x4080: "oidCheckpointForce" / "widCheckpointForce", the task and world the Isle's episode resumes at
// (the chooser 0x289198, epmenu3.cpp): written by the job's activation (its target task +0x5C, EOPID 1366) and by its
// rewards (the target of the last job that follows its last task), 0 / 0 without one)
void WriteCheckpointForce3(const TASK3* pt)
{
    if (std::getenv("SLY3_NOCHKFORCE")) return;
    CRef r;
    r.SetS32(pt ? pt->oid : 0);
    FSetProgress({"oidCheckpointForce"}, r);
    r.SetS32(pt ? pt->iworld : 0);
    FSetProgress({"widCheckpointForce"}, r);
}
// (0x185FD8: the job is live: not filtered out of this world (LO +0x50) and its mode +0xF0 not 3)
bool FJobLive3(const JOB3* p) { return p && !(p->plo && p->plo->fMission) && p->nMode != 3; }

void ActivateJob3(JOB3* p)
{
    SetJobCur3(p);
    if (!FJobLive3(p)) return;
    // orig3 0x186338: a chooser's game just started (its request's flag 0x80, SW +0x4348): every task of the job gets
    // the activation count 1 (a challenge / two-player game: the job's intro talks, asked with the script condition
    // 0x760 "first activation", are skipped as the reference's Air Time shows) or 0 (a job replay: played as new), and
    // the job's count the same (0x1862D0)
    if (int n = 0; FChallengeTakeStartFlag3(&n))
    {
        for (auto& upt : g_tasks3.atask)
            if (upt->pjob == p)
            {
                upt->cActivated = n;
                SaveTask3(upt.get());
            }
        p->f7c = n;
        if (p->ptaskFirst) SaveTask3(p->ptaskFirst);
    }
    // the job's activations +0x7C counted (the scripts' EOPID 1373) and saved (0x187D30)
    ++p->f7c;
    SaveJobVars3(p);
    Broadcast3(0x25, p->plo);
    // orig3: 0x186338's self->Message(0x16): the job's splice handler (e.g. v_ext's follow job 2230: its event-22
    // procedure acquires the guard proxy 139555 that SCPT 2233's 0x62 commands; without it the guard was null and the
    // script's 0x62 wait ended at once). TODO(sly3): the job's objects / SMs (0x185A70 / 0x185DB0 in state 4)
    if (p->plo && g_taskhost3.pfnMessageLo) g_taskhost3.pfnMessageLo(p->plo, 0x16);
    WriteCheckpointForce3(p->ptaskTarget);
}
// orig3: 0x186610 DeactivateJob: the broadcast 0x26, the message 0x17
void DeactivateJob3(JOB3* p)
{
    // (0x18AA48(0), the checkpoint task cleared when it is this job's: below as before)
    // in the hubs (worlds 3, 8, 15, 23, 31, 32: 0x25E150) the death's restart point (GAME +0x4428) is the default again
    switch (g_nFilterCur3)
    {
    case 3: case 8: case 15: case 23: case 31: case 32:
        g_transition.oidPointCur = sly3::POINT_DEFAULT;
        g_transition.oidKeyCur = -1;
        break;
    default: break;
    }
    // the live job (0x185FD8): the broadcast 0x26 and self->Message(0x17): the job's splice handler (e.g. v_ext's turf
    // war 2139's event 23 (s1622): its wave state cleared (s6082: the wave guards let go, the list emptied, the "running"
    // flag off), so an in-place retry starts the waves again; natively the message was not sent and the retry's
    // waves never came). TODO(sly3): the job's objects / SMs in state 5 (0x185A70 / 0x185DB0)
    if (FJobLive3(p))
    {
        Broadcast3(0x26, p->plo);
        static const bool s_fNoMsg = std::getenv("SLY3_NOJOBMSG17") != nullptr;   // (debug: not sent, as before)
        if (p->plo && g_taskhost3.pfnMessageLo && !s_fNoMsg) g_taskhost3.pfnMessageLo(p->plo, 0x17);
    }
    SetJobCur3(nullptr);
}
// orig3: 0x186248 JobSwitch
void JobSwitch3(JOB3* p)
{
    if (FIsJobCurrent(p)) return;
    if (g_tasks3.pjobCur) DeactivateJob3(g_tasks3.pjobCur);
    ActivateJob3(p);
}
// orig3: 0x186DA0 JobBegin: the broadcast 0x1F, player 1's character (0x1F4AD0(SW, 0), a PLAYER: Sly 3 cid 0x33) drops
// the booty it carries (0x155ED8(actor, 5): +0x127C's save record kind 2, the booty's state 5: booty.cpp
// DropActorBooty), JobSwitch
void JobBegin3(JOB3* p)
{
    if (FIsJobCurrent(p)) return;
    Broadcast3(0x1F, p->plo);
    if (LO* pl = g_psw ? PloPoCurrent(g_psw) : nullptr; pl && FIsLoDerivedFrom(pl, S3CID(0x34)))
        if (ACTOR* pa = PactorFromLo(pl)) DropActorBooty(pa);
    JobSwitch3(p);
}

void ChangeTaskState3(TASK3* p, int n);
}  // namespace

// orig3: 0x21F5D0(id, 1) -> 0x21F510: power-up id (Sly 3's) acquired ("powerUps mppukfAcquired <id>", GAME +0xC = id,
// the broadcast 0x4C (Sly 2's 0x3B here)), then 0x1C0130: the players (class 0x33) told (vt slot 118: shop.cpp
// NotifyPlayersPowerups)
void GrantPowerup3(int id)
{
    if (id < 0) return;
    CRef r;
    r.SetBool(true);
    FSetProgress({"powerUps", "mppukfAcquired", std::to_string(id)}, r);
    g_taskmgr.nItemC = id;
    if (g_psw)
    {
        BroadcastTaskEvent(g_psw, 0x3B, nullptr);
        NotifyPlayersPowerups(g_psw);
    }
    if (s_fPrint) std::printf("task3: power-up %d granted\n", id);
}

namespace
{
// orig3 0x185088's Sly 3 part (savedata.cpp UpdateGameTimers): the current episode's "dt" ("episode" <0x150600's name>
// "dt", SW +0x4278[0x25E188()]) when not in the two-player games (D_0036DBE0 == 2) nor in world 0 (0x25E150); the
// current job's +0xA8 ("time_played", EOPID 1387, saved by 0x187D30) while the pads were used in the last 10 s (the
// smaller of the two JOYs' +0x1064 in state 3). Under the same pad test the checkpoint task (SW +0x404C) counts its
// +0x68 (MISSION EOPID 1360) and, past the start of its range +0xB8 (EOPID 1403; the task's init 0x187E90: 240..360 s),
// raises the suck value by dt / the range's width (0x171D98): e.g. Ep3's dogfight 1807 (900..1800 s). +0x68 has no
// writer but its option: it starts at 0 with the task's object at a world load and keeps counting across the in-place
// retries (transition.cpp ResetSwInPlace3). SLY3_NOCHKSUCK=1: not counted.
// (MISSION EOPID 1360, +0x68, settable: the checkpoint task's suck timer kept on the native task)
struct INITTASKTIMER3
{
    INITTASKTIMER3()
    {
        RegisterObjectSetter3(1360, [](LO* plo, const CRef& r) {
            if (TASK3* pt = plo ? PtaskFind3(plo->oid) : nullptr)
                pt->g68 = r.m_tagk == TAGK_F32 ? r.m_g : r.m_tagk == TAGK_S32 ? std::bit_cast<float>(r.m_n) : pt->g68;
        });
        RegisterObjectGetter3(1360, [](LO* plo) {
            CRef r;
            const TASK3* pt = plo ? PtaskFind3(plo->oid) : nullptr;
            r.SetS32(pt ? std::bit_cast<int32_t>(pt->g68) : 0);
            return r;
        });
    }
} s_inittasktimer3;
}  // namespace
bool UpdateGameTimers3(float dt)
{
    if (!FScripts3Active()) return false;
    const int iep = IepisodeCur();
    if (g_psw && g_psw->nScreenMode3 != 2 && g_transition.iwrecCur > 0 && iep >= 0 && iep < sly3::EP_Max)
    {
        const CRef re = RefGetProgress({"episode", sly3::SzEpisode(iep), "dt"});
        if (re.m_tagk == TAGK_F32)
        {
            CRef w;
            w.SetF32(re.m_g + dt);
            FSetProgress({"episode", sly3::SzEpisode(iep), "dt"}, w);
        }
    }
    if (static_cast<float>(g_joyps2.dtIdle) < 10.0f)
    {
        if (JOB3* pj = g_tasks3.pjobCur) pj->gA8 += dt;
        static const bool s_fNoChkSuck = std::getenv("SLY3_NOCHKSUCK") != nullptr;
        if (TASK3* pt = g_tasks3.ptaskCur; pt && !s_fNoChkSuck)
        {
            pt->g68 += dt;
            if (pt->lmSuck[0] < pt->g68) SetSuck3(GSuck3() + dt / (pt->lmSuck[1] - pt->lmSuck[0]));
        }
    }
    return true;
}
namespace
{

// orig3: 0x187270 (the job's rewards / close: jobend3's pfnRewards): the job's first task back to 0 when its +0x40 is 2,
// else its last task closed (3) unless the job keeps them (+0x6C); its power-up +0xF8 granted (0x21F5D0); the job
// deactivated (0x186298); every character's outfit off (0x1734E0); the 3-D answer forgotten (D_0036DBA4 = -1); the
// checkpoint-force keys (SW +0x407C / +0x4080) from the target (+0x5C) of the last job that follows its last task
// (the last task's successors' jobs, +0x90 / +0x6C), 0 / 0 without one; then the autosave unless kept (+0x6C)
void JobRewards3(JOB3* p)
{
    if (p->n40 == 2) { if (p->ptaskFirst) ChangeTaskState3(p->ptaskFirst, 0); }
    else if (!p->f6c && p->ptaskLast) ChangeTaskState3(p->ptaskLast, 3);
    if (p->idReward != -1) GrantPowerup3(p->idReward);
    if (FIsJobCurrent(p)) DeactivateJob3(p);
    TakeOffOutfits3();
    g_n3dChoice3 = -1;
    const TASK3* ptChosen = nullptr;
    if (p->ptaskLast)
        for (const TASK3* px : p->ptaskLast->anext)
            if (px->pjob && px->pjob->ptaskTarget) ptChosen = px->pjob->ptaskTarget;
    WriteCheckpointForce3(ptChosen);
    if (!p->f6c && g_taskhost3.pfnAutosave) g_taskhost3.pfnAutosave();   // 0x1874B4: the autosave 0x1CFE08 (the world flow code)
}

}  // namespace
// orig3: 0x1878E0's start (the job's end leaves state 0): +0xB4 = the first successor of the last task (+0x58's
// +0x90 list) with an exit (+0xC8), unless one of its other prerequisites (+0x84) is not done (0x188A38)
TASK3* PtaskExitOfJob3(const JOB3* p)
{
    if (!p || !p->ptaskLast) return nullptr;
    for (TASK3* px : p->ptaskLast->anext)
    {
        if (!px->ploExit) continue;
        for (const TASK3* pr : px->aprereq)
            if (pr != p->ptaskLast && !FTaskDone3(pr)) return nullptr;
        return px;
    }
    return nullptr;
}

namespace
{
// orig3: 0x1874E8 JobCompleteClose (jobend3's pfnCompleteClose): no transition pending: the job's exit (+0xC0, its LO
// word +0x3C | 0x200 first: TODO(sly3) the bit) fired (e.g. the prologue's job 1797 -> exit 4236 -> movie 334 -> the
// episode chooser). (Its next task +0xB4: TODO(sly3))
void JobCompleteClose3(JOB3* p)
{
    if (std::getenv("SLY2N_EXITPRINT"))
        std::printf("task3: job %d complete: exit %d, transition pending %d\n", p->oid, p->ploExit ? p->ploExit->oid : -1,
                    int(g_transition.fPending));
    // orig3 0x1874E8: a game of the chooser's lists running (0x2852B0): its end 0x283F70 instead (challenge3.h)
    if (FChallengeRunning3())
    {
        EndChallenge3(g_psw);
        return;
    }
    // orig3 0x1874E8: the job's exit task (+0xB4, chosen by 0x1878E0 when the job's end begins: the first successor of
    // its last task that has an exit (+0xC8) and whose other prerequisites are done; e.g. the gauntlet's last task 2327
    // -> chalk talk 2 1826, exit 2226: movie 306) is requested active (in the world, its exit armed), else the job's
    // own exit (+0xC0) fires
    if (TASK3* ptx = PtaskExitOfJob3(p))
    {
        QueueTaskRequest3(0, ptx, 4, ptx->nMode, p->plo);
        return;
    }
    if (p->ploExit && !g_transition.fPending) TriggerExit(p->ploExit);
}

// orig3: 0x186FE8 (jobend3's pfnRestart, after Job Failed): the job again from its checkpoint task (else its first
// task): RequestTaskStartByOid 0x189F38, the world reloaded. The task's job is the current one (not "changed"), so
// 0x189F38 goes through the wipe 0x36B (the reference's canal chase: 0x289070(record, 0x1A8, flags 4, 0x36B))
void JobRestart3(JOB3* p)
{
    ChallengeRestart3();   // (a challenge's replay: its values reset at the world's start, 0x283A50)
    TASK3* pt = g_tasks3.ptaskCur && g_tasks3.ptaskCur->pjob == p ? g_tasks3.ptaskCur : p->ptaskFirst;
    // (s3-player: 0x189F38 loads the task's own world record (+0xAC, option 1401: 0x25E070), not the current one: a
    // job asked for in its hub whose tasks live elsewhere (Ep5's squid / dive / battle in p_at_sea 32, Ep6's gauntlet
    // in m_vault 37) is taken there, as the reference's --warp 31:4074 (p_ext, then p_at_sea). SLY3_RESTARTCURWORLD=1:
    // the current world as before)
    static const bool s_fCur = std::getenv("SLY3_RESTARTCURWORLD") != nullptr;
    const int iwrec = pt && pt->iworld >= 0 && !s_fCur ? pt->iworld : g_transition.iwrecCur;
    // (0x186FE8 -> 0x189F38(task, 0): no flag 2 for the same job in the same world: reset in place, TRANSF_INPLACE3)
    // (on by default as the original; SLY3_INPLACERETRY=0: the reload as before. The turf war's waves come back since
    // the job's deactivation sends its message 0x17 and the played Carmelita gives her pad back on the reset)
    static const bool s_fRetryInPlace = [] { const char* sz = std::getenv("SLY3_INPLACERETRY"); return !sz || sz[0] != '0'; }();
    if (pt) RequestTaskStart(g_psw, iwrec, pt->oid, pt->pjob && FIsJobCurrent(pt->pjob) ? 0x36B : -1,
                             s_fRetryInPlace && FTaskStartInPlace3(pt->oid) ? TRANSF_INPLACE3 : 0);
}

// orig3: 0x1871C0 the job complete (+0xB8 clear): the broadcast 0x24, then the screen half (jobend3.h: the stamp, then
// the rewards and the close through the hooks above; at once without a character)
void JobComplete3(JOB3* p)
{
    std::printf("job %d: complete\n", p->oid);  // (tools/progression3.py)
    Broadcast3(0x24, p->plo);
    JobEndComplete3(p);
}

struct INITJOBEND3
{
    INITJOBEND3()
    {
        g_jobendhooks3.pfnRewards = JobRewards3;
        g_jobendhooks3.pfnCompleteClose = JobCompleteClose3;
        g_jobendhooks3.pfnRestart = JobRestart3;
    }
} s_initjobend3;

// orig3: 0x186810 JobTaskReached: a task of the job done: its first begins the job, its last completes it; a
// checkpoint task becomes the checkpoint (SetTaskChk 0x18AAE0)
void JobTaskReached3(JOB3* pjob, TASK3* ptask)
{
    if (ptask == pjob->ptaskFirst) JobBegin3(pjob);
    // (a chooser's game running: its end task (challenge3.h: the node's +0x60, else the job's last) done ends it
    // (0x2845B0(.., 2)); the checkpoints only outside a game or in a job replay (the node's mode 1))
    if (FChallengeRunning3())
    {
        if (FChallengeEndTask3(ptask, 2)) JobComplete3(pjob);
    }
    else if (ptask == pjob->ptaskLast) JobComplete3(pjob);
    if (ptask->idChk != -1 && FChallengeCheckpoints3()) SetTaskCur3(ptask);
}

void SetTaskState3(TASK3* p, int n);
void SetTaskStateTree3(TASK3* p, int n);
void ActivateTaskNow3(TASK3* p);

// orig3: 0x188928: the current task left: SW +0x4048 cleared, the broadcast 0x28, the state-5 objects, message 0x17
void DeactivateTaskNow3(TASK3* p)
{
    Log("deactivate", p, 5);
    SetTaskActive3(nullptr);
    // (orig3 0x2845B0(.., 5): a chooser's game that ends when this task is left)
    if (FChallengeEndTask3(p, 5))
    {
        if (p->pjob) JobComplete3(p->pjob);
        return;
    }
    if (FTaskLive(p)) Broadcast3(0x28, p->plo);
    if (FTaskLive(p) && g_taskhost3.pfnApplyObjects) g_taskhost3.pfnApplyObjects(p, 5);
    // (s3-ui) the task's hint (+0x4C, EOPID 1392, while +0x50 / 1393) taken off the hint widget 0x46F770 (0x21E930)
    if (FTaskLive(p))
        if (const int id = NOpt(p->plo, 1392, -1); id != -1 && NOpt(p->plo, 1393, 0) && g_scpthooks3.pfnClearHint) g_scpthooks3.pfnClearHint(id);
    if (FTaskLive(p)) Message3(p, 0x17);
}
// orig3: 0x188620
void DeactivateTask3(TASK3* p)
{
    if (FIsTaskCurrent(p)) DeactivateTaskNow3(p);
}

// orig3: 0x18A3E8 SetTaskState
void SetTaskState3(TASK3* p, int n)
{
    if (p->nState == n) return;
    Log("state", p, n);
    // (flow milestone, tools/smoke3.sh: the boot world's attract, m_ext task 4253 (its state 1 starts SCPT 4262, the
    // intro cinematic; 3 when it ends or START skips it, then the title script 4268))
    if (p->oid == 4253 && FTitleWorld() && (n == 1 || n == 3))
        std::printf("flow: the attract (task 4253) %s\n", n == 1 ? "started" : "over");
    // live: the broadcast 0x2A and message 0x19
    if (FTaskLive(p))
    {
        Broadcast3(0x2A, p->plo);
        Message3(p, 0x19);
    }
    if (p->nState == 1)
        std::erase(g_tasks3.aptaskAvailable, p);
    if (FTaskLive(p) && g_taskhost3.pfnApplyObjects) g_taskhost3.pfnApplyObjects(p, n);  // 0x185A70 / 0x185DB0
    if (n == 1) g_tasks3.aptaskAvailable.push_back(p);
    else if (n == 0 && p->nMode == 4)
    {
        p->cActivated = 0;
        p->cDone = 0;
        if (p->pjob && p->pjob->ptaskFirst == p) p->pjob->f7c = 0;
    }
    else if (n == 2 && (p->nMode == 0 || p->nMode == 3)) ++p->cDone;
    p->nState = n;
    p->tState = TNow();
    // Task_SaveState 0x188DE0 (the progress); live: the broadcast 0x29, message 0x18 (vt slot 3; then slot 4
    // 0x13BE38 with the task: the listeners, TODO(sly3))
    SaveTask3(p);
    if (FTaskLive(p))
    {
        Broadcast3(0x29, p->plo);
        Message3(p, 0x18);
    }
    if (p->nMode != 0 && p->nMode != 4) return;
    if (p->nState == 1)
    {
        if (p->fAutoActivate) QueueTaskRequest3(1, p, 4, 0, nullptr);  // 0x1890B0
    }
    else if (p->nState == 0 || p->nState == 3) DeactivateTask3(p);
}

// orig3: 0x18A778: a successor's state from its predecessor's (n)
void StateFromParent3(TASK3* p, int n)
{
    if (p->nTarget != -1) return;
    int nNew = p->nState;
    if (n >= 0 && n < 2) nNew = 0;
    else if (n >= 2 && n < 4)
    {
        bool fAll2 = true, fAll3 = true;
        for (const TASK3* px : p->aprereq)
        {
            if (px->nState < 2) { fAll2 = fAll3 = false; break; }
            if (px->nState < 3 || px->pjob != p->pjob || !px->pjob) fAll3 = false;
        }
        if (!fAll2) nNew = 0;
        else if (n == 3 && fAll3) nNew = 3;
        else if (p->nState == 0) nNew = 1;
        else if (p->nState == 3) nNew = n;
    }
    SetTaskStateTree3(p, nNew);
}

// orig3: 0x18A670: the state, then each successor's from it
void SetTaskStateTree3(TASK3* p, int n)
{
    if (p->nState == n) return;
    SetTaskState3(p, n);
    for (TASK3* px : p->anext)
    {
        CMODE3 save(px, p->nMode, p->ploContext);
        StateFromParent3(px, p->nState);
    }
}

// orig3: 0x1899F0 CollectTasks: the prerequisites that must reach a state for p to reach n, then p (+0xF8 = n)
void CollectTasks3(TASK3* p, int n, std::vector<TASK3*>& a)
{
    for (TASK3* px : p->aprereq)
    {
        int nChild = -1;
        if (n == 3) nChild = 3;
        else if (n > 0 && n < 3)
        {
            if (!px->pjob) nChild = 3;
            else if (px->pjob == p->pjob) nChild = 2;
            else nChild = px->pjob->f6c ? 2 : 3;
        }
        if (px->nTarget == -1 && px->nState < nChild) CollectTasks3(px, nChild, a);
    }
    a.push_back(p);
    p->nTarget = n;
}

// orig3: 0x189B08: the state change n with the prerequisites it implies (queued while another runs)
void ChangeTaskState3(TASK3* p, int n)
{
    const int nOld = p->nState;
    if (n == nOld) return;
    if (g_tasks3.fBusy)
    {
        QueueTaskRequest3(1, p, n, p->nMode, p->ploContext);
        return;
    }
    g_tasks3.fBusy = true;
    std::vector<TASK3*> a;
    CollectTasks3(p, n, a);
    for (TASK3* px : a)
    {
        CMODE3 save(px, p->nMode, p->ploContext);
        SetTaskStateTree3(px, px->nTarget);
    }
    for (TASK3* px : a) px->nTarget = -1;
    g_tasks3.fBusy = false;
    // a task done: of a job, 0x186810 JobTaskReached; with no job and no prerequisites, the autosave 0x1CFE08
    if (FTaskLive(p) && p->nState != nOld && p->nState == 2)
    {
        if (p->pjob) JobTaskReached3(p->pjob, p);
        else if (p->aprereq.empty() && g_taskhost3.pfnAutosave) g_taskhost3.pfnAutosave();
    }
}

// orig3: 0x188868 TaskRefused (the broadcast 0x2B, message 0x15 to the task and its job)
void TaskRefused3(TASK3* p, int n)
{
    Log("refused", p, n);
    Broadcast3(0x2B, p->plo);
    Message3(p, 0x15);
}

// orig3: 0x188658: the task becomes the active one
void ActivateTaskNow3(TASK3* p)
{
    Log("activate", p, 4);
    SetTaskActive3(p);
    // (0x2845B0(0x4BC230, task, 4): a chooser's game that ends when this task becomes active, challenge3.h)
    if (FChallengeEndTask3(p, 4))
    {
        if (p->pjob) JobComplete3(p->pjob);
        return;
    }
    if (p->idChk != -1 && FChallengeCheckpoints3()) SetTaskCur3(p);  // (when 0x4BC230 +0x14 is null or its +0x50 is 1)
    if (p->pjob && !FIsJobCurrent(p->pjob)) JobBegin3(p->pjob);
    if (!FTaskLive(p)) return;
    ++p->cActivated;
    SaveTask3(p);  // orig3: 0x1886F4 (Task_SaveState 0x188DE0: the activation count)
    Broadcast3(0x27, p->plo);
    if (g_taskhost3.pfnApplyObjects) g_taskhost3.pfnApplyObjects(p, 4);
    // (s3-ui) orig3 0x1887xx: the task's hint (+0x4C, EOPID 1392) on the hint widget 0x46F770 until the task is left
    // (0x21E870(widget, +0x4C, -1.0f)) while +0x50 (1393) is set
    if (const int id = NOpt(p->plo, 1392, -1); id != -1 && NOpt(p->plo, 1393, 0) && g_scpthooks3.pfnShowHint) g_scpthooks3.pfnShowHint(id, -1.0f);
    // orig3: 0x1887A8: message 0x16 (vt slot 3) unconditionally: the task's splice handler (v_ext 1825's)
    Message3(p, 0x16);
    if (p->pscpt && g_taskhost3.pfnStartScpt) g_taskhost3.pfnStartScpt(p->pscpt);  // 0x226010
    if (p->fDoneAtOnce) QueueTaskRequest3(0, p, 2, 0, nullptr);                    // 0x189078(p, 2, 0)
    // +0xC8: the task's exit (EOPID 1406; e.g. v_ext's t1_chalktalk1 1825 -> exit 2135: movie 305, then v_ext again):
    // fired unless a transition is pending (0x2852B0(SW)), its LO word +0x3C | 0x200 first (TODO(sly3): what the bit
    // gates), TriggerExit 0x27FCC8 (frontend.cpp: it fires only an armed exit, state 3) (the world flow code)
    if (std::getenv("SLY2N_EXITPRINT"))
        std::printf("task3: %d activated: exit %d, transition pending %d\n", p->oid, p->ploExit ? p->ploExit->oid : -1,
                    int(g_transition.fPending));
    // (orig3 0x1887xx: not while a chooser's game runs, 0x2852B0 on 0x4BC230: a challenge stays in its job's world)
    if (p->ploExit && !g_transition.fPending && !FChallengeRunning3())
    {
        if (std::getenv("SLY2N_EXITPRINT"))
            std::printf("task3: %d's exit %d triggered (state %d)\n", p->oid, p->ploExit->oid, p->ploExit->nState);
        TriggerExit(p->ploExit);
    }
}

// orig3: 0x188540: the active task left for this one
void ActivateTask3(TASK3* p)
{
    if (FIsTaskCurrent(p)) return;
    if (TASK3* pcur = g_tasks3.ptaskActive)
    {
        CMODE3 save(pcur, p->nMode, p->ploContext);
        DeactivateTask3(pcur);
    }
    ActivateTaskNow3(p);
}

// orig3: 0x189300 RequestTaskState (-1 / 4 activate, 5 deactivate, 0..3 a state by the rules)
void RequestTaskState3(TASK3* p, int n, int nMode, void* ploContext)
{
    CMODE3 save(p, nMode, ploContext);
    if (n == -1) n = 4;
    const int nCur = p->nState;
    if (nCur == -1) return;
    if (n == 3 && p->pjob) n = 2;
    if (n == 4)
    {
        if (nCur == 0)
        {
            if (!FTaskPrereqsDone(p)) { TaskRefused3(p, 4); return; }
            ChangeTaskState3(p, 1);
        }
        else if (nCur == 2 || nCur == 3) return;
        ActivateTask3(p);
        return;
    }
    if (n == 5) { DeactivateTask3(p); return; }
    if (n < 0 || n > 5) return;
    bool fOk;
    if (nCur == 1) fOk = n == 2 || n == 3;
    else if (nCur == 0) fOk = n == 1 && FTaskPrereqsDone(p);
    else if (nCur == 3) return;
    else fOk = n - nCur == 1;
    if (fOk) ChangeTaskState3(p, n);
    else TaskRefused3(p, n);
}

// orig3: 0x189500 ForceTaskState (no checks)
void ForceTaskState3(TASK3* p, int n, int nMode, void* ploContext)
{
    CMODE3 save(p, nMode, ploContext);
    if (n == -1) n = 4;
    if (p->nState == -1) return;
    if (n == 4)
    {
        if (!p->pjob && FTaskPrereqsDone(p)) ChangeTaskState3(p, 1);
        ActivateTask3(p);
    }
    else if (n == 5) DeactivateTask3(p);
    else if (n >= 0 && n < 4) ChangeTaskState3(p, n);
}

// orig3: 0x18A900 VisitTask: prerequisites first
void VisitTask3(TASK3* p, std::vector<TASK3*>& a, std::map<TASK3*, bool>& mpf)
{
    if (mpf[p]) return;
    mpf[p] = true;
    for (TASK3* px : p->aprereq) VisitTask3(px, a, mpf);
    a.push_back(p);
}
}  // namespace

// orig3: 0x189180: run the list (each request, the ones it adds after it, before the ones waiting)
void RunTaskQueue3()
{
    if (g_tasks3.fRunningQueue) return;
    g_tasks3.fRunningQueue = true;
    while (!g_tasks3.areq.empty())
    {
        const TASKS3::REQ q = g_tasks3.areq.front();
        g_tasks3.areq.erase(g_tasks3.areq.begin());
        g_tasks3.ireqNext = 0;
        if (q.kind == 0) RequestTaskState3(q.ptask, q.n, q.nMode, q.ploContext);
        else ForceTaskState3(q.ptask, q.n, q.nMode, q.ploContext);
    }
    g_tasks3.fRunningQueue = false;
}

// orig3: 0x189240
void QueueTaskRequest3(int kind, TASK3* ptask, int n, int nMode, void* ploContext)
{
    if (!ptask) return;
    TASKS3::REQ r{kind, ptask, n, nMode, ploContext};
    if (g_tasks3.fRunningQueue)
    {
        // InsertDlEntryBefore(list, entry, cursor): after the request running, before the ones waiting
        g_tasks3.areq.insert(g_tasks3.areq.begin() + std::ptrdiff_t(g_tasks3.ireqNext), r);
        ++g_tasks3.ireqNext;
        return;
    }
    g_tasks3.areq.push_back(r);
    // dispatch mode 1: the list run when this is its only entry; mode 0 (the world's load / start): it waits
    if (g_tasks3.nDispatch == 1 && g_tasks3.areq.size() == 1) RunTaskQueue3();
}

// ---- the splice methods' bodies (scptgame3.cpp registers them by their Sly 3 thunks)

// orig3: 0x189078 (thunk 0x10E090, EOPID 1409) / 0x1890B0 (0x10E138, 1410): a request queued (0x189240: the record
// takes the task's current mode +0xFC and the context)
void TaskRequestMethod3(TASK3* p, int kind, int n, void* ploContext)
{
    if (p) QueueTaskRequest3(kind, p, n, p->nMode, ploContext);
}

// orig3: 0x189710 / 0x1897C8 / 0x189880 / 0x189938 (thunks 0x10E460.., EOPIDs 1418..1421): the state n forced in
// mode 4 (no context), then the current job from the progress (0x189640)
void TaskForceStateMethod3(TASK3* p, int n)
{
    if (!p) return;
    {
        CMODE3 save(p, 4, nullptr);
        QueueTaskRequest3(1, p, n, p->nMode, nullptr);
    }
    JobFromProgress3();
}

// orig3: 0x188540 (thunk 0x10E640, EOPID 1422)
void TaskActivateMethod3(TASK3* p)
{
    if (p) ActivateTask3(p);
}

// orig3: 0x189640: the job whose first task is done and whose last is not becomes the current one (the last such in
// the world's list), the old one switched out (0x186298) / the new one in (0x186248)
void JobFromProgress3()
{
    JOB3* pfound = nullptr;
    for (auto& pj : g_tasks3.ajob)
        if (pj->ptaskFirst && FTaskDone3(pj->ptaskFirst) && !(pj->ptaskLast && FTaskDone3(pj->ptaskLast)))
            pfound = pj.get();
    if (pfound == g_tasks3.pjobCur) return;
    if (g_tasks3.pjobCur) DeactivateJob3(g_tasks3.pjobCur);
    if (pfound) JobSwitch3(pfound);
}

// orig3: 0x187CD0 (EOPID 1374): the job's last task (+0x58) done
bool FJobDone3(const JOB3* p) { return p && p->ptaskLast && FTaskDone3(p->ptaskLast); }

// a progress path's value (the save's, 0x2BC010 on 0x468D30), for the world load's option-set choice (0x1500F0)
int NProgressPath3(const std::vector<uint16_t>& akey)
{
    std::vector<int16_t> a(akey.begin(), akey.end());
    return NProgress3(a);
}

TASK3* PtaskFind3(OID oid)
{
    const auto it = s_mpoidtask.find(oid);
    return it == s_mpoidtask.end() ? nullptr : it->second;
}
JOB3* PjobFind3(OID oid)
{
    const auto it = s_mpoidjob.find(oid);
    return it == s_mpoidjob.end() ? nullptr : it->second;
}

void InitTasks3(SW* psw)
{
    g_tasks3 = TASKS3{};
    s_mpoidtask.clear();
    s_mpoidjob.clear();
    s_fPrint = std::getenv("SLY3_TASKPRINT") != nullptr;
    auto ploFind = [psw](OID oid) -> LO* { return oid < 0 ? nullptr : PloFindSwObjectByOid(psw, oid); };
    for (LO* plo : psw->mpcidaplo[sly3::CID_MISSION])
    {
        auto pj = std::make_unique<JOB3>();
        pj->plo = plo;
        pj->oid = plo->oid;
        pj->f6c = NOpt(plo, 1361, 0);
        pj->f70 = NOpt(plo, 1362, 0);
        {
            auto akeyJ = [plo](int eopid) {
                const OPT* po = PoptFind(plo, eopid);
                return po && !po->aval.empty() ? po->aval[0].an : std::vector<int16_t>{};
            };
            pj->akeyCount = akeyJ(1389);
            pj->akeyDoneBool = akeyJ(1390);
            pj->akeyReal = akeyJ(1387);
            pj->akeySuck = akeyJ(1388);
            if (s_fPrint)
                std::printf("task3: job %d keys: 1389 %s, 1390 %s, 1387 %s, 1388 %s\n", plo->oid, StrProgressKey(pj->akeyCount).c_str(),
                            StrProgressKey(pj->akeyDoneBool).c_str(), StrProgressKey(pj->akeyReal).c_str(), StrProgressKey(akeyJ(1388)).c_str());
            // (its time played back from the save: the job's save writes it at every task's save, so a job made again
            // at a world load (a restart) kept 0 and erased it)
            if (!pj->akeyReal.empty())
                if (const CRef r = RefGetProgressKey(pj->akeyReal); r.m_tagk == TAGK_F32) pj->gA8 = r.m_g;
        }
        s_mpoidjob[plo->oid] = pj.get();
        g_tasks3.ajob.push_back(std::move(pj));
    }
    for (LO* plo : psw->mpcidaplo[sly3::CID_TASK])
    {
        auto pt = std::make_unique<TASK3>();
        pt->plo = plo;
        pt->oid = plo->oid;
        // +0x40: a task filtered out of this world (made anyway, brx.cpp's fMission) does not react (FTaskLive): its
        // object lists are not applied here. The reference (c_tilt_hall at 30:3721): every task of another world has
        // +0x40 = 1 (m4_rccar's 3680 among them: its list no longer removes the RC car 38546 at the heist's load)
        pt->f40 = plo->fMission ? 1 : 0;
        s_mpoidtask[plo->oid] = pt.get();
        g_tasks3.atask.push_back(std::move(pt));
    }
    for (auto& pt : g_tasks3.atask)
    {
        const LO* plo = pt->plo;
        const LOLIST* plist = static_cast<const LOLIST*>(plo);
        for (int32_t oid : plist->an90)
            if (TASK3* px = PtaskFind3(oid)) pt->aprereq.push_back(px);
        for (int32_t oid : plist->an9C)
            if (TASK3* px = PtaskFind3(oid)) pt->anext.push_back(px);
        pt->fAutoActivate = NOpt(plo, 1399, 0);
        pt->pjob = PjobFind3(NOpt(plo, 1391, -1));
        pt->idChk = NOpt(plo, 1400, -1);
        pt->iworld = NOpt(plo, 1401, -1);
        if (const char* sz = std::getenv("SLY3_TASKOPTPRINT"); sz && std::atoi(sz) == plo->oid)   // (debug: a task's options)
            for (const OPT& o : plo->aopt)
                std::printf("task3: %d option %d: %zu values, n %d\n", plo->oid, o.eopid, o.aval.size(), o.aval.empty() ? 0 : o.aval[0].n);
        if (const OPT* po = PoptFind(plo, 1402))
            for (std::size_t i = 0; i < 2 && i < po->aval.size(); ++i) pt->aoidPlayer[i] = po->aval[i].n;
        pt->fDoneAtOnce = NOpt(plo, 1405, 0);
        // (the checkpoint task's suck timer, 0x185088: +0x68 (MISSION EOPID 1360, settable) and the range +0xB8 (1403, an LM))
        {
            const int n = NOpt(plo, 1360, 0);   // (a field of kind 0: the word as written; 0x185088 reads it as a float)
            pt->g68 = std::bit_cast<float>(n);
        }
        if (const OPT* po = PoptFind(plo, 1403); po && !po->aval.empty())
        {
            pt->fSuckRange = true;
            pt->lmSuck[0] = po->aval[0].ag[0];
            pt->lmSuck[1] = po->aval[0].ag[1];
        }
        if (s_fPrint && (pt->fSuckRange || PoptFind(plo, 1360)))
            std::printf("task3: %d suck timer %.2f range %d %.2f..%.2f\n", plo->oid, pt->g68, int(pt->fSuckRange), pt->lmSuck[0], pt->lmSuck[1]);
        // (an instance's alias: v_ext 2086 -> 121540, the proxy whose instance is a job marker 35785: the instance, as
        // the reference's 2086 +0x70 = the marker, not the proxy)
        if (const OID oidShown = NOpt(plo, 1407, -1); oidShown >= 0)
        {
            pt->ploShown = ploFind(oidShown);
            if (!pt->ploShown || FCidDerivedFrom(pt->ploShown->Cid(), sly3::CID_PROXY))
                for (LO* px : AploOfOid(psw, oidShown))
                    if (px != pt->ploShown && px->oidInstance == oidShown && !FCidDerivedFrom(px->Cid(), sly3::CID_PROXY)) { pt->ploShown = px; break; }
            if (s_fPrint) std::printf("task3: %d shows %d (oid %d cid 0x%X)\n", plo->oid, oidShown, pt->ploShown ? pt->ploShown->oid : -1, pt->ploShown ? pt->ploShown->Cid() : 0);
        }
        pt->ploExit = ploFind(NOpt(plo, 1406, -1));   // (EOPID 1406 writes +0xC8: v_ext 1825 -> exit 2135; the world flow code)
        pt->pscpt = ploFind(NOpt(plo, 1408, -1));
        auto akey = [plo](int eopid) {
            const OPT* po = PoptFind(plo, eopid);
            return po ? po->aval[0].an : std::vector<int16_t>{};
        };
        pt->akeyActivated = akey(1423);
        pt->akeyDone = akey(1424);
        pt->akeyDoneBool = akey(1425);
        pt->akeyState = akey(1426);
        pt->akeyAbandoned = akey(1427);
        for (const OPT& o : plo->aopt)  // 1416 (0x10E260): {object, [states], owner, a, b}
            if (o.eopid == 1416 && o.aval.size() >= 5)
            {
                TASK3::OBJE e;
                e.oid = o.aval[0].n;
                for (const OPTVAL& v : o.aval[1].alist) e.grf |= 1 << v.n;
                if (o.aval[1].alist.empty()) e.grf |= 1 << o.aval[1].n;
                e.oidOwner = o.aval[2].n;
                e.a = o.aval[3].n;
                e.b = o.aval[4].n;
                pt->aobje.push_back(e);
            }
        for (const OPT& o : plo->aopt)  // 1417 (0x10E358): {state, object, SM, goal, instant, world, +0x18}
            if (o.eopid == 1417 && o.aval.size() >= 6)
            {
                TASK3::SME e;
                e.nState = o.aval[0].n;
                e.oid = o.aval[1].n;
                e.oidSm = o.aval[2].n;
                e.oidGoal = o.aval[3].n;
                e.fInstant = o.aval[4].n;
                e.iworld = o.aval[5].n;
                if (o.aval.size() > 6) e.x18 = o.aval[6].n;
                pt->asme.push_back(e);
            }
    }
    for (auto& pj : g_tasks3.ajob)
    {
        pj->ptaskFirst = PtaskFind3(NOpt(pj->plo, 1364, -1));
        pj->ptaskLast = PtaskFind3(NOpt(pj->plo, 1365, -1));
        pj->ptaskTarget = PtaskFind3(NOpt(pj->plo, 1366, -1));   // +0x5C
        pj->n40 = NOpt(pj->plo, 1367, 0);                        // +0x40
        pj->idReward = NOpt(pj->plo, 1385, -1);                  // +0xF8
        pj->ploExit = NOpt(pj->plo, 1381, -1) < 0 ? nullptr : PloFindSwObjectByOid(psw, NOpt(pj->plo, 1381, -1));
        pj->idPowerupLent = NOpt(pj->plo, 1385, -1);
        pj->ptaskPowerup = PtaskFind3(NOpt(pj->plo, 1386, -1));
        if (s_fPrint && pj->idPowerupLent != -1)
            std::printf("task3: job %d lends power-up %d (task %d)\n", pj->oid, pj->idPowerupLent,
                        pj->ptaskPowerup ? pj->ptaskPowerup->oid : -1);
    }
}

int NJobLentPowerup3(int id3)
{
    const JOB3* pj = g_tasks3.pjobCur;
    if (!pj && g_gametasks3.oidJob != -1) pj = PjobFind3(g_gametasks3.oidJob);   // 0x17E1B8(0x105, 0x36DB98)
    if (!pj || pj->idPowerupLent != id3 || id3 < 0) return -1;
    const TASK3* pt = pj->ptaskPowerup;
    if (!pt) return 0;
    int n = pt->nState;
    if (n == -1 && !pt->akeyState.empty()) n = NProgress3(pt->akeyState);   // (+0xE8: the saved state)
    return n >= 2 ? 1 : 0;
}

// orig3: 0x188CB0 RestoreTask: the saved state (+0xE8; unsaved 0); an abandoned job task (+0xF0) in progress is
// available again (its activations cleared, the job's first-task flag too) when its prerequisites are done; a state
// 0 becomes 1 for a task without prerequisites. Then SetTaskState (in the caller's mode: 1 at a world start, the
// SMs snap and nothing activates).
void RestoreTask3(TASK3* p)
{
    int n = NProgress3(p->akeyState);
    // (PC, mod packages: a custom task's state from the slot's side file, modsave.h; none kept: as a task without a key)
    if (p->akeyState.empty() && g_disc.FCustomTasks())
        if (int nMod = -1; FModTaskState(p->oid, &nMod) && nMod > 0 && nMod <= 3) n = nMod;
    const bool fAbandoned = NProgress3(p->akeyAbandoned) != 0;
    if (fAbandoned && p->pjob && n > 0 && n < 3)
    {
        p->cActivated = 0;
        if (p->pjob->ptaskFirst == p) p->pjob->f7c = 0;
        n = 1;
        for (const TASK3* px : p->aprereq)
            if (px->nState < 2) { n = 0; break; }
    }
    if (n == 0) n = p->aprereq.empty() ? 1 : 0;
    // (orig3 0x188CB0 reads only the state +0xE8 and the abandoned flag +0xF0: the counts +0x54 / +0x58 start at 0 in
    // every world load; the progress keeps them for the save only. Restored, v_ext's chase 2123 (activated once in
    // v_interpol when its exit fired) counted 2 at its world start activation and 2124 skipped the chase scene.)
    SetTaskState3(p, n);
}

// orig3: 0x18A900 (the world's tasks in order): from every task without prerequisites (+0x84 count 0), VisitTask
// 0x188B08 counts the visits (+0x104) and outputs a task once it was reached from all its prerequisites, its depth
// (+0x108) the longest chain and its rank (+0x10C) the number of job changes along it (a successor of another job);
// then the list is sorted (qsort 0x292540, 0x18A890) by rank, job oid, depth, oid. Natively a prerequisites-first walk
// in the world's order (audit 4 CORE-21). A task the walk never outputs (its prerequisites never all reached) is
// appended (the original leaves it out). SLY3_TASKORDER2=1: the old walk.
std::vector<TASK3*> AptaskOrdered3()
{
    std::vector<TASK3*> a;
    std::map<TASK3*, bool> mpf;
    static const bool s_fOld = std::getenv("SLY3_TASKORDER2") != nullptr;
    if (s_fOld)
    {
        for (auto& pt : g_tasks3.atask) VisitTask3(pt.get(), a, mpf);
        return a;
    }
    struct NODE { int visits = 0, depth = 0, rank = 0; };
    std::map<TASK3*, NODE> mpnode;
    std::function<void(TASK3*, int, int)> visit = [&](TASK3* p, int depth, int rank) {
        NODE& n = mpnode[p];
        ++n.visits;
        n.depth = std::max(depth, n.depth);
        n.rank = std::max(rank, n.rank);
        if (n.visits < static_cast<int>(p->aprereq.size()) || mpf[p]) return;
        mpf[p] = true;
        a.push_back(p);
        const int d = n.depth + 1, r = n.rank;
        for (TASK3* pc : p->anext) visit(pc, d, r + (p->pjob && pc->pjob != p->pjob ? 1 : 0));
    };
    for (auto& pt : g_tasks3.atask)
        if (pt->aprereq.empty()) visit(pt.get(), 0, 0);
    std::sort(a.begin(), a.end(), [&](TASK3* x, TASK3* y) {
        const NODE& nx = mpnode[x];
        const NODE& ny = mpnode[y];
        if (nx.rank != ny.rank) return nx.rank < ny.rank;
        const int jx = x->pjob ? x->pjob->oid : -1, jy = y->pjob ? y->pjob->oid : -1;
        if (jx != jy) return jx < jy;
        if (nx.depth != ny.depth) return nx.depth < ny.depth;
        return x->oid < y->oid;
    });
    std::vector<TASK3*> arest;
    std::map<TASK3*, bool> mpf2;
    for (auto& pt : g_tasks3.atask)
        if (!mpf[pt.get()]) VisitTask3(pt.get(), arest, mpf2);
    for (TASK3* p : arest)
        if (!mpf[p]) a.push_back(p);
    return a;
}

// orig3: 0x18A0D0 (the queued task at the world start): the checkpoint key, the broadcast 0x22, every task restored
// (mode 3), the task made available with what it implies (ChangeTaskState, mode 3) and saved. (The original then
// unloads the states (-1, mode 2) and reloads at the task's checkpoint (0x1856E0); here the start goes on with the
// task as the active one: the reference's --warp W:TASK lands with it available and the job current.)
void StartQueuedTask3(TASK3* px)
{
    SetTaskCur3(px);
    for (int i = 0; i < 2; ++i) g_gametasks3.aoidPlayer[i] = px->aoidPlayer[i];   // 0x1856E0 (the original: at its end)
    g_gametasks3.fPlayerNew = true;
    Broadcast3(0x22, px->pjob ? px->pjob->plo : nullptr);
    const std::vector<TASK3*> a = AptaskOrdered3();
    for (TASK3* p : a)
    {
        CMODE3 save(p, 3, nullptr);
        RestoreTask3(p);
    }
    {
        CMODE3 save(px, 3, nullptr);
        ChangeTaskState3(px, 1);
    }
    for (TASK3* p : a)
    {
        CMODE3 save(p, 0, nullptr);
        SaveTask3(p);
    }
    // then unloaded (-1, mode 2: not saved), as the original before its reload: the world start's restore that
    // follows sets every state again from the save, with its objects and SMs
    for (TASK3* p : a)
    {
        CMODE3 save(p, 2, nullptr);
        SetTaskState3(p, -1);
    }
    g_gametasks3.oidJob = px->pjob ? px->pjob->oid : -1;
    // orig3 0x18A0D0 sets GAME +0x149C = the task's oid: the world start 0x184B60 then activates it (0x188540, mode 1)
    // right after the job's switch, before the queue runs (the reference's --warp 35:1798: 0x188540(1798) at the world
    // start, its binocucom talk opened the next frame; after a retry the same: 1798 again, its trigger fires at once).
    // (Before: only for the chooser's games; the story's queued tasks were activated by the queue's auto-activation,
    // a frame later. SLY3_QUEUEDACT2=1: that again)
    static const bool s_fOld = std::getenv("SLY3_QUEUEDACT2") != nullptr;
    g_gametasks3.oidTask = FChallengeRunning3() || !s_fOld ? px->oid : -1;
    // the arrival at the task's checkpoint (the original reloads there, 0x1856E0; Sly 2's StartQueuedTask sets the
    // next point the same way: transition.cpp reads it after the world start)
    if (px->idChk != -1 && g_psw) g_psw->tasks.oidPointNext = px->idChk;
}

// (the copied entry point's name: the world start restores through StartTasks3)
void RestoreTasks3() { StartTasks3(); }

namespace { bool s_fActivatePending = false; bool s_fRestorePending = false; }
void ActivateTasksAtStartCore3(const std::vector<TASK3*>& a);
void StartTasks3()
{
    g_gametasks3.oidJobKept = -1;   // (read by the load's screen mode only; an in-place reset has none)
    // 0x184AA0 (the transition, flags 4): the queued task, else the job's first task
    if (g_gametasks3.fQueued)
    {
        g_gametasks3.fQueued = false;
        TASK3* px = PtaskFind3(g_gametasks3.oidChk);
        if (!px)
            if (JOB3* pj = PjobFind3(g_gametasks3.oidJob)) px = pj->ptaskFirst;
        if (px) StartQueuedTask3(px);
        else SetTaskCur3(nullptr);
    }
    // 0x184B60: every task restored (mode 1). (audit 5 CORE5-06: 0x184B60 runs after the players' placement 0x25B9C0,
    // its restores 0x188CB0 included: they wait with the activation for transition.cpp's start tail, so a restore that
    // moves or adds a character is not undone by the placement. SLY3_TASKRESTORE2=1: the restores here, as before.)
    static const bool s_fRestoreEarly = std::getenv("SLY3_TASKRESTORE2") != nullptr;
    static const bool s_fOldAct = std::getenv("SLY3_QUEUEDACT2") != nullptr;
    const std::vector<TASK3*> a = AptaskOrdered3();
    // (not in a challenge: ChallengeWorldStart3 runs before the deferred part, and a hub task's restore after it
    // applied the task's objects over the round's (Cops and Robbers on the Outback / Holland hubs: no loot could be
    // taken); there the restores stay before the challenge's start, as before)
    const bool fDefer = !FChallengeRunning3() && !s_fOldAct && !s_fRestoreEarly;
    if (!fDefer)
        for (TASK3* p : a)
        {
            CMODE3 save(p, 1, nullptr);
            RestoreTask3(p);
        }
    s_fRestorePending = fDefer;
    // (orig3 0x25C2A8: 0x184AA0 (the queued task) comes before the players' placement 0x25B9C0, 0x184B60 (the job's switch,
    // the task's activation and the queue) after it. Natively both ran in the batch before transition.cpp places the
    // players; a challenge's job (Cops and Robbers: its begin places both players at the spawn points farthest apart,
    // splice s6319) then had its placement undone by the checkpoint's. The rest waits for the placement:
    // ActivateTasksAtStart3, from transition.cpp's start tail (a load or an in-place reset). SLY3_QUEUEDACT2=1: only
    // for the chooser's games, as before.)
    static const bool s_fOld = std::getenv("SLY3_QUEUEDACT2") != nullptr;
    if (FChallengeRunning3() || !s_fOld)
    {
        s_fActivatePending = true;
        return;
    }
    ActivateTasksAtStartCore3(a);
}

bool FActivateTasksPending3() { return s_fActivatePending; }

void ActivateTasksAtStart3()
{
    if (!s_fActivatePending) return;
    s_fActivatePending = false;
    ActivateTasksAtStartCore3(AptaskOrdered3());
}

void ActivateTasksAtStartCore3(const std::vector<TASK3*>& a)
{
    // (0x184B60's first loop: the restores, when StartTasks3 left them for here)
    if (s_fRestorePending)
    {
        s_fRestorePending = false;
        for (TASK3* p : a)
        {
            CMODE3 save(p, 1, nullptr);
            RestoreTask3(p);
        }
    }
    // the job and the active task of the keys (cleared first), mode 1
    JOB3* pjob = PjobFind3(g_gametasks3.oidJob);
    TASK3* ptask = PtaskFind3(g_gametasks3.oidTask);
    if (TASK3* pchk = PtaskFind3(g_gametasks3.oidChk)) g_tasks3.ptaskCur = pchk;
    g_gametasks3.oidJob = g_gametasks3.oidTask = -1;
    if (pjob)
    {
        const int nMode = pjob->nMode;
        pjob->nMode = 1;
        JobSwitch3(pjob);
        pjob->nMode = nMode;
    }
    if (ptask)
    {
        CMODE3 save(ptask, 1, nullptr);
        ActivateTask3(ptask);
    }
    // orig3 0x184B60's loop: the queue runs (dispatch mode 1; the requests the restores and the activation made wait
    // until here), then the last available task that activates itself (+0x60, the list 0x4794B8) and is not the
    // active one is requested (mode 1, queued with dispatch 0), until the queue stays empty
    for (int guard = 0; guard < 256; ++guard)
    {
        g_tasks3.nDispatch = 1;
        RunTaskQueue3();
        TASK3* pbest = nullptr;
        for (TASK3* p : g_tasks3.aptaskAvailable)
            if (p->fAutoActivate && !FIsTaskCurrent(p)) pbest = p;
        if (pbest)
        {
            CMODE3 save(pbest, 1, nullptr);
            g_tasks3.nDispatch = 0;
            QueueTaskRequest3(1, pbest, 4, pbest->nMode, nullptr);
        }
        if (g_tasks3.areq.empty()) break;
    }
    g_tasks3.nDispatch = 1;
    // The Hazard Room's switches set up their interaction before task progress is restored.
    // Refresh the authored switch handler once it can read the restored lesson state.
    if (g_transition.iwrecCur == 2)
    {
        const OID oidSwitch = sly3::OidFromUsa(163526);
        constexpr uint32_t symRefreshAvailability = 1936;
        for (LO* plo : AploOfOid(g_psw, oidSwitch))
            if (plo->fInWorld) HandleLoSpliceEvent(plo, symRefreshAvailability, false, 0, nullptr);
    }
    // saved (mode 0), then 0x188420 per task (mode 1: +0xC0, the player character inherited from a prerequisite)
    for (TASK3* p : a)
    {
        CMODE3 save(p, 0, nullptr);
        SaveTask3(p);
    }
}

void ResetTasksInPlace3()
{
    const OID oidJob = g_gametasks3.oidJob, oidTask = g_gametasks3.oidTask, oidChk = g_gametasks3.oidChk;
    if (TASK3* p = g_tasks3.ptaskActive)
    {
        CMODE3 save(p, 2, nullptr);
        DeactivateTask3(p);
    }
    if (JOB3* pj = g_tasks3.pjobCur)
    {
        const int nMode = pj->nMode;
        void* plo = pj->ploContext;
        pj->nMode = 2;
        pj->ploContext = nullptr;
        DeactivateJob3(pj);
        pj->nMode = nMode;
        pj->ploContext = plo;
    }
    g_gametasks3.oidJob = oidJob;
    g_gametasks3.oidTask = oidTask;
    g_gametasks3.oidChk = oidChk;
    for (TASK3* p : AptaskOrdered3())
    {
        CMODE3 save(p, 2, nullptr);
        SetTaskState3(p, -1);
    }
    g_tasks3.nDispatch = 0;
}

bool FTaskStartInPlace3(OID oidTask)
{
    const TASK3* pt = PtaskFind3(oidTask);
    if (!pt) return false;
    if (pt->pjob && pt->pjob != g_tasks3.pjobCur && g_psw && pt->pjob->n40 != -1 && pt->pjob->n40 != g_psw->nScreenMode3) return false;
    // (the selections: the task's +0xC0 and its job's +0x4C hold the world's option-set tables' values for their oids
    // (table B by the task, table A by the job; -1 none: the reference's RAM, m_ext 1798 = 12, v_ext 1826 = 23); the
    // current one is the static camera's +0x10, or 12 while the first block is the chosen one (+0x100 = 0x36BD10))
    if (g_psw && g_psw->aidOptset.size() >= 2)
    {
        auto valueOf = [](const std::vector<SW::OPTSETKEY3>& a, OID oid) {
            for (const SW::OPTSETKEY3& k : a)
                if (int32_t(k.key) == oid) return int32_t(k.value);
            return int32_t(-1);
        };
        // orig3 0x188420 (0x184B60's last loop, every world start, in AptaskOrdered3's order: the prerequisites first):
        // a task without a selection takes its first prerequisite's (+0x88[0] +0xC0), or 12 with none (audit 5
        // CORE5-04; natively it stayed -1 and the in-place test failed for it). SLY3_TASKSEL2=1: the old test.
        static const bool s_fOld = std::getenv("SLY3_TASKSEL2") != nullptr;
        std::function<int(const TASK3*, int)> selOf = [&](const TASK3* p, int depth) {
            const int v = valueOf(g_psw->aoptsetB, p->oid);
            if (v != -1 || s_fOld) return v;
            if (p->aprereq.empty() || !p->aprereq[0] || depth > 64) return 12;
            return selOf(p->aprereq[0], depth + 1);
        };
        int sel = selOf(pt, 0);
        if (pt->pjob)
            if (const int selJob = valueOf(g_psw->aoptsetA, pt->pjob->oid); selJob != -1) sel = selJob;
        const bool fFirst = g_psw->ioptsetChosen == 0;
        if (sel == g_condset3.cond && fFirst) sel = 12;
        if (sel != (fFirst ? 12 : g_condset3.cond)) return false;
    }
    return true;
}

bool FRequestTaskStartByOid3(OID oidTask)
{
    // the start goes through the world's (re)load in both cases (0x189F38 ends in a checkpoint transition too): the keys
    // name the task, the next world start takes it. 0x189F38: a task of another job than the current one (SW +0x4044)
    // stops a running challenge silently (0x284568; natively the current job is left by a restart: the challenge's then)
    if (FChallengeRunning3())
        if (const TASK3* ptask = PtaskFind3(oidTask))
        {
            const OID oidJobCur = g_tasks3.pjobCur ? g_tasks3.pjobCur->oid : OidChallengeJob3();
            if ((ptask->pjob ? ptask->pjob->oid : -1) != oidJobCur) AbortChallenge3();
        }
    {
        const TASK3* ptask = PtaskFind3(oidTask);
        g_gametasks3.oidJobKept = ptask && ptask->pjob && ptask->pjob == g_tasks3.pjobCur ? ptask->pjob->oid : -1;
    }
    if (g_tasks3.pjobCur) DeactivateJob3(g_tasks3.pjobCur);   // (RestartJob 0x187118's part)
    g_gametasks3.oidChk = oidTask;
    g_gametasks3.oidTask = -1;
    g_gametasks3.oidJob = -1;
    g_gametasks3.fQueued = true;
    return PtaskFind3(oidTask) != nullptr;
}

void SaveTasks3()
{
    for (auto& pt : g_tasks3.atask)
    {
        CMODE3 save(pt.get(), 0, nullptr);
        SaveTask3(pt.get());
    }
}

void Broadcast3(int code, LO* plo)
{
    // (PC, copsmap3.h: a native Cops and Robbers round scores the hits / knock-outs and places the players again after
    // a death itself: no world reload)
    // In free roam a KO is a seat-local event. Never dispatch it to the
    // checkpoint wipe, job-failure handlers or world listeners.
    if (code==0xC && split3::FFreeRoam()) {
        split3::FFreeRoamDeath(plo);
        return;
    }
    if (cops3::FOnBroadcast(code, plo)) return;
    if (duel3::FOnBroadcast(code, plo)) return;   // (PC, duel3.h: the Biplane Duel's free-for-all scores / respawns its deaths)
    if (galleon3::FOnBroadcast(code, plo)) return;   // (PC, galleon3.h: the Galleon Duel's free-for-all scores its sinks)
    static const bool s_fPrintB = std::getenv("SLY3_BCASTPRINT") != nullptr;
    if (s_fPrintB)
        std::printf("task3: broadcast 0x%X object %d %p (job %d)\n", code, plo ? plo->oid : -1, (void*)plo,
                    g_tasks3.pjobCur ? g_tasks3.pjobCur->oid : -1);
    // 0x1855F0: the player's death (0xC) with no job: the current world again at the last checkpoint's point (GAME
    // +0x4428: 0x1A8, or the checkpoint the world was entered at (0x25B9C0); transition.cpp's oidPointCur), flags 0, the
    // wipe 0x36B (0x289070)
    // (not while a world change or its wipe is under way: e.g. the job's restart, which natively leaves no current
    // job (FRequestTaskStartByOid3), and a death broadcast every frame after it)
    if (code == 0xC && !g_tasks3.pjobCur && g_psw && !g_transition.fPending && !g_transition.fWipeReq &&
        g_transition.wipes == WIPES_Idle && !g_gametasks3.fQueued)
        RequestTransition(g_psw, nullptr, g_transition.oidPointCur != -1 ? g_transition.oidPointCur : sly3::POINT_DEFAULT, -1, TRANSF_INPLACE3, 0x36B);
    SuckOnEvent3(code, plo);   // 0x171AA0: the dynamic difficulty (game/suck3.cpp)
    // the available tasks of the current job: Task_Notify (live ones: message 0x14 {code, object})
    for (TASK3* p : std::vector<TASK3*>(g_tasks3.aptaskAvailable))
        if (p->pjob == g_tasks3.pjobCur && FTaskLive(p)) MessageArgs3(p->plo, 0x14, code, plo);
    // the listeners 0x479B98: the class 0x93 objects in the world (added to the list by their vt slot 11 0x177220,
    // removed by slot 12): 0x1772D8 their message 0x14 {code, object}
    if (g_psw)
        for (LO* pl : std::vector<LO*>(g_psw->mpcidaplo[0x93]))
            if (sly3::FLoInWorld3(pl)) MessageArgs3(pl, 0x14, code, plo);
    // the current job: JobOnEvent 0x186730. Live (0x185FD8: not filtered out of this world (LO +0x50) and its mode
    // +0xF0 not 3): message 0x14, and the job's end on 0xC
    if (JOB3* pj = g_tasks3.pjobCur)
    {
        const bool fFiltered = pj->plo && pj->plo->fMission;
        if (!fFiltered && pj->nMode != 3)
        {
            MessageArgs3(pj->plo, 0x14, code, plo);
            // 0xC (the player's death) in a job that does not survive it (+0x70 clear): 0x186EC0(job, -1, 0xC) ->
            // 0x186EE0 the job failed (jobend3: the broadcast 0x20, its end state: Job Failed!, the line -1: the default)
            if (code == 0xC && !pj->f70 && NJobEndState3(pj) == 0) JobEndFail3(pj, -1);
        }
        // not live: a death (0xC) in a job that does not survive it, filtered out of this world (+0x50) and no world
        // change under way (0x25AE28): 0x186FE8, the job again from its checkpoint task (SW +0x404C) or its first, then
        // its end state 8 (audit 4 CORE-18)
        else if (code == 0xC && !pj->f70 && fFiltered && !g_transition.fPending && g_transition.wipes != WIPES_Out &&
                 !(g_psw && g_psw->ploExitPending))
        {
            JobRestart3(pj);
            JobEndQuit3(pj);
        }
    }
    // the challenge manager 0x2849A8 last (challenge3.h: the running game's commands)
    ChallengeOnEvent3(code, plo);
}

int Code3FromCode2(int code2)
{
    // (tools/s3script/bcastmap3.py: the pairs voted by the callers; 0x10 (the player's death) / 0x1D / 0x1E / 0x20 /
    // 0x21 by the receivers: JobOnEvent's 0xC, the job module's order. 0x15 -> 0x0F: a guard's hit reaction, orig3 0x16D038 /
    // 0x16D0C0 (the hit jobs 0xCE / 0xCF Enter: 0x1854C8(GAME, 0xF, guard)); 0x17 -> 0x10: the knock-out, 0x16D1B8 sends 0x10
    // whoever the hit's source (Sly 2: 0x17 another's, 0x18 the player's); 0x34 / 0x35 -> 0x47 / 0x48: the dance's beat
    // and button, orig3 0x209FD0 / 0x20A930). 0x0E -> 0x09: the player active again after 15 s idle, orig3 0x1A8B88 (joy)
    // 0x1854C8(GAME, 9, the player); 0x3B -> 0x4C: a power-up acquired, orig3 0x21F510 0x1854C8(GAME, 0x4C, 0) (the shop /
    // bif 139 / 147).
    // NOT mapped on purpose: Sly 2's world-flow codes 1 / 3 / 4 / 5 (task.cpp, transition.cpp, update.cpp): Sly 3's 1 is
    // "camera turned" (0x274AC0, sent by cplcy.cpp) and 3 the binocucom's; a 1 -> 1 or 3 -> 3 row would send those from
    // Sly 2's world flow. The hypnosis 0x37 / 0x38 have no Sly 3 twin; the prox job's 0x33 stays dropped (Sly 3's JOBPROX 0x163968 sends 0x52 itself: aijobs.cpp).
    static const int s_amap[][2] = {
        {0x07, 0x02}, {0x08, 0x03}, {0x0C, 0x07}, {0x0D, 0x08}, {0x0E, 0x09}, {0x0F, 0x0A}, {0x10, 0x0C}, {0x11, 0x0D}, {0x12, 0x0E},
        {0x15, 0x0F}, {0x17, 0x10}, {0x18, 0x10}, {0x19, 0x11}, {0x1A, 0x1D}, {0x1B, 0x1E}, {0x1C, 0x1F}, {0x1D, 0x20}, {0x1E, 0x22}, {0x1F, 0x23}, {0x20, 0x24},
        {0x21, 0x25}, {0x22, 0x26}, {0x23, 0x27}, {0x24, 0x28}, {0x25, 0x29}, {0x26, 0x2A}, {0x27, 0x2B}, {0x28, 0x3A},
        {0x2C, 0x3E}, {0x2D, 0x3F}, {0x2E, 0x40}, {0x32, 0x45}, {0x34, 0x47}, {0x35, 0x48}, {0x36, 0x49}, {0x39, 0x4A}, {0x3A, 0x4B}, {0x3B, 0x4C},
        {0x3C, 0x4D},
        {0x3D, 0x4E}};
    // (SLY3_HITBCAST0=1: the hit jobs' 0x15 / 0x17 not sent, as before round 23)
    static const bool s_fNoHit = std::getenv("SLY3_HITBCAST0") != nullptr;
    if (s_fNoHit && (code2 == 0x15 || code2 == 0x17)) return -1;
    // (SLY3_IDLEBCAST0=1: the idle 0x0E not sent, as before audit 4 CORE-01)
    static const bool s_fNoIdle = std::getenv("SLY3_IDLEBCAST0") != nullptr;
    if (s_fNoIdle && code2 == 0x0E) return -1;
    for (const auto& r : s_amap)
    {
        assert(r[0] != 1 && r[0] != 3 && r[0] != 4 && r[0] != 5);   // (the Sly 2 world-flow codes above stay dropped)
        if (r[0] == code2) return r[1];
    }
    return -1;
}

bool FLoUnder(const LO* plo, const LO* ploAnc)
{
    for (const LO* p = plo; p; p = p->paloParent)
        if (p == ploAnc) return true;
    return false;
}

// orig3: 0x185980 GrfState
int GrfState3(int n) { return n == -1 ? 0 : 1 << n; }

// (PC) the object of that oid in the instance whose root object is ploRoot: the group's row holding it (WE aplo,
// cloLoaded objects a row) and the objects they own (their namespaces: m_ext's turret root 37350 owns its gun 37351,
// whose child is the shield 16520), each one itself or under it
static LO* PloInInstance3(SW* psw, LO* ploRoot, OID oid)
{
    for (const WE& we : psw->awe)
    {
        if (we.cloLoaded <= 0) continue;
        const auto it = std::find(we.aplo.begin(), we.aplo.end(), ploRoot);
        if (it == we.aplo.end()) continue;
        const std::size_t ib = std::size_t(it - we.aplo.begin()) / std::size_t(we.cloLoaded) * std::size_t(we.cloLoaded);
        std::vector<LO*> aplo;
        for (std::size_t j = ib; j < ib + std::size_t(we.cloLoaded) && j < we.aplo.size(); ++j) aplo.push_back(we.aplo[j]);
        for (std::size_t i = 0; i < aplo.size() && aplo.size() < 4096; ++i)
            for (LO* q : aplo[i]->aploOwned)
                if (std::find(aplo.begin(), aplo.end(), q) == aplo.end()) aplo.push_back(q);
        for (LO* pr : aplo)
            if (pr->oid == oid) return pr;
        for (const auto& pl : psw->aploAll)
            if (pl->oid == oid)
                for (LO* pr : aplo)
                    if (FLoUnder(pl.get(), pr)) return pl.get();
        return nullptr;
    }
    return nullptr;
}

void ApplyTaskObjects3(SW* psw, TASK3* p, int n)
{
    const int grfState = GrfState3(n);
    const int grfGroup = (n == 4 || n == 5) ? GrfState3(4) | GrfState3(5) : 0xF;  // 0x1859A8 over 0x3218C0 / 0x3218C8
    for (const TASK3::OBJE& e : p->aobje)
    {
        if (!(e.grf & grfGroup)) continue;
        if (e.a != -1 && e.a != g_nFilterCur3) continue;  // 0x25E150
        // PloFindSwNearest(sw, 5, owner, 0), then (sw, owner ? 4 : 5, oid, owner)
        LO* ploOwner = e.oidOwner == -1 ? nullptr : PloFindSwObjectByOid(psw, e.oidOwner);
        LO* plo = nullptr;
        if (!ploOwner && e.oidOwner != -1)
        {
            // a PROXY's oid names its instance (0x17E1B8 kind 5 also searches the instance names, 0x17DBE8): the object
            // is looked for among that instance's objects (its group's row), e.g. m_ext's turret tasks 4441..4454 (owners
            // the proxies 15994..16007) take their own turret's shield 16520 out (the original's: removed at the start)
            for (const auto& pl : psw->aploAll)
                if (pl->oidInstance == e.oidOwner) { ploOwner = pl.get(); break; }
            if (!ploOwner) continue;
            plo = PloInInstance3(psw, ploOwner, e.oid);
        }
        else plo = ploOwner ? PloFindSwNearest(ploOwner, e.oid) : PloFindSwObjectByOid(psw, e.oid);
        if (!plo)  // a PROXY's oid names its instance (the reference adds the instance's root: 15346 -> 15345's)
            for (const auto& pl : psw->aploAll)
                if (pl->oidInstance == e.oid && (!ploOwner || FLoUnder(pl.get(), ploOwner))) { plo = pl.get(); break; }
        if (s_fPrint)
            std::printf("task3:   objects %d n %d: %d (owner %d, grf 0x%x, filter %d of %d) %s\n", p->oid, n, e.oid, e.oidOwner, e.grf, e.a, g_nFilterCur3,
                        !plo ? "none" : (e.grf & grfState) ? "add" : "remove");
        if (!plo) continue;
        if (e.grf & grfState) AddLo(psw, plo);
        else RemoveLo(psw, plo);
    }
}

void ApplyTaskSms3(SW* psw, TASK3* p, int n)
{
    for (const TASK3::SME& e : p->asme)  // 0x185C30 per entry
    {
        if (e.nState != -1 && e.nState != n) continue;
        if (e.fInstant && p->nMode == 0) continue;
        if (e.iworld != -1 && e.iworld != g_nFilterCur3) continue;
        // The task can name a placed instance by its alias, such as the second cellar door.
        if (e.oid == -1) continue;
        const auto& matches = AploOfOid(psw, e.oid);
        if (matches.size() != 1 || !FIsLoDerivedFrom(matches.front(), sly3::CID_ALO)) continue;
        LO* plo = matches.front();
        SMA* psma = nullptr;  // PsmaFindAloSm 0x23FB68 (the SM's oid, -1 any)
        for (SMA* pa : g_apsma)
            if (pa->palo == plo && (e.oidSm == -1 || (pa->psm && pa->psm->oid == e.oidSm))) { psma = pa; break; }
        int id = e.oidGoal;
        if (e.nState == -1) id = (n >= 0 && n <= 3) ? 0x6E3 + n : e.oidGoal;
        if (s_fPrint)
            std::printf("task3:   sm %d n %d: object %d sm %d goal %d %s\n", p->oid, n, e.oid, e.oidSm, id,
                        psma ? (p->nMode == 1 || p->nMode == 4 ? "snap" : "set") : "no SMA");
        if (!psma || id == -1) continue;
        if (p->nMode == 1 || p->nMode == 4) SnapSmaGoal(psma, id);
        else SetSmaGoal(psma, id);
    }
}

void ApplyCheckpointTasks3(const int* apair, int cpair, void* ploContext)
{
    for (int i = 0; i < cpair; ++i)
        if (TASK3* p = PtaskFind3(apair[2 * i])) QueueTaskRequest3(0, p, apair[2 * i + 1], 0, ploContext);  // 0x189078
}

void TaskKeys3(int akey[3])
{
    akey[0] = g_tasks3.pjobCur ? g_tasks3.pjobCur->oid : -1;
    akey[1] = g_tasks3.ptaskActive ? g_tasks3.ptaskActive->oid : -1;
    akey[2] = g_tasks3.ptaskCur ? g_tasks3.ptaskCur->oid : -1;
}

void PrintTasks3(FILE* pf)
{
    int ak[3];
    TaskKeys3(ak);
    std::fprintf(pf, "tasks: keys %d %d %d;", ak[0], ak[1], ak[2]);
    for (auto& pt : g_tasks3.atask)
        if (pt->nState != 0) std::fprintf(pf, " %d=%d", pt->oid, pt->nState);
    std::fprintf(pf, "\n");
    // (debug) SLY3_TASKGRAPH=1: every task with its job, prerequisites, successors, script, exit, checkpoint, flags
    if (std::getenv("SLY3_TASKGRAPH"))
    {
        for (auto& pj : g_tasks3.ajob)
            std::fprintf(pf, "job %d first %d last %d exit %d name %s\n", pj->oid, pj->ptaskFirst ? pj->ptaskFirst->oid : -1,
                         pj->ptaskLast ? pj->ptaskLast->oid : -1, pj->ploExit ? pj->ploExit->oid : -1,
                         StrProgressKey(pj->akeyDoneBool).c_str());
        for (auto& pt : g_tasks3.atask)
        {
            // (s3-player: the players' characters while the task runs, option 1402: a line of its own)
            if (pt->aoidPlayer[0] != -1 || pt->aoidPlayer[1] != -1) std::fprintf(pf, "taskplayers %d: %d %d\n", pt->oid, pt->aoidPlayer[0], pt->aoidPlayer[1]);
            std::fprintf(pf, "task %d job %d state %d scpt %d exit %d chk %d auto %d atonce %d pre", pt->oid, pt->pjob ? pt->pjob->oid : -1,
                         pt->nState, pt->pscpt ? pt->pscpt->oid : -1, pt->ploExit ? pt->ploExit->oid : -1, pt->idChk,
                         pt->fAutoActivate, pt->fDoneAtOnce);
            for (const TASK3* px : pt->aprereq) std::fprintf(pf, " %d", px->oid);
            std::fprintf(pf, " next");
            for (const TASK3* px : pt->anext) std::fprintf(pf, " %d", px->oid);
            std::fprintf(pf, " name %s", StrProgressKey(pt->akeyState).c_str());
            if (pt->iworld >= 0) std::fprintf(pf, " world %d", pt->iworld);   // (option 1401: the task's own world)
            std::fprintf(pf, "\n");
        }
        // (s3-player) the uses (class 0x21 and below) that set tasks (option 1170: +0x15C count, +0x160 {task, state}
        // pairs, orig3 0x184130 -> 0x161F48), with their places: a route takes them (teleport there, CIRCLE)
        if (g_psw)
            for (const auto& up : g_psw->aploAll)
            {
                LO* plo = up.get();
                if (!FCidDerivedFrom(plo->Cid(), S3CID(0x23))) continue;   // (Sly 3 USE 0x21 = Sly 2 0x23)
                const int c = static_cast<int>(plo->U32Field3(0, 0x15C, 0));
                if (c <= 0 || c > 8) continue;
                const glm::vec3 pos = PosLoWorld(plo);
                std::fprintf(pf, "usetasks %d cid 0x%X inworld %d at %.0f %.0f %.0f:", plo->oid, int(plo->Cid()), int(plo->fInWorld), pos.x, pos.y, pos.z);
                for (int k = 0; k < c; ++k)
                    std::fprintf(pf, " {%d %d}", static_cast<int>(plo->U32Field3(0, 0x160 + 8 * k)), static_cast<int>(plo->U32Field3(0, 0x164 + 8 * k)));
                std::fprintf(pf, "\n");
            }
        // (s3-player, debug: SLY3_OPTDUMP=OID: that object's loaded options)
        if (const char* szo = std::getenv("SLY3_OPTDUMP"); szo && g_psw)
            for (const auto& up : g_psw->aploAll)
                if (up->oid == std::atoi(szo))
                    for (const OPT& o : up->aopt)
                    {
                        std::fprintf(pf, "optdump %d cid 0x%X eopid %d:", up->oid, int(up->Cid()), o.eopid);
                        for (const OPTVAL& v : o.aval) std::fprintf(pf, " %d/%g", v.n, double(v.ag[0]));
                        std::fprintf(pf, "\n");
                    }
        // (s3-player, debug: SLY3_FINDVAL=N: every object with an option value N, e.g. a task's oid)
        if (const char* szv = std::getenv("SLY3_FINDVAL"); szv && g_psw)
            for (const auto& up : g_psw->aploAll)
                for (const OPT& o : up->aopt)
                    for (size_t k = 0; k < o.aval.size(); ++k)
                        if (o.aval[k].n == std::atoi(szv))
                            std::fprintf(pf, "findval %d cid 0x%X eopid %d [%zu] inworld %d\n", up->oid, int(up->Cid()), o.eopid, k, int(up->fInWorld));
        // (s3-player) the prizes / pickups that close a task when collected (EOPID 968: the carryable's task)
        if (g_psw)
            for (const auto& up : g_psw->aploAll)
                for (const OPT& o : up->aopt)
                    if (o.eopid == 489 && !o.aval.empty())
                    {
                        const glm::vec3 pos = PosLoWorld(up.get());
                        std::fprintf(pf, "triggertask %d cid 0x%X inworld %d at %.0f %.0f %.0f: task %d %d\n", up->oid, int(up->Cid()), int(up->fInWorld), pos.x, pos.y, pos.z,
                                     o.aval[0].n, o.aval.size() > 1 ? o.aval[1].n : -9);
                    }
                    else if (o.eopid == 968 && !o.aval.empty())
                    {
                        const glm::vec3 pos = PosLoWorld(up.get());
                        std::fprintf(pf, "prizetask %d cid 0x%X inworld %d parent %d at %.0f %.0f %.0f: task %d\n", up->oid, int(up->Cid()), int(up->fInWorld),
                                     up->paloParent ? up->paloParent->oid : -1, pos.x, pos.y, pos.z, o.aval[0].n);
                    }
    }
}

void JobCompleteNow3(JOB3* p) { if (p) JobComplete3(p); }

// orig3: 0x188460 (TASK's update, every frame): the LO's update, the time limit (+0x64: TODO(sly3)), then the shown
// object +0x70 added while the task is available (1) and no job runs (SW +0x4044), else removed: v_ext's job markers
// (group 45's seven instances: only the available job's is in the world, the reference's RAM at vblank 4900).
// Natively the tasks have no update-table entry: a pass over them each frame (the reference removes the markers every
// frame from 0x18852C; `SLY3_NOTASKSHOWN=1`: off)
namespace
{
struct INITTASK3UPDATE
{
    INITTASK3UPDATE()
    {
        RegisterSwPass(0x1F77C0, [](SW* psw) {
            static const bool s_fOff = std::getenv("SLY3_NOTASKSHOWN") != nullptr;
            if (s_fOff || !psw) return;
            for (const auto& pt : g_tasks3.atask)
                if (pt->ploShown)
                {
                    if (pt->nState == 1 && !g_tasks3.pjobCur) { if (!pt->ploShown->fInWorld) AddLo(psw, pt->ploShown); }  // vt slot 7
                    else if (pt->ploShown->fInWorld) RemoveLo(psw, pt->ploShown);                                    // vt slot 8
                }
        });
    }
} s_inittask3update;
}  // namespace

// The PC Debug Menu and F9 must use the same task manager as Sly 3's scripts.
// Do not clear the pointers directly: task deactivation applies object/SM
// states, sends script events, and updates the saved task keys.
namespace
{
bool FDebugTaskActionReady3()
{
    return g_psw && FScripts3Active() && !FChallengeRunning3() &&
        !split3::FActive() && !FCutsceneActive() && !g_transition.fPending &&
        !g_transition.fWipeReq && g_transition.wipes == WIPES_Idle &&
        !g_gametasks3.fQueued && !FActivateTasksPending3() &&
        g_tasks3.nDispatch == 1 && !g_tasks3.fBusy &&
        !g_tasks3.fRunningQueue && g_tasks3.areq.empty();
}
}

bool FDebugCompleteJob3()
{
    JOB3* pj = g_tasks3.pjobCur;
    if (!FDebugTaskActionReady3() || !pj || !FJobLive3(pj) ||
        NJobEndState3(pj) != 0 || !pj->ptaskLast ||
        pj->ptaskLast->nState < 0 || FTaskDone3(pj->ptaskLast))
    {
        std::printf("F9 native: no completable job or task system busy\n");
        return false;
    }
    TASK3* last = pj->ptaskLast;
    std::printf("F9 native: complete job %d, last task %d (explicit progress change)\n",
                pj->oid, last->oid);
    // The existing force-state path collects prerequisites and handles the
    // normal JobTaskReached / completion UI / rewards / exit.
    QueueTaskRequest3(1, last, 2, 0, nullptr);
    // A task filtered out of this world cannot emit JobTaskReached. Match the
    // existing PC debug completion fallback, but only for the same live job.
    if (g_tasks3.pjobCur == pj && !FTaskLive(last) && FTaskDone3(last) &&
        NJobEndState3(pj) == 0 && !g_transition.fPending &&
        !g_transition.fWipeReq && g_transition.wipes == WIPES_Idle)
        JobCompleteNow3(pj);
    return FTaskDone3(last);
}

bool FDebugFinishStandaloneTask3()
{
    TASK3* pt = g_tasks3.ptaskActive;
    if (!FDebugTaskActionReady3() || g_tasks3.pjobCur || !pt ||
        pt->pjob || !FTaskLive(pt) || pt->nState < 1 || pt->nState > 3)
    {
        std::printf("debug native: no completable standalone task or task system busy\n");
        return false;
    }
    std::printf("debug native: finish standalone task %d, state %d (explicit progress change)\n",
                pt->oid, pt->nState);
    // State 3 is the native completed/closed state for standalone tasks.
    // Preserve all state-machine callbacks and allow successor tasks to start.
    if (pt->nState < 3)
        QueueTaskRequest3(0, pt, 3, 0, nullptr);
    // A restored closed task can retain an active key. Only deactivate that
    // same already-closed task; never deactivate a successor or a new job.
    if (!g_tasks3.pjobCur && g_tasks3.ptaskActive == pt && pt->nState == 3 &&
        !g_transition.fPending && !g_transition.fWipeReq &&
        g_transition.wipes == WIPES_Idle)
        QueueTaskRequest3(0, pt, 5, 0, nullptr);
    return pt->nState == 3 && g_tasks3.ptaskActive != pt;
}
