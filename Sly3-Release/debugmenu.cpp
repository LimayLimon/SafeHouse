// See debugmenu.h. PC debug tools, not the original game: the actions call the game's own
// functions (the world transition 0x210990, the task start 0x1651D8, the players' enable vt slot 79, the actors'
// teleport slot 38, F9's job end, F6 / F7) and never write the save themselves except where marked "[save]".
#include "debugmenu.h"
#include "pcguest3.h"
#include "game/sly3.h"
#include "game/guru3.h"
#include "game/trigger3.h"
#include "update.h"
#include "cheat.h"
#include "debugphys.h"
#include "actioninput.h"
#include "region.h"
#include "regionids.h"

#include "activate.h"
#include "actor.h"
#include "brx.h"
#include "clock.h"
#include "sound.h"
#include <random>
#include "cls.h"
#include "cm.h"
#include "cplcy.h"
#include "cmworld.h"
#include "display.h"
#include "frontend.h"
#include "gl.h"
#include "hud.h"
#include "screenobj.h"
#include "sm.h"
#include <array>
#include <initializer_list>
#include <cstdint>
#include "joy.h"
#include "lo.h"
#include "menu.h"
#include "pcinput.h"
#include "pccharacter.h"
#include "aicarm3.h"
#include "airide3.h"
#include "guard.h"
#include "damage.h"
#include "detect.h"
#include "glob.h"
#include "asega.h"
#include "smrun.h"
#include "aijobs.h"
#include "aipursuit.h"
#include "animfind.h"
#include "gauge3.h"
#include "splitscreen3.h"
#include "game/task3.h"
#include "game/scptgame3.h"
#include "pcrc.h"
#include "pcloader.h"
#include "enhancedloader3.h"
#include "promptglyph.h"
#include "render.h"
#include "po.h"
#include "savedata.h"
#include "screenrt.h"
#include "screen3.h"
#include "skipcut.h"
#include "sly.h"
#include "so.h"
#include "step.h"
#include "sw.h"
#include "task.h"
#include "transition.h"
#include "vtnative.h"
#include "worldaccess.h"

#include "sly2_version.h"

#ifndef GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_NONE
#endif
#include <GLFW/glfw3.h>

#include "../platform/controller_family.h"
#include "../platform/debug_freeze.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

extern int g_frameJoy;   // joy.cpp (the step's frame)
bool g_fDebugFreeCam = false;
bool g_fDebugInfinite = false;

const char* PchzPortVersion() { return SLY2_PORT_VERSION; }

std::string StrLocalized(const SW* psw, int id);   // splayer.cpp
float DxTextUi(const FONTBRX& fontBase, const FONTBRX* pfontOther, const std::string& text, float k88);   // splayer.cpp
void DebugUnlockAll(SW* psw);                      // game.cpp (F6)
extern std::unordered_map<int, int> g_mpoidiwrecTask;   // autoplay.cpp / brx.cpp: a filtered-out task's first world

