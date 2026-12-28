#include <execinfo.h>
#include "game/sly3.h"
#include "game/rowboat3.h"
#include "game/ship3.h"
// po.cpp: the player objects (po.h): the controller states (ported from the reference's m_1C3D70.cpp, oracle-checked
// ports of the original's 0x1C3D70..0x1C4B00), the enable / current player (the world code) and the safe house's
// slot 79 (0x1D7418 / 0x1D7480).
#include "po.h"
#include "debugmenu.h"
#include "damage.h"
#include "actor.h"
#include "guard.h"
#include "hack.h"
#include "splitscreen3.h"
#include "vehicle.h"
#include "aipassword3.h"
#include "game/task3.h"
#include "game/scptgame3.h"
#include "actioninput.h"
#include "rope.h"
#include "turret.h"
#include "vehiclehooks.h"
#include "actor.h"
#include "aipursuit.h"
#include "ai.h"
#include "booty.h"
void StartPlayerCounters(ACTOR* pa, bool fReset);  // sly.cpp: orig 0x1440D0
#include "so.h"
#include <cstring>
#include <cstdlib>
#include "proc.h"
void PrintRef(const CRef& ref, std::string* ps);  // bif.cpp (debug)
#include "frame.h"

#include "activate.h"
#include "brx.h"
#include "clock.h"
#include "cls.h"
#include "cm.h"
#include "cmworld.h"
#include "joy.h"
#include "jt.h"
#include "lo.h"
#include "objmethod.h"
#include "ref.h"
#include "region.h"
#include "savedata.h"
#include "scpt.h"
#include "spliceobj.h"
#include "cplcy.h"
#include "smrun.h"
#include "sw.h"
#include "task.h"
#include "transition.h"
#include "game/treasuremap3.h"
#include "update.h"
#include "vecmat.h"
#include "vtnative.h"
#include "worldaccess.h"
#include "frontend.h"
#include "menu.h"
#include "shop.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <map>
#include <memory>
#include <unordered_map>

using cmm::F32;

namespace
{
std::map<LO*, PODATA> s_mppodata;
std::list<std::unique_ptr<PADCTL>> s_lpadctl;  // SW +0x3EAC (appended: 0x11A070)
std::vector<LO*> s_apo;                        // the game state's +0x3EBC (count +0x3EB8, at most 16)
LO* s_ploCur = nullptr;                        // +0x3EFC
LO* s_ploOverride = nullptr;                   // +0x3F00

constexpr float HALF_PI = F32(0x3FC90FDB);
const float G_NEG_FLT_MAX = -FLT_MAX;          // 0x2A76F0

// orig: 0x001C4330 (a stick (x, y) to the camera-relative heading and deflection; the deflection held decays by 0.2 a
// frame, the old heading kept while the stick is inside it; Sly 3: the deflection not held, see below)
void TurnPadctlStick(float radCam, float* px, float* py, float* prad, float* pr, float* prHeld)
{
    const float x = *px, y = *py;
    *pr = std::sqrt(x * x + y * y);
    const float r2 = *prHeld - 0.2f;
    *prHeld = r2 > 0.0f ? r2 : 0.0f;
    if (*pr < *prHeld || *pr == 0.0f)
    {
        // (Sly 3, orig3 0x1A8930 GetJoyXYDeflection's end: the held deflection only keeps the old direction; the
        // deflection is the stick's own, so a released stick is 0 at once (the run stops on that frame))
        float s, c;
        cmm::CalculateSinCos(*prad - radCam + HALF_PI, &s, &c);
        *px = *pr * c;
        *py = *pr * s;
    }
    else
    {
        *prad = cmm::RadNormalize((std::atan2(*py, *px) + radCam) - HALF_PI);
        *prHeld = *pr;
    }
}

// orig: 0x001C45A8 (the press times of the new buttons, the sticks' last rest / movement)
void StampPadctlState(PADCTL* ppc)
{
    const float t = g_clock.t;
    // Splice can supply a 32-bit mask, but PADCTL has timestamps for 16 buttons.
    uint32_t grf = (ppc->grfbtn & ~ppc->grfbtnPrev) & 0xFFFFu;
    ppc->grfbtnPrev = ppc->grfbtn;
    for (int i = 0; grf; ++i, grf >>= 1)
        if (grf & 1) ppc->atPressed[i] = t;
    ppc->atStick[0.0f < ppc->uJoy ? 1 : 0] = t;
    ppc->atStick[2 + (0.0f < ppc->uJoy2 ? 1 : 0)] = t;
}
}  // namespace

void StampPadctl(PADCTL* ppc) { StampPadctlState(ppc); }  // orig: 0x001C45A8

