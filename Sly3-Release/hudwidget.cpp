// See hudwidget.h. Reference ports: Sly2-Reference game/m_1D93D8.cpp (0x1D9B60, 0x1DA320, 0x1DA5C8),
// m_1D93D8_c.cpp (0x1D9520, 0x1D9648, 0x1DA2E0, 0x1DA350), m_1D9DF8_p3.cpp (0x1D9968, 0x1D9DF8); the decomp's
// func_001DA4B8.c / func_001DA578.c.

#include "game/items3.h"
#include "hudwidget.h"
#include "splitscreen3.h"
#include "pccharacter.h"
#include "aicarm3.h"
#include "gauge3.h"
#include "binoc3.h"
#include "game/scptgame3.h"
#include "screen3.h"
#include "screen3.h"
#include "game/sly3.h"
#include "cheat.h"
#include "actioninput.h"
#include "skipcut.h"
#include "debugmenu.h"
#include "joy.h"
#include <map>
#include <bit>
#include "activate.h"
#include "actor.h"
#include "damage.h"
#include "disc.h"
#include "gadget.h"
#include "objmethod.h"

#include "clock.h"
#include "cls.h"
#include "hackmouse.h"
#include "hud.h"
#include "po.h"
#include "ref.h"
#include "savedata.h"
#include "frontend.h"
#include "menu.h"
#include "modlua.h"
#ifdef SLY_RUNTIME_BEHAVIOR
#include "mod_test_inventory.h"
#endif
#include "vehicle_host.h"
#include "shop.h"
#include "screenrt.h"
#include "splayer.h"
#include "sw.h"
#include "task.h"
#include "transition.h"
#include "vecmat.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

HUDPLAYER g_hudplayer;
extern int g_iframeHarness;   // development trace frame (game.cpp)

bool FFloatsNear(float g1, float g2, float gEpsilon);   // xfmath.h (its SMP clashes with vecmat.h's)