namespace
{
// ------------------------------------------------------------ state
enum PAGEK { PK_Root, PK_Cheats, PK_Episodes, PK_Worlds, PK_Character, PK_Teleport, PK_Jobs, PK_JobList, PK_Player, PK_Speed, PK_Display,
             PK_FreeCam, PK_Extras, PK_ExtrasChars, PK_ExtrasSly, PK_ExtrasCarm, PK_ExtrasGuardEps, PK_ExtrasGuards, PK_ExtrasBosses, PK_EnhancedCarm, PK_CarmLab, PK_CarmLabList, PK_CarmLabFavorites, PK_FreeRoamSplit, PK_AiPopulation };
struct PAGE
{
    PAGEK pagek = PK_Root;
    int arg = 0;
    int isel = 0, itop = 0;
};
struct ITEM
{
    std::string label;
    std::string value;          // shown after the label (a toggle's state, "(current)")
    bool fSave = false;         // changes the save (marked "[save]")
    bool fDim = false;          // informational / not available
    std::function<void()> pfn;  // null: nothing to do
    std::function<void(int)> pfnAdjust;   // a slider: left / right step it (-1 / +1) instead of paging
};

bool s_fOpen = false;
std::vector<PAGE> s_apage;
std::vector<std::function<void(SW*)>> s_apfnDeferred;   // run by the next world step (UpdateDebugTools)
SW* s_psw = nullptr;

// input (the step's buttons before the filter, the window's left stick)
uint16_t s_grfRaw = 0, s_grfRawPrev = 0, s_grfMenuPrev = 0, s_grfMaskRelease = 0;
float s_xStick = 0, s_yStick = 0, s_xStickRight = 0, s_yStickRight = 0;
bool s_fF10Prev = false, s_fF11Prev = false;
int s_dirHeld = 0, s_cframeHeld = 0;
double s_xMousePrev = -1, s_yMousePrev = -1;
std::string s_strStatus;   // the last action's result, under the list
int s_cframeStatus = 0;

// tools
bool s_fHudHidden = false;
bool s_fPerf = false;
bool s_fNoclipWant = false;
float s_rSpeed = 1.0f;
// the Free Camera page's freeze camera and the time keys (platform/debug_freeze.h)
using cane::debugmenu::Freeze;
Freeze s_freeze = Freeze::Off;
bool s_fFreezeHave = false;    // (the frozen view taken: at the first frame drawn after it was chosen)
CAMERA s_camFrozen;
cane::debugmenu::FollowAim s_aimFollow;
uint32_t s_serialFreeze = 0;   // (the world it was chosen in: a new world turns it off)
bool s_fTimeFrozen = false;
cane::debugmenu::Note s_note;  // (the short note after a key)
bool s_fF1Prev = false, s_fF8Prev = false;
int s_carmJumpTimeMode = 2;
const char* PchzCarmJumpTimeMode() { return s_carmJumpTimeMode==2 ? "Pause (0%)" : s_carmJumpTimeMode==1 ? "Slow (10%)" : "Normal (100%)"; }
LO* s_ploNoclip = nullptr;
uint32_t s_serialNoclip = 0;
glm::vec3 s_posNoclip(0.0f);   // the noclip's point: the actor's teleport point (its record less its base offset)
float s_radNoclip = 0.0f;
int s_f1044Saved = 0;          // (the actor's "camera target fixed" flag before the noclip)

constexpr int CROW_SHOWN = 12;

void Status(const std::string& s)
{
    s_strStatus = s;
    s_cframeStatus = 240;
    std::printf("debug menu: %s\n", s.c_str());
}

bool FCanOpen()
{
    return s_psw && !g_transition.fPending && g_transition.wipes == WIPES_Idle && !FSkipCutFastForward();
}

void Open()
{
    s_fOpen = true;
    s_apage.assign(1, PAGE{});
    g_fDebugFreeCam = false;   // (the free camera takes the window's input: the menu needs it)
    s_grfMenuPrev = s_grfRaw;  // (the keys that opened it are no presses for the menu)
    s_xMousePrev = s_yMousePrev = -1;
}

void Close()
{
    s_fOpen = false;
    s_apage.clear();
    s_grfMaskRelease = s_grfRaw;   // (whatever is held now reaches the game only once released and pressed again)
}

void Push(PAGEK pagek, int arg = 0)
{
    PAGE p;
    p.pagek = pagek;
    p.arg = arg;
    s_apage.push_back(p);
}

void Defer(std::function<void(SW*)> pfn, bool fClose = true)
{
    s_apfnDeferred.push_back(std::move(pfn));
    if (fClose) Close();
}

std::string StrOnOff(bool f) { return f ? "On" : "Off"; }

// ------------------------------------------------------------ the free camera, the freeze camera, the time
std::string StrOnOffFc(bool f) { return f ? "On" : "Off"; }

void SetFreeCam(bool fOn)
{
    if (fOn == g_fDebugFreeCam) return;
    g_fDebugFreeCam = fOn;
    // (the free camera starts from the picture: a frozen view too, which it replaces)
    if (fOn && s_freeze != Freeze::Off) s_freeze = Freeze::Off;
    s_note.show(std::string("Free Camera: ") + StrOnOffFc(fOn));
}

void SetFreeze(Freeze freeze)
{
    // (from Off: the view now drawn is the one kept, game.cpp's next frame (ApplyDebugFreezeCam); Fixed <-> Follow
    // keep the place taken)
    if (s_freeze == Freeze::Off || freeze == Freeze::Off) s_fFreezeHave = false;
    if (s_freeze == Freeze::Off) s_serialFreeze = g_psw ? g_psw->serial : 0;
    s_freeze = freeze;
    s_note.show(std::string("Freeze Camera: ") + cane::debugmenu::freezeName(freeze));
}

bool FCanFreezeTime() { return !g_transition.fPending && g_transition.wipes == WIPES_Idle; }

void SetTimeFrozen(bool fFrozen)
{
    if (fFrozen && !FCanFreezeTime()) return;
    s_fTimeFrozen = fFrozen;
    s_note.show(fFrozen ? "Time frozen" : "Time: " + cane::debugmenu::strSpeed(s_rSpeed));
}

void SetSpeed(float r)
{
    s_rSpeed = r;
    s_fTimeFrozen = false;
    s_note.show("Speed " + cane::debugmenu::strSpeed(r));
}

// The game's camera is its own (a cutscene, a conversation's or a scripted camera, the binocucom, the rides and the
// hacking games): the frozen view waits (cplcy.h: the follow policy of the zones and the default one are the gameplay's)
bool FFreezeWaits()
{
    if (FCutsceneActive()) return true;
    const CPLCY* pcplcy = g_cm.ccpr > 0 ? g_cm.acpr[0].pcplcy : nullptr;
    return pcplcy && pcplcy != &g_cmpolicies.cpfollow && pcplcy != &g_cmpolicies.cpdefault;
}

// The existing debug-menu branch in game.cpp skips UpdateSw and the game clock.
// A tactical pause uses that branch without opening or drawing the debug menu.
bool FCarmTacticalAllowed() {
    return g_pcinput.fDebugKeys&&!s_fOpen&&!s_fTimeFrozen&&!g_fDebugFreeCam&&
        s_freeze==Freeze::Off&&!s_ploNoclip&&!s_fNoclipWant&&FCanFreezeTime()&&!FFreezeWaits();
}
bool FCarmTacticalPause() {
    return s_carmJumpTimeMode==2&&FCarmTacticalAllowed()&&FPcCarmContextHoldReady();
}
CMJOY s_carmPauseCameraJoy;
const CMJOY* PcarmPauseCameraJoy() { return &s_carmPauseCameraJoy; }
float DtCarmPauseCamera() { return 1.f/60.f; }
void UpdateCarmPauseCamera() {
    // Only the normal follow/default policies may be driven while the world is frozen.
    if(FFreezeWaits()||std::hypot(s_xStickRight,s_yStickRight)<0.15f) return;
    s_carmPauseCameraJoy=CMJOY{};
    s_carmPauseCameraJoy.x2=s_xStickRight;
    s_carmPauseCameraJoy.y2=s_yStickRight;
    s_carmPauseCameraJoy.uDeflect2=std::min(1.f,std::hypot(s_xStickRight,s_yStickRight));
    const auto oldJoy=g_cmworld.pfnPjoy;
    const auto oldDt=g_cmworld.pfnDt, oldReal=g_cmworld.pfnDtReal;
    g_cmworld.pfnPjoy=PcarmPauseCameraJoy;
    g_cmworld.pfnDt=DtCarmPauseCamera;
    g_cmworld.pfnDtReal=DtCarmPauseCamera;
    UpdateCm(&g_cm);
    g_cmworld.pfnPjoy=oldJoy;g_cmworld.pfnDt=oldDt;g_cmworld.pfnDtReal=oldReal;
}

// Debug-only native NPC clone; one instance per live world. No persistent progress or asset files.
struct ENHANCEDCARM
{
    SW* world = nullptr;
    uint32_t serial = 0;
    LO* source = nullptr;
    LO* copy = nullptr;
    LO* previous = nullptr;
    LO* gauge = nullptr;
    bool active = false;
    bool preparing = false;
    bool previousInWorld = false;
    int verifyFrames = 0;
    bool light = false; // body first: do not activate experimental effect groups by default
    int lightGroups = 0;
    std::string status = "Off";
} s_enhCarm;
bool s_enhCarmPending=false;

bool FEnhLive(SW* psw, const LO* p)
{
    if (!psw || !p) return false;
    for (const auto& up : psw->aploAll) if (up.get() == p) return true;
    return false;
}

void SyncEnhancedWorld(SW* psw)
{
    if (psw != s_enhCarm.world || (psw && psw->serial != s_enhCarm.serial))
    {
        s_enhCarmPending=false;
        const bool light = s_enhCarm.light;
        s_enhCarm = ENHANCEDCARM{};
        s_enhCarm.light = light;
        s_enhCarm.world = psw;
        s_enhCarm.serial = psw ? psw->serial : 0;
    }
}

bool FEnhancedFreeRoam(SW* psw, bool allowSplit = false)
{
    return psw && g_pcinput.fDebugKeys && (!split3::FActive() || (allowSplit && split3::FFreeRoam())) && !g_transition.fPending &&
        g_transition.wipes == WIPES_Idle && !FCutsceneActive() && !g_tasks3.pjobCur &&
        !g_tasks3.ptaskActive && !s_ploNoclip && !s_fNoclipWant && !g_fDebugFreeCam;
}

// Free-roam-only reversible population controls. Guard templates and removed/dead
// actors are not added on toggle: restore only an instance this tool hid itself.
enum AI_POP_KIND { AI_Carmelita, AI_Swarmers, AI_Guards, AI_PopCount, AI_None };
std::array<bool, AI_PopCount> s_aiOn = {true, true, true};
bool s_aiGlobalAggro = false;
struct AI_HIDDEN
{
    LO* plo;
    uint64_t nAdd;
    OID oidInstance;
    LO* ns;
    LO* nsRow;
    LO* rowOwner;
    LO* parent;
    AI_POP_KIND kind;
    int hp;
};
std::vector<AI_HIDDEN> s_aiHidden;
uint32_t s_aiSerial = 0;

bool FAiHub(SW* psw)
{
    const auto& worlds = AwrecWorlds();
    const int iw = g_transition.iwrecCur;
    return psw && iw >= 0 && size_t(iw) < worlds.size() && worlds[size_t(iw)].fMain &&
           (!split3::FActive() || split3::FFreeRoam()) &&
           !g_transition.fPending && g_transition.wipes == WIPES_Idle &&
           !FCutsceneActive() && !g_tasks3.pjobCur && !g_tasks3.ptaskActive;
}

// fSpareNs describes the original allocation, not whether an instance is
// currently attached! Track the actual owner of the row while a guard is hidden.
LO* PloAiRowOwner(SW* psw, const LO* p)
{
    const LO* node = p ? p->ploNsRow : nullptr;
    if (!node) return nullptr;
    auto ownerIn = [&](const WE& we) -> std::pair<bool,LO*> {
        if (we.cloLoaded <= 0) return {false,nullptr};
        const size_t stride = size_t(we.cloLoaded);
        const size_t rows = std::min(we.aploRowOwner.size(),we.aplo.size()/stride);
        const auto row = [&](size_t i) { return we.aplo[i*stride] == node; };
        if (node->iclone >= 0 && size_t(node->iclone) < rows && row(size_t(node->iclone)))
            return {true,we.aploRowOwner[size_t(node->iclone)]};
        for (size_t i=0;i<rows;++i) if (row(i)) return {true,we.aploRowOwner[i]};
        return {false,nullptr};
    };
    for (int i : {node->igrp,node->ichannel})
        if (i>=0 && size_t(i)<psw->awe.size())
            if (auto [found,owner]=ownerIn(psw->awe[size_t(i)]);found) return owner;
    for (const WE& we:psw->awe)
        if (auto [found,owner]=ownerIn(we);found) return owner;
    return nullptr;
}

AI_POP_KIND AiPopulationKind(SW* psw, const LO* p)
{
    if (!p || !FLoGuard(p)) return AI_None;
    if (p->Cid() == sly3::CID_CARMELITA) return AI_Carmelita;
    // Use the owning group as well as the current channel. A proxy may have
    // different channel metadata from its source row.
    auto name = [&](int i) -> std::string {
        return i >= 0 && size_t(i) < psw->awe.size() ? psw->awe[size_t(i)].StrName() : "";
    };
    std::string group = name(p->ichannel) + " " + name(p->igrp);
    if (p->ploNsRow)
        group += " " + name(p->ploNsRow->igrp) + " " + name(p->ploNsRow->ichannel);
    if (group.find("boss") != std::string::npos) return AI_None;
    if (group.find("swarmer") != std::string::npos) return AI_Swarmers;
    return (p->Cid() == sly3::CID_GUARD || p->Cid() == S3CID(0x3A)) ? AI_Guards : AI_None;
}

bool FAiPopulationProtected(SW* psw, LO* p)
{
    if (!p || p == PloPoCurrent(psw) || p == PloPcPuppetPlayer() ||
        p == s_enhCarm.copy || IPlayerCarm3(p) >= 0 ||
        FCarmEnhancedPlayer3(p) || NPoEnabled(p) == 1)
        return true;
    for (int i = 0; i < 2; ++i)
        if (p == split3::PloPlayer(psw, i)) return true;
    if (GUARD* pg = PguardFromLo(p))
        if (PloGuardRider3(pg)) return true;
    return false;
}

int CAiHidden(AI_POP_KIND kind)
{
    return int(std::count_if(s_aiHidden.begin(),s_aiHidden.end(),
        [kind](const AI_HIDDEN& h){return h.kind==kind;}));
}

void UpdateAiPopulation(SW* psw, bool fDebug)
{
    if (!psw) return;
    if (s_aiSerial != psw->serial)
    {
        s_aiSerial = psw->serial;
        s_aiHidden.clear(); // old-world objects no longer exist
    }
    const bool hub = fDebug && FAiHub(psw);
    if (!fDebug || g_tasks3.pjobCur || g_tasks3.ptaskActive ||
        (split3::FActive() && !split3::FFreeRoam()))
        { s_aiOn.fill(true); s_aiGlobalAggro=false; }
    if (g_transition.fPending || g_transition.wipes != WIPES_Idle) return;
    // Restore only the exact placement that this tool removed; a proxy may
    // reuse the same C++ object while the switch is off.
    for (size_t i = 0; i < s_aiHidden.size(); )
    {
        const AI_HIDDEN h = s_aiHidden[i];
        LO* p = h.plo;
        const bool same = p && p->fRemoved && p->nAdd == h.nAdd &&
            p->oidInstance == h.oidInstance && p->ploNs == h.ns &&
            p->ploNsRow == h.nsRow && p->paloParent == h.parent &&
            PloAiRowOwner(psw,p) == h.rowOwner;
        if (!same || !hub || s_aiOn[h.kind] || FAiPopulationProtected(psw, p))
        {
            if (same && p->paloParent && !p->paloParent->fInWorld)
            {
                ++i;
                continue;
            }
            s_aiHidden.erase(s_aiHidden.begin() + i);
            if (same)
            {
                AddLo(psw, p);
                if (p->fInWorld && !p->fRemoved && !FAiPopulationProtected(psw, p))
                    if (GUARD* pg = PguardFromLo(p))
                    {
                        // Only rebuild the job if removal cleared it; don't
                        // replace a surviving native reaction unnecessarily.
                        if (!PjobFind(pg,0x9C)) ResetGuard(p,nullptr);
                        if (pg->n338 > 0) pg->n33C = std::clamp(h.hp,0,pg->n338);
                    }
                std::printf("AI population: restored oid=%d kind=%d\n",p->oid,int(h.kind));
            }
        }
        else ++i;
    }
    if (!hub || std::all_of(s_aiOn.begin(), s_aiOn.end(), [](bool on){ return on; })) return;
    // The activation list alone misses live/inactive objects and some special
    // subclasses. The class index contains ALL native guard instances; flags
    // fInWorld / fRemoved distinguish attached actors from unused templates.
    const std::vector<LO*> actors = AploOfClass(psw, sly3::CID_GUARD);
    for (LO* p : actors)
    {
        if (!p || !p->fInWorld || p->fRemoved) continue;
        const auto kind = AiPopulationKind(psw,p);
        if (kind == AI_None || s_aiOn[kind] || FAiPopulationProtected(psw,p)) continue;
        GUARD* pg = PguardFromLo(p);
        if (pg && (FGuardState(pg,7) || (pg->n338>0 && pg->n33C<=0))) continue;
        const int hp = pg ? pg->n33C : 0;
        AI_HIDDEN record{p,p->nAdd,p->oidInstance,p->ploNs,p->ploNsRow,PloAiRowOwner(psw,p),p->paloParent,kind,hp};
        RemoveLo(psw,p);
        if (p->fRemoved && !p->fInWorld)
        {
            s_aiHidden.push_back(record);
            std::printf("AI population: hidden oid=%d alias=%d cid=0x%X kind=%d pooled=%d owner=%d hp=%d\n",
                p->oid,p->oidInstance,p->Cid(),int(kind),int(p->fSpareNs),
                record.rowOwner ? record.rowOwner->oid : -1,hp);
        }
    }
}

// Optional free-roam encounter. Only local, installed templates; no mission
// is started and no saved task state is changed by the debug command.
struct ENCOUNTER3
{
    uint32_t serial = 0;
    LO* copy = nullptr;
    LO* gauge = nullptr;
    bool active = false;
    bool defeated = false;
    bool deathVoicePending = false;
    int lastVoice = -1;
    float nextVoice = 0.f;
    float nextSong = 0.f;
    bool songWasPlaying = false;
    bool songCooldownPending = false;
    float deathVoiceUntil = 0.f;
    float deathVoiceRetry = 0.f;
    glm::vec3 lastPosition{0.f};
};
ENCOUNTER3 s_encounter;
bool s_encounterAmbientVoices = true;
std::mt19937 s_encounterVoiceRandom(0xE121u);
float TEncounterVoiceInterval()
{
    return std::uniform_real_distribution<float>(20.f,45.f)(s_encounterVoiceRandom);
}
bool FTryEncounterAmbient(ENCOUNTER3& e)
{
    std::array<int,12> ids{1336,1337,1360,1362,1373,1382,1393,1409,1454,1465,1608,1623};
    std::shuffle(ids.begin(),ids.end(),s_encounterVoiceRandom);
    // Last line is tried only if every other local file is unavailable.
    auto last=std::find(ids.begin(),ids.end(),e.lastVoice);
    if(last!=ids.end()) std::iter_swap(last,ids.end()-1);
    for(int id:ids) {
        if(FPlayEncounterVoice3(id,e.copy,nullptr,0)) {
            e.lastVoice=id;
            return true;
        }
    }
    return false;
}
bool FEncounterHub(SW* psw)
{
    return FAiHub(psw) && g_transition.iwrecCur == 3;
}
void SyncEncounter(SW* psw)
{
    if (s_encounter.serial != psw->serial)
    {
        StopEncounterVoice3();
        s_encounter = {};
        s_encounter.serial = psw->serial;
        SetDebugEncounterGauge3(nullptr);
    }
}
bool FEncounterTarget(LO* p)
{
    if (!p || !p->fInWorld || p->fRemoved) return false;
    if (GUARD* pg = PguardFromLo(p)) return pg->n33C > 0;
    if (ACTOR* pa = PactorFromLo(p))
    {
        const int* hp = DmgCounterOf(pa);
        return (!hp || *hp > 0) && pa->nSubDF4 < 8;
    }
    return false;
}
void StopEncounter(SW* psw)
{
    auto& e = s_encounter;
    StopEncounterVoice3();
    e.deathVoicePending = false;
    SetDebugEncounterGauge3(nullptr);
    if (e.gauge && !e.gauge->fRemoved) RemoveLo(psw, e.gauge);
    if (e.copy && !e.copy->fRemoved)
    {
        if (GUARD* pg = PguardFromLo(e.copy)) pg->ploTarget = nullptr;
        RemoveLo(psw, e.copy);
    }
    e.active = false;
    e.defeated = false;
}
LO* PloEncounterTemplate(SW* psw)
{
    LO* candidate = nullptr;
    for (LO* p : AploOfClass(psw, 0x3E))
    {
        if (!p || p->ploCloneOf || p->Cid() != 0x3E) continue;
        auto group = [&](int i) {
            return i >= 0 && size_t(i) < psw->awe.size() &&
                psw->awe[size_t(i)].StrName().find("v_lion_boss") != std::string::npos;
        };
        bool inGroup = group(p->ichannel) || group(p->igrp);
        if (!inGroup)
            for (const WE& we : psw->awe)
                if (we.StrName().find("v_lion_boss") != std::string::npos &&
                    std::find(we.aplo.begin(), we.aplo.end(), p) != we.aplo.end()) { inGroup = true; break; }
        if (!inGroup) continue;
        if (p->fInWorld && !p->fRemoved) continue; // never take the story instance
        if (!candidate || p->oid == 139542) candidate = p;
    }
    return candidate;
}
LO* PloEncounterGaugeTemplate(SW* psw, LO* source)
{
    // The local actor's own authored gauge, not a new icon or bar.
    for (LO* p : AploOfClass(psw, 0xA3))
        if (p && !p->ploCloneOf && FLoInParentChain(p, source)) return p;
    for (const OPT& opt : source->aopt)
        if (opt.eopid == 948 && !opt.aval.empty())
            for (LO* p : AploOfOid(psw, opt.aval[0].n))
                if (p->Cid() == 0xA3 && !p->ploCloneOf) return p;
    // Venice's authored boss-gauge reference; never use a player's gauge.
    for (LO* p : AploOfOid(psw, sly3::OidFromUsa(2421)))
        if (p->Cid() == 0xA3 && !p->ploCloneOf &&
            p != PloGaugeOf3(split3::PloPlayer(psw,0)) &&
            p != PloGaugeOf3(split3::PloPlayer(psw,1))) return p;
    return nullptr;
}
// Independent opt-in profile; neither the encounter's copy nor its voice token is used.
struct GUESTTEST3 {
    unsigned serial=0;
    LO* copy=nullptr;
    LO* previous=nullptr;
    LO* gauge=nullptr;
    bool active=false, tsao=false, ecto=false, baron=false;
    bool pending=false;
    LO* requestedFrom=nullptr;
    LO* copies[4]={};
    LO* gauges[4]={};
    float deathUntil=0.f;
    const char* status="Off";
} s_guestTest;
void SyncGuestTest(SW* psw) {
    if(s_guestTest.serial!=psw->serial){
        EndGuestPlayer3(psw);
        s_guestTest={};s_guestTest.serial=psw->serial;
    }
}
void StopGuestTest(SW* psw,const char* why) {
    SyncGuestTest(psw);
    auto& e=s_guestTest;
    if(e.gauge){if(e.tsao||e.baron)StopScreenObj(e.gauge);else FShowGauge3(e.gauge,false);if(e.gauge->fInWorld)RemoveLo(psw,e.gauge);}
    EndGuestPlayer3(psw);
    if(e.copy&&e.active){
        if(PloPoCurrent(psw)==e.copy||!PloPoCurrent(psw)){
            EnablePo(psw,e.copy,0);
            if(e.previous){
                if(!e.previous->fInWorld)AddLo(psw,e.previous);
                EnablePo(psw,e.previous,1);
                SetPlayer0Character3(psw,e.previous);
                SetGaugePlayer3(e.previous);
                CutCm(&g_cm);
            }
        }
        else if(e.previous&&!e.previous->fInWorld) AddLo(psw,e.previous);
        if(e.copy->fInWorld) RemoveLo(psw,e.copy);
    }
    e.active=false;e.pending=false;e.requestedFrom=nullptr;e.previous=nullptr;e.deathUntil=0.f;e.status=why;
}
EnhancedCharacter3 GuestProfile3(bool tsao,bool ecto,bool baron){
    return baron?EnhancedCharacter3::Baron:ecto?EnhancedCharacter3::Ecto:tsao?EnhancedCharacter3::Tsao:EnhancedCharacter3::Octavio;
}
void StartGuestTest(SW* psw, bool tsao=false, bool ecto=false, bool baron=false, bool retry=false) {
    SyncGuestTest(psw);
    auto& e=s_guestTest;
    if(e.active){StopGuestTest(psw,"Off");Status(e.status);return;}
    if(e.pending&&!retry&&e.tsao==tsao&&e.ecto==ecto&&e.baron==baron){
        e.pending=false;e.requestedFrom=nullptr;e.status="Load cancelled";Status(e.status);return;
    }
    e.pending=false;e.requestedFrom=nullptr;
    const auto character=GuestProfile3(tsao,ecto,baron);
    const int profile=baron?3:ecto?2:tsao?1:0;
    if(e.tsao!=tsao||e.ecto!=ecto||e.baron!=baron){
        e.tsao=tsao;e.ecto=ecto;e.baron=baron;e.copy=e.copies[profile];e.gauge=e.gauges[profile];e.status="Off";
    }
    auto fail=[&](const char* reason){e.status=reason;Status(reason);};
    if(!FEnhancedFreeRoam(psw)||!FAiHub(psw)||(s_enhCarm.active||s_enhCarm.preparing||s_enhCarmPending)||FPcCarmLabActive()||FPcRcActive()||IdefPcCharPuppet()>=0||IdefPcCharSlyOutfit()>=0){
        fail("Enhanced pilot: solo free roam, disable other extras");return;
    }
    LO* prev=PloPoCurrent(psw);
    if(!prev||prev->oid<24||prev->oid>26||!prev->fInWorld||!PactorFromLo(prev)){
        fail("Select a gang member first");return;
    }
    if(const STEP* st=PstepFromLo(prev);!st||!st->pxpFloor){fail("Stand on solid ground");return;}
    if(!e.copy){
        LO* source=PloEnhancedTemplate3(psw,g_transition.iwrecCur,character);
        // Keep the existing Octavio resident path for its encounter template.
        if(!source&&!tsao&&!ecto&&!baron&&g_transition.iwrecCur==3)source=PloEncounterTemplate(psw);
        if(!source){
            const auto state=RequestEnhancedSource3(character);
            if(state==PCKWS_Loading){
                e.pending=true;e.requestedFrom=prev;
                fail("Enhanced: loading resources; automatic activation");return;
            }
            source=PloEnhancedTemplate3(psw,g_transition.iwrecCur,character);
            if(!source&&!tsao&&!ecto&&!baron)
                if(SW* kept=PswKeptWorld(EnhancedSourceDef3(character).world))source=PloEncounterTemplate(kept);
        }
        if(!source){fail(baron?"Baron: npc_baron unavailable":ecto?"Ecto: native template unavailable":tsao?"Tsao: native template unavailable":"Installed template unavailable");return;}
        auto* oldCarm=g_pguard3F;
        e.copy=baron?PloPcClonePlayableGuest3(psw,source):PloPcCloneGuestNoStatus3(psw,source);
        if(e.copy){PostLoadGuard(e.copy);e.copies[profile]=e.copy;}
        else if(baron){g_pguard3F=oldCarm;fail("Baron: private body binding failed (see log)");return;}
        // This class shares a legacy global slot with other story actors.
        if(baron)g_pguard3F=oldCarm;
    }
    auto* pg=e.copy?PguardFromLo(e.copy):nullptr;
    if(!pg){fail("Independent instance unavailable");return;}
    e.previous=prev;e.active=true;e.deathUntil=0.f;
    e.copy->fRemoveAtStart=false;
    if(!e.copy->fInWorld)AddLo(psw,e.copy);
    if(!e.copy->fInWorld){StopGuestTest(psw,"Clone activation failed");Status(e.status);return;}
    TeleportActor(e.copy,prev);
    SetAloVelocityTo(pg->palo,glm::vec3(0.f));
    SetLoSt(psw,e.copy,1);SetLoMask(psw,e.copy,0xff);CheckLoRootNow(psw,e.copy);
    pg->palo->gFade=1.f;SetLoVisible(psw,e.copy,true);
    if(baron&&!FValidatePcPlayableCarm3(psw,e.copy)){
        StopGuestTest(psw,"Baron: body binding rejected (see log)");Status(e.status);return;
    }
    ResetGuard(e.copy,nullptr);
    ApplyGuardScaleOption3(pg);
    if(!tsao&&!ecto&&!baron)ApplyGuardScale3(pg,0.85f);
    pg->pcmdlistPatrol=nullptr;pg->ploTarget=nullptr;
    pg->n338=pg->n33C=baron?400:ecto?90:tsao?300:350;pg->f29C=pg->f32C=0;
    e.copy->SetField3(0,0x180,0);
    SetAloXpBytes(pg->palo,0x00000BC6u,2|8); // normal strikes, shots and optional encounter contacts
    // This guard is driven by our controller, never Carmelita's job.
    EnablePo(psw,e.copy,1);
    if(PloPoCurrent(psw)!=e.copy||NPoEnabled(e.copy)!=1||!PpadctlOfSo3(e.copy)){
        StopGuestTest(psw,"Enhanced: controller not assigned");Status(e.status);return;
    }
    if(!BeginGuestPlayer3(psw,e.copy,prev,tsao,ecto,baron)){
        StopGuestTest(psw,"Enhanced: guard controller unavailable");Status(e.status);return;
    }
    SetPlayer0Character3(psw,e.copy);
    if(!tsao&&!ecto&&!baron&&!e.gauge){
        for(LO* q:AploOfClass(psw,0xA3))
            if(q&&q->ploCloneOf&&FLoInParentChain(q,e.copy)){e.gauge=q;break;}
        if(!e.gauge&&e.copy->ploCloneOf){
            SW* origin=PswEnhancedResourceOrigin3(psw,e.copy);
            if(origin)
                if(LO* tmpl=PloEncounterGaugeTemplate(origin,e.copy->ploCloneOf))
                    e.gauge=PloPcCloneNativeEncounter(psw,tmpl,pg->palo);
        }
    }
    if(baron&&!e.gauge){
        // The boss' native gauge is not an actor-owned class 0xA3.
        // h_macro module 118 explicitly uses SCREENOBJ 3260 and part 970
        // for the original npc_baron (proxy group 94136 in PAL).
        // OID 3260 precedes the regional divergences; never use the live
        // destination's object of that number or the aircraft gauge.
        auto* tpl=dynamic_cast<SPRITESET*>(PloKeptFind(
            EnhancedSourceDef3(EnhancedCharacter3::Baron).world,3260,0x9E));
        if(tpl&&tpl->Cid()==0x9E&&tpl->pso&&tpl->pso->oid==3260&&
           !tpl->pso->fExternal&&tpl->pso->aelem.size()>8&&
           tpl->pso->aelem[8].kind==SELEMK_Sprite){
            bool meter=false,portrait=false;
            for(const auto& group:tpl->pso->agroup)for(const auto& part:group.apart){
                if(part.id==970)meter=true;
                if(part.id==sly3ui::PART_IDLE)
                    for(const auto& key:part.akey)for(const auto& item:key.aitem)
                        if(item.aw[0]==8)portrait=true;
            }
            if(meter&&portrait){
                e.gauge=PloPcCloneNativeEncounter(psw,tpl);
                if(auto* copy=dynamic_cast<SPRITESET*>(e.gauge)){
                    copy->pso=std::make_shared<SCREENOBJ>(*tpl->pso);
                    std::printf("Baron HUD: original 3260 loaded, portrait 8, health part 970\n");
                }
            }
        }
        if(!e.gauge)std::printf("Baron HUD: verified screen object 3260 unavailable; text HUD fallback\n");
    }
    if(ecto&&!e.gauge){
        SW* origin=PswEnhancedResourceOrigin3(psw,e.copy);
        if(origin)for(LO* q:AploOfOid(origin,2421)){
            auto* tpl=dynamic_cast<SPRITESET*>(q);
            if(!tpl||q->Cid()!=0xA3||q->ploCloneOf||!tpl->pso||tpl->pso->oid!=2421||tpl->pso->aelem.size()<=7||tpl->pso->aelem[7].kind!=SELEMK_Sprite)continue;
            bool meter=false,portrait=false;
            for(const auto& group:tpl->pso->agroup)for(const auto& part:group.apart){
                if(part.id==970)meter=true;
                if(part.id==sly3ui::PART_IDLE)for(const auto& key:part.akey)for(const auto& item:key.aitem)if(item.aw[0]==7)portrait=true;
            }
            if(!meter||!portrait)continue;
            e.gauge=PloPcCloneNativeEncounter(psw,q,pg->palo);break;
        }
        if(!e.gauge)std::printf("Ecto HUD: verified gauge 2421 unavailable; text fallback\n");
    }
    if(tsao&&!e.gauge){
        auto* tpl=dynamic_cast<SPRITESET*>(PloKeptFind(EnhancedSourceDef3(EnhancedCharacter3::Tsao).world,3613,0x9e));
        if(tpl&&tpl->pso){
            bool hasPart=false;
            for(const auto& g:tpl->pso->agroup)for(const auto& a:g.apart)if(a.id==970)hasPart=true;
            if(hasPart||tpl->pso->fExternal){
                e.gauge=PloPcCloneNativeEncounter(psw,tpl);
                if(auto* copy=dynamic_cast<SPRITESET*>(e.gauge))copy->pso=std::make_shared<SCREENOBJ>(*tpl->pso);
            }
        }
    }
    e.gauges[profile]=e.gauge;
    if((ecto||baron)&&!e.gauge)SetGaugePlayer3(nullptr);
    if(e.gauge){
        if(!e.gauge->fInWorld)AddLo(psw,e.gauge);
        if(e.gauge->fInWorld){
            if(tsao||baron){
                SetGaugePlayer3(nullptr);
                SetGuestScriptHud3(e.gauge);SetScreenObjPauses(e.gauge,false);
                // Start the authored idle directly. Its nested meter group
                // defaults to an empty part (-1), so a seek alone drew only
                // the emblem. Select the real health part before seeking.
                ShowScreenObjParts3(e.gauge,-1,sly3ui::PART_IDLE,-1);
                SelectScreenObjPart(e.gauge,970);
                SetScreenObjFraction(e.gauge,970,1.f);
            }else{
                SetSoGauge3(e.copy,e.gauge);
                FShowGauge3(e.gauge,true);
                SetGaugePlayer3(e.copy);
            }
        }
    }
    if(prev->fInWorld)RemoveLo(psw,prev);
    CutCm(&g_cm);
    e.status=baron?"Active (solo pilot)":ecto?"Active (Ecto pilot)":tsao?"Active (combat pilot)":FGuestIdleReady3()?"Active (solo pilot)":"Active (idle clip unavailable)";Status(e.status);
}
void UpdateGuestTest(SW* psw) {
    SyncGuestTest(psw);
    auto& e=s_guestTest;
    if(!e.active){
        if(e.pending){
            if(!FEnhancedFreeRoam(psw)||!FAiHub(psw)||PloPoCurrent(psw)!=e.requestedFrom||
               s_enhCarm.active||s_enhCarm.preparing||s_enhCarmPending||FPcCarmLabActive()||
               FPcRcActive()||IdefPcCharPuppet()>=0||IdefPcCharSlyOutfit()>=0){
                e.pending=false;e.requestedFrom=nullptr;e.status="Load cancelled (player/world changed)";return;
            }
            if(EnhancedSourceState3(GuestProfile3(e.tsao,e.ecto,e.baron))!=PCKWS_Loading)
                StartGuestTest(psw,e.tsao,e.ecto,e.baron,true);
        }
        return;
    }
    const GUARD* pg=PguardFromLo(e.copy);
    if(!FEnhancedFreeRoam(psw)||!FAiHub(psw)||!pg||PloPoCurrent(psw)!=e.copy||!e.copy->fInWorld){
        StopGuestTest(psw,"Restored original player");return;
    }
    // These are boss screen objects, not automatic 0xA3 gauges. Drive only
    // this private screen from its controller, including the zero-HP frame.
    if((e.tsao||e.baron)&&e.gauge&&e.gauge->fInWorld)
        SetScreenObjFraction(e.gauge,970,std::clamp(pg->n33C/(e.baron?400.f:300.f),0.f,1.f));
    if(pg->n33C<=0){
        if(e.baron){
            // Preserve the supplied 140-frame death clip before restoring
            // the solo player. Transition/world teardown still takes priority.
            if(e.deathUntil==0.f)e.deathUntil=g_clock.t+140.f/60.f+.15f;
            if(g_clock.t<e.deathUntil)return;
        }
        StopGuestTest(psw,"Restored original player");return;
    }
    // Never use the encounter gauge/voice token. Scale belongs to this copy.
    if(!e.tsao&&!e.ecto&&!e.baron&&std::abs(pg->gScale3-0.85f)>0.001f)ApplyGuardScale3(PguardFromLo(e.copy),0.85f);
}
// First native Panda profile: borrow only the dormant, initialized China
// actor. Do not copy model, script bank or mission objects. Keep the existing
// actor controller, proxy rows, fireworks state machine and native gauge.
struct PANDAPILOT3 {
    uint32_t serial=0;
    LO* actor=nullptr;
    LO* previous=nullptr;
    LO* gauge=nullptr;
    int* originalCounter=nullptr;
    int originalCapacity=0, health=300, originalMaxCharges=4;
    int originalSt=0;
    uint32_t originalFlags=0;
    float originalFade=1.f;
    glm::mat4 originalMat{1.f};
    bool active=false, gaugeWasInWorld=false, pending=false, imported=false;
    PCPANDABUNDLE3 bundle;
    const char* status="Off";
} s_pandaPilot;
void SyncPandaPilot(SW* psw) {
    if(!psw||s_pandaPilot.serial!=psw->serial){
        s_pandaPilot={};
        s_pandaPilot.serial=psw?psw->serial:0;
    }
}
void StopPandaPilot(SW* psw,const char* why)
{
    SyncPandaPilot(psw);
    auto& e=s_pandaPilot;
    if(!e.active){e.pending=false;e.status=why;return;}
    LO* current=PloPoCurrent(psw);
    const bool own=FEnhLive(psw,e.actor)&&current==e.actor;
    const bool restorePrevious=own||!current||current==e.previous;
    if(FEnhLive(psw,e.actor)){
        RestoreGuestDetectorTargets3(e.actor);
        if(auto* p=sly3::PguruFromLo(e.actor)){
            sly3::ResetPandaPilot3(e.actor);
            p->cChargeMax=e.originalMaxCharges;
            SetDmgCapacity(p,e.originalCapacity);
            SetDmgCounter(p,e.originalCounter);
        }
        if(e.gauge&&FEnhLive(psw,e.gauge)){
            FShowGauge3(e.gauge,false);
            if(!e.gaugeWasInWorld&&e.gauge->fInWorld)RemoveLo(psw,e.gauge);
        }
        if(NPoEnabled(e.actor)==1)EnablePo(psw,e.actor,0);
        if(restorePrevious&&FEnhLive(psw,e.previous)){
            if(!e.previous->fInWorld)AddLo(psw,e.previous);
            EnablePo(psw,e.previous,1);
            SetPlayer0Character3(psw,e.previous);
            SetGaugePlayer3(e.previous);
            CutCm(&g_cm);
        }
        if(e.actor->fInWorld)RemoveLo(psw,e.actor);
        TeleportAloMat(e.actor,e.originalMat,nullptr);
        SetAloVelocityTo(static_cast<ALO*>(e.actor),glm::vec3(0.f));
        static_cast<ALO*>(e.actor)->gFade=e.originalFade;
        SetLoSt(psw,e.actor,e.originalSt);
        if(e.actor->iupd>=0)psw->aupd[size_t(e.actor->iupd)].grf=e.originalFlags;
        else e.actor->grfUpd=e.originalFlags;
    }
    if(e.imported)RetirePcPandaBundle3(psw,e.bundle);
    e.active=false;e.pending=false;e.imported=false;e.actor=nullptr;e.previous=nullptr;e.gauge=nullptr;e.status=why;
    std::printf("panda pilot: %s\n",why);
}
void StartPandaPilot(SW* psw)
{
    SyncPandaPilot(psw);
    auto& e=s_pandaPilot;
    if(e.active||e.pending){StopPandaPilot(psw,"Off");Status(e.status);return;}
    auto fail=[&](const char* reason){e.status=reason;Status(reason);};
    if(!FEnhancedFreeRoam(psw)||!FAiHub(psw)||
       s_guestTest.active||s_enhCarm.active||s_enhCarm.preparing||s_enhCarmPending||
       FPcCarmLabActive()||FPcRcActive()||IdefPcCharPuppet()>=0||IdefPcCharSlyOutfit()>=0){
        fail("Panda: solo free roam hub, no other extras");return;
    }
    LO* prev=PloPoCurrent(psw);
    if(!prev||prev->oid<24||prev->oid>26||!prev->fInWorld||NPoEnabled(prev)!=1||
       !PactorFromLo(prev)){
        fail("Select a gang member first");return;
    }
    if(const STEP* st=PstepFromLo(prev);!st||!st->pxpFloor){fail("Stand on solid ground");return;}
    LO* actor=PloFindSwPlayerByOid3(psw,30);
    const bool native=actor&&sly3::FIsPandaKing3(actor)&&!actor->ploCloneOf&&!actor->paloParent;
    if(!native){
        const PCKWS k=RequestEnhancedSource3(EnhancedCharacter3::PandaKing);
        if(k==PCKWS_None||k==PCKWS_Loading){
            e.pending=true;fail("Panda: loading China resource bundle");return;
        }
        e.pending=false;
        if(k==PCKWS_Failed){fail("Panda: China resource load failed");return;}
        if(!FImportPcPandaBundle3(psw,e.bundle)){
            fail("Panda: resource bundle rejected (see log)");return;
        }
        actor=e.bundle.actor;
    }
    auto* p=actor?sly3::PguruFromLo(actor):nullptr;
    if(!actor||!sly3::FIsPandaKing3(actor)||!p||actor->paloParent){
        fail("Native Panda actor unavailable");return;
    }
    e.pending=false;
    // Never take a live story actor or a controller already in use.
    if(actor->fInWorld||!actor->fRemoved||NPoEnabled(actor)>0){
        std::printf("panda pilot: native actor %d in-world %d removed %d pad %d st %d\n",actor->oid,int(actor->fInWorld),int(actor->fRemoved),NPoEnabled(actor),actor->st);
        fail("Native Panda occupied; pilot not started");return;
    }
    if(!p->psmIdle||!p->gaitRun.pbl||!p->apasegFw[0]||!p->apasegFw[2]||!p->ploMarkerTmpl||
       !DmgCounterOf(p)){
        fail("Native Panda parts not initialized");return;
    }
    e.actor=actor;e.previous=prev;e.imported=!native;
    e.gauge=e.imported?e.bundle.gauge:nullptr;
    if(!e.imported)for(LO* q:AploOfOid(psw,7465))
        if(q&&q->Cid()==0xA3&&!q->ploCloneOf&&FLoInParentChain(q,actor)){
            e.gauge=q;break;
        }
    e.gaugeWasInWorld=e.gauge&&e.gauge->fInWorld;
    e.originalCounter=DmgCounterOf(p);e.originalCapacity=DmgCapacityOf(p);
    e.originalMaxCharges=p->cChargeMax;
    e.originalSt=actor->st;
    e.originalFlags=actor->iupd>=0?psw->aupd[size_t(actor->iupd)].grf:actor->grfUpd;
    e.originalFade=p->palo->gFade;
    e.originalMat=sly3::MatLoWorld3(actor);
    e.active=true;e.health=300;
    SetDmgCounter(p,&e.health);SetDmgCapacity(p,300);
    p->cChargeMax=4;
    AddLo(psw,actor);
    TeleportActor(actor,prev);
    SetLoSt(psw,actor,1);
    CheckLoRootNow(psw,actor);
    p->palo->gFade=1.f;SetLoVisible(psw,actor,true);
    uint32_t& flags=actor->iupd>=0?psw->aupd[size_t(actor->iupd)].grf:actor->grfUpd;
    flags=(flags|GRFUPD_Update)&~GRFUPD_Never;
    sly3::ResetPandaPilot3(actor);
    if(e.imported)HidePcImportedIdleStatusFx3(psw,actor,APcImportedIdleStatusFx3(psw,actor));
    if(!actor->fInWorld||!FLoActive(actor)||!FAloDrawn(psw,p->palo)){
        StopPandaPilot(psw,"Native Panda body unavailable");Status(e.status);return;
    }
    EnablePo(psw,actor,1);
    if(PloPoCurrent(psw)!=actor||NPoEnabled(actor)!=1||!PpadctlOfSo3(actor)){
        StopPandaPilot(psw,"Panda controller not assigned");Status(e.status);return;
    }
    SetPlayer0Character3(psw,actor);
    SetGaugePlayer3(nullptr);
    if(e.gauge){
        if(!e.gauge->fInWorld)AddLo(psw,e.gauge);
        SetSoGauge3(actor,e.gauge);
        SetGaugePlayer3(actor);
    }
    if(prev->fInWorld)RemoveLo(psw,prev);
    CutCm(&g_cm);
    e.status=e.imported?(e.gauge?"Active (imported native HUD)":"Active (imported, HUD missing)"):
        (e.gauge?"Active (native HUD)":"Active (native HUD unavailable)");
    std::printf("panda pilot: active, hp %d, charges %d, gauge %d, clips %d/%d/%d/%d\n",
       e.health,p->cChargeMax,e.gauge?e.gauge->oid:-1,
       p->apasegFw[0]?p->apasegFw[0]->oid:-1,p->apasegFw[1]?p->apasegFw[1]->oid:-1,
       p->apasegFw[2]?p->apasegFw[2]->oid:-1,p->apasegFw[3]?p->apasegFw[3]->oid:-1);
    Status(e.status);
}
void UpdatePandaPilot(SW* psw)
{
    SyncPandaPilot(psw);
    auto& e=s_pandaPilot;
    if(e.pending){
        if(!FEnhancedFreeRoam(psw)||!FAiHub(psw)||s_guestTest.active||
           s_enhCarm.active||s_enhCarm.preparing||s_enhCarmPending||FPcCarmLabActive()){
            e.pending=false;e.status="Panda: loading cancelled";return;
        }
        if(EnhancedSourceState3(EnhancedCharacter3::PandaKing)!=PCKWS_Loading){e.pending=false;StartPandaPilot(psw);}
        return;
    }
    if(!e.active)return;
    if(!FEnhancedFreeRoam(psw)||!FAiHub(psw)||
       !FEnhLive(psw,e.actor)||!e.actor->fInWorld||PloPoCurrent(psw)!=e.actor||
       e.health<=0){
        StopPandaPilot(psw,"Panda pilot ended; original restored");
    }
}

// Allow only the verified attack graphs from the local actor, not arbitrary
// state machines or the generic guard's strike.  OIDs are in USA numbering.
bool FEncounterCombatKinde(LO* source, const KINDE& k)
{
    if (!k.plo) return false;
    LO* original=k.plo;
    while(original->ploCloneOf) original=original->ploCloneOf;
    if(!FLoInParentChain(original,source)) return false;
    const int oid=sly3::OidToUsa(original->oid);
    if(k.k==1 && original->Cid()==S3CID(0x6F))
    {
        if(oid!=145524 && oid!=145526 && oid!=145520 && oid!=50833) return false;
        auto* sm=static_cast<SM*>(k.plo);
        InitSm(sm);
        // These are simple two-state, non-looping graphs with no SM script.
        // Transition clips are kept by the installed engine, not copied here.
        if(sm->asms.size()!=2 || sm->asms[0].inext!=1 ||
           sm->asms[1].inext!=-1 || sm->asmt.empty() || original->iframe>=0) return false;
        for(const auto& edge:sm->asmt)
        {
            if(edge.isFrom!=0 || edge.isTo!=1 || !edge.paseg ||
               !(edge.grf&4) || !FLoInParentChain(edge.paseg,source)) return false;
            const int clip=sly3::OidToUsa(edge.paseg->oid);
            if(clip!=145527 && clip!=148055 && clip!=148057 &&
               clip!=148058 && clip!=148059) return false;
        }
        return true;
    }
    // The disabled-by-story direct singing entry is not needed if the
    // authored graphs are present. It can still serve as a fallback.
    return k.k==0 && oid==145527;
}
void PrepareEncounterActions(SW* psw, LO* source, GUARD* pg)
{
    LO* root=pg->palo;
    std::vector<LO*> templates;
    for(LO* p:AploOfClass(psw,S3CID(0x78)))
        if(p && !p->ploCloneOf && FLoInParentChain(p,source)) templates.push_back(p);
    std::vector<LO*> actions, direct;
    for(LO* p:templates)
    {
        LO* q=PloFindSwChild(root,p->oid);
        if(!q) q=PloPcCloneNativeEncounter(psw,p,pg->palo);
        if(!q || q->Cid()!=S3CID(0x78) || !FLoInParentChain(q,root)) continue;
        ACTIONOBJ* pa=PactionOf(q,pg);
        if(!pa) continue;
        // An action may have been resolved before the clone was fully loaded.
        ResolveKinde(&pa->kinde,pg);
        const bool valid=FEncounterCombatKinde(source,pa->kinde);
        std::printf("encounter action candidate: oid=%d clip=%d kind=%d accepted=%d\n",
            q->oid,pa->kinde.oid,pa->kinde.k,int(valid));
        if(!valid || !std::isfinite(pa->r50.x) || !std::isfinite(pa->r50.y) ||
            pa->r50.y<=pa->r50.x || pa->r50.y<=0.f) continue;
        for(OPT& o:q->aopt)
            if(o.eopid==S3EOPID(363) && !o.aval.empty()) o.aval[0].n=1;
        pa->fA8=1;
        auto& table=pa->kinde.k==1?actions:direct;
        if(std::find(table.begin(),table.end(),q)==table.end()) table.push_back(q);
        std::printf("encounter action enabled: oid=%d clip=%d kind=%d range=%.0f..%.0f\n",
            q->oid,pa->kinde.oid,pa->kinde.k,pa->r50.x,pa->r50.y);
    }
    if(actions.empty()) actions=std::move(direct);
    pg->aploEDC=std::move(actions);
    // Stand within the intersection of the native close and medium ranges
    // rather than running past the attacks' minimum range.
    if(!pg->aploEDC.empty()) {
        pg->g314=450.f;
        pg->g318=600.f;
    }
    pg->tF04=g_clock.t;
    std::printf("encounter action setup: count=%zu close=%.0f far=%.0f\n",
        pg->aploEDC.size(),pg->g314,pg->g318);
}
void PrepareEncounterAttackResources(SW* psw, LO* source, ALO* root)
{
    // This proxy is the installed singing attack's projectile pool.
    // Do not copy the story script that changes mission state.
    const int proxyId=sly3::OidFromUsa(145337);
    const int markerId=sly3::OidFromUsa(145343);
    LO* proxy=PloFindSwChild(root,proxyId);
    LO* sourceProxy=PloFindSwChild(source,proxyId);
    if(!proxy && sourceProxy && sourceProxy->Cid()==sly3::CID_PROXY)
    {
        auto it=psw->mpproxy.find(sourceProxy);
        if(it!=psw->mpproxy.end() && it->second.iwe>=0 &&
           size_t(it->second.iwe)<psw->awe.size() &&
           it->second.abind.empty())
        {
            const WE& we=psw->awe[size_t(it->second.iwe)];
            if(we.cloLoaded==1 && !we.aplo.empty() &&
               std::all_of(we.aplo.begin(),we.aplo.end(),[](LO* p) {
                   return p && FCidDerivedFrom(p->Cid(),S3CID(0x4F));
               }))
                proxy=PloPcCloneNativeEncounter(psw,sourceProxy,root);
        }
    }
    LO* marker=PloFindSwChild(root,markerId);
    if(!marker)
        if(LO* p=PloFindSwChild(source,markerId); p && p->Cid()==S3CID(3))
            marker=PloPcCloneNativeEncounter(psw,p,root);
    std::printf("encounter song resources: proxy=%d marker=%d\n",
        proxy?proxy->oid:-1,marker?marker->oid:-1);
}
void StartEncounter(SW* psw)
{
    SyncEncounter(psw);
    if (!FEncounterHub(psw)) { Status("Octavio: Venice free roam only"); return; }
    LO* player = split3::PloPlayer(psw, 0);
    if (!FEncounterTarget(player)) { Status("Octavio: no living player"); return; }
    const STEP* st = PstepFromLo(player);
    if (!st || !st->pxpFloor) { Status("Octavio: stand on solid ground"); return; }
    const glm::vec3 origin = PosLoWorld(player);
    glm::vec3 pos(0.f);
    bool found = false;
    for (float radius : {900.f, 650.f, 1200.f})
        for (int i = 0; i < 12 && !found; ++i)
        {
            const float angle = float(i) * 6.2831853f / 12.f;
            glm::vec3 q = origin + glm::vec3(std::cos(angle)*radius, std::sin(angle)*radius, 0.f);
            if (!FDropOnGround(&q, 180.f, -200.f, false) || std::abs(q.z-origin.z) > 160.f) continue;
            LO* other = split3::FFreeRoam() ? split3::PloPlayer(psw, 1) : nullptr;
            if (FEncounterTarget(other) && glm::length(q-PosLoWorld(other)) < 500.f) continue;
            pos = q; found = true;
        }
    if (!found) { Status("Octavio: no nearby safe floor"); return; }
    auto& e = s_encounter;
    LO* source = PloEncounterTemplate(psw);
    if (!source) { Status("Octavio: local native template unavailable"); return; }
    // Never invent a health maximum; the actor's installed data supplies it.
    int nativeHP = NGuardHealthOption3(source);
    if (nativeHP <= 0) nativeHP = NSoHealthMax3(source);
    if (nativeHP <= 0)
        if (GUARD* pg = PguardFromLo(source)) nativeHP = pg->n338;
    if (nativeHP <= 0) { Status("Octavio: native health unavailable"); return; }
    if (e.active || e.defeated) StopEncounter(psw);
    if (!e.copy)
    {
        e.copy = PloPcCloneNativeEncounter(psw, source);
        // Some special subclasses have a different start slot. Explicitly
        // initialize the general native reaction table before the first reset.
        if (e.copy) PostLoadGuard(e.copy);
    }
    if (!e.copy) { Status("Octavio: native clone failed"); return; }
    auto* pg = PguardFromLo(e.copy);
    if (!pg) { StopEncounter(psw); Status("Octavio: native AI unavailable"); return; }
    // No original patrol command list or external mission effects.
    pg->pcmdlistPatrol = nullptr;
    if (pg->pdet)
    {
        if (pg->pdet->ploVolume && !FLoInParentChain(pg->pdet->ploVolume,e.copy)) pg->pdet->ploVolume = nullptr;
        if (pg->pdet->ploVolume2 && !FLoInParentChain(pg->pdet->ploVolume2,e.copy)) pg->pdet->ploVolume2 = nullptr;
    }
    if (pg->ploFEC && !FLoInParentChain(pg->ploFEC, e.copy)) pg->ploFEC = nullptr;
    pg->avolreact3.clear();
    if (!e.copy->fInWorld) AddLo(psw, e.copy);
    if (!e.copy->fInWorld) { StopEncounter(psw); Status("Octavio: activation failed"); return; }
    glm::mat4 pose(1.f); pose[3] = glm::vec4(pos, 1.f);
    TeleportAloMat(e.copy, pose, nullptr);
    auto* body = static_cast<ALO*>(e.copy);
    SetAloVelocityTo(body, glm::vec3(0.f));
    SetLoSt(psw, e.copy, 1);
    SetLoMask(psw, e.copy, 0xff);
    CheckLoRootNow(psw, e.copy);
    body->gFade = 1.f;
    SetLoVisible(psw, e.copy, true);
    ResetGuard(e.copy, nullptr);
    PrepareEncounterActions(psw,source,pg);
    PrepareEncounterAttackResources(psw,source,body);
    pg->n338 = pg->n33C = nativeHP;
    pg->f29C = pg->f32C = 0;
    e.copy->SetField3(0, 0x180, 0);
    // Standard player melee kinds and ordinary projectile/explosion kinds.
    // No fatal-contact flags, no pickups and no mission-specific tar contacts.
    SetAloXpBytes(body, 0x000003C6u, 2 | 8);
    pg->fRecover3 = true;
    pg->pos4B0 = glm::vec4(pos, 1.f);
    pg->ploTarget = player;
    if (!e.gauge)
    {
        for (LO* p : AploOfClass(psw,0xA3))
            if (p->ploCloneOf && FLoInParentChain(p,e.copy)) { e.gauge = p; break; }
        if (!e.gauge)
            if (LO* tmpl = PloEncounterGaugeTemplate(psw, source))
                e.gauge = PloPcCloneNativeEncounter(psw, tmpl, body);
    }
    if (e.gauge)
    {
        if (!e.gauge->fInWorld) AddLo(psw, e.gauge);
        SetSoGauge3(e.copy,e.gauge);
        SetDebugEncounterGauge3(e.gauge);
        FShowGauge3(e.gauge,true);
    }
    e.active = true; e.defeated = false;
    // Allow ordinary combat before the first special attack.
    e.nextSong=g_clock.t+8.f;e.songWasPlaying=false;e.songCooldownPending=false;
    BeginEncounterVoices3(e.copy,pos);
    const int voiceFiles=ProbeEncounterVoices3();
    e.deathVoicePending=false;
    e.lastVoice=-1; e.nextVoice=g_clock.t+TEncounterVoiceInterval(); e.lastPosition=pos;
    std::printf("free encounter: native actor %d hp=%d gauge=%d\n",e.copy->oid,nativeHP,e.gauge ? e.gauge->oid : -1);
    Status(std::string(e.gauge ? "Octavio: active" : "Octavio: active; no HUD")+
        " | Voice Pack "+std::to_string(voiceFiles)+"/16");
}
void UpdateEncounter(SW* psw, bool debug)
{
    SyncEncounter(psw);
    auto& e = s_encounter;
    if (!e.active && !e.defeated) return;
    if (g_transition.fPending || g_transition.wipes != WIPES_Idle) {
        StopEncounterVoice3(); e.deathVoicePending=false; return;
    }
    if (!debug || !FEncounterHub(psw)) { StopEncounter(psw); return; }
    if (!e.active) {
        if(e.deathVoicePending) {
            if(g_clock.t > e.deathVoiceUntil) e.deathVoicePending=false;
            else if(g_clock.t >= e.deathVoiceRetry) {
                e.deathVoiceRetry=g_clock.t+0.25f;
                if(FPlayEncounterVoice3(1363,e.copy,&e.lastPosition,2)) e.deathVoicePending=false;
            }
        }
        return;
    }
    GUARD* pg = e.copy ? PguardFromLo(e.copy) : nullptr;
    if(e.copy && e.copy->fInWorld) e.lastPosition=PosLoWorld(e.copy);
    if (!pg || pg->n33C <= 0 || !e.copy->fInWorld)
    {
        SetDebugEncounterGauge3(nullptr);
        const bool killed=pg && pg->n33C<=0;
        e.active = false; e.defeated = true;
        if (pg) pg->ploTarget = nullptr;
        if(killed) {
            MarkEncounterVoiceDefeated3(e.copy,e.lastPosition);
            e.deathVoicePending=!FPlayEncounterVoice3(1363,e.copy,&e.lastPosition,2);
            e.deathVoiceUntil=g_clock.t+3.f;
            e.deathVoiceRetry=g_clock.t+0.25f;
        } else StopEncounterVoice3();
        return;
    }
    UpdateEncounterVoicePosition3(e.copy,e.lastPosition);
    // A held-at-end clip may finish without being immediately retracted.
    // Stop only the singing stream; ambient and defeat lines stay independent.
    const bool songPlaying=FEncounterSongInProgress3(e.copy);
    if(!songPlaying){
        StopEncounterSongVoice3(e.copy);
        if(e.songWasPlaying)NoteEncounterSongEnded3(e.copy);
    }
    e.songWasPlaying=songPlaying;
    LO* a = split3::PloPlayer(psw,0);
    LO* b = split3::FFreeRoam() ? split3::PloPlayer(psw,1) : nullptr;
    if (!FEncounterTarget(a)) a = nullptr;
    if (!FEncounterTarget(b)) b = nullptr;
    const auto pos = PosLoWorld(e.copy);
    auto dist = [&](LO* p) { return p ? glm::length(PosLoWorld(p)-pos) : 1e30f; };
    LO* target = dist(a) <= dist(b) ? a : b;
    if ((pg->ploTarget == a || pg->ploTarget == b) && pg->ploTarget &&
        dist(pg->ploTarget) <= dist(target)*1.25f) target = pg->ploTarget;
    pg->ploTarget = target;
    // One random pool of 12 comments, independent of chase/health/combat.
    // Wait when out of hearing range or during the singing animation.
    if(s_encounterAmbientVoices && target && dist(target)<6000.f &&
       g_clock.t>=e.nextVoice && !FEncounterSongInProgress3(e.copy)) {
        const bool played=FTryEncounterAmbient(e);
        e.nextVoice=g_clock.t+(played?TEncounterVoiceInterval():3.f);
    }
    // The target may be a cloned playable character, absent from the
    // ordinary guard detector's initial class-based target list.
    if(target && pg->pdet) {
        AddDetectorTarget(pg->pdet,target);
        if(DETENTRY* entry=PdetentryFind(pg->pdet,target); entry && entry->st==0)
            SetDetentryState(pg->pdet,entry,1);
    }
}

LO* PloEnhancedSource(SW* psw)
{
    if (!psw) return nullptr;
    LO* current = PloPoCurrent(psw);
    LO* best = nullptr;
    LO* residentTemplate = nullptr;
    float dBest = 1e30f;
    for (LO* p : AploOfClass(psw, sly3::CID_CARMELITA))
    {
        if (!p || p == current || p == s_enhCarm.copy || IPlayerCarm3(p) >= 0 || !PguardFromLo(p)) continue;
        // A pool template exists even where the story has not spawned a patrol.
        if (!p->ploCloneOf && p->oid == 28) residentTemplate = p;
        if (p->fRemoved || !p->fInWorld || !FLoActive(p)) continue;
        const float d = current ? glm::length(PosLoWorld(p)-PosLoWorld(current)) : 0.f;
        if (d < dBest) { dBest=d; best=p; }
    }
    return residentTemplate ? residentTemplate : best;
}

void PrintEnhancedState(SW* psw, const char* stage, LO* p)
{
    if (!p) { std::printf("enhanced carm: %s: no object\n",stage); return; }
    const auto* a=static_cast<const ALO*>(p);
    const auto pos=PosLoWorld(p);
    std::printf("enhanced carm: %s oid=%d clone=%d inWorld=%d removed=%d active=%d kind=%d "
                "draw=%d globs=%zu pos=%.1f,%.1f,%.1f pad=%d player=%d\n",
                stage,p->oid,p->iclone,int(p->fInWorld),int(p->fRemoved),int(FLoActive(p)),p->st,
                int(FAloDrawn(psw,a)),a->pglobset?a->pglobset->aglob.size():size_t(0),
                pos.x,pos.y,pos.z,NPoEnabled(p),IPlayerCarm3(p));
}

void PrintEnhancedAnimationCatalogue(LO* p)
{
    if (!p) { Status("Animation catalogue: no native actor loaded"); return; }
    int rows=0;
    for (const OPT& o : p->aopt)
    {
        const int kind=Eopid2GuardFromEopid3(o.eopid);
        const auto& v=o.aval;
        if ((kind!=243 && kind!=244) || v.size()<(kind==244?5u:2u)) continue;
        const int oid=v[kind==244?2:1].n;
        std::printf("enhanced anim: native states");
        if (v[0].alist.empty()) std::printf(" %d",v[0].n);
        else for (const OPTVAL& x:v[0].alist) std::printf(" %d",x.n);
        std::printf(" -> oid=%d (%s)\n",oid,kind==244?"directional":"basic");
        ++rows;
    }
    if (GUARD* pg=PguardFromLo(p))
    {
        for (const KINDE& k:pg->akinde)
            std::printf("enhanced anim: resolved kind=%d oid=%d mask=0x%llX\n",k.k,k.plo?k.plo->oid:k.oid,
                        static_cast<unsigned long long>(k.mask));
        // Ask the native selector for the same player-state combinations used by JOBCARM3.
        // This is a read-only correspondence report, not a forced animation or a guessed Sly 2 object id.
        const struct { const char* role; int state; } roles[] = {
            {"idle",1},{"aim idle",2},{"aim movement",13},{"walk",14},{"run",15},
            {"jump",21},{"fall",22},{"double jump",23},{"high jump",24},
            {"melee",3},{"hurt",7},{"knockout",30}
        };
        for (const auto& role:roles)
        {
            const uint64_t mask=GrfStateBit(IstateGuard2FromIstate3(66)) | GrfStateBit(IstateGuard2FromIstate3(role.state));
            const KINDE* k=PkindeBest(pg,mask);
            int oid=k?(k->plo?k->plo->oid:k->oid):-1;
            if (k && k->k==2 && k->pk2) oid=k->pk2->paseg?k->pk2->paseg->oid:k->pk2->n0;
            std::printf("enhanced map: %s -> oid=%d kind=%d\n",role.role,oid,k?k->k:-1);
        }
    }
    for (const auto& [ib, part]:static_cast<ALO*>(p)->apart)
        if (part && (FCidDerivedFrom(part->Cid(),sly3::CID_ASEG) || part->Cid()==sly3::CID_SM))
            std::printf("enhanced anim: bound part=0x%X oid=%d cid=0x%X\n",ib,part->oid,part->Cid());
    std::printf("enhanced anim: %d authored move rows\n",rows);
    Status("Native animation catalogue: "+std::to_string(rows)+" rows in log");
}

bool FEnhancedBodyDrawn(SW* psw, LO* p)
{
    if (!p || !FLoActive(p)) return false;
    const auto* a=static_cast<const ALO*>(p);
    return a->pglobset && !a->pglobset->fNoDraw && !a->pglobset->aglob.empty() && FAloDrawn(psw,a);
}

void EndEnhancedCarm(SW* psw, const char* reason)
{
    SyncEnhancedWorld(psw);
    s_enhCarmPending=false;
    if (!s_enhCarm.active && !s_enhCarm.preparing) return;
    auto& e = s_enhCarm;
    LO* current = PloPoCurrent(psw);
    const bool copyLive=FEnhLive(psw,e.copy);
    const bool ownCurrent=copyLive && current==e.copy;
    if (copyLive)
    {
        RestoreGuestDetectorTargets3(e.copy);
        ClearCarmEnhancedPlayer3(e.copy);
        ClearCarmEnhancedFlash3(e.copy);
        if (IPlayerCarm3(e.copy)>=0) SetCarmPlayer3(e.copy,-1);
        if (NPoEnabled(e.copy)>0) EnablePo(psw,e.copy,0);
        if(auto* pg=PguardFromLo(e.copy)) ClearJobs(pg);
    }
    // Never override a story/script's new selection.
    if (ownCurrent && split3::FFreeRoam() && e.previous == split3::PloPlayer(psw,1)) {
        e.previous=nullptr;
        for (int oid : {24,25,26}) { LO* candidate=PloFindSwPlayerByOid3(psw,OID(oid));
            if (candidate && candidate!=split3::PloPlayer(psw,1) && !candidate->fInWorld) { e.previous=candidate; e.previousInWorld=true; break; } }
        if (e.previous && copyLive) { AddLo(psw,e.previous); TeleportActor(e.previous,e.copy); }
    }
    if ((ownCurrent || !PloPoCurrent(psw)) && FEnhLive(psw,e.previous))
    {
        if (e.previousInWorld && !e.previous->fInWorld) AddLo(psw,e.previous);
        EnablePo(psw,e.previous,1);
        SetPlayer0Character3(psw,e.previous);
        SetGaugePlayer3(e.previous);
        split3::SyncFreeRoamPlayer0(psw,true);
        CutCm(&g_cm);
    }
    else if (e.active && FEnhLive(psw,e.previous) && e.previousInWorld && !e.previous->fInWorld)
        AddLo(psw,e.previous);
    if (FEnhLive(psw,e.gauge)) { FShowGauge3(e.gauge,false); }
    if (copyLive && !e.copy->fRemoved) RemoveLo(psw,e.copy);
    e.active=false;
    e.preparing=false;
    e.verifyFrames=0;
    e.previous=nullptr;
    e.status=reason;
    std::printf("enhanced carm: %s\n", reason);
}

LO* PloEnhancedGauge(SW* psw, LO* source, LO* copy)
{
    LO* pg = nullptr;
    // Cloned native child gauge, when the NPC's own gauge was loaded.
    for (LO* p : AploOfClass(psw, 0xA3))
        if (p && p->ploCloneOf && FLoInParentChain(p,copy)) { pg=p; break; }
    if (!pg)
    {
        LO* tmpl=PloGaugeOf3(source);
        if (!tmpl) tmpl=PloSoGauge3(source);
        if (!tmpl)
            for (LO* p : AploOfClass(psw,0xA3))
                if (p && FLoInParentChain(p,source)) { tmpl=p; break; }
        if (tmpl) pg=PloPcCloneIntoWorld(psw,tmpl,true,static_cast<ALO*>(copy));
    }
    if (pg) SetSoGauge3(copy,pg); // registers also newly cloned gauge; doesn't reuse the original's owner.
    return pg;
}

void StartEnhancedCarm(SW* psw)
{
    SyncEnhancedWorld(psw);
    auto& e=s_enhCarm;
    if (e.active || e.preparing) { s_enhCarmPending=false; Status(e.status); return; }
    const bool retry=s_enhCarmPending;
    s_enhCarmPending=false;
    if (FPcCarmLabActive()) {Status("Stop Animation Lab first");return;}
    auto fail=[&](const char* reason) { e.status=reason; Status(reason); };
    if (!FEnhancedFreeRoam(psw,true)) { fail("Enhanced: free exploration only (no job / split screen)"); return; }
    LO* prev=PloPoCurrent(psw);
    if (!prev || (prev->oid<24 || prev->oid>26) || NPoEnabled(prev)!=1 || !prev->fInWorld)
    { fail("Enhanced: select a gang member on foot first"); return; }
    if (const STEP* st=PstepFromLo(prev); !st || !st->pxpFloor)
    { fail("Enhanced: stand on solid ground first"); return; }
    if (IdefPcCharPuppet()>=0 || IdefPcCharSlyOutfit()>=0 || FPcCharPending() || FPcRcActive())
    { fail("Enhanced: turn off other extras first"); return; }
    if (!e.copy)
    {
        e.source=(retry && EnhancedSourceState3(EnhancedCharacter3::Carmelita)==PCKWS_Ready)?PloKeptFind(EnhancedSourceDef3(EnhancedCharacter3::Carmelita).world,28,sly3::CID_CARMELITA):PloEnhancedSource(psw);
        if (!e.source)
        {
            // Use the engine's existing kept-world loader (also used by the local character selector).
            if (EnhancedSourceState3(EnhancedCharacter3::Carmelita)==PCKWS_None) { RequestEnhancedSource3(EnhancedCharacter3::Carmelita); }
            if (EnhancedSourceState3(EnhancedCharacter3::Carmelita)==PCKWS_Loading) { s_enhCarmPending=true; fail("Enhanced: loading native template; automatic retry"); return; }
            e.source=PloKeptFind(EnhancedSourceDef3(EnhancedCharacter3::Carmelita).world,28,sly3::CID_CARMELITA);
        }
        if (!e.source) { s_enhCarmPending=false; fail("Enhanced: native template unavailable"); return; }
        if (FEnhLive(psw,e.source)) PrintEnhancedState(psw,"source",e.source);
        else std::printf("enhanced carm: source from kept world oid=%d\n",e.source->oid);
        e.copy=PloPcClonePlayableCarm3(psw,e.source);
        if (!e.copy) {
            // A rejected resident copy must not take over the controller.
            // Try the clean kept-world template once, also asynchronously.
            if(EnhancedSourceState3(EnhancedCharacter3::Carmelita)==PCKWS_None){RequestEnhancedSource3(EnhancedCharacter3::Carmelita);}
            if(EnhancedSourceState3(EnhancedCharacter3::Carmelita)==PCKWS_Loading){s_enhCarmPending=true;fail("Enhanced: loading clean template; automatic retry");return;}
            LO* clean=PloKeptFind(EnhancedSourceDef3(EnhancedCharacter3::Carmelita).world,28,sly3::CID_CARMELITA);
            if(clean && clean!=e.source){e.source=clean;e.copy=PloPcClonePlayableCarm3(psw,clean);}
            if(!e.copy){s_enhCarmPending=false;fail("Enhanced: invalid native skeleton; original kept");return;}
        }
    }
    if (!FEnhLive(psw,e.copy) || !PguardFromLo(e.copy))
    { fail("Enhanced: clone missing; reload world"); return; }
    if(!FValidatePcPlayableCarm3(psw,e.copy)){
        if(e.gauge&&FEnhLive(psw,e.gauge))FShowGauge3(e.gauge,false);
        if(e.copy->fInWorld)RemoveLo(psw,e.copy);
        e.copy=nullptr;e.gauge=nullptr;fail("Enhanced: invalid skeleton; original kept");return;
    }
    // Spawn at the existing player BEFORE enabling the new controller.
    // Pool copies inherit the template's activation kind (sometimes "never").
    e.copy->fRemoveAtStart=false;
    if (!e.copy->fInWorld) AddLo(psw,e.copy);
    if (!e.copy->fInWorld) { fail("Enhanced: clone could not enter world"); return; }
    TeleportActor(e.copy,prev);
    SetAloVelocityTo(static_cast<ALO*>(e.copy),glm::vec3(0.f));
    SetLoSt(psw,e.copy,1);
    SetLoMask(psw,e.copy,0xff);
    CheckLoRootNow(psw,e.copy);
    auto* body=static_cast<ALO*>(e.copy);
    body->gFade=1.0f;
    SetLoVisible(psw,e.copy,true);
    HidePcImportedIdleStatusFx3(psw,e.copy,APcImportedIdleStatusFx3(psw,e.copy));
    PrintEnhancedState(psw,"placed",e.copy);
    e.previous=prev;
    e.previousInWorld=prev->fInWorld;
    s_enhCarmPending=false;
    e.preparing=true;
    e.verifyFrames=45;
    e.lightGroups=0;
    e.status="Verifying private native body...";
    Status(e.status);
}

void UpdateEnhancedCarm(SW* psw)
{
    SyncEnhancedWorld(psw);
    auto& e=s_enhCarm;
    if(e.preparing){
        if(!FEnhancedFreeRoam(psw,true)||!FEnhLive(psw,e.copy)||!e.copy->fInWorld||
           !FEnhLive(psw,e.previous)||PloPoCurrent(psw)!=e.previous){
            EndEnhancedCarm(psw,"Enhanced: preparation cancelled; original kept");return;
        }
        if(!FEnhancedBodyDrawn(psw,e.copy)){
            if(--e.verifyFrames<=0)EndEnhancedCarm(psw,"Enhanced: body not drawable; original kept");
            return;
        }
        auto* pg=PguardFromLo(e.copy);
        if(!pg){EndEnhancedCarm(psw,"Enhanced: no controller; original kept");return;}
        // Commit only after the body is visible and the old player still
        // controls the same seat. Register Enhanced BEFORE the native job.
        TeleportActor(e.copy,e.previous);
        SetAloVelocityTo(static_cast<ALO*>(e.copy),glm::vec3(0.f));
        EnablePo(psw,e.copy,1);
        if(PloPoCurrent(psw)!=e.copy||NPoEnabled(e.copy)!=1){
            EndEnhancedCarm(psw,"Enhanced: controller not assigned");return;
        }
        if(IPlayerCarm3(e.copy)>=0)SetCarmPlayer3(e.copy,-1);
        ResetGuard(e.copy,nullptr);
        ApplyGuardScaleOption3(pg);
        if(pg->n338<=0)pg->n338=40;
        pg->n33C=pg->n338;
        SetCarmEnhancedPlayer3(e.copy);
        SetPlayer0Character3(psw,e.copy);
        if(IPlayerCarm3(e.copy)!=0||!PjobFind(pg,CID_JOBCARM3)){
            PrintEnhancedState(psw,"no player job",e.copy);
            EndEnhancedCarm(psw,"Enhanced: native player reaction unavailable");return;
        }
        e.active=true;e.preparing=false;e.verifyFrames=0;
        CutCm(&g_cm);
        SetLoSt(psw,e.copy,1);CheckLoRootNow(psw,e.copy);SetLoVisible(psw,e.copy,true);
        if(FEnhLive(psw,e.previous)&&e.previousInWorld&&e.previous!=split3::PloPlayer(psw,1))RemoveLo(psw,e.previous);
        if(e.light)e.lightGroups=SetCarmEnhancedFlash3(e.copy,true);
        if(!e.gauge&&e.source)e.gauge=PloEnhancedGauge(psw,e.source,e.copy);
        if(FEnhLive(psw,e.gauge)){
            if(!e.gauge->fInWorld)AddLo(psw,e.gauge);
            SetSoGauge3(e.copy,e.gauge);SetGaugePlayer3(e.copy);
        }
        split3::SyncFreeRoamPlayer0(psw,true);
        e.status=e.gauge?"Active (body verified; native HUD)":"Active (body verified; no native HUD)";
        PrintEnhancedState(psw,"body verified, controller committed",e.copy);
        PrintEnhancedAnimationCatalogue(e.copy);
        Status(e.status);
        return;
    }
    if (!e.active) {
        if(s_enhCarmPending && EnhancedSourceState3(EnhancedCharacter3::Carmelita)!=PCKWS_Loading && FEnhancedFreeRoam(psw,true))StartEnhancedCarm(psw);
        return;
    }
    if(!FEnhLive(psw,e.copy)||!e.copy->fInWorld||PloPoCurrent(psw)!=e.copy||
       IPlayerCarm3(e.copy)!=0||!PguardFromLo(e.copy)||!FEnhancedFreeRoam(psw,true)){
        PrintEnhancedState(psw,"activation lost",FEnhLive(psw,e.copy)?e.copy:nullptr);
        EndEnhancedCarm(psw,"Off (player/world/mode changed)");
        return;
    }
    PrepareCarmEnhancedShots3(psw,e.source);
}

// ------------------------------------------------------------ names
const char* PchzCharacter(const LO* plo)
{
    if (FIsLoDerivedFrom(plo, S3CID(0x35))) return "Sly";
    if (FIsLoDerivedFrom(plo, S3CID(0x37))) return "Bentley";
    if (FIsLoDerivedFrom(plo, S3CID(0x36))) return "Murray";
    if (FIsLoDerivedFrom(plo, S3CID(0x46))) return "Safe house";
    return nullptr;
}

std::string StrPlayer(LO* plo)
{
    if (!plo) return "none";
    const char* pchz = PchzCharacter(plo);
    char ach[64];
    std::snprintf(ach, sizeof ach, "%s %d", pchz ? pchz : "object", plo->oid);
    return ach;
}

// The world files of the 44 world records (the disc's names, as the prototype's Load menu lists them; record 18,
// the castle's interior, has no file on the retail disc).
const char* const s_apchzWorldFile[44] = {
    "jb_intro", "dvd_menu", "f_nightclub_exterior", "f_nightclub_cellar", "f_nightclub_disco", "f_nightclub_heist",
    "f_nightclub_moulinrouge", "f_nightclub_waterpump", "i_palace_ext", "i_palace_int", "i_palace_basement",
    "i_palace_ballroom", "i_temple_ext", "i_temple_int", "p_prison_ext", "p_prison_int", "p_prison_vault", "p_castle_ext",
    "p_castle_int", "p_castle_waterrails", "p_castle_guardbreak", "p_castle_wolftomb", "p_castle_heist",
    "p_castle_ewoktrainer", "p_castle_ewoktomb", "p_castle_ewokhall", "p_castle_ewokwater", "c_train_ext",
    "c_train_cabins", "c_train_a", "c_train_b", "c_train_c", "c_sawmill_ext", "c_sawmill_mulch", "c_sawmill_burn",
    "c_sawmill_lighthouse", "c_sawmill_bearcave", "c_sawmill_boss", "a_blimp_ext", "a_blimp_int",
    "a_blimp_engine_room_murray", "a_blimp_engine_room_bentley", "a_blimp_engine_room_jt", "a_blimp_boss_final"};

// a world record's place in the game's progress ("episode.nightclub.level.cellar"): its last part
std::string StrWorldKey(int iwrec, std::string* pstrEpisode = nullptr)
{
    const std::vector<WREC>& awrec = AwrecWorlds();
    if (iwrec < 0 || iwrec >= int(awrec.size())) return "?";
    const std::vector<int16_t> akey(awrec[size_t(iwrec)].an.begin(), awrec[size_t(iwrec)].an.end());
    const std::string s = StrProgressKey(akey);   // episode.<name>.level.<level>
    std::vector<std::string> as;
    for (size_t i = 0, j; i <= s.size(); i = j + 1)
    {
        j = s.find('.', i);
        if (j == std::string::npos) j = s.size();
        as.push_back(s.substr(i, j - i));
    }
    if (pstrEpisode) *pstrEpisode = as.size() > 1 ? as[1] : "";
    return as.empty() ? s : as.back();
}

std::string StrWorldName(int iwrec)
{
    // (Sly 3: the executable's world names, "m_ext"; the worlds are indexed 0..39, game/sly3.h)
    if (const std::string name = g_disc.SzWorldElf(iwrec); !name.empty()) return name;
    const std::vector<WREC>& awrec = AwrecWorlds();
    if (iwrec < 0 || iwrec >= int(awrec.size())) return "?";
    if (iwrec == 0) return "Prologue (Cairo museum)";
    if (iwrec == 1) return "Episode menu (front end)";
    std::string strEp;
    std::string s = StrWorldKey(iwrec, &strEp);
    for (char& ch : s) if (ch == '_') ch = ' ';
    if (!s.empty()) s[0] = char(std::toupper(uint8_t(s[0])));
    if (awrec[size_t(iwrec)].fMain) s = "Hub (" + s + ")";
    return s;
}

std::string StrEpisodeName(int iep)
{
    return sly3::SzEpisode(iep);   // (Sly 3's episodes: MultiPlayer, Intro, Trainer, Venice .. Isle)
    if (iep == 0) return "Prologue";
    std::string s = s_psw ? StrLocalized(s_psw, IdText(0x6D + iep)) : std::string();
    char ach[32];
    std::snprintf(ach, sizeof ach, "Episode %d", iep);
    if (s.empty() || s.size() > 60) return ach;
    return std::string(ach) + ": " + s;
}

// ------------------------------------------------------------ actions
// The current player made `plo` (the prototype's "Set Current Character with Match"): the new one put into the world
// at the old one's place (vt slot 8 AddLo, slot 38 TeleportActor), the old one out (slot 9), the pad and the camera
// to the new one (slot 79 EnablePo, as the safe house does), its moves reset (slot 88 (0): its ground state).
void SwitchCharacter(SW* psw, LO* plo)
{
    LO* pcur = PloPoCurrent(psw);
    if (!plo || plo == pcur) return;
    if(s_pandaPilot.active||s_pandaPilot.pending){StopPandaPilot(psw,"Off (character switch)");pcur=PloPoCurrent(psw);}
    if (s_enhCarm.active||s_enhCarm.preparing||s_enhCarmPending) { EndEnhancedCarm(psw,"Off (character switch)"); pcur=PloPoCurrent(psw); }
    if (plo == pcur) { Status("character: " + StrPlayer(plo)); return; }
    if (!plo->fInWorld) AddLo(psw, plo);
    const bool fCurChar = pcur && FIsLoDerivedFrom(pcur, S3CID(0x34));
    if (fCurChar) TeleportActor(plo, pcur);
    if (fCurChar) RemoveLo(psw, pcur);
    EnablePo(psw, plo, 1);
    if (void* pv = PvNativeVt(plo, 88)) reinterpret_cast<void (*)(LO*, int)>(pv)(plo, 0);
    CutCm(&g_cm);
    Status("character: " + StrPlayer(plo) + " (was " + StrPlayer(pcur) + ")");
}

void TeleportPlayer(SW* psw, LO* plodest)
{
    LO* pcur = PloPoCurrent(psw);
    if (!pcur || !plodest || !FIsLoDerivedFrom(pcur, S3CID(0x30))) return;
    TeleportActor(pcur, plodest);
    if (s_ploNoclip == pcur)
    {
        // (the noclip continues from there)
        if (FIsLoDerivedFrom(plodest, S3CID(0x30))) s_posNoclip = PosAloCenter(static_cast<ALO*>(plodest));
        else s_posNoclip = PosLoWorld(plodest);
    }
    CutCm(&g_cm);
    Status("teleported " + StrPlayer(pcur) + " to object " + std::to_string(plodest->oid));
}

// ------------------------------------------------------------ noclip
glm::mat3 MatHeading(float rad)
{
    const float c = std::cos(rad), s = std::sin(rad);
    return glm::mat3(glm::vec3(c, s, 0.0f), glm::vec3(-s, c, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
}

void PlaceNoclip(LO* plo)
{
    ALO* palo = static_cast<ALO*>(plo);
    const glm::mat3 mat = MatHeading(s_radNoclip);
    if (STEP* pstep = PstepFromLo(plo))
    {
        // as the actors' teleport (TeleportActor, slot 38): slot 29 at the point less the base offset, slot 30
        const glm::vec3 vecBase(pstep->vecBase);
        SetStepPos(pstep, s_posNoclip - mat * vecBase);
        SetStepRotation(pstep, mat);
        pstep->pxpFloor = nullptr;
        if (ACTOR* pa = PactorFromLo(plo))
        {
            pa->safe.c = 0;
            pa->posCmTarget = glm::vec4(s_posNoclip + glm::vec3(0, 0, 1) * pa->sHeight, 2.0f);
        }
    }
    else
    {
        SetAloPos(palo, s_posNoclip);
        SetAloRotation(palo, mat);
    }
    SetAloVelocityTo(palo, glm::vec3(0.0f));
    SetAloAngVelocityTo(palo, glm::vec3(0.0f));
}

void BeginNoclip(SW* psw)
{
    LO* plo = PloPoCurrent(psw);
    if (!plo || !FIsLoDerivedFrom(plo, S3CID(0x30)) || FIsLoDerivedFrom(plo, S3CID(0x46)))
    {
        Status("noclip: no player to fly");
        s_fNoclipWant = false;
        return;
    }
    ALO* palo = static_cast<ALO*>(plo);
    s_ploNoclip = plo;
    s_serialNoclip = psw->serial;
    const XF* pxf = PxfPos(palo);
    const glm::mat4 m = pxf ? pxf->matWorld : MatWorldOfAlo(palo);
    STEP* pstep = PstepFromLo(plo);
    s_posNoclip = glm::vec3(m * glm::vec4(pstep ? glm::vec3(pstep->vecBase) : glm::vec3(0.0f), 1.0f));
    s_radNoclip = pstep ? RadStepHeading(pstep) : std::atan2(m[0].y, m[0].x);
    // the camera follows the flight: the actor's camera target fixed at the point (+0x1044, as the scripted events
    // 0x161 do), else its focus stays near the floor it left
    if (ACTOR* pa = PactorFromLo(plo))
    {
        s_f1044Saved = pa->f1044;
        pa->f1044 = 1;
    }
    Status("noclip on: " + StrPlayer(plo));
}

void EndNoclip(SW* psw, bool fWorldGone)
{
    LO* plo = s_ploNoclip;
    s_ploNoclip = nullptr;
    if (!fWorldGone && plo && psw)
    {
        ALO* palo = static_cast<ALO*>(plo);
        SetAloVelocityTo(palo, glm::vec3(0.0f));
        SetAloAngVelocityTo(palo, glm::vec3(0.0f));
        if (STEP* pstep = PstepFromLo(plo)) pstep->pxpFloor = nullptr;
        if (ACTOR* pa = PactorFromLo(plo)) pa->f1044 = s_f1044Saved;
        Status("noclip off: " + StrPlayer(plo) + " back to normal physics");
    }
}

void StepNoclip(SW* psw)
{
    LO* plo = s_ploNoclip;
    const JOYPS2& j = JoyFor(2);
    const float dt = g_clock.dt40 > 0.0f ? g_clock.dt40 : 1.0f / 60.0f;
    // (JOYPS2's buttons are in the game's layout: the libpad bits byte-swapped)
    using sly2actions::Action;
    const bool advanced = sly2actions::Active();
    auto held = [&](Action action, uint32_t grfLibpad) {
        return advanced ? sly2actions::Held(action) : (j.grfbtn & GrfbtnPs2FromLibpad(grfLibpad)) != 0;
    };
    float speed = 1100.0f;
    if (held(Action::NoclipFast, BTN_R1)) speed *= 4.0f;
    if (held(Action::NoclipSlow, BTN_L1)) speed *= 0.25f;
    // the stick moves level, relative to the camera's heading; the buttons up and down
    glm::vec3 fwd(g_cm.mat[0].x, g_cm.mat[0].y, 0.0f);
    if (glm::length(fwd) < 1e-3f) fwd = glm::vec3(g_cm.mat[2].x, g_cm.mat[2].y, 0.0f);   // (looking straight down)
    fwd = glm::length(fwd) > 1e-6f ? glm::normalize(fwd) : glm::vec3(1, 0, 0);
    const glm::vec3 left(-fwd.y, fwd.x, 0.0f);
    glm::vec3 v = fwd * j.y - left * j.x;
    float dz = 0.0f;
    if (held(Action::NoclipAscend, BTN_Cross | BTN_R2)) dz += 1.0f;
    if (held(Action::NoclipDescend, BTN_Circle | BTN_L2)) dz -= 1.0f;
    v.z += dz;
    if (glm::length(v) > 1.0f) v = glm::normalize(v);
    s_posNoclip += v * speed * dt;
    if (std::fabs(v.x) + std::fabs(v.y) > 0.05f) s_radNoclip = std::atan2(v.y, v.x);
    PlaceNoclip(plo);
    CheatRefillPlayers(psw);   // (the hazards flown through do not end the flight)
    if (static const bool s_fPrint = std::getenv("SLY2N_DEBUGMENUPRINT") != nullptr; s_fPrint)
    {
        const glm::vec3 c = PosAloCenter(static_cast<ALO*>(plo));
        std::printf("noclip t %.2f point %.0f %.0f %.0f center %.0f %.0f %.0f stick %.2f %.2f btn 0x%X cam %.2f %.2f %.2f\n", g_clock.t,
                    s_posNoclip.x, s_posNoclip.y, s_posNoclip.z, c.x, c.y, c.z, j.x, j.y, j.grfbtn, fwd.x, fwd.y, fwd.z);
    }
}

// ------------------------------------------------------------ the pages
// ------------------------------------------------------------ Extras (pccharacter.h)
// a row's short label: "Carmelita (Prologue)" -> "Prologue", "Tango (Episode 2)" stays
std::string StrShortName(int idef)
{
    std::string str = PcCharDef(idef).pchzName;
    const std::string strCarm = "Carmelita (";
    if (str.rfind(strCarm, 0) == 0 && str.size() > strCarm.size() && str.back() == ')') str = str.substr(strCarm.size(), str.size() - strCarm.size() - 1);
    return str;
}

std::string StrRowState(int idef, int idefCur, int idefWant)
{
    if (idef == idefWant) return "(loading)";
    if (idef == idefCur) return "(current)";
    return "";
}

int CRowsOfKind(PCCHARK kind, int iep)
{
    int c = 0;
    for (int idef = 0; idef < CPcCharDefs(); ++idef)
        if (PcCharDef(idef).kind == kind && (iep < 0 || PcCharDef(idef).iep == iep)) ++c;
    return c;
}

std::string StrKindSummary(PCCHARK kind)
{
    const PCCHARCTRL* pctrl = PPcCharController(kind);
    const int idef = pctrl && pctrl->pfnCurrent ? pctrl->pfnCurrent() : -1;
    if (idef >= 0 && idef < CPcCharDefs()) return PcCharDef(idef).pchzName;
    return CRowsOfKind(kind, -1) ? "" : "(none yet)";
}

std::string StrCharsSummary()
{
    std::string str;
    if (IdefPcCharPuppet() >= 0) str = PcCharDef(IdefPcCharPuppet()).pchzName;
    if (IdefPcCharSlyOutfit() >= 0) str += (str.empty() ? "" : ", ") + std::string("Sly: ") + StrShortName(IdefPcCharSlyOutfit());
    if (IdefPcCharPuppetWanted() >= 0 || IdefPcCharSlyOutfitWanted() >= 0) str += (str.empty() ? "" : " ") + std::string("(loading)");
    return str;
}

std::string StrExtrasSummary()
{
    std::string str = StrCharsSummary();
    for (PCCHARK kind : {PCCHARK_Guard, PCCHARK_Boss})
    {
        const PCCHARCTRL* pctrl = PPcCharController(kind);
        const int idef = pctrl && pctrl->pfnCurrent ? pctrl->pfnCurrent() : -1;
        if (idef >= 0 && idef < CPcCharDefs()) str += (str.empty() ? "" : ", ") + std::string(PcCharDef(idef).pchzName);
    }
    return str;
}

// The guard / boss rows (of the episode, or all: iep -1), chosen through the kind's controller (pcguard.cpp); a second
// choice of the current row turns it off. No controller: dimmed.
void AddKindRows(std::vector<ITEM>& a, PCCHARK kind, int iep)
{
    const PCCHARCTRL* pctrl = PPcCharController(kind);
    const int idefCur = pctrl && pctrl->pfnCurrent ? pctrl->pfnCurrent() : -1;
    if (pctrl && idefCur >= 0)
    {
        ITEM it;
        it.label = "Off";
        it.pfn = [kind] {
            Defer([kind](SW* p) {
                if (const PCCHARCTRL* pc = PPcCharController(kind); pc && pc->pfnRequest) pc->pfnRequest(p, -1);
                Status("guest: off");
            });
        };
        a.push_back(std::move(it));
    }
    for (int idef = 0; idef < CPcCharDefs(); ++idef)
    {
        const PCCHARDEF& def = PcCharDef(idef);
        if (def.kind != kind || (iep >= 0 && def.iep != iep)) continue;
        ITEM it;
        it.label = def.pchzName;
        const char* pchzStatus = pctrl && pctrl->pfnStatus ? pctrl->pfnStatus(idef) : nullptr;
        it.value = pchzStatus ? pchzStatus : idef == idefCur ? "(current)" : "";
        it.fDim = !pctrl || !pctrl->pfnRequest;
        if (!it.fDim)
            it.pfn = [kind, idef, idefCur] {
                Defer([kind, idef, idefCur](SW* p) {
                    if (const PCCHARCTRL* pc = PPcCharController(kind); pc && pc->pfnRequest) pc->pfnRequest(p, idef == idefCur ? -1 : idef);
                    Status(std::string("guest: ") + (idef == idefCur ? "off" : PcCharDef(idef).pchzName));
                });
            };
        a.push_back(std::move(it));
    }
    if (a.empty())
    {
        ITEM it;
        it.label = "(none yet)";
        it.fDim = true;
        a.push_back(std::move(it));
    }
}

// the sliders' stops (the original's values marked 1x)
const float s_agGravity[] = {0.1f, 0.17f, 0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 5.0f};
const float s_asScale[] = {0.05f, 0.1f, 0.2f, 0.33f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 5.0f, 10.0f, 25.0f};

template <size_t N>
int IStop(const float (&ag)[N], float g)
{
    int ibest = 0;
    for (int i = 0; i < int(N); ++i)
        if (std::fabs(std::log(ag[i] / g)) < std::fabs(std::log(ag[ibest] / g))) ibest = i;
    return ibest;
}

// "|----+-----|  0.5x" (the bar's notch at the value, 1x a tick)
template <size_t N>
std::string StrSlider(const float (&ag)[N], float g)
{
    const int i = IStop(ag, g);
    std::string s = "<";
    for (int k = 0; k < int(N); ++k) s += k == i ? "O" : ag[k] == 1.0f ? "|" : "-";
    char ach[24];
    std::snprintf(ach, sizeof ach, ">  %gx", g);
    return s + ach;
}

template <size_t N>
float GStep(const float (&ag)[N], float g, int dir) { return ag[std::clamp(IStop(ag, g) + dir, 0, int(N) - 1)]; }

std::string StrButtons(const uint32_t* an, int c)
{
    std::string s;
    for (int i = 0; i < c; ++i)
    {
        if (i) s += " ";
        switch (an[i])
        {
        case 0x8000: s += "Left"; break;
        case 0x4000: s += "Down"; break;
        case 0x2000: s += "Right"; break;
        case 0x1000: s += "Up"; break;
        case 0x0008: s += "R1"; break;
        case 0x0004: s += "L1"; break;
        case 0x0002: s += "R2"; break;
        case 0x0001: s += "L2"; break;
        default: s += "?"; break;
        }
    }
    return s;
}

std::vector<ITEM> AitemPage(const PAGE& page, std::string* pstrTitle)
{
    std::vector<ITEM> a;
    SW* psw = s_psw;
    auto item = [&](const std::string& label, std::function<void()> pfn, const std::string& value = "", bool fSave = false) {
        ITEM it;
        it.label = label;
        it.value = value;
        it.fSave = fSave;
        it.pfn = std::move(pfn);
        a.push_back(std::move(it));
        return &a.back();
    };
    switch (page.pagek)
    {
    case PK_Root:
        *pstrTitle = std::string("Sly 3: Honor Among Thieves PC Port (") + PchzPortVersion() + ")";
        item("Warps...", [] { Push(PK_Episodes); });
        item("Character...", [] { Push(PK_Character); }, StrPlayer(PloPoCurrent(psw)));
        // (Extras: Sly 2's guest characters, guards and bosses (pccharacter.h: Sly 2's worlds and classes); not for
        // Sly 3 yet)
        if (ITEM* pit = item("Extras...", nullptr, "(not for Sly 3 yet)")) pit->fDim = true;
        item("Carmelita Enhanced...", [] { Push(PK_EnhancedCarm); }, s_enhCarm.status);
        item("Panda King Enhanced (solo)", [] { Defer([](SW* p){StartPandaPilot(p);}); }, s_pandaPilot.status);
        item("Octavio Enhanced (solo pilot)", [] { Defer([](SW* p){StartGuestTest(p);},false); }, (s_guestTest.tsao||s_guestTest.ecto||s_guestTest.baron)?"Off":s_guestTest.status);
        item("Tsao Enhanced (combat pilot)", [] { Defer([](SW* p){StartGuestTest(p,true);},false); }, s_guestTest.tsao?s_guestTest.status:"Off");
        item("Ecto Enhanced (solo pilot)", [] { Defer([](SW* p){StartGuestTest(p,false,true);},false); }, s_guestTest.ecto?s_guestTest.status:"Off");
        item("Baron Rojo Enhanced (solo pilot)", [] { Defer([](SW* p){StartGuestTest(p,false,false,true);},false); }, s_guestTest.baron?s_guestTest.status:"Off");
        item("SplitScreen...", [] { Push(PK_FreeRoamSplit); }, StrOnOff(split3::FFreeRoam()));
        item("AI Population...", [] { Push(PK_AiPopulation); });
        item("Baron Animation Lab...", [] { Push(PK_CarmLab,1); }, FPcBaronLabActive()?"Active":"Off");
        item("Noclip", [] {
            s_fNoclipWant = !s_fNoclipWant;
            if (s_fNoclipWant) Close();
        }, StrOnOff(s_fNoclipWant));
        item("Teleport...", [] { Push(PK_Teleport); });
        item("Jobs...", [] { Push(PK_Jobs); });
        item("Player...", [] { Push(PK_Player); });
        item("Speed...", [] { Push(PK_Speed); }, s_fTimeFrozen ? std::string("Frozen") : cane::debugmenu::strSpeed(s_rSpeed));
        item("Free Camera...", [] { Push(PK_FreeCam); },
             g_fDebugFreeCam ? std::string("Free Camera") : s_freeze != Freeze::Off ? std::string("Freeze: ") + cane::debugmenu::freezeName(s_freeze) : std::string("Off"));
        item("Display...", [] { Push(PK_Display); });
        item("Cheat Codes...", [] { Push(PK_Cheats); });
        item("Reset World", [psw] {
            const int iwrec = g_transition.iwrecCur;
            if (iwrec < 0) return;
            RequestWorldWarp(psw, iwrec, sly3::POINT_DEFAULT, -1);
            Status("reset: world " + std::to_string(iwrec) + " reloaded at its entrance");
            Close();
        }, StrWorldName(g_transition.iwrecCur));
        item("Close", [] { Close(); });
        break;
    case PK_Cheats:
        *pstrTitle = "Cheat Codes (pause or episode menu)";
        for (int i = 0; i < CCheatCodes(); ++i)
        {
            const CHEATDESC d = CheatCodeDesc(i);
            item(d.pchzName, [i] { Defer([i](SW* p) {
                if (const char* error = RunCheatCode(p, i)) Status(error);
                else Status(std::string("cheat: ") + CheatCodeDesc(i).pchzName);
                s_note.show(s_strStatus);
            }); },
                 StrButtons(d.an, 6) + (i == IcheatLast() ? "  (last)" : ""), d.fSave);
        }
        break;
    case PK_Episodes:
        *pstrTitle = "Warps: Episode";
        for (int iep = sly3::EP_Intro; iep < sly3::EP_Max; ++iep)
            item(StrEpisodeName(iep) + "...", [iep] { Push(PK_Worlds, iep); },
                 iep == g_disc.IepisodeOfWorld(g_transition.iwrecCur) ? "(current)" : "");
        break;
    case PK_Worlds:
    {
        *pstrTitle = "Warps: " + StrEpisodeName(page.arg);
        // (Sly 3's 40 worlds by their episode, 0x2EDF10; the Intro's page also lists the game menu and the
        // MultiPlayer worlds)
        for (int i = 0; i < sly3::CWORLD; ++i)
        {
            const int iep = g_disc.IepisodeOfWorld(i);
            if (iep != page.arg && !(page.arg == sly3::EP_Intro && iep == sly3::EP_MultiPlayer)) continue;
            const bool fFile = g_disc.FkWorld(i).cb != 0;
            ITEM* pit = item(StrWorldName(i), fFile ? std::function<void()>([psw, i] {
                RequestWorldWarp(psw, i, sly3::POINT_DEFAULT, -1);
                Status("warp: world " + std::to_string(i) + " " + StrWorldName(i));
                Close();
            }) : std::function<void()>(), (i == g_transition.iwrecCur ? "(current) " : "") + std::string("world ") + std::to_string(i));
            pit->fDim = !fFile;
        }
        break;
    }
    case PK_Character:
    {
        *pstrTitle = "Character";
        LO* pcur = PloPoCurrent(psw);
        std::vector<LO*> aplo;
        for (CID cid : {S3CID(0x35), S3CID(0x37), S3CID(0x36)})
            for (LO* plo : AploOfClass(psw, cid))
                if (std::find(aplo.begin(), aplo.end(), plo) == aplo.end()) aplo.push_back(plo);
        const bool fSafeHouse = pcur && FIsLoDerivedFrom(pcur, S3CID(0x46));
        if (fSafeHouse)
        {
            ITEM* pit = item("(in the safe house: choose there, or leave it first)", nullptr);
            pit->fDim = true;
        }
        for (LO* plo : fSafeHouse ? std::vector<LO*>() : aplo)
        {
            std::string value = plo == pcur ? "(current)" : plo->fRemoved || !plo->fInWorld ? "(not in the world)" : "";
            item(StrPlayer(plo), [plo] { Defer([plo](SW* p) { SwitchCharacter(p, plo); }); }, value);
        }
        if (aplo.empty() && !fSafeHouse)
        {
            ITEM* pit = item("(no playable character in this world)", nullptr);
            pit->fDim = true;
        }
        break;
    }
    // PC addition (pccharacter.h, pcloader.h): guest characters, guards and bosses from other worlds' files, debug only.
    // A model whose world is not kept yet is loaded while this world runs (no reload); the choice applies when ready.
    case PK_Extras:
        *pstrTitle = "Extras";
        item("Characters...", [] { Push(PK_ExtrasChars); }, StrCharsSummary());
        item("Guards...", [] { Push(PK_ExtrasGuardEps); }, StrKindSummary(PCCHARK_Guard));
        item("Bosses...", [] { Push(PK_ExtrasBosses); }, StrKindSummary(PCCHARK_Boss));
        break;
    case PK_ExtrasChars:
    {
        *pstrTitle = "Extras: Characters";
        const int idefSly = IdefPcCharSlyOutfit(), idefSlyWant = IdefPcCharSlyOutfitWanted();
        item("Sly...", [] { Push(PK_ExtrasSly); },
             idefSlyWant >= 0 ? StrShortName(idefSlyWant) + " (loading)" : idefSly >= 0 ? StrShortName(idefSly) : std::string("Normal"));
        const int idef = IdefPcCharPuppet(), idefWant = IdefPcCharPuppetWanted();
        item("Carmelita...", [] { Push(PK_ExtrasCarm); },
             idefWant >= 0 ? StrShortName(idefWant) + " (loading)" : idef >= 0 ? StrShortName(idef) : std::string("Off"));
        // (pcrc.h: Bentley's RC chopper, flown in this world from world 8's file; again: back to the player where it stood)
        item("Bentley's RC chopper", [] {
            Defer([](SW* p) {
                const bool fOn = !FPcRcActive();
                RequestPcRc(p, fOn);
                Status(fOn ? "RC chopper: left stick fly / turn, R2 / L2 up / down, Square gun, Cross bomb" : "RC chopper: back to the player");
            });
        }, PchzPcRcStatus());
        break;
    }
    case PK_ExtrasSly:
    {
        *pstrTitle = "Extras: Sly";
        const int idefCur = IdefPcCharSlyOutfit(), idefWant = IdefPcCharSlyOutfitWanted();
        item("Normal", [] {
            Defer([](SW* p) {
                RequestPcCharSlyOutfit(p, -1);
                Status("Sly outfit: Normal");
            });
        }, idefCur < 0 && idefWant < 0 ? "(current)" : "");
        for (int idef = 0; idef < CPcCharDefs(); ++idef)
        {
            if (PcCharDef(idef).kind != PCCHARK_SlyOutfit) continue;
            item(StrShortName(idef) + " outfit", [idef] {
                Defer([idef](SW* p) {
                    RequestPcCharSlyOutfit(p, idef);
                    Status("Sly outfit: " + StrShortName(idef) + (FPcCharPending() ? " (loading its model, the world keeps running)" : ""));
                });
            }, StrRowState(idef, idefCur, idefWant));
        }
        break;
    }
    case PK_CarmLab:
    {
        *pstrTitle="Baron Animation Lab";
        item("Start preview", [] { Defer([](SW* p) {
            if (FPcCarmLabActive() && !FPcBaronLabActive())
            {Status("Stop the other Animation Lab first");return;}
            if (s_enhCarm.active || s_enhCarm.preparing || s_enhCarmPending || s_guestTest.active || s_pandaPilot.active || s_pandaPilot.pending ||
                !FEnhancedFreeRoam(p) || FPcRcActive())
            {Status("Lab: free exploration, turn off other extras");return;}
            LO* lo=PloPoCurrent(p);
            const STEP* st=lo?PstepFromLo(lo):nullptr;
            if (!st || !st->pxpFloor) {Status("Lab: stand on solid ground");return;}
            RequestPcBaronLab(p,true);
            Status(StrPcCarmLabStatus());
        }); });
        item("Stop / restore player", [] { Defer([](SW* p){RequestPcCarmLab(p,false);Status("Animation Lab off");}); });
        const bool activeHere=FPcBaronLabActive();
        if (ITEM* it=item(FPcCarmLabActive()&&!activeHere?"Other Animation Lab active":StrPcCarmLabStatus(),nullptr)) it->fDim=true;
        if (activeHere && !APcCarmLabIds().empty())
        {
            item("All native ASEGs...", []{Push(PK_CarmLabList,1);},std::to_string(APcCarmLabIds().size()));
            item("Favorites...", []{Push(PK_CarmLabFavorites,1);});
            item("Previous [PgUp]", []{PcCarmLabNext(-1);Close();});
            item("Next [PgDn]", []{PcCarmLabNext(1);Close();});
            item("Play / pause [Home]", []{PcCarmLabPause();Close();},FPcCarmLabPaused()?"Paused":"Playing");
            item("Loop", []{PcCarmLabLoop();},StrOnOff(FPcCarmLabLoop()));
            char rate[24]; std::snprintf(rate,sizeof(rate),"%.2fx",RPcCarmLabSpeed());
            ITEM* it=item("Playback speed", []{PcCarmLabSpeed(1);},rate);
            it->pfnAdjust=[](int dir){PcCarmLabSpeed(dir);};
            item("Step 1/60s [right bracket]", []{PcCarmLabStep();Close();});
            item("Restart [End]", []{PcCarmLabRestart();Close();});
            item("Toggle favorite [Insert]", []{PcCarmLabFavorite();});
        }
        break;
    }
    case PK_CarmLabList:
    case PK_CarmLabFavorites:
    {
        *pstrTitle=std::string("Baron: ")+(page.pagek==PK_CarmLabList?"Native ASEG catalogue":"Favorite ASEGs");
        if(!FPcBaronLabActive()){
            if(ITEM* it=item("Preview is not active",nullptr))it->fDim=true;
            break;
        }
        for (int oid:APcCarmLabIds())
        {
            const bool fav=FPcCarmLabFavorite(oid);
            if (page.pagek==PK_CarmLabFavorites && !fav) continue;
            item("ASEG "+std::to_string(oid),[oid]{PcCarmLabChoose(oid);Close();},fav?"*":"");
        }
        if (a.empty()) if (ITEM* it=item("No entries",nullptr)) it->fDim=true;
        break;
    }
    case PK_AiPopulation:
        *pstrTitle = "AI Population (free roam)";
        if (!FAiHub(psw))
        {
            if (ITEM* it = item("Free roam hub only", nullptr, "Unavailable")) it->fDim = true;
        }
        else
        {
            auto toggleAi = [&](const char* label, AI_POP_KIND kind) {
                item(label, [kind] { Defer([kind](SW* p) {
                    if (!FAiHub(p)) { Status("AI Population: free roam only"); return; }
                    s_aiOn[kind] = !s_aiOn[kind];
                    UpdateAiPopulation(p, true);
                    if (s_aiOn[kind]) Status("AI Population: On");
                    else Status("AI Population: Off | " + std::to_string(CAiHidden(kind)) + " hidden");
                }); }, s_aiOn[kind] ? "On" : "Off (" + std::to_string(CAiHidden(kind)) + ")");
            };
            toggleAi("Carmelita (NPC)", AI_Carmelita);
            toggleAi("Swarmers", AI_Swarmers);
            toggleAi("Guards", AI_Guards);
            item("Global Aggro", [] { Defer([](SW* p) {
                if(!FAiHub(p)) return;
                s_aiGlobalAggro=!s_aiGlobalAggro;
                Status(s_aiGlobalAggro?"Global Aggro: On":"Global Aggro: Off");
            }); }, s_aiGlobalAggro?"On":"Off");
            if (FEncounterHub(psw))
                item("Octavio (experimental)", [] { Defer([](SW* p) {
                    SyncEncounter(p);
                    if (s_encounter.active) { StopEncounter(p); Status("Octavio: Off"); }
                    else StartEncounter(p);
                }); }, s_encounter.active ? "On" : s_encounter.defeated ? "Defeated / retry" : "Off");
            if (FEncounterHub(psw))
                item("Octavio Ambient Voices", [] {
                    s_encounterAmbientVoices=!s_encounterAmbientVoices;
                    if(!s_encounterAmbientVoices) StopEncounterAmbientVoice3();
                    else s_encounter.nextVoice=g_clock.t+TEncounterVoiceInterval();
                },
                     s_encounterAmbientVoices ? "On" : "Off");
            item("Restore all", [] { Defer([](SW* p) {
                s_aiOn.fill(true);
                s_aiGlobalAggro=false;
                UpdateAiPopulation(p, true);
            }); });
        }
        break;
    case PK_FreeRoamSplit:
    {
        *pstrTitle = "Free Roam SplitScreen v0.2E.5";
        item("Split", [] { Defer([](SW* p) {
            const bool on = !split3::FFreeRoam();
            if(on && s_guestTest.active){Status("Disable guest pilot first");return;}
            if(on && (s_pandaPilot.active||s_pandaPilot.pending)){Status("Disable Panda King first");return;}
            if(on && FPcCarmLabActive()){Status("Stop Animation Lab first");return;}
            Status(split3::SetFreeRoam(p,on) ? (on ? "Split On" : "Split Off") : "Split unavailable");
        },false); }, StrOnOff(split3::FFreeRoam()));
        auto step = [](int seat,int dir) { Defer([seat,dir](SW* p) {
            if (split3::FActive() && !split3::FFreeRoam()) return;
            LO* cur = seat==0 ? PloPoCurrent(p) : split3::PloPlayer(p,1);
            int current = seat==1 ? split3::FreeRoamCharacter() : (cur ? cur->oid : 24);
            if (seat==0 && FCarmEnhancedPlayer3(cur)) current=27;
            const int count=seat==0?4:3;
            int index=(current>=24 && current<24+count)?current-24:0;
            for(int n=0;n<count;++n) {
                index=(index+(dir>0?1:count-1))%count;
                const int oid=24+index;
                if (oid==27) {
                    if (!s_enhCarm.active && cur && cur->oid>=24 && cur->oid<=26) { StartEnhancedCarm(p); split3::SyncFreeRoamPlayer0(p,true); return; }
                    continue;
                }
                LO* actor=PloFindSwPlayerByOid3(p,OID(oid));
                if (!actor || actor==cur) continue;
                if (seat==0) {
                    if (actor==split3::PloPlayer(p,1)) continue;
                    if (s_enhCarm.active && s_enhCarm.previous && s_enhCarm.previous!=split3::PloPlayer(p,1)) TeleportActor(s_enhCarm.previous,cur);
                    split3::RestoreFreeRoamCharacter3(actor);
                    SwitchCharacter(p,actor);
                    split3::SyncFreeRoamPlayer0(p,true);
                    return;
                }
                if (actor==PloPoCurrent(p)) continue;
                if (split3::SetFreeRoamCharacter(p,oid)) { Status("Player 2 selected"); return; }
            }
            Status("No other available character");
        },false); };
        ITEM* p1=item("Player 1",[step]{step(0,1);},FCarmEnhancedPlayer3(PloPoCurrent(psw))?"Carmelita Enhanced":StrPlayer(PloPoCurrent(psw)));
        p1->pfnAdjust=[step](int dir){step(0,dir);};
        const int oid=split3::FreeRoamCharacter();
        ITEM* p2=item("Player 2",[step]{step(1,1);},oid==24?"Sly":oid==25?"Bentley":"Murray");
        p2->pfnAdjust=[step](int dir){step(1,dir);};
        break;
    }
    case PK_EnhancedCarm:
    {
        *pstrTitle = "Carmelita Enhanced - native NPC v0.9.2";
        item("Activate native NPC copy", [] { Defer([](SW* p) { StartEnhancedCarm(p); }); }, s_enhCarm.status);
        item("Restore original player", [] { Defer([](SW* p) { s_enhCarmPending=false; EndEnhancedCarm(p,"Off"); Status(s_enhCarm.status); }); });
        item("Log native animation catalogue", [] { Defer([](SW* p) {
            SyncEnhancedWorld(p);
            PrintEnhancedAnimationCatalogue(FEnhLive(p,s_enhCarm.copy)?s_enhCarm.copy:PloEnhancedSource(p));
        },false); });
        item("Flashlight visuals", [] {
            const bool on=!s_enhCarm.light;
            Defer([on](SW* p) {
                SyncEnhancedWorld(p);
                s_enhCarm.light=on;
                if(s_enhCarm.active && s_enhCarm.verifyFrames==0) s_enhCarm.lightGroups=SetCarmEnhancedFlash3(s_enhCarm.copy,on);
                Status(on?"Enhanced flashlight on":"Enhanced flashlight off");
            },false);
        }, StrOnOff(s_enhCarm.light));
        item("Custom animation overrides",[]{ToggleCarmEnhancedAnimations3();},StrOnOff(FCarmEnhancedAnimations3()));
        const char* animLabels[]={"High jump clip","LT inspect clip","RT detect clip","Damage reaction clip"};
        for(int role=0;role<4;++role){
            ITEM* choice=item(animLabels[role],[role]{StepCarmEnhancedAnimChoice3(role,1);},PchzCarmEnhancedAnimChoice3(role));
            choice->pfnAdjust=[role](int dir){StepCarmEnhancedAnimChoice3(role,dir);};
        }
        ITEM* preview=item("Preview clip (stand still)",[]{PreviewCarmEnhancedAnim3();Close();},PchzCarmEnhancedAnimChoice3(4));
        preview->pfnAdjust=[](int dir){StepCarmEnhancedAnimChoice3(4,dir);};
        if(ITEM* it=item("Current custom pose",nullptr,PchzCarmEnhancedPoseStatus3()))it->fDim=true;
        if(ITEM* it=item("Last shot animation",nullptr,PchzCarmEnhancedShotStatus3()))it->fDim=true;
        for(const auto& log:AStrCarmEnhancedPoseHistory3())
            if(ITEM* it=item("Animation result",nullptr,log))it->fDim=true;
        ITEM* jumpTime=item("Directed jump time", [] { s_carmJumpTimeMode=(s_carmJumpTimeMode+1)%3; }, PchzCarmJumpTimeMode());
        jumpTime->pfnAdjust=[](int dir) { s_carmJumpTimeMode=(s_carmJumpTimeMode+(dir>0?1:2))%3; };
        item("Instakill guards / swarmers",[]{ToggleCarmEnhancedInstakill3();},StrOnOff(FCarmEnhancedInstakill3()));
        ITEM* projectile=item("Projectile type",[] {StepCarmEnhancedShotMode3(1);},PchzCarmEnhancedShotMode3());
        projectile->pfnAdjust=[](int dir){StepCarmEnhancedShotMode3(dir);};
        item("Mixed Missile",[]{ToggleCarmEnhancedMixedMissile3();},StrOnOff(FCarmEnhancedMixedMissile3()));
        if (ITEM* it=item("Selected projectile",nullptr,PchzCarmEnhancedShots3()))it->fDim=true;
        ITEM* walkRate=item("Patrol animation trim",[]{ResetCarmEnhancedWalkTrim3();},std::to_string(NCarmEnhancedWalkTrim3())+"%");
        walkRate->pfnAdjust=[](int dir){StepCarmEnhancedWalkTrim3(dir);};
        item("Dynamic pursuit (RT)",[]{ToggleCarmEnhancedPursuit3();},StrOnOff(FCarmEnhancedPursuitEnabled3()));
        if(ITEM* it=item("Pursuit state",nullptr,PchzCarmEnhancedPursuit3()))it->fDim=true;
        ITEM* rate=item("Run animation trim",[] {ResetCarmEnhancedRunTrim3();},std::to_string(NCarmEnhancedRunTrim3())+"% of sync");
        rate->pfnAdjust=[](int dir){StepCarmEnhancedRunTrim3(dir);};
        if (ITEM* it=item("Run sync (last)",nullptr,PchzCarmEnhancedRunSync3()))it->fDim=true;
        if (ITEM* it=item("Last jump scan",nullptr,PchzCarmEnhancedJumpScan3()))it->fDim=true;
        const auto& npcShots=AStrCarmNpcLaunches3();
        if (ITEM* it=item("NPC actual shots",nullptr,npcShots.empty()?"Waiting for NPC fire":std::to_string(npcShots.size())+" detected"))it->fDim=true;
        for(const auto& shot:npcShots)
            if(ITEM* it=item("NPC shot",nullptr,shot))it->fDim=true;
        if (ITEM* it=item("Walk / RB run",nullptr,"300 / 600 u/s"))it->fDim=true;
        if (ITEM* it=item("Kick / shoot",nullptr,"LB / Square"))it->fDim=true;
        if (ITEM* it=item("Shot animations",nullptr,"806 / Aim: fast moving; 70/30 idle"))it->fDim=true;
        if (ITEM* it=item("Native HUD", nullptr, s_enhCarm.gauge ? "found" : "not loaded")) it->fDim=true;
        if (ITEM* it=item("Flashlight groups", nullptr, std::to_string(s_enhCarm.lightGroups))) it->fDim=true;
        if (ITEM* it=item("Single-player free exploration only", nullptr)) it->fDim=true;
        for(const auto& detail:AStrCarmEnhancedShotScan3())
            if(ITEM* it=item("Projectile scan",nullptr,detail))it->fDim=true;
        break;
    }
    case PK_ExtrasCarm:
    {
        *pstrTitle = "Extras: Carmelita";
        const int idefCur = IdefPcCharPuppet(), idefWant = IdefPcCharPuppetWanted();
        item("Off (the player's own model)", [] {
            Defer([](SW* p) {
                RequestPcCharPuppet(p, -1);
                Status("play as: the player's own model");
            });
        }, idefCur < 0 && idefWant < 0 ? "(current)" : "");
        for (int idef = 0; idef < CPcCharDefs(); ++idef)
        {
            if (PcCharDef(idef).kind != PCCHARK_Puppet) continue;
            item(StrShortName(idef), [idef] {
                Defer([idef](SW* p) {
                    RequestPcCharPuppet(p, idef);
                    Status(std::string("play as: ") + PcCharDef(idef).pchzName + (FPcCharPending() ? " (loading her model, the world keeps running)" : ""));
                });
            }, StrRowState(idef, idefCur, idefWant));
        }
        // (her moveset on Sly: her moves, high jump and shock pistol; off: drawn over the player, its moves)
        item("Her moves", [] {
            SetPcCarmMoveset(!FPcCarmMovesetOn());
            Status(std::string("Carmelita's moves: ") + (FPcCarmMovesetOn() ? "on (her moveset on Sly, Bentley or Murray; Triangle: aim on / off)" : "off (the player's own moves)"));
        }, StrOnOff(FPcCarmMovesetOn()));
        break;
    }
    case PK_ExtrasGuardEps:
        *pstrTitle = "Extras: Guards";
        for (int iep = 0; iep <= 8; ++iep)
        {
            const int c = CRowsOfKind(PCCHARK_Guard, iep);
            if (iep == 0 && c == 0) continue;   // (Episodes 1 .. 8; the Prologue only once it has guards)
            ITEM* pit = item(StrEpisodeName(iep) + "...", [iep] { Push(PK_ExtrasGuards, iep); },
                             c ? std::to_string(c) + (c == 1 ? " guard" : " guards") : "(none yet)");
            pit->fDim = c == 0;
        }
        break;
    case PK_ExtrasGuards:
        *pstrTitle = page.arg == 0 ? std::string("Extras: Guards, Prologue") : "Extras: Guards, Episode " + std::to_string(page.arg);
        AddKindRows(a, PCCHARK_Guard, page.arg);
        break;
    case PK_ExtrasBosses:
        *pstrTitle = "Extras: Bosses";
        AddKindRows(a, PCCHARK_Boss, -1);
        break;
    case PK_Teleport:
    {
        *pstrTitle = "Teleport (in this world)";
        for (CID cid : {S3CID(0x2A), S3CID(0x29)})
            for (LO* plo : AploOfClass(psw, cid))
            {
                const glm::vec3 pos = PosLoWorld(plo);
                char ach[64];
                std::snprintf(ach, sizeof ach, "%.0f %.0f %.0f", pos.x, pos.y, pos.z);
                item(std::string(cid == S3CID(0x2A) ? "Checkpoint " : "Warp point ") + std::to_string(plo->oid),
                     [plo] { Defer([plo](SW* p) { TeleportPlayer(p, plo); }); }, ach);
            }
        if (a.empty())
        {
            ITEM* pit = item("(no checkpoints in this world)", nullptr);
            pit->fDim = true;
        }
        break;
    }
    case PK_Jobs:
    {
        *pstrTitle = "Jobs";
        if (FScripts3Active())
        {
            const JOB3* pj = g_tasks3.pjobCur;
            const TASK3* pt = g_tasks3.ptaskActive;
            const TASK3* pc = g_tasks3.ptaskCur;
            item("Native job", nullptr, pj ? "#" + std::to_string(pj->oid) : "None")->fDim = true;
            item("Active task", nullptr, pt ? "#" + std::to_string(pt->oid) + " / state " +
                std::to_string(pt->nState) : "None")->fDim = true;
            item("Task owner", nullptr, pt && pt->pjob ? "#" + std::to_string(pt->pjob->oid) :
                pt ? "Standalone" : "None")->fDim = true;
            item("Checkpoint", nullptr, pc ? "#" + std::to_string(pc->oid) : "None")->fDim = true;
            item("Free roam mission gate", nullptr, pj || pt ? "Blocked" : "Clear")->fDim = true;
            if (pj)
                item("Complete Current Job (F9)", [] { Defer([](SW*) {
                    Status(FDebugCompleteJob() ? "Native job completion requested" : "Job completion refused; check state");
                }); }, "#" + std::to_string(pj->oid), true);
            else if (pt && !pt->pjob)
                item("Finish Standalone Task", [] { Defer([](SW*) {
                    Status(FDebugFinishStandaloneTask3() ? "Standalone task closed" : "Task not closed; check native state");
                }); }, "#" + std::to_string(pt->oid), true);
            else if (pt)
                item("Task has owner but no current job", nullptr, "Inspect state")->fDim = true;
            else
                item("No active mission or task", nullptr)->fDim = true;
            item("Start a Job...", [] { Push(PK_JobList); }, "", true);
            break;
        }
        JOB* pjob = psw ? psw->tasks.pjobCur : nullptr;
        const std::string strJob = pjob && pjob->n6c != -1 ? StrLocalized(psw, pjob->n6c) : "not in a job";
        item("Complete Current Job (F9)", [] { Defer([](SW*) { FDebugCompleteJob(); }); }, strJob, true);
        item("Start a Job...", [] { Push(PK_JobList); }, "", true);
        break;
    }
    case PK_JobList:
    {
        *pstrTitle = "Start a Job (this world's jobs)";
        if (FScripts3Active())
        {
            for (const auto& up : g_tasks3.ajob)
            {
                const JOB3* pj = up.get();
                if (!pj || !pj->plo || pj->plo->fMission || !pj->ptaskFirst) continue;
                const TASK3* pt = pj->ptaskFirst;
                const int iw = pt->iworld >= 0 ? pt->iworld : g_transition.iwrecCur;
                const OID oid = pt->oid;
                const std::string label = "Job #" + std::to_string(pj->oid);
                item(label, [iw, oid] {
                    Defer([iw, oid](SW* p) {
                        RequestTaskStart(p, iw, oid);
                        Status("Native job start: task " + std::to_string(oid));
                    });
                }, FJobDone3(pj) ? "Done" : "Task #" + std::to_string(oid), true);
            }
            if (a.empty()) item("(no native jobs in this world)", nullptr)->fDim = true;
            break;
        }
        std::vector<LO*> ajob = AploOfClass(psw, S3CID(0x84));
        for (LO* plo : ajob)
        {
            JOB* pjob = dynamic_cast<JOB*>(plo);
            if (!pjob || pjob->n6c == -1 || !pjob->ptaskFirst) continue;
            TASK* ptask = pjob->ptaskFirst;
            // (the task's world; a filtered-out copy's first world as the loader saw it, else this world: as the
            // Replay Jobs list and --world W:TASK start it)
            int iwrec = ptask->iwrec;
            if (iwrec < 0)
                if (auto it = g_mpoidiwrecTask.find(ptask->oid); it != g_mpoidiwrecTask.end()) iwrec = it->second;
            if (iwrec < 0) iwrec = g_transition.iwrecCur;
            const OID oidTask = ptask->oid;
            const std::string strName = StrLocalized(psw, pjob->n6c);
            bool fDone = false;
            NTaskStateOid(pjob->ptaskLast ? pjob->ptaskLast->oid : oidTask, &fDone);
            item(strName, [psw, iwrec, oidTask, strName] {
                RequestTaskStart(psw, iwrec, oidTask);
                Status("start job \"" + strName + "\": task " + std::to_string(oidTask) + " in world " + std::to_string(iwrec));
                Close();
            }, fDone ? "(done)" : "", true);
        }
        if (a.empty())
        {
            ITEM* pit = item("(no jobs in this world: warp to a hub)", nullptr);
            pit->fDim = true;
        }
        break;
    }
    case PK_Player:
        *pstrTitle = "Player";
        item("Infinite Health and Power (F7)", [] { g_fDebugInfinite = !g_fDebugInfinite; }, StrOnOff(g_fDebugInfinite));
        // (debugphys.h) sliders: left / right; Cross back to 1x
        item("Gravity", [] { SetDebugGravity(s_psw, 1.0f); Status("gravity 1x"); }, StrSlider(s_agGravity, GDebugGravity()))->pfnAdjust = [](int dir) {
            const float g = GStep(s_agGravity, GDebugGravity(), dir);
            SetDebugGravity(s_psw, g);
            char ach[64];
            std::snprintf(ach, sizeof ach, "gravity %gx (Sly, Bentley, Murray)", g);
            Status(ach);
        };
        item("Character Scale", [] { SetDebugCharScale(1.0f); Status("character scale 1x"); }, StrSlider(s_asScale, SDebugCharScale()))->pfnAdjust = [](int dir) {
            const float s = GStep(s_asScale, SDebugCharScale(), dir);
            SetDebugCharScale(s);
            char ach[64];
            std::snprintf(ach, sizeof ach, "character scale %gx", s);
            Status(ach);
        };
        item("Refill Health and Power", [] {
            if (s_psw) CheatRefillPlayers(s_psw);
            Status("health and power refilled");
        });
        item("Unlock Gadgets, 9999 Coins, All Characters (F6)", [] { Defer([](SW* p) { DebugUnlockAll(p); Status("gadgets, coins and characters unlocked"); }); },
             "", true);
        item("Save Game Now (F5)", [] {
            Defer([](SW*) {
                const int islot = g_islotChosen >= 0 ? g_islotChosen : 0;
                Status("save: slot " + std::to_string(islot + 1) + (FWriteSaveSlot(islot) ? " written" : " not written"));
            });
        }, "slot " + std::to_string((g_islotChosen >= 0 ? g_islotChosen : 0) + 1), true);
        break;
    case PK_Speed:
    {
        *pstrTitle = "Speed (game time scale)";
        item(std::string("Freeze Time (") + cane::debugmenu::kKeyFreezeTime + ")", [] {
            SetTimeFrozen(!s_fTimeFrozen);
            if (s_fTimeFrozen) Close();
        }, StrOnOff(s_fTimeFrozen));
        for (float r : cane::debugmenu::kSpeedStops)
        {
            const std::string str = cane::debugmenu::strSpeed(r);
            item(str, [r, str] { SetSpeed(r); Status("speed " + str); s_apage.pop_back(); },
                 r == s_rSpeed ? "(current)" : r == 1.0f ? "(normal)" : "");
        }
        item("Keys", nullptr, std::string(cane::debugmenu::kKeyFaster) + " faster, " + cane::debugmenu::kKeySlower + " slower")->fDim = true;
        break;
    }
    case PK_Display:
        *pstrTitle = "Display";
        item("Hide HUD (F11)", [] { s_fHudHidden = !s_fHudHidden; }, StrOnOff(s_fHudHidden));
        item("Perf Display (FPS, Position)", [] { s_fPerf = !s_fPerf; }, StrOnOff(s_fPerf));
        break;
    case PK_FreeCam:
        *pstrTitle = "Free Camera";
        item(std::string("Free Camera (") + cane::debugmenu::kKeyFreeCam + ")", [] {
            SetFreeCam(!g_fDebugFreeCam);
            if (g_fDebugFreeCam) Close();
        }, StrOnOff(g_fDebugFreeCam) + "  (W A S D, Q E, right mouse; pad: sticks, R2 / L2, Select)");
        {
            // (Select steps through the modes, Left / Right too; choosing one closes the menu: the player plays on)
            ITEM* pit = item(std::string("Freeze Camera (") + cane::debugmenu::kKeyFreezeCam + ")", [] {
                SetFreeze(cane::debugmenu::freezeNext(s_freeze));
                if (s_freeze != Freeze::Off) Close();
            }, std::string("<  ") + cane::debugmenu::freezeName(s_freeze) + "  >");
            pit->pfnAdjust = [](int dir) {
                SetFreeze(dir > 0 ? cane::debugmenu::freezeNext(s_freeze) : cane::debugmenu::freezeNext(cane::debugmenu::freezeNext(s_freeze)));
            };
        }
        item("  Fixed: the view stays. Follow: it turns to the player", nullptr)->fDim = true;
        item("  You keep the controls; cutscenes use their own camera", nullptr)->fDim = true;
        break;
    }
    return a;
}

// ------------------------------------------------------------ drawing
// canvas pixels (640 x 448) of the picture's left edge (on wide pictures the 4:3 canvas is centred: negative)
float XCanvasPictureLeft() { return ((-1.0f - g_display.uiOffset.x) / g_display.uiScale.x + 1.0f) * 320.0f; }
float XCanvasPictureRight() { return ((1.0f - g_display.uiOffset.x) / g_display.uiScale.x + 1.0f) * 320.0f; }

constexpr float SIZE_TITLE = 19.0f, SIZE_ITEM = 19.0f, DY_ROW = 23.0f, Y_TOP = 14.0f;
constexpr float DEPTH = 16760000.0f;   // (over the HUD: the screen objects reach about 16.1M)

struct LAYOUT
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // the panel
    float yFirst = 0;                        // the first row's top
    int crow = 0;
};
LAYOUT s_layout;

void DrawLine(const FONTBRX& font, const FONTBRX* picons, const std::string& text, float x, float y, float size, glm::vec4 off)
{
    g_hud.DrawTextBox(font, picons, text, x - 320.0f, (y - 224.0f) * 1.1f, size, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, off,
                      glm::vec4(1.0f), glm::vec4(0.0f), DEPTH + 100.0f, false);
}

float DxLine(const FONTBRX& font, const FONTBRX* picons, const std::string& text, float size)
{
    return DxTextUi(font, picons, text, size / 51.2f);
}

void DrawPerf(const FONTBRX& font, const FONTBRX* picons)
{
    static double s_tPrev = 0.0, s_fps = 0.0;
    const double t = glfwGetTime();
    if (s_tPrev > 0.0 && t > s_tPrev) s_fps = s_fps * 0.9 + 0.1 / (t - s_tPrev);
    s_tPrev = t;
    char ach[256];
    std::string strPos = "-";
    if (LO* plo = s_psw ? PloPoCurrent(s_psw) : nullptr; plo && FIsLoDerivedFrom(plo, S3CID(0x30)))
    {
        const glm::vec3 p = PosAloCenter(static_cast<ALO*>(plo));
        char achPos[96];
        std::snprintf(achPos, sizeof achPos, "%s  %.0f %.0f %.0f", StrPlayer(plo).c_str(), p.x, p.y, p.z);
        strPos = achPos;
    }
    char achFps[16];
    if (s_fps > 0.5) std::snprintf(achFps, sizeof achFps, "%.0f", s_fps);
    else std::snprintf(achFps, sizeof achFps, "--");
    std::snprintf(ach, sizeof ach, "%s FPS   world %d %s   %s%s", achFps, g_transition.iwrecCur,
                  StrWorldName(g_transition.iwrecCur).c_str(),
                  strPos.c_str(), s_ploNoclip ? "   noclip" : "");
    const float size = 15.0f;
    const float w = DxLine(font, picons, ach, size);
    const float xRight = XCanvasPictureRight() - 10.0f, y = 430.0f;
    g_hud.FillScreenRect(xRight - w - 8.0f, y - 3.0f, xRight + 6.0f, y + size * 0.909f + 4.0f, glm::vec4(0, 0, 0, 72), DEPTH / 16777216.0f - 1e-4f);
    DrawLine(font, picons, ach, xRight - w, y, size, glm::vec4(110, 110, 110, 0));
}
}  // namespace

bool FDebugGlobalAggro3()
{
    return s_aiGlobalAggro&&g_pcinput.fDebugKeys&&FAiHub(g_psw);
}
bool FDebugGlobalAggroPlayer3(const LO* player)
{
    if(!FDebugGlobalAggro3()||!player||!player->fInWorld||player->fRemoved)return false;
    for(int i=0;i<(split3::FFreeRoam()?2:1);++i)
        if(split3::PloPlayer(g_psw,i)==player)return true;
    return false;
}
// Check an unused native pool row without requiring an active actor or health:
// those are initialized by the native attach. Respect population switches.
bool FDebugGlobalAggroSpawnCandidate3(const LO* enemy)
{
    if(!FDebugGlobalAggro3()||!enemy||enemy->fInWorld)return false;
    const auto kind=AiPopulationKind(g_psw,enemy);
    return kind!=AI_None&&s_aiOn[kind]&&!FAiPopulationProtected(g_psw,const_cast<LO*>(enemy));
}
bool FDebugGlobalAggroGroundGuard3(const LO* enemy)
{
    return g_psw && AiPopulationKind(g_psw,enemy)==AI_Guards;
}
// Autonomous enemies only; do not mutate authored target pointers or detectors.
LO* PloDebugGlobalAggroTarget3(const LO* enemy)
{
    if(!FDebugGlobalAggro3()||!enemy||
       !enemy->fInWorld||enemy->fRemoved||!FLoActive(enemy))return nullptr;
    auto* e=const_cast<LO*>(enemy);
    const auto kind=AiPopulationKind(g_psw,e);
    if(kind==AI_None||!s_aiOn[kind]||FAiPopulationProtected(g_psw,e))return nullptr;
    GUARD* pg=PguardFromLo(e);
    if(!pg||FGuardState(pg,7)||(pg->n338>0&&pg->n33C<=0)||
       pg->nMode==0x22||pg->nMode==0x25||pg->nMode==0xE)return nullptr;
    LO* best=nullptr;
    float dist=0.f;
    for(int i=0;i<(split3::FFreeRoam()?2:1);++i){
        LO* player=split3::PloPlayer(g_psw,i);
        if(!player||player==e||!player->fInWorld||player->fRemoved||NPlayerStatus77(player)==2 ||
           FGuardIgnoresCarmelita3(e,player))continue;
        if(auto* g=PguardFromLo(player);g&&(FGuardState(g,7)||(g->n338>0&&g->n33C<=0)))continue;
        const glm::vec3 d=PosAloCenter(static_cast<ALO*>(e))-PosAloCenter(static_cast<ALO*>(player));
        // Mild stickiness prevents two nearby players causing constant alert restarts.
        const float sq=glm::dot(d,d)*(pg->plo38C==player?.85f:1.f);
        if(std::isfinite(sq)&&(!best||sq<dist)){best=player;dist=sq;}
    }
    return best;
}

bool FDebugEncounterInstance(const LO* plo)
{
    const auto& e=s_encounter;
    return plo && g_psw && e.serial==g_psw->serial && e.copy &&
        FLoInParentChain(plo,e.copy);
}
LO* PloDebugEncounterRoot(const LO* plo)
{
    const auto& e=s_encounter;
    return plo && g_psw && e.active && e.serial==g_psw->serial && e.copy &&
      FLoInParentChain(plo,e.copy) ? e.copy : nullptr;
}

LO* PloDebugEnhancedOriginal3(const LO* plo)
{
    if(!plo||!g_psw||!plo->fInWorld||plo->fRemoved)return nullptr;
    if(FGuestPlayer3(plo))return PloGuestOriginalPlayer3();
    if(FCarmEnhancedPlayer3(plo)&&s_enhCarm.active&&s_enhCarm.serial==g_psw->serial)
        return s_enhCarm.previous;
    if(FDebugPandaPilot3(plo)&&PloPoCurrent(g_psw)==plo)return s_pandaPilot.previous;
    return nullptr;
}
bool FDebugPandaPilot3(const LO* plo)
{
    return plo&&g_psw&&s_pandaPilot.active&&s_pandaPilot.serial==g_psw->serial&&s_pandaPilot.actor==plo;
}

bool FEncounterSongReady3(const LO* plo)
{
    return FDebugEncounterActor(plo) && g_clock.t>=s_encounter.nextSong &&
        !FEncounterSongInProgress3(plo);
}
void NoteEncounterSongAttempt3(const LO* plo)
{
    if(FDebugEncounterActor(plo)){
        s_encounter.nextSong=std::max(s_encounter.nextSong,g_clock.t+18.f);
        s_encounter.songCooldownPending=true;
    }
}
void NoteEncounterSongEnded3(const LO* plo)
{
    if(FDebugEncounterActor(plo)&&s_encounter.songCooldownPending){
        s_encounter.nextSong=std::max(s_encounter.nextSong,g_clock.t+18.f);
        s_encounter.songCooldownPending=false;
        s_encounter.songWasPlaying=false;
    }
}

uint16_t GrfDebugMenuFilter(uint16_t grf, float* pxl, float* pyl, float* pxr, float* pyr, uint8_t abAxis[4])
{
    if (!g_pcinput.fDebugKeys)
    {
        PcCarmContextCancelSelection();
        s_fOpen = false;
        s_fTimeFrozen = false;
        s_freeze = Freeze::Off;
        return grf;
    }
    s_psw = g_psw;
    GLFWwindow* w = g_gl.window;
    const bool fF10 = FDebugKeyHeld(w, GLFW_KEY_F10), fF11 = FDebugKeyHeld(w, GLFW_KEY_F11);
    const bool fF10Pressed = fF10 && !s_fF10Prev, fF11Pressed = fF11 && !s_fF11Prev;
    s_fF10Prev = fF10;
    s_fF11Prev = fF11;
    if (fF11Pressed)
    {
        s_fHudHidden = !s_fHudHidden;
        std::printf("F11: HUD %s\n", s_fHudHidden ? "hidden" : "shown");
    }
    const uint16_t grfNew = uint16_t(grf & ~s_grfRawPrev);
    s_grfRawPrev = grf;
    s_grfRaw = grf;
    s_xStick = *pxl;
    s_yStick = *pyl;
    s_xStickRight=*pxr; s_yStickRight=*pyr;
    const bool fCombo = (grf & BTN_R1) && (grfNew & BTN_Select);   // R1 + Select (the prototype's keys)
    bool fTake = s_fOpen;
    if (fF10Pressed || fCombo)
    {
        if (s_fOpen) Close();
        else if (FCanOpen()) { PcCarmContextCancelSelection(); Open(); }
        fTake = true;   // (the keys that toggled it are the menu's)
        if (!s_fOpen) s_grfMaskRelease = grf;
    }
    // F1 / Shift+F1 / F8 / Shift+F8 / Ctrl+F8 (platform/debug_freeze.h; the menu closed)
    {
        const bool fF1 = FDebugKeyHeld(w, GLFW_KEY_F1), fF8 = FDebugKeyHeld(w, GLFW_KEY_F8);
        const bool fShift = FDebugKeyHeld(w, GLFW_KEY_LEFT_SHIFT) || FDebugKeyHeld(w, GLFW_KEY_RIGHT_SHIFT);
        const bool fCtrl = FDebugKeyHeld(w, GLFW_KEY_LEFT_CONTROL) || FDebugKeyHeld(w, GLFW_KEY_RIGHT_CONTROL);
        using cane::debugmenu::TimeCamKey;
        const TimeCamKey key = s_fOpen ? TimeCamKey::None : cane::debugmenu::timeCamKey(fF1 && !s_fF1Prev, fF8 && !s_fF8Prev, fShift, fCtrl);
        s_fF1Prev = fF1;
        s_fF8Prev = fF8;
        if(key!=TimeCamKey::None && FPcCarmContextHoldReady()) { PcCarmContextCancelSelection(); s_grfMaskRelease|=grf; fTake=true; }
        switch (key)
        {
        case TimeCamKey::FreeCam: SetFreeCam(!g_fDebugFreeCam); break;
        case TimeCamKey::FreezeCam: SetFreeze(cane::debugmenu::freezeNext(s_freeze)); break;
        case TimeCamKey::FreezeTime: SetTimeFrozen(!s_fTimeFrozen); break;
        case TimeCamKey::Faster: SetSpeed(cane::debugmenu::speedFaster(s_rSpeed)); break;
        case TimeCamKey::Slower: SetSpeed(cane::debugmenu::speedSlower(s_rSpeed)); break;
        case TimeCamKey::None: break;
        }
    }
    // Animation Lab shortcuts only when the menu is closed; keep camera stick available.
    {
        const int keys[]={GLFW_KEY_PAGE_UP,GLFW_KEY_PAGE_DOWN,GLFW_KEY_HOME,GLFW_KEY_END,
                          GLFW_KEY_RIGHT_BRACKET,GLFW_KEY_INSERT};
        static bool prev[6]={};
        for (int i=0;i<6;++i)
        {
            const bool held=FDebugKeyHeld(w,keys[i]);
            if (held && !prev[i] && FPcCarmLabActive() && !s_fOpen)
            {
                switch(i) {
                    case 0:PcCarmLabNext(-1);break;
                    case 1:PcCarmLabNext(1);break;
                    case 2:PcCarmLabPause();break;
                    case 3:PcCarmLabRestart();break;
                    case 4:PcCarmLabStep();break;
                    case 5:PcCarmLabFavorite();break;
                }
            }
            prev[i]=held;
        }
    }
    // the time frozen: the world takes no input (as under the pause menu; the free camera's own input is not the game's:
    // the window's is not read meanwhile, game.cpp, and its pad is read raw)
    if (s_fTimeFrozen && !g_fDebugFreeCam) fTake = true;
    if(FCarmTacticalPause()) { fTake=true; s_grfMaskRelease|=grf; }
    if (fTake)
    {
        *pxl = *pyl = *pxr = *pyr = 0.0f;
        for (int i = 0; i < 4; ++i) abAxis[i] = 0x80;
        return 0;
    }
    if (FPcCarmLabActive())
    {
        s_grfMaskRelease |= grf;
        *pxl=*pyl=0.f;
        abAxis[0]=abAxis[1]=0x80;
        return 0;
    }
    s_grfMaskRelease &= grf;
    return uint16_t(grf & ~s_grfMaskRelease);
}

bool FDebugMenuOpen() { return s_fOpen || FCarmTacticalPause(); }

bool FDebugSkipUpdate(const SW* psw, const LO* plo)
{
    return s_ploNoclip && plo == s_ploNoclip && psw && psw->serial == s_serialNoclip;
}

bool FDebugNoclipCamera()
{
    return g_pcinput.fDebugKeys && s_ploNoclip && g_psw && g_psw->serial == s_serialNoclip;
}

bool FUpdateDebugFreeCamPad(CAMERA& cam, int frame)
{
    // (test aid: SLY2N_FREECAMAT=frame turns it on at that frame, from the game's camera there)
    static const int s_frameAt = std::getenv("SLY2N_FREECAMAT") ? std::atoi(std::getenv("SLY2N_FREECAMAT")) : -1;
    if (frame == s_frameAt && g_pcinput.fDebugKeys && !g_fDebugFreeCam)
    {
        g_fDebugFreeCam = true;
        cam = CameraFromCm(g_cm);   // (a headless run has not drawn every frame: the camera from the game's)
        cam.fMat = false;
        std::printf("debug menu: free camera on (test, frame %d)\n", frame);
    }
    if (!g_fDebugFreeCam) return false;
    // the active gamepad (raw buttons: the free camera's own fixed layout, not the game's bindings); the game gets no
    // window input meanwhile (game.cpp), so only a test's scripted presses reach g_joy: they count too
    static int s_jid = -1;
    static uint16_t s_grfPrev = 0;
    GLFWgamepadstate gp{};
    float xl = g_joy.xLeft, yl = g_joy.yLeft, xr = g_joy.xRight, yr = g_joy.yRight;
    uint16_t grf = g_joy.grfbtn;
    float gUp = (grf & BTN_R2) ? 1.0f : 0.0f, gDown = (grf & BTN_L2) ? 1.0f : 0.0f;
    if (g_gl.window && (s_jid = cane::input::selectActivePad(s_jid, &gp)) >= 0)
    {
        auto dz = [](float g) { return std::fabs(g) < 0.15f ? 0.0f : g; };
        auto big = [](float a, float b) { return std::fabs(b) > std::fabs(a) ? b : a; };
        xl = big(xl, dz(gp.axes[GLFW_GAMEPAD_AXIS_LEFT_X]));
        yl = big(yl, -dz(gp.axes[GLFW_GAMEPAD_AXIS_LEFT_Y]));
        xr = big(xr, dz(gp.axes[GLFW_GAMEPAD_AXIS_RIGHT_X]));
        yr = big(yr, -dz(gp.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y]));
        gUp = std::max(gUp, std::clamp((gp.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] + 1.0f) * 0.5f, 0.0f, 1.0f));
        gDown = std::max(gDown, std::clamp((gp.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] + 1.0f) * 0.5f, 0.0f, 1.0f));
        if (gp.buttons[GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER]) grf |= BTN_R1;
        if (gp.buttons[GLFW_GAMEPAD_BUTTON_LEFT_BUMPER]) grf |= BTN_L1;
        if (gp.buttons[GLFW_GAMEPAD_BUTTON_BACK]) grf |= BTN_Select;
    }
    const uint16_t grfNew = uint16_t(grf & ~s_grfPrev);
    s_grfPrev = grf;
    if (grfNew & BTN_Select)
    {
        // Select: back to the game (R1 + Select: the menu opens at the next step, GrfDebugMenuFilter); the buttons held
        // reach the game only once released
        g_fDebugFreeCam = false;
        s_grfMaskRelease |= grf;
        s_grfRawPrev &= uint16_t(~BTN_Select);
        std::printf("debug menu: free camera off (pad)\n");
        return false;
    }
    constexpr float dt = 1.0f / 60.0f;   // (per drawn frame, as the keyboard's)
    float speed = 800.0f;
    if (grf & BTN_R1) speed *= 5.0f;
    if (grf & BTN_L1) speed *= 0.25f;
    // the look first (degrees per second at a full push), then the move along the new view
    cam.yaw -= xr * 120.0f * dt;
    cam.pitch = std::clamp(cam.pitch + yr * 90.0f * dt, -89.0f, 89.0f);
    const glm::vec3 fwd = cam.Dir();
    const glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0, 0, 1)));
    cam.pos += (fwd * yl + right * xl + glm::vec3(0, 0, 1) * (gUp - gDown)) * speed * dt;
    return true;
}