namespace
{
// The safe house (cid 0x46): +0x180 its state, +0x184 its state machine (option 1337), +0x188 the handle,
// +0x220 / +0x224 the states it may show (TODO: their option)
struct SAFEHOUSE
{
    int nState = 0;
    SMA* psma = nullptr;
    bool fAllowedSet = false;   // +0x220 set by the method 1339 (else the option's list)
    std::vector<OID> aoidAllowed;   // +0x220 / +0x224 (at most 6)
    bool fMurrayQol = false;        // (QoL U33: Murray added in Episode 4, see RefSetSafeHouseStates)
};
std::unordered_map<const LO*, SAFEHOUSE> s_mpsh;

// orig 0x001D77D0: the safe house's state machine to the next allowed state (+0x220 / +0x224: option 1339) from
// its current one, d steps along the machine's states (0: the current one if allowed, else the next)
std::vector<OID> AoidOptionStates(const LO* plo);
std::vector<OID> AoidAllowed(const LO* plo)
{
    if (auto it = s_mpsh.find(plo); it != s_mpsh.end() && it->second.fAllowedSet) return it->second.aoidAllowed;
    return AoidOptionStates(plo);
}
void StepSafeHouse(LO* plo, SAFEHOUSE& sh, int d)
{
    if (!sh.psma || !sh.psma->psm) return;
    SM* psm = sh.psma->psm;
    const int c = int(psm->asms.size());
    if (c <= 0) return;
    const std::vector<OID> aoid = AoidAllowed(plo);
    if (std::getenv("SLY2N_POPRINT")) { std::printf("safe house: step %d from %d, states", d, OidSmaCur(sh.psma)); for (const auto& s : psm->asms) std::printf(" %d", s.oid); std::printf("\n"); }
    int i = IsmsFindSm(psm, OidSmaCur(sh.psma));
    if (i < 0) i = 0;
    const int i0 = i;
    for (int guard = 0; guard < 2 * c + 2; ++guard)
    {
        i += d;
        if (i < 0) i = c - 1;
        else if (i >= c) i = 0;
        const OID oid = OidFromSmIsms(psm, i);
        if (std::find(aoid.begin(), aoid.end(), oid) != aoid.end())
        {
            SetSmaGoal(sh.psma, oid);
            return;
        }
        if (d == 0) d = 1;
        else if (i == i0) break;
    }
    ClearSmaHandle(&sh.psma);   // (0x1F1448(0, p, -1, 0, +0x188))
}

// orig 0x001D7780 (EOPID 1339's method 0x10F648; the loader's option and the scripts): the states the select may
// show (a list of at most 6 oids into +0x220 / +0x224), then 0x1D77D0(p, 0). This is how the original makes a
// character available: the Paris scripts give the list (10 7) (ThiefNet, Sly) until Bentley's / Murray's jobs open.
// (Paris: the hub's script gives (10 7) and conses 9 (Murray) when task 1878's state is 1+, 8 (Bentley) when task
// 1586's is; every hub has its own such script.)
bool s_fAllCharacters = false;   // debug (F6): every state of the option's list stays allowed
std::vector<OID> AoidOptionStates(const LO* plo)
{
    std::vector<OID> a;
    for (const OPT& o : plo->aopt)
        if (o.eopid == S3EOPID(1339))
            for (const OPTVAL& v : o.aval)
                for (const OPTVAL& w : v.alist) a.push_back(OID(w.n));
    return a;
}
CRef RefSetSafeHouseStates(LO* plo, const std::vector<CRef>& aref)
{
    SAFEHOUSE& sh = s_mpsh[plo];
    std::vector<int> an = AnArgList(aref, 0);
    if (an.size() > 6) an.resize(6);
    sh.aoidAllowed.assign(an.begin(), an.end());
    sh.fAllowedSet = true;
    // QoL DEVIATION FROM THE ORIGINAL (user request U33): Episode 4's hub script (object 2382, sidebag 1267) gives
    // (10 8) and conses Sly (7) once t4_chalktalk2 (2443) is done, but never adds Murray (9), although he is back
    // with the gang after the episode's final job (the heist 2534). Once its last task t4_heist7_complete (2601) is
    // done, Murray is allowed too. The original game leaves him out.
    if (IepisodeCur() == 4 && std::find(sh.aoidAllowed.begin(), sh.aoidAllowed.end(), 9) == sh.aoidAllowed.end() &&
        sh.aoidAllowed.size() < 6)
    {
        bool fDone = false;
        if (NTaskStateOid(2601, &fDone) != -2 && fDone)
        {
            sh.aoidAllowed.push_back(9);
            sh.fMurrayQol = true;
            // Murray's actor is loaded removed in this hub (the world file): put him in the world so the safe
            // house's SM seats him with the others.
            if (LO* plo9 = PloFindSwObjectByOid(g_psw, 9); plo9 && plo9->fRemoved) AddLo(g_psw, plo9);
        }
    }
    if (s_fAllCharacters)
        for (OID oid : AoidOptionStates(plo))
            if (std::find(sh.aoidAllowed.begin(), sh.aoidAllowed.end(), oid) == sh.aoidAllowed.end()) sh.aoidAllowed.push_back(oid);
    if (std::getenv("SLY2N_POPRINT"))
    {
        std::printf("safe house %d: states allowed", plo->oid);
        for (OID oid : sh.aoidAllowed) std::printf(" %d", oid);
        std::printf("\n");
    }
    StepSafeHouse(plo, sh, 0);
    return CRef(TAGK_Void);
}

void Event(LO* plo, int n)
{
    if (std::getenv("SLY2N_POPRINT"))
    {
        std::printf("safe house %d: event %d t %.3f\n", plo->oid, n, g_clock.t);
        if (CRef* pref = plo->pframe ? plo->pframe->PrefFindBinding(static_cast<SYMID>(n), 1) : nullptr; pref && pref->m_tagk == TAGK_Proc)
        {
            std::string str;
            CRef body;
            body.SetPair(pref->m_pproc->m_ppairCodeExpr);
            PrintRef(body, &str);
            std::printf("  %s\n", str.substr(0, 2000).c_str());
        }
    }
    HandleLoSpliceEvent(plo, n, false, 0, nullptr);
    if (n == 5 || n == 6) BroadcastTaskEvent(g_psw, n == 5 ? 0x1A : 0x1B, plo);  // 0x1A61E0
}

// orig 0x001D7480: the safe house shown (1) or left (0)
void SetSafeHouseState(SW* psw, LO* plo, int n)
{
    SAFEHOUSE& sh = s_mpsh[plo];
    if (sh.nState == n) return;
    if (sh.nState == 1)
    {
        ClearSmaHandle(&sh.psma);  // 0x1F1448(0, ...)
        Event(plo, 6);
    }
    sh.nState = n;
    if (n != 1) return;
    // a job running (and not +0x74) ends
    if (JOB* pjob = psw->tasks.pjobCur; pjob && !pjob->f74) EndJob(psw, pjob);  // 0x162E38
    // the players (0x15E9C8(G, 5, 0x34, 0, 3): the first three of class 0x34): a carried booty put back (0x1433C8:
    // the save's slot, the booty out, the HUD timer stopped), their health / power refilled (0x1440D0(p, 1))
    {
        std::vector<LO*> aplo = AploOfClass(psw, S3CID(0x34));
        if (aplo.size() > 3) aplo.resize(3);
        for (LO* p : aplo)
            if (ACTOR* pa = PactorFromLo(p))
            {
                ReturnActorBooty(pa);
                StartPlayerCounters(pa, true);
            }
    }
    // the cid 0x64 objects: vt slot 76 (4) (TODO); the cid 0x4F objects removed
    for (CID cid = S3CID(0x4F); cid >= 0 && cid < g_acls[S3CID(0x4F)].cidLast; ++cid)
        for (LO* p : std::vector<LO*>(psw->mpcidaplo[cid])) RemoveLo(psw, p);
    // its state machine at the state of the progress "oidPoCurrent" (else its first)
    OID oidSm = static_cast<OID>(plo->U32Field(0, 0x184, static_cast<uint32_t>(-1)));
    // A same-world reset can clear the cached OID. Option 1516 retains the authored state machine.
    if (oidSm <= 0)
        for (const OPT& o : plo->aopt)
            if (o.eopid == S3EOPID(1337) && !o.aval.empty()) oidSm = static_cast<OID>(o.aval[0].n);
    LO* plosm = oidSm != -1 ? PloFindSwObjectByOid(psw, oidSm) : nullptr;
    SM* psm = dynamic_cast<SM*>(plosm);
    OID oidState = -1;
    if (psm)
    {
        // (Sly 3 0x213418: GAME +0x10, the player 0 character 0x185700)
        const CRef ref = RefGetProgress({"oidPoCurrent"});
        const int v = g_gametasks3.aoidPlayer[0] != -1 ? int(g_gametasks3.aoidPlayer[0]) : ref.m_tagk == TAGK_S32 ? ref.m_n : -1;
        oidState = IsmsFindSm(psm, v) == -1 ? OidFromSmIsms(psm, 0) : v;
    }
    if (std::getenv("SLY2N_POPRINT"))
        std::printf("safe house %d: sm %d (%s) state %d\n", plo->oid, oidSm, psm ? "found" : "none", oidState);
    if (FCidDerivedFrom(plo->Cid(), S3CID(0x30))) ReplaceSmaHandle(psm, static_cast<ALO*>(plo), oidState, 0, &sh.psma);
    StepSafeHouse(plo, sh, 0);   // orig 0x1D77D0(p, 0)
    ClearJoySteps();             // orig 0x187E78
    Event(plo, 5);
}
}