namespace
{
// orig: 0x003D9E80 (vtable 0x2D8668)
struct GAUGE
{
    float hShown = 0, hTarget = 0;     // +0x20 / +0x24 health
    float gShown = 0, gTarget = 0;     // +0x28 / +0x2C gadget power
    int state = 0;                     // +0x30
    LO* ploPlayer = nullptr;           // +0x34
    LO* plo = nullptr;                 // +0x38 the screen object 0x36B
    int aid[5] = {0x33D, 0x33E, 0x33F, 0x340, 0x341};   // +0x3C..+0x4C: idle, hit, hide / gone, back, low
};
// orig: 0x003DA0C0 (vtable 0x2CA490)
struct PROMPT
{
    int state = 0;                     // +0x10
    float t = 0;                       // +0x14
    int id = -1;                       // +0x18
    float g = 0;                       // +0x1C
    int idNext = -1;                   // +0x20
    float gNext = -1.0f;               // +0x24
    LO* plo = nullptr;                 // +0x28 the screen object 0x371
};
GAUGE s_gauge;
PROMPT s_prompt;

constexpr cmm::SMP s_smpGauge{100.0f, 0.0f, 0.5f};   // D_002C3248
constexpr float s_gNear = 1e-4f;                // 0x38D1B717

LO* PloScreen(SW* psw, OID oid)
{
    LO* plo = PloFindSwObjectByOid(psw, oid);
    return plo && FCidDerivedFrom(plo->Cid(), S3CID(0x7E)) ? plo : nullptr;
}

SW* s_psw = nullptr;

// orig: 0x001C4840 (the current player) when it is a PLAYER (0x132B10 0x34).
LO* PloPlayerPo()
{
    // (no gauge under the title: the reference's title frames show none, though the boot world's Sly is current)
    if (FTitleShown()) return nullptr;
    LO* plo = s_psw ? PloPoCurrent(s_psw) : nullptr;
    return plo && FCidDerivedFrom(plo->Cid(), S3CID(0x34)) ? plo : nullptr;
}
// orig: 0x001D9B60's owned-gadget table walk (ownership, irrespective of the three assigned buttons).
bool FPlayerPowerGadget(LO* player)
{
    uint32_t table = 0;
    int count = 0;
    // (Sly 3: the Gadget Grid's tables, orig3 0x21FAE0: 0x348BE0 Sly 15, 0x348DC0 Bentley 11, 0x348F20 Murray 8; their
    // ids are Sly 3's)
    if (FCidDerivedFrom(player->Cid(), S3CID(0x35))) { table = 0x348BE0; count = 15; }
    else if (FCidDerivedFrom(player->Cid(), S3CID(0x37))) { table = 0x348DC0; count = 11; }
    else if (FCidDerivedFrom(player->Cid(), S3CID(0x36))) { table = 0x348F20; count = 8; }
    for (int i = 0; i < count; ++i)
    {
        int32_t id = -1, cost = 0;
        const uint8_t* entry = g_disc.PbElf(table + 0x20 * i, 4);
        if (!entry) continue;
        std::memcpy(&id, entry, 4);
        if (!FPowerupOwned(sly3::Item2FromItem3(id))) continue;
        cost = sly3::Item3(id).cost;   // (Sly 3's table, game/items3.h)
        if (cost > 0) return true;
    }
    return false;
}

// orig: 0x001D9968 / 0x001D9DF8: reacquire the current actor's counters after each player/world change.
bool ReadHudPlayer(LO* player)
{
    g_hudplayer = HUDPLAYER{};
    ACTOR* actor = player ? PactorFromLo(player) : nullptr;
    int* health = actor ? DmgCounterOf(actor) : nullptr;
    if (!health || DmgCapacityOf(actor) <= 0 || actor->n1300 <= 0) return false;
    g_hudplayer.cHit = *health;
    g_hudplayer.cHitMax = DmgCapacityOf(actor);
    g_hudplayer.nPower = NActorPower(actor);
    g_hudplayer.nPowerMax = actor->n1300;
    g_hudplayer.fGadgets = FPlayerPowerGadget(player);
    return true;
}
float GHealth() { return g_hudplayer.cHitMax > 0 ? float(g_hudplayer.cHit) / float(g_hudplayer.cHitMax) : 0.0f; }
float GPower() { return g_hudplayer.nPowerMax > 0 ? float(g_hudplayer.nPower) / float(g_hudplayer.nPowerMax) : 0.0f; }
bool FDead() { return g_hudplayer.cHitMax > 0 && g_hudplayer.cHit <= 0; }

void SetGaugeIds(GAUGE& p)
{
    const CID cid = p.ploPlayer->Cid();
    const int a0 = FCidDerivedFrom(cid, S3CID(0x37)) ? 0x347 : FCidDerivedFrom(cid, S3CID(0x36)) ? 0x342 : 0x33D;
    for (int i = 0; i < 5; ++i) p.aid[i] = a0 + i;
}

// orig: 0x001D9B60
void SetGaugeState(GAUGE& p, int s)
{
    const int old = p.state;
    if (old == s || !p.plo) return;
    if (old == 2 || old == 6) ShowScreenObj(p.plo, p.aid[0]);
    p.state = s;
    switch (s)
    {
    case 0:
    case 5: ShowScreenObj(p.plo, p.aid[2]); break;
    case 1:
        ShowScreenObj(p.plo, p.aid[0]);
        SelectScreenObjPart(p.plo, 0x34F);
        SetScreenObjFraction(p.plo, 0x34F, 1.0f - p.hShown);
        if (g_hudplayer.fGadgets)
        {
            SelectScreenObjPart(p.plo, 0x350);
            SetScreenObjFraction(p.plo, 0x350, 1.0f - p.gShown);
        }
        else ResetScreenObjPart(p.plo, 0x350);
        break;
    case 2: ShowScreenObj(p.plo, p.aid[1]); break;
    case 6: ShowScreenObj(p.plo, p.aid[3]); break;
    case 7: ShowScreenObj(p.plo, p.aid[4]); break;
    default: break;
    }
}

// orig: 0x001D9968
void InitGauge(GAUGE& p, SW* psw)
{
    p = GAUGE{};
    // (Sly 3: Sly 2's gauge 0x36B is oid 875 there, another screen object (a global one with parts 880..885): no Sly 2
    // gauge; Sly 3's HUD is the player's 7465 (cid 0xA3), TODO(sly3) its widget)
    p.plo = nullptr;
    (void)psw;
    p.ploPlayer = PloPlayerPo();
    if (!ReadHudPlayer(p.ploPlayer)) p.ploPlayer = nullptr;
    if (!p.ploPlayer) return;
    p.hShown = p.hTarget = GHealth();
    p.gShown = p.gTarget = GPower();
    SetGaugeIds(p);
    if (!p.plo) return;
    ShowScreenObj(p.plo, p.aid[0]);
    SelectScreenObjPart(p.plo, 0x34F);
    SelectScreenObjPart(p.plo, 0x350);
    SetScreenObjFraction(p.plo, 0x34F, 1.0f - p.hShown);
    SetScreenObjFraction(p.plo, 0x350, 1.0f - p.gShown);
}

// orig: 0x001D9DF8
void UpdateGauge(GAUGE& p)
{
    if (!p.plo) return;
    LO* old = p.ploPlayer;
    p.ploPlayer = PloPlayerPo();
    if (!ReadHudPlayer(p.ploPlayer)) p.ploPlayer = nullptr;
    if (!p.ploPlayer)
    {
        p.hShown = p.hTarget = p.gShown = p.gTarget = 0.0f;
        if (old) SetGaugeState(p, 0);
        return;
    }
    if (old != p.ploPlayer)
    {
        SetGaugeState(p, old ? 5 : 3);
        SetGaugeIds(p);
        p.hShown = p.hTarget = GHealth();
        p.gShown = p.gTarget = GPower();
    }
    const float dt = g_clock.dt;
    switch (p.state)
    {
    case 1:
    case 6:
    case 7:
        p.hTarget = GHealth();
        p.gTarget = GPower();
        if (FDead()) { SetGaugeState(p, 0); break; }
        if (p.hTarget < p.hShown) SetGaugeState(p, 2);
        else if (p.hShown < p.hTarget) SetGaugeState(p, 3);
        else if (!FFloatsNear(p.gShown, p.gTarget, s_gNear)) SetGaugeState(p, 4);
        else if (PactorFromLo(p.ploPlayer)->n10EC == 4||FDebugGlobalAggroPlayer3(p.ploPlayer)) SetGaugeState(p, 7);
        else if (PactorFromLo(p.ploPlayer)->n10C8 != -1) SetGaugeState(p, 6);
        else SetGaugeState(p, 1);
        break;
    case 2:
        if (!FScreenObjBusy(p.plo, p.aid[1])) SetGaugeState(p, 3);
        break;
    case 5:
        if (!FScreenObjBusy(p.plo, p.aid[2])) SetGaugeState(p, 1);
        break;
    case 0:
        p.hTarget = GHealth();
        p.gTarget = GPower();
        if (p.hShown < p.hTarget)
        {
            p.hShown = p.hTarget;
            SetScreenObjFraction(p.plo, 0x34F, 1.0f - p.hTarget);
            p.gShown = p.gTarget;
            SetScreenObjFraction(p.plo, 0x350, 1.0f - p.gTarget);
            SetGaugeState(p, 1);
        }
        break;
    case 3:
    {
        const float h = GHealth();
        p.hTarget = h;
        if (p.hShown < h) p.hShown = h;
        else p.hShown = cmm::GSmooth(p.hShown, h, dt, &s_smpGauge, nullptr);
        SetScreenObjFraction(p.plo, 0x34F, 1.0f - p.hShown);
        if (FFloatsNear(p.hShown, p.hTarget, s_gNear)) SetGaugeState(p, 1);
        break;
    }
    case 4:
    {
        const float g = GPower();
        p.gTarget = g;
        if (p.gShown < g) p.gShown = g;
        else p.gShown = cmm::GSmooth(p.gShown, g, dt, &s_smpGauge, nullptr);
        SetScreenObjFraction(p.plo, 0x350, 1.0f - p.gShown);
        if (FFloatsNear(p.gShown, p.gTarget, s_gNear)) SetGaugeState(p, 1);
        break;
    }
    default: break;
    }
}

// orig: 0x001DA5C8
void SetPromptState(PROMPT& p, int n)
{
    if (n == p.state) return;
    switch (p.state)
    {
    case 3:
        if (n == 1 && p.t == g_clock.t) n = 2;
        break;
    case 4:
        p.id = p.idNext;
        p.g = p.gNext;
        p.idNext = -1;
        p.gNext = -1.0f;
        break;
    default: break;
    }
    if (n == 0) p.id = -1;
    if (p.plo)
    {
        if (p.state == 4 && n == 2) StartScreenObjPart(p.plo, sly3ui::PART_IDLE);   // (orig3 0x377)
        switch (n)
        {
        case 4: StartScreenObjPart(p.plo, 0x379); break;   // (orig3 0x379)
        case 3: HideScreenObj(p.plo); break;
        case 1: ShowScreenObjArgs(p.plo, 1, &p.id); break;
        default: break;
        }
    }
    p.state = n;
    p.t = g_clock.t;
    SetPromptText3(n == 0 ? -1 : p.id);   // (orig3 the widget +0x18 = 0x46F788: script string 846)
}

// orig: 0x001DA350 (orig3: 0x21E710: Sly 3 waits on part 0x379, here already)
void UpdatePrompt(PROMPT& p)
{
    if (!p.plo) return;
    switch (p.state)
    {
    case 1:
        if (NScreenObjState(p.plo) == 2) SetPromptState(p, 2);
        break;
    case 2:
        if (p.idNext != -1) SetPromptState(p, 4);
        else if (p.g == 0.0f) SetPromptState(p, 3);
        else if (p.g > 0.0f && !FScreenObjVisible(p.plo)) p.t += g_clock.dt;
        break;
    case 3:
        if (NScreenObjState(p.plo) < 2) SetPromptState(p, 0);
        break;
    case 4:
        if (FScreenObjBusy(p.plo, 0x379)) break;
        SetPromptState(p, p.idNext == -1 ? 0 : 2);
        break;
    default: break;
    }
}
}  // namespace

