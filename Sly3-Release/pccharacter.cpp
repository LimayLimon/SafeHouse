#include "pcguest3.h"
// PC addition, not in the original game: the debug menu's guest characters and outfits (pccharacter.h).
// Nothing here runs unless the debug menu (Debug keys) asks for it.
#include "pccharacter.h"
#include "splitscreen3.h"
#include "aicarm3.h"
#include "game/sly3.h"
#include "sly.h"
#include "pcguard.h"
#include "pcrc.h"
#include "pcloader.h"

#include "activate.h"
#include "actor.h"
#include "cplcy.h"
#include "damage.h"
#include "display.h"
#include "hud.h"
#include "actanim.h"
#include "anim.h"
#include "asega.h"
#include "bone.h"
#include "brx.h"
#include "clock.h"
#include "cls.h"
#include "cm.h"
#include "glob.h"
#include "joy.h"
#include "lo.h"
#include "pcinput.h"
#include "po.h"
#include "shd.h"
#include "sm.h"
#include "so.h"
#include "sound.h"
#include "projectile.h"
#include "stepphys.h"
#include "guard.h"
#include "debugphys.h"
#include "spliceglue.h"
#include "step.h"
#include "sw.h"
#include "transition.h"
#include "worldaccess.h"
#include "xf.h"
#include "frame.h"
#include "geom.h"
#include "nav.h"
#include "navlink.h"
#include "aijobs.h"
#include "bsp.h"
#include "physworld.h"
#include "proc.h"
#include <string_view>
#include <string>
void PrintRef(const CRef& ref, std::string* ps);  // bif.cpp (debug)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

extern std::unordered_map<int, int> g_mpoidiwrecTask;
void SetLauncherAim(LO* plaunch, LO* ptarget, const glm::vec3& offset);  // launcher.cpp
void LaunchPcLegacyCarmShot3(ALO* pp, const glm::vec3& posAim);
void LaunchFrom(LO* plaunch, LO* po);                                       // launcher.cpp (method 508, 0x1D6B00)
extern int g_iframeMain;   // game.cpp (debug: the animation survey's frames)   // autoplay.cpp / brx.cpp (the loader adds to it)