PODATA* PpodataFromLo(LO* plo)
{
    if (!plo || !FIsLoDerivedFrom(plo, S3CID(0x32))) return nullptr;
    auto [it, fNew] = s_mppodata.try_emplace(plo);
    if (fNew) it->second.grfbtnForced = plo->U32Field(0, 0x154, 0);
    return &it->second;
}

// Sly 3: any SO's controller state (its +0x134, made by its enable; null: none, the empty interface 0x36E6D0)
PADCTL* PpadctlOfSo3(const LO* plo)
{
    auto it = s_mppodata.find(const_cast<LO*>(plo));
    return it == s_mppodata.end() ? nullptr : it->second.ppadctl;
}

// orig: 0x001C42E8 (the sticks, the buttons and their times cleared)
void ClearPadctl(PADCTL* ppc)
{
    ppc->grfbtn = 0;
    ppc->uJoy2 = ppc->radJoy2 = ppc->y2 = ppc->x2 = 0.0f;
    ppc->uJoy = ppc->radJoy = ppc->y = ppc->x = 0.0f;
    ForgetPadctlPresses(ppc, 0xFFFF);
}

// orig: 0x001C4468 (off: cleared; current: the pad's sticks and buttons (less the handled ones, plus the object's
// own +0x154), turned by the camera's pan; then the press times)
void UpdatePadctl(PADCTL* ppc)
{
    float radPan = 0.0f, radTilt = 0.0f;
    if (ppc->nControl == 0) ClearPadctl(ppc);
    else if (ppc->nControl == 1)
    {
        // (G_GRFJOYT & 2 ? the first pad : the second: the lock of 0x1870D0)
        // (PC, splitscreen3.h) another player's character reads its seat's pad, its stick in its own view's camera
        const CM* pcmView = &g_cm;
        const JOYPS2* pjoySeat = split3::PjoyForPadctl(ppc, &pcmView);
        const JOYPS2& j = pjoySeat ? *pjoySeat : JoyFor(2);
        ppc->x = j.x;
        ppc->y = j.y;
        ppc->x2 = j.x2;
        ppc->y2 = j.y2;
        const PODATA* ppd = PpodataFromLo(ppc->plo);
        // (+0x154, EOPID 889: the field itself, as the original reads it: the PODATA may be made before the loader
        // sets the option, e.g. Bentley's R1 (8) in Ep7's boss world 37, which keeps him from the target stance)
        if (ppd) const_cast<PODATA*>(ppd)->grfbtnForced = ppc->plo->U32Field(0, 0x154, ppd->grfbtnForced);
        ppc->grfbtn = (j.grfbtn & ~j.grfbtnHandled) | (ppd ? ppd->grfbtnForced : 0);
        ppc->grfbtn = sly2actions::HeldButtons(ppc, ppc->grfbtn, ppd ? ppd->grfbtnForced : 0);
        cmm::DecomposeRotateMatrixPanTilt(pcmView->mat, &radPan, &radTilt);
    }
    ppc->matCam = cmm::BuildPanTiltMatrix(radPan, radTilt);
    TurnPadctlStick(radPan, &ppc->x, &ppc->y, &ppc->radJoy, &ppc->uJoy, &ppc->uJoyDecay);
    TurnPadctlStick(radPan, &ppc->x2, &ppc->y2, &ppc->radJoy2, &ppc->uJoy2, &ppc->uJoyDecay2);
    // (debug: SLY2N_AUTOSTEER="X Y@tA-tB[,U];...": between the game times A and B the controlled player's left stick
    // points at the world point (X, Y) with deflection U (default 1): a player's stick in any camera)
    if (static const char* s_sz = std::getenv("SLY2N_AUTOSTEER"); s_sz && ppc->nControl == 1 && ppc->plo &&
        FCidDerivedFrom(ppc->plo->Cid(), S3CID(0x30)))
        for (const char* q = s_sz; q && *q; q = std::strchr(q, ';') ? std::strchr(q, ';') + 1 : nullptr)
        {
            float x = 0, y = 0, a = 0, b = 0, u = 1.0f;
            if (std::sscanf(q, "%f %f@t%f-%f,%f", &x, &y, &a, &b, &u) < 4 || g_clock.t < a || b < g_clock.t) continue;
            const glm::vec3 pos = PosAloCenter(static_cast<ALO*>(ppc->plo));
            ppc->radJoy = std::atan2(y - pos.y, x - pos.x);
            ppc->uJoy = u;
            ppc->uJoyDecay = u;
            break;
        }
    StampPadctl(ppc);
    // (Sly 3) a guard's password check holds the player (orig3 Sly's states 0x15 / 0x16, 0x1AD1D0 case 22: the face
    // buttons pressed within 0.15 s go to the check, aipassword3.cpp): it stands, nothing else reaches it
    if (ppc->nControl == 1 && ppc->plo && PloPasswordGuard3(ppc->plo))
    {
        FTakePadForPassword3(ppc->plo, GrfPadctlTakePressed(ppc, 0xF0, 0.15f));
        ClearPadctl(ppc);
    }
    // (Sly 3) the treasure map held (Sly's state 0x18 (sly.cpp jts::Map), orig3 0x1B0070 / 0x1AD1D0 case 24): the face
    // buttons and the stick go to the map mode (game/treasuremap3.cpp), nothing else reaches the player
    else if (ppc->nControl == 1 && ppc->plo && PloMapHolder3() == ppc->plo)
    {
        SetMapButtonsHeld3(ppc->grfbtn);   // (Sly's state 0x18 leaves when the gadget's button is up: sly.cpp)
        TakePadForMap3(ppc->plo, GrfPadctlTakePressed(ppc, 0xF0, 0.15f), ppc->radJoy, ppc->uJoy);
        ClearPadctl(ppc);
    }
    // (Sly 3, s3-player round 21, the user's report: Sly moved during cut scenes) a script's pause (SCPT 0x1F, orig3
    // 0x1A93C8 -> 0x1A9630) raises the player record's +0x1180, and 0x1A97B8 then hands the character the empty
    // controller (D_0036E6D0) until it is released: nothing of the seat's pad reaches the player (the scripted walks
    // 0x30 still drive its stick after this). SLY3_NOPADPAUSE=1: the old way
    else if (ppc->nControl == 1 && ppc->plo && FScripts3Active() && !std::getenv("SLY3_NOPADPAUSE"))
    {
        int seat = 0;
        for (int k = 1; k < split3::kMaxSeats; ++k)
            if (g_psw && split3::PloPlayer(g_psw, k) == ppc->plo) seat = k;
        if (seat < 2 && FPlayerSeatPaused3(seat)) ClearPadctl(ppc);
    }
}