void ApplyDebugFreezeCam(CAMERA& cam)
{
    static double s_tPrev = 0.0;
    const double t = glfwGetTime();
    const float dt = s_tPrev > 0.0 ? float(std::clamp(t - s_tPrev, 0.0, 0.25)) : 1.0f / 60.0f;
    s_tPrev = t;
    if (s_freeze != Freeze::Off && (!g_pcinput.fDebugKeys || !g_psw || g_psw->serial != s_serialFreeze))
    {
        s_freeze = Freeze::Off;   // (a new world: its own camera)
        if (g_pcinput.fDebugKeys) s_note.show("Freeze Camera: Off (new world)");
    }
    if (s_freeze == Freeze::Off)
    {
        s_fFreezeHave = false;
        return;
    }
    if (!s_fFreezeHave)
    {
        // the view drawn now (the free camera's, or the game's): kept; the free camera hands the controls back
        s_camFrozen = cam;
        s_fFreezeHave = true;
        s_aimFollow.reset(cam.yaw, cam.pitch);
        g_fDebugFreeCam = false;
        std::printf("debug menu: freeze camera %s at %.0f %.0f %.0f yaw %.1f pitch %.1f\n", cane::debugmenu::freezeName(s_freeze),
                    cam.pos.x, cam.pos.y, cam.pos.z, cam.yaw, cam.pitch);
    }
    if (g_fDebugFreeCam || FFreezeWaits()) return;   // (the game's own camera meanwhile)
    if (s_freeze == Freeze::Follow)
    {
        if (LO* plo = PloPoCurrent(g_psw); plo && FIsLoDerivedFrom(plo, S3CID(0x30)))
        {
            const glm::vec3 p = PosAloCenter(static_cast<ALO*>(plo));
            s_aimFollow.step(s_camFrozen.pos.x, s_camFrozen.pos.y, s_camFrozen.pos.z, p.x, p.y, p.z, dt);
        }
        s_camFrozen.fMat = false;
        s_camFrozen.yaw = s_aimFollow.yaw;
        s_camFrozen.pitch = s_aimFollow.pitch;
    }
    cam = s_camFrozen;
}