namespace
{
// ------------------------------------------------------------ the table
// Carmelita (cid 0x3F guard 12712) has the same object, animations and kind table (EOPID 243) in all three worlds; only
// her meshes differ. Her animations (looked at one by one): the idle SM 418 (her kind table's state bits 1 / 2: a
// relaxed stand, the pistol down), 416 a relaxed walk (204 / s: her walk, scaled down for the slow walk), 13171 a
// stride with the pistol held forward (250 / s: the table's moving entry, bits 9 / 10), 13187 her run (600 / s: the
// table's chase entries {27 9} / {28 9} / {31 9}, as she runs after Sly in the prologue and A Friend in Need: R1),
// 590 her jumping dive (the stepped kind-2 move of bit 15), 13177 her damage reaction (confirmed in
// Blender), 13212 a pistol strike. Not drawn: her dizzy birds (13144: 13145 / 13153's 13148, a KO's), the
// pickpocket loot she carries (12787, cid 0x63) and the shock effects (13118's
// groups, 13108); her AI and scripts may toggle several visual groups.
// Carmelita visual groups, identified from the Blender export:
// 12982 = flashlight/illumination geometry; 13061 and 13063 = ground-light layers.
// Keep 13054 hidden. IDs refer to whole mesh groups, not individual submeshes.
const int s_an0CarmHide[] = {13061, 13063, 12982, 13054, -1};
// Native Sly 3 flashlight groups documented in aicarm3.cpp.
constexpr int s_anLegacyLight[] = {8699, 8697, 8620};
bool s_fLegacyLight = true;
bool FLegacyLightGroup(int id) { for(int k:s_anLegacyLight) if(k==id) return true; return false; }
void ApplyLegacyLight(ALO* p, bool on)
{
    if(!p||!p->pglobset) return;
    for(int k:s_anLegacyLight)
        if(std::any_of(p->pglobset->aglob.begin(),p->pglobset->aglob.end(),[&](const GLOB& g){return g.n0==k;}))
            ShowAloGlobs(p,k,on);
}
const int s_aoidCarmHide[] = {13144, 12787, 13118, 13108, -1};
// her ballroom dress (8610: the ballroom's scripts show it when she comes in; loaded hidden)
const int s_an0CarmTangoShow[] = {8610, -1};
// Sly's ballroom model (record 11) has his own groups and the tuxedo's, all shown as loaded; the dances (jobs 2059 /
// 1593's scripts) show the tuxedo's (3818 its body, 4125, 4148, 4201, 4254, 4256, 4273) and hide the ones it replaces
// (313 his body, 320, 3905, 4167, 4203, 4246). The rest (his hands' and face's groups) stay his animations' business.
const int s_an0TangoShow[] = {3818, 4125, 4148, 4201, 4254, 4256, 4273, -1};
const int s_an0TangoHide[] = {313, 320, 3905, 4167, 4203, 4246, -1};
const int s_anNone[] = {-1};
// Her moveset's parts (the same in the three files): the high jump 13167 (her crouching launch: the leap of her chase),
// her turn in place (her set has no turn: her AI turns her body; her side steps 13181 left / 13183 right, 300 / s),
// her shot (13212's script event 17903 in her world: the launcher 13048 throws an instance of proxy 12734, the
// straight projectile 12736 (cid 0x51, 1300 / s, the shock's emitters and burst), 0.25 s into the animation, from her
// world's point 12979 on her arm's record; that record is aimed by her AI's arm controller, which the puppet does not
// run, so the muzzle here is where the animation's pose holds the pistol: 80 ahead, 15 right, 105 up).
// Her camera (R37): her collision body (94 x 143) is Sly's size, so the computed fit framed her as close as Sly, but
// she stands upright (her head about 230 above her feet, her ears 250; Sly crouches, his head about 140): her figure
// filled the picture. The camera is pulled back and its focus raised for her real height (her model is drawn at its
// own size: the same file, no scale on her records; in the tango, job 1593, her head and Sly's are level).
constexpr float c_uCarmCamDist = 1.25f, c_sCarmCamHeight = 150.0f;
// Her run cycle 13187's own ground speed (measured: her feet's speed while on the ground in her frame,
// SLY2N_PCCHARFEET, 712 / s and more: about 760; the table's chase entries move her at 600, the cycle was made faster):
// her run is played at the speed's share of it, so at Sly's 830 / s her feet keep to the ground (x 1.09; it was 600:
// x 1.38, too fast). Her walk 416 measured 195 / s (204 kept).
constexpr float c_sCarmRunCycle = 760.0f;
// Playable Carmelita: never select 13177 for fall or landing. Reserve it for
// a one-shot visual reaction to an actual loss of health (see StepPuppet).
constexpr int c_oidCarmHurt = 13177;
constexpr int c_oidCarmDeath = 13177;  // provisional death pose, held until the player recovers / reloads
const PCCHARDEF s_adef[] = {
    {"Carmelita (Prologue)", PCCHARK_Puppet, 0, 12712, 418, 416, 13187, 590, 13177, 13177, 13212, 13167, 13181, 13183, 12736, 13048, 0.25f, {80.0f, 15.0f, 105.0f}, 204.0f, c_sCarmRunCycle, s_an0CarmHide, s_aoidCarmHide, s_anNone, -1, nullptr, 0.0f, 0.0f, c_uCarmCamDist, c_sCarmCamHeight},
    {"Carmelita (Snow, Episode 6)", PCCHARK_Puppet, 27, 12712, 418, 416, 13187, 590, 13177, 13177, 13212, 13167, 13181, 13183, 12736, 13048, 0.25f, {80.0f, 15.0f, 105.0f}, 204.0f, c_sCarmRunCycle, s_an0CarmHide, s_aoidCarmHide, s_anNone, -1, nullptr, 0.0f, 0.0f, c_uCarmCamDist, c_sCarmCamHeight},
    {"Carmelita (Tango, Episode 2)", PCCHARK_Puppet, 11, 12712, 418, 416, 13187, 590, 13177, 13177, 13212, 13167, 13181, 13183, 12736, 13048, 0.25f, {80.0f, 15.0f, 105.0f}, 204.0f, c_sCarmRunCycle, s_an0CarmHide, s_aoidCarmHide, s_an0CarmTangoShow, -1, nullptr, 0.0f, 0.0f, c_uCarmCamDist, c_sCarmCamHeight},
    {"Tango (Episode 2)", PCCHARK_SlyOutfit, 11, 7, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0.0f, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, s_an0TangoHide, s_anNone, s_an0TangoShow},
};
// The whole table: the entries above, then the guards and bosses (pcguard.cpp's table, kinds Guard / Boss; their
// animations are filled from their own kind table when first used, PcGuardBegin)
// Experimental independent profile. Use the existing Sly 3 Venice model; never
// interpret a Sly 2 world index as a Sly 3 world index.
constexpr int kLegacyCarmWorld = 3, kLegacyCarmOid = 28;
const PCCHARDEF s_legacyCarm = {
    "Carmelita Legacy (Sly 2 controls)", PCCHARK_Puppet, kLegacyCarmWorld, kLegacyCarmOid,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    0.0f, {0.0f, 0.0f, 0.0f}, 250.0f, c_sCarmRunCycle,
    s_anNone, s_anNone, s_anNone, -1, nullptr, 0.0f, 0.0f,
    c_uCarmCamDist, c_sCarmCamHeight
};
// Private inspection-only profile. The native model is read from the installed
// source world, never exported or reconstructed. No playable definition is exposed.
constexpr int kTsaoLabWorld = 26;
const PCCHARDEF s_tsaoLab = {
    "Tsao Animation Lab", PCCHARK_Puppet, kTsaoLabWorld, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    0.0f, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f,
    s_anNone, s_anNone, s_anNone
};
std::vector<PCCHARDEF>& Adef()
{
    static std::vector<PCCHARDEF> s_a = [] {
        std::vector<PCCHARDEF> a(std::begin(s_adef), std::end(s_adef));
        AppendPcGuardCharDefs(a);
        a.push_back(s_legacyCarm); // keep existing definition indices unchanged
        a.push_back(s_tsaoLab);     // private, excluded from CPcCharDefs()
        return a;
    }();
    return s_a;
}
int CDef() { return int(Adef().size()); }
int IdefLegacyCarm() { return CDef()-2; }
int IdefTsaoLab() { return CDef()-1; }
bool FLegacyCarm(int idef) { return idef >= 0 && idef == IdefLegacyCarm(); }
bool FTsaoLabDef(int idef) { return idef >= 0 && idef == IdefTsaoLab(); }
const char* s_pchzLegacyStatus = "Off";
int s_legacyHurt = -1, s_legacyDeath = -1;

// Independent visual inspector: no actor controller, asset copy or gameplay events.
struct CARMLAB
{
    bool active=false, paused=false, loop=true, restart=true, step=false;
    bool oldMoves=true, oldLight=true;
    int index=0, rate=2, idef=-1;
    int accessoryMode=0; // both, first, second, off
    uint32_t serial=0;
    std::vector<ASEG*> clips;
    std::vector<int> ids;
    std::string status="Off";
};
CARMLAB s_lab;
std::vector<int> s_labFavorites, s_tsaoFavorites;
bool FLabProfile(int idef) { return s_lab.active && idef>=0 && s_lab.idef==idef; }
std::vector<int>& LabFavorites() { return FTsaoLabDef(s_lab.idef)?s_tsaoFavorites:s_labFavorites; }
constexpr float s_labRates[]={0.25f,0.5f,1.f,2.f};
// drawn on the player as a puppet: Carmelita, the guards and the bosses (their moves: pcguard.cpp)
bool FPuppetKind(PCCHARK k) { return k == PCCHARK_Puppet || k == PCCHARK_Guard || k == PCCHARK_Boss; }
bool FGuardDef(const PCCHARDEF& def) { return def.kind == PCCHARK_Guard || def.kind == PCCHARK_Boss; }

bool FPrint()
{
    static const bool s_f = std::getenv("SLY2N_PCCHARPRINT") != nullptr;
    return s_f;
}

// ------------------------------------------------------------ the kept worlds (pcloader.h)
SW* PswKeptOf(int idef) { return PswKeptWorld(Adef()[idef].iwrec); }
bool FKeptReady(int idef) { return PckwsKeptWorld(Adef()[idef].iwrec) == PCKWS_Ready; }

ALO* PaloFindModel(int iwrec, int oid) { return static_cast<ALO*>(PloKeptFind(iwrec, oid, S3CID(0x30))); }

// An object of the model's tree, else the first of its oid in the kept world.
LO* PloFindNear(SW* pswKept, ALO* proot, int oid)
{
    if (oid < 0 || !pswKept) return nullptr;
    LO* ploAny = nullptr;
    for (const auto& plo : pswKept->aploAll)
        if (plo->oid == oid)
        {
            if (FLoInParentChain(plo.get(), proot)) return plo.get();
            if (!ploAny) ploAny = plo.get();
        }
    return ploAny;
}

// ------------------------------------------------------------ state
int s_idefPuppet = -1, s_idefSly = -1;
int s_idefPuppetWant = -2, s_idefSlyWant = -2;   // (-2: nothing waiting for a load)
bool s_fSceneRebuild = false;

// Carmelita only: a session-local health counter, separate from the host actor's progress slot.
// Custom 600 HP capacity. No save-format changes.
constexpr int c_nCarmHealthMax = 600;
int s_nCarmHealth = c_nCarmHealthMax;
struct CARMHEALTHBIND
{
    LO* plo = nullptr;
    ACTOR* pa = nullptr;
    int* pnOriginal = nullptr;
    int nCapacityOriginal = 0;
    uint32_t serial = 0;
} s_carmHealthBind;

void RestoreCarmHealth()
{
    const CARMHEALTHBIND old = s_carmHealthBind;
    s_carmHealthBind = {};
    if (!old.pa || !g_psw || g_psw->serial != old.serial) return;
    // Only dereference a host that still belongs to the live world.
    for (const auto& plo : g_psw->aploAll)
        if (plo.get() == old.plo)
        {
            ACTOR* pa = PactorFromLo(plo.get());
            if (pa == old.pa && DmgCounterOf(pa) == &s_nCarmHealth)
            {
                SetDmgCounter(pa, old.pnOriginal);
                SetDmgCapacity(pa, old.nCapacityOriginal);
            }
            break;
        }
}

bool SyncCarmHealth(SW* psw, LO* plo, bool fCarm)
{
    ACTOR* pa = fCarm && plo ? PactorFromLo(plo) : nullptr;
    if (!pa || !DmgCounterOf(pa))
    {
        const bool fWasBound = s_carmHealthBind.pa != nullptr;
        RestoreCarmHealth();
        return fWasBound;
    }
    if (s_carmHealthBind.pa == pa && s_carmHealthBind.plo == plo &&
        s_carmHealthBind.serial == psw->serial)
    {
        if (DmgCounterOf(pa) == &s_nCarmHealth)
        {
            s_nCarmHealth = std::clamp(s_nCarmHealth, 0, c_nCarmHealthMax);
            return false;
        }
        // A native counter initialization replaced the pointer (e.g. checkpoint restart).
        // Keep the host's newly assigned slot, and refill Carmelita after a defeat.
        if (s_nCarmHealth <= 0) s_nCarmHealth = c_nCarmHealthMax;
        s_carmHealthBind = {};
    }
    else RestoreCarmHealth();
    int* pn = DmgCounterOf(pa);
    if (!pn || pn == &s_nCarmHealth) return false;
    s_carmHealthBind = {plo, pa, pn, DmgCapacityOf(pa), psw->serial};
    SetDmgCounter(pa, &s_nCarmHealth);
    SetDmgCapacity(pa, c_nCarmHealthMax);
    return true;
}


// The puppet's motion (from the player's: StepPuppet)
enum PUPM { PUPM_None, PUPM_Idle, PUPM_Walk, PUPM_Run, PUPM_Air, PUPM_Attack, PUPM_Land, PUPM_Turn, PUPM_Aim, PUPM_Gesture, PUPM_Hurt, PUPM_Dead, PUPM_ContextHigh };

struct PUPPET
{
    int idef = -1;
    SW* pswKept = nullptr;         // its kept world (pcloader.h)
    ALO* proot = nullptr;
    std::vector<ALO*> apaloTree;   // its ALOs, parents first
    std::vector<ALO*> apaloDraw;   // the ones drawn (with meshes, not hidden)
    // Visual inspection only: temporary overrides of an existing attachment.
    ALO* paloLabAccessory = nullptr;
    int aLabGroups[2] = {-1,-1};
    std::vector<std::pair<int32_t,bool>> aLabAccessoryVisibility;
    ASEGA* pasega = nullptr;
    ASEG* pasegCur = nullptr;
    bool fLoop = true;
    PUPM pupm = PUPM_None;
    int oidGesture = -1;           // R2 / L1 / L2 / D-pad Up / Down: one-shot animations
    LO* ploPlayer = nullptr;       // the hidden player
    bool fPlayerDrawn = false;     // it would be drawn (she is drawn when it would be: cutscenes, binocucom, fades)
    uint32_t serial = 0;           // its world's
    glm::vec3 posPrev{0.0f};
    bool fPrev = false;
    float sSpeed = 0.0f;           // smoothed ground speed
    glm::vec2 vGround{0.0f};       // smoothed ground velocity (her aim mode's strafe direction)
    float dtAir = 0.0f;            // how long off the floor
    float dtAttack = 0.0f;         // the attack's time left
    float dtHurt = 0.0f;            // Carmelita's one-shot 13177 on genuine damage
    int nHealthPrev = 0;            // previous health from the real ACTOR damage controller
    bool fHealthPrev = false;       // prevents a false trigger on player/world changes
    bool fDamagePending = false;    // accepted real HP loss, consumed once by the visual update
    float dtLand = 0.0f;           // the landing's time left (her moveset)
    float dtAirHold = 0.0f;        // her jump's start: in the air whatever the floor says (her moveset)
    // Visual phases of contextual Circle only; the player's real jump still owns physics.
    int highPhase = 0; // 0 none, 1 preparation, 2 airborne, 3 recovery
    float highTakeoff = 0.f, highApproach = 0.f, highContact = 0.f, highEnd = 0.f;
    float highStarted = 0.f, highDuration = 0.f;
    bool highLeftFloor = false;
    bool fFlip = false;            // her double jump's flip (590's roll) playing
    // her shot over her walk / run / strafe: the shot's animation on her upper body only (records under
    // c_ixfCarmUpper), the legs keep the locomotion's cycle
    ASEGA* pasegaUpper = nullptr;
    ASEG* pasegUpper = nullptr;
    ASEGA* pasegaHurt = nullptr; // independent visual layer, never the movement/shot controller
    float radPrev = 0.0f;          // the heading of the step before
    float wTurn = 0.0f;            // the smoothed turn rate (radians / s)
    // its parts added / removed by its animations (events 7 / 8, a guard's: the flashlight guard's muzzle flash): their
    // fade (0 hidden) and its rate; the ones its world removes at its start begin hidden
    struct PARTFADE { float g = 1.0f, dg = 0.0f; };
    std::unordered_map<const ALO*, PARTFADE> mppartfade;
} s_pup;

// ------------------------------------------------------------ Carmelita's moveset (state)
// Tuning (her moves on Sly's object): her walk by the stick (her walk cycle's speed at a full push, slower below), her
// run with R1 held (her chase's run cycle and speed), her jump 170 units high (Sly's 215, no double jump), her high
// jump 520; her shot aims at the nearest guard within 3000 ahead (40 degrees either side), else straight ahead.
constexpr float c_uSlowWalk = 0.3f;    // her slowest walk (a slight push): this much of her walk's speed
// her jump 200 units high (round 3: a bit higher than 170; Sly's 215), her double jump 180 more from where she is (Sly's
// goes to 315), her high jump 520
// (her double jump's second jump 250 (180 before) and her high jump 580 (520 before): "her
// mega jump a bit higher")
constexpr float c_hJump = 200.0f, c_hJumpDouble = 250.0f, c_hJumpHigh = 580.0f;
// her double jump's flip: her leap 590 ends in a forward roll out of the dive (0.78 .. 1.25 s: upside down at 0.85 ..
// 1.05, on her feet at 1.25); the double jump plays that part (her set has no other flip / somersault: every clip
// of her three files looked at)
constexpr float c_tFlipStart = 0.78f, c_tFlipEnd = 1.25f;
// her upper body (the shot over her walk): record 13 (the spine above the hips' branch: her chest, arms, head) and
// everything under it; the hips, legs, tail and coat stay the locomotion's
constexpr size_t c_ixfCarmUpper = 13;
constexpr float c_sShotRange = 3000.0f;
// her run (R1): Sly's own R1 run (his state 1: 830 / s on open ground, measured with SLY2N_FRAMETICK in world 27; his
// run without R1, state 12, 510 / s)
constexpr float c_sRunSly = 830.0f;
// Her aim mode (Triangle/Y toggle; Sly 3's strafe with her shock pistol): the crosshair this far above the picture's centre
// (NDC; her head is near the centre), the camera's focus raised to it and the camera a bit nearer while aiming; the
// shot goes to the crosshair's point c_sAimDist beyond her, or to the guard locked on (within c_radAimLock (20 degrees)
// of her aim across and c_sShotRange of her, on the picture: the one nearest her aim); she strafes at c_sStrafe at a full push
// (R1: c_sStrafeFast), with her chase's directional run cycles (13187 forward, 13185 back, 13181 left, 13183 right, 600 /
// s) and, standing, the requested pose 7615 (replacing 17989; 13175 is her
// alert stance: the pistol held low behind her, bouncing on her feet, which made her look turned round).
constexpr float c_yAimNdc = 0.22f, c_sAimDist = 2500.0f, c_radAimLock = 0.35f;
constexpr float c_sAimCamHeight = 215.0f, c_uAimCamNear = 0.85f;
constexpr float c_sStrafe = 420.0f, c_sStrafeFast = 600.0f;
constexpr int c_oidAimIdle = 7615, c_oidCarmAimedShot = 13214, c_oidStrafeF = 13187, c_oidStrafeB = 13185, c_oidStrafeL = 13181, c_oidStrafeR = 13183;
constexpr int c_cShot = 5;              // her shots in the world at once (three before the aim mode's faster fire)
bool s_fMoveset = true;              // the menu's "Carmelita's moves"
std::vector<ALO*> s_apaloShot;       // her shot's projectiles in the current world (clones made at its load)
uint32_t s_serialShot = 0;           // (their world's)
bool s_fShotPending = false;         // her attack animation runs, the shot not thrown yet
LO* s_ploShotTarget = nullptr;       // the guard aimed at (its world's)
float s_radShot = 0.0f;              // the heading at the shot's start
bool s_fJumpNew = false, s_fJumpHigh = false, s_fJumpDouble = false;  // a jump of hers started (her jump / high jump animation from its start)
// her aim mode (PcCarmAimInput, each step of the player's input)
bool s_fAim = false;                 // aiming this step (the toggle on, in a state she aims in)
bool s_fAimOn = false;               // the aim mode's toggle (Triangle: on / off; it was held)
bool s_fTrianglePrev = false;
int s_iframeAim = -1;                // (the step it was set in: stale when the player's input did not run)
float s_radAim = 0.0f;               // the camera's heading: hers while aiming
glm::vec3 s_posAim{0.0f};            // the crosshair's point (or the locked guard's centre)
LO* s_ploAimLock = nullptr;          // the guard locked on (its world's)
glm::vec2 s_ndcCross{0.0f};          // the crosshair on the picture (NDC)
float s_uAimCam = 0.0f;              // the aim camera's blend (0 .. 1)
bool s_fShotAimed = false;           // the shot in its animation goes to s_posShotAim (thrown in the aim mode)
glm::vec3 s_posShotAim{0.0f};

// Experimental contextual jump, on the host's normal jump state. No position warps.
struct CARMCTXPLAN { glm::vec3 goal{0.f}, vel{0.f}; float duration=0.f; };
struct CARMCTX {
    ALO* player=nullptr; uint32_t serial=0; bool selecting=false, valid=false, armed=false, flight=false, preparing=false;
    int frame=-1; double pressed=0.0, nextProbe=0.0; float heading=0.f, magnitude=0.55f, started=0.f;
    glm::vec3 origin{0.f}; CARMCTXPLAN plan{};
} s_carmCtx;
bool CarmCtxSame(const ALO* p) { return p && g_psw && s_carmCtx.player==p && s_carmCtx.serial==g_psw->serial; }
void ResetCarmCtx() { s_carmCtx=CARMCTX{}; }
// Selection uses monotonic wall time; preparation and flight still use simulation time.
double CarmCtxNow() {
    using Clock = std::chrono::steady_clock;
    static const auto epoch=Clock::now();
    return std::chrono::duration<double>(Clock::now()-epoch).count();
}
bool FMovesetLive() { return !s_lab.active && s_fMoveset && s_idefPuppet >= 0 && s_pup.proot && g_psw && s_pup.serial == g_psw->serial; }
bool FAimLive() { return s_fAim && s_iframeAim == g_iframeMain && FMovesetLive(); }

// ------------------------------------------------------------ the puppet's animations
bool FHiddenPart(const LO* plo)
{
    const PCCHARDEF& def = Adef()[s_pup.idef];
    for (; plo; plo = plo->paloParent)
        for (const int* p = def.aoidHide; *p != -1; ++p)
            if (plo->oid == *p) return true;
    return false;
}

bool FMovesetPlayer(const LO* plo)
{
    // (Sly, Murray or Bentley: her moves on any of them)
    return FMovesetLive() && plo && plo == s_pup.ploPlayer &&
           (FCidDerivedFrom(plo->Cid(), S3CID(0x35)) || FCidDerivedFrom(plo->Cid(), S3CID(0x36)) || FCidDerivedFrom(plo->Cid(), S3CID(0x37)));
}

// Her animation's mesh-group events (kinds 13 / 14: a group shown / hidden, 0x210408 / 0x2104A0) on her own objects;
// with her moveset also its sounds (kind 0: her steps, jumps and shot, 0x210740's parameters, at the player); the other
// events (scripts, messages, effects) belong to her world and are not fired.
void FirePuppetGlobEvents(const std::vector<ASEGEV>& aev, float t0, float t1, bool fAll)
{
    const PCCHARDEF& def = Adef()[s_pup.idef];
    for (const ASEGEV& ev : aev)
    {
        if (ev.kind == 0 && ev.an[0] != -1 && (fAll || (ev.t > t0 && ev.t <= t1)) && FMovesetPlayer(s_pup.ploPlayer))
        {
            // Only Carmelita's locomotion events use the strict bank lookup.
            // Shots, voices, and all other characters keep the previous path.
            const bool fCarmStep = FLegacyCarm(s_pup.idef); // native kept-bank sounds only, no ID fallback
            CSnd* psnd = fCarmStep ? PsndNewPcCarmFootstep(def.iwrec, ev.an[0])
                                    : PsndNewPcKept(def.iwrec, ev.an[0]);
            if (!psnd) continue;
            if (psnd->Kind() == 2) { psnd->Stop(0.0f); continue; }   // (no loopers: nothing would stop them)
            psnd->SetSource(s_pup.ploPlayer);
            psnd->SetFalloff(static_cast<float>(ev.an[2]), static_cast<float>(ev.an[3]));
            psnd->SetVolume(ev.ag[2]);
            psnd->SetPitch(ev.ag[0]);
            continue;
        }
        if (ev.kind != 13 && ev.kind != 14)
        {
            // (a guard's other events: its effects, pcguard.cpp)
            if (ev.kind != 0 && (fAll || (ev.t > t0 && ev.t <= t1)) && FGuardDef(def) && FMovesetPlayer(s_pup.ploPlayer)) PcGuardPuppetEvent(ev);
            continue;
        }
        if (!fAll && !(ev.t > t0 && ev.t <= t1)) continue;
        bool fHidden = false;
        for (const int* p = def.an0Hide; *p != -1; ++p) fHidden = fHidden || ev.an[1] == *p;
        if (fHidden) continue;
        // Carmelita: preserve the flashlight and both ground-light layers
        // even if an animation sends a "hide GLOB" (kind 14) event.
        if (FLegacyCarm(s_pup.idef) && FLegacyLightGroup(ev.an[1]))
            continue;
        for (ALO* palo : s_pup.apaloDraw)
            if (ev.an[0] == -1 ? palo == s_pup.proot : palo->oid == ev.an[0]) ShowAloGlobs(palo, ev.an[1], ev.kind == 13);
    }
}

void StopPuppetAnim()
{
    // (a guard's end events: its effects turned off, as the AI's animation's retract fires them)
    if (s_pup.pasegCur && s_pup.idef >= 0 && FGuardDef(Adef()[s_pup.idef]))
        FirePuppetGlobEvents(PasegdOf(s_pup.pasegCur)->aaev[2], 0.0f, 0.0f, true);
    if (ASEGA* p = s_pup.pasega)
    {
        p->ieaEnd = int(PasegdOf(p->paseg)->aaev[2].size());   // (no end events: they are the kept world's)
        g_fAsegaEventsMuted = true;   // (nor its retract script)
        RetractAsega(p);
        g_fAsegaEventsMuted = false;
    }
    s_pup.pasega = nullptr;
    s_pup.pasegCur = nullptr;
}

void PlayPuppetAnim(ASEG* paseg, bool fLoop, bool fRestart = false, float tStart = 0.0f)
{
    if (!paseg || (paseg == s_pup.pasegCur && !fRestart)) return;
    // Native timed seek, only for Carmelita's looping locomotion/aim clips.
    // Keep jumps, gestures, hurt, defeat and upper-body shots on the original path.
    const bool fSoft = FLegacyCarm(s_pup.idef) && fLoop && s_pup.pasega &&
                       s_pup.pasegCur != paseg && s_pup.pupm != PUPM_None &&
                       s_pup.pupm != PUPM_Dead && !s_pup.pasegaUpper;
    constexpr float c_dtCarmSeek = 0.12f;
    StopPuppetAnim();
    SW* pswSaved = g_psw;
    g_psw = s_pup.pswKept;   // (the channels' objects are found in the kept world)
    ASEGA* pasega = nullptr;
    // its events not fired by the apply (R36): its start events ran in the kept world, e.g. Carmelita's landing 13177's
    // explosion (her dive's hit burst) went off at the player and re-initialised the running world's emitters; the
    // ones the puppet wants are fired below (FirePuppetGlobEvents)
    g_fAsegaEventsMuted = true;
    // Bit 0 enables XFM_Seek rather than XFM_Snap; preserve loop/one-shot flags.
    ApplyAseg(paseg, s_pup.proot, tStart, 1.0f, (fLoop ? 8 : 0x20) | (fSoft ? 1 : 0), &pasega);
    if (fSoft && pasega) SetAsegaSeekTime(pasega, g_clock.t + c_dtCarmSeek);
    g_fAsegaEventsMuted = false;
    g_psw = pswSaved;
    // driven here, not by the world's ASEGA pass (its events are its world's)
    if (auto it = std::find(g_apasega.begin(), g_apasega.end(), pasega); it != g_apasega.end()) g_apasega.erase(it);
    s_pup.pasega = pasega;
    s_pup.pasegCur = paseg;
    s_pup.fLoop = fLoop;
    FirePuppetGlobEvents(PasegdOf(paseg)->aaev[0], 0.0f, 0.0f, true);
    if (pasega) pasega->t = tStart;
    if (FPrint())
    {
        glm::vec4 v(0.0f), v2(0.0f);
        if (const ASEGCHN* pchn = PchnFindAseg(paseg, s_pup.proot, 1, true); pchn && pchn->ptrkp)
        {
            pchn->ptrkp->Eval(nullptr, &v, PasegdOf(paseg)->tMax * 0.25f, 1.0f);
            pchn->ptrkp->Eval(nullptr, &v2, PasegdOf(paseg)->tMax * 0.75f, 1.0f);
        }
        std::printf("pc character: animation %d (%.2f s) root vel %.0f %.0f %.0f / %.0f %.0f %.0f\n", paseg->oid, PasegdOf(paseg)->tMax, v.x, v.y, v.z, v2.x, v2.y, v2.z);
    }
}

// The animation's time moved by dt at rate svt (looped or held at its end).
void AdvancePuppetAnim(float dt, float svt)
{
    ASEGA* p = s_pup.pasega;
    if (!p) return;
    ASEGD* pd = PasegdOf(p->paseg);
    const float tMax = pd->tMax;
    const float t0 = p->t;
    float t = t0 + dt * svt;
    if (tMax > 0.0f)
    {
        if (s_pup.fLoop && t > tMax)
        {
            FirePuppetGlobEvents(pd->aaev[1], t0, tMax, false);
            t = std::fmod(t, tMax);
            FirePuppetGlobEvents(pd->aaev[1], -1.0f, t, false);
        }
        else
        {
            t = std::min(t, tMax);
            FirePuppetGlobEvents(pd->aaev[1], t0, t, false);
        }
    }
    p->t = t;
    for (ASEGAL& l : p->alink)   // (its scalar links: the kept world's objects' parameters, as UpdateAsega)
        if (l.ptrkg && l.pg) l.ptrkg->Eval(l.pg, nullptr, p->t, p->svt);
}

// Her shot on her upper body: the clip applied as the whole body's, then its controllers on the records
// outside c_ixfCarmUpper's branch taken off (their records stay the locomotion's) and the others raised one priority
// above it (a new cycle started meanwhile does not take them back); its own time, retracted at its end.
bool FCarmUpperRecord(const XF* pxf)
{
    ALO* proot = s_pup.proot;
    if (!proot || proot->axf.size() <= c_ixfCarmUpper) return false;
    const XF* pxfTop = proot->axf[c_ixfCarmUpper].get();
    for (int i = 0; pxf && i < 64; ++i, pxf = pxf->pxfRef)
        if (pxf == pxfTop) return true;
    return false;
}

void StopPuppetUpper()
{
    if (ASEGA* p = s_pup.pasegaUpper)
    {
        p->ieaEnd = int(PasegdOf(p->paseg)->aaev[2].size());
        g_fAsegaEventsMuted = true;
        RetractAsega(p);
        g_fAsegaEventsMuted = false;
    }
    s_pup.pasegaUpper = nullptr;
    s_pup.pasegUpper = nullptr;
}

void PlayPuppetUpper(ASEG* paseg)
{
    StopPuppetUpper();
    if (!paseg || !s_pup.proot || s_pup.proot->axf.size() <= c_ixfCarmUpper) return;
    SW* pswSaved = g_psw;
    g_psw = s_pup.pswKept;
    ASEGA* pasega = nullptr;
    g_fAsegaEventsMuted = true;
    ApplyAseg(paseg, s_pup.proot, 0.0f, 1.0f, 0x20, &pasega);
    g_fAsegaEventsMuted = false;
    g_psw = pswSaved;
    if (!pasega) return;
    if (auto it = std::find(g_apasega.begin(), g_apasega.end(), pasega); it != g_apasega.end()) g_apasega.erase(it);
    int cKept = 0, cOff = 0;
    for (CTRLASEG* pc = pasega->pctrlFirst; pc; pc = pc->pnextAsega)
    {
        RemoveXfCtrl(pc->palo, pc->pxf, pc);
        if (pc->palo == s_pup.proot && FCarmUpperRecord(pc->pxf))
        {
            pc->prio += 1;
            AddXfCtrl(pc->palo, pc->pxf, pc);
            ++cKept;
        }
        else ++cOff;
    }
    s_pup.pasegaUpper = pasega;
    s_pup.pasegUpper = paseg;
    FirePuppetGlobEvents(PasegdOf(paseg)->aaev[0], 0.0f, 0.0f, true);
    if (FPrint()) std::printf("pc character: upper-body animation %d (%d channels on, %d off)\n", paseg->oid, cKept, cOff);
}

void AdvancePuppetUpper(float dt)
{
    ASEGA* p = s_pup.pasegaUpper;
    if (!p) return;
    ASEGD* pd = PasegdOf(p->paseg);
    const float t0 = p->t, t = std::min(t0 + dt, pd->tMax);
    FirePuppetGlobEvents(pd->aaev[1], t0, t, false);
    p->t = t;
    for (ASEGAL& l : p->alink)
        if (l.ptrkg && l.pg) l.ptrkg->Eval(l.pg, nullptr, p->t, p->svt);
}

// Keep the locomotion, gestures and shot clocks running under a brief upper-body flinch.
// Same controller attachment pattern as the existing upper-body shot. No script,
// scalar or mesh events from the hurt clip: it must never change gameplay or the lamp.
void StopPuppetHurt()
{
    if (ASEGA* p = s_pup.pasegaHurt)
    {
        p->ieaEnd = int(PasegdOf(p->paseg)->aaev[2].size());
        const bool muted = g_fAsegaEventsMuted;
        g_fAsegaEventsMuted = true;
        RetractAsega(p);
        g_fAsegaEventsMuted = muted;
    }
    s_pup.pasegaHurt = nullptr;
}
void PlayPuppetHurt(ASEG* clip)
{
    StopPuppetHurt();
    if (!clip || !s_pup.proot || !s_pup.pswKept || s_pup.proot->axf.size() <= c_ixfCarmUpper) return;
    const float end = PasegdOf(clip)->tMax;
    if (!std::isfinite(end) || end <= 0.f) return;
    SW* saved = g_psw;
    const bool muted = g_fAsegaEventsMuted;
    g_psw = s_pup.pswKept;
    g_fAsegaEventsMuted = true;
    ASEGA* p = nullptr;
    ApplyAseg(clip, s_pup.proot, 0.f, 1.f, 0x20, &p);
    g_fAsegaEventsMuted = muted;
    g_psw = saved;
    if (!p) return;
    if (auto it = std::find(g_apasega.begin(), g_apasega.end(), p); it != g_apasega.end()) g_apasega.erase(it);
    int kept = 0;
    for (CTRLASEG* pc = p->pctrlFirst; pc; pc = pc->pnextAsega)
    {
        RemoveXfCtrl(pc->palo, pc->pxf, pc);
        if (pc->palo == s_pup.proot && FCarmUpperRecord(pc->pxf))
        {
            pc->prio += 2; // above the ordinary locomotion and the shot (+1)
            AddXfCtrl(pc->palo, pc->pxf, pc);
            ++kept;
        }
    }
    s_pup.pasegaHurt = p;
    if (FPrint()) std::printf("pc character: hurt %d (%.3f s, %d upper-body channels)\n", clip->oid, end, kept);
    if (!kept) StopPuppetHurt();
}
void AdvancePuppetHurt(float dt)
{
    if (ASEGA* p = s_pup.pasegaHurt)
    {
        const float end = PasegdOf(p->paseg)->tMax;
        // Original clip duration, independent of every other animation clock.
        p->t = std::min(end, p->t + std::max(0.f, dt));
    }
}

ASEG* PasegOf(int oid)
{
    LO* plo = PloFindNear(s_pup.pswKept, s_pup.proot, oid);
    if (FLegacyCarm(s_pup.idef) && plo && !FLoInParentChain(plo, s_pup.proot))
    {
        const PCCHARDEF& d = Adef()[s_pup.idef];
        if (oid != d.oidIdle && oid != d.oidWalk && oid != d.oidRun && oid != d.oidJump &&
            oid != d.oidHigh && oid != d.oidFall && oid != d.oidAttack && oid != s_legacyHurt && oid != s_legacyDeath) return nullptr;
    }
    if (plo && FCidDerivedFrom(plo->Cid(), S3CID(0x6D))) return static_cast<ASEG*>(plo);
    if (plo && plo->Cid() == S3CID(0x6F))   // an SM: its first transition's animation
    {
        SM* psm = static_cast<SM*>(plo);
        for (const SM::SMT& t : psm->asmt)
            if (t.paseg) return t.paseg;
    }
    return nullptr;
}

void DumpPuppet()
{
    ALO* p = s_pup.proot;
    std::printf("pc character: model %d cid 0x%X: %zu records, %zu tree objects, %zu drawn\n", p->oid, p->Cid(), p->axf.size(),
                s_pup.apaloTree.size(), s_pup.apaloDraw.size());
    for (size_t i = 0; i < p->axf.size(); ++i)
    {
        int iRef = -1;
        for (size_t j = 0; j < p->axf.size(); ++j)
            if (p->axf[i]->pxfRef == p->axf[j].get()) iRef = int(j);
        std::printf("  record %zu parent %d kind %d tag %d\n", i, iRef, p->axf[i]->kind, p->axf[i]->tag);
    }
    for (ALO* pa : s_pup.apaloTree)
    {
        std::printf("  alo %d cid 0x%X parent %d globs %zu%s\n", pa->oid, pa->Cid(), pa->paloParent ? pa->paloParent->oid : -1,
                    pa->pglobset ? pa->pglobset->aglob.size() : 0, FHiddenPart(pa) ? " (hidden)" : "");
        if (pa->pglobset)
            for (const GLOB& g : pa->pglobset->aglob)
                std::printf("    glob n0 %d shown %d bones %zu vtx %zu owner %d center %.0f %.0f %.0f r %.0f\n", g.n0, FAloGlobShown(pa, g.n0, !(g.grfGroup & 0x800)),
                            g.abone.size(), g.avtx.size(), g.oidOwner, g.posCenter.x, g.posCenter.y, g.posCenter.z, g.sRadius);
    }
    for (const auto& plo : s_pup.pswKept->aploAll)
        if (FCidDerivedFrom(plo->Cid(), S3CID(0x6D)) && FLoInParentChain(plo.get(), p))
        {
            const ASEGD& d = static_cast<ASEG*>(plo.get())->asegd;
            std::printf("  aseg %d t %.2f channels %zu\n", plo->oid, d.tMax, d.achn.size());
            if (ASEG* pa = static_cast<ASEG*>(plo.get()); pa->pframe)
                for (int sym : {2, 3, 4})
                    if (CRef* pref = pa->pframe->PrefFindBinding(SYMID(sym), 1); pref && pref->m_tagk == TAGK_Proc && pref->m_pproc)
                    {
                        std::string str;
                        CRef body;
                        body.SetPair(pref->m_pproc->m_ppairCodeExpr);
                        PrintRef(body, &str);
                        std::printf("    script %d: %s\n", sym, str.substr(0, 3000).c_str());
                    }
            for (int i = 0; i < 3; ++i)
                for (const ASEGEV& ev : d.aaev[size_t(i)])
                    std::printf("    ev%d t %.2f kind %d an %d %d %d %d ag %.1f %.1f %.1f\n", i, ev.t, ev.kind, ev.an[0], ev.an[1], ev.an[2],
                                ev.an[3], ev.ag[0], ev.ag[1], ev.ag[2]);
        }
    for (const auto& plo : s_pup.pswKept->aploAll)
        if (!FCidDerivedFrom(plo->Cid(), S3CID(0x6D)) && !FCidDerivedFrom(plo->Cid(), S3CID(0x30)) && FLoInParentChain(plo.get(), p))
            std::printf("  lo %d cid 0x%X parent %d\n", plo->oid, plo->Cid(), plo->paloParent ? plo->paloParent->oid : -1);
}

// ------------------------------------------------------------ the guest's collision size and camera
// With a puppet's moveset on Sly, Sly's object is the body:
// its collision shapes (the step meshes its states morph the custom entry toward: its entries that are off, no contact
// id, not the hit spheres) are scaled to the guest's body (its own step entry, the AI data's +0x264 tag, in its kept
// world), about their bottom so the feet stay on the floor; the follow camera's distance and its focus height (the
// actor's +0x1048, Sly's 125) scale with it. Everything is put back as it was when the puppet ends, the moveset goes
// off, the player changes or Debug keys go off (a world change frees the objects: nothing to put back).
struct FITSOE
{
    int isoe = -1;
    GEOM geomLocal, geomWorld;
    float sRadius = 0.0f;
};
struct FITSTATE
{
    ALO* palo = nullptr;          // the Sly it is on (null: not applied)
    uint32_t serial = 0;
    float sHeightOrig = 125.0f;
    std::vector<FITSOE> asoe;     // the scaled entries' own geometry
    PCCHARFIT fit;                // the current puppet's (computed at its start)
} s_fit;

// a model's body box (its object frame): its step entry (the tag in +0x264), else its largest entry without a
// contact id; false: none
bool FBodyBox(const ALO* palo, int tag, glm::vec3* pmn, glm::vec3* pmx)
{
    const SOE* pbest = nullptr;
    float gBest = -1.0f;
    for (const SOE& e : palo->asoe)
    {
        if (e.geomLocal.apos.size() < 4) continue;
        glm::vec3 mn(3e38f), mx(-3e38f);
        for (const glm::vec3& v : e.geomLocal.apos) mn = glm::min(mn, v), mx = glm::max(mx, v);
        const glm::vec3 d = mx - mn;
        const float g = e.tag == tag ? 1e30f : e.id == 0 && !e.f48 ? d.x * d.y * d.z : -1.0f;
        if (g > gBest) { gBest = g; pbest = &e; *pmn = mn; *pmx = mx; }
    }
    return pbest != nullptr && gBest > 0.0f;
}

constexpr float c_kCollXYMin = 0.8f, c_kCollXYMax = 1.5f;
constexpr float c_kCollZMin = 0.6f, c_kCollZMax = 1.5f;
constexpr float c_uCamDistMin = 0.85f, c_uCamDistMax = 2.2f;

bool FFitSoe(const ALO* palo, int isoe)
{
    const STEP* pstep = PstepFromLo(const_cast<ALO*>(palo));
    const SOE& e = palo->asoe[size_t(isoe)];
    return pstep && isoe != pstep->isoeCustom && e.f50 && !e.f48 && e.id == 0 && !e.geomLocal.apos.empty();
}

// The fit of the puppet's guest: its body box against Sly's standing shape (Sly's 199: 130 x 113 x 145); a row's
// override wins. Sly's sizes are his entry's own when a Sly is at hand (the shape is the same in every world).
void ComputeFit(const PCCHARDEF& def, ALO* proot, ALO* psly)
{
    PCCHARFIT f;
    glm::vec3 mn(0.0f), mx(0.0f);
    const int tag = int(proot->U32Field(0, 0x264, 0xFFFFFFFFu));
    if (FBodyBox(proot, tag, &mn, &mx))
    {
        f.sBodyW = 0.5f * ((mx.x - mn.x) + (mx.y - mn.y));
        f.sBodyH = mx.z - mn.z;
    }
    float sSlyW = 0.5f * (129.8f + 113.2f), sSlyH = 145.0f;
    if (psly)
        if (const STEP* pstep = PstepFromLo(psly); pstep && pstep->isoeSource >= 0 && size_t(pstep->isoeSource) < psly->asoe.size())
        {
            // (his own entry as loaded: the saved copy when the fit is on him)
            const GEOM* pg = &psly->asoe[size_t(pstep->isoeSource)].geomLocal;
            for (const FITSOE& w : s_fit.asoe)
                if (s_fit.palo == psly && w.isoe == pstep->isoeSource) pg = &w.geomLocal;
            glm::vec3 a(3e38f), b(-3e38f);
            for (const glm::vec3& v : pg->apos) a = glm::min(a, v), b = glm::max(b, v);
            if (b.z > a.z) { sSlyW = 0.5f * ((b.x - a.x) + (b.y - a.y)); sSlyH = b.z - a.z; }
        }
    // the collision: the body's own size, within what the levels' doorways, vents and arches take (they are made for
    // Sly, and the tallest guards walk under the same porches: across and up at most 1.5 x his, about 180 x 220 (a
    // 2 x hull, 290 tall, did not fit under world 27's porch roofs: pushed out into the roof)); the camera: the distance with the body's
    // real size (its height, or its width a bit less: a wide body needs less room than a tall one), never much closer
    // than Sly's; the focus at the same share of its height as Sly's 125 of his 145
    float kxy = 1.0f, kz = 1.0f;
    if (f.sBodyH > 20.0f && f.sBodyW > 20.0f)
    {
        kxy = f.sBodyW / sSlyW;
        kz = f.sBodyH / sSlyH;
    }
    f.kCollXY = std::clamp(kxy, c_kCollXYMin, c_kCollXYMax);
    f.kCollZ = std::clamp(kz, c_kCollZMin, c_kCollZMax);
    f.uCamDist = std::clamp(std::max(kz, 0.85f * kxy), c_uCamDistMin, c_uCamDistMax);
    f.sCamHeight = std::clamp(125.0f * kz, 80.0f, 300.0f);
    if (def.kCollXY > 0.0f) f.kCollXY = def.kCollXY;
    if (def.kCollZ > 0.0f) f.kCollZ = def.kCollZ;
    if (def.uCamDist > 0.0f) f.uCamDist = def.uCamDist;
    if (def.sCamHeight > 0.0f) f.sCamHeight = def.sCamHeight;
    // (debug: SLY2N_PCCAMFIT=distance,height: the camera's values for any guest, to try them)
    if (const char* sz = std::getenv("SLY2N_PCCAMFIT")) std::sscanf(sz, "%f,%f", &f.uCamDist, &f.sCamHeight);
    s_fit.fit = f;
    if (std::getenv("SLY2N_PCFITPRINT"))
        for (const SOE& e : proot->asoe)
        {
            glm::vec3 a(3e38f), b(-3e38f);
            for (const glm::vec3& v : e.geomLocal.apos) a = glm::min(a, v), b = glm::max(b, v);
            std::printf("  entry tag %d id 0x%X f %d%d%d pin %d n %zu r %.0f xf %d box %.0f %.0f %.0f .. %.0f %.0f %.0f\n", e.tag, e.id, int(e.f48), int(e.f49),
                        int(e.f50), int(e.pinned), e.geomLocal.apos.size(), e.sRadius, e.pxf == PxfObj(proot) ? 1 : e.pxf == PxfPos(proot) ? 2 : 0, a.x, a.y, a.z, b.x, b.y, b.z);
        }
    if (FPrint() || std::getenv("SLY2N_PCFITPRINT"))
        std::printf("pc character: %s fit: body %.0f x %.0f (entry tag %d, Sly %.0f x %.0f) -> collision x %.2f / z %.2f, camera "
                    "distance x %.2f, focus %.0f\n",
                    def.pchzName, f.sBodyW, f.sBodyH, tag, sSlyW, sSlyH, f.kCollXY, f.kCollZ, f.uCamDist, f.sCamHeight);
}

// (debug: SLY2N_PCCHARPRINT: a hash of every entry's local geometry but the custom one's, the radius and the camera height:
// the same before the fit and after it is put back)
uint32_t HashFitState(const ALO* palo)
{
    uint32_t h = 2166136261u;
    auto mix = [&](const void* pv, size_t cb) {
        for (size_t i = 0; i < cb; ++i) h = (h ^ static_cast<const uint8_t*>(pv)[i]) * 16777619u;
    };
    const STEP* pstep = PstepFromLo(const_cast<ALO*>(palo));
    for (size_t i = 0; i < palo->asoe.size(); ++i)
    {
        if (pstep && int(i) == pstep->isoeCustom) continue;
        const SOE& e = palo->asoe[i];
        mix(e.geomLocal.apos.data(), e.geomLocal.apos.size() * sizeof(glm::vec3));
        for (const SURF& sf : e.geomLocal.asurf) { mix(&sf.normal, sizeof(sf.normal)); mix(&sf.gDot, sizeof(sf.gDot)); }
        mix(&e.sRadius, sizeof(e.sRadius));
    }
    if (const ACTOR* pa = PactorFromLo(const_cast<ALO*>(palo))) mix(&pa->sHeight, sizeof(pa->sHeight));
    return h;
}

void RestoreFit()
{
    g_fPcCmHoldPan = false;
    if (g_ploPcCmDist == s_fit.palo) { g_ploPcCmDist = nullptr; g_uPcCmDist = 1.0f; }
    if (!s_fit.palo) return;
    ALO* palo = s_fit.palo;
    s_fit.palo = nullptr;
    // (a world change freed it: nothing to put back)
    if (!g_psw || g_psw->serial != s_fit.serial) { s_fit.asoe.clear(); return; }
    for (const FITSOE& w : s_fit.asoe)
        if (size_t(w.isoe) < palo->asoe.size())
        {
            SOE& e = palo->asoe[size_t(w.isoe)];
            e.geomLocal = w.geomLocal;
            e.geomWorld = w.geomWorld;
            e.sRadius = w.sRadius;
            e.nStampWorld = -1;
        }
    s_fit.asoe.clear();
    if (ACTOR* pa = PactorFromLo(palo)) pa->sHeight = s_fit.sHeightOrig;
    if (STEP* pstep = PstepFromLo(palo))
    {
        const int isoe = pstep->isoeOther >= 0 ? pstep->isoeOther : pstep->isoeSource;
        if (isoe >= 0) SetStepMesh(palo, isoe, true);   // (the custom entry on his own shape at once)
    }
    MarkAloDirty(palo);
    if (FPrint()) std::printf("pc character: fit off (player %d's own shape and camera, hash %08X)\n", palo->oid, HashFitState(palo));
}

void ApplyFit(SW* psw, ALO* palo)
{
    RestoreFit();
    STEP* pstep = PstepFromLo(palo);
    ACTOR* pa = PactorFromLo(palo);
    if (!pstep || !pa || pstep->isoeCustom < 0) return;
    // (her size against this player's own standing shape: Sly's, Murray's or Bentley's)
    if (s_pup.idef >= 0 && s_pup.proot) ComputeFit(Adef()[s_pup.idef], s_pup.proot, palo);
    const PCCHARFIT& f = s_fit.fit;
    if (FPrint()) std::printf("pc character: fit: player %d's own state hash %08X\n", palo->oid, HashFitState(palo));
    s_fit.palo = palo;
    s_fit.serial = psw->serial;
    s_fit.sHeightOrig = pa->sHeight;
    // (about the standing shape's bottom, the floor contact's height: +0x210)
    const float zBottom = pstep->sFloorTarget;
    glm::mat4 m(1.0f);
    m[0][0] = m[1][1] = f.kCollXY;
    m[2][2] = f.kCollZ;
    m[3][2] = zBottom * (1.0f - f.kCollZ);
    const bool fScale = f.kCollXY != 1.0f || f.kCollZ != 1.0f;
    for (int i = 0; fScale && i < int(palo->asoe.size()); ++i)
    {
        if (!FFitSoe(palo, i)) continue;
        SOE& e = palo->asoe[size_t(i)];
        FITSOE w;
        w.isoe = i;
        w.geomLocal = e.geomLocal;
        w.geomWorld = e.geomWorld;
        w.sRadius = e.sRadius;
        TransformGeom(m, w.geomLocal, &e.geomLocal);   // (points and planes)
        float g2 = 0.0f;
        for (const glm::vec3& v : e.geomLocal.apos) g2 = std::max(g2, glm::dot(v, v));
        e.sRadius = std::sqrt(g2);
        e.nStampWorld = -1;
        s_fit.asoe.push_back(std::move(w));
    }
    if (fScale)
    {
        const int isoe = pstep->isoeOther >= 0 ? pstep->isoeOther : pstep->isoeSource;
        if (isoe >= 0) SetStepMesh(palo, isoe, true);
        MarkAloDirty(palo);
    }
    pa->sHeight = f.sCamHeight;
    g_ploPcCmDist = palo;
    g_uPcCmDist = f.uCamDist;
    if (FPrint()) std::printf("pc character: fit on player %d: %zu shapes scaled\n", palo->oid, s_fit.asoe.size());
}

// each step of the puppet: the fit on the player whose moves are the guest's, off otherwise
void UpdateFit(SW* psw, LO* ploPlayer, bool fMoveset)
{
    // (test aid: SLY2N_PCFIT=0: no fit, Sly's own shape and camera, as before)
    static const bool s_fOff = std::getenv("SLY2N_PCFIT") && std::atoi(std::getenv("SLY2N_PCFIT")) == 0;
    ALO* pwant = fMoveset && ploPlayer && !s_fOff ? static_cast<ALO*>(ploPlayer) : nullptr;
    if (s_fit.palo && (s_fit.palo != pwant || s_fit.serial != psw->serial)) RestoreFit();
    if (pwant && !s_fit.palo) ApplyFit(psw, pwant);
}

void EndPuppet()
{
    if (FLegacyCarm(s_pup.idef)) StopPcCarmVoice();
    RestoreCarmHealth();
    RestoreFit();
    StopPuppetHurt();
    StopPuppetUpper();
    StopPuppetAnim();
    ResetCarmCtx();
    if (s_pup.paloLabAccessory)
        s_pup.paloLabAccessory->aglobShown = std::move(s_pup.aLabAccessoryVisibility);
    s_pup = PUPPET{};
}

// Resolve basic animations from the native model's own kind options, not guessed Sly 2 OIDs.
// A missing optional air clip falls back to idle; missing core clips abort the activation.
bool FResolveLegacyCarm(PCCHARDEF& def, SW* pswKept, ALO* proot)
{
    auto valid = [&](int oid) {
        LO* plo = PloFindNear(pswKept, proot, oid);
        if (!plo) return false;
        if (FCidDerivedFrom(plo->Cid(), S3CID(0x6D))) return true;
        if (plo->Cid() == S3CID(0x6F))
            for (const SM::SMT& t : static_cast<SM*>(plo)->asmt) if (t.paseg) return true;
        return false;
    };
    auto clip = [&](int state, int other, bool directional = false) {
        for (const OPT& o : proot->aopt)
        {
            const auto& v = o.aval;
            const int kind = Eopid2GuardFromEopid3(o.eopid);
            if (kind != (directional ? 244 : 243) || v.size() < (directional ? 5u : 2u)) continue;
            auto has = [&](int n) {
                if (v[0].alist.empty()) return v[0].n == n;
                for (const OPTVAL& w : v[0].alist) if (w.n == n) return true;
                return false;
            };
            const size_t count = v[0].alist.empty() ? 1u : v[0].alist.size();
            if (count != (other < 0 ? 1u : 2u) || !has(state) || (other >= 0 && !has(other))) continue;
            const int oid = v[directional ? 2 : 1].n;
            if (valid(oid)) return oid;
        }
        return -1;
    };
    auto choose = [](int a, int b) { return a >= 0 ? a : b; };
    def.oidIdle = choose(clip(1, 66), choose(clip(2, 66), choose(clip(2, -1), clip(1, -1))));
    def.oidWalk = choose(clip(14, 66), choose(clip(14, -1), choose(clip(13, 66), choose(clip(13, 66, true), clip(13, -1, true)))));
    def.oidRun = choose(clip(15, 66), choose(clip(14, 16), choose(clip(13, 66, true), clip(13, -1, true))));
    if (def.oidRun < 0) def.oidRun = def.oidWalk;
    def.oidJump = choose(clip(21, 66), def.oidIdle);
    def.oidHigh = choose(clip(24, 66), def.oidJump);
    def.oidFall = choose(clip(22, 66), def.oidIdle);
    s_legacyHurt = choose(clip(7, 66), clip(7, -1));
    s_legacyDeath = choose(clip(30, 66), s_legacyHurt);
    def.oidLand = -1; // legacy: do not use the hurt clip as a landing pose
    def.oidAttack = -1; def.oidProj = -1;
    def.tShot = 0.25f; def.aposMuzzle[0] = 80.f; def.aposMuzzle[1] = 15.f; def.aposMuzzle[2] = 105.f;
    for (const auto& [ib, plo] : proot->apart)
        if (plo && (ib & 0xFFFFu) == 0x17D4 && valid(plo->oid)) def.oidAttack = plo->oid;
    if (def.oidAttack < 0)
    {
        const int oid = int(proot->U32Field3(0, 0x17D4, 0xFFFFFFFFu));
        if (valid(oid)) def.oidAttack = oid;
    }
    // Native normal-shot proxy, the same field used by JOBCARM3::Fire.
    LO* proxy = nullptr;
    for (const auto& [ib, plo] : proot->apart)
        if (plo && (ib & 0xFFFFu) == 0x17EC) { proxy = plo; break; }
    if (!proxy) proxy = PloFindNear(pswKept, proot, int(proot->U32Field3(0, 0x17EC, 0xFFFFFFFFu)));
    if (proxy)
    {
        const auto it = pswKept->mpproxy.find(proxy);
        if (it != pswKept->mpproxy.end() && it->second.iwe >= 0 && it->second.iwe < int(pswKept->awe.size()))
        {
            const WE& we = pswKept->awe[size_t(it->second.iwe)];
            for (int i = 0; i < we.cloLoaded && i < int(we.aplo.size()); ++i)
                if (we.aplo[size_t(i)] && FCidDerivedFrom(we.aplo[size_t(i)]->Cid(), S3CID(0x4F)))
                { def.oidProj = we.aplo[size_t(i)]->oid; break; }
        }
    }
    std::printf("legacy carm: native attack=%d projectile=%d\n", def.oidAttack, def.oidProj);
    std::printf("legacy carm: native clips idle=%d walk=%d run=%d jump=%d high=%d fall=%d\n",
                def.oidIdle, def.oidWalk, def.oidRun, def.oidJump, def.oidHigh, def.oidFall);
    return def.oidIdle >= 0 && def.oidWalk >= 0 && def.oidRun >= 0;
}

// WE::StrName returns the raw world-record name (including the original
// tool prefix). The extracted folder name drops FK$X; compare the canonical
// name, not a substring that could also match another prince variant.
constexpr bool FTsaoLabGroup(std::string_view name)
{
    if (name.starts_with("FK$X")) name.remove_prefix(4);
    return name == "npc_prince";
}
static_assert(FTsaoLabGroup("FK$Xnpc_prince"));
static_assert(FTsaoLabGroup("npc_prince"));
static_assert(!FTsaoLabGroup("FK$Xnpc_prince_other"));
static_assert(!FTsaoLabGroup("FK$Xother_npc_prince"));

ALO* PaloFindTsaoLab(SW* kept)
{
    if(!kept){s_lab.status="Tsao: source world unavailable";return nullptr;}
    ALO* best=nullptr;
    size_t bestCount=0, groups=0, rows=0, candidates=0;
    bool ambiguous=false;
    for(const WE& we:kept->awe){
        const std::string name=we.StrName();
        if(!FTsaoLabGroup(name))continue;
        ++groups;
        std::printf("tsao lab: source group %s instances %d objects %d\n",name.c_str(),we.cinst,we.cloLoaded);
        // First row only: never choose a spawned scenario instance.
        const size_t count=we.cloLoaded>0?std::min(size_t(we.cloLoaded),we.aplo.size()):0;
        rows+=count;
        for(size_t i=0;i<count;++i){
            LO* candidate=we.aplo[i];
            if(!candidate||candidate->iclone!=0||candidate->ploCloneOf||!FCidDerivedFrom(candidate->Cid(),sly3::CID_GUARD))continue;
            ALO* root=dynamic_cast<ALO*>(candidate);
            if(!root)continue;
            ++candidates;
            size_t clips=0, meshes=0;
            for(const auto& item:kept->aploAll){
                LO* q=item.get();
                if(q->ploCloneOf||!FLoInParentChain(q,root))continue;
                if(FCidDerivedFrom(q->Cid(),sly3::CID_ASEG)){
                    auto* d=PasegdOf(static_cast<ASEG*>(q));
                    if(d && std::isfinite(d->tMax) && d->tMax>=0.f)++clips;
                }
                if(auto* a=dynamic_cast<ALO*>(q);a&&a->pglobset&&!a->pglobset->aglob.empty())++meshes;
            }
            std::printf("tsao lab: candidate %d cid %x clips %zu meshes %zu\n",root->oid,root->Cid(),clips,meshes);
            if(!clips||!meshes)continue;
            if(clips>bestCount){best=root;bestCount=clips;ambiguous=false;}
            else if(clips==bestCount && best!=root)ambiguous=true;
        }
    }
    if(ambiguous){s_lab.status="Tsao: multiple native candidates (see log)";return nullptr;}
    if(!best){
        if(!groups)s_lab.status="Tsao: npc_prince group missing";
        else if(!rows)s_lab.status="Tsao: npc_prince group empty";
        else if(!candidates)s_lab.status="Tsao: group found, native actor missing";
        else s_lab.status="Tsao: actor found, model or ASEGs missing";
        std::printf("tsao lab: %s (groups %zu, first-row objects %zu, actor candidates %zu)\n",
                    s_lab.status.c_str(),groups,rows,candidates);
        return nullptr;
    }
    std::printf("tsao lab: selected source %d (%zu owned clips)\n",best->oid,bestCount);
    return best;
}

// Scoped native attachment inspection: no asset extraction, import of mission
// scripts, or gameplay controller. All IDs here lie in the same regional
// numbering interval; use the actual actor ID to resolve the offset and
// require both authored visual groups on the same unique owned attachment.
void SelectTsaoLabAccessory(ALO* root)
{
    const int offset=root->oid-68943;
    const int expected=74669+offset;
    const int groupA=74696+offset, groupB=74679+offset;
    ALO* part=nullptr;
    for (ALO* a:s_pup.apaloTree)
    {
        if (a==root || a->oid!=expected || a->ploCloneOf || !a->pglobset) continue;
        const auto& globs=a->pglobset->aglob;
        auto found=[&](int n) {
            return std::any_of(globs.begin(),globs.end(),[&](const GLOB& g) {
                return g.n0==n && g.meshk==MESHK_Strips && !g.fNoMesh;
            });
        };
        if (!found(groupA) || !found(groupB)) continue;
        if (part) {
            std::printf("tsao lab: ambiguous accessory; body only\n");
            return;
        }
        part=a;
    }
    if (!part) {
        std::printf("tsao lab: attachment %d/groups %d %d unavailable; body only\n",expected,groupA,groupB);
        return;
    }
    s_pup.paloLabAccessory=part;
    s_pup.aLabGroups[0]=groupA;
    s_pup.aLabGroups[1]=groupB;
    s_pup.aLabAccessoryVisibility=part->aglobShown;
    s_pup.apaloDraw.push_back(part);
    std::printf("tsao lab: attachment %d owner %d regional offset %d groups %d/%d\n",
        part->oid,part->paloParent?part->paloParent->oid:-1,offset,groupA,groupB);
}

constexpr bool FShowTsaoLabGroup(int mode,int index)
{
    return mode==0 || mode==index+1;
}
static_assert(FShowTsaoLabGroup(0,0)&&FShowTsaoLabGroup(0,1));
static_assert(FShowTsaoLabGroup(1,0)&&!FShowTsaoLabGroup(1,1));
static_assert(!FShowTsaoLabGroup(2,0)&&FShowTsaoLabGroup(2,1));
static_assert(!FShowTsaoLabGroup(3,0)&&!FShowTsaoLabGroup(3,1));

void ApplyTsaoLabAccessoryVisibility()
{
    ALO* part=s_pup.paloLabAccessory;
    if (!part || !part->pglobset) return;
    // Keep borders paired with their mesh group, never force the unrelated
    // effect groups on. Reapply after clip events for a stable inspection.
    for (const GLOB& g:part->pglobset->aglob)
    {
        const bool show=(g.n0==s_pup.aLabGroups[0] && FShowTsaoLabGroup(s_lab.accessoryMode,0))
                     ||(g.n0==s_pup.aLabGroups[1] && FShowTsaoLabGroup(s_lab.accessoryMode,1));
        if (FAloGlobShown(part,g.n0,!(g.grfGroup&0x800))!=show)
            ShowAloGlobs(part,g.n0,show);
    }
}

bool FBeginPuppet(int idef)
{
    if (!FLegacyCarm(idef)) EndPuppet();
    SW* pswKept = PswKeptOf(idef);
    ALO* proot = FTsaoLabDef(idef) ? PaloFindTsaoLab(pswKept) : FLegacyCarm(idef)
        ? static_cast<ALO*>(PloKeptFind(Adef()[idef].iwrec, Adef()[idef].oid, sly3::CID_CARMELITA))
        : PaloFindModel(Adef()[idef].iwrec, Adef()[idef].oid);
    if (!proot || !pswKept)
    {
        if (FLegacyCarm(idef)) s_pchzLegacyStatus = "Model unavailable (see log)";
        return false;
    }
    if (FLegacyCarm(idef) && !s_lab.active && !FResolveLegacyCarm(Adef()[idef], pswKept, proot))
    {
        s_pchzLegacyStatus = "Required animations unavailable";
        return false;
    }
    if (FLegacyCarm(idef)) EndPuppet();
    if (FGuardDef(Adef()[idef])) PcGuardBegin(&Adef()[idef], pswKept, proot);   // (a guard: its own kind table's animations)
    const PCCHARDEF& def = Adef()[idef];
    s_pup.idef = idef;
    s_pup.pswKept = pswKept;
    s_pup.proot = proot;
    if (FPrint() && !proot->axf.empty())
    {
        const glm::mat4& m = proot->axf[0]->mat;
        std::printf("pc character: root record scale %.3f %.3f %.3f (as loaded / last placed)\n", glm::length(glm::vec3(m[0])),
                    glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
        for (size_t i = 0; i < proot->axf.size(); ++i)
        {
            const glm::mat4& mi = proot->axf[i]->mat;
            const float sx = glm::length(glm::vec3(mi[0])), sy = glm::length(glm::vec3(mi[1])), sz = glm::length(glm::vec3(mi[2]));
            if (proot->axf[i]->kind == 12 || std::fabs(sx - 1.0f) > 0.01f || std::fabs(sz - 1.0f) > 0.01f)
                std::printf("pc character: record %zu kind %d tag %d scale %.3f %.3f %.3f\n", i, proot->axf[i]->kind, proot->axf[i]->tag, sx, sy, sz);
        }
    }
    for (const auto& plo : pswKept->aploAll)
    {
        if (!FCidDerivedFrom(plo->Cid(), S3CID(0x30)) || !FLoInParentChain(plo.get(), proot)) continue;
        ALO* palo = static_cast<ALO*>(plo.get());
        s_pup.apaloTree.push_back(palo);
        if (palo->pglobset && !palo->pglobset->aglob.empty() && !FHiddenPart(palo)) s_pup.apaloDraw.push_back(palo);
    }
    if ((FLegacyCarm(idef)||FLabProfile(idef)) && s_pup.apaloDraw.empty())
    {
        if(FTsaoLabDef(idef))s_lab.status="Tsao: no drawable model parts";
        else s_pchzLegacyStatus = "No drawable model parts";
        EndPuppet();
        return false;
    }
    if (FLabProfile(idef))
    {
        s_lab.clips.clear();
        s_lab.ids.clear();
        for (const auto& plo : pswKept->aploAll)
        {
            if ((FTsaoLabDef(idef) ? !FCidDerivedFrom(plo->Cid(),sly3::CID_ASEG) : plo->Cid()!=S3CID(0x6D)) || plo->ploCloneOf ||
                !FLoInParentChain(plo.get(),proot)) continue;
            auto* clip=static_cast<ASEG*>(plo.get());
            const ASEGD* pd=PasegdOf(clip);
            if (!pd || !std::isfinite(pd->tMax) || pd->tMax<0.f) continue;
            s_lab.clips.push_back(clip);
        }
        std::sort(s_lab.clips.begin(),s_lab.clips.end(),[](ASEG* a,ASEG* b){return a->oid<b->oid;});
        s_lab.clips.erase(std::unique(s_lab.clips.begin(),s_lab.clips.end(),
            [](ASEG* a,ASEG* b){return a->oid==b->oid;}),s_lab.clips.end());
        for (ASEG* clip:s_lab.clips)
        {
            s_lab.ids.push_back(clip->oid);
            std::printf("animation lab: ASEG %d duration %.3f\n",clip->oid,PasegdOf(clip)->tMax);
        }
        if (s_lab.clips.empty())
        {
            if(FTsaoLabDef(idef))s_lab.status="Tsao: no owned ASEG clips";
            else s_pchzLegacyStatus="No owned ASEG clips";
            EndPuppet();
            return false;
        }
        // Only the native body and the verified owned attachment are drawn.
        // Other NPC children/effects remain excluded from this inert preview.
        if (FTsaoLabDef(idef))
        {
            if (!proot->pglobset || proot->pglobset->aglob.empty())
            {s_lab.status="Tsao: body unavailable";EndPuppet();return false;}
            s_pup.apaloDraw.assign(1,proot);
            SelectTsaoLabAccessory(proot);
        }
        else if (std::find(s_pup.apaloDraw.begin(),s_pup.apaloDraw.end(),proot)!=s_pup.apaloDraw.end())
            s_pup.apaloDraw.assign(1,proot);
        s_lab.status="Ready";
    }
    // (a guard's parts its world removes at its start (a muzzle flash): hidden until its animations add them)
    if (FGuardDef(def))
        for (ALO* palo : s_pup.apaloDraw)
            for (const LO* p = palo; p && p != proot; p = p->paloParent)
                if (p->fRemoveAtStart)
                {
                    s_pup.mppartfade[palo] = PUPPET::PARTFADE{0.0f, 0.0f};
                    if (FPrint()) std::printf("pc character: part %d hidden (removed at its world's start)\n", palo->oid);
                    break;
                }
    // the groups her AI shows only for a moment hidden (and the loaded flags of the rest: she may have been used before)
    for (ALO* palo : s_pup.apaloDraw)
    {
        palo->aglobShown.clear();
        for (const int* p = def.an0Hide; *p != -1; ++p) ShowAloGlobs(palo, *p, false);
        for (const int* p = def.an0Show; *p != -1; ++p) ShowAloGlobs(palo, *p, true);
        if (FLegacyCarm(idef))
            ApplyLegacyLight(palo,s_fLegacyLight);
    }
    if (FGuardDef(def)) PcGuardFixGroups(proot);   // (a guard loaded with its body hidden: its instances show it)
    {
        // its collision size and camera (applied on Sly while its moves are on: UpdateFit)
        LO* ploCur = g_psw ? PloPoCurrent(g_psw) : nullptr;
        ComputeFit(def, proot, ploCur && FCidDerivedFrom(ploCur->Cid(), S3CID(0x35)) ? static_cast<ALO*>(ploCur) : nullptr);
    }
    // (debug: SLY2N_PCCHARHIDE=n0,n0,..: those mesh groups hidden too)
    if (const char* sz = std::getenv("SLY2N_PCCHARHIDE"))
        for (const char* p = sz; *p;)
        {
            const int n0 = std::atoi(p);
            for (ALO* palo : s_pup.apaloDraw) ShowAloGlobs(palo, n0, false);
            while (*p && *p != ',') ++p;
            if (*p == ',') ++p;
        }
    // Debug visual: show specified mesh groups despite the character's default hide list.
    // Example: SLY2N_PCCHARSHOW=13054. No effect unless the variable is set.
    if (const char* sz = std::getenv("SLY2N_PCCHARSHOW"))
        for (const char* p = sz; *p;)
        {
            const int n0 = std::atoi(p);
            for (ALO* palo : s_pup.apaloDraw)
                if (palo->pglobset)
                    for (const GLOB& g : palo->pglobset->aglob)
                        if (g.n0 == n0)
                        {
                            ShowAloGlobs(palo, n0, true);
                            if (FPrint()) std::printf("pc character: debug show n0 %d on alo %d meshk %d owner %d vtx %zu bones %zu center %.1f %.1f %.1f radius %.1f\n",
                                n0, palo->oid, int(g.meshk), g.oidOwner, g.avtx.size(), g.abone.size(),
                                g.posCenter.x, g.posCenter.y, g.posCenter.z, g.sRadius);
                            break;
                        }
            while (*p && *p != ',') ++p;
            if (*p == ',') ++p;
        }
    if (FTsaoLabDef(idef)) ApplyTsaoLabAccessoryVisibility();
    if (FPrint()) DumpPuppet();
    return true;
}

// The bindings of the kept worlds' drawn objects (a world's start clears the table).
void BindPuppet()
{
    int c = 0;
    for (ALO* palo : s_pup.apaloDraw)
        if (const auto* paabind = PaabindKept(palo)) { SetAloBoneBindings(palo, *paabind); ++c; }
    if (FPrint()) std::printf("pc character: %d of %zu drawn objects bound\n", c, s_pup.apaloDraw.size());
    if (FPrint())
    {
        auto dumpSoe = [](const char* name, ALO* palo) {
            if (!palo) return;
            for (const SOE& e : palo->asoe)
            {
                glm::vec3 lo(3e38f), hi(-3e38f);
                for (const glm::vec3& v : e.geomLocal.apos) { lo = glm::min(lo, v); hi = glm::max(hi, v); }
                std::printf("pc character: %s %d soe tag %d r %.1f pts %zu box %.0f %.0f %.0f .. %.0f %.0f %.0f\n", name, palo->oid, e.tag, e.sRadius,
                            e.geomLocal.apos.size(), lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
            }
        };
        dumpSoe("carmelita", s_pup.proot);
        if (s_pup.ploPlayer && FCidDerivedFrom(s_pup.ploPlayer->Cid(), S3CID(0x30))) dumpSoe("player", static_cast<ALO*>(s_pup.ploPlayer));
    }
}

// ------------------------------------------------------------ Carmelita's moveset (her shot)
// The guard to aim at: the nearest within c_sShotRange ahead of rad (40 degrees either side, 1200 up or down).
LO* PloShotTarget(SW* psw, ALO* palo, float rad)
{
    const glm::vec3 pos = PosAloCenter(palo);
    const glm::vec2 dir(std::cos(rad), std::sin(rad));
    LO* ploBest = nullptr;
    float gBest = 1e30f;
    for (CID cid = 0x38; cid <= 0x43; ++cid)
        for (LO* plo : psw->mpcidaplo[cid])
        {
            if (!plo->fInWorld || !FCidDerivedFrom(plo->Cid(), S3CID(0x30)) ||
                !PguardFromLo(plo)) continue;
            const glm::vec3 d = PosAloCenter(static_cast<ALO*>(plo)) - pos;
            const float s = glm::length(glm::vec2(d));
            if (s < 1.0f || s > c_sShotRange || std::fabs(d.z) > 1200.0f) continue;
            const float c = glm::dot(glm::vec2(d) / s, dir);
            if (c < 0.766f) continue;   // (cos 40 degrees)
            const float g = s * (2.0f - c);
            if (g < gBest) { gBest = g; ploBest = plo; }
        }
    return ploBest;
}

// Her aim mode, each step she aims (PcCarmAimInput): her heading the camera's; the crosshair c_yAimNdc above the
// picture's centre, its ray from the camera to c_sAimDist beyond her; the guard nearest her aim (within c_radAimLock
// across, c_sShotRange of her, on the picture) locked on: the crosshair on its centre.
void UpdateAim(SW* psw, ALO* palo)
{
    const glm::vec3 fwd = g_cm.mat[0], up = g_cm.mat[2];
    s_radAim = std::atan2(fwd.y, fwd.x);
    const glm::vec3 dir = glm::normalize(fwd + up * (c_yAimNdc * g_cm.yScreenRange));
    const glm::vec3 posPlayer = PosAloCenter(palo);
    s_posAim = g_cm.pos + dir * (glm::length(posPlayer - g_cm.pos) + c_sAimDist);
    s_ndcCross = glm::vec2(0.0f, c_yAimNdc);
    s_ploAimLock = nullptr;
    const float rAspect = g_cm.yScreenRange > 0.0f ? g_cm.xScreenRange / g_cm.yScreenRange : 1.0f;
    const glm::vec2 dirAim(std::cos(s_radAim), std::sin(s_radAim));
    float gBest = 1e30f;
    for (CID cid = 0x38; cid <= 0x43; ++cid)
        for (LO* plo : psw->mpcidaplo[cid])
        {
            if (!plo->fInWorld || !FCidDerivedFrom(plo->Cid(), S3CID(0x30)) ||
                !PguardFromLo(plo)) continue;
            const glm::vec3 pos = PosAloCenter(static_cast<ALO*>(plo));
            const glm::vec3 d = pos - posPlayer;
            if (glm::length(d) > c_sShotRange || glm::dot(glm::vec2(d), dirAim) <= 0.0f) continue;
            const glm::vec3 sc = ConvertCmWorldToScreen(&g_cm, pos);
            if (sc.z <= 1.0f || std::fabs(sc.x) > 0.95f || std::fabs(sc.y) > 0.95f) continue;   // (on the picture)
            // (the angle off her aim, across: within c_radAimLock; then the nearest to the crosshair on the picture)
            const float rad = std::acos(std::clamp(glm::dot(glm::normalize(glm::vec2(d) + glm::vec2(1e-3f, 0.0f)), dirAim), -1.0f, 1.0f));
            if (rad > c_radAimLock) continue;
            const float g = rad + 0.25f * glm::length(glm::vec2(sc.x * rAspect, sc.y - c_yAimNdc));
            if (g < gBest) { gBest = g; s_ploAimLock = plo; s_posAim = pos + glm::vec3(0.0f, 0.0f, 30.0f); s_ndcCross = glm::vec2(sc.x, sc.y); }
        }
}

// The shot: a free projectile of hers (a clone of her world's 12736) thrown by her launcher 13048 from her muzzle
// point, as her world's script does it (13212's event: proxy instance, method 508 0x1D6B00), at the guard aimed at (its
// centre, led by its velocity) or straight ahead; then the player as its thrower (no contact with the
// player's own objects: 0x13BBF8; the noise at the impact is the player's), its flight over within 2.5 s.
void ThrowShot(SW* psw, ALO* paloPlayer)
{
    const PCCHARDEF& def = Adef()[s_pup.idef];
    if (s_serialShot != psw->serial) return;
    ALO* po = nullptr;
    for (ALO* p : s_apaloShot)
        if (!p->fInWorld) { po = p; break; }
    LO* plaunch = PloFindNear(s_pup.pswKept, s_pup.proot, def.oidLaunch);
    if (!po || (!plaunch && !FLegacyCarm(s_pup.idef)))
    {
        if (FPrint()) std::printf("pc character: no shot (projectile %p launcher %p)\n", (void*)po, (void*)plaunch);
        return;
    }
    // the muzzle: in her root record's frame (her feet, facing the player's heading)
    glm::vec3 posMuzzle = PosAloCenter(paloPlayer);
    if (!s_pup.proot->axf.empty())
        posMuzzle = glm::vec3(s_pup.proot->axf[0]->matWorld *
                              glm::vec4(def.aposMuzzle[0], -def.aposMuzzle[1], def.aposMuzzle[2], 1.0f));
    SetAloPos(po, posMuzzle);
    LO* ptarget = s_ploShotTarget && s_ploShotTarget->fInWorld ? s_ploShotTarget : nullptr;
    if (FLegacyCarm(s_pup.idef))
    {
        const glm::vec3 aim = ptarget ? PosAloCenter(static_cast<ALO*>(ptarget)) : s_fShotAimed ? s_posShotAim :
            posMuzzle + glm::vec3(std::cos(s_radShot), std::sin(s_radShot), 0.f) * c_sShotRange;
        SetProjectileLauncher(po, paloPlayer);
        LaunchPcLegacyCarmShot3(po, aim);
        ExpireProjectileIn(po, 2.5f);
        return;
    }
    if (ptarget)
    {
        // its centre, led by its velocity over the flight (1300 / s; her world's scripts set the launcher's lead curve
        // at run time, which the kept world never runs: here the lead is computed, twice for the flight's length)
        // (her aim mode: a bit above its centre, as the crosshair: low guards' centres are near the ground)
        const glm::vec3 posT = PosAloCenter(static_cast<ALO*>(ptarget)) + glm::vec3(0.0f, 0.0f, s_fShotAimed ? 30.0f : 0.0f);
        const glm::vec3 vT = VelAloPos(static_cast<ALO*>(ptarget));
        glm::vec3 posAim = posT;
        for (int i = 0; i < 2; ++i) posAim = posT + vT * (glm::length(posAim - posMuzzle) / 1300.0f);
        SetLauncherAim(plaunch, nullptr, posAim);
    }
    else if (s_fShotAimed)   // (her aim mode: the crosshair's point)
        SetLauncherAim(plaunch, nullptr, s_posShotAim);
    else
        SetLauncherAim(plaunch, nullptr, posMuzzle + glm::vec3(std::cos(s_radShot), std::sin(s_radShot), 0.0f) * c_sShotRange);
    LaunchFrom(plaunch, po);
    SetProjectileLauncher(po, paloPlayer);
    ExpireProjectileIn(po, 2.5f);
    if (FPrint())
        std::printf("pc character: shot %p from %.0f %.0f %.0f at %d, velocity %.0f %.0f %.0f\n", (void*)po, posMuzzle.x, posMuzzle.y, posMuzzle.z,
                    ptarget ? ptarget->oid : -1, VelAloPos(po).x, VelAloPos(po).y, VelAloPos(po).z);
}

// The player's motion picks her animation; she is posed by it and put where the player stands, facing its way.
// Read native kind-11 marker times from the actual model, not an assumed frame count.
// In kind2, 0x22 is takeoff, 0x23 resumes the approach, 0x24 is contact.
bool BeginCarmHighVisual()
{
    const PCCHARDEF& def = Adef()[s_pup.idef];
    ASEG* clip = PasegOf(def.oidHigh);
    const ASEGD* pd = clip ? PasegdOf(clip) : nullptr;
    if (!pd || !std::isfinite(pd->tMax) || pd->tMax < 0.15f) return false;
    const float end = pd->tMax;
    float a=-1.f,b=-1.f,c=-1.f;
    for (const auto& events : pd->aaev) for (const ASEGEV& ev : events)
        if (ev.kind == 11) {
            if(ev.an[0]==0x22) a=ev.t;
            if(ev.an[0]==0x23) b=ev.t;
            if(ev.an[0]==0x24) c=ev.t;
        }
    const bool native=std::isfinite(a)&&std::isfinite(b)&&std::isfinite(c)&&
        a>=0.f&&a<=1.2f&&a+0.02f<b&&b+0.02f<c&&c<=end;
    if(!native){a=std::min(0.25f,end*0.18f);b=end*0.73f;c=end*0.88f;}
    StopPuppetUpper();s_fShotPending=false;s_pup.oidGesture=-1;s_pup.dtLand=0.f;
    PlayPuppetAnim(clip,false,true);
    if(!s_pup.pasega||s_pup.pasegCur!=clip)return false;
    s_pup.highPhase=1;s_pup.highTakeoff=a;s_pup.highApproach=b;s_pup.highContact=c;s_pup.highEnd=end;
    s_pup.highStarted=g_clock.t;s_pup.highDuration=0.f;s_pup.highLeftFloor=false;
    std::printf("Carmelita: high clip %d %s markers %.3f %.3f %.3f end %.3f\n",clip->oid,native?"native":"estimated",a,b,c,end);
    return true;
}

// A non-looping clip driven by monotonically advancing time. Preparation and recovery
// run at their own speed; the airborne portion alone is stretched to the actual flight.
float CarmHighAdvance(float dt, float now, bool floor, float vz)
{
    if (!s_pup.pasega || s_pup.highPhase == 0) return dt;
    const float t=s_pup.pasega->t;
    float target=t;
    if(s_pup.highPhase==1) target=std::min(s_pup.highTakeoff,t+dt);
    else if(s_pup.highPhase==2){
        if(!floor)s_pup.highLeftFloor=true;
        const float elapsed=std::max(0.f,now-s_pup.highStarted);
        if(floor&&vz<=100.f&&(s_pup.highLeftFloor||elapsed>0.22f)){
            s_pup.highPhase=3;
            target=s_pup.highContact; // first contact is driven by actual floor, not predicted arrival
        }else{
            const float flight=std::max(0.25f,s_pup.highDuration);
            const float approach=std::min(s_pup.highContact-s_pup.highApproach,flight*0.45f);
            const float main=flight-approach;
            // Stretch the main aerial segment; preserve the authored approach speed where possible.
            if(elapsed<main)target=s_pup.highTakeoff+(s_pup.highApproach-s_pup.highTakeoff)*elapsed/main;
            else target=s_pup.highApproach+(s_pup.highContact-s_pup.highApproach)*std::clamp((elapsed-main)/std::max(0.01f,approach),0.f,1.f);
            // Do not play the grounded recovery pose while still in the air (even on a late landing).
            target=std::min(target,s_pup.highContact-std::min(0.025f,(s_pup.highContact-s_pup.highApproach)*0.25f));
        }
    }else if(s_pup.highPhase==3)target=std::min(s_pup.highEnd,t+dt);
    return std::max(0.f,target-t);
}

void StepPuppet(SW* psw)
{
    LO* ploPlayer = PloPoCurrent(psw);
    if (!ploPlayer || !FCidDerivedFrom(ploPlayer->Cid(), S3CID(0x30)) || FIsLoDerivedFrom(ploPlayer, S3CID(0x46)) || FPcRcObject(ploPlayer))
    {
        RestoreCarmHealth();
        StopPuppetHurt();
        s_pup.fDamagePending = false;
        s_pup.fHealthPrev = false;
        s_pup.ploPlayer = nullptr;   // (the safe house, the RC chopper (pcrc.h): nobody to stand in for)
        return;
    }
    if (s_pup.ploPlayer != ploPlayer || s_pup.serial != psw->serial)
    {
        s_pup.ploPlayer = ploPlayer;
        s_pup.serial = psw->serial;
        s_pup.fPrev = false;
        s_pup.pupm = PUPM_None;
        s_pup.highPhase = 0;
        s_pup.dtHurt = 0.0f;
        s_pup.fHealthPrev = false;
        s_pup.fDamagePending = false;
        StopPuppetHurt();
        StopPuppetUpper();
        BindPuppet();
    }
    ALO* paloPlayer = static_cast<ALO*>(ploPlayer);
    s_pup.fPlayerDrawn = FAloDrawn(psw, paloPlayer);
    for (ALO* palo : s_pup.apaloDraw) palo->gFade = paloPlayer->gFade;
    for (auto& [palo, f] : s_pup.mppartfade)
    {
        f.g = std::clamp(f.g + f.dg * g_clock.dt, 0.0f, 1.0f);
        if (f.g <= 0.0f || f.g >= 1.0f) f.dg = 0.0f;
        const_cast<ALO*>(palo)->gFade *= f.g;
    }
    STEP* pstep = PstepFromLo(ploPlayer);
    const XF* pxf = PxfPos(paloPlayer);
    const glm::mat4 m = pxf ? pxf->matWorld : MatWorldOfAlo(paloPlayer);
    const glm::vec3 posFeet = glm::vec3(m * glm::vec4(pstep ? glm::vec3(pstep->vecBase) : glm::vec3(0.0f), 1.0f));
    const float rad = pstep ? RadStepHeading(pstep) : std::atan2(m[0].y, m[0].x);
    const float dt = g_clock.dt > 0.0f ? g_clock.dt : 0.0f;
    if (FLabProfile(s_pup.idef))
    {
        if (s_lab.clips.empty()) return;
        ASEG* clip=s_lab.clips[size_t(s_lab.index)];
        s_pup.pupm=PUPM_None;
        if (s_lab.restart || s_pup.pasegCur!=clip)
        {
            StopPuppetUpper();
            StopPuppetHurt();
            // The existing player mutes script events on apply/retract. Moveset is off,
            // so no audio or attack events are emitted either.
            PlayPuppetAnim(clip,s_lab.loop,true);
            s_lab.restart=false;
            std::printf("animation lab: selected ASEG %d\n",clip->oid);
        }
        s_pup.fLoop=s_lab.loop;
        const float duration=PasegdOf(clip)->tMax;
        const float delta=duration>0.f ? (s_lab.step ? 1.f/60.f :
            (s_lab.paused ? 0.f : dt*s_labRates[s_lab.rate])) : 0.f;
        s_lab.step=false;
        if (delta>0.f) AdvancePuppetAnim(delta,1.f);
        if (!s_lab.loop && s_pup.pasega && s_pup.pasega->t>=duration)
            s_lab.paused=true;
        for (ALO* palo:s_pup.apaloTree) UpdateAloXfs(palo,g_clock.t,delta);
        ALO* proot=s_pup.proot;
        const float c=std::cos(rad), sn=std::sin(rad);
        glm::mat4 mat(1.f);
        mat[0]=glm::vec4(c,sn,0.f,0.f);
        mat[1]=glm::vec4(-sn,c,0.f,0.f);
        mat[3]=glm::vec4(posFeet,1.f);
        if (!proot->axf.empty()) proot->axf[0]->mat=mat;
        UpdateAloHierarchyWorlds(proot);
        if (FTsaoLabDef(s_pup.idef)) ApplyTsaoLabAccessoryVisibility();
        return;
    }
    // the motion: the ground speed (smoothed; a jump of more than 30 units in a step is a teleport), the floor
    float sGround = 0.0f;
    glm::vec2 vGround(0.0f);
    if (s_pup.fPrev && dt > 0.0f && glm::length(posFeet - s_pup.posPrev) < 30.0f + 3000.0f * dt)
    {
        vGround = glm::vec2(posFeet - s_pup.posPrev) / dt;
        sGround = glm::length(vGround);
    }
    s_pup.posPrev = posFeet;
    s_pup.fPrev = true;
    s_pup.sSpeed += (sGround - s_pup.sSpeed) * std::min(1.0f, dt * 12.0f);
    s_pup.vGround += (vGround - s_pup.vGround) * std::min(1.0f, dt * 12.0f);
    const bool fFloor = !pstep || pstep->pxpFloor != nullptr;
    s_pup.dtAir = fFloor ? 0.0f : s_pup.dtAir + dt;
    const PCCHARDEF& def = Adef()[s_pup.idef];
    const bool fMoveset = FMovesetPlayer(ploPlayer);
    const bool fCarmHealth = fMoveset && FLegacyCarm(s_pup.idef);
    if (SyncCarmHealth(psw, ploPlayer, fCarmHealth)) s_pup.fHealthPrev = false;
    // Only the three Carmelita models: the real actor owns death and checkpoint restart.
    const ACTOR* paHealth = PactorFromLo(paloPlayer);
    const bool fCarmDead = FLegacyCarm(s_pup.idef) &&
                           paHealth && paHealth->dmg.pcount && *paHealth->dmg.pcount <= 0;
    UpdateFit(psw, ploPlayer, fMoveset);
    // (test aid: SLY2N_PCCARMNEAR=frame,distance: at that frame Carmelita put that far from the nearest guard, facing it,
    // for shots of her aim mode)
    if (static const char* s_szNear = std::getenv("SLY2N_PCCARMNEAR"); s_szNear && fMoveset)
    {
        int f = -1;
        float d = 900.0f;
        std::sscanf(s_szNear, "%d,%f", &f, &d);
        STEP* pst = PstepFromLo(paloPlayer);
        LO* pg = nullptr;
        float gBest = 1e30f;
        for (CID cid = 0x38; g_iframeMain == f && pst && cid <= 0x43; ++cid)
            for (LO* plo : psw->mpcidaplo[cid])
                if (plo->fInWorld && FCidDerivedFrom(plo->Cid(), S3CID(0x30)) && PguardFromLo(plo))
                    if (const float g = glm::length(PosAloCenter(static_cast<ALO*>(plo)) - PosAloCenter(paloPlayer)); g < gBest) { gBest = g; pg = plo; }
        if (pg)
        {
            const glm::vec3 posG = PosLoWorld(pg);
            const glm::vec3 dir = glm::normalize(glm::vec3(glm::vec2(PosAloCenter(paloPlayer) - posG), 0.0f) + glm::vec3(1e-3f, 0.0f, 0.0f));
            const float radG = std::atan2(-dir.y, -dir.x);
            SetStepPos(pst, posG + dir * d + glm::vec3(0.0f, 0.0f, 20.0f));
            SetStepRotation(pst, glm::mat3(glm::vec3(std::cos(radG), std::sin(radG), 0.0f), glm::vec3(-std::sin(radG), std::cos(radG), 0.0f), glm::vec3(0.0f, 0.0f, 1.0f)));
            SetAloVelocityTo(paloPlayer, glm::vec3(0.0f));
            // (and the follow camera turned behind her, as its own return to remembered angles does)
            CPFOLLOW& cpf = g_cmpolicies.cpfollow;
            cpf.fManual = 1;
            cpf.radPanReturn = std::atan2(dir.y, dir.x);
            cpf.radTiltReturn = cpf.radTilt;
            std::printf("pc character: (test) put %.0f from guard %d\n", d, pg->oid);
        }
    }
    // her aim mode's camera: the focus raised to the crosshair's height and the camera a bit nearer, blended in and out
    const bool fAim = !fCarmDead && fMoveset && !FGuardDef(Adef()[s_pup.idef]) && FAimLive();
    s_uAimCam = std::clamp(s_uAimCam + (fAim ? 1.0f : -1.0f) * dt * 5.0f, 0.0f, 1.0f);
    g_fPcCmHoldPan = fAim;   // (cplcy.h: the follow camera's pan held while she aims)
    if (s_fit.palo == paloPlayer)
        if (ACTOR* pa = PactorFromLo(paloPlayer))
        {
            const PCCHARFIT& f = s_fit.fit;
            pa->sHeight = f.sCamHeight + (c_sAimCamHeight - f.sCamHeight) * s_uAimCam;
            g_uPcCmDist = f.uCamDist * (1.0f + (c_uAimCamNear - 1.0f) * s_uAimCam);
        }
    {
        float dRad = rad - s_pup.radPrev;
        while (dRad > 3.14159265f) dRad -= 6.2831853f;
        while (dRad < -3.14159265f) dRad += 6.2831853f;
        s_pup.radPrev = rad;
        const float w = dt > 0.0f && std::fabs(dRad) < 1.5f ? dRad / dt : 0.0f;
        s_pup.wTurn += (w - s_pup.wTurn) * std::min(1.0f, dt * 15.0f);
    }
    // Square: her pistol shot. Puppet only: the animation (the player's own attack does the hitting); with her moveset
    // Sly's input calls PcCarmFire (the shot thrown below).
    const JOYPS2& joy = JoyFor(2);
    // The three Carmelita variants only: one independent cyclic voice sequence per button.
    // Advance only after playback starts; busy/missing audio leaves the sequence unchanged.
    if (fMoveset && !fCarmDead && FLegacyCarm(s_pup.idef) && dt > 0.0f)
    {
        static constexpr int aUp[] = {2533, 2536, 1241, 2544};
        static constexpr int aLeft[] = {1230, 1228, 1238};
        static constexpr int aRight[] = {1231, 1229, 2539, 2542};
        static unsigned iUp = 0, iLeft = 0, iRight = 0;
        if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_Left))
        {
            if (FPlayPcCarmVoice(aLeft[iLeft])) iLeft = (iLeft + 1) % 3;
        }
        else if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_Right))
        {
            if (FPlayPcCarmVoice(aRight[iRight])) iRight = (iRight + 1) % 4;
        }
        else if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_Up))
        {
            if (FPlayPcCarmVoice(aUp[iUp])) iUp = (iUp + 1) % 4;
        }
    }
    if (!fCarmDead && !fMoveset && (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_Square)) && def.oidAttack >= 0)
        if (ASEG* p = PasegOf(def.oidAttack))
        {
            s_pup.dtAttack = PasegdOf(p)->tMax;
            s_pup.pupm = PUPM_Attack;
            PlayPuppetAnim(p, false, true);
        }
    if (s_pup.dtAttack > 0.0f) s_pup.dtAttack -= dt;
    if (s_pup.dtAttack <= 0.0f && !s_pup.pasegaUpper) s_fShotPending = false;
    // her moveset: a jump of hers (from its start: the high jump's crouching launch, else her leap), her landing
    const bool fAirPrev = s_pup.pupm == PUPM_Air;
    if (!fCarmDead && fMoveset && s_fJumpNew && s_pup.dtAttack <= 0.0f)
    {
        s_fJumpNew = false;
        s_pup.dtAirHold = 0.2f;
        // (her double jump: the flip at the end of her leap)
        s_pup.fFlip = s_fJumpDouble && !FGuardDef(def);
        // Contextual takeoff continues the already-playing windup; normal Circle/Cross unchanged.
        if(!(s_fJumpHigh && s_pup.highPhase==2 && s_pup.pasega && s_pup.pasegCur==PasegOf(def.oidHigh))) {
            s_pup.highPhase=0;
            PlayPuppetAnim(PasegOf(s_fJumpHigh && def.oidHigh >= 0 ? def.oidHigh : def.oidJump), false, true, s_pup.fFlip ? c_tFlipStart : 0.0f);
        }
        s_pup.pupm = PUPM_Air;
    }
    if (!fCarmDead && fMoveset && fAirPrev && fFloor && s_pup.dtAirHold <= 0.0f && s_pup.dtAttack <= 0.0f && def.oidLand >= 0)
        if (ASEG* p = PasegOf(def.oidLand))
        {
            s_pup.dtLand = std::min(0.3f, PasegdOf(p)->tMax);
            PlayPuppetAnim(p, false, true);
        }
    if (s_pup.dtLand > 0.0f) s_pup.dtLand -= dt;
    // Accepted HP loss is an event, not a movement state. Polling remains as
    // a fallback for scripts/direct counter writes. Consume once, even if a
    // heal in the same frame has restored the lost HP. Death takes precedence.
    const bool fAcceptedHit = s_pup.fDamagePending;
    s_pup.fDamagePending = false;
    bool fNewHurt = false;
    if (!fCarmHealth || fCarmDead) StopPuppetHurt();
    if (ACTOR* pa = PactorFromLo(paloPlayer); pa && DmgCounterOf(pa))
    {
        const int nHealth = *DmgCounterOf(pa);
        fNewHurt = ((fCarmHealth && fAcceptedHit) ||
                    (s_pup.fHealthPrev && nHealth < s_pup.nHealthPrev)) &&
                   !fCarmDead && fMoveset && def.kind == PCCHARK_Puppet;
        s_pup.nHealthPrev = nHealth;
        s_pup.fHealthPrev = true;
    }
    else s_pup.fHealthPrev = false;
    if (fNewHurt && fCarmHealth)
        PlayPuppetHurt(PasegOf(FLegacyCarm(s_pup.idef) ? s_legacyHurt : c_oidCarmHurt)); // no interruption of any action or native recovery
    else if (fNewHurt)
        if (ASEG* p = PasegOf(FLegacyCarm(s_pup.idef) ? s_legacyHurt : c_oidCarmHurt))
        {
            StopPuppetHurt();
            s_pup.highPhase=0;
            ResetCarmCtx();
            StopPuppetUpper();             // a shot must not override the hurt pose's torso
            s_pup.oidGesture = -1;         // cancel optional gesture
            s_pup.dtAttack = 0.0f;
            s_pup.dtLand = 0.0f;
            s_pup.dtHurt = PasegdOf(p)->tMax;
            PlayPuppetAnim(p, false, true);
            if (FPrint()) std::printf("pc character: health decreased, hurt animation %d\n", c_oidCarmHurt);
        }
    if (s_pup.dtHurt > 0.0f) s_pup.dtHurt = std::max(0.0f, s_pup.dtHurt - dt);
    // All three Carmelitas: original optional gestures plus D-pad Down. Trigger only
    // on a fresh press, play once, then resume locomotion.
    // A jump, attack, lost moveset, or leaving the floor cancels the gesture.
    if (s_pup.oidGesture >= 0 &&
        (!fMoveset || !fFloor || s_fJumpNew || s_pup.dtAttack > 0.0f ||
         !s_pup.pasega || s_pup.pasega->t >= PasegdOf(s_pup.pasega->paseg)->tMax))
        s_pup.oidGesture = -1;
    if (!fCarmDead && FLegacyCarm(s_pup.idef) && fMoveset && fFloor && !s_fJumpNew && s_pup.highPhase==0 && !FPcCarmContextSelecting(paloPlayer) &&
        s_pup.dtAttack <= 0.0f && s_pup.dtHurt <= 0.0f && !s_pup.pasegaUpper)
    {
        int oid = -1;
        if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_R2)) oid = 7727;
        else if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_L1)) oid = 13199;
        else if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_L2)) oid = 13201;
        else if (joy.grfbtnPressed & GrfbtnPs2FromLibpad(BTN_Down)) oid = 13175;
        // BTN_Up / BTN_Left / BTN_Right: independent voice input above.
        if (oid >= 0)
            if (ASEG* p = PasegOf(oid))
            {
                s_pup.oidGesture = oid;
                PlayPuppetAnim(p, false, true);
            }
    }
    if (fFloor && s_pup.dtAirHold <= 0.0f) s_pup.fFlip = false;
    if (s_pup.dtAirHold > 0.0f) s_pup.dtAirHold -= dt;
    if(!fMoveset||fCarmDead||s_pup.dtHurt>0.f||s_pup.dtAttack>0.f||
       (s_pup.highPhase==1&&(!CarmCtxSame(paloPlayer)||!s_carmCtx.preparing))||
       (s_pup.highPhase!=0&&(!s_pup.pasega||s_pup.pasegCur!=PasegOf(def.oidHigh)))||
       (s_pup.highPhase==3&&(!fFloor||s_pup.pasega->t>=s_pup.highEnd-0.0001f)))s_pup.highPhase=0;
    const float highAdvance=s_pup.highPhase?CarmHighAdvance(dt,g_clock.t,fFloor,VelAloPos(paloPlayer).z):0.f;
    PUPM pupm;
    if (fCarmDead) pupm = PUPM_Dead;
    else if (s_pup.dtHurt > 0.0f) pupm = PUPM_Hurt;
    else if (s_pup.dtAttack > 0.0f) pupm = PUPM_Attack;
    else if (s_pup.highPhase!=0) pupm = PUPM_ContextHigh;
    else if (s_pup.dtAir > 0.12f || s_pup.dtAirHold > 0.0f) pupm = PUPM_Air;
    else if (s_pup.oidGesture >= 0) pupm = PUPM_Gesture;
    else if (fMoveset && s_pup.dtLand > 0.0f && s_pup.sSpeed < 150.0f) pupm = PUPM_Land;
    else if (fAim) pupm = PUPM_Aim;
    else if (fMoveset && s_pup.sSpeed < 40.0f && std::fabs(s_pup.wTurn) > 2.5f && def.oidTurnL >= 0) pupm = PUPM_Turn;
    else if (s_pup.sSpeed < 40.0f) pupm = PUPM_Idle;
    else if (s_pup.sSpeed < 0.5f * (def.sWalk + def.sRun)) pupm = PUPM_Walk;
    else pupm = PUPM_Run;
    float svt = 1.0f;
    if (FPrint() && int(g_clock.t * 60.0f) % 60 == 0)
    {
        // (and the records' heights above the feet: hers, the hidden player's)
        auto zTop = [&](const ALO* palo) { float z = -1e9f; for (const auto& pxf : palo->axf) z = std::max(z, pxf->matWorld[3].z - posFeet.z); return z; };
        std::printf("pc character: t %.2f feet %.0f %.0f %.0f heading %.1f speed %.0f floor %d motion %d top %.0f player top %.0f fade %.2f drawn %d camera %.1f aim %d\n", g_clock.t, posFeet.x, posFeet.y,
                    posFeet.z, glm::degrees(rad), s_pup.sSpeed, int(fFloor), int(pupm), zTop(s_pup.proot), zTop(paloPlayer), paloPlayer->gFade, int(s_pup.fPlayerDrawn),
                    glm::degrees(std::atan2(g_cm.mat[0].y, g_cm.mat[0].x)), int(fAim));
    }
    static const int s_oidForce = std::getenv("SLY2N_PCCHARANIM") ? std::atoi(std::getenv("SLY2N_PCCHARANIM")) : -1;
    static const char* s_szCycle = std::getenv("SLY2N_PCCHARANIMS");   // (debug: oid,oid,..: each for 40 frames from frame 360)
    const int s_cstep = g_iframeMain;
    if (fCarmDead)
    {
        // Visual override only; do not change the actor's death states or checkpoint logic.
        StopPuppetUpper();
        s_pup.oidGesture = -1;
        s_pup.dtAttack = s_pup.dtHurt = s_pup.dtLand = s_pup.dtAirHold = 0.0f;
        s_pup.fFlip = false;
        s_fJumpNew = false;
        s_fShotPending = false;
        s_fAimOn = false;
        if (ASEG* p = PasegOf(FLegacyCarm(s_pup.idef) ? s_legacyDeath : c_oidCarmDeath))
        {
            // Play once, even when the preceding animation was the same hurt clip.
            // AdvancePuppetAnim clamps a non-looping clip to its final frame.
            PlayPuppetAnim(p, false, s_pup.pupm != PUPM_Dead || !s_pup.pasega);
        }
        s_pup.pupm = PUPM_Dead;
    }
    else if (s_szCycle && s_cstep >= 360)
    {
        std::vector<int> a;
        for (const char* p = s_szCycle; *p;) { a.push_back(std::atoi(p)); while (*p && *p != ',') ++p; if (*p) ++p; }
        static const int s_cn = std::getenv("SLY2N_PCCHARANIMSN") ? std::max(1, std::atoi(std::getenv("SLY2N_PCCHARANIMSN"))) : 40;   // (frames each)
        const int i = (s_cstep - 360) / s_cn;
        if (i < int(a.size()))
        {
            if ((s_cstep - 360) % s_cn == 0) std::printf("pc character: step %d animation %d\n", s_cstep, a[size_t(i)]);
            PlayPuppetAnim(PasegOf(a[size_t(i)]), true);
        }
    }
    else if (s_oidForce == -2) {}   // (debug: SLY2N_PCCHARANIM=-2: the rest pose)
    else if (s_oidForce >= 0) PlayPuppetAnim(PasegOf(s_oidForce), true);
    else
    {
        switch (pupm)
        {
        case PUPM_Hurt:
            PlayPuppetAnim(PasegOf(FLegacyCarm(s_pup.idef) ? s_legacyHurt : c_oidCarmHurt), false);  // no loop or restart during reaction
            break;
        case PUPM_ContextHigh: break; // keep the same clip across takeoff and contact
        case PUPM_Gesture: break;   // the one-shot gesture is already playing
        case PUPM_Idle: PlayPuppetAnim(PasegOf(def.oidIdle), true); break;
        case PUPM_Walk:
            PlayPuppetAnim(PasegOf(def.oidWalk), true);
            svt = std::clamp(s_pup.sSpeed / std::max(def.sWalk, 1.0f), 0.3f, 1.6f);   // (her slow walk: slowed down)
            break;
        case PUPM_Run:
            PlayPuppetAnim(PasegOf(def.oidRun), true);
            svt = std::clamp(s_pup.sSpeed / std::max(def.sRun, 1.0f), 0.6f, 1.8f);
            break;
        case PUPM_Air:
        {
            // the jump from its start when she leaves the floor (a bit faster: Sly's jumps are short), then the fall's pose
            ASEG* pasegHigh = def.oidHigh >= 0 ? PasegOf(def.oidHigh) : nullptr;
            const bool fJumpAnim = s_pup.pasegCur && (s_pup.pasegCur == PasegOf(def.oidJump) || s_pup.pasegCur == pasegHigh);
            // (her moveset: the fall's pose once past the top, not the dive the leap animations end in)
            const bool fFalling = fMoveset && VelAloPos(paloPlayer).z < -150.0f && s_pup.dtAirHold <= 0.0f;
            // (her double jump's flip plays to its end, at its own speed: then the fall's pose)
            const bool fFlip = s_pup.fFlip && s_pup.pasega && s_pup.pasegCur == PasegOf(def.oidJump);
            if (s_pup.pupm != PUPM_Air) PlayPuppetAnim(PasegOf(def.oidJump), false, true);
            else if (fFlip)
            {
                if (s_pup.pasega->t >= c_tFlipEnd)
                {
                    s_pup.fFlip = false;
                    // No fall clip for Carmelita: keep the current jump pose in flight.
                    if (def.oidFall >= 0) PlayPuppetAnim(PasegOf(def.oidFall), false);
                }
            }
            else if (def.oidFall >= 0 && s_pup.pasega && fJumpAnim && (fFalling || s_pup.pasega->t >= PasegdOf(s_pup.pasegCur)->tMax))
                PlayPuppetAnim(PasegOf(def.oidFall), false);
            if (s_pup.pasegCur == PasegOf(def.oidJump)) svt = fFlip ? 1.0f : 1.5f;
            break;
        }
        case PUPM_Land: break;   // (the landing plays out)
        case PUPM_Aim:
        {
            // her aim mode: standing, her pistol-forward stance; moving, her chase's run cycle toward the strafe's
            // side in her frame (forward / back / left / right), at the speed's share of its own 600 / s
            const glm::vec2 v = s_pup.vGround;
            const float sFwd = v.x * std::cos(rad) + v.y * std::sin(rad), sLeft = -v.x * std::sin(rad) + v.y * std::cos(rad);
            int oid = c_oidAimIdle;
            if (s_pup.sSpeed >= 40.0f)
            {
                oid = std::fabs(sFwd) >= std::fabs(sLeft) ? (sFwd > 0.0f ? c_oidStrafeF : c_oidStrafeB) : (sLeft > 0.0f ? c_oidStrafeL : c_oidStrafeR);
                svt = std::clamp(s_pup.sSpeed / 600.0f, 0.5f, 1.4f);
            }
            ASEG* p = PasegOf(oid);
            PlayPuppetAnim(p ? p : PasegOf(s_pup.sSpeed >= 40.f && FLegacyCarm(s_pup.idef) ? def.oidWalk : def.oidIdle), true);
            break;
        }
        case PUPM_Turn:
            // turning in place: her side step toward the turn (left: a positive turn), sped up by the turn's rate
            PlayPuppetAnim(PasegOf(s_pup.wTurn > 0.0f ? def.oidTurnL : def.oidTurnR), true);
            svt = std::clamp(std::fabs(s_pup.wTurn) / 6.0f, 0.6f, 1.4f);
            break;
        default: break;
        }
        s_pup.pupm = pupm;
    }
    if(pupm==PUPM_ContextHigh&&s_pup.highPhase&&s_pup.pasegCur==PasegOf(def.oidHigh))
        AdvancePuppetAnim(highAdvance,1.f);
    else AdvancePuppetAnim(dt, svt);
    AdvancePuppetUpper(dt);
    AdvancePuppetHurt(dt);
    // her records posed by the animation (its controllers on them), then placed: her root record at the player's feet
    for (ALO* palo : s_pup.apaloTree) UpdateAloXfs(palo, g_clock.t, dt);
    ALO* proot = s_pup.proot;
    const float c = std::cos(rad), s = std::sin(rad);
    glm::mat4 mat(1.0f);
    mat[0] = glm::vec4(c, s, 0.0f, 0.0f);
    mat[1] = glm::vec4(-s, c, 0.0f, 0.0f);
    mat[3] = glm::vec4(posFeet, 1.0f);
    // (debug: SLY2N_PCCHARBESIDE=d: she stands d units to the player's left, the player drawn too: a size comparison)
    static const float s_dBeside = std::getenv("SLY2N_PCCHARBESIDE") ? float(std::atof(std::getenv("SLY2N_PCCHARBESIDE"))) : 0.0f;
    if (s_dBeside != 0.0f) mat[3] += glm::vec4(-s, c, 0.0f, 0.0f) * s_dBeside;
    if (!proot->axf.empty()) proot->axf[0]->mat = mat;
    UpdateAloHierarchyWorlds(proot);
    // (debug: SLY2N_PCCHARFEET=1: each record's place in her frame (x ahead, y left, z up from her feet), for the
    // stride measurements that set her cycles' ground speeds)
    if (static const bool s_fFeet = std::getenv("SLY2N_PCCHARFEET") != nullptr; s_fFeet && s_pup.pasega)
    {
        const glm::mat4 inv = glm::inverse(mat);
        std::printf("pc feet: aseg %d t %.3f", s_pup.pasegCur ? s_pup.pasegCur->oid : -1, s_pup.pasega->t);
        for (size_t i = 0; i < proot->axf.size(); ++i)
        {
            const glm::vec3 v = glm::vec3(inv * proot->axf[i]->matWorld[3]);
            std::printf(" | %zu %.1f %.1f %.1f", i, v.x, v.y, v.z);
        }
        std::printf("\n");
    }
    // a guard's attack: its hits and shots at their times in the animation (pcguard.cpp)
    if (fMoveset && FGuardDef(def)) UpdatePcGuardAttack(psw, paloPlayer);
    // her shot thrown at its time in the animation (her hand's muzzle point where the pose put it)
    // Recognize both normal (13212) and Y-aimed (13214) shot animations.
    // Use the original clip as a fallback if 13214 is absent in this model.
    ASEG* pasegShot = s_fShotAimed ? PasegOf(c_oidCarmAimedShot) : nullptr;
    if (!pasegShot && def.oidAttack >= 0) pasegShot = PasegOf(def.oidAttack);
    if (fMoveset && !FGuardDef(def) && s_fShotPending && pasegShot &&
        ((s_pup.pasega && s_pup.pasegCur == pasegShot && s_pup.pasega->t >= def.tShot) ||
         (s_pup.pasegaUpper && s_pup.pasegUpper == pasegShot && s_pup.pasegaUpper->t >= def.tShot)))
    {
        s_fShotPending = false;
        ThrowShot(psw, paloPlayer);
    }
    // (the upper body's shot over: its records back to the locomotion)
    if (s_pup.pasegaUpper && s_pup.pasegaUpper->t >= PasegdOf(s_pup.pasegaUpper->paseg)->tMax) StopPuppetUpper();
    if (s_pup.pasegaHurt && s_pup.pasegaHurt->t >= PasegdOf(s_pup.pasegaHurt->paseg)->tMax) StopPuppetHurt();
}