// orig: 0x001C4640
void SetPadctlControl(PADCTL* ppc, int n)
{
    ppc->nControl = n;
    // A viewer or dial can take over after this frame's input sample. Clear the
    // old actor now, without consuming the new owner's advanced input bindings.
    if (n == 0) ClearPadctl(ppc);
    if (n == 1) ppc->grfbtnPrev = 0xFFFF;
}

// orig: 0x001C4660 (the buttons of grf pressed within dt)
uint32_t GrfPadctlPressedWithin(const PADCTL* ppc, uint32_t grf, float dt)
{
    grf &= 0xFFFFu;
    if (sly2actions::Applies(ppc)) return sly2actions::PressedButtons(ppc, grf, dt);
    uint32_t grfRet = 0;
    const float t = g_clock.t;
    for (int i = 0; grf; ++i, grf >>= 1)
        if ((grf & 1) && ppc->atPressed[i] <= t && t - ppc->atPressed[i] <= dt) grfRet |= 1u << i;
    return grfRet;
}

// orig: 0x001C46C0 (and consumed)
uint32_t GrfPadctlTakePressed(PADCTL* ppc, uint32_t grf, float dt)
{
    const uint32_t r = GrfPadctlPressedWithin(ppc, grf, dt);
    ForgetPadctlPresses(ppc, r);
    return r;
}

// orig: 0x001C4738
void ForgetPadctlPresses(PADCTL* ppc, uint32_t grf)
{
    grf &= 0xFFFFu;
    if (sly2actions::Applies(ppc)) sly2actions::ForgetButtons(ppc, grf);
    for (int i = 0; grf; ++i, grf >>= 1)
        if (grf & 1) ppc->atPressed[i] = G_NEG_FLT_MAX;
}

void UpdateAllPadctls()
{
    // (debug: SLY2N_SETPO="OID@T[;OID@T...]" makes the player object OID the current player at game time T, as the
    // safe house's choice does: added to the world (vt slot 8) and enabled (slot 79); test harness only)
    if (static const char* s_sz = std::getenv("SLY2N_SETPO"); s_sz && g_psw)
    {
        static std::vector<const char*> s_aqDone;
        for (const char* q = s_sz; q && *q; q = std::strchr(q, ';') ? std::strchr(q, ';') + 1 : nullptr)
        {
            int oid = 0;
            float t = 0.0f;
            if (std::sscanf(q, "%d@%f", &oid, &t) != 2 || g_clock.t < t) continue;
            if (std::find(s_aqDone.begin(), s_aqDone.end(), q) != s_aqDone.end()) continue;
            s_aqDone.push_back(q);
            if (LO* plo = PloFindSwObjectByOid(g_psw, oid))
            {
                if (!plo->fInWorld) AddLo(g_psw, plo);
                EnablePo(g_psw, plo, 1);
                std::printf("setpo: %d the player at t %.2f\n", oid, g_clock.t);
            }
        }
    }
    for (auto& ppc : s_lpadctl) UpdatePadctl(ppc.get());
}

LO* PloPoCurrent(SW*) { return s_ploOverride ? s_ploOverride : s_ploCur; }

void SetPoCurrent(SW* psw, LO* plo)
{
    if (std::getenv("SLY2N_POPRINT")) std::printf("po current: %d\n", plo ? plo->oid : -1);
    LO* pcur = PloPoCurrent(psw);
    LO* pnew = s_ploOverride ? s_ploOverride : plo;
    if (pcur != pnew && pcur) SetCmFocusObject(pcur, false);  // vt slot 78 (0)
    s_ploCur = plo;
    g_transition.ploPlayer = plo;
    if (pcur != pnew && pnew) SetCmFocusObject(pnew, true);   // vt slot 78 (1)
    if (plo && FCidDerivedFrom(plo->Cid(), S3CID(0x34)) && !FDebugPandaPilot3(plo))
    {
        CRef ref;
        ref.SetS32(plo->oid);
        FSetProgress({"oidPoCurrent"}, ref);  // 0x1D8B20
    }
    // orig3: 0x1F4B38 (a player's character set): an actor (cid 0x33) that becomes player 0's character while no world
    // change is under way (0x25AE28) is the game's value (0x1856E0(GAME, 0, its oid): GAME +0x10), which the next world
    // start's player selection takes (0x25B9C0, transition.cpp). SLY3_NOPLAYERWRITE=1: only a task's start sets it.
    if (plo && FCidDerivedFrom(plo->Cid(), S3CID(0x34)) && !g_transition.fPending && !FDebugPandaPilot3(plo) && !std::getenv("SLY3_NOPLAYERWRITE"))
        g_gametasks3.aoidPlayer[0] = plo->oid;
    // 0x194F70(psw, 0, 0, 0): the tracked interaction targets dropped (R58: the safe house's door kept the previous
    // player's aura, e.g. Murray's emblem with Bentley at the door, because it stayed tracked across the switch)
    DropJtTrack();
    // TODO: 0x1C48C0 (SW +0x4778's followers, put on the new player: registered by the splice method 0x105AF0 ->
    // 0x1594D8 -> 0x1C4848, not bound; no script was seen calling it)
}