namespace
{
const SW* s_pswHud = nullptr;
uint32_t s_serialHud = 0;   // the generation actually bound by InitHudWidgets, independent of SW address reuse
}

// orig: 0x002113E0 (the 0x2F1 script string: the prompt's string)
std::string StrHudPromptText();
std::string StrHudPromptText() { return StrLocalized(s_pswHud, s_prompt.id); }

namespace
{
// a prompt asked for while the next world loads (before InitHudWidgets resets the widget for it: e.g. the safe
// house's select prompt from its state machine at the world start), replayed by InitHudWidgets
struct { int id = -1; float g = 0; uint32_t serial = 0; } s_promptPending;
}

void HudPrompt(int id, float g)
{
    if (!s_pswHud || s_serialHud != SW::s_serialNext)
    {
        s_promptPending = {id, g, SW::s_serialNext};
        return;
    }
    PROMPT& p = s_prompt;
    if (std::getenv("SLY2_HUDDBG")) std::printf("hud: prompt 0x%X (%g) in state %d: \"%s\"\n", id, g, p.state, StrLocalized(s_pswHud, id).c_str());
    if (id == -1)
    {
        HudPromptEnd(-1);
        return;
    }
    switch (p.state)
    {
    case 1:
        SetPromptState(p, -1);
        [[fallthrough]];
    case 0:
    case 3:
        p.id = id;
        p.g = g;
        SetPromptState(p, 1);
        break;
    case 2:
        if (p.id == id)
        {
            p.g = g;
            break;
        }
        [[fallthrough]];
    case 4:
        p.idNext = id;
        p.gNext = g;
        break;
    default: break;
    }
}

bool FHudPromptTicker(float* pt, float* pgEnd)
{
    if (s_prompt.state != 2) return false;
    *pt = g_clock.t - s_prompt.t;
    *pgEnd = s_prompt.g;
    return true;
}
void EndHudPromptTicker() { SetPromptState(s_prompt, 3); }