// ------------------------------------------------------------ Sly's outfit
struct SLYSWAP
{
    ALO* palo = nullptr;
    std::shared_ptr<GLOBSET> pglobsetOrig;
    std::vector<std::vector<GLOBBONEBIND>> aabindOrig;
    bool fBound = false;
};
std::vector<SLYSWAP> s_aswap;
uint32_t s_serialSwap = 0;

void RestoreSlyOutfit(SW* psw)
{
    if (psw && psw->serial == s_serialSwap)
        for (SLYSWAP& w : s_aswap)
        {
            w.palo->pglobset = w.pglobsetOrig;
            if (w.fBound) SetAloBoneBindings(w.palo, w.aabindOrig);
        }
    s_aswap.clear();
    s_fSceneRebuild = true;
}

// The model's mesh put on each of the world's Slys (the main object only: his parts' meshes, the cane's and the rest,
// are the same in every world): a copy of its glob set with the outfit's loaded group flags, and its rest-pose bone
// bindings re-pointed at the same records of the Sly it goes on.
void ApplySlyOutfit(SW* psw, int idef)
{
    const PCCHARDEF& def = Adef()[idef];
    ALO* pmodel = PaloFindModel(def.iwrec, def.oid);
    if (!pmodel || !pmodel->pglobset) return;
    s_serialSwap = psw->serial;
    const auto* paabindModel = PaabindKept(pmodel);
    for (const auto& up : psw->aploAll)
    {
        if (!FCidDerivedFrom(up->Cid(), S3CID(0x35))) continue;
        ALO* psly = static_cast<ALO*>(up.get());
        // the bones by object and record index: the same skeleton (the same parts, the same records) is required
        std::vector<std::vector<GLOBBONEBIND>> aabind;
        bool fOk = true;
        if (paabindModel)
        {
            aabind = *paabindModel;
            for (auto& abind : aabind)
                for (GLOBBONEBIND& b : abind)
                {
                    if (!b.pxfBone || !fOk) continue;
                    const ALO* pboneSrc = b.pxfBone->palo;
                    ALO* pboneDst = nullptr;
                    if (pboneSrc == pmodel) pboneDst = psly;
                    else if (pboneSrc && FLoInParentChain(pboneSrc, pmodel))
                        for (const auto& plo : psw->aploAll)
                            if (plo->oid == pboneSrc->oid && FCidDerivedFrom(plo->Cid(), S3CID(0x30)) && FLoInParentChain(plo.get(), psly))
                            {
                                pboneDst = static_cast<ALO*>(plo.get());
                                break;
                            }
                    int ixf = -1;
                    if (pboneSrc)
                        for (size_t i = 0; i < pboneSrc->axf.size(); ++i)
                            if (pboneSrc->axf[i].get() == b.pxfBone) ixf = int(i);
                    if (!pboneDst || ixf < 0 || pboneDst->axf.size() != pboneSrc->axf.size()) fOk = false;
                    else b.pxfBone = pboneDst->axf[size_t(ixf)].get();
                }
        }
        if (!fOk)
        {
            std::printf("pc character: Sly %d: the outfit's skeleton differs, not changed\n", psly->oid);
            continue;
        }
        SLYSWAP w;
        w.palo = psly;
        w.pglobsetOrig = psly->pglobset;
        if (const auto* p = PaabindOfAlo(psly)) { w.aabindOrig = *p; w.fBound = true; }
        // (the loaded flags: the object's own run-time flags, which its animations set, still win)
        auto pglobset = std::make_shared<GLOBSET>(*pmodel->pglobset);
        for (GLOB& g : pglobset->aglob)
        {
            g.pgl = nullptr;
            for (SUBGLOB& sg : g.asubglob) sg.pgpu = nullptr;
            for (const int* p = def.an0Show; *p != -1; ++p) if (g.n0 == *p) g.grfGroup &= ~0x800u;
            for (const int* p = def.an0Hide; *p != -1; ++p) if (g.n0 == *p) g.grfGroup |= 0x800u;
        }
        pglobset->palo = psly;
        if (FPrint())
        {
            std::printf("pc character: Sly %d: %zu groups -> %zu\n", psly->oid, w.pglobsetOrig ? w.pglobsetOrig->aglob.size() : 0,
                        pglobset->aglob.size());
            if (w.pglobsetOrig)
                for (const GLOB& g : w.pglobsetOrig->aglob)
                    std::printf("  own n0 %d shown %d bones %zu vtx %zu\n", g.n0, !(g.grfGroup & 0x800), g.abone.size(), g.avtx.size());
            for (const GLOB& g : pglobset->aglob)
                std::printf("  outfit n0 %d shown %d bones %zu vtx %zu\n", g.n0, !(g.grfGroup & 0x800), g.abone.size(), g.avtx.size());
        }
        psly->pglobset = pglobset;
        if (paabindModel) SetAloBoneBindings(psly, aabind);
        s_aswap.push_back(std::move(w));
    }
    s_fSceneRebuild = true;
}