bool FDebugTimeFrozen() { return g_pcinput.fDebugKeys && s_fTimeFrozen; }

bool FDebugHudHidden() { return g_pcinput.fDebugKeys && s_fHudHidden; }


void UpdateDebugMenu(SW* psw)
{
    s_psw = psw;
    SyncEnhancedWorld(psw);
    if(!s_fOpen&&FCarmTacticalPause()) {
        const bool held=(s_grfRaw&BTN_Circle)!=0;
        const bool cancel=(s_grfRaw&(BTN_Cross|BTN_Start))!=0;
        if(held&&!cancel) UpdateCarmPauseCamera();
        PcCarmContextPausedStep(held,cancel,s_xStick,s_yStick);
        return;
    }
    if (!s_fOpen || s_apage.empty()) return;
    // The main simulation is frozen while this menu is open. Execute queued
    // live selector actions here, before rebuilding rows, not on world resume.
    std::vector<std::function<void(SW*)>> liveActions;
    liveActions.swap(s_apfnDeferred);
    for (auto& action : liveActions) action(psw);
    if (!s_fOpen || s_apage.empty()) return;
    const uint16_t grfPressed = uint16_t(s_grfRaw & ~s_grfMenuPrev);
    s_grfMenuPrev = s_grfRaw;
    PAGE& page = s_apage.back();
    std::string strTitle;
    std::vector<ITEM> aitem = AitemPage(page, &strTitle);
    const int c = int(aitem.size());
    if (c == 0) return;
    page.isel = std::clamp(page.isel, 0, c - 1);
    // up / down: the d-pad or the stick, repeating while held
    int dir = 0;
    if ((s_grfRaw & BTN_Up) || s_yStick > 0.5f) dir = -1;
    else if ((s_grfRaw & BTN_Down) || s_yStick < -0.5f) dir = 1;
    if (dir != s_dirHeld)
    {
        s_dirHeld = dir;
        s_cframeHeld = 0;
    }
    else if (dir) ++s_cframeHeld;
    const bool fStep = dir && (s_cframeHeld == 0 || (s_cframeHeld >= 18 && (s_cframeHeld - 18) % 4 == 0));
    if (fStep) page.isel = (page.isel + dir + c) % c;
    // left / right: a slider's step (repeating while held), else a page down / up
    {
        static int s_dirLR = 0, s_cframeLR = 0;
        const int dirLR = (s_grfRaw & BTN_Right) || s_xStick > 0.5f ? 1 : (s_grfRaw & BTN_Left) || s_xStick < -0.5f ? -1 : 0;
        if (dirLR != s_dirLR) s_dirLR = dirLR, s_cframeLR = 0;
        else if (dirLR) ++s_cframeLR;
        const bool fStepLR = dirLR && (s_cframeLR == 0 || (s_cframeLR >= 18 && (s_cframeLR - 18) % 6 == 0));
        const ITEM& itSel = aitem[size_t(page.isel)];
        if (itSel.pfnAdjust) { if (fStepLR) itSel.pfnAdjust(dirLR); }
        else
        {
            if (grfPressed & BTN_Right) page.isel = std::min(c - 1, page.isel + CROW_SHOWN);
            if (grfPressed & BTN_Left) page.isel = std::max(0, page.isel - CROW_SHOWN);
        }
    }
    // the mouse: the row under the cursor once it moves
    if (GLFWwindow* w = g_gl.window)
    {
        double x = 0, y = 0;
        glfwGetCursorPos(w, &x, &y);
        int wx = 0, wy = 0, fbw = 0, fbh = 0;
        glfwGetWindowSize(w, &wx, &wy);
        glfwGetFramebufferSize(w, &fbw, &fbh);
        if ((x != s_xMousePrev || y != s_yMousePrev) && s_xMousePrev >= 0 && wx > 0 && wy > 0)
        {
            const DISPLAY& d = g_display;
            const float xn = float((x * fbw / wx - d.presentX) / std::max(1, d.presentWidth)) * 2.0f - 1.0f;
            const float yn = 1.0f - float((y * fbh / wy - d.presentY) / std::max(1, d.presentHeight)) * 2.0f;
            const float xc = ((xn - d.uiOffset.x) / d.uiScale.x + 1.0f) * 320.0f;
            const float yc = (1.0f - (yn - d.uiOffset.y) / d.uiScale.y) * 224.0f;
            const LAYOUT& l = s_layout;
            if (xc >= l.x0 && xc < l.x1 && yc >= l.yFirst && yc < l.yFirst + DY_ROW * float(l.crow))
            {
                const int i = page.itop + int((yc - l.yFirst) / DY_ROW);
                if (i >= 0 && i < c) page.isel = i;
            }
        }
        s_xMousePrev = x;
        s_yMousePrev = y;
    }
    if (page.isel < page.itop) page.itop = page.isel;
    if (page.isel >= page.itop + CROW_SHOWN) page.itop = page.isel - CROW_SHOWN + 1;
    if (grfPressed & BTN_Cross)
    {
        const ITEM& it = aitem[size_t(page.isel)];
        if (it.pfn) it.pfn();
        return;
    }
    if (grfPressed & (BTN_Circle | BTN_Triangle | BTN_Start))
    {
        s_apage.pop_back();
        if (s_apage.empty()) Close();
    }
}