// orig: 0x001C4A60 (the forced player object SW +0x3F00: the world's EOPID 928 (id 0x22), its getter 0x1C4A48
// EOPID 927; cleared by 0x2102A0): the old and the new effective ones told (vt slot 78)
void SetPoForced(SW* psw, LO* plo)
{
    LO* pold = PloPoCurrent(psw);
    LO* pnew = plo ? plo : s_ploCur;
    if (pold != pnew)
    {
        if (pold) SetCmFocusObject(pold, false);  // vt slot 78 (0)
        s_ploOverride = plo;
        if (pnew) SetCmFocusObject(pnew, true);   // vt slot 78 (1)
        return;
    }
    s_ploOverride = plo;
}

// orig: 0x001C4080 (the control state; -1 without a controller state)
int NPoEnabled(const LO* plo)
{
    auto it = s_mppodata.find(const_cast<LO*>(plo));
    return it == s_mppodata.end() || !it->second.ppadctl ? -1 : it->second.ppadctl->nControl;
}

// orig: 0x001C3ED8 (vt slot 79 of the POs; the controller state made on first use, up to 16 objects)
void EnablePo(SW* psw, LO* plo, int n)
{
    if (std::getenv("SLY2N_POPRINT")) std::printf("po enable: %d %d (was %d)\n", plo ? plo->oid : -1, n, NPoEnabled(plo));
    if (std::getenv("SLY2N_POBT") && n == 1)  // (debug: who enables a player)
    {
        void* a[12];
        const int c = backtrace(a, 12);
        std::fflush(stdout);
        backtrace_symbols_fd(a, c, 1);
    }
    if (n != NPoEnabled(plo))
    {
        PODATA& pd = s_mppodata[plo];
        if (!pd.ppadctl)
        {
            if (s_apo.size() >= 16) return;
            s_apo.push_back(plo);
            auto ppc = std::make_unique<PADCTL>();  // 0x1C4280: cleared, no state, on the list
            ClearPadctl(ppc.get());
            ppc->plo = plo;
            ppc->nControl = -1;
            pd.ppadctl = ppc.get();
            s_lpadctl.push_back(std::move(ppc));
        }
        if (n == 1)
        {
            if (plo != s_ploCur)
            {
                if (s_ploCur) EnablePo(psw, s_ploCur, 0);  // (vt slot 79 (0))
                SetPoCurrent(psw, plo);
            }
        }
        else if (n == 0 || n == -1)
        {
            if (plo == s_ploCur) SetPoCurrent(psw, nullptr);
        }
        SetPadctlControl(pd.ppadctl, n);
    }
    // the hack ship's vt slot 83 (orig3 0x19BE90): after the PO's enable, its state (1 with the pad, else 0; hack3.cpp)
    if (FHackShip3(plo)) EnableHackShip3(plo, n);
    // the safe house's slot 79 (0x1D7418): its state with it
    // (Sly 3's safe house (class 0x45): its vt slot 83 0x213390 after 0x1F4548: shown (1) with a player's pad, else left)
    if (plo->pcls && (plo->pcls->PfnOrig(79) == 0x1D7418 || FCidDerivedFrom(plo->Cid(), S3CID(0x46))) && (n == 0 || n == 1)) SetSafeHouseState(psw, plo, n);
    // the actors' slot 79 (0x1406E8, every caller here is the original's vt slot 79): after 0x1C3ED8 the pursued
    // record's mode (0x1F82B8: 0 = the guards place themselves by the camera's heading while it is the player, else
    // -1) and, when it takes the pad, its job list cleared (0x1EECD0)
    if (plo->pcls && plo->pcls->PfnOrig(79) == 0x1406E8)
    {
        PtargetrecOf(plo)->nMode = n == 1 ? 0 : -1;
        if (n == 1)
            if (ACTOR* pa = PactorFromLo(plo)) ClearJobs(pa);
    }
    // Sly 3's RC car (class 0x55, vt slot 83 0x207E18): the pad's drive (mode 1) while it has the pad, else idle
    if (FIsRcCar3(plo) && (n == 0 || n == 1)) OnRcCarEnable3(plo, n);
    // Sly 3's rowboat (class 0x53, vt slot 83 0x20F738, game/rowboat3.h): rowed while it has the pad, else idle
    if (FRowboat3(plo) && (n == 0 || n == 1)) OnRowboatEnable3(plo, n);
    // Sly 3's ships (class 0x58, vt slot 83 0x2147B0, game/ship3.h): a pad sails it, released: idle
    if (FShip3(plo) && (n == 0 || n == 1)) OnShipEnable3(plo, n == 1 ? 0 : -1);
    // Sly 3's swimmer (class 0x57, vt slot 83 0x26C8F8, game/diver3.cpp): swimming while it has the pad, else off
    void OnDiverEnable3(LO* plo, int n);
    if (plo->pcls && FCidDerivedFrom(plo->Cid(), 0x57) && (n == 0 || n == 1)) OnDiverEnable3(plo, n);
}

int CpoRegistered() { return static_cast<int>(s_apo.size()); }
const std::vector<LO*>& AploRegistered() { return s_apo; }