// ------------------------------------------------------------ her shot's projectiles
// Three copies of her world's projectile template in the running world (out of it until thrown): made with the world's
// load (before its start) or, chosen while it runs, at once (started then: pcloader.h PloPcCloneIntoWorld).
void MakeShots(SW* psw, int idef)
{
    s_apaloShot.clear();
    s_serialShot = 0;
    if (!psw || idef < 0 || Adef()[idef].oidProj < 0) return;
    LO* ptmpl = PloKeptFind(Adef()[idef].iwrec, Adef()[idef].oidProj, S3CID(0x4F));
    if (!ptmpl) return;
    for (int i = 0; i < c_cShot; ++i)
    {
        LO* plo = PloPcCloneIntoWorld(psw, ptmpl, false);
        if (plo && FCidDerivedFrom(plo->Cid(), S3CID(0x30))) s_apaloShot.push_back(static_cast<ALO*>(plo));
    }
    s_serialShot = psw->serial;
    if (FPrint()) std::printf("pc character: %zu shots of %d made in the world\n", s_apaloShot.size(), ptmpl->oid);
}

bool FShotsHere(SW* psw) { return psw && !s_apaloShot.empty() && s_serialShot == psw->serial; }

// a guard's projectiles and effects in the running world (pcguard.cpp), unless made there already
void MakeGuardShots(SW* psw, int idef)
{
    if (!psw || idef < 0 || FPcGuardProjReady(psw, Adef()[idef])) return;
    PcGuardOnWorldLoaded(psw, &Adef()[idef], PswKeptOf(idef), PaloFindModel(Adef()[idef].iwrec, Adef()[idef].oid));
}