int IdDisplayedHudPrompt() { return s_prompt.id; }
// orig: 0x001DA5B0 (the prompt asked for next, else the one shown) (orig3: 0x21E968, the same code in Sly 3)
int IdHudPrompt() { return s_prompt.idNext != -1 ? s_prompt.idNext : s_prompt.id; }

void HudPromptEnd(int id)
{
    PROMPT& p = s_prompt;
    if (id == -1)
    {
        p.idNext = -1;
        p.g = 0.0f;
    }
    else if (id == p.id) p.g = 0.0f;
    else if (id == p.idNext) p.idNext = -1;
}

// orig: 0x001D9408 (gauge 0x001D9B30 and prompt 0x001DA320), called by 0x0020E068 before freeing the SW.
static LO* s_ploSaveIcon = nullptr;  // (D_002E65A0 +0x24: the save icon's screen object)

void ResetHudWidgets()
{
    s_ploSaveIcon = nullptr;
    ResetGauges3();
    ResetScreenObjPauseCount();  // orig 0x1D9408: also releases a pending failure restart's count
    SetGaugeState(s_gauge, 0);
    s_gauge = GAUGE{};
    g_hudplayer = HUDPLAYER{};
    s_prompt.idNext = -1;
    s_prompt.id = -1;
    s_prompt.plo = nullptr;
    SetPromptState(s_prompt, 0);
    s_psw = nullptr;
    s_pswHud = nullptr;
    s_serialHud = 0;
    s_promptPending = {};
}

void InitHudWidgets(SW* psw)
{
    ResetScreenObjs(psw);
    s_pswHud = psw;
    s_serialHud = psw->serial;
    if (std::getenv("SLY2_NOHUD")) { s_gauge = GAUGE{}; s_prompt = PROMPT{}; return; }
    s_psw = psw;
    InitMenu(psw);
    InitShop(psw);
    InitJobHelp(psw);
    StartFrontEnd(psw, g_transition.req.flags);
    InitGauge(s_gauge, psw);
    // orig: 0x001DA320 (the reset) / 0x001DA2E0
    InitGauges3(psw);   // (Sly 3's character gauge, class 0xA3: gauge3.h)
    InstallNotice3();   // (the script command 0x1C's HUD notice: gauge3.h)
    InitBinocPanels3(psw);   // (the binocucom's panel: binoc3.h)
    // orig3: 0x0021E6B8 (the reset) / 0x0021E678: Sly 3's prompt is the global screen object 1058 (0x422)
    s_prompt = PROMPT{};
    s_prompt.plo = PloScreen3(psw, 1058);
    // orig: 0x001ADDF0 / 0x001DA7D0 (the save icon D_002E65A0: screen object 0x5D4, the Thievius Raccoonus book with
    // the game's completion)
    s_ploSaveIcon = PloScreen(psw, 0x5D4);
    if (s_promptPending.serial == psw->serial && s_promptPending.id != -1) HudPrompt(s_promptPending.id, s_promptPending.g);
    s_promptPending = {};
    // debug: SLY2_HUDPROMPT=id shows a prompt; SLY2_HUDSHOW=oid[,oid...] shows screen objects (their 0x30F / 0x310)
    InitScreens3(psw);   // (screen3.h: SLY3_HUDSHOW / SLY3_HUD_LIST)
    if (std::getenv("SLY2_HUDSHOP")) SetShopPage(0);
    if (const char* sz = std::getenv("SLY2_HUDPROMPT")) HudPrompt(int(std::strtol(sz, nullptr, 0)), -1.0f);
    // debug: SLY3_HUDTIMER=seconds starts the HUD timer (1053, as ASEG event 18 does) at the world's start
    if (const char* sz = std::getenv("SLY3_HUDTIMER")) StartHudTimer(float(std::atof(sz)), psw);
    if (const char* sz = std::getenv("SLY2_HUDSHOW"))
        for (const char* pch = sz; *pch;)
        {
            char* pchEnd = nullptr;
            const long oid = std::strtol(pch, &pchEnd, 0);
            if (pchEnd == pch) break;
            if (LO* plo = PloScreen(psw, OID(oid))) ShowScreenObj(plo, -1);
            pch = *pchEnd == ',' ? pchEnd + 1 : pchEnd;
        }
    if (std::getenv("SLY2_HUDDBG"))
    {
        for (LO* plo : psw->mpcidaplo[S3CID(0x85)])
        {
            const TASK* pt = static_cast<const TASK*>(plo);
            if (pt->idDialog5C != -1) std::printf("hud: task 0x%X prompt 0x%X f60 %d state %d \"%s\"\n", pt->oid, pt->idDialog5C, pt->f60, pt->nState, StrLocalized(psw, pt->idDialog5C).c_str());
        }
        std::printf("hud: gauge %p (player %p) state %d, prompt %p\n", (void*)s_gauge.plo, (void*)s_gauge.ploPlayer, s_gauge.state, (void*)s_prompt.plo);
    }
}