namespace
{
// orig 0x001D72A8 (the safe house's vt slot 16): left / right through its allowed states; a state's button
// (option 1338: {state, buttons, target}) opens the shop (0x378: 0x1DC260(0x3DA150, 0)) or starts the target's
// script (0x1DFD58, scpt.cpp)
void UpdateSafeHouse(LO* plo)
{
    if (PFNUPDATE pfn = PfnUpdateOrig(0x1F36E0)) pfn(plo);
    auto it = s_mpsh.find(plo);
    if (it == s_mpsh.end()) return;
    SAFEHOUSE& sh = it->second;
    if (static const bool s_fDbg = std::getenv("SLY3_SHDBG") != nullptr; s_fDbg)
    {
        static int s_c = 0;
        if (s_c++ % 60 == 0)
        {
            std::printf("shdbg: state %d sma %p cur %d opts", sh.nState, (void*)sh.psma, sh.psma ? OidSmaCur(sh.psma) : -9);
            for (const OPT& o : plo->aopt) { std::printf(" [%d:", o.eopid); for (const OPTVAL& v : o.aval) std::printf(" %d", v.n); std::printf("]"); }
            std::printf("\n");
        }
    }
    if (sh.nState != 1 || !sh.psma) return;
    if (FShopShown() || FMenuShown()) return;   // (0x14FD50: the camera's own; the shop / menus take the pad)
    if (const int n = NStepLeftRight())
    {
        StepSafeHouse(plo, sh, n);
        return;
    }
    const OID oidCur = OidSmaCur(sh.psma);
    static OID s_oidLast = -2;
    if (std::getenv("SLY2_HUDDBG") && oidCur != s_oidLast)
    {
        s_oidLast = oidCur;
        std::printf("safe house: state %d (goal %d) dt %.4f factors", oidCur, OidSmaGoal(sh.psma), g_clock.dt);
        for (float g : g_clock.af) std::printf(" %g", g);
        std::printf("\n");
    }
    for (const OPT& o : plo->aopt)
    {
        if (o.eopid != S3EOPID(1338) || o.aval.size() < 3) continue;
        if (o.aval[0].n != oidCur) continue;
        // orig3 0x2136A0 (the option's setter; KR 0x214220 stores Circle for every action, whatever the world names)
        if (!GrfbtnTakePressed(FCircleConfirms() ? BtnMenuConfirm() : uint32_t(o.aval[1].n))) continue;
        const OID oidTarget = o.aval[2].n;
        if (oidTarget == -1) continue;
        if (oidTarget == 0x429 || oidTarget == 0x378) SetShopPage(0);   // (Sly 3's ThiefNet 0x429 = 1065; Sly 2's 0x378)
        else
        {
            // the target found from the safe house (0x15E938 kind 4), a script started (0x1DFD58: scpt.cpp)
            LO* pscpt = g_splicegame.pfnFindObject ? dynamic_cast<LO*>(g_splicegame.pfnFindObject(4, static_cast<SYMID>(oidTarget), plo, nullptr)) : nullptr;
            if (!pscpt) continue;
            if (std::getenv("SLY2N_POPRINT")) std::printf("safe house %d: action %d (state %d)\n", plo->oid, oidTarget, oidCur);
            // (Sly 3 0x213250: 0x225EE8(object, 0), the Sly 3 runner: Sly 2's StartScpt runs no Sly 3 SCPT)
            if (FScripts3Active()) StartScptOfLo3(pscpt, nullptr);
            else StartScpt(pscpt, nullptr);
        }
        return;
    }
    // QoL DEVIATION (U33, see RefSetSafeHouseStates): Episode 4's safe house has no action (option 1338) for Murray
    // and no script 27262 (the other hubs' {9, CROSS, 27262}, which starts the exit script 27254 with Murray as in
    // 27264 / 27266 for Sly / Bentley). Do the same here.
    if (sh.fMurrayQol && oidCur == 9 && GrfbtnTakePressed(BtnMenuConfirm()))
    {
        LO* pscpt = PloFindSwObjectByOid(g_psw, 27254);
        LO* plo9 = PloFindSwObjectByOid(g_psw, 9);
        if (pscpt && plo9 && FCidDerivedFrom(pscpt->Cid(), S3CID(0x72))) StartScpt(pscpt, plo9);
    }
}
struct INITSAFEHOUSE
{
    INITSAFEHOUSE()
    {
        RegisterLoUpdate(0x1D72A8, UpdateSafeHouse);
        RegisterObjectMethod(0x10F648, RefSetSafeHouseStates);
    }
} s_initsafehouse;
}  // namespace

void ResetPlanes3();   // game/biplane3.cpp

void ResetPos(SW*)
{
    ResetPlanes3();
    s_mppodata.clear();
    s_lpadctl.clear();
    s_apo.clear();
    s_ploCur = nullptr;
    s_ploOverride = nullptr;
    s_mpsh.clear();
    ResetTurrets();
    ResetVehicles();
    ResetRopes();
}

int FSoIgnoresHit3(LO* plo, int)
{
    const int player = static_cast<int32_t>(plo->U32Field(0, 0x130, 0xFFFFFFFFu));
    return plo->U32Field(0, 0x180, 0) != 0 || FActorHitsPaused3(player);
}
NATIVEFN3(0x1F42E8, FSoIgnoresHit3);