// The choices waiting for their kept world, applied once it is ready (the running world unchanged meanwhile).
void ApplyWanted(SW* psw)
{
    if (s_idefPuppetWant >= 0)
    {
        const PCKWS k = PckwsKeptWorld(Adef()[s_idefPuppetWant].iwrec);
        if (k == PCKWS_Failed)
        {
            if (FTsaoLabDef(s_idefPuppetWant)) s_lab.status="Tsao: source world load failed";
            if (FLegacyCarm(s_idefPuppetWant)) s_pchzLegacyStatus = "Model world load failed";
            s_idefPuppetWant = -2;
        }
        else if (k == PCKWS_Ready)
        {
            const int idef = s_idefPuppetWant;
            s_idefPuppetWant = -2;
            if (FGuardDef(Adef()[idef])) MakeGuardShots(psw, idef);
            else if (!FLegacyCarm(idef) && Adef()[idef].oidProj >= 0 && !FShotsHere(psw)) MakeShots(psw, idef);
            if (FBeginPuppet(idef))
            {
                s_idefPuppet = idef;
                if (FLegacyCarm(idef) && !s_lab.active && Adef()[idef].oidProj >= 0) MakeShots(psw, idef);
                if (FLegacyCarm(idef)) s_pchzLegacyStatus = "Active";
                s_fSceneRebuild = true;
                std::printf("pc character: playing as %s\n", Adef()[idef].pchzName);
            }
            else std::printf("pc character: %s: the model was not found\n", Adef()[idef].pchzName);
        }
    }
    if (s_idefSlyWant >= 0)
    {
        const PCKWS k = PckwsKeptWorld(Adef()[s_idefSlyWant].iwrec);
        if (k == PCKWS_Failed) s_idefSlyWant = -2;
        else if (k == PCKWS_Ready)
        {
            s_idefSly = s_idefSlyWant;
            s_idefSlyWant = -2;
            ApplySlyOutfit(psw, s_idefSly);
        }
    }
}
}  // namespace