void UpdateHud(SW* psw)
{
    s_pswHud = psw;
    s_psw = psw;
    ++g_cframeScreen;
    // orig 0x001D9648: Start opens the pause menu (0x1B0290; else the press is left for the title), then the
    // widgets: the menu 0x3D9ED0, the gauge, the prompt, the card dialog, the title
    // The original Select shortcut requires R1 released. Advanced mode gives this menu its own action.
    const bool advanced = sly2actions::Active();
    if ((g_grfjoyt & 2) && !FTitleShown() && !FMenuShown() && !FShopShown() && !FGadgetMenuShown() && !FJobHelpShown() && PloPlayerPo() &&
        (advanced ? sly2actions::Pressed(sly2actions::Action::GadgetMenu)
                  : GrfbtnPressed(0x100) && (GrfbtnHeld() & 0x108) == 0x100))
    {
        GrfbtnTakePressed(advanced ? 0x107 : 0x100);
        OpenGadgetMenu(psw, PloPlayerPo());
    }
    // orig 0x1D9648 reads the gameplay pad (JoyFor(2)); a failure screen's
    // PauseGame(0) leaves confirmation available but prevents opening this menu.
    // (Sly 3, orig3 0x21D9E0: only a pad that has a player (0x1A9568) opens it: the attract's START skips the attract)
    if ((g_grfjoyt & 2) && !FTitleShown() && !FMenuShown() && !FShopShown() && !FGadgetMenuShown() && !FJobHelpShown() && FPadHasPlayer3(psw) &&
        GrfbtnPressed(0x800) && FOpenPauseMenu(psw))
        GrfbtnTakePressed(0x800);
    UpdateMenu(psw);
    UpdateShop(psw);
    UpdateJobHelp(psw);
    UpdateGadgetMenu(psw, PloPlayerPo());
    UpdateCheatCodes(psw);   // 0x14BFF8 on 0x2DDEC0 (cheat.h)
    UpdateGauge(s_gauge);
    // (orig3 0x1F4548: the pad's player's gauge. Sly 3's menus pause the pad's player as they open (the gadget grid
    // 0x21FAE0, the ThiefNet 0x220590, the pause menu: 0x1A93C8 -> 0x1A9630), so the gauge loses its player and hides
    // while one is up: natively the same test on the menus)
    const bool fMenuUp = FMenuShown() || FShopShown() || FGadgetMenuShown() || FJobHelpShown() || FNoticeShown3();
    // (orig3 0x1F4548 is the PO's: any current PO with a gauge child shows it, e.g. the hack ship 68931's 74160 (Bentley's
    // gauge on the ship's hit points, the reference's state 1 during Ep3's hacks); natively only a PLAYER (0x34) had one)
    LO* ploGauge = !FTitleShown() && s_psw ? PloPoCurrent(s_psw) : nullptr;
    UpdateGauges3(psw, FPadHasPlayer3(psw) && !fMenuUp ? ploGauge : nullptr);
    UpdateBinocPanels3(psw);   // (the binocucom's window: binoc3.h)
    UpdateCoins3(psw);         // (the coin counter: gauge3.h)
    UpdateNotice3();           // (the HUD notice: gauge3.h)
    // Development-only semantic trace for comparisons with the original gauge.
    static const bool s_fMeter = std::getenv("SLY2N_HUDMETER") != nullptr;
    if (s_fMeter)
    {
        ACTOR* actor = s_gauge.ploPlayer ? PactorFromLo(s_gauge.ploPlayer) : nullptr;
        int* health = actor ? DmgCounterOf(actor) : nullptr;
        std::fprintf(stderr, "HUD_METER {\"frame\":%d,\"t\":%.9g,\"dt\":%.9g,"
                    "\"current_oid\":%d,\"current_cid\":%d,\"screen_available\":%s,"
                    "\"actual_health\":%d,\"actual_capacity\":%d,\"actual_power\":%d,\"actual_power_max\":%d,"
                    "\"hud_health\":%d,\"hud_health_max\":%d,\"hud_power\":%d,\"hud_power_max\":%d,\"hud_gadgets\":%s,"
                    "\"health_shown\":%.9g,\"health_target\":%.9g,\"power_shown\":%.9g,\"power_target\":%.9g,"
                    "\"state\":%d,\"hint10C8\":%d,\"hint10EC\":%d}\n",
                    g_iframeHarness, double(g_clock.t), double(g_clock.dt),
                    s_gauge.ploPlayer ? s_gauge.ploPlayer->oid : -1,
                    s_gauge.ploPlayer ? int(s_gauge.ploPlayer->Cid()) : -1, s_gauge.plo ? "true" : "false",
                    health ? *health : -1, actor ? DmgCapacityOf(actor) : -1,
                    actor ? NActorPower(actor) : -1, actor ? actor->n1300 : -1,
                    g_hudplayer.cHit, g_hudplayer.cHitMax, g_hudplayer.nPower, g_hudplayer.nPowerMax,
                    g_hudplayer.fGadgets ? "true" : "false",
                    double(s_gauge.hShown), double(s_gauge.hTarget), double(s_gauge.gShown), double(s_gauge.gTarget),
                    s_gauge.state, actor ? actor->n10C8 : -1, actor ? actor->n10EC : -1);
    }
    UpdatePrompt(s_prompt);
    // orig: 0x001ADEE8 (the save icon hidden once shown idle for more than a second and the card written; natively
    // the write is synchronous)
    if (s_ploSaveIcon && FScreenObjIdleLonger(s_ploSaveIcon, 1.0f)) HideScreenObj(s_ploSaveIcon);  // 0x1ADE70: vt slot 50
    UpdateFrontEnd(psw);
    UpdateScreenObjs(psw);
    static const bool s_fDbg = std::getenv("SLY2_HUDDBG") != nullptr;
    static int s_stateLast = -2;
    if (s_fDbg && s_gauge.state != s_stateLast)
    {
        s_stateLast = s_gauge.state;
        if (g_transition.ploPlayer) std::printf("hud: transition player oid 0x%X cid 0x%X\n", g_transition.ploPlayer->oid, g_transition.ploPlayer->Cid());
        std::printf("hud: t %.2f player %p gauge state %d (screen state %d, visible %d)\n", g_clock.t3C, (void*)s_gauge.ploPlayer, s_gauge.state,
                    s_gauge.plo ? NScreenObjState(s_gauge.plo) : -1, s_gauge.plo ? int(FScreenObjVisible(s_gauge.plo)) : -1);
    }
}