void UpdateDebugTools(SW* psw)
{
    s_psw = psw;
    UpdateEnhancedCarm(psw);
    UpdateGuestTest(psw);
    UpdatePandaPilot(psw);
    if (FPcCarmLabActive() && !FEnhancedFreeRoam(psw)) RequestPcCarmLab(psw,false);
    // the noclip's player gone with its world (the objects are freed): nothing of it is touched
    if (s_ploNoclip && s_serialNoclip != psw->serial)
    {
        EndNoclip(psw, true);
        s_fNoclipWant = false;
    }
    if (!g_pcinput.fDebugKeys)
    {
        if (g_clock.af[4] != 1.0f) SetClockFactor(&g_clock, 4, 1.0f);
        if (s_ploNoclip) EndNoclip(psw, false);
        // (the gravity and the character scale back to the original's)
        if (GDebugGravity() != 1.0f) SetDebugGravity(psw, 1.0f);
        if (SDebugCharScale() != 1.0f) SetDebugCharScale(1.0f);
        UpdateDebugCharScale(psw);
        if (g_clock.af[4] != 1.0f) SetClockFactor(&g_clock, 4, 1.0f);
        UpdateAiPopulation(psw, false);
        UpdateEncounter(psw, false);
        OnPcWorldStep(psw, false);   // (the guest characters / outfits / guards turned off: pcloader.h)
        return;
    }
    // (test aid: SLY2N_NOCLIPAT=frame: the menu's Noclip turned on at that frame)
    if (static const int s_frameNoclip = std::getenv("SLY2N_NOCLIPAT") ? std::atoi(std::getenv("SLY2N_NOCLIPAT")) : -1;
        s_frameNoclip >= 0 && g_frameJoy == s_frameNoclip)
        s_fNoclipWant = true;
    // (test aids: SLY2N_CHARSCALE=s, SLY2N_GRAVITY=g: the sliders set from the start)
    if (static bool s_fEnvPhys = false; !s_fEnvPhys)
    {
        s_fEnvPhys = true;
        if (const char* psz = std::getenv("SLY2N_CHARSCALE")) SetDebugCharScale(float(std::atof(psz)));
        if (const char* psz = std::getenv("SLY2N_GRAVITY")) SetDebugGravity(psw, float(std::atof(psz)));
    }
    std::vector<std::function<void(SW*)>> apfn;
    apfn.swap(s_apfnDeferred);
    for (auto& pfn : apfn) pfn(psw);
    // the time scale (clock factor 4: none of the game's code sets it; a world load resets it to 1)
    // (Freeze Time: the factor 0, the game's own pause as under the pause menu: the effects' sounds faded; not across a
    // world change)
    static uint32_t s_serialTime = 0;
    if (s_fTimeFrozen && (psw->serial != s_serialTime || !FCanFreezeTime()))
    {
        s_fTimeFrozen = false;
        s_note.show("Time: " + cane::debugmenu::strSpeed(s_rSpeed) + " (new world)");
    }
    s_serialTime = psw->serial;
    const bool fCarmSlow = s_carmJumpTimeMode==1 && FCarmTacticalAllowed() && FPcCarmContextHoldReady();
    if (const float r = s_fTimeFrozen ? 0.0f : s_rSpeed * (fCarmSlow ? 0.1f : 1.f); g_clock.af[4] != r) SetClockFactor(&g_clock, 4, r);
    s_note.tick(1.0f / 60.0f);
    // (test aid: SLY2N_DEBUGTIMEPRINT=N prints the game clock every N steps, with the speed and the freeze)
    if (static const int s_cTimePrint = std::getenv("SLY2N_DEBUGTIMEPRINT") ? std::atoi(std::getenv("SLY2N_DEBUGTIMEPRINT")) : 0;
        s_cTimePrint > 0 && g_frameJoy % s_cTimePrint == 0)
        std::printf("debug clock: step %d t %.4f speed %g frozen %d\n", g_frameJoy, g_clock.t, s_rSpeed, int(s_fTimeFrozen));
    if (g_fDebugInfinite) CheatRefillPlayers(psw);
    UpdateDebugCharScale(psw);   // (debugphys.h: the current player's hulls)
    // noclip: follows the current player (a character switch moves it to the new one)
    if (s_ploNoclip && (!s_fNoclipWant || PloPoCurrent(psw) != s_ploNoclip || s_ploNoclip->fRemoved)) EndNoclip(psw, false);
    if (s_fNoclipWant && !s_ploNoclip && !g_transition.fPending) BeginNoclip(psw);
    if (s_ploNoclip) StepNoclip(psw);
    OnPcWorldStep(psw, true);   // (PC addition: kept worlds loaded, the guests placed on the player: pcloader.h)
    UpdateAiPopulation(psw, true);
    UpdateEncounter(psw, true);
    if (s_cframeStatus > 0) --s_cframeStatus;
}