// ------------------------------------------------------------ Carmelita's moveset (the hooks)
bool FPcCarmMovesetOn() { return s_fMoveset; }
void SetPcCarmMoveset(bool f)
{
    if (!f)
    {
        RestoreCarmHealth();
        ResetCarmCtx();
        StopPuppetHurt();
        s_pup.fDamagePending = false;
        s_pup.fHealthPrev = false;
    }
    s_fMoveset = f;
}

// Narrow eligibility: all three playable Carmelita variants only. Never the
// real NPC, another character, a stale puppet or an inactive world.
bool FPcCarmFluidDamage(const LO* plo)
{
    return FMovesetPlayer(plo) && FLegacyCarm(s_pup.idef) &&
           s_pup.idef == s_idefPuppet && PloPoCurrent(g_psw) == plo;
}

void NotifyPcCarmHealthLoss(const LO* plo)
{
    if (FPcCarmFluidDamage(plo))
        s_pup.fDamagePending = true;
}
bool FPcCarm(const LO* plo) { return s_idefPuppet >= 0 && FMovesetPlayer(plo); }
float PcCarmMoveScale(float sGait, float uJoy, bool fR1)
{
    if (s_idefPuppet < 0) return 1.0f;
    const PCCHARDEF& def = Adef()[s_idefPuppet];
    if (FGuardDef(def)) return PcGuardRunScale(def, fR1);
    // (a scripted move, the pad at rest (a world's walk-in, a cutscene's): Sly's own speed, so it ends where it should)
    if (g_joyps2.uDeflect < 0.1f || sGait < 1.0f) return 1.0f;
    // As Sly's gait (its speed by the stick: a slight push creeps, a full one runs): her walk's speed by the stick (a
    // slight push a slow walk, at least c_uSlowWalk of it; a full push her walk); R1 held: Sly's own R1 run by the stick
    // (round 3: the gang's running speed, c_sRunSly; never slower than her walk at that push). Her animation follows the
    // speed (StepPuppet: the walk slowed down, her run cycle at the speed's share of its 600 / s).
    const float u = std::clamp(uJoy, 0.0f, 1.0f);
    const float sWalk = def.sWalk * std::max(u, c_uSlowWalk);
    const float sRun = FLegacyCarm(s_idefPuppet) ? 600.0f : c_sRunSly;
    const float s = fR1 ? std::max(sRun * u, sWalk) : sWalk;
    if (FPrint() && fR1 && g_iframeMain % 60 == 0) std::printf("pc character: run: Sly's gait %.0f at %.2f -> %.0f\n", sGait, u, s);
    return s / sGait;
}
bool FPcGuardMoves() { return s_idefPuppet >= 0 && FGuardDef(Adef()[s_idefPuppet]); }
bool FPcCarmCanJump() { return !FPcGuardMoves() || PcGuardJumpHeight(Adef()[s_idefPuppet]) > 0.0f; }
bool FPcCarmCircle(ALO* palo)
{
    if (!FPcCarm(palo)) return false;
    if (!FPcGuardMoves()) return true;   // (Carmelita: her high jump)
    if (s_pup.dtAttack <= 0.0f) PcGuardAttack(palo, 1);
    return false;
}
bool FPcCarmShooting() { return s_idefPuppet >= 0 && s_pup.dtAttack > 0.0f; }

bool FPcCarmDoubleJump(const LO* plo) { return FPcCarm(plo) && !FPcGuardMoves(); }

namespace {
// Separate horizontal reach, descent depth and flight time. The old
// lowest ground probe ended at -1150, even when a lower floor was on screen.
constexpr float kCarmCtxMaxDrop=5000.f,kCarmCtxDeepDrop=1150.f;
constexpr float kCarmCtxSpan=1600.f,kCarmCtxDeepFlight=7.f;
constexpr float kCarmEnhancedJumpGravity=2275.f;
std::string s_carmEnhancedScan="Hold Circle to scan";
enum class CarmCtxReject { Footing, Gravity, Range, Arc, Valid };
// The short probes overlap by 110 units, so a floor at a band boundary
// can still be found. The landing-depth cap is checked separately.
template<class Probe> void CarmCtxDeepBands(Probe probe){
    for(float h=-1100.f;h>=-4600.f;h-=700.f)probe(h);
}
bool CarmCtxEnabled(ALO* p) {
    return p && (FCarmEnhancedPlayer3(p) || (FPcCarm(p) && FLegacyCarm(s_pup.idef) && !FPcGuardMoves())) &&
        (!split3::FActive() || (split3::FFreeRoam() && FCarmEnhancedPlayer3(p))) && !g_transition.fPending && !std::getenv("SLY2N_CARMCTXOFF");
}
bool CarmCtxHasFloor(ALO* p) {
    if(FCarmEnhancedPlayer3(p))
        if(const GUARD* pg=PguardFromLo(p))return FGuardFloor(pg);
    const STEP* st=PstepFromLo(p);return st&&st->pxpFloor;
}
glm::vec3 CarmCtxFeet(ALO* p) {
    // The native guard's probe, not the legacy Sly STEP's local base.
    if(FCarmEnhancedPlayer3(p))
        if(const GUARD* pg=PguardFromLo(p)){
            glm::vec3 q=PosGuardProbe(pg);
            if(FGuardFloor(pg)){
                const float floor=St(pg).posFloor.z;
                if(std::isfinite(floor)&&std::abs(q.z-floor)<220.f)q.z=floor;
                glm::vec3 hit=q;
                if(FDropOnGround(&hit,70.f,-100.f,false))q.z=hit.z;
            }
            return q;
        }
    const STEP* st=PstepFromLo(p); const XF* xf=PxfPos(p);
    const glm::mat4 m=xf?xf->matWorld:MatWorldOfAlo(p);
    return glm::vec3(m*glm::vec4(st?glm::vec3(st->vecBase):glm::vec3(0.f),1.f));
}
bool CarmCtxWet(const glm::vec3& q) {
    const glm::vec3 a=q+glm::vec3(0,0,3), b=q+glm::vec3(0,0,75);
    for(OXA* ox:g_physw.apoxaActive) {
        if(!ox||!ox->pso||ox->pso->Cid()!=S3CID(0x59)||q.x<ox->posMin.x||q.x>ox->posMax.x||q.y<ox->posMin.y||q.y>ox->posMax.y||b.z<ox->posMin.z||a.z>ox->posMax.z)continue;
        for(SOE* e:ox->apsoe){if(!e||e->f50)continue;LSG hits[8];if(ClipSegmentEntry(e,a,b,8,hits)>0)return true;}
    } return false;
}
bool CarmCtxClear(const glm::vec3& a,const glm::vec3& b,const LO* source=nullptr,const LO* target=nullptr) {
    const glm::vec3 mn=glm::min(a,b),mx=glm::max(a,b);
    std::vector<SOE*> blockers;
    for(OXA* ox:g_physw.apoxaActive) {
        if(!ox||(ox->grf&4)||mx.x<ox->posMin.x||ox->posMax.x<mn.x||mx.y<ox->posMin.y||ox->posMax.y<mn.y||mx.z<ox->posMin.z||ox->posMax.z<mn.z)continue;
        for(SOE* e:ox->apsoe) {
            if(!e||e->f48||!e->palo)continue;
            if((source&&FLoInParentChain(e->palo,source))||(target&&FLoInParentChain(e->palo,target)))continue;
            bool actor=false; for(const LO* par=e->palo;par;par=par->paloParent)if(FCidDerivedFrom(par->Cid(),S3CID(0x33))){actor=true;break;}
            if(!actor){if(blockers.size()>=256)return false;blockers.push_back(e);}
        }
    } LSG hit; return blockers.empty()||!PsoeHitTestLineObjects(0,a,b,blockers,&hit);
}
bool CarmCtxFooting(glm::vec3& q) {
    const float z=q.z;
    if(!FDropOnGround(&q,60.f,-80.f,false)||std::abs(q.z-z)>80.f||CarmCtxWet(q))return false;
    if(!CarmCtxClear(q+glm::vec3(0,0,12),q+glm::vec3(0,0,155)))return false;
    int support=0;
    for(const glm::vec2 off:{glm::vec2(24,0),glm::vec2(-24,0),glm::vec2(0,24),glm::vec2(0,-24)}) {
        glm::vec3 a=q+glm::vec3(off,0); if(FDropOnGround(&a,35.f,-40.f,false)&&std::abs(a.z-q.z)<32.f&&!CarmCtxWet(a))++support;
    } return support>=3;
}
bool CarmCtxArc(const glm::vec3& from,const glm::vec3& vel,float g,float t) {
    const glm::vec2 v(vel); const float speed=glm::length(v);
    const glm::vec2 side=speed>1.f?glm::vec2(-v.y,v.x)/speed:glm::vec2(1,0);
    glm::vec3 last=from; const int n=std::clamp(int(std::ceil(t/0.085f)),10,96);
    for(int i=1;i<=n;++i){
        const float u=t*float(i)/float(n);const glm::vec3 q=from+vel*u-glm::vec3(0,0,0.5f*g*u*u);
        for(float z:{18.f,80.f,150.f})if(!CarmCtxClear(last+glm::vec3(0,0,z),q+glm::vec3(0,0,z)))return false;
        for(float w:{-38.f,38.f}){const glm::vec3 off(side*w,80);if(!CarmCtxClear(last+off,q+off))return false;}
        if(CarmCtxWet(q))return false; last=q;
    }return true;
}
bool CarmCtxSolve(ALO* p,const glm::vec3& from,glm::vec3 goal,CARMCTXPLAN& plan,CarmCtxReject* why=nullptr) {
    auto reject=[&](CarmCtxReject r){if(why)*why=r;return false;};
    if(!CarmCtxFooting(goal))return reject(CarmCtxReject::Footing);
    const SOST* ps=Psost(p);
    // Grounded native K2 jobs can have zero gravity. Plan with the exact
    // gravity the native high-jump job will install, including debug scale.
    const float g=FCarmEnhancedPlayer3(p)?kCarmEnhancedJumpGravity*GDebugGravityOf(p):(ps?-ps->dvGravity.z:0.f);
    if(!ps||!std::isfinite(g)||g<=1.f)return reject(CarmCtxReject::Gravity);
    const glm::vec3 d=goal-from;const float span=glm::length(glm::vec2(d));
    if(!std::isfinite(span)||!std::isfinite(d.z)||span>kCarmCtxSpan||d.z<-kCarmCtxMaxDrop||glm::length(d)<120.f)return reject(CarmCtxReject::Range);
    const bool deep=d.z<-kCarmCtxDeepDrop;
    // Prefer a small takeoff for deep descents; use the existing higher
    // arcs as alternatives when clearance around the roof lip requires it.
    for(float margin:{35.f,80.f,160.f,300.f,500.f}){
        if(!deep&&margin<80.f)continue;
        const float vz=std::sqrt(2.f*g*(std::max(0.f,d.z)+margin));
        const float t=std::max((vz+std::sqrt(std::max(0.f,vz*vz-2.f*g*d.z)))/g,span/600.f);
        if(!std::isfinite(t)||t<0.25f||t>(deep?kCarmCtxDeepFlight:5.f))continue;
        const glm::vec3 v(d.x/t,d.y/t,d.z/t+0.5f*g*t);
        if(CarmCtxArc(from,v,g,t)){plan={goal,v,t};if(why)*why=CarmCtxReject::Valid;return true;}
    }return reject(CarmCtxReject::Arc);
}
void CarmCtxFind(ALO* p) {
    const glm::vec3 from=CarmCtxFeet(p); const glm::vec2 dir(std::cos(s_carmCtx.heading),std::sin(s_carmCtx.heading));
    const float desired=220.f+980.f*std::clamp(s_carmCtx.magnitude,0.f,1.f);
    struct Candidate{glm::vec3 goal;float cost;};std::vector<Candidate> candidates;
    int sampled=0,offscreen=0,range=0;int reasons[5]{};
    auto add=[&](glm::vec3 q,bool native){
        ++sampled;const glm::vec3 d=q-from;const float span=glm::length(glm::vec2(d));
        if(!std::isfinite(span)||!std::isfinite(d.z)||span<90.f||span>kCarmCtxSpan||d.z<-kCarmCtxMaxDrop||(std::abs(d.z)<65.f&&span<260.f)){++range;return;}
        const float dot=glm::dot(glm::vec2(d)/span,dir); if(dot<0.78f){++range;return;}
        const glm::vec3 sc=ConvertCmWorldToScreen(&g_cm,q+glm::vec3(0,0,15));
        if(!std::isfinite(sc.x)||!std::isfinite(sc.y)||!std::isfinite(sc.z)||sc.z<=1.f||std::abs(sc.x)>0.96f||std::abs(sc.y)>0.96f){++offscreen;return;}
        // Aiming the camera down should make an on-screen lower target
        // competitive with a roof closer in horizontal distance.
        float cost=2.6f*(1.f-dot)+std::abs(span-desired)/950.f+
            1.35f*std::abs(sc.y-0.18f)+0.18f*std::abs(sc.x)-(native?0.24f:0.f);
        if(s_carmCtx.valid&&glm::length(q-s_carmCtx.plan.goal)<75.f)cost-=0.16f;
        for(auto& c:candidates)if(glm::length(q-c.goal)<55.f){if(cost<c.cost)c={q,cost};return;}
        candidates.push_back({q,cost});
    };
    // Use the first reachable landing of a native link; no automatic multi-hop or attachment traversal.
    if(NAVREGION* region=PregionAt(from,false))for(NAVLINK* link:AplinkWorld()){
        if(!link||!link->fResolved||link->kind!=1||link->pregionBegin!=region||link->agoal.size()<2||glm::length(link->posBegin-from)>210.f)continue;
        const auto& goal=link->agoal[1];
        if(goal.plo&&(FIsLoDerivedFrom(goal.plo,S3CID(0xB))||FIsLoDerivedFrom(goal.plo,S3CID(0xD))||FIsLoDerivedFrom(goal.plo,S3CID(0x13))||FIsLoDerivedFrom(goal.plo,S3CID(0x27))))continue;
        glm::vec3 q=PosGoal(goal,link->posBegin);if(FDropOnGround(&q,100.f,-150.f,false))add(q,true);
    }
    // Physical surfaces need not have an authored NAVLINK. Sample separate height bands.
    for(float angle:{0.f,-0.23f,0.23f})for(float r:{std::max(120.f,desired-170.f),desired,std::min(1450.f,desired+210.f)}){
        const glm::vec2 v(std::cos(s_carmCtx.heading+angle),std::sin(s_carmCtx.heading+angle));
        for(float h:{-400.f,200.f,750.f,1500.f,2300.f}){
            glm::vec3 q=from+glm::vec3(v*r,h);
            if(FDropOnGround(&q,60.f,-750.f,false))add(q,false);
        }
    }
    // Search below the old -1150 limit independently of the upward/near
    // floor query. Short horizontal radii are important on tall buildings:
    // the destination can be almost beneath the current edge.
    const float nearRadius=std::max(120.f,std::min(200.f,desired-220.f));
    const float radii[]={nearRadius,350.f,std::max(120.f,desired-170.f),desired,std::min(1450.f,desired+210.f)};
    for(float angle:{0.f,-0.23f,0.23f}){
        const glm::vec2 v(std::cos(s_carmCtx.heading+angle),std::sin(s_carmCtx.heading+angle));
        for(size_t i=0;i<sizeof(radii)/sizeof(radii[0]);++i){
            bool duplicate=false;for(size_t j=0;j<i;++j)if(std::abs(radii[i]-radii[j])<65.f)duplicate=true;
            if(duplicate)continue;
            CarmCtxDeepBands([&](float h){
                glm::vec3 q=from+glm::vec3(v*radii[i],h);
                if(FDropOnGround(&q,60.f,-750.f,false)&&q.z<=from.z-kCarmCtxDeepDrop+60.f)add(q,false);
            });
        }
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.cost<b.cost;});
    s_carmCtx.valid=false;
    // Keep an explicit deep-candidate budget if the first few nearer roofs
    // fail footing or arc checks. Never accept a landing based on depth alone.
    size_t i=0;int testedDeep=0;
    auto tryCandidate=[&](const Candidate& c){
        if(c.goal.z<from.z-kCarmCtxDeepDrop)++testedDeep;
        CARMCTXPLAN plan;
        CarmCtxReject why=CarmCtxReject::Valid;
        const bool ok=CarmCtxSolve(p,from,c.goal,plan,&why);++reasons[int(why)];
        if(!ok)return false;
        s_carmCtx.plan=plan;s_carmCtx.valid=true;return true;
    };
    for(;i<candidates.size()&&i<6;++i)if(tryCandidate(candidates[i]))break;
    if(!s_carmCtx.valid)for(;i<candidates.size()&&testedDeep<4;++i){
        if(candidates[i].goal.z<from.z-kCarmCtxDeepDrop&&tryCandidate(candidates[i]))break;
    }
    if(FCarmEnhancedPlayer3(p)){
        char buf[192];
        std::snprintf(buf,sizeof(buf),"%s | F%d V%zu O%d R%d S%d G%d A%d",
            s_carmCtx.valid?"GREEN":"RED",sampled,candidates.size(),offscreen,range+reasons[int(CarmCtxReject::Range)],
            reasons[int(CarmCtxReject::Footing)],reasons[int(CarmCtxReject::Gravity)],reasons[int(CarmCtxReject::Arc)]);
        if(s_carmEnhancedScan!=buf){s_carmEnhancedScan=buf;std::printf("enhanced carm jump: %s\n",buf);}
    }
    if(std::getenv("SLY2N_CARMCTXDEBUG"))
        std::printf("Carmelita: contextual scan %zu candidates, %d deep tested, %s (dz %.0f)\n",
            candidates.size(),testedDeep,s_carmCtx.valid?"selected":"no safe target",s_carmCtx.valid?s_carmCtx.plan.goal.z-from.z:0.f);
}
} // namespace
// Stateless reusable planner: shares only geometric tests, not Carmelita's selection.
bool FPlanGuestJump3(const glm::vec3& from,glm::vec3* goal,glm::vec3* velocity,float* duration,float gravity){
    if(!goal||!velocity||!duration||gravity<=1.f||!std::isfinite(gravity))return false;
    glm::vec3 q=*goal;
    if(!CarmCtxFooting(q))return false;
    const glm::vec3 delta=q-from;
    const float span=glm::length(glm::vec2(delta));
    if(!std::isfinite(span)||span<120.f||span>2000.f||delta.z>1500.f||delta.z< -650.f)return false;
    // Keep the previous trajectory when feasible. Longer jumps may need more
    // horizontal speed to remain below the 2000-unit apex.
    for(float maxHorizontalSpeed:{600.f,1100.f})
    for(float margin:{100.f,200.f,350.f}){
        const float vz=std::sqrt(2.f*gravity*(std::max(0.f,delta.z)+margin));
        const float t=std::max((vz+std::sqrt(std::max(0.f,vz*vz-2.f*gravity*delta.z)))/gravity,span/maxHorizontalSpeed);
        if(t<0.25f||t>3.5f||!std::isfinite(t))continue;
        const glm::vec3 v(delta.x/t,delta.y/t,delta.z/t+0.5f*gravity*t);
        if(v.z<=0.f||v.z*v.z/(2.f*gravity)>2000.f||!CarmCtxArc(from,v,gravity,t))continue;
        *goal=q;*velocity=v;*duration=t;return true;
    }
    return false;
}
bool FGuestWet3(const glm::vec3& q){return CarmCtxWet(q);}
bool FGuestFooting3(glm::vec3* q){return q&&CarmCtxFooting(*q);}
bool FGuestClearLine3(const glm::vec3& a,const glm::vec3& b){return CarmCtxClear(a,b);}
bool FGuestCombatClear3(const glm::vec3& a,const glm::vec3& b,const LO* from,const LO* to){return CarmCtxClear(a,b,from,to);}
const char* PchzCarmEnhancedJumpScan3(){return s_carmEnhancedScan.c_str();}
bool FPcCarmContextSelecting(const ALO* p) { return CarmCtxSame(p)&&(s_carmCtx.selecting||s_carmCtx.preparing||s_carmCtx.armed); }
float TcarmEnhancedFlight3(const ALO* p){return CarmCtxSame(p)&&s_carmCtx.flight?s_carmCtx.plan.duration:0.f;}
bool FPcCarmContextFlight(const ALO* p) { return CarmCtxSame(p)&&s_carmCtx.flight; }
void PcCarmContextFrame(ALO* p,int state) {
    if(!s_carmCtx.player)return;
    if(FCarmEnhancedPlayer3(s_carmCtx.player)&&p!=s_carmCtx.player)return;
    const bool ground=state==jts::Stand||state==jts::Run||state==jts::Walk||state==jts::Sneak;
    if(!CarmCtxSame(p)||!CarmCtxEnabled(p)||g_iframeMain-s_carmCtx.frame>2||
       ((s_carmCtx.selecting||s_carmCtx.preparing||s_carmCtx.armed)&&!ground)||(s_carmCtx.flight&&state!=jts::Jump)) {ResetCarmCtx();return;}
    s_carmCtx.frame=g_iframeMain;
}
bool PcCarmContextBegin(ALO* p) {
    if(!CarmCtxEnabled(p)||(!FCarmEnhancedPlayer3(p)&&(FPcCarmShooting()||s_pup.dtHurt>0.f))){
        if(p && FCarmEnhancedPlayer3(p)) s_carmEnhancedScan="RED | contextual selection unavailable";
        return false;
    }
    if(!CarmCtxHasFloor(p)){
        if(FCarmEnhancedPlayer3(p))s_carmEnhancedScan="RED | no native ground contact";
        return false;
    }
    if(FCarmEnhancedPlayer3(p))s_carmEnhancedScan="Scanning...";
    ResetCarmCtx();s_carmCtx.player=p;s_carmCtx.serial=g_psw->serial;s_carmCtx.frame=g_iframeMain;
    s_carmCtx.selecting=true;s_carmCtx.pressed=CarmCtxNow();s_carmCtx.heading=std::atan2(g_cm.mat[0].y,g_cm.mat[0].x);
    s_carmCtx.origin=CarmCtxFeet(p);s_fAim=s_fAimOn=false;return true;
}
// Returns 0: consumed/cancelled, 1: still selecting, 2: launch conventional/contextual high jump.
int NPcCarmContextPoll(ALO* p,bool held,bool cancel,float u,float rad) {
    if(!FPcCarmContextSelecting(p))return 0;
    s_carmCtx.frame=g_iframeMain;
    if(cancel||!CarmCtxHasFloor(p)||(!FCarmEnhancedPlayer3(p)&&(FPcCarmShooting()||s_pup.dtHurt>0.f))){ResetCarmCtx();return 0;}
    if(s_carmCtx.armed)return 2;
    if(s_carmCtx.preparing){
        // Wait for the same clip's takeoff marker. Never launch if hurt, cancelled or the animation failed.
        if(s_pup.highPhase!=1||!s_pup.pasega||s_pup.dtHurt>0.f||g_clock.t-s_pup.highStarted>2.f){ResetCarmCtx();return 0;}
        if(s_pup.pasega->t+0.001f<s_pup.highTakeoff)return 1;
        CARMCTXPLAN plan;
        if(!CarmCtxSolve(p,CarmCtxFeet(p),s_carmCtx.plan.goal,plan)){ResetCarmCtx();return 0;}
        s_carmCtx.plan=plan;s_carmCtx.preparing=false;s_carmCtx.armed=true;return 2;
    }
    const double now=CarmCtxNow(), elapsed=now-s_carmCtx.pressed;
    if(held){
        if(u>0.20f){s_carmCtx.heading=rad;s_carmCtx.magnitude=u;}
        bool onscreen=false;
        if(s_carmCtx.valid){
            const glm::vec3 q=ConvertCmWorldToScreen(&g_cm,s_carmCtx.plan.goal+glm::vec3(0,0,15));
            onscreen=q.z>1.f&&std::abs(q.x)<0.98f&&std::abs(q.y)<0.98f;
        }
        if(elapsed>=0.18&&now>=s_carmCtx.nextProbe&&(u>0.20f||!onscreen)){
            s_carmCtx.nextProbe=now+0.30;CarmCtxFind(p);
        }
        return 1;
    }
    s_carmCtx.selecting=false;
    if(elapsed<0.18){ResetCarmCtx();return 2;}
    CARMCTXPLAN plan;
    if(!s_carmCtx.valid){if(FCarmEnhancedPlayer3(p))s_carmEnhancedScan="RED | no valid landing";ResetCarmCtx();return 0;}
    const glm::vec3 screen=ConvertCmWorldToScreen(&g_cm,s_carmCtx.plan.goal+glm::vec3(0,0,12));
    if(screen.z<=1.f||std::abs(screen.x)>=0.98f||std::abs(screen.y)>=0.98f||!CarmCtxSolve(p,CarmCtxFeet(p),s_carmCtx.plan.goal,plan)){ResetCarmCtx();return 0;}
    s_carmCtx.plan=plan;
    if(FCarmEnhancedPlayer3(p)){
        // Enhanced has a native job/animation. Do not start the puppet's visual windup.
        s_carmCtx.armed=true;return 2;
    }
    if(!BeginCarmHighVisual()){
        s_carmCtx.armed=true; // native clip lacks old markers: use the validated arc without legacy visual preparation
        return 2;
    }
    s_carmCtx.preparing=true;
    if(glm::length(glm::vec2(plan.vel))>1.f)SetStepPhysHeading(p,std::atan2(plan.vel.y,plan.vel.x));
    return 1;
}
// These hooks are called from the PC debug pause branch, outside UpdateSw.
bool FPcCarmContextHoldReady() {
    if(!s_carmCtx.selecting||!CarmCtxSame(s_carmCtx.player)||!g_psw||
       (!FCarmEnhancedPlayer3(s_carmCtx.player)&&(PloPoCurrent(g_psw)!=s_carmCtx.player||!FMovesetLive()))) return false;
    const ALO* p=s_carmCtx.player;
    return p->fInWorld&&!p->fRemoved&&CarmCtxNow()-s_carmCtx.pressed>=0.18;
}
void PcCarmContextCancelSelection() {
    if(s_carmCtx.selecting||s_carmCtx.preparing||s_carmCtx.armed) ResetCarmCtx();
}
void PcCarmContextPausedStep(bool held,bool cancel,float x,float y) {
    if(!FPcCarmContextHoldReady()) { PcCarmContextCancelSelection(); return; }
    ALO* p=s_carmCtx.player;
    s_carmCtx.frame=g_iframeMain;
    // Same camera-relative left-stick convention as the player controller.
    const float u=std::min(1.f,std::hypot(x,y));
    const float cam=std::atan2(g_cm.mat[0].y,g_cm.mat[0].x);
    const float rad=std::atan2(y,x)+cam-1.57079632679f;
    // Release starts only the normal preparation. The simulation owns the takeoff.
    // At this point the hold threshold has already been crossed, so no tap jump is possible.
    NPcCarmContextPoll(p,held,cancel,u,rad);
}
bool PcCarmContextMotion(ALO* p) {
    if(!FPcCarmContextFlight(p))return false;
    const float elapsed=g_clock.t-s_carmCtx.started;const STEP* st=PstepFromLo(p);
    glm::vec3 v=VelAloPos(p);const glm::vec3 feet=CarmCtxFeet(p);
    if(!CarmCtxEnabled(p)||(!st&&!FCarmEnhancedPlayer3(p))||elapsed<0.f||elapsed>s_carmCtx.plan.duration+0.45f||
       (elapsed>(FCarmEnhancedPlayer3(p)?0.35f:0.22f)&&CarmCtxHasFloor(p)&&v.z<=(FCarmEnhancedPlayer3(p)?0.f:100.f))){ResetCarmCtx();return false;}
    // Gravity and vertical collisions remain native. Small horizontal corrections compensate for air drag.
    const glm::vec2 expected=glm::vec2(s_carmCtx.origin+s_carmCtx.plan.vel*elapsed);
    if(!FCarmEnhancedPlayer3(p)&&elapsed>0.35f&&glm::length(glm::vec2(feet)-expected)>160.f){ResetCarmCtx();return false;}
    const float remaining=std::max(0.15f,s_carmCtx.plan.duration-elapsed);
    glm::vec2 wanted=glm::vec2(s_carmCtx.plan.goal-feet)/remaining;
    const float speed=glm::length(wanted);if(speed>650.f)wanted*=650.f/speed;
    glm::vec2 change=wanted-glm::vec2(v);const float len=glm::length(change);const float maxChange=1800.f*std::clamp(g_clock.dt,0.f,0.05f);
    if(len>maxChange&&len>0.f)change*=maxChange/len;
    // Use the same bounded horizontal correction as Legacy for both hosts.
    v.x+=change.x;v.y+=change.y;SetAloVelocityTo(p,v);
    return true;
}