// orig: 0x0015DC80 module (cid 0x74, a screen fade): started by the splice method 0x10C6A8 (0x15E1D8: its start time
// +0x68, added to the world unless in it), drawn as a clear of the frame (0x15DD48: the colour +0x50 -> +0x54 over
// +0x5C s, +0x54 held +0x60 s, +0x54 -> +0x58 over +0x64 s; each channel by NLerp), removed when the three phases
// are over (0x15DCD8: vt slot 9)
namespace
{
std::map<LO*, float> s_mpfadeStart;
std::map<LO*, int> s_mpfadeView;   // (Sly 3 +0x60: the fade's camera (option 1063): natively the player's view index; none: all)
uint32_t s_serialFades = 0;   // (the world the fades belong to: a new world drops the old one's objects)
// (s3-prologue) a fade's field at its Sly 3 offset, else 0x10 further: the options reach the fields either way (Sly 3's
// setters at +0x40.., the loader's translated EOPIDs 1074..1080 at Sly 2's +0x50..: m_ext's lightning fades 32233 /
// 32235 had colour 0 and drew nothing)
uint32_t UFadeField(const LO* plo, uint32_t ib3)
{
    // (by the object's layout, told by its first colour: Sly 3's +0x40 set, else all at Sly 2's offsets)
    constexpr uint32_t c_uNone = 0xDEADBEEFu;
    const bool fSly3 = plo->U32Field(0, 0x40, c_uNone) != c_uNone;
    return plo->U32Field(0, fSly3 ? ib3 : ib3 + 0x10, 0);
}
int NLerpFade(float g, int a, int b)
{
    const float k = 0.999f;   // 0x3F7FBE77
    if (a == b) return b;
    if (a < b) return a + int(g * ((float(b) + k) - float(a)));
    return b + int((1.0f - g) * ((float(a) + k) - float(b)));
}
// (the fades' world changed: its objects dropped)
void CheckFadeWorld(const SW* psw)
{
    if (psw && s_serialFades != psw->serial)
    {
        s_mpfadeStart.clear();
        s_mpfadeView.clear();
        s_serialFades = psw->serial;
    }
}
// orig3 0x17D270 (Sly 3's FADE, class 0x8A: the colours +0x40 / +0x44 / +0x48 (options 1065..1067), the phases
// +0x4C / +0x50 / +0x54 (1068 / 1070 / 1069), the start +0x58; Sly 2's were 0x10 further: read there, a Sly 3
// fade's colours were its phase lengths)
float DtFadeTotal(const LO* plo)
{
    return std::bit_cast<float>(UFadeField(plo, 0x4C)) + std::bit_cast<float>(UFadeField(plo, 0x50)) +
           std::bit_cast<float>(UFadeField(plo, 0x54));
}
glm::vec4 RgbaFade(const LO* plo, float dt)
{
    const float d5C = std::bit_cast<float>(UFadeField(plo, 0x4C)), d60 = std::bit_cast<float>(UFadeField(plo, 0x50)),
                d64 = std::bit_cast<float>(UFadeField(plo, 0x54));
    const uint32_t c50 = UFadeField(plo, 0x40), c54 = UFadeField(plo, 0x44), c58 = UFadeField(plo, 0x48);
    uint32_t ca = c54, cb = c54;
    float d = 1.0f;
    if (dt < d5C) { ca = c50; cb = c54; d = d5C; }
    else if ((dt -= d5C) < d60) { d = d60; }
    else { dt -= d60; ca = c54; cb = c58; d = d64; }
    const float g = d > 0.0f ? dt / d : 1.0f;
    glm::vec4 rgba;
    for (int i = 0; i < 4; ++i) rgba[i] = float(NLerpFade(g, int((ca >> (8 * i)) & 0xFF), int((cb >> (8 * i)) & 0xFF)));
    return rgba;
}
// (s3-lightning) where in the frame a fade draws: orig3 0x17D270 queues it by its mode +0x5C (Sly 2's +0x6C, the
// loader's layout) into the draw list (0x174FF8: slot = phase x 16 + sub, drawn in slot order, glob.h): mode 0 at
// phase 5 + view, sub 0 (the sky's handler: after the sky (phase 1), before the world, which then covers it: m_ext's
// lightning 32233 lights the sky only); mode 1 at phase 5 + view, sub 15 (the world's last: under the screen objects of
// phase 9: the letterbox bars, the HUD, the binocucom); mode 2 at phase 10 + view, sub 15 (after the screen objects and
// the foreground kinds: the whole picture tinted, the bars and the HUD under it but still drawn, m_ext's 32235) while
// no big screen object shows (0x4797B8 = SW +0x4338, CBigScreenObjsShown), else as mode 1. The reference's frames at
// a flash (vblank 2068 of the boot: the bars yellow-tinted, the sky yellow). Before, every fade was drawn first in the
// HUD at depth 1 and the screen objects after it failed the depth test: the bars, the HUD, the binocucom vanished.
FADEPH FadephOf(const LO* plo, const SW* psw)
{
    switch (UFadeField(plo, 0x5C))
    {
    case 1: return FADEPH_Under;
    case 2: return psw && CBigScreenObjsShown(psw) != 0 ? FADEPH_Under : FADEPH_Over;
    default: return FADEPH_Sky;
    }
}
// The fades of that phase for that view (-1: the whole picture); fFallback: the sky's fades too (no scene pass drew them)
int CFadesOf(const SW* psw, FADEPH ph, int iview, bool fSkyToo, glm::vec4* argba, int cmax)
{
    int c = 0;
    for (const auto& [plo, tStart] : s_mpfadeStart)
    {
        const float dt = g_clock.t - tStart;
        if (!plo->fInWorld || DtFadeTotal(plo) < dt) continue;
        // (a fade on a player's camera (0x17D270's +0x60 rectangle): drawn in that player's view only)
        if (auto iv = s_mpfadeView.find(plo); iv != s_mpfadeView.end() && iv->second >= 0 && iv->second != iview) continue;
        const FADEPH phFade = FadephOf(plo, psw);
        if (phFade != ph && !(fSkyToo && phFade == FADEPH_Sky)) continue;
        if (c < cmax) argba[c++] = RgbaFade(plo, dt);
    }
    return c;
}
// (0x15DCD8: vt slot 9) the fades whose three phases are over removed
void ExpireFades(SW* psw)
{
    CheckFadeWorld(psw);
    for (auto it = s_mpfadeStart.begin(); it != s_mpfadeStart.end();)
    {
        LO* plo = it->first;
        if (!plo->fInWorld || DtFadeTotal(plo) < g_clock.t - it->second)
        {
            if (plo->fInWorld) RemoveLo(psw, plo);   // (vt slot 9)
            s_mpfadeView.erase(plo);
            it = s_mpfadeStart.erase(it);
            continue;
        }
        ++it;
    }
}
// The fades of a phase drawn as a HUD layer of their own (its own depth: the screen objects after it are not hidden)
void DrawFadesHud(SW* psw, FADEPH ph, bool fSkyToo, int width, int height)
{
    glm::vec4 argba[16];
    const int c = CFadesOf(psw, ph, g_iviewHud3, fSkyToo, argba, 16);
    if (c == 0) return;
    g_hud.Begin();
    for (int i = 0; i < c; ++i) g_hud.Fade(argba[i]);
    g_hud.Flush(width, height);
}
}  // namespace