namespace
{
// the key's short note (top centre, about a second) and, while the time is not normal, a small corner note (not with
// the HUD hidden: clean shots)
std::string StrTimeIndicator() {
    if(s_fHudHidden) return {};
    if(FCarmTacticalPause()) return "Directed jump: paused";
    if(s_carmJumpTimeMode==1&&FCarmTacticalAllowed()&&FPcCarmContextHoldReady()) return "Directed jump: slow motion";
    return cane::debugmenu::strTimeIndicator(s_rSpeed,s_fTimeFrozen);
}

void DrawTimeCamNotes(const FONTBRX& font, const FONTBRX* picons)
{
    if (s_note.shown() && !s_fOpen)
    {
        const float size = 17.0f;
        const float w = DxLine(font, picons, s_note.text, size);
        const float x = (XCanvasPictureLeft() + XCanvasPictureRight()) * 0.5f - w * 0.5f, y = 96.0f;   // (under the hint bar)
        const float a = s_note.alpha();
        g_hud.FillScreenRect(x - 10.0f, y - 4.0f, x + w + 10.0f, y + size * 0.909f + 5.0f, glm::vec4(0, 0, 0, 96 * a), DEPTH / 16777216.0f - 1e-4f);
        DrawLine(font, picons, s_note.text, x, y, size, glm::vec4(128, 128, 128, 0) * a);
    }
    if (const std::string str = StrTimeIndicator(); !str.empty())
    {
        const float size = 14.0f;
        const float w = DxLine(font, picons, str, size);
        const float x = XCanvasPictureLeft() + 12.0f, y = 410.0f;
        g_hud.FillScreenRect(x - 6.0f, y - 3.0f, x + w + 6.0f, y + size * 0.909f + 4.0f, glm::vec4(0, 0, 0, 72), DEPTH / 16777216.0f - 1e-4f);
        DrawLine(font, picons, str, x, y, size, glm::vec4(120, 110, 60, 0));
    }
}

std::uint32_t CarmBadgeRgba(unsigned r, unsigned g, unsigned b)
{
    return (0x80u << 24) | (b << 16) | (g << 8) | r;
}
void AddCarmBadgePoly(SELEM& el, unsigned layer, std::uint32_t color,
                      std::initializer_list<std::array<int, 2>> points)
{
    SPOLY p;
    p.primitive = 1; // convex triangle fan
    p.control = static_cast<uint8_t>(layer);
    p.rgba = color;
    for (const auto& xy : points)
        p.axy.push_back({static_cast<int16_t>(xy[0] * 16), static_cast<int16_t>(xy[1] * 16)});
    p.ab.assign(p.axy.size(), 0);
    el.apoly.push_back(std::move(p));
}
SELEM MakeCarmBadge()
{
    SELEM el;
    el.kind = SELEMK_Sprite;
    // V014: bevels lit from upper left, recessed backing.
    AddCarmBadgePoly(el, 0, CarmBadgeRgba(37, 24, 16), {{0,-96},{52,-76},{92,-44},{104,16},{80,72},{0,124},{-80,72},{-104,16},{-92,-44},{-52,-76}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(239, 183, 56), {{0,0},{0,-87},{47,-69}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(195, 131, 23), {{0,0},{47,-69},{84,-40}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(148, 80, 12), {{0,0},{84,-40},{95,15}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(105, 50, 4), {{0,0},{95,15},{73,66}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(151, 76, 6), {{0,0},{73,66},{0,113}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(188, 113, 12), {{0,0},{0,113},{-73,66}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(235, 166, 38), {{0,0},{-73,66},{-95,15}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(250, 198, 70), {{0,0},{-95,15},{-84,-40}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(255, 230, 129), {{0,0},{-84,-40},{-47,-69}});
    AddCarmBadgePoly(el, 1, CarmBadgeRgba(255, 215, 103), {{0,0},{-47,-69},{0,-87}});
    AddCarmBadgePoly(el, 2, CarmBadgeRgba(153, 84, 7), {{0,-75},{41,-59},{72,-34},{81,12},{62,56},{0,97},{-62,56},{-81,12},{-72,-34},{-41,-59}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{2,-111},{32,-36}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{32,-36},{119,-36}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{119,-36},{55,20}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{55,20},{77,103}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{77,103},{2,58}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{2,58},{-73,103}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{-73,103},{-51,20}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{-51,20},{-115,-36}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{-115,-36},{-28,-36}});
    AddCarmBadgePoly(el, 3, CarmBadgeRgba(81, 38, 0), {{0,0},{-28,-36},{2,-111}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{0,-128},{32,-48}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{32,-48},{124,-48}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{124,-48},{56,12}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{56,12},{80,100}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{80,100},{0,52}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{0,52},{-80,100}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{-80,100},{-56,12}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{-56,12},{-124,-48}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{-124,-48},{-32,-48}});
    AddCarmBadgePoly(el, 4, CarmBadgeRgba(40, 26, 16), {{0,0},{-32,-48},{0,-128}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(197, 134, 19), {{0,0},{0,-113},{28,-42}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(255, 233, 147), {{0,0},{28,-42},{109,-42}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(152, 80, 5), {{0,0},{109,-42},{49,11}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(133, 64, 10), {{0,0},{49,11},{70,88}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(171, 97, 5), {{0,0},{70,88},{0,46}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(249, 200, 51), {{0,0},{0,46},{-70,88}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(255, 226, 117), {{0,0},{-70,88},{-49,11}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(255, 215, 57), {{0,0},{-49,11},{-109,-42}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(255, 245, 166), {{0,0},{-109,-42},{-28,-42}});
    AddCarmBadgePoly(el, 5, CarmBadgeRgba(255, 251, 194), {{0,0},{-28,-42},{0,-113}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(255, 206, 35), {{0,0},{0,-95},{24,-36}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(236, 163, 16), {{0,0},{24,-36},{92,-36}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(255, 211, 41), {{0,0},{92,-36},{41,9}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(185, 99, 6), {{0,0},{41,9},{59,74}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(230, 151, 11), {{0,0},{59,74},{0,38}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(252, 195, 36), {{0,0},{0,38},{-59,74}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(209, 135, 7), {{0,0},{-59,74},{-41,9}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(255, 220, 53), {{0,0},{-41,9},{-92,-36}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(249, 185, 20), {{0,0},{-92,-36},{-24,-36}});
    AddCarmBadgePoly(el, 6, CarmBadgeRgba(255, 241, 122), {{0,0},{-24,-36},{0,-95}});
    AddCarmBadgePoly(el, 7, CarmBadgeRgba(255, 251, 210), {{0,-94},{0,-18},{-5,-38}});
    AddCarmBadgePoly(el, 7, CarmBadgeRgba(255, 243, 156), {{-91,-35},{-40,-31},{-21,-15}});
    return el;
}
using CarmBadgeBounds = std::array<int, 4>; // min x, min y, max x, max y
bool FCarmBadgeBounds(const SELEM& el, CarmBadgeBounds& b)
{
    b = {32767, 32767, -32768, -32768};
    if (el.kind != SELEMK_Sprite) return false;
    for (const SPOLY& p : el.apoly)
        for (const auto& v : p.axy)
        {
            b[0] = std::min(b[0], int(v[0])); b[1] = std::min(b[1], int(v[1]));
            b[2] = std::max(b[2], int(v[0])); b[3] = std::max(b[3], int(v[1]));
        }
    return b[0] < b[2] && b[1] < b[3];
}
SELEM LoadCarmBadge()
{
    const SELEM fallback = MakeCarmBadge();
    const char* explicitPath = std::getenv("SLY3_CARM_HUD_ICON");
    const char* path = explicitPath && *explicitPath ? explicitPath : "CarmelitaHudIcon.brx";
    std::FILE* fp = std::fopen(path, "rb");
    if (!fp) return fallback;
    // Accept a single-sprite, decompressed native screen file from the user.
    // A small size limit avoids accidentally parsing a world or disc image.
    long size = -1;
    if (std::fseek(fp, 0, SEEK_END) == 0) size = std::ftell(fp);
    if (size < 6 || size > 512 * 1024 || std::fseek(fp, 0, SEEK_SET) != 0)
    {
        std::fclose(fp);
        std::fprintf(stderr, "Carmelita HUD: invalid icon size; using test emblem.\n");
        return fallback;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    const bool read = std::fread(bytes.data(), 1, bytes.size(), fp) == bytes.size();
    std::fclose(fp);
    SCREENOBJ custom;
    std::string err;
    if (read && FLoadScreenFile(&custom, bytes, err))
    {
        const SELEM* icon = nullptr;
        bool invalid = false;
        for (const SELEM& el : custom.aelem)
        {
            CarmBadgeBounds b;
            if (!FCarmBadgeBounds(el, b)) continue;
            if (icon) { invalid = true; break; }
            // Single emblem; preserve native per-slot depth spacing.
            for (const SPOLY& p : el.apoly)
                if (p.control > 9 || p.primitive < 1 || p.primitive > 3 || p.axy.size() < 2)
                    invalid = true;
            icon = &el;
        }
        if (icon && !invalid)
        {
            std::printf("Carmelita HUD: custom vector emblem loaded.\n");
            return *icon;
        }
    }
    std::fprintf(stderr, "Carmelita HUD: expected one vector sprite; using test emblem.\n");
    return fallback;
}

// Dedicated overlay, no assumptions about Sly 3's native HUD group indices.
void DrawLegacyHealth(const FONTBRX& font, int hp)
{
    const static SELEM badge=LoadCarmBadge();
    const float x=XCanvasPictureLeft()+37.f, y=373.f;
    const float z=DEPTH/16777216.0f;
    const glm::vec4 missing(73.f,43.f,109.f,128.f), remaining(171.f,162.f,205.f,128.f);
    auto point=[&](int i) {
        const float t=-1.570796327f+6.283185307f*float(i)/64.f;
        return glm::vec2(x+std::cos(t)*23.5f,y+std::sin(t)*23.5f);
    };
    for(int i=0;i<64;++i) {
        g_hud.FillScreenLine(point(i),point(i+1),5.f,missing,z-0.00005f);
        if(float(i)<64.f*float(hp)/600.f)
            g_hud.FillScreenLine(point(i),point(i+1),4.f,remaining,z);
    }
    CarmBadgeBounds b;
    if(FCarmBadgeBounds(badge,b)) {
        const float k=36.f/std::max((b[2]-b[0])/16.f,(b[3]-b[1])/16.f);
        HUDSTATE st;
        st.m[0]=k/1.25f; st.m[5]=k/2.f;
        st.m[8]=524288.f+1792.f+x/1.25f-st.m[0]*(b[0]+b[2])/32.f;
        st.m[9]=524288.f+1936.f+y/2.f-st.m[5]*(b[1]+b[3])/32.f;
        st.depth=DEPTH+1000.f;
        g_hud.DrawSprite(badge,st);
    }
    DrawLine(font,PfontHudIcons(),std::to_string(hp)+"/600",x+31.f,y-7.f,13.f,glm::vec4(100,100,100,0));
}
void DrawDebugMenu()
{
    const FONTBRX* pfont = PfontHud();
    const FONTBRX* picons = PfontHudIcons();
    if (!pfont) return;
    if (s_fPerf) DrawPerf(*pfont, picons);
    DrawTimeCamNotes(*pfont, picons);
    if (!s_fOpen || s_apage.empty()) return;
    const PAGE& page = s_apage.back();
    std::string strTitle;
    const std::vector<ITEM> aitem = AitemPage(page, &strTitle);
    // the colours (the prototype's: a grey title, green rows, the selected one light green; the "[save]" mark orange)
    const glm::vec4 offTitle(100, 100, 100, 0), offItem(18, 68, 18, 0), offSel(80, 128, 80, 0), offDim(38, 46, 38, 0),
        offValue(62, 72, 62, 0), offSave(128, 72, 20, 0), offHint(80, 80, 80, 0);
    const float x0 = std::max(XCanvasPictureLeft(), -1000.0f) + 14.0f;
    const float xText = x0 + 10.0f;
    // the width: the longest line
    float w = DxLine(*pfont, picons, strTitle, SIZE_TITLE);
    const int crow = std::min<int>(CROW_SHOWN, int(aitem.size()) - page.itop);
    const std::string strSave = "  [save]";
    for (int r = 0; r < crow; ++r)
    {
        const ITEM& it = aitem[size_t(page.itop + r)];
        float dx = DxLine(*pfont, picons, it.label, SIZE_ITEM);
        if (!it.value.empty()) dx += DxLine(*pfont, picons, "   " + it.value, SIZE_ITEM * 0.8f);
        if (it.fSave) dx += DxLine(*pfont, picons, strSave, SIZE_ITEM * 0.8f);
        w = std::max(w, dx);
    }
    // the close keys as icons (QoL N40): F10's keycap on the keyboard (drawn in the Start glyph's place), R1 + Select
    // for the pad in use; with "Original PlayStation Icons" the PS2 icons and the key's name
    const bool fKeyIcons = picons && PromptKeyboardActive() && !g_pcinput.fAlwaysOriginalPs;
    const PROMPTKEYGLYPH keyF10('!', GLFW_KEY_F10);
    const std::string strHint = !picons ? "Cross: Select    Circle: Back    F10 / R1+Select: Close"
                                : fKeyIcons ? "&2X&. Select    &2O&. Back    &2!&. Close"
                                : g_pcinput.fAlwaysOriginalPs ? "&2X&. Select    &2O&. Back    F10 / &2R&.+&2_&. Close"
                                : "&2X&. Select    &2O&. Back    &2R&.+&2_&. Close";
    const float sizeHint = 14.0f;
    w = std::max(w, DxLine(*pfont, picons, strHint, sizeHint));
    w = std::max(w, 300.0f);
    const bool fScroll = int(aitem.size()) > CROW_SHOWN;
    const float yFirst = Y_TOP + 8.0f + DY_ROW + 4.0f;
    const float yHint = yFirst + DY_ROW * float(crow) + 6.0f;
    const bool fStatus = s_cframeStatus > 0 && !s_strStatus.empty();
    const float yStatus = yHint + 20.0f;
    const float y1 = (fStatus ? yStatus + 20.0f : yHint + 20.0f);
    s_layout = LAYOUT{x0, Y_TOP, x0 + w + 20.0f, y1, yFirst, crow};
    g_hud.FillScreenRect(x0, Y_TOP, x0 + w + 20.0f, y1, glm::vec4(0, 0, 0, 96), DEPTH / 16777216.0f - 1e-4f);
    DrawLine(*pfont, picons, strTitle, xText, Y_TOP + 6.0f, SIZE_TITLE, offTitle);
    for (int r = 0; r < crow; ++r)
    {
        const int i = page.itop + r;
        const ITEM& it = aitem[size_t(i)];
        const float y = yFirst + DY_ROW * float(r);
        const bool fSel = i == page.isel;
        if (fSel)   // (a faint bar under the selected row)
            g_hud.FillScreenRect(x0 + 4.0f, y - 2.0f, x0 + w + 16.0f, y + DY_ROW - 3.0f, glm::vec4(40, 90, 40, 40), DEPTH / 16777216.0f - 5e-5f);
        DrawLine(*pfont, picons, it.label, xText, y, SIZE_ITEM, it.fDim ? offDim : fSel ? offSel : offItem);
        float x = xText + DxLine(*pfont, picons, it.label, SIZE_ITEM);
        if (!it.value.empty())
        {
            const std::string s = "   " + it.value;
            DrawLine(*pfont, picons, s, x, y + 3.0f, SIZE_ITEM * 0.8f, fSel ? offSel * 0.8f : offValue);
            x += DxLine(*pfont, picons, s, SIZE_ITEM * 0.8f);
        }
        if (it.fSave) DrawLine(*pfont, picons, strSave, x, y + 3.0f, SIZE_ITEM * 0.8f, offSave);
    }
    std::string hint = strHint;
    if (fScroll) hint += "    " + std::to_string(page.isel + 1) + " / " + std::to_string(aitem.size());
    if (page.isel >= 0 && page.isel < int(aitem.size()) && aitem[size_t(page.isel)].pfnAdjust) hint += "    Left / Right: adjust";
    DrawLine(*pfont, picons, hint, xText, yHint, sizeHint, offHint);
    if (fStatus) DrawLine(*pfont, picons, s_strStatus, xText, yStatus, sizeHint, offValue);
}
}  // namespace

void DrawDebugOverlay(int width, int height)
{
    // (Extras: Carmelita's aim mode crosshair, pccharacter.h)
    const bool fCross = g_pcinput.fDebugKeys && !split3::FFreeRoam() && FPcCarmCrosshair();
    const bool fGuest = g_pcinput.fDebugKeys && !split3::FActive() && FGuestPlayer3(PloPoCurrent(g_psw));
    const bool fNotes = s_note.shown() || !StrTimeIndicator().empty();
    const int hp = NPcCarmLegacyHealth();
    const bool fLegacyHud = hp >= 0 && !s_fHudHidden;
    const bool fLab=FPcCarmLabActive();
    if (!g_pcinput.fDebugKeys || !(s_fOpen || s_fPerf || fCross || fLegacyHud || fNotes || fLab || fGuest)) return;
    g_hud.Begin();
    if (fCross&&!fGuest) DrawPcCarmCrosshair();
    if(fGuest&&!s_fOpen){
        if(FGuestAim3()||FGuestJumpSelect3())DrawPcCarmCrosshair();
        if(!s_fHudHidden&&(!s_guestTest.gauge||!s_guestTest.gauge->fInWorld||
           ((s_guestTest.tsao||s_guestTest.baron)?!FScreenObjVisible(s_guestTest.gauge):PloSoGauge3(PloPoCurrent(g_psw))!=s_guestTest.gauge)||
           ((s_guestTest.ecto||s_guestTest.baron)&&!FScreenObjVisible(s_guestTest.gauge))))
            if(const GUARD* pg=PguardFromLo(PloPoCurrent(g_psw));pg)
                if(const FONTBRX* pf=PfontHud())
                    DrawLine(*pf,PfontHudIcons(),std::string(s_guestTest.baron?"Baron P1  HP ":s_guestTest.ecto?"Ecto P1  HP ":"HP ")+std::to_string(pg->n33C)+"/"+std::to_string(s_guestTest.baron?400:s_guestTest.ecto?90:s_guestTest.tsao?300:350),XCanvasPictureLeft()+18.f,36.f,14.f,glm::vec4(100,100,100,0));
    }

    if (fLegacyHud && !s_fOpen)
        if (const FONTBRX* pfont = PfontHud()) DrawLegacyHealth(*pfont,hp);
    if (fLab && !s_fOpen)
        if (const FONTBRX* pfont=PfontHud())
        {
            DrawLine(*pfont,PfontHudIcons(),StrPcCarmLabStatus(),XCanvasPictureLeft()+18.f,36.f,13.f,glm::vec4(100,100,100,0));
            DrawLine(*pfont,PfontHudIcons(),"PgUp/PgDn: clip   Home: pause   End: restart   Insert: favorite",
                XCanvasPictureLeft()+18.f,52.f,10.f,glm::vec4(100,100,100,0));
        }
    DrawDebugMenu();
    g_hud.Flush(width, height);
}