namespace
{
// (Sly 3's SO health, below: the plain SOs only)
bool FPlainSo(const LO* plo) { return plo && FCidDerivedFrom(plo->Cid(), sly3::CID_SO) && !FCidDerivedFrom(plo->Cid(), sly3::CID_PO); }
int NOfRef(const CRef& ref) { return ref.m_tagk == TAGK_F32 ? static_cast<int>(ref.m_g) : ref.m_n; }
// the field as set at run time, else the world's option (the loader keeps it as an OPT), else 0 (InitLo 0x1F3B50 sets none)
int NSoHealthField(const LO* plo, uint32_t ib, int eopid)
{
    constexpr uint32_t UNSET = 0x80000000u;
    if (const uint32_t u = plo->U32Field(0, ib, UNSET); u != UNSET) return static_cast<int32_t>(u);
    for (const OPT& opt : plo->aopt)
        if (opt.eopid == eopid && !opt.aval.empty()) return NOfRef(RefFromOptionValue(opt.aval[0]));
    return 0;
}
void SetSoHealth(LO* plo, int n)   // orig3: 0x1F43D0 (clamped to 0..max)
{
    n = std::max(std::min(n, NSoHealthField(plo, 0x170, 937)), 0);
    plo->SetField(0, 0x16C, static_cast<uint32_t>(n));
}

struct INITPOSETTERS
{
    INITPOSETTERS()
    {
        // EOPID 884 (id 806): vt slot 79 (the enable), its getter 0x1C4080
        RegisterObjectSetter(884, [](LO* plo, const CRef& ref) {
            EnablePo(g_psw, plo, ref.m_tagk == TAGK_Bool ? ref.m_bool : ref.m_n);
        });
        RegisterObjectGetter(884, [](LO* plo) {
            CRef r;
            r.SetS32(NPoEnabled(plo));
            return r;
        });
        // EOPID 888 (option 810, field +0x150): the controller state (a class 0x89 object; null before control)
        RegisterObjectGetter(888, [](LO* plo) {
            CRef r;
            const PODATA* ppd = PpodataFromLo(plo);
            r.SetBasic(ppd ? ppd->ppadctl : nullptr);
            return r;
        });
        // orig: 0x00200598 / 0x001FFD98 (set/get of EOPID 889, option 811: the PO's +0x154 forced buttons).
        // SCPT 1690's sym6 forces R1 (8); the 152651 event in 1697 / 1712 clears it again.
        RegisterObjectSetter(889, [](LO* plo, const CRef& ref) {
            if (PODATA* ppd = PpodataFromLo(plo))
            {
                ppd->grfbtnForced = static_cast<uint32_t>(ref.m_tagk == TAGK_Bool ? ref.m_bool : ref.m_n);
                plo->SetField(0, 0x154, ppd->grfbtnForced);
            }
        });
        RegisterObjectGetter(889, [](LO* plo) {
            CRef r;
            const PODATA* ppd = PpodataFromLo(plo);
            r.SetS32(ppd ? static_cast<int32_t>(ppd->grfbtnForced) : 0);
            return r;
        });
        // orig3: 0x1F4900 (Sly 3 EOPID 942, the SO's option 943): a new class 0xBB object over the owner (po.h PADWRAP3)
        RegisterObjectGetter3(942, [](LO* plo) {
            auto pw = std::make_shared<PADWRAP3>();
            pw->plo = plo;
            CRef r;
            r.SetOwnedBasic(std::move(pw));
            return r;
        });
        // The script's SO hit filter calls virtual slot 80. The Canal Chase checks it before deducting boat health.
        RegisterObjectMethod3(0x10A598, [](LO* plo, const std::vector<CRef>& a) {
            const int kind = a.empty() ? 0 : a.front().RefCoerceS32().m_n;
            using PFN = int (*)(LO*, int);
            const auto pfn = plo && plo->pcls ? reinterpret_cast<PFN>(PvNativeFn(FN3_TAG | plo->pcls->PfnOrig3(80))) : nullptr;
            CRef r;
            r.SetBool(pfn && pfn(plo, kind));
            return r;
        });
        // Sly 3's SO health: EOPID 937 (option 939) the maximum +0x170 (getter 0x1F43F0, setter 0x1F43F8: then the health
        // set again, clamped), EOPID 938 (option 940) the health +0x16C (getter 0x1F43C8, setter 0x1F43D0: clamped to
        // 0..max). E.g. v_canal's police boat SO 2003 (the reference: 100 / 100 at the chase's start, less per hit): its
        // splice (block 139806) refills it at the start and sinks the boat at 0. Natively only for the plain SOs (the
        // POs, actors and guards keep their health in their own code: unchanged, no value).
        // (s3-ai) A guard's (Carmelita's too: the turf war's alarm waits for her 940 > 0) are its n338 / n33C (guardstart.cpp)
        RegisterObjectGetter3(937, [](LO* plo) {
            CRef r;
            if (int n; FHackHp3(plo, true, &n)) r.SetS32(n);  // (s3-hack: the hack objects' record, hack3.cpp)
            else if (FPlainSo(plo)) r.SetS32(NSoHealthField(plo, 0x170, 937));
            else if (const GUARD* pg = PguardFromLo(plo)) r.SetS32(pg->n338);
            return r;
        });
        RegisterObjectGetter3(938, [](LO* plo) {
            CRef r;
            if (int n; FHackHp3(plo, false, &n)) r.SetS32(n);
            else if (FPlainSo(plo)) r.SetS32(NSoHealthField(plo, 0x16C, 938));
            else if (const GUARD* pg = PguardFromLo(plo)) r.SetS32(pg->n33C);
            // (s3-split) an actor's (Sly's: Cops and Robbers' job 2409 scores Carmelita on a hit when his 940 is out) is its
            // damage counter (damage.cpp: Sly's the save's health)
            else if (ACTOR* pa = PactorFromLo(plo); pa && DmgCounterOf(pa)) r.SetS32(*DmgCounterOf(pa));
            return r;
        });
        RegisterObjectSetter3(938, [](LO* plo, const CRef& ref) {   // orig3: 0x1F43D0
            // (s3-hack: a hack object's, e.g. Ep3's windmill job refilling the ship at each hack's activation)
            if (FSetHackHp3(plo, false, NOfRef(ref))) return;
            if (GUARD* pg = PguardFromLo(plo)) pg->n33C = std::max(std::min(NOfRef(ref), pg->n338), 0);
            // The ship scripts clear the player's SO field. The actor's saved damage counter is separate.
            else if (FIsLoDerivedFrom(plo, sly3::CID_SO)) SetSoHealth(plo, NOfRef(ref));
        });
        RegisterObjectSetter3(937, [](LO* plo, const CRef& ref) {   // orig3: 0x1F43F8
            if (FSetHackHp3(plo, true, NOfRef(ref))) return;
            if (GUARD* pg = !FPlainSo(plo) ? PguardFromLo(plo) : nullptr)
            {
                pg->n338 = NOfRef(ref);
                pg->n33C = std::max(std::min(pg->n33C, pg->n338), 0);
                return;
            }
            if (!FPlainSo(plo)) return;
            plo->SetField(0, 0x170, static_cast<uint32_t>(NOfRef(ref)));
            SetSoHealth(plo, NSoHealthField(plo, 0x16C, 938));
        });
    }
} s_initposetters;

// the owner's controller state (its +0x134; null: the empty interface 0x36E6D0)
PADCTL* PpadctlOfOwner(const PADWRAP3* pw)
{
    if (!pw || !pw->plo) return nullptr;
    auto it = s_mppodata.find(pw->plo);
    return it == s_mppodata.end() ? nullptr : it->second.ppadctl;
}
}