int g_iviewHud3 = -1;
int g_iviewScene3 = -1;
bool g_fFadeSkyPass = false;

int CFadesSky3(glm::vec4* argba, int cmax)
{
    if (!g_psw) return 0;
    CheckFadeWorld(g_psw);
    return CFadesOf(g_psw, FADEPH_Sky, g_iviewScene3, false, argba, cmax);
}

// orig: 0x0015E1D8 (a fade object (cid 0x74) started: its start time +0x68, added to the world unless in it)
// (orig3 0x17D7D0: the start +0x58, unless in the world (bit 56))
void StartFadeLo(LO* plo)
{
    if (plo && !plo->fInWorld)
    {
        if (g_psw && s_serialFades != g_psw->serial) { s_mpfadeStart.clear(); s_mpfadeView.clear(); s_serialFades = g_psw->serial; }
        s_mpfadeStart[plo] = g_clock.t;
        if (static const bool s_f = std::getenv("SLY3_FADEFIELDS") != nullptr; s_f)
        {
            std::printf("fade start oid %d t %.2f:", plo->oid, g_clock.t);
            for (uint32_t ib = 0x40; ib < 0x78; ib += 4) std::printf(" %X=%08X", ib, plo->U32Field(0, ib, 0xDEADBEEFu));
            std::printf("\n");
        }
        if (g_psw) AddLo(g_psw, plo);   // (vt slot 8)
    }
}

// The same native recovery effect, labelled by seat for the split renderer.
void StartPlayerRecoveryFade3(LO* plo, LO* actor)
{
    if (!split3::FFreeRoam() || !g_psw || !actor) { StartFadeLo(plo); return; }
    if (!plo || plo->fInWorld) return;
    CheckFadeWorld(g_psw);
    for (int i=0;i<2;++i)
        if (split3::PloPlayer(g_psw,i)==actor) {
            s_mpfadeView[plo]=i;
            StartFadeLo(plo);
            return;
        }
    StartFadeLo(plo);
}

namespace
{
struct INITFADE
{
    INITFADE()
    {
        RegisterObjectMethod(0x10C6A8, [](LO* plo, const std::vector<CRef>&) {
            StartFadeLo(plo);
            return CRef(TAGK_Void);
        });
        // orig3 0x10B2F0 (FADE option 1063, 0x17D820): the camera +0x60 (the world's options 1005 / 1006: a player's
        // view; natively the player character stands for it, spliceglue.cpp), then the start
        RegisterObjectMethod3(0x10B2F0, [](LO* plo, const std::vector<CRef>& a) {
            LO* pcam = a.empty() ? nullptr : dynamic_cast<LO*>(a[0].m_pbasic);
            int iview = -1;
            for (int i = 0; pcam && g_psw && i < 2; ++i)
                if (split3::PloPlayer(g_psw, i) == pcam) iview = i;
            if (plo && !plo->fInWorld) s_mpfadeView[plo] = iview;
            StartFadeLo(plo);
            return CRef(TAGK_Void);
        });
    }
} s_initfade;
}  // namespace