bool FPcCarmEnhancedContextArmed(const ALO* p) {
    return FCarmEnhancedPlayer3(p)&&CarmCtxSame(p)&&s_carmCtx.armed;
}
bool PcCarmEnhancedContextLaunch(ALO* p) {
    if(!FPcCarmEnhancedContextArmed(p))return false;
    // The native job has entered its high-jump state. Revalidate under its actual gravity.
    // Keep the solver's hit-tested arc and use the native controller for animation/contact.
    CARMCTXPLAN plan;
    const glm::vec3 origin=CarmCtxFeet(p);
    if(!CarmCtxSolve(p,origin,s_carmCtx.plan.goal,plan)){ResetCarmCtx();return false;}
    s_carmCtx.plan=plan;s_carmCtx.origin=origin;
    s_carmCtx.armed=false;s_carmCtx.flight=true;s_carmCtx.started=g_clock.t;
    s_carmCtx.frame=g_iframeMain;
    if(glm::length(glm::vec2(plan.vel))>1.f)SetStepPhysHeading(p,std::atan2(plan.vel.y,plan.vel.x));
    // The normal native jump state owns and restores gravity. If it did
    // not install the expected gravity, do not launch an invalid arc.
    const SOST* ps=Psost(p);
    const float expected=-kCarmEnhancedJumpGravity*GDebugGravityOf(p);
    if(!ps||!std::isfinite(ps->dvGravity.z)||std::abs(ps->dvGravity.z-expected)>1.f){
        s_carmEnhancedScan="RED | native launch gravity mismatch";
        ResetCarmCtx();return false;
    }
    SetAloVelocityTo(p,plan.vel);
    std::printf("enhanced carm: contextual jump %.2f sec to %.0f %.0f %.0f\n",plan.duration,plan.goal.x,plan.goal.y,plan.goal.z);
    return true;
}
void CancelPcCarmEnhancedContext(const LO* p) {
    if(p && s_carmCtx.player==p)ResetCarmCtx();
}
void PcCarmJumped(ALO* palo, bool fHigh, bool fDouble)
{
    if (!FPcCarm(palo)) return;
    const SOST* ps = Psost(palo);
    const float g = ps && ps->dvGravity.z < 0.0f ? -ps->dvGravity.z : 2000.0f;
    glm::vec3 v = VelAloPos(palo);
    const float h = FPcGuardMoves() ? PcGuardJumpHeight(Adef()[s_idefPuppet]) : fDouble ? c_hJumpDouble : fHigh ? c_hJumpHigh : c_hJump;
    v.z = std::sqrt(2.0f * g * h);
    if(fHigh&&!fDouble&&CarmCtxSame(palo)&&s_carmCtx.armed){
        s_carmCtx.armed=false;s_carmCtx.flight=true;s_carmCtx.started=g_clock.t;
        s_carmCtx.origin=CarmCtxFeet(palo);v=s_carmCtx.plan.vel;
        s_pup.highPhase=2;s_pup.highStarted=g_clock.t;s_pup.highDuration=s_carmCtx.plan.duration;s_pup.highLeftFloor=false;
        if(glm::length(glm::vec2(v))>1.f)SetStepPhysHeading(palo,std::atan2(v.y,v.x));
        std::printf("Carmelita: contextual jump %.2f s to %.0f %.0f %.0f\n",s_carmCtx.plan.duration,s_carmCtx.plan.goal.x,s_carmCtx.plan.goal.y,s_carmCtx.plan.goal.z);
    }else {ResetCarmCtx();s_pup.highPhase=0;}
    SetAloVelocityTo(palo, v);
    s_fJumpNew = true;
    s_fJumpHigh = fHigh;
    s_fJumpDouble = fDouble;
    s_pup.dtAttack = 0.0f;
    // (a jump from the ground leaves her aim mode, carm-4: the aim toggle's own way out of it; a fall keeps it)
    if (!fDouble) s_fAimOn = false;
    if (FPrint()) std::printf("pc character: %s, vz %.0f (gravity %.0f)\n", fDouble ? "double jump" : fHigh ? "high jump" : "jump", v.z, g);
}

void PcCarmFire(ALO* palo)
{
    if (!FPcCarm(palo) || s_pup.dtAttack > 0.0f || s_pup.pasegaUpper) return;
    if (FGuardDef(Adef()[s_pup.idef])) { PcGuardAttack(palo, 0); return; }   // (a guard: its primary attack)
    const PCCHARDEF& def = Adef()[s_pup.idef];
    if (FLegacyCarm(s_pup.idef) && (def.oidProj < 0 || !FShotsHere(g_psw))) { if (FPrint()) std::printf("legacy carm: native projectile unavailable\n"); return; }
    // Keep the original un-aimed attack. Only the Y/Triangle aim mode uses 13214.
    // Fall back to the original attack if this model does not contain 13214.
    s_fShotAimed = FAimLive();
    ASEG* p = s_fShotAimed ? PasegOf(c_oidCarmAimedShot) : nullptr;
    if (!p && def.oidAttack >= 0) p = PasegOf(def.oidAttack);
    if (!p) return;
    STEP* pstep = PstepFromLo(palo);
    s_radShot = pstep ? RadStepHeading(pstep) : 0.0f;
    // her aim mode: at the crosshair (its guard, else its point), facing as she is
    s_posShotAim = s_posAim;
    s_ploShotTarget = s_fShotAimed ? s_ploAimLock : PloShotTarget(g_psw, palo, s_radShot);
    // walking, running or strafing on the ground (or aiming): the shot on her upper body only, her legs keep their
    // cycle and the player keeps moving (it froze her legs: the whole body's shot)
    if (pstep && pstep->pxpFloor && (s_pup.sSpeed >= 40.0f || s_fShotAimed) && s_pup.proot && s_pup.proot->axf.size() > c_ixfCarmUpper)
    {
        PlayPuppetUpper(p);
        if (s_pup.pasegaUpper)
        {
            s_fShotPending = true;
            return;
        }
    }
    // on the ground she turns to the guard aimed at
    if (!s_fShotAimed && s_ploShotTarget && pstep && pstep->pxpFloor)
    {
        const glm::vec3 d = PosAloCenter(static_cast<ALO*>(s_ploShotTarget)) - PosAloCenter(palo);
        s_radShot = std::atan2(d.y, d.x);
        SetStepPhysHeading(palo, s_radShot);
    }
    s_pup.dtAttack = PasegdOf(p)->tMax;
    s_pup.pupm = PUPM_Attack;
    s_fShotPending = true;
    PlayPuppetAnim(p, false, true);
}

bool PcCarmAimInput(ALO* palo, bool fTriangle, int state)
{
    // A toggle (it was held): Triangle turns it on and off. It goes off by itself on a jump from the ground
    // (PcCarmJumped), in any state she does not aim in (an interaction, damage, a cutscene's ...), when her player's
    // input did not run the step before (a pause, a world change, a cutscene), and with the guest or her moves off.
    const bool fCan = FPcCarm(palo) && !FPcGuardMoves() && g_psw && !FPcCarmContextSelecting(palo) && !FPcCarmContextFlight(palo);
    const bool fState = state == jts::Stand || state == jts::Run || state == jts::Jump || state == jts::Walk || state == jts::Sneak;
    const bool fWas = s_fAimOn;
    if (!fCan || !fState || s_iframeAim != g_iframeMain - 1) s_fAimOn = false;
    if (fTriangle && !s_fTrianglePrev && fCan && fState) s_fAimOn = !fWas;
    s_fTrianglePrev = fTriangle;
    const bool f = s_fAimOn;
    if (f != fWas && FPrint()) std::printf("pc character: aim mode %s\n", f ? "on" : "off");
    s_fAim = f;
    s_iframeAim = g_iframeMain;
    if (f) UpdateAim(g_psw, palo);
    else s_ploAimLock = nullptr;
    return f;
}
bool FPcCarmAiming() { return FAimLive(); }
void PcCarmFaceAim(ALO* palo)
{
    // the heading the step's physics turns to, and the body turned there now (quickly, 20 / s): standing, the
    // step's own turn does not run (she kept facing where she stood, e.g. toward the camera, and her strafes looked
    // the wrong way round)
    SetStepPhysHeading(palo, s_radAim);
    STEP* pstep = PstepFromLo(palo);
    if (!pstep) return;
    const float h = RadStepHeading(pstep);
    float d = s_radAim - h;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    const float hNew = h + d * std::min(1.0f, g_clock.dt * 20.0f);
    const float c = std::cos(hNew), sn = std::sin(hNew);
    SetStepRotation(pstep, glm::mat3(glm::vec3(c, sn, 0.0f), glm::vec3(-sn, c, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f)));
}
float PcCarmAimHeading() { return s_radAim; }
glm::vec3 PcCarmStrafeVel(float uJoy, float radJoy, bool fR1)
{
    const float s = (fR1 ? c_sStrafeFast : c_sStrafe) * std::clamp(uJoy, 0.0f, 1.0f);
    // (the stick's direction from her heading, in the step's velocity frame, which points the other way: measured
    // (SLY2N_STRAFEDBG), a velocity (0, -420) moved her to the camera's left and (-420, 0) forward; "her
    // strafing seems inverted": both directions were)
    const float rad = radJoy - s_radAim;
    return -glm::vec3(std::cos(rad) * s, std::sin(rad) * s, 0.0f);
}

bool FPcCarmCrosshair() {
    const bool selecting=FPcCarmContextHoldReady();
    glm::vec2 ndc;bool locked;
    if(FCarmEnhancedAimPointer3(ndc,locked))return true;
    return (selecting&&FCarmEnhancedPlayer3(s_carmCtx.player)) || ((selecting||FAimLive())&&s_pup.ploPlayer&&s_pup.fPlayerDrawn);
}