CRef RefPadwrap3Option(int bifk, PADWRAP3* pw, int eopid)
{
    CRef r;
    // (debug: SLY3_PADPRINT=1: the pad object's options asked, its owner and whether it has a controller state)
    if (static const bool s_f = std::getenv("SLY3_PADPRINT") != nullptr; s_f)
    {
        const PADCTL* ppc = PpadctlOfOwner(pw);
        std::printf("pad3: EOPID %d of %d (bif %d): padctl %s control %d buttons 0x%X x %.2f paused %d joy 0x%X\n", eopid, pw && pw->plo ? pw->plo->oid : -1,
                    bifk, ppc ? "yes" : "no", ppc ? ppc->nControl : -2, ppc ? ppc->grfbtn : 0, ppc ? ppc->x : 0.0f, g_gamepause.c78, g_joyps2.grfbtn);
    }
    if (bifk != 111) return r;
    if (eopid >= 1081 && eopid <= 1086)
    {
        // orig3: 0x2B58D8 + the descriptor's offset: INPUT_INTERFACE_DATA {leftX, leftY, leftAmount, rightX, rightY,
        // rightAmount} = the PADCTL's x, y, uJoy, x2, y2, uJoy2
        const PADCTL* ppc = PpadctlOfOwner(pw);
        const float ag[] = {ppc ? ppc->x : 0.0f, ppc ? ppc->y : 0.0f, ppc ? ppc->uJoy : 0.0f,
                            ppc ? ppc->x2 : 0.0f, ppc ? ppc->y2 : 0.0f, ppc ? ppc->uJoy2 : 0.0f};
        r.SetF32(ag[eopid - 1081]);
        return r;
    }
    if (eopid == 1087 || eopid == 1088)
    {
        auto pm = std::make_shared<CMethod>();
        pm->m_pbasic = pw;
        if (eopid == 1087)
        {
            // orig3: 0x10B400 (int mask, float dt) -> 0x1A7A80: the buttons pressed within dt, taken
            pm->m_crefReq = 2;
            pm->m_pfnthunk = [](BASIC* pb, int c, CRef* a) {
                CRef rr;
                PADCTL* ppc = PpadctlOfOwner(static_cast<PADWRAP3*>(pb));
                const uint32_t grf = c > 0 ? uint32_t(a[0].RefCoerceS32().m_n) : 0;
                const float dt = c > 1 ? a[1].GAsFloat() : 0.0f;
                rr.SetBool(ppc && GrfPadctlTakePressed(ppc, grf, dt) != 0);
                return rr;
            };
        }
        else
        {
            // orig3: 0x10B4C8 (int mask): the interface's +0x18 (the buttons down) & mask
            pm->m_crefReq = 1;
            pm->m_pfnthunk = [](BASIC* pb, int c, CRef* a) {
                CRef rr;
                const PADCTL* ppc = PpadctlOfOwner(static_cast<PADWRAP3*>(pb));
                rr.SetBool(ppc && c > 0 && (ppc->grfbtn & uint32_t(a[0].RefCoerceS32().m_n)) != 0);
                return rr;
            };
        }
        r.SetMethod(pm);
    }
    return r;
}

namespace
{
// orig 0x001C3ED8 as the POs' vt slot 79 (e.g. SCPT command 0x07: the boot world's title makes SO 150643 the player,
// so the title's camera follows it and the gauge has no actor)
void EnablePoVt(LO* plo, int n) { EnablePo(g_psw, plo, n); }
NATIVEFN(0x1C3ED8, EnablePoVt);
}

// (PC, splitscreen3.h)
void EnablePoExtra3(SW* psw, LO* plo)
{
    (void)psw;
    if (!plo || plo == s_ploCur) return;
    PODATA& pd = s_mppodata[plo];
    if (!pd.ppadctl)
    {
        if (s_apo.size() >= 16) return;
        s_apo.push_back(plo);
        auto ppc = std::make_unique<PADCTL>();
        ClearPadctl(ppc.get());
        ppc->plo = plo;
        ppc->nControl = -1;
        pd.ppadctl = ppc.get();
        s_lpadctl.push_back(std::move(ppc));
    }
    SetPadctlControl(pd.ppadctl, 1);
}

// Debug (F6, temporary): every character selectable at the safe house from now on (the states of its option 1339
// stay allowed whatever the hub's script gives). Returns the safe houses changed in this world.
int UnlockSafeHouseCharacters(SW* psw)
{
    s_fAllCharacters = true;
    int c = 0;
    if (!psw) return 0;
    for (LO* plo : AploOfClass(psw, S3CID(0x46)))
    {
        SAFEHOUSE& sh = s_mpsh[plo];
        if (!sh.fAllowedSet) continue;   // (still the option's full list)
        for (OID oid : AoidOptionStates(plo))
            if (std::find(sh.aoidAllowed.begin(), sh.aoidAllowed.end(), oid) == sh.aoidAllowed.end()) sh.aoidAllowed.push_back(oid);
        ++c;
    }
    return c;
}

// (debug harness, autoplay.cpp: the safe house's shown state (its machine's current state oid: 7 Sly, 8 Bentley,
// 9 Murray, 10 ThiefNet) and whether it may show that one; -1 when the object is no safe house)
int OidSafeHouseShown(const LO* plo, std::vector<OID>* paoidAllowed)
{
    auto it = s_mpsh.find(plo);
    if (it == s_mpsh.end() || !it->second.psma) return -1;
    if (paoidAllowed) *paoidAllowed = AoidAllowed(plo);
    return OidSmaCur(it->second.psma);
}

// (Sly 3) a plain SO's hit points (orig3 0x1F43C8 / 0x1F43F0 / 0x1F43D0: +0x16C, its maximum +0x170, clamped to 0..max)
int NSoHealth3(const LO* plo) { return plo ? NSoHealthField(plo, 0x16C, 938) : 0; }
int NSoHealthMax3(const LO* plo) { return plo ? NSoHealthField(plo, 0x170, 937) : 0; }
void SetSoHealth3(LO* plo, int n)
{
    if (plo) SetSoHealth(plo, n);
}