void DrawHud(SW* psw, int width, int height, bool fOverLater)
{
    const bool fFades = psw && !g_hud.fCenter2p && !g_hud.fWhole2p;
    if (fFades)
    {
        // (the fades under the screen objects, each phase its own layer; the sky's here only when no scene pass drew them)
        ExpireFades(psw);
        DrawFadesHud(psw, FADEPH_Under, !g_fFadeSkyPass, width, height);
        g_fFadeSkyPass = false;
    }
    g_hud.Begin();
    // (debugmenu.h: F11 hides the HUD for clean pictures; the game's own menus stay)
    if (!FDebugHudHidden() || FMenuShown()) DrawScreenObjs(psw);
    if (psw && split3::FFreeRoam() && g_iviewHud3 >= 0 && !FDebugHudHidden() && !FMenuShown()
        && FCarmEnhancedPlayer3(split3::PloPlayer(psw, g_iviewHud3)) && FPcCarmCrosshair())
        DrawPcCarmCrosshair();
    if (!g_hud.fCenter2p && !g_hud.fWhole2p)
    {
        DrawHackCursor();   // (hackmouse.h: the hacking minigame's mouse cursor)
        DrawSkipCut();   // (skipcut.h: the hint / the indicator over everything)
        if (psw && !FDebugHudHidden() && !FMenuShown() && !split3::FActive() && !FSkipCutFastForward())
        {
#ifdef SLY_RUNTIME_BEHAVIOR
            // DrawScreenObjs discovers the current world's fonts even
            // when the first rendered frame already shows the catalog.
            if (sly3::FTestInventoryView()) g_hud.Begin();
            else
#endif
            {
                sly3mod::DrawHudMessages();
                sly3::DrawModVehicleSpawnHint(psw);
            }
#ifdef SLY_RUNTIME_BEHAVIOR
            sly3::DrawTestInventory(psw);
#endif
        }
    }
    g_hud.Flush(width, height);
    if (fFades && !fOverLater) DrawFadesHud(psw, FADEPH_Over, false, width, height);
}

void DrawHudFadesOver(SW* psw, int width, int height)
{
    if (psw && !g_hud.fCenter2p && !g_hud.fWhole2p) DrawFadesHud(psw, FADEPH_Over, false, width, height);
}

bool (*g_pfnWriteSave)() = nullptr;

void HudAutoSave(bool fForce)
{
    if (std::getenv("SLY2N_SAVEPRINT"))
        std::printf("autosave? force %d slot %d pending %d episode %d\n", (int)fForce, g_islotChosen, (int)g_transition.fPending, IepisodeCur());
    // orig3 0x001CFE08 (Sly 2 0x1ABD98): no slot chosen (card +0x13950), nothing to save to; no save while a world
    // change is under way (FTransitionBusy 0x25AE28: a request pending, an exit fired (SW +0x4424), the wipe going
    // out); none in the prologue (the episode 0x4798A0 Intro in m_ext, world 0x47989C 35). (The card's own busy flag
    // +0x1395C and 0x36DBA8: TODO(sly3).) fForce (the copied front end's) skips only the prologue rule.
    if (g_islotChosen < 0) return;
    if (g_transition.fPending || g_transition.wipes == WIPES_Out || (g_psw && g_psw->ploExitPending)) return;
    if (IepisodeCur() == sly3::EP_Intro && g_transition.iwrecCur == sly3::WORLD_PROLOGUE && !fForce) return;
    const CRef ref = RefGetProgress({"flags", "fAutosaveWarned"});
    const bool fWarned = (ref.m_tagk == TAGK_Bool && ref.m_bool) || (ref.m_tagk == TAGK_S32 && ref.m_n != 0);
    if (!fWarned)
    {
        ShowCardMessage(0x2F, 3);   // (orig3 0x3751D0 +0x60 = 3: the save follows the warning 0x2F)
        return;
    }
    // orig 0x001ABCE8 (the record into the slot, written) and 0x001ADE38 (the card icon 0x5D4 for a second)
    const bool f = FWriteSaveSlot(g_islotChosen);
    std::printf("auto-save: slot %d %s\n", g_islotChosen + 1, f ? "written" : "not written");
    if (s_ploSaveIcon) ShowScreenObj(s_ploSaveIcon, -1);  // 0x1ADE38 (vt slot 49)
}

// (Sly 3) orig3 0x001A9568 (the pad's player record +0x110C, 0x1F4B30, and no lock on the pad +0x1184, 0x1A9538):
// the current player has the pad (EnablePo). Interim (TODO(sly3) the player code: the pad's player record): the copied
// start enables the boot world's player at once, where the original gives m_ext's Sly the pad only at the prologue's
// gameplay start (4273); so not while a script drives the camera (the attract 4262, the title 4268: their START is
// theirs)
bool FPadHasPlayer3(SW* psw)
{
    LO* plo = psw ? PloPoCurrent(psw) : nullptr;
    return plo && NPoEnabled(plo) > 0 && !FScriptCameraActive3();
}