void DrawPcCarmCrosshair()
{
    const bool guest=FGuestPlayer3(PloPoCurrent(g_psw));
    if(guest?FGuestJumpSelect3():FPcCarmContextHoldReady()){
        glm::vec2 ndc(0.f,0.18f);glm::vec3 goal=s_carmCtx.plan.goal;
        bool valid=guest?FGuestJumpTarget3(&goal):s_carmCtx.valid;
        if(valid||(guest&&FGuestJumpCursor3(&goal))){const glm::vec3 sc=ConvertCmWorldToScreen(&g_cm,goal+glm::vec3(0,0,12));
            if(sc.z>1.f&&std::abs(sc.x)<0.98f&&std::abs(sc.y)<0.98f)ndc=glm::vec2(sc.x,sc.y);else {
                valid=false;
                if(guest&&sc.z>1.f)ndc=glm::clamp(glm::vec2(sc.x,sc.y),glm::vec2(-.92f),glm::vec2(.92f));
            }}
        const glm::vec2 c(((ndc.x-g_display.uiOffset.x)/g_display.uiScale.x+1.f)*320.f,(1.f-(ndc.y-g_display.uiOffset.y)/g_display.uiScale.y)*224.f);
        const glm::vec4 rgba=valid?glm::vec4(30,128,65,128):glm::vec4(128,40,30,120);
        g_hud.DrawRing(c.x,c.y,18.f,11.f,1.f,glm::vec4(0,0,0,100),0.9994f);
        g_hud.DrawRing(c.x,c.y,16.f,13.f,1.f,rgba,0.9995f);
        return;
    }
    // the picture's NDC on the 2D canvas (640 x 448 of the picture's 4:3 part; the canvas's own scale on wide ones)
    if(guest&&!FGuestAim3())return;
    glm::vec2 aimNdc=guest?glm::vec2(0.f):s_ndcCross;
    bool fLock=!guest&&s_ploAimLock!=nullptr;
    if(!guest)FCarmEnhancedAimPointer3(aimNdc,fLock);
    const glm::vec2 c(((aimNdc.x - g_display.uiOffset.x) / g_display.uiScale.x + 1.0f) * 320.0f,
                      (1.0f - (aimNdc.y - g_display.uiOffset.y) / g_display.uiScale.y) * 224.0f);
    // GS colours (0x80 = 1): white, locked on a guard her shock's red; a dark outline under it
    const glm::vec4 rgba = fLock ? glm::vec4(128, 36, 24, 128) : glm::vec4(128, 128, 128, 120), rgbaDark(0, 0, 0, 80);
    const float r = fLock ? 16.0f : 13.0f, w = 3.0f;
    constexpr float z = 0.9995f;
    g_hud.DrawRing(c.x, c.y, r + 1.5f, r - w - 1.5f, 1.0f, rgbaDark, z - 1e-4f);
    g_hud.DrawRing(c.x, c.y, r, r - w, 1.0f, rgba, z);
    // four ticks out of the ring (the width of a canvas pixel of height corrected as DrawRing does: 480 / 448)
    const float kx = 448.0f / 480.0f;
    const float g0 = r + 3.0f, g1 = r + 9.0f;
    const glm::vec2 adir[4] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const glm::vec2& d : adir)
    {
        const glm::vec2 a = c + glm::vec2(d.x * g0 * kx, d.y * g0), b = c + glm::vec2(d.x * g1 * kx, d.y * g1);
        g_hud.FillScreenLine(a, b, w + 2.0f, rgbaDark, z - 1e-4f);
        g_hud.FillScreenLine(a, b, w, rgba, z);
    }
    g_hud.FillScreenRect(c.x - 1.0f, c.y - 1.0f, c.x + 1.0f, c.y + 1.0f, rgba, z);
}

bool FPcCarmProjectile(const LO* pproj)
{ return std::find(s_apaloShot.begin(),s_apaloShot.end(),pproj)!=s_apaloShot.end(); }

bool FPcCarmShotHits(const LO* pproj, const LO* po)
{
    if (FPcGuardProjectile(pproj)) return !(s_pup.ploPlayer && po && PloRoot(const_cast<LO*>(po)) == PloRoot(s_pup.ploPlayer));
    if (s_apaloShot.empty() || std::find(s_apaloShot.begin(), s_apaloShot.end(), pproj) == s_apaloShot.end()) return true;
    return !(s_pup.ploPlayer && po && PloRoot(const_cast<LO*>(po)) == PloRoot(s_pup.ploPlayer));
}

void PcCharOnWorldLoaded(SW* psw)
{
    // The old world has been freed; do not dereference its actor or progress pointer.
    s_carmHealthBind = {};
    ResetCarmCtx();
    if (s_nCarmHealth <= 0) s_nCarmHealth = c_nCarmHealthMax;
    // (the old world's Sly is gone with it: its fit is dropped, made again on the new one's first step)
    s_fit.palo = nullptr;
    s_fit.asoe.clear();
    g_ploPcCmDist = nullptr;
    g_uPcCmDist = 1.0f;
    if (s_lab.active) RequestPcCarmLab(psw,false);
    // The legacy profile is limited to the current world: never carry it into a story mission.
    if (FLegacyCarm(s_idefPuppet) || FLegacyCarm(s_idefPuppetWant))
    {
        RequestPcCharPuppet(psw, -1);
        s_pchzLegacyStatus = "Off (world changed)";
    }
    const int idef = s_idefPuppetWant >= 0 ? s_idefPuppetWant : s_idefPuppet;
    s_apaloShot.clear();
    s_serialShot = 0;
    PcGuardOnWorldLoaded(psw, nullptr, nullptr, nullptr);   // (the old world's guard projectiles are gone)
    if (idef >= 0 && FKeptReady(idef) && FGuardDef(Adef()[idef])) MakeGuardShots(psw, idef);
    else if (idef >= 0 && FKeptReady(idef)) MakeShots(psw, idef);
}

const PCCHARFIT& PcCharFit(bool* pfApplied)
{
    if (pfApplied) *pfApplied = s_fit.palo != nullptr;
    return s_fit.fit;
}

int CPcCharDefs() { return CDef()-2; } // retire Legacy and exclude the inspection-only Tsao profile
const PCCHARDEF& PcCharDef(int idef) { return Adef()[std::clamp(idef, 0, CDef() - 1)]; }
int IdefPcCharPuppet() { return s_idefPuppet; }
int IdefPcCharSlyOutfit() { return s_idefSly; }
bool FPcCharPending() { return s_idefPuppetWant != -2 || s_idefSlyWant != -2; }
bool FPcCharLoaded(int idef) { return idef >= 0 && idef < CDef() && FKeptReady(idef); }
int IdefPcCharPuppetWanted() { return s_idefPuppetWant >= 0 ? s_idefPuppetWant : -1; }
int IdefPcCharSlyOutfitWanted() { return s_idefSlyWant >= 0 ? s_idefSlyWant : -1; }

bool FPcCarmLegacyLight() { return s_fLegacyLight; }
void SetPcCarmLegacyLight(bool on)
{
    s_fLegacyLight=on;
    if(FLegacyCarm(s_pup.idef)) for(ALO* p:s_pup.apaloDraw)
        ApplyLegacyLight(p,on);
}
int NPcCarmLegacyHealth()
{
    return !s_lab.active && FLegacyCarm(s_idefPuppet) ? std::clamp(s_nCarmHealth, 0, c_nCarmHealthMax) : -1;
}
const char* PchzPcCarmLegacyStatus()
{
    if (FLegacyCarm(s_idefPuppetWant)) return "Loading";
    if (FLegacyCarm(s_idefPuppet)) return "Active";
    return s_pchzLegacyStatus;
}

bool FPcCarmLabActive() { return s_lab.active; }
bool FPcTsaoLabActive() { return FLabProfile(IdefTsaoLab()); }
bool FPcTsaoLabAccessoryAvailable() { return FPcTsaoLabActive() && s_pup.paloLabAccessory; }
const char* PchzPcTsaoLabAccessory()
{
    if (!FPcTsaoLabAccessoryAvailable()) return "Unavailable";
    static const char* labels[]={"Both","Group A","Group B","Off"};
    return labels[s_lab.accessoryMode];
}
void PcTsaoLabAccessory(int dir)
{
    if (!FPcTsaoLabAccessoryAvailable()) return;
    s_lab.accessoryMode=(s_lab.accessoryMode+(dir<0?3:1))%4;
    ApplyTsaoLabAccessoryVisibility();
    std::printf("tsao lab: accessory %s (groups %d/%d)\n",
        PchzPcTsaoLabAccessory(),s_pup.aLabGroups[0],s_pup.aLabGroups[1]);
}
const std::vector<int>& APcCarmLabIds() { return s_lab.ids; }
bool FPcCarmLabFavorite(int oid)
{
    const auto& favorites=LabFavorites();
    return std::find(favorites.begin(),favorites.end(),oid)!=favorites.end();
}
std::string StrPcCarmLabStatus()
{
    if (!s_lab.active || s_lab.clips.empty()) return s_lab.status;
    ASEG* clip=s_lab.clips[size_t(s_lab.index)];
    char buf[192];
    const float t=s_pup.pasega && s_pup.pasegCur==clip ? s_pup.pasega->t : 0.f;
    std::snprintf(buf,sizeof(buf),"%sASEG %d (%d/%d) %.2f/%.2fs  %s  %.2fx%s",
        FTsaoLabDef(s_lab.idef)?"Tsao: ":"",clip->oid,s_lab.index+1,int(s_lab.clips.size()),t,PasegdOf(clip)->tMax,
        s_lab.paused?"Paused":"Play",s_labRates[s_lab.rate],FPcCarmLabFavorite(clip->oid)?" *":"");
    return buf;
}
bool FPcCarmLabPaused() { return s_lab.paused; }
bool FPcCarmLabLoop() { return s_lab.loop; }
float RPcCarmLabSpeed() { return s_labRates[s_lab.rate]; }
void PcCarmLabChoose(int oid)
{
    auto it=std::find(s_lab.ids.begin(),s_lab.ids.end(),oid);
    if (!s_lab.active || it==s_lab.ids.end()) return;
    s_lab.index=int(it-s_lab.ids.begin()); s_lab.restart=true; s_lab.step=false;
}
void PcCarmLabNext(int dir)
{
    const int n=int(s_lab.ids.size());
    if (!s_lab.active || !n) return;
    PcCarmLabChoose(s_lab.ids[size_t((s_lab.index+(dir<0?n-1:1))%n)]);
}
void PcCarmLabPause() { if (s_lab.active) s_lab.paused=!s_lab.paused; }
void PcCarmLabLoop() { if (s_lab.active) s_lab.loop=!s_lab.loop; }
void PcCarmLabSpeed(int dir) { if (s_lab.active) s_lab.rate=(s_lab.rate+(dir<0?3:1))%4; }
void PcCarmLabStep() { if (s_lab.active) {s_lab.paused=true;s_lab.step=true;} }
void PcCarmLabRestart() { if (s_lab.active) {s_lab.restart=true;s_lab.step=false;} }
void PcCarmLabFavorite()
{
    if (!s_lab.active || s_lab.ids.empty()) return;
    const int oid=s_lab.ids[size_t(s_lab.index)];
    auto& favorites=LabFavorites();
    auto it=std::find(favorites.begin(),favorites.end(),oid);
    if (it==favorites.end()) {favorites.push_back(oid);std::printf("animation lab: favorite +%d\n",oid);}
    else {favorites.erase(it);std::printf("animation lab: favorite -%d\n",oid);}
}
void RequestPcActorLab(SW* psw, bool on, bool tsao)
{
    if (!on)
    {
        if (!s_lab.active) return;
        const int labDef=s_lab.idef;
        s_lab.active=false;
        s_lab.clips.clear(); s_lab.ids.clear();
        if (s_idefPuppet==labDef || s_idefPuppetWant==labDef) RequestPcCharPuppet(psw,-1);
        SetPcCarmMoveset(s_lab.oldMoves);
        SetPcCarmLegacyLight(s_lab.oldLight);
        s_lab.status="Off";
        return;
    }
    if (s_lab.active) return;
    if (!psw || !g_pcinput.fDebugKeys || split3::FActive() || g_transition.fPending ||
        s_idefPuppet>=0 || s_idefSly>=0 || FPcCharPending())
    {s_lab.status="Turn off other extras first";return;}
    LO* player=PloPoCurrent(psw);
    if (!player || !FCidDerivedFrom(player->Cid(),S3CID(0x35)))
    {s_lab.status="Select Sly first";return;}
    s_lab=CARMLAB{};
    s_lab.active=true; s_lab.idef=tsao?IdefTsaoLab():IdefLegacyCarm(); s_lab.serial=psw->serial; s_lab.status="Loading";
    s_lab.oldMoves=FPcCarmMovesetOn(); s_lab.oldLight=FPcCarmLegacyLight();
    SetPcCarmMoveset(false); SetPcCarmLegacyLight(false);
    if (tsao){
        // Known existing ground-fight checkpoint: only used to select the
        // installed resource option block in an inert source world.
        if(PckwsKeptWorld(kTsaoLabWorld)==PCKWS_None)SetPcKeptWorldKeys(kTsaoLabWorld,3584,3617);
    }else SetPcKeptWorldKeys(kLegacyCarmWorld,2409,2413);
    RequestPcCharPuppet(psw,s_lab.idef);
}
void RequestPcCarmLab(SW* psw,bool on){if(!on)RequestPcActorLab(psw,false,true);}
void RequestPcTsaoLab(SW* psw,bool on){RequestPcActorLab(psw,on,true);}

void RequestPcCarmLegacy(SW* psw, bool fOn)
{
    if(!fOn && (FLegacyCarm(s_idefPuppet)||FLegacyCarm(s_idefPuppetWant)))
        RequestPcCharPuppet(psw,-1);
    s_pchzLegacyStatus="Retired";
}

void RequestPcCharPuppet(SW* psw, int idef)
{
    if (idef >= CDef() || FLegacyCarm(idef) || (idef >= 0 && !FPuppetKind(Adef()[idef].kind))) return;
    if (FTsaoLabDef(idef) && !FLabProfile(idef)) return;
    if (s_lab.active && !FLabProfile(idef)) RequestPcCarmLab(psw,false);
    s_idefPuppetWant = -2;
    if (idef < 0)
    {
        if (FLegacyCarm(s_idefPuppet)) s_pchzLegacyStatus = "Off";
        EndPuppet();
        s_idefPuppet = -1;
        s_fSceneRebuild = true;
        return;
    }
    // (its kept world loads while this one runs: the choice is applied when it is ready, the old one kept until then)
    RequestPcKeptWorld(Adef()[idef].iwrec);
    s_idefPuppetWant = idef;
    ApplyWanted(psw);
}

void RequestPcCharSlyOutfit(SW* psw, int idef)
{
    if (idef >= CDef() || (idef >= 0 && Adef()[idef].kind != PCCHARK_SlyOutfit)) return;
    s_idefSlyWant = -2;
    if (idef < 0)
    {
        RestoreSlyOutfit(psw);
        s_idefSly = -1;
        return;
    }
    RestoreSlyOutfit(psw);
    s_idefSly = -1;
    RequestPcKeptWorld(Adef()[idef].iwrec);
    s_idefSlyWant = idef;
    ApplyWanted(psw);
}

void PcCharOnWorldStarted(SW* psw)
{
    // (debug: SLY2N_PCMAPDUMP=file: the level's collision edges (class 0x31, world space) written as lines
    // "x0 y0 z0 x1 y1 z1", for a map of its doorways and passages)
    if (const char* sz = std::getenv("SLY2N_PCMAPDUMP"))
        if (FILE* pf = std::fopen(sz, "w"))
        {
            for (LO* plo : psw->mpcidaplo[S3CID(0x31)])
                for (SOE& e : static_cast<ALO*>(plo)->asoe)
                {
                    UpdateSoeWorld(&e);
                    for (const EDGE& ed : e.geomWorld.aedge)
                        if (ed.ipos0 < e.geomWorld.apos.size() && ed.ipos1 < e.geomWorld.apos.size())
                        {
                            const glm::vec3 a = e.geomWorld.apos[ed.ipos0], b = e.geomWorld.apos[ed.ipos1];
                            std::fprintf(pf, "%.0f %.0f %.0f %.0f %.0f %.0f\n", a.x, a.y, a.z, b.x, b.y, b.z);
                        }
                }
            std::fclose(pf);
        }
    s_aswap.clear();   // (the old world's objects are gone)
    // (tests: SLY2N_PCCHAR=puppet[,outfit] (def indices, -1 none) chosen at the first world's start, Debug keys on: the
    // models' worlds then load while it runs)
    static bool s_fEnv = false;
    if (!s_fEnv)
    {
        s_fEnv = true;
        if (const char* sz = std::getenv("SLY2N_PCCHAR"); sz && g_pcinput.fDebugKeys)
        {
            int a = -1, b = -1;
            std::sscanf(sz, "%d,%d", &a, &b);
            if (a >= 0 && a < CPcCharDefs() && FPuppetKind(Adef()[a].kind)) { s_idefPuppetWant = a; RequestPcKeptWorld(Adef()[a].iwrec); }
            if (b >= 0 && b < CDef() && Adef()[b].kind == PCCHARK_SlyOutfit) { s_idefSlyWant = b; RequestPcKeptWorld(Adef()[b].iwrec); }
        }
    }
    if (s_idefSly >= 0) ApplySlyOutfit(psw, s_idefSly);
    if (s_idefPuppet >= 0)
    {
        if (FGuardDef(Adef()[s_idefPuppet])) MakeGuardShots(psw, s_idefPuppet);
        else if (!FShotsHere(psw) && Adef()[s_idefPuppet].oidProj >= 0) MakeShots(psw, s_idefPuppet);
        BindPuppet();
    }
    ApplyWanted(psw);
}

void UpdatePcChar(SW* psw, bool fDebugKeys)
{
    if (s_lab.active && (!fDebugKeys || !psw || psw->serial!=s_lab.serial ||
        (!FLabProfile(s_idefPuppet) && !FLabProfile(s_idefPuppetWant))))
    {
        const std::string reason=FTsaoLabDef(s_lab.idef)?s_lab.status:PchzPcCarmLegacyStatus();
        RequestPcCarmLab(psw,false);
        if (fDebugKeys) s_lab.status=reason;
    }
    if (!fDebugKeys)
    {
        if (FLegacyCarm(s_idefPuppet) || FLegacyCarm(s_idefPuppetWant)) s_pchzLegacyStatus = "Off";
        if (s_idefPuppet >= 0) RequestPcCharPuppet(psw, -1);
        if (s_idefSly >= 0) RequestPcCharSlyOutfit(psw, -1);
        s_idefPuppetWant = s_idefSlyWant = -2;
        return;
    }
    // Only the Sly host is supported by this initial experiment. Stop on switching character.
    if (s_lab.active || FLegacyCarm(s_idefPuppet) || FLegacyCarm(s_idefPuppetWant))
    {
        LO* player = PloPoCurrent(psw);
        if (split3::FActive() || !player || !FCidDerivedFrom(player->Cid(), S3CID(0x35)))
        {
            RequestPcCharPuppet(psw, -1);
            s_pchzLegacyStatus = "Off (player changed or multiplayer)";
        }
    }
    // (test aid: SLY2N_PCCHAROFF=frame: the puppet turned off at that frame, as the menu's Off)
    if (static const int s_iframeOff = std::getenv("SLY2N_PCCHAROFF") ? std::atoi(std::getenv("SLY2N_PCCHAROFF")) : -1;
        s_iframeOff >= 0 && g_iframeMain == s_iframeOff && s_idefPuppet >= 0)
        RequestPcCharPuppet(psw, -1);
    // (test aid: SLY2N_PCKILL=frame[,frame..]: at those frames the player takes a fatal hit (its health 0, the fatal
    // the actor's own hit path), so the death and the job's restart at its checkpoint can be checked with a guest)
    if (static const char* s_szKill = std::getenv("SLY2N_PCKILL"); s_szKill)
        for (const char* p = s_szKill; p && *p; p = std::strchr(p, ',') ? std::strchr(p, ',') + 1 : nullptr)
            if (std::atoi(p) == g_iframeMain)
                if (ACTOR* pa = PactorFromLo(PloPoCurrent(psw)))
                {
                    CTMSG ctm;   // (a hit deeper than its capacity, as a guard's: the actor's own hit path)
                    ctm.grfFilter = 0x200;
                    ctm.nState = -1000;
                    FAcceptDamage(pa, &ctm);
                    std::printf("pc character: frame %d: the player %d killed (test)\n", g_iframeMain, pa->palo ? pa->palo->oid : -1);
                }
    if (FPcCharPending()) ApplyWanted(psw);
    if (s_lab.active && !FLabProfile(s_idefPuppet) && !FLabProfile(s_idefPuppetWant))
    {
        const std::string reason=FTsaoLabDef(s_lab.idef)?s_lab.status:PchzPcCarmLegacyStatus();
        RequestPcCarmLab(psw,false); s_lab.status=reason;
    }
    if (s_idefPuppet >= 0 && s_pup.proot) StepPuppet(psw);
}

void AppendPcCharSceneAlos(std::vector<ALO*>& apalo)
{
    if (s_idefPuppet >= 0)
        for (ALO* palo : s_pup.apaloDraw) apalo.push_back(palo);
}

int NPcCharDrawOverride(const ALO* palo)
{
    if (s_idefPuppet < 0 || !s_pup.proot) return -1;
    if (std::find(s_pup.apaloDraw.begin(), s_pup.apaloDraw.end(), palo) != s_pup.apaloDraw.end())
    {
        if (auto it = s_pup.mppartfade.find(palo); it != s_pup.mppartfade.end() && it->second.g <= 0.0f) return 0;   // (a removed part)
        return s_pup.ploPlayer && s_pup.fPlayerDrawn ? 1 : 0;
    }
    static const bool s_fBeside = std::getenv("SLY2N_PCCHARBESIDE") != nullptr;   // (debug: the player drawn too)
    if (s_pup.ploPlayer && FLoInParentChain(palo, s_pup.ploPlayer)) return s_fBeside ? -1 : 0;
    return -1;
}

bool FPcCharTakeSceneRebuild()
{
    const bool f = s_fSceneRebuild;
    s_fSceneRebuild = false;
    return f;
}

// ------------------------------------------------------------ the menu's controllers (guards / bosses: pcguard.cpp)
namespace
{
constinit PCCHARCTRL s_actrl[4];   // (pcguard.cpp registers its controllers from a static initializer)
constinit bool s_afCtrl[4] = {};

// the guest characters' world hooks (pcloader.h)
struct INITPCCHAR
{
    INITPCCHAR()
    {
        PCWORLDHOOKS h;
        h.pfnLoaded = PcCharOnWorldLoaded;
        h.pfnStarted = PcCharOnWorldStarted;
        h.pfnStep = UpdatePcChar;
        RegisterPcWorldHooks(h);
    }
} s_initpcchar;
}  // namespace

void RegisterPcCharController(PCCHARK kind, const PCCHARCTRL& ctrl)
{
    if (int(kind) < 0 || int(kind) >= 4) return;
    s_actrl[int(kind)] = ctrl;
    s_afCtrl[int(kind)] = true;
}

const PCCHARCTRL* PPcCharController(PCCHARK kind)
{
    return int(kind) >= 0 && int(kind) < 4 && s_afCtrl[int(kind)] ? &s_actrl[int(kind)] : nullptr;
}

// ------------------------------------------------------------ the puppet, for pcguard.cpp
SW* PswPcPuppetKept() { return s_pup.pswKept; }
ALO* PaloPcPuppetRoot() { return s_idefPuppet >= 0 ? s_pup.proot : nullptr; }
LO* PloPcPuppetPlayer() { return s_pup.ploPlayer; }
bool FPcPuppetPlay(int oid, bool fLoop)
{
    if (!s_pup.proot) return false;
    ASEG* p = PasegOf(oid);
    if (!p) return false;
    PlayPuppetAnim(p, fLoop, true);
    return true;
}
bool FShowPcPuppetPart(int oid, bool fOn, float dtFade)
{
    bool fFound = false;
    for (ALO* palo : s_pup.apaloDraw)
    {
        if (palo->oid != oid) continue;
        fFound = true;
        PUPPET::PARTFADE& f = s_pup.mppartfade[palo];
        if (dtFade > 0.0f) f.dg = (fOn ? 1.0f : -1.0f) / dtFade;
        else f = PUPPET::PARTFADE{fOn ? 1.0f : 0.0f, 0.0f};
        if (fOn && f.g <= 0.0f && dtFade > 0.0f) f.g = 1e-3f;
    }
    return fFound;
}

float TPcPuppetAnim() { return s_pup.pasega ? s_pup.pasega->t : 0.0f; }
int OidPcPuppetAnim() { return s_pup.pasegCur ? s_pup.pasegCur->oid : -1; }
void SetPcPuppetAttack(float dt)
{
    s_pup.dtAttack = dt;
    if (dt > 0.0f) s_pup.pupm = PUPM_Attack;
}
LO* PloPcPuppetNear(int oid) { return PloFindNear(s_pup.pswKept, s_pup.proot, oid); }
