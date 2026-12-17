// See modguests.h.
#include "modguests.h"
#include "slainet_profile.h"
#include "slainet_menu.h"
#include "slainet_memory.h"
#include "slai_perception.h"
#include <fstream>

#include "activate.h"
#include "ai.h"
#include "aijobs.h"
#include "nav.h"
#include "navlink.h"
#include "clock.h"
#include "crv.h"
#include "po.h"
#include "aseg.h"
#include "asega.h"
#include "sm.h"
#include "brx.h"
#include "bone.h"
#include "cls.h"
#include "disc.h"
#include "guard.h"
#include "detect.h"
#include "frame.h"
#include "damage.h"
#include "bsp.h"
#include "pccharacter.h"
#include "projectile.h"
#include "pickup.h"
#include <random>
#include <deque>
#include <unordered_map>
#include "lo.h"
#include "modworld.h"
#include "pcloader.h"
#include "so.h"
#include "step.h"
#include "stepphys.h"
#include "sly.h"
#include "sw.h"
#include "transition.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <string>
#include <vector>
#include <utility>

// Existing public puppet animation accessor (implemented in pccharacter.cpp).
int OidPcPuppetAnim();
bool FPcGuardMoves();
int NPcCarmGroundLight(const LO*,const glm::vec3&,glm::vec3*,glm::vec2* = nullptr);
// Public Slai wallet bridge (pickup.cpp; native helpers have internal linkage).
int CSlaiPlayerCoins();
void SetSlaiPlayerCoins(int n);

namespace
{
// v0.5.1: bounded combat progress, independent of animation events.
struct SlaiCombatProgress {
    float bestDistance=0, deadline=0;
    int lastHP=0;
    void start(float now,float distance,int hp) { bestDistance=distance;lastHP=hp;deadline=now+5.f; }
    bool expired(float now,float distance,int hp) {
        if(hp<lastHP || distance+45.f<bestDistance) {
            bestDistance=std::min(bestDistance,distance);deadline=now+5.f;
        }
        lastHP=hp;
        return now>=deadline;
    }
};
struct SlaiNavNode { glm::vec3 pos; int parent; };
struct SlaiPatrolEntry { LO* path; float s; int dir; glm::vec3 pos; float score; };
// Short-term spatial memory. Jump failures are distinct from walking failures.
struct SlaiFailedGoal { glm::vec3 pos; float until; bool jump; };
// Ground-route progress is measured against a stable waypoint, independently
// of whichever optional behaviour ran last frame.
struct SlaiRouteProgress {
    glm::vec3 goal{0};
    float best=0.f,deadline=0.f;bool active=false;
    void reset(){active=false;}
    bool stalled(const glm::vec3& pos,const glm::vec3& q,float now){
        const float d=glm::length(q-pos);
        if(!active||glm::length(q-goal)>20.f){
            active=true;goal=q;best=d;deadline=now+2.25f;return false;
        }
        if(d+18.f<best){best=d;deadline=now+2.25f;}
        return now>=deadline;
    }
};
// Descending intersection with a target height. Preserve an existing upward
// impulse when adopting a native PAD rebound, instead of bouncing in place.
float SlaiFlightTime(float vz,float gravity,float dz){
    if(!std::isfinite(vz)||!std::isfinite(gravity)||!std::isfinite(dz)||gravity<=1.f)return 0.f;
    const float disc=vz*vz-2.f*gravity*dz;
    if(!std::isfinite(disc)||disc<0.f)return 0.f;
    const float t=(vz+std::sqrt(disc))/gravity;
    return std::isfinite(t)&&t>0.f?t:0.f;
}
constexpr float kSlaiPadMaxSpeed=1000.f;

slainet::Profile s_slaiProfile;
slainet_memory::Memory s_slaiMemory;
float s_slaiMemorySaveAt=0;
bool s_slaiMemorySaveError=false;
slainet_memory::Point MemPoint(const glm::vec3& p){return {p.x,p.y,p.z};}
void SaveSlaiMemory(){if(!s_slaiMemory.save()){if(!s_slaiMemorySaveError)std::fprintf(stderr,"SlaiNet: spatial memory save unavailable\n");s_slaiMemorySaveError=true;}else s_slaiMemorySaveError=false;}
void SlaiMemEvent(const glm::vec3& p,slainet_memory::Event e){s_slaiMemory.event(MemPoint(p),e);}

bool s_slaiProfileLoaded=false, s_slaiProfileWritable=true, s_slaiSaveWarned=false;
std::string s_slaiProfilePath;
bool s_slaiAutoBuy=true;
using SlaiMood=slainet_ui::Personality;
SlaiMood s_slaiMood=SlaiMood::Default; // debug selection, session only
unsigned s_slaiMoodRevision=0;
unsigned s_slaiPurchaseSerial=0;
std::string s_slaiPurchaseNote;
unsigned s_slaiTheftSerial=0;
int s_slaiTheftCoins=0,s_slaiTheftLast=0,s_slaiTheftAttempts=0,s_slaiTheftSuccess=0;
std::string s_slaiTheftNote;
std::deque<std::string> s_slaiSessionHistory;
void LoadSlaiProfile(){
    if(s_slaiProfileLoaded)return;
    s_slaiProfileLoaded=true;s_slaiProfilePath=slainet::path();
    const int result=slainet::load(s_slaiProfilePath,s_slaiProfile);
    s_slaiProfileWritable=result>=0;
    if(!s_slaiProfileWritable)std::fprintf(stderr,"SlaiNet: cannot read profile; using session only, original untouched\n");
    std::printf("SlaiNet: profile %s coins %d upgrades 0x%X HP %d/%d\n",s_slaiProfilePath.c_str(),s_slaiProfile.coins,s_slaiProfile.mask,s_slaiProfile.hp,s_slaiProfile.maxHP());
}
bool SaveSlaiProfile(){
    if(!s_slaiProfileLoaded||!s_slaiProfileWritable)return false;
    const bool saved=slainet::save(s_slaiProfilePath,s_slaiProfile);
    if(!saved&&!s_slaiSaveWarned){s_slaiSaveWarned=true;std::fprintf(stderr,"SlaiNet: profile save failed; progress session only until writable\n");}
    return saved;
}
int SlaiMaxHP(){return s_slaiProfile.maxHP();}
float SlaiRunSpeed(){return s_slaiProfile.run();}
struct LIVE
{
    const cane::mods::Guest* pg = nullptr;
    LO* plo = nullptr;
    bool fHold = false;   // (a player class: kept at its place)
    bool fSlai = false;  // opt-in: independent Sly guest, never the player
    int hp = SlaiMaxHP();
    int coins = 0;
    float nextShop=0;
    int shopGoal=-1;
    slainet_ui::Order order=slainet_ui::Order::Auto;
    bool orderInit=false, orderHadTarget=false;
    float orderUntil=0, orderStartZ=0, orderProbe=0;
    int orderStartCoins=0;
    unsigned moodRevision=0;
    // Current-world perception, bounded and independent of save files.
    slai_perception::Exposure lightExposure;
    int lightSample=-1;
    float lightProbe=0.f,lightMoveProbe=0.f;
    glm::vec3 lightCenter{0},lightGoal{0};
    glm::vec2 lightRadii{0};
    bool lightGoalValid=false;
    unsigned perceptionSeen=0;
    float curiosityNext=0.f,curiosityUntil=0.f,curiosityLookUntil=0.f;
    glm::vec3 curiosityTarget{0};
    int curiosityKind=0,curiosityCount=0;
    bool curiosityActing=false;
    const char* perceptionLast="None";
    bool observedPlayerGround=false,observedPlayer=false;
    glm::vec3 observedPlayerFeet{0},observedTakeoff{0};
    // Autonomous, animation-gated pickpocket. No native guard pocket objects.
    ASEG* theftClip=nullptr;
    const char* theftClipStatus="ASEG 642 not loaded";
    float theftTakeTime=0.f,theftDuration=0.f,theftNext=0.f,theftDeadline=0.f;
    int theftPhase=0; // 0 idle, 1 approach, 2 playing native clip
    bool theftTaken=false,theftCommitted=false;
    LO* theftPlayer=nullptr;
    bool prankActive=false;
    float prankNext=0.f, prankDeadline=0.f, prankEscapeUntil=0.f;
    std::string orderResult="No order";
    // Position-only perception survives every exclusive locomotion/animation state.
    struct SeenReward {glm::vec3 pos;bool heal;};
    std::vector<SeenReward> seenRewards;
    float rewardProbe=0.f,combatPickupUntil=0.f,combatPickupNext=0.f;
    float guardProbe=0.f,seenGuardRange=1e10f;
    // Threat evidence is independent of loot eligibility, personality and learned guard avoidance.
    int guardThreatOid=-1,guardThreatInstance=-1,guardHitOid=-1,guardHitInstance=-1;
    float guardThreatUntil=0.f,guardHitUntil=0.f,guardRetreatUntil=0.f;
    bool guardEscape=false;
    glm::vec3 guardThreatPos{0},guardHitPos{0},guardRetreatPos{0};
    const char* guardThreatReason="None";
    const char* worldDecision="Explore";
    // A visible reward on another level remains an intention across navigation/flight.
    bool verticalReward=false,verticalRewardHeal=false;
    glm::vec3 verticalRewardPos{0},verticalRewardFloor{0};
    float verticalRewardUntil=0.f,verticalRewardProgress=0.f,verticalRewardBest=0.f;
    float verticalRewardSeen=0.f,verticalRewardProbe=0.f,verticalRewardBlockedSince=0.f;
    int seenHighRewards=0;
    int seenCoins=0,seenHeals=0;
    bool pickupMotion=false;
    glm::vec3 pickupGoal{0};
    std::deque<glm::vec3> pickupRoute;
    bool pickupHeal=false, pickupHealOnly=false;
    float nextPickupSearch=0, pickupUntil=0, pickupStarted=0, pickupSkipUntil=0;
    glm::vec3 pickupSkipPos{0};
    const char* state = "spawn";
    glm::vec3 blockedPos{0}, freeGoal{0};
    float blockedUntil=0, freeUntil=0, nextLocal=0, nextPad=0, nextRecovery=0;
    std::deque<SlaiFailedGoal> failedGoals;
    // Native walkable-area route, cached as positions rather than engine pointers.
    std::deque<glm::vec3> meshRoute;
    // Ordered authored NAVLINK records: retain the remainder across a successful leap.
    std::deque<glm::vec3> meshChain;
    bool meshChainActive=false;
    SlaiRouteProgress meshProgress;
    int meshChainMode=-1, meshChainGeneration=-1, meshChainSerial=-1;
    float meshChainUntil=0.f;
    // Free roaming memory: sampled positions, never references to streamed objects.
    std::deque<glm::vec3> roamHistory;
    float roamSampleAt=0, roamProbeAt=0, roamCheckAt=0;
    float memorySampleAt=0, paceUntil=0;
    bool memoryHasSample=false, paceRun=false;
    glm::vec3 memoryLastSample{0}, memoryJumpFrom{0}, memoryWalkFrom{0}, memoryWalkTo{0};
    bool memoryJumpInterrupted=false,memoryWalkActive=false;
    bool roamClear=false;
    glm::vec3 roamGoal{0};
    float roamUntil=0;
    // Previous-frame useful displacement for walking, not a changing route endpoint.
    glm::vec3 walkPrevious{0};
    float walkSampleAt=0, walkWindowAt=0, walkUseful=0, walkTravel=0;
    glm::vec3 meshThreat{0};
    float meshRetry=0, meshUntil=0, meshCheck=0;
    int meshSerial=-1, meshMode=-1;
    bool meshJump=false;
    int meshGeneration=-1;
    glm::mat3 floorFrame{1.f};
    float nextFloorFit=0.f, floorFitHeading=0.f;
    bool floorFitValid=false;
    const KIND2* nativeJumpTiming=nullptr;
    // Independent native K2 state; LIVE addresses are stable in s_alive.
    KIND2 k2Tuning{};
    K2PLAY k2{};
    bool k2Active=false;
    float nextRoofExplore=0.f, nextDescent=0.f;
    float roofVisitUntil=0.f, verticalOriginZ=0.f;
    glm::vec3 meshLanding{0};
    glm::vec3 commandedGoal{0};
    bool hasCommandedGoal=false;
    float nextReverse=0;
    LO* path = nullptr;
    ASEG* walk = nullptr;
    ASEG* idle = nullptr;
    ASEG* run = nullptr;
    ASEG* jumpClip = nullptr;
    ASEG* doubleJumpClip = nullptr;
    ASEG* hurt = nullptr;
    ASEG* shock = nullptr;
    ASEG* combatIdle = nullptr;
    ASEG* combatWalk = nullptr;
    ASEG* defeat = nullptr;
    ASEG* playing = nullptr;
    std::vector<ASEG*> idles, attacks;
    ASEG* restClip = nullptr;
    ASEG* waterClip = nullptr;
    ASEG* binocularIn = nullptr;
    ASEG* binocularOut = nullptr;
    int binocularPhase = 0; // 0 inactive, 1 observe, 2 put away
    float binocularUntil = 0;
    LO* attackTarget = nullptr;
    SlaiCombatProgress combatProgress;
    int skippedGuardOid=-1;
    float skippedGuardUntil=0;
    float lastGuardSeen = 0, nextCombat = 0;
    float restUntil = 0, nextRest = 0, nextSwitch = 0;
    float hurtUntil = 0, respawnAt = 0, nextHit = 0;
    float nextGuardProjectileHit = 0; // shared by all ordinary guards, Slai only
    float attackUntil = 0, strikeAt = 0, nextAttack = 0;
    float swingComboAt=0;
    LO* combatNavTarget=nullptr;
    glm::vec3 combatGoal{0}, combatGoalTarget{0};
    float combatProbe=0;
    bool combatGoalValid=false;
    ASEG* swingClip = nullptr; // confirmed one-shot, never a locomotion clip
    int lastSwingOid = -1;
    bool struck = false, fleeing = false;
    // Escape-only collision memory and progress sampling.
    glm::vec3 fleePreviousPos{0}, fleeBlockedOrigin{0};
    glm::vec2 fleeBlockedDir{0};
    float fleeSampleAt=0, fleeWindowAt=0, fleeUseful=0, fleeTravel=0;
    float fleeBlockedUntil=0, fleeLegCheck=0, nextFleeJumpProbe=0;
    bool fleeLegClear=false;
    // Reactive escape: independent of the leisurely roof exploration timer.
    float nextEscapeSurface=0.f, nextEscapeReview=0.f;
    glm::vec3 escapeThreatSample{0};
    bool escapePreferDown=false, pendingCarmThreat=false;
    // Social activity is separate from mood and never overrides danger.
    LO* socialPlayer = nullptr;
    bool following = false, followHolding = false, visiting = false;
    float lastPlayerSeen = 0, holdUntil = 0, nextVisit = 0;
    float visitDeadline = 0, visitEnd = 0, socialCooldown = 0;
    float nextCuriosity = 0, followDeadline = 0;
    bool hasSpawn = false;
    glm::vec3 spawn{0.0f};
    float spawnS = 0, spawnHeading = 0;
    LO* spawnPath = nullptr;
    float s = 0.0f;
    int dir = 1;
    float heading = 0.0f;
    float nextSearch = 0.0f;
    float routeSince = 0, lastProgress = 0, nextProgressCheck = 0, nextDirection = 0;
    glm::vec3 progressPos{0.0f}, safePos{0.0f};
    bool hasSafePos = false;
    float nextDrySample=0, waterSince=0, nextWaterTry=0;
    bool waterJump=false, waterCrossFlight=false;
    float nextWaterCrossProbe=0;
    // Independent bounded local navigation graph, built only when escape steering fails.
    std::vector<SlaiNavNode> navNodes;
    std::deque<glm::vec3> navRoute;
    size_t navCursor=0;
    float navNext=0, navCooldown=0, navStarted=0;
    std::deque<LO*> recentPaths;
    // Separate exploration planner: do not share the escape graph or its cooldown.
    std::vector<SlaiNavNode> patrolNodes;
    std::vector<SlaiPatrolEntry> patrolEntries;
    std::deque<glm::vec3> patrolRoute;
    size_t patrolCursor=0;
    LO* patrolTarget=nullptr;
    float patrolTargetS=0, patrolNext=0, patrolStarted=0, patrolRetry=0;
    int patrolTargetDir=1;
    float actualSpeed = 0.0f;
    // A bounded jump owns locomotion until actual touchdown, never the curve height.
    bool jumping = false, jumpRecoveryAirborne = false;
    bool authoredFlight=false;
    float flightHorizontalLimit=700.f;
    float jumpStarted = 0, jumpDeadline = 0, nextJump = 0;
    // A high jump has one physical launch and one bounded mid-air impulse.
    bool roofSecondPending = false, roofFlight = false;
    float roofSecondAt = 0;
    glm::vec3 roofApex{0};
    LO* jumpPath = nullptr;
    glm::vec3 jumpGoal{0.0f};
    float jumpS = 0;
    int jumpDir = 1;
    // Local vertical link: walk to a checked launch point, then revalidate the arc.
    bool verticalApproach=false, verticalFlight=false, verticalAway=false;
    float verticalUntil=0, nextVertical=0;
    glm::vec3 verticalFrom{0}, verticalTo{0}, verticalIntent{0};
    const char* verticalState="jump";
    float nextPadScan = 0;
    std::vector<OID> reportedPads;
    int padOid=-1,padMode=-1,padFlightOid=-1,padAvoidOid=-1;
    float padAvoidUntil=0.f,padAdoptProbe=0.f;
    bool padFlightExit=false;
    float padFlightEnd=0.f,padNativeMotionAt=-1e6f,padWantedXY=0.f,padBeforeXY=0.f;
    float padActualTravel=0.f;
    unsigned padNativeTicks=0;
    int padLastOid=-1;
    const char* padStatus="No pad flight";
    glm::vec3 padLaunchFeet{0},padLastTarget{0};
    SlaiRouteProgress padProgress;
    glm::vec3 padTakeoff{0},padLanding{0},padFlightFrom{0},padAvoidFrom{0};
    float padUntil=0.f,padCheck=0.f,padArrivedAt=-1.f;
    glm::vec3 padIntent{0};
    std::deque<glm::vec3> padRoute;
    glm::vec3 pos{0.0f};
    bool fPosition = false;
};
std::deque<LIVE> s_alive; // addresses of individual health counters remain stable
struct SlaiStimulus {unsigned serial;uint32_t world;float time;int kind;glm::vec3 pos;};
std::deque<SlaiStimulus> s_slaiStimuli;
unsigned s_slaiStimulusSerial=0;
const char* SlaiStimulusName(int k){switch(k){case 1:return "Broken object";case 2:return "New coins";case 3:return "Player reached higher ground";default:return "None";}}

std::vector<const cane::mods::Guest*> s_pendingSlai;
cane::mods::Guest s_slaiWorldGuest;
void SyncSlaiProfile(const LIVE& l){
    if(!l.fSlai||!s_slaiProfileLoaded)return;
    s_slaiProfile.hp=std::clamp(l.hp,0,SlaiMaxHP());s_slaiProfile.coins=slainet::clampWallet(l.coins);
    SaveSlaiProfile();
}
bool BuySlaiUpgrade(LIVE& l,int id,float now){
    if(id<0||id>=slainet::Count||!l.hasSpawn||l.hp<=0)return false;
    s_slaiProfile.hp=l.hp;s_slaiProfile.coins=l.coins;
    if(!s_slaiProfile.buy(static_cast<slainet::Upgrade>(id)))return false;
    l.hp=s_slaiProfile.hp;l.coins=s_slaiProfile.coins;
    if(ACTOR* pa=PactorFromLo(l.plo))SetDmgCapacity(pa,SlaiMaxHP());
    std::printf("SlaiNet: PURCHASE %s -%d coins; wallet %d/%d; HP %d/%d; upgrades 0x%X\n",slainet::items[id].name,slainet::items[id].cost,l.coins,slainet::walletMax,l.hp,SlaiMaxHP(),s_slaiProfile.mask);
    const int bought=id;l.shopGoal=-1;
    ++s_slaiPurchaseSerial;
    s_slaiPurchaseNote=std::string("Slai bought ")+slainet::items[id].name+" (-"+std::to_string(slainet::items[id].cost)+" coins)";
    s_slaiSessionHistory.push_back(s_slaiPurchaseNote);if(s_slaiSessionHistory.size()>20)s_slaiSessionHistory.pop_front();
    if(SaveSlaiProfile()){
        const std::string file=s_slaiProfilePath+".purchases.log";
        if(FILE* f=std::fopen(file.c_str(),"a")){
            std::fprintf(f,"world=%d t=%.1f | %s | -%d | wallet=%d | HP=%d/%d | upgrades=0x%X\n",g_transition.iwrecCur,now,slainet::items[bought].name,slainet::items[bought].cost,l.coins,l.hp,SlaiMaxHP(),s_slaiProfile.mask);
            std::fclose(f);
        }
    }
    return true;
}
void StepSlaiShop(LIVE& l,float now){
    if(now<l.nextShop)return;
    l.nextShop=now+12.f;
    if(!s_slaiAutoBuy||l.order!=slainet_ui::Order::Auto||std::getenv("SLY2N_SLAINET_NOAUTO")||!l.hasSpawn||l.hp<=0||l.jumping||l.fleeing||l.attackTarget||l.swingClip||now<l.hurtUntil||now<l.pickupUntil)return;
    // Select a goal and save for it; don't spend small sums every time a cheaper item becomes affordable.
    if(l.shopGoal<0||!s_slaiProfile.eligible(static_cast<slainet::Upgrade>(l.shopGoal))){
        const bool wounded=l.hp*2<SlaiMaxHP();
        const slainet::Upgrade order[]={wounded?slainet::Vitality1:slainet::TreasureHunter,slainet::Vitality1,slainet::Vampirism,slainet::FastRun,slainet::Strength,slainet::Vitality2,slainet::SixthSense,slainet::DesperateMeasures,slainet::TreasureHunter};
        l.shopGoal=-1;
        for(auto u:order)if(s_slaiProfile.eligible(u)){l.shopGoal=u;break;}
        if(l.shopGoal>=0)std::printf("SlaiNet: saving for %s (%d coins)\n",slainet::items[l.shopGoal].name,slainet::items[l.shopGoal].cost);
    }
    if(l.shopGoal<0)return;
    BuySlaiUpgrade(l,l.shopGoal,now);
}
const cane::mods::Guest* s_spawningSlai = nullptr;
LO* s_readyPlayer = nullptr;
float s_readyAt = 0.0f;
uint32_t s_serial = 0;
std::mt19937 s_rng{0x534C4149u};
constexpr float c_sSlaiWalk = 350.0f;
constexpr float c_sSlaiRunCycle = 700.0f;
constexpr float c_sSlaiFleeLeg = 1000.0f;
constexpr float c_sSlaiFleeReserve = 300.0f;
float SlaiFleeLegTime(float distance)
{
    // Allow for turns and slower terrain, not just full-speed straight running.
    return std::clamp(distance/(SlaiRunSpeed()*0.5f)+0.8f,0.8f,4.0f);
}
constexpr float c_sSlaiDetect = 2500.0f;
constexpr float c_sSlaiObserve = 1400.0f; // original Carmelita detection range
constexpr float c_sSlaiSafe = 3000.0f;
constexpr float c_sSlaiFollowStop = 900.0f, c_sSlaiFollowResume = 1500.0f;
// Preserve the original comfortable visit distance; visibility alone no longer starts flight.
constexpr float c_sSlaiVisitStop = 1500.0f, c_sSlaiVisitResume = 2100.0f;
constexpr float c_sSlaiVisitRange = 6000.0f;
constexpr float c_gSlaiVisual = 0.70710678f; // original Carmelita 90 degree horizontal FOV, not camera
constexpr int c_oidSlaiCarmThreat = 7727; // Carmelita's R2 gesture
bool FSlaiCarmGestureThreat(bool visible,int anim,float heading,float dx,float dy)
{
    if(!visible||anim!=c_oidSlaiCarmThreat)return false;
    const float t2=dx*dx+dy*dy;
    return t2<1.f || std::cos(heading)*dx+std::sin(heading)*dy>=c_gSlaiVisual*std::sqrt(t2);
}
constexpr float c_gSlaiFollowChance = 0.30f;
constexpr float c_gSlaiVisitChance = 0.30f;
// Guard projectile damage cadence, not the guard's native firing animation cadence.
constexpr float c_tSlaiGuardShotInterval = 2.5f;
constexpr float c_tSlaiGuardShotRecovery = 1.6f;
constexpr float c_tSlaiGuardShotGroundStun = 0.85f;
float SlaiGuardShotStun(float clipTime, bool airborne)
{
    return airborne ? clipTime : std::min(clipTime,c_tSlaiGuardShotGroundStun);
}
float SlaiGuardShotDeadline(float now,float hurtUntil)
{
    return std::max(now+c_tSlaiGuardShotInterval,hurtUntil+c_tSlaiGuardShotRecovery);
}
float RandomRange(float a, float b) { return std::uniform_real_distribution<float>(a,b)(s_rng); }
// A curiosity roll starts a bounded episode, never a per-frame lottery.
// A failed roll or a finished episode creates an independent exploration window.
bool StepSlaiCuriosity(LIVE& l,float now,bool eligible,bool tracking)
{
    if(l.followDeadline>0)
    {
        if(tracking&&now<l.followDeadline)return true;
        l.followDeadline=0;
        l.nextCuriosity=now+RandomRange(25,45);
        return false;
    }
    if(!eligible||now<l.nextCuriosity||now<l.socialCooldown)return false;
    if(RandomRange(0,1)<c_gSlaiFollowChance)
    {
        l.followDeadline=now+RandomRange(10,20);
        return true;
    }
    l.nextCuriosity=now+RandomRange(25,45);
    return false;
}
void ResetSocial(LIVE& l,float now,bool pause)
{
    l.following=false;l.followHolding=false;l.visiting=false;
    l.holdUntil=0;l.lastPlayerSeen=0;l.visitDeadline=0;l.visitEnd=0;
    l.nextVisit=now+RandomRange(60,120);
    l.socialCooldown=pause?now+RandomRange(10,20):0;
    l.followDeadline=0;l.nextCuriosity=pause?now+RandomRange(25,45):now;
    l.freeUntil=0;l.nextLocal=now;
}
float SlaiExploreTime() {
    const float r=RandomRange(0,1);
    return r<0.20f?RandomRange(5,12):r<0.75f?RandomRange(15,38):RandomRange(40,75);
}
float SlaiRestTime() {
    const float r=RandomRange(0,1);
    return r<0.45f?RandomRange(2,5):r<0.90f?RandomRange(6,13):RandomRange(14,24);
}
float ClipTime(ASEG* a, float fallback) { return a && a->asegd.tMax > 0.05f ? std::clamp(a->asegd.tMax,0.1f,5.0f) : fallback; }

std::string WorldNameOf(int iwrec)
{
    const auto& awrec = AwrecWorlds();
    return iwrec >= 0 && iwrec < int(awrec.size()) ? g_disc.SzWorldName(awrec[std::size_t(iwrec)].fk.isector) : std::string();
}

bool WantsSlai(const cane::mods::Guest& g);
// the guests of a world ("*": the command line's, every world)
std::vector<const cane::mods::Guest*> GuestsOf(const std::string& world)
{
    std::vector<const cane::mods::Guest*> a;
    const cane::mods::Guest* slai=nullptr; int rank=0;
    for (const cane::mods::Guest& g : g_disc.Aguest()){
        if(WantsSlai(g)){
            const int r=!world.empty()&&g.world==world?3:g.world=="*"?2:1;
            if(r>rank){rank=r;slai=&g;} continue;
        }
        if(!world.empty()&&(g.world==world||g.world=="*"))a.push_back(&g);
    }
    if(slai)a.push_back(slai); // one configured Slai across compatible loaded worlds
    return a;
}

int IwrecFrom(const cane::mods::Guest& g)
{
    const int iwrec = IwrecOfWorldArg(g.from);
    return iwrec >= 0 && !FModWorldRecord(iwrec) ? iwrec : -1;   // (installed levels only: a kept world is read from the disc)
}

bool FPrint() { return std::getenv("SLY2N_GUESTPRINT") != nullptr; }

void PlaceAt(LO* plo, const glm::vec3& pos, float rad)
{
    if (!FCidDerivedFrom(plo->Cid(), 0x30)) return;
    ALO* palo = static_cast<ALO*>(plo);
    const glm::mat3 m(glm::vec3(std::cos(rad), std::sin(rad), 0.0f), glm::vec3(-std::sin(rad), std::cos(rad), 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    if (STEP* pstep = PstepFromLo(plo))
    {
        // (as a teleport places a guard: actor.cpp TeleportLo, orig 0x2052E0)
        if (FModSlaiGuest(plo)) { SetStepRotation(pstep,m); SetStepPos(pstep,pos-m*glm::vec3(pstep->vecBase)); }
        else { SetStepPos(pstep,pos-m*glm::vec3(pstep->vecBase)); SetStepRotation(pstep,m); }
        SetAloVelocityTo(palo, glm::vec3(0.0f));
        SetAloAngVelocityTo(palo, glm::vec3(0.0f));
        pstep->pxpFloor = nullptr;
        return;
    }
    SetAloRotation(palo, m);
    SetAloPos(palo, pos);
}

void Place(LO* plo, const cane::mods::Guest& g)
{
    PlaceAt(plo, glm::vec3(g.at[0], g.at[1], g.at[2]), glm::radians(g.heading));
}

bool WantsSlai(const cane::mods::Guest& g)
{
    return g.id == "slai" || g.id.rfind("slai-", 0) == 0 || g.name == "Slai";
}
bool IsSlai(const cane::mods::Guest& g, const LO* plo)
{
    return FCidDerivedFrom(plo->Cid(), 0x35) && WantsSlai(g);
}

// Native patrol path curves guide a physical STEP actor, not a GUARD cast.
std::vector<LO*> PatrolPaths(SW* psw)
{
    std::vector<LO*> paths;
    auto scan = [&](const CMDLIST* list) {
        if (!list) return;
        for (const auto& cmd : list->acmd) if (cmd && cmd->op == 6)
        {
            LO* path=PloFindSwObjectByOid(psw,cmd->oid);
            const CRV* c=PcrvFromLo(path);
            if (path && c && c->as.size()>=2 && c->as.back()-c->as.front()>80 &&
                std::find(paths.begin(),paths.end(),path)==paths.end()) paths.push_back(path);
        }
    };
    for (const auto& obj:psw->aploAll)
    {
        LO* o=obj.get(); if(!o) continue;
        if(o->Cid()==0x71 && o->oid==0x2CB) scan(static_cast<CMDLIST*>(o));
        if(FCidDerivedFrom(o->Cid(),0x38)) if(GUARD* g=PguardFromLo(o)) scan(g->pcmdlistPatrol);
    }
    return paths;
}
bool GroundConnection(const glm::vec3& from,const glm::vec3& to);
LO* FindPatrol(SW* psw,const glm::vec3& anchor,float& bestS,LO* exclude=nullptr,float maxDistance=std::numeric_limits<float>::max(),bool sameFloor=false)
{
    LO* best=nullptr; float bestDist=maxDistance;
    for(LO* path:PatrolPaths(psw))
    {
        if(path==exclude) continue;
        const CRV* c=PcrvFromLo(path);
        glm::vec3 q(0); float s=0;
        NearestCrvAll(c,anchor,&q,nullptr,nullptr,&s);
        if(!FDropOnGround(&q,100,-250,false)) continue;
        const float d=glm::length(q-anchor);
        if(sameFloor&&(!std::isfinite(s)||!std::isfinite(d)||std::abs(q.z-anchor.z)>45.f||d>=bestDist||!GroundConnection(anchor,q)))continue;
        if(std::isfinite(s)&&std::isfinite(d)&&d<bestDist){best=path;bestDist=d;bestS=s;}
    }
    return best;
}

// Read-only discovery of potential upward bounce-pad links. Symbol 1088 is
// the destination used by the authored bounce-pad scripts (pad.cpp). A PAD
// alone is not proof that its script launches actors; never run its events here.
void ScanSlaiPads(SW* psw, LIVE& l)
{
    if (g_clock.t < l.nextPadScan) return;
    l.nextPadScan = g_clock.t + 5.0f;
    for (const auto& obj : psw->aploAll)
    {
        LO* pad = obj.get();
        if (!pad || pad->Cid() != 0x53 || !pad->fInWorld || pad->fRemoved || !pad->pframe) continue;
        CRef* ref = pad->pframe->PrefFindBinding(1088, 1);
        if (!ref || ref->m_tagk != TAGK_Vector) continue;
        const glm::vec3 from = PosAloCenter(static_cast<ALO*>(pad));
        const glm::vec3 to = ref->GetVector();
        if (!std::isfinite(to.x) || !std::isfinite(to.y) || !std::isfinite(to.z) || to.z <= from.z + 40.0f) continue;
        if (std::find(l.reportedPads.begin(), l.reportedPads.end(), pad->oid) != l.reportedPads.end()) continue;
        // A map may have an authored pad but no nearby GUARD patrol.
        // Discover the binding now; validate its real landing floor when planning.
        l.reportedPads.push_back(pad->oid);
        std::printf("Slai: discovered upward pad %d from %.0f %.0f %.0f to %.0f %.0f %.0f\n",
                    pad->oid, from.x, from.y, from.z, to.x, to.y, to.z);
    }
}

// Slai deals damage through StrikeSlai's explicit guard-only contact.
// Do not leave the original player's cane collision (tag 332) active.
void SlaiCaneOff(LIVE& l)
{
    ALO* palo=static_cast<ALO*>(l.plo);
    // Reset the inherited whole-body offensive mode without removing body geometry.
    if(palo->psort && ((Sort(palo).grf148 >> 24) & 3))SetAloEntryMode(palo,0);
    for(auto& e:palo->asoe)if(e.tag==332){
        if(!e.f50)SetSoeOff(palo,&e);
        e.id=0; // the cane may be re-enabled by a native animation event
    }
}
struct SlaiCaneScope {
    LIVE& l;
    ~SlaiCaneScope(){SlaiCaneOff(l);}
};
void PlayClip(LIVE& l, ASEG* want, bool loop = true, float rate = 1.0f)
{
    if (!want) want = l.idle;
    if (!want) return;
    ALO* palo = static_cast<ALO*>(l.plo);
    ASEGA* previous = l.playing && l.playing != want ? PasegaFindAseg(l.playing,palo) : nullptr;
    if (ASEGA* a = PasegaFindAseg(want, palo))
    {
        if (previous) RetractAsega(previous);
        l.playing=want;
        if (std::abs(a->svtLocal - rate) > 0.035f) SetAsegaSpeed(a, rate);
        return;
    }
    if (ASEGA* a = PasegaApplyAseg(want, palo, 0.0f, rate, loop ? 9 : 33))
    {
        SetAsegaPriority(a, 20);
        if (previous) RetractAsega(previous);
        l.playing=want;
        SetAsegaSeekTime(a, g_clock.t + 0.12f);
    }
}
void PlaySlai(LIVE& l, bool moving) { PlayClip(l, moving ? l.walk : l.idle); }
void RestartClip(LIVE& l, ASEG* clip)
{
    if (clip) if (ASEGA* a = PasegaFindAseg(clip, static_cast<ALO*>(l.plo))) RetractAsega(a);
    PlayClip(l, clip, false);
}
void CancelSlaiTheft(LIVE& l,float now){
    if(!l.theftPhase)return;
    if(l.theftPhase==2&&l.theftClip&&l.playing==l.theftClip){
        if(ASEGA* a=PasegaFindAseg(l.theftClip,static_cast<ALO*>(l.plo)))RetractAsega(a);
        l.playing=nullptr;
    }
    l.theftPhase=0;l.theftPlayer=nullptr;l.theftTaken=false;l.theftCommitted=false;l.theftDeadline=0;
    l.theftNext=now+(s_slaiMood==SlaiMood::Daring?RandomRange(45.f,90.f):RandomRange(90.f,150.f));
}
void CancelSlaiSwing(LIVE& l)
{
    if(l.playing && std::find(l.attacks.begin(),l.attacks.end(),l.playing)!=l.attacks.end()) {
        if(ASEGA* a=PasegaFindAseg(l.playing,static_cast<ALO*>(l.plo)))RetractAsega(a);
        l.playing=nullptr;
    }
    if(l.prankActive){l.prankNext=g_clock.t+RandomRange(30.f,60.f);l.prankDeadline=0.f;}
    l.attackUntil=0;l.strikeAt=0;l.swingComboAt=0;l.struck=true;l.swingClip=nullptr;l.prankActive=false;
    SlaiCaneOff(l);
}
// Isolated policy: sample the actual clip clock, not the global clock for the strike.
// A missing/invalid or interrupted animation must never produce a delayed hit.
// Ground combo policy: approximate the native combo window until the four
// guest clips' actual event 0x164 timings are available. One hit per clip.
constexpr float kSlaiComboFraction=0.85f;
constexpr float kSlaiStrikeRange=195.f;
constexpr float kSlaiStartRange=215.f;
bool SlaiComboReady(bool struck,float t,float window){return struck&&window>0.f&&std::isfinite(t)&&t>=window;}
enum class SlaiSwingPhase { Cancel, Wait, Strike };
SlaiSwingPhase SlaiSwingSample(bool active,bool grounded,bool struck,float clipTime,float contactTime,float now,float deadline)
{
    if(!active||!grounded||!std::isfinite(clipTime)||clipTime<0.f||now>=deadline)return SlaiSwingPhase::Cancel;
    return !struck&&clipTime>=contactTime?SlaiSwingPhase::Strike:SlaiSwingPhase::Wait;
}
bool StartSlaiSwing(LIVE& l,float now)
{
    ALO* palo=static_cast<ALO*>(l.plo);
    if(l.attacks.empty())return false;
    size_t start=std::uniform_int_distribution<size_t>(0,l.attacks.size()-1)(s_rng);
    // Alternate available original clips in a stable sequence during a combo.
    for(size_t i=0;i<l.attacks.size();++i)if(l.attacks[i]&&l.attacks[i]->oid==l.lastSwingOid){start=(i+1)%l.attacks.size();break;}
    // Do not assume these asset IDs are the native directional-mode order.
    for(int pass=0;pass<2;++pass)for(size_t i=0;i<l.attacks.size();++i){
        ASEG* clip=l.attacks[(start+i)%l.attacks.size()];
        if(!clip|| (pass==0&&clip->oid==l.lastSwingOid))continue;
        const float duration=clip->asegd.tMax;
        if(!std::isfinite(duration)||duration<0.1f||duration>5.f)continue;
        // Never reuse an ASEGA that may still be retracting from a previous swing.
        if(PasegaFindAseg(clip,palo))continue;
        ASEGA* previous=l.playing?PasegaFindAseg(l.playing,palo):nullptr;
        // One-shot, snap from t=0 (same 0x20 flag used by the native puppet).
        ASEGA* a=PasegaApplyAseg(clip,palo,0.f,1.f,0x20);
        if(!a)continue;
        SetAsegaPriority(a,20);
        if(previous&&previous!=a)RetractAsega(previous);
        l.playing=clip;l.swingClip=clip;l.lastSwingOid=clip->oid;
        l.struck=false;l.strikeAt=duration*0.45f;l.swingComboAt=duration*kSlaiComboFraction;
        l.attackUntil=now+duration+0.25f; // watchdog only; strike uses animation time
        l.nextAttack=now+duration*kSlaiComboFraction;
        SlaiCaneOff(l);
        if(FPrint())std::printf("Slai: attack ASEG %d, duration %.2f\n",clip->oid,duration);
        return true;
    }
    l.nextAttack=now+0.35f;
    return false;
}
void CancelSlaiBinoculars(LIVE& l)
{
    if(l.binocularPhase){l.binocularPhase=0;l.binocularUntil=0;l.restUntil=0;}
}
bool StepSlaiBinoculars(LIVE& l,float now)
{
    if(l.binocularPhase==1 && now>=l.binocularUntil){
        l.binocularPhase=2;
        l.binocularUntil=now+ClipTime(l.binocularOut,0.5f);
        RestartClip(l,l.binocularOut);
    }
    if(l.binocularPhase==2 && now>=l.binocularUntil){l.binocularPhase=0;l.binocularUntil=0;}
    return l.binocularPhase!=0;
}
void FaceSlai(LIVE& l, const glm::vec3& target, float dt)
{
    const glm::vec3 d = target - l.pos;
    if (d.x*d.x+d.y*d.y < 1.0f) return;
    const float wanted = std::atan2(d.y,d.x);
    l.heading += std::clamp(std::remainder(wanted-l.heading, 6.2831853f), -6.0f*dt, 6.0f*dt);
}
float Distance(const glm::vec3& a,const glm::vec3& b) { return glm::length(a-b); }
using SlaiError=slainet_memory::Error;
float SlaiErrorTemperament(const LIVE& l){
    const auto mood=slainet_ui::effectivePersonality(s_slaiMood,l.order==slainet_ui::Order::Auto);
    switch(mood){case SlaiMood::Scared:return 1.5f;case SlaiMood::Daring:return 0.6f;case SlaiMood::Lovely:return 0.85f;default:return 1.f;}
}
void LearnSlaiError(const LIVE& l,SlaiError kind,const glm::vec3& from,const glm::vec3& to,const LO* guard=nullptr){
    s_slaiMemory.mistake(kind,MemPoint(from),MemPoint(to),SlaiErrorTemperament(l),guard?int(guard->oid):-1,guard?int(guard->oidInstance):-1);
}
bool AvoidSlaiError(SlaiError kind,const glm::vec3& from,const glm::vec3& to){return s_slaiMemory.avoid(kind,MemPoint(from),MemPoint(to));}
float SlaiErrorRisk(SlaiError kind,const glm::vec3& from,const glm::vec3& to){return s_slaiMemory.risk(kind,MemPoint(from),MemPoint(to));}
void RememberSlaiFailure(LIVE& l,const glm::vec3& pos,bool jump,float now)
{
    if(!std::isfinite(pos.x)||!std::isfinite(pos.y)||!std::isfinite(pos.z))return;
    // External interruptions are not evidence that the route itself is bad.
    if(now<l.hurtUntil||(jump&&l.jumping&&l.memoryJumpInterrupted))return;
    const auto origin=jump&&l.jumping?l.memoryJumpFrom:!jump&&l.memoryWalkActive&&Distance(pos,l.memoryWalkTo)<110.f?l.memoryWalkFrom:l.pos;
    LearnSlaiError(l,jump?SlaiError::Jump:SlaiError::Walk,origin,pos);
    auto& mem=l.failedGoals;
    mem.erase(std::remove_if(mem.begin(),mem.end(),[&](const SlaiFailedGoal& f){
        return f.until<=now||(f.jump==jump&&Distance(f.pos,pos)<75.f);
    }),mem.end());
    mem.push_back({pos,now+(jump?20.f:30.f),jump});
    if(mem.size()>12)mem.pop_front();
    if(FPrint())std::printf("Slai: remembered failed %s goal %.0f %.0f %.0f\n",jump?"jump":"walk",pos.x,pos.y,pos.z);
}
bool SlaiFailedGoalNear(const LIVE& l,const glm::vec3& q,bool jump,float now)
{
    if(AvoidSlaiError(jump?SlaiError::Jump:SlaiError::Walk,l.pos,q))return true;
    if(AvoidSlaiError(SlaiError::Water,l.pos,q)&&Distance(l.pos,q)>110.f)return true;
    for(const auto& f:l.failedGoals){
        if(f.jump!=jump||f.until<=now||Distance(q,f.pos)>90.f)continue;
        // Do not trap the actor inside a rejected walking area: allow moving out.
        if(jump||Distance(q,f.pos)<=Distance(l.pos,f.pos)+15.f)return true;
    }
    return false;
}
// Native line test, using the same static-world filters as the guard detector.
bool SlaiClearLine(const glm::vec3& a, const glm::vec3& b)
{
    const glm::vec3 mn=glm::min(a,b), mx=glm::max(a,b);
    std::vector<SOE*> blockers;
    for (OXA* ox : g_physw.apoxaActive)
    {
        if (!ox || (ox->grf&4) || mx.x<ox->posMin.x || ox->posMax.x<mn.x || mx.y<ox->posMin.y || ox->posMax.y<mn.y || mx.z<ox->posMin.z || ox->posMax.z<mn.z) continue;
        for (SOE* e : ox->apsoe)
        {
            if (!e || e->f48 || !e->palo) continue;
            bool actor=false;
            for (const LO* par=e->palo; par; par=par->paloParent) if (FCidDerivedFrom(par->Cid(),0x33)) { actor=true; break; }
            if (!actor && blockers.size()<256) blockers.push_back(e);
        }
    }
    LSG hit;
    return blockers.empty() || !PsoeHitTestLineObjects(0,a,b,blockers,&hit);
}
// Actual feet position from the root transform, rather than stale floor contact or a curve.
glm::vec3 SlaiFeet(LO* plo)
{
    ALO* a=static_cast<ALO*>(plo);
    if(STEP* step=PstepFromLo(plo))
        if(const XF* x=PxfObj(a)) return glm::vec3(x->matWorld*glm::vec4(glm::vec3(step->vecBase),1));
    return PosAloCenter(a)-glm::vec3(0,0,75);
}
// A short ground-tested transition: reject gaps, vertical discontinuities and walls.
bool SlaiWetPoint(const glm::vec3& q)
{
    const glm::vec3 a=q+glm::vec3(0,0,3), b=q+glm::vec3(0,0,75);
    for(OXA* ox:g_physw.apoxaActive){
        if(!ox||!ox->pso||ox->pso->Cid()!=0x59||q.x<ox->posMin.x||q.x>ox->posMax.x||q.y<ox->posMin.y||q.y>ox->posMax.y||b.z<ox->posMin.z||a.z>ox->posMax.z)continue;
        for(SOE* e:ox->apsoe){if(!e||e->f50)continue;LSG hits[8];if(ClipSegmentEntry(e,a,b,8,hits)>0)return true;}
    }
    return false;
}
bool GroundConnection(const glm::vec3& from,const glm::vec3& to)
{
    glm::vec3 last=from;
    const float dist=glm::length(glm::vec2(to-from));
    const int count=std::clamp(int(std::ceil(dist/30.0f)),1,32);
    for(int i=1;i<=count;++i)
    {
        glm::vec3 q=glm::mix(from,to,float(i)/count);
        q.z=last.z;
        if(!FDropOnGround(&q,50,-70,false)||std::abs(q.z-last.z)>35||SlaiWetPoint(q)) return false;
        if(!SlaiClearLine(last+glm::vec3(0,0,65),q+glm::vec3(0,0,65))) return false;
        // A center ray alone can pass a corner even while the body gets caught.
        const glm::vec2 travel(q-last); const float len=glm::length(travel);
        if(len>1){const glm::vec2 side(-travel.y/len,travel.x/len);
            for(float width:{-22.0f,22.0f}){const glm::vec3 offset(side*width,55);if(!SlaiClearLine(last+offset,q+offset))return false;}}
        last=q;
    }
    return std::abs(last.z-to.z)<65;
}
// A wider, two-height corridor for sprinting. Follow the sampled floor so a
// legitimate ramp is not treated as a low wall. This is a conservative ray
// approximation of body clearance, not a full collision-shape sweep.
bool SlaiEscapeConnection(const glm::vec3& from,const glm::vec3& to,float widthLimit=32.f)
{
    if(!GroundConnection(from,to))return false;
    const glm::vec2 travel(to-from);const float span=glm::length(travel);
    if(span<1.f)return true;
    const glm::vec2 side(-travel.y/span,travel.x/span);
    glm::vec3 last=from;
    const int count=std::clamp(int(std::ceil(span/55.f)),1,12);
    for(int i=1;i<=count;++i){
        glm::vec3 q=glm::mix(from,to,float(i)/count);q.z=last.z;
        if(!FDropOnGround(&q,50,-70,false)||SlaiWetPoint(q))return false;
        for(float width:{-widthLimit,0.f,widthLimit}){
            const glm::vec3 low(side*width,24.f);
            if(!SlaiClearLine(last+low,q+low))return false;
            if(width!=0.f){const glm::vec3 high(side*width,65.f);
                if(!SlaiClearLine(last+high,q+high))return false;}
        }
        last=q;
    }
    return true;
}
// Trace a long ground leg in small increments, following actual floor height.
// No endpoint-only ground projection: ramps may change elevation over 1000 units.
// This also serves as the rolling 300-unit collision lookahead.
bool SlaiTraceEscapeLeg(const glm::vec3& from,const glm::vec3& to,glm::vec3& end)
{
    const glm::vec2 travel(to-from);const float span=glm::length(travel);
    if(!std::isfinite(span)||span>c_sSlaiFleeLeg+1.f)return false;
    end=from;if(span<1.f)return true;
    const glm::vec2 side(-travel.y/span,travel.x/span);
    const int count=std::clamp(int(std::ceil(span/30.f)),1,34);
    glm::vec3 last=from;
    for(int i=1;i<=count;++i){
        glm::vec3 q=glm::mix(from,to,float(i)/count);q.z=last.z;
        if(!FDropOnGround(&q,50,-70,false)||std::abs(q.z-last.z)>35.f||SlaiWetPoint(q))return false;
        if(!SlaiClearLine(last+glm::vec3(0,0,65),q+glm::vec3(0,0,65)))return false;
        for(float width:{-32.f,0.f,32.f}){
            const glm::vec3 low(side*width,24.f);
            if(!SlaiClearLine(last+low,q+low))return false;
            if(width!=0.f){const glm::vec3 high(side*width,65.f),mid(side*(width*22.f/32.f),55.f);
                if(!SlaiClearLine(last+high,q+high)||!SlaiClearLine(last+mid,q+mid))return false;}
        }
        last=q;end=last; // also expose the last safe sample on a failed lookahead
    }
    end=last;return true;
}
bool SlaiFleeLookahead(const glm::vec3& from,const glm::vec3& goal)
{
    const float span=glm::length(glm::vec2(goal-from));
    if(!std::isfinite(span))return false;
    const float ratio=span>c_sSlaiFleeReserve?c_sSlaiFleeReserve/span:1.f;
    const glm::vec3 probe=glm::mix(from,goal,ratio);glm::vec3 end(0);
    return SlaiTraceEscapeLeg(from,probe,end)&&(ratio<1.f||std::abs(end.z-goal.z)<65.f);
}
// Try long legs first, with at most nine candidate corridors per attempt.
// Extension attempts are biased along the existing leg and never replace it
// with a shorter or backwards goal just because a new roll is available.
bool SlaiLongFleeGoal(LIVE& l,const glm::vec3& threat,glm::vec3& out,bool extend)
{
    glm::vec2 forward=glm::vec2(extend?l.freeGoal-l.pos:l.pos-threat);
    const float oldRemaining=extend?glm::length(forward):0.f;
    if(glm::length(forward)<1.f)forward=glm::vec2(std::cos(l.heading),std::sin(l.heading));
    else forward=glm::normalize(forward);
    const float base=Distance(l.pos,threat);
    glm::vec3 fallback(0);float fallbackRisk=101.f;
    for(float length:{c_sSlaiFleeLeg,700.f,450.f}){
        if(extend&&length<oldRemaining+100.f)continue;
        for(float angle:{0.f,0.52f,-0.52f}){
            const glm::vec2 v(forward.x*std::cos(angle)-forward.y*std::sin(angle),forward.x*std::sin(angle)+forward.y*std::cos(angle));
            if(g_clock.t<l.fleeBlockedUntil&&Distance(l.pos,l.fleeBlockedOrigin)<220.f&&glm::dot(v,l.fleeBlockedDir)>0.65f)continue;
            const glm::vec3 wanted=l.pos+glm::vec3(v*length,0);glm::vec3 q(0);
            const bool full=SlaiTraceEscapeLeg(l.pos,wanted,q);
            const float reached=glm::length(glm::vec2(q-l.pos));
            // A wall at the end of a long leg need not invalidate its safe prefix.
            if(!full){
                if(reached<350.f||(extend&&reached<oldRemaining+100.f))continue;
                // Leave a margin before the last valid sample; revalidate lookahead in motion.
                glm::vec3 trimmed(0);
                if(!SlaiTraceEscapeLeg(l.pos,l.pos+(q-l.pos)*((reached-60.f)/reached),trimmed))continue;
                q=trimmed;
                if(extend&&Distance(l.pos,q)<oldRemaining+100.f)continue;
            }
            if(SlaiFailedGoalNear(l,q,false,g_clock.t))continue;
            if(g_clock.t<l.blockedUntil&&Distance(q,l.blockedPos)<100.f)continue;
            if(Distance(q,threat)<base+25.f)continue;
            if(extend&&Distance(q,threat)<Distance(l.freeGoal,threat)+25.f)continue;
            const float risk=SlaiErrorRisk(SlaiError::Escape,l.pos,q);
            if(risk>0.f){if(risk<fallbackRisk){fallback=q;fallbackRisk=risk;}continue;}
            out=q;return true;
        }
    }
    if(fallbackRisk<101.f){out=fallback;return true;}
    return false;
}
bool SlaiWalkConnection(const LIVE& l,const glm::vec3& from,const glm::vec3& to)
{
    return SlaiEscapeConnection(from,to,l.fleeing?32.f:22.f);
}
void SlaiDrive(LIVE& l,const glm::vec3& desired,float speed,float dt)
{
    STEP* step=PstepFromLo(l.plo); if(!step)return;
    ALO* a=step->palo;
    glm::vec3 v=desired-l.pos; v.z=0;
    const float len=glm::length(v);
    if(len>1 && speed>0)
    {
        if(!l.memoryWalkActive||Distance(desired,l.memoryWalkTo)>110.f){
            l.memoryWalkFrom=l.pos;l.memoryWalkTo=desired;l.memoryWalkActive=true;
        }
        l.commandedGoal=desired;l.hasCommandedGoal=true;
        FaceSlai(l,desired,dt);
        if(l.fleeing){
            // Brake briefly while turning sharply; never sprint sideways into a corner.
            const glm::vec2 dir=glm::vec2(v)/len;
            const float aligned=glm::dot(dir,glm::vec2(std::cos(l.heading),std::sin(l.heading)));
            speed*=std::clamp(0.45f+0.55f*aligned,0.25f,1.f);
        }
        v*=std::min(speed,len/std::max(dt,0.001f))/len;
    }
    else
    {
        v=glm::vec3(0);
        l.hasCommandedGoal=false;l.memoryWalkActive=false;
        if(step->pxpFloor) { const auto old=VelAloPos(a); SetAloVelocityTo(a,glm::vec3(0,0,old.z)); }
    }
    // STEP's floor solver uses negative desired velocity in the heading frame (as GUARD does).
    // Keep vertical integration, floor contacts, collision response and angular braking native.
    step->nMotion=0; step->fNoContacts=0;
    SetStepPhysHeading(a,l.heading);
    // Native floor fitting is opt-in until tested against the JT collision mesh.
    // Reuse its cached heading frame instead of six terrain probes per frame.
    if(std::getenv("SLY2N_SLAIFLOORFIT") && step->pxpFloor && speed>0.f && len>10.f){
        const float now=g_clock.t;
        if(now>=l.nextFloorFit || std::abs(std::remainder(l.heading-l.floorFitHeading,6.2831853f))>0.15f){
            l.nextFloorFit=now+0.25f;l.floorFitHeading=l.heading;l.floorFitValid=false;
            const glm::vec3 offset=glm::transpose(step->matHeading)*(l.pos-PosLoWorld(a));
            const glm::vec3 probes[3]={offset+glm::vec3(-24,-20,0),offset+glm::vec3(36,-20,0),offset+glm::vec3(0,30,0)};
            bool valid=true;float low=1e20f,high=-1e20f;
            for(const auto& probe:probes){glm::vec3 q=PosLoWorld(a)+step->matHeading*probe;
                if(!FDropOnGround(&q,40,-45,false)||SlaiWetPoint(q)){valid=false;break;}
                low=std::min(low,q.z);high=std::max(high,q.z);}
            if(valid&&high-low>5.f&&high-low<50.f){
                FitStepToFloor(a,-45.f,40.f,3,probes);
                l.floorFrame=step->matHeading;l.floorFitValid=l.floorFrame[2].z>0.8f;
            }
        }
        if(l.floorFitValid){step->matHeading=l.floorFrame;
            const glm::vec3 n=l.floorFrame[2];v.z=-(n.x*v.x+n.y*v.y)/n.z;
            const float total=glm::length(v);if(total>speed)v*=speed/total;
        }else SetStepPhysHeading(a,l.heading);
    }else l.floorFitValid=false;
    step->vecVel=-glm::transpose(step->matHeading)*v;
    WakeAlo(a);
}
// Ground animation reflects physical motion, not merely a requested destination.
bool SlaiUsefulTravel(float useful,float traveled,bool running)
{
    return useful>=(running?18.f:10.f)&&useful>=(running?0.45f:0.40f)*traveled;
}
void PlaySlaiTravel(LIVE& l,bool running,float now,float dt)
{
    const float actual=glm::length(glm::vec2(VelAloPos(static_cast<ALO*>(l.plo))));
    l.actualSpeed=glm::mix(l.actualSpeed,actual,std::min(dt*10.f,1.f));
    if(l.actualSpeed<25.f&&now-l.lastProgress>0.30f){PlaySlai(l,false);return;}
    PlayClip(l,running&&l.run?l.run:l.walk,true,
        std::clamp(l.actualSpeed/(running&&l.run?c_sSlaiRunCycle:c_sSlaiWalk),0.25f,1.15f));
}
// Short local steering: use actual floor samples rather than forcing a point on a curve.
bool LocalGoal(LIVE& l,const glm::vec3& desired,bool flee,bool explore,glm::vec3& out)
{
    glm::vec2 forward=glm::vec2(desired-l.pos);
    if(flee)forward=-forward;
    if(explore||glm::length(forward)<1)forward=glm::vec2(std::cos(l.heading),std::sin(l.heading));
    else forward=glm::normalize(forward);
    if(flee&&SlaiLongFleeGoal(l,desired,out,false))return true;
    float best=-1e20f;bool found=false;
    for(float angle:{0.0f,0.52f,-0.52f,1.05f,-1.05f,1.57f,-1.57f,2.35f,-2.35f,3.14f})
    for(float length:{flee?260.f:180.f,flee?125.f:95.f})
    {
        const glm::vec2 v(forward.x*std::cos(angle)-forward.y*std::sin(angle),forward.x*std::sin(angle)+forward.y*std::cos(angle));
        glm::vec3 q=l.pos+glm::vec3(v*length,0);
        if(!FDropOnGround(&q,60,-80,false)||!GroundConnection(l.pos,q))continue;
        if(g_clock.t<l.blockedUntil && Distance(q,l.blockedPos)<100 && Distance(q,l.blockedPos)<=Distance(l.pos,l.blockedPos)+20)continue;
        if(SlaiFailedGoalNear(l,q,false,g_clock.t))continue;
        float score=glm::dot(v,forward)*length-std::abs(angle)*12-1.5f*SlaiErrorRisk(SlaiError::Walk,l.pos,q);
        if(flee){
            const glm::vec2 heading(std::cos(l.heading),std::sin(l.heading));
            score+=35.f*glm::dot(v,heading)-2.f*SlaiErrorRisk(SlaiError::Escape,l.pos,q);
            if(g_clock.t<l.fleeBlockedUntil&&Distance(l.pos,l.fleeBlockedOrigin)<220.f)
                score-=240.f*std::max(0.f,glm::dot(v,l.fleeBlockedDir));
        }
        // Prefer a route with space on both sides, rather than scraping the wall.
        const glm::vec2 side(-v.y,v.x);
        bool room=true;
        for(float sign:{-1.f,1.f}){
            const glm::vec3 a=q+glm::vec3(0,0,65), b=a+glm::vec3(side*(sign*55.f),0);
            if(!SlaiClearLine(a,b)){score-=45.f;room=false;}
        }
        if(!explore)score+=(flee?1:-1)*(Distance(q,desired)-Distance(l.pos,desired));
        if(score>best&&(!flee||SlaiEscapeConnection(l.pos,q))){
            best=score;out=q;found=true;
            // Cheap common case: a clear straight sprint needs no search over all angles.
            if(flee&&angle==0.f&&length==260.f&&room&&g_clock.t>=l.fleeBlockedUntil&&
               glm::dot(v,glm::vec2(std::cos(l.heading),std::sin(l.heading)))>0.7f)return true;
        }
    }
    return found;
}
bool SamplePath(const CRV* c,float s,glm::vec3& q)
{
    if(!c || c->as.size()<2)return false;
    glm::vec3 tangent(0);
    s=c->fClosed?SWrapCrv(c,s):std::clamp(s,c->as.front(),c->as.back());
    EvalCrvS(c,s,&q,&tangent);
    return std::isfinite(q.x)&&std::isfinite(q.y)&&std::isfinite(q.z)&&FDropOnGround(&q,100,-250,false)&&!SlaiWetPoint(q);
}
float BoundS(const CRV* c,float s){return c->fClosed?SWrapCrv(c,s):std::clamp(s,c->as.front(),c->as.back());}
void RememberPath(LIVE& l,LO* path)
{
    if(!path)return;
    l.recentPaths.erase(std::remove(l.recentPaths.begin(),l.recentPaths.end(),path),l.recentPaths.end());
    l.recentPaths.push_back(path);
    if(l.recentPaths.size()>5)l.recentPaths.pop_front();
}
bool SwitchPath(SW* psw,LIVE& l,const glm::vec3* away,bool force)
{
    LO* best=nullptr;float bestS=0,bestScore=-1e20f;int bestDir=1;
    for(LO* path:PatrolPaths(psw))
    {
        if(path==l.path)continue;
        const CRV* c=PcrvFromLo(path);float ns=0;glm::vec3 raw(0),q(0);
        NearestCrvAll(c,l.pos,&raw,nullptr,nullptr,&ns);
        if(!std::isfinite(ns)||glm::length(glm::vec2(raw-l.pos))>150 || !SamplePath(c,ns,q))continue;
        const float dist=glm::length(q-l.pos);
        if(dist>150||std::abs(q.z-l.pos.z)>55||!GroundConnection(l.pos,q))continue;
        const bool recent=std::find(l.recentPaths.begin(),l.recentPaths.end(),path)!=l.recentPaths.end();
        if(recent&&!force&&!away)continue;
        for(int dir:{1,-1})
        {
            glm::vec3 ahead(0);if(!SamplePath(c,ns+dir*100,ahead)||glm::length(glm::vec2(ahead-q))<15||!GroundConnection(q,ahead)||SlaiFailedGoalNear(l,ahead,false,g_clock.t))continue;
            float score=-dist+(recent?-150:180);
            if(away)score+=2*(glm::length(ahead-*away)-glm::length(l.pos-*away));
            else score+=RandomRange(0,25);
            if(score>bestScore){best=path;bestS=ns;bestDir=dir;bestScore=score;}
        }
    }
    if(!best)return false;
    RememberPath(l,l.path);l.path=best;l.s=bestS;l.dir=bestDir;l.routeSince=g_clock.t;l.nextDirection=g_clock.t+1.5f;
    if(FPrint())std::printf("Slai: switched to path %d at %.1f\n",best->oid,bestS);
    return true;
}
// Test candidate landings using the same static floor/obstacle queries as walking.
// This intentionally handles only modest ledges and downward transfers, not arbitrary roof climbing.
struct SlaijumpPlan
{
    LO* path = nullptr;
    glm::vec3 target{0}, velocity{0};
    float s = 0, flight = 0;
    int dir = 1;
};
bool PlanSlaiLanding(LIVE& l, const glm::vec3& q, LO* path, float s, int dir, SlaijumpPlan& out)
{
    const glm::vec3 delta=q-l.pos;
    const float span=glm::length(glm::vec2(delta));
    if(span<65 || span>350 || delta.z>110 || delta.z<-550 || SlaiWetPoint(q))return false;
    // A normal walking connection does not need a jump.
    if(GroundConnection(l.pos,q))return false;
    for(glm::vec2 offset:{glm::vec2(22,0),glm::vec2(-22,0),glm::vec2(0,22),glm::vec2(0,-22)})
    {
        glm::vec3 test=q+glm::vec3(offset,0);
        if(!FDropOnGround(&test,35,-35,false)||std::abs(test.z-q.z)>25||SlaiWetPoint(test))return false;
    }
    // Landing may be off-path, but must have an exit on verified ground.
    glm::vec3 ahead(0); bool exit=false;
    if(path) { const CRV* c=PcrvFromLo(path); exit=SamplePath(c,s+dir*65,ahead)&&glm::length(glm::vec2(ahead-q))>=15&&GroundConnection(q,ahead); }
    else for(const glm::vec2 v:{glm::vec2(65,0),glm::vec2(-65,0),glm::vec2(0,65),glm::vec2(0,-65)}) { ahead=q+glm::vec3(v,0); if(FDropOnGround(&ahead,35,-35,false)&&GroundConnection(q,ahead)){exit=true;break;} }
    if(!exit)return false;
    const SOST* st=Psost(static_cast<ALO*>(l.plo));
    if(!st||!std::isfinite(st->dvGravity.z)||st->dvGravity.z>=-1)return false;
    const float g=-st->dvGravity.z;
    // Choose a small arc for a step up or down. Apply only the initial velocity;
    // native STEP physics, gravity and collision response integrate the flight.
    const float rise=std::max(0.0f,delta.z)+105.0f;
    const float vz=std::sqrt(2*g*rise);
    const float t=(vz+std::sqrt(std::max(0.0f,vz*vz-2*g*delta.z)))/g;
    if(!std::isfinite(t)||t<0.2f||t>1.7f||span/t>c_sSlaiRunCycle)return false;
    const glm::vec3 vel(delta.x/t,delta.y/t,vz);
    glm::vec3 last=l.pos;
    const int count=std::clamp(int(std::ceil(t/0.05f)),8,36);
    for(int i=1;i<=count;++i)
    {
        const float ti=t*float(i)/count;
        const glm::vec3 at=l.pos+vel*ti-glm::vec3(0,0,0.5f*g*ti*ti);
        for(float z:{24.0f,90.0f,145.0f})
            if(!SlaiClearLine(last+glm::vec3(0,0,z),at+glm::vec3(0,0,z)))return false;
        last=at;
    }
    out={path,q,vel,path?BoundS(PcrvFromLo(path),s):0.0f,t,dir};return true;
}
// Implementation after the native navmesh path helper.
bool TrySlaiPad(SW* psw,LIVE& l,const glm::vec3* interest,bool away,float dt);
void ResetSlaiPad(LIVE& l){l.padOid=-1;l.padMode=-1;l.padUntil=0;l.padCheck=0;l.padArrivedAt=-1.f;l.padRoute.clear();l.padProgress.reset();}
// Check a ballistic arc with body-width clearance, without moving the actor.
bool SlaiRoofArc(const glm::vec3& start,const glm::vec3& vel,float g,float t,bool dry=false,bool authored=false)
{
    if(!std::isfinite(t)||t<=0||t>(authored?8.f:2.5f))return false;
    const glm::vec2 v(vel);const float speed=glm::length(v);
    const glm::vec2 side=speed>1?glm::vec2(-v.y,v.x)/speed:glm::vec2(1,0);
    glm::vec3 last=start;
    const int n=std::clamp(int(std::ceil(t/0.06f)),8,authored?140:44);
    for(int i=1;i<=n;++i){
        const float u=t*float(i)/n;
        const glm::vec3 q=start+vel*u-glm::vec3(0,0,0.5f*g*u*u);
        if(dry)for(float w:{0.f,-24.f,24.f})if(SlaiWetPoint(q+glm::vec3(side*w,0)))return false;
        for(float z:{18.f,75.f,145.f}){
            if(!SlaiClearLine(last+glm::vec3(0,0,z),q+glm::vec3(0,0,z)))return false;
            if(z==75.f)for(float width:{-24.f,24.f}){
                const glm::vec3 off(side*width,z);
                if(!SlaiClearLine(last+off,q+off))return false;
            }
        }
        last=q;
    }
    return true;
}
bool SlaiRoofSecond(const glm::vec3& start,const glm::vec3& target,float g,glm::vec3& vel,float& flight)
{
    if(!std::isfinite(g)||g<=1)return false;
    const glm::vec3 d=target-start;
    const float rise=std::max(0.f,d.z)+105.f;
    if(rise>420||d.z<-500)return false;
    const float vz=std::sqrt(2*g*rise);
    flight=(vz+std::sqrt(std::max(0.f,vz*vz-2*g*d.z)))/g;
    if(!std::isfinite(flight)||flight<0.2f||flight>2.0f||glm::length(glm::vec2(d))/flight>c_sSlaiRunCycle)return false;
    vel=glm::vec3(d.x/flight,d.y/flight,vz);
    return SlaiRoofArc(start,vel,g,flight,true);
}
// A directed local link, with a floor probe at both ends and a swept body arc.
// No scripted pads, forced positions or guessed landing heights.
struct SlaiVerticalPlan {
    glm::vec3 velocity{0}, apex{0};
    float flight=0, secondAt=0;
    bool waterCross=false;
    bool authored=false;
    bool contextual=false; // use native STEP velocity, like playable Carmelita
};
bool SlaiVerticalFloor(const glm::vec3& q)
{
    if(SlaiWetPoint(q))return false;
    for(glm::vec2 offset:{glm::vec2(0),glm::vec2(28,0),glm::vec2(-28,0),glm::vec2(0,28),glm::vec2(0,-28)}){
        glm::vec3 p=q+glm::vec3(offset,0);
        if(!FDropOnGround(&p,35,-35,false)||std::abs(p.z-q.z)>22||SlaiWetPoint(p)||
           !SlaiClearLine(p+glm::vec3(0,0,12),p+glm::vec3(0,0,155)))return false;
    }
    return true;
}
// Use the actual K2 state machine, with a bounded fixed-time flight. No target
// transform controller: keep JT's collision and floor physics authoritative.
void StopSlaiK2(LIVE& l)
{
    if(!l.k2Active)return;
    if(!FK2Done(&l.k2))StopK2(&l.k2);
    else RetractAsegaPp(&l.k2.pasega);
    l.k2=K2PLAY{};l.k2Active=false;l.playing=nullptr;
}
bool StartSlaiK2(LIVE& l,STEP* st,const SlaiVerticalPlan& plan)
{
    if(std::getenv("SLY2N_SLAIK2OFF")||l.k2Active||!st||!l.jumpClip||plan.secondAt>0.f||plan.waterCross||
       !std::isfinite(plan.flight)||plan.flight<0.2f||plan.flight>(plan.authored?8.f:2.5f))return false;
    ALO* a=st->palo;
    const SOST* ps=Psost(a);const XF* pos=PxfPos(a);
    const ASEGD* clip=PasegdOf(l.jumpClip);
    if(!ps||!pos||!clip||!std::isfinite(clip->tMax)||clip->tMax<0.15f||!std::isfinite(ps->dvGravity.z)||ps->dvGravity.z>=-1.f)return false;
    const float gravity=ps->dvGravity.z;
    const glm::vec3 start=SlaiFeet(l.plo);
    const glm::vec3 target=l.jumpGoal;
    // A native record is not necessarily the feet: retain the current offset.
    const glm::vec3 offset=glm::vec3(pos->matWorld[3])-start;
    if(!std::isfinite(offset.x)||!std::isfinite(offset.y)||!std::isfinite(offset.z))return false;
    // Suppress old movement clip before K2 owns the new clip.
    if(l.playing)if(ASEGA* old=PasegaFindAseg(l.playing,a))RetractAsega(old);
    l.playing=nullptr;
    l.k2Tuning=KIND2{};
    l.k2Tuning.paseg=l.jumpClip;l.k2Tuning.n0=l.jumpClip->oid;l.k2Tuning.f30=1;
    if(l.nativeJumpTiming&&l.nativeJumpTiming->t22>=0.f&&l.nativeJumpTiming->t24<=clip->tMax){
        l.k2Tuning=*l.nativeJumpTiming;
    }else{
        // Sly clips do not necessarily have guard markers: synthetic animation
        // phase timings, not mutations of the shared ASEG or its event list.
        l.k2Tuning.t22=0.f;l.k2Tuning.t23=clip->tMax*0.60f;l.k2Tuning.t24=clip->tMax*0.85f;
    }
    l.k2Tuning.dt14=l.k2Tuning.t24-l.k2Tuning.t22;
    l.k2Tuning.dt18=l.k2Tuning.t24-l.k2Tuning.t23;
    const float rate=l.k2Tuning.dt14/plan.flight;
    if(!std::isfinite(rate)||rate<0.05f||rate>8.f)return false;
    l.k2Tuning.g28=gravity/(rate*rate);
    StartK2(&l.k2Tuning,a,33,&l.k2);
    if(l.k2.st!=0||!l.k2.pasega||FAsegaRetracted(l.k2.pasega)){
        l.k2Active=true;
        if(l.k2.pasega)AddRefAsega(l.k2.pasega);
        StopSlaiK2(l);return false;
    }
    // StartK2 uses ApplyAseg (no holder ref); keep it alive across retraction.
    AddRefAsega(l.k2.pasega);l.k2Active=true;
    SetAsegaPriority(l.k2.pasega,20);
    const float scale=l.k2.pasega->svtAseg*l.k2.pasega->svtSuck;
    if(!std::isfinite(scale)||scale<=0.001f){StopSlaiK2(l);return false;}
    SetAsegaTime(l.k2.pasega,0,l.k2Tuning.t22,rate/scale);
    const float actualRate=l.k2.pasega->svt;
    if(!std::isfinite(actualRate)||actualRate<=0.001f||std::abs(actualRate-rate)>0.001f){StopSlaiK2(l);return false;}
    // An ASEG may have root channels. Reject a moved origin, rather than
    // launching on a different arc from the one that was collision-tested.
    const glm::vec3 feet=SlaiFeet(l.plo);
    if(Distance(start,feet)>8.f){StopSlaiK2(l);return false;}
    const XF* root=PxfPos(a);if(!root){StopSlaiK2(l);return false;}
    SetK2Target(&l.k2,glm::vec3(root->matWorld[3])+(target-feet));
    l.k2.fBallistic=0; // fixed-time K2; avoid forced arrival through dynamic objects
    st->nMotion=-1;st->vecVel=glm::vec3(0);st->pxpFloor=nullptr;
    // JT has no guard event listener: explicitly enter the native launch phase.
    SetK2State(&l.k2,1);WakeAlo(a);l.playing=l.jumpClip;
    std::printf("Slai: K2PLAY launch %.2fs to %.0f %.0f %.0f\n",plan.flight,target.x,target.y,target.z);
    return true;
}

// A water link requires a real intervening water volume, two dry banks and
// a physically reachable arc. A wet volume beneath a walkable bridge is not a link.
bool SlaiWaterBetween(const glm::vec3& from,const glm::vec3& to)
{
    const float span=glm::length(glm::vec2(to-from));
    if(span<65.f||span>480.f||std::abs(to.z-from.z)>160.f)return false;
    const int n=std::clamp(int(std::ceil(span/15.f)),5,32);
    for(int i=1;i<n;++i){
        const glm::vec3 q=glm::mix(from,to,float(i)/n);
        for(float down:{0.f,60.f,120.f,180.f})
            if(SlaiWetPoint(q-glm::vec3(0,0,down)))return true;
    }
    return false;
}
bool SlaiBankExit(const glm::vec3& to)
{
    for(int i=0;i<8;++i){
        const float a=i*0.78539816f;
        glm::vec3 q=to+glm::vec3(65.f*std::cos(a),65.f*std::sin(a),0);
        if(FDropOnGround(&q,35,-35,false)&&GroundConnection(to,q))return true;
    }
    return false;
}
bool PlanSlaiWaterCross(LIVE& l,const glm::vec3& from,const glm::vec3& to,SlaiVerticalPlan& plan)
{
    plan=SlaiVerticalPlan{};
    if(!SlaiWaterBetween(from,to)||GroundConnection(from,to)||!SlaiVerticalFloor(from)||!SlaiVerticalFloor(to)||!SlaiBankExit(to))return false;
    const SOST* physics=Psost(static_cast<ALO*>(l.plo));
    if(!physics||!std::isfinite(physics->dvGravity.z)||physics->dvGravity.z>=-1.f)return false;
    const float g=-physics->dvGravity.z;
    const glm::vec3 d=to-from;
    const float span=glm::length(glm::vec2(d));
    for(float margin:{105.f,145.f,190.f,230.f}){
        const float vz=std::sqrt(2.f*g*(std::max(0.f,d.z)+margin));
        const float t=(vz+std::sqrt(std::max(0.f,vz*vz-2.f*g*d.z)))/g;
        if(!std::isfinite(t)||t<0.2f||t>2.f||span/t>c_sSlaiRunCycle)continue;
        const glm::vec3 v(d.x/t,d.y/t,vz);
        bool dry=true;
        const int n=std::clamp(int(std::ceil(t/0.035f)),12,60);
        const glm::vec2 side(-d.y/span,d.x/span);
        for(int i=0;i<=n&&dry;++i){
            const float u=t*float(i)/n;
            const glm::vec3 q=from+v*u-glm::vec3(0,0,0.5f*g*u*u);
            for(float w:{0.f,-24.f,24.f})if(SlaiWetPoint(q+glm::vec3(side*w,0))){dry=false;break;}
        }
        if(dry&&SlaiRoofArc(from,v,g,t)){plan={v,{},t,0,true};return true;}
    }
    return false;
}
bool LaunchSlaiWaterCross(LIVE& l,const glm::vec3& to,LO* path,float s,int dir,float now)
{
    STEP* st=PstepFromLo(l.plo);
    if(!st||!st->pxpFloor||!l.jumpClip||l.jumping||now<l.nextJump||now<l.hurtUntil||SlaiFailedGoalNear(l,to,true,now))return false;
    SlaiVerticalPlan plan;
    if(!PlanSlaiWaterCross(l,l.pos,to,plan))return false;
    l.verticalApproach=false;l.verticalFlight=true;l.roofFlight=false;l.roofSecondPending=false;
    l.waterCrossFlight=true;l.jumping=true;l.memoryJumpFrom=l.pos;l.memoryJumpInterrupted=false;l.memoryWalkActive=false;l.jumpStarted=now;l.jumpDeadline=now+plan.flight+1.f;
    l.jumpGoal=to;l.jumpPath=path;l.jumpS=s;l.jumpDir=dir;l.freeUntil=0;
    l.heading=std::atan2(to.y-l.pos.y,to.x-l.pos.x);SetStepPhysHeading(st->palo,l.heading);
    l.verticalState="jump-water-cross";l.state=l.verticalState;
    st->nMotion=-1;st->vecVel=glm::vec3(0);st->pxpFloor=nullptr;
    SetAloVelocityTo(st->palo,plan.velocity);WakeAlo(st->palo);RestartClip(l,l.jumpClip);
    std::printf("Slai: jump-water-cross to %.0f %.0f %.0f\n",to.x,to.y,to.z);
    return true;
}
// Separate descent arc: do not use the high upward launch for leaving a car.
// A real lower floor, a dry usable exit and a collision-checked arc are mandatory.
bool PlanSlaiDescent(LIVE& l,const glm::vec3& from,const glm::vec3& to,SlaiVerticalPlan& plan)
{
    plan=SlaiVerticalPlan{};
    const glm::vec3 d=to-from;
    const float span=glm::length(glm::vec2(d));
    if(span<35.f||span>480.f||d.z>-55.f||d.z<-450.f||
       !SlaiVerticalFloor(to)||!SlaiBankExit(to)||GroundConnection(from,to)||SlaiWaterBetween(from,to))return false;
    const SOST* ps=Psost(static_cast<ALO*>(l.plo));
    if(!ps||!std::isfinite(ps->dvGravity.z)||ps->dvGravity.z>=-1.f)return false;
    const float g=-ps->dvGravity.z;
    // Prefer a small hop; raise the arc only when needed to clear a lip.
    for(float rise:{35.f,65.f,105.f,165.f,230.f}){
        const float vz=std::sqrt(2.f*g*rise);
        const float t=(vz+std::sqrt(vz*vz-2.f*g*d.z))/g;
        if(!std::isfinite(t)||t<0.2f||t>2.5f||span/t>c_sSlaiRunCycle)continue;
        const glm::vec3 vel(d.x/t,d.y/t,vz);
        if(SlaiRoofArc(from,vel,g,t,true)){plan={vel,{},t,0,false};return true;}
    }
    return false;
}
bool PlanSlaiContextSurface(LIVE& l,const glm::vec3& from,const glm::vec3& to,SlaiVerticalPlan& plan);
bool PlanSlaiVertical(LIVE& l,const glm::vec3& from,const glm::vec3& to,SlaiVerticalPlan& plan)
{
    plan=SlaiVerticalPlan{};
    const glm::vec3 d=to-from;
    const float span=glm::length(glm::vec2(d));
    if(SlaiWaterBetween(from,to)&&!GroundConnection(from,to))return PlanSlaiWaterCross(l,from,to,plan);
    if(d.z<=-55.f)return span<=400.f&&PlanSlaiDescent(l,from,to,plan);
    if(!slai_perception::naturalSurface(d.z,span)||!SlaiVerticalFloor(to)||GroundConnection(from,to))return false;
    if(d.z>340.f)return PlanSlaiContextSurface(l,from,to,plan);
    const SOST* physics=Psost(static_cast<ALO*>(l.plo));
    if(!physics||!std::isfinite(physics->dvGravity.z)||physics->dvGravity.z>=-1)return false;
    const float g=-physics->dvGravity.z;
    if(d.z<=340){
        // Optional authored clip timing, validated with the actual JT gravity and arc.
        // Optional marker-based arc candidate; launch uses the JT K2 adapter.
        if(l.nativeJumpTiming && std::getenv("SLY2N_SLAIK2TIMING")){
            const float t=l.nativeJumpTiming->dt14;
            if(std::isfinite(t)&&t>=0.25f&&t<=2.f&&span/t<=c_sSlaiRunCycle){
                const glm::vec3 vel(d.x/t,d.y/t,d.z/t+0.5f*g*t);
                if(vel.z>0.f&&vel.z-g*t<0.f&&vel.z*vel.z/(2.f*g)<=480.f&&SlaiRoofArc(from,vel,g,t,true)){
                    plan={vel,{},t,0};return true;
                }
            }
        }
        // Car/ledge-sized surfaces: a forward single leap first, with room to clear the lip.
        for(float margin:{105.f,165.f,230.f,300.f}){
            if(std::max(0.f,d.z)+margin>450.f)continue;
            const float vz=std::sqrt(2*g*(std::max(0.f,d.z)+margin));
            const float t=(vz+std::sqrt(std::max(0.f,vz*vz-2*g*d.z)))/g;
            if(!std::isfinite(t)||t<0.2f||t>2.f||span/t>c_sSlaiRunCycle)continue;
            const glm::vec3 v(d.x/t,d.y/t,vz);
            if(SlaiRoofArc(from,v,g,t,true)){plan={v,{},t,0};return true;}
        }
        if(d.z<=145.f)return false;
    }
    // The short-hop margins can fail near the old cap. Try the same checked
    // contextual arc rather than imposing a discontinuity at 340 units.
    return d.z>145.f&&PlanSlaiContextSurface(l,from,to,plan);
}
// Authored takeoff points often lie on a ledge. Require the central foot
// and partial nearby support, not all five probes on the same broad platform.
bool SlaiAuthoredFooting(const glm::vec3& q)
{
    auto supported=[&](glm::vec3 p){
        const float z=p.z;
        return !SlaiWetPoint(p)&&FDropOnGround(&p,35.f,-35.f,false)&&std::abs(p.z-z)<30.f&&
            !SlaiWetPoint(p)&&SlaiClearLine(p+glm::vec3(0,0,12),p+glm::vec3(0,0,155));
    };
    if(!supported(q))return false;
    int support=0;
    for(glm::vec2 off:{glm::vec2(20,0),glm::vec2(-20,0),glm::vec2(0,20),glm::vec2(0,-20)})
        if(supported(q+glm::vec3(off,0)))++support;
    return support>=2;
}
// Authored NAVLINK records have a higher but bounded jump envelope.
// Collision checks remain mandatory; prefer the smallest physical arc.
bool PlanSlaiAuthoredJump(LIVE& l,const glm::vec3& from,const glm::vec3& to,SlaiVerticalPlan& plan)
{
    plan=SlaiVerticalPlan{};
    if(std::getenv("SLY2N_SLAIK2OFF"))return false;
    if(SlaiWaterBetween(from,to))return PlanSlaiWaterCross(l,from,to,plan);
    const glm::vec3 d=to-from;
    const float span=glm::length(glm::vec2(d));
    if(!std::isfinite(span)||!std::isfinite(d.z)||glm::length(d)<20.f||span>1100.f||d.z>1000.f||d.z<-650.f||
       !SlaiAuthoredFooting(from)||!SlaiAuthoredFooting(to)||GroundConnection(from,to))return false;
    const SOST* ps=Psost(static_cast<ALO*>(l.plo));
    if(!ps||!std::isfinite(ps->dvGravity.z)||ps->dvGravity.z>=-1.f)return false;
    const float g=-ps->dvGravity.z;
    // First reproduce the guard's preferred flight duration: bound launch / landing
    // speed and slope using the original default K2 tuning. JT still owns collision.
    const float h=0.5f*g, speedLimit=1250.f, slope=1.1f;
    const float discUp=speedLimit*speedLimit-4.f*h*d.z;
    const float discDown=speedLimit*speedLimit+4.f*h*d.z;
    float nativeTime=0.f;
    if(discUp>=0.f)nativeTime=std::max(nativeTime,(speedLimit+std::sqrt(discUp))/(2.f*h));
    if(discDown>=0.f)nativeTime=std::max(nativeTime,(speedLimit+std::sqrt(discDown))/(2.f*h));
    nativeTime=std::max(nativeTime,std::sqrt(std::max(0.f,(slope*span+std::abs(d.z))/h)));
    // The native fixed-time K2 launch solves v = delta/t - accel*t/2.
    // Choose t from a required apex, then extend it for horizontal reach.
    // On descents start with a small hop; steep ascents get a larger margin.
    const float authoredTime=d.z>500.f?slai_perception::maxFlight:2.8f;
    const float authoredApex=d.z>500.f?slai_perception::maxApex:650.f;
    for(float clearance:{35.f,65.f,105.f,165.f,230.f}){
        if(d.z>=-55.f&&clearance<105.f)continue;
        const float rise=std::max(0.f,d.z)+clearance;
        const float vz=std::sqrt(2.f*g*rise);
        const float t0=(vz+std::sqrt(std::max(0.f,vz*vz-2.f*g*d.z)))/g;
        const float t=std::max(t0,span/c_sSlaiRunCycle);
        if(!std::isfinite(t)||t<0.2f||t>authoredTime)continue;
        const glm::vec3 vel(d.x/t,d.y/t,d.z/t+0.5f*g*t);
        if(!slai_perception::boundedArc(vel.z,g,t,authoredApex,authoredTime))continue;
        if(SlaiRoofArc(from,vel,g,t,true,true)){plan={vel,{},t,0,false,true};return true;}
    }
    if(std::isfinite(nativeTime)&&nativeTime>=0.2f&&nativeTime<=authoredTime&&span/nativeTime<=c_sSlaiRunCycle){
        const glm::vec3 vel(d.x/nativeTime,d.y/nativeTime,d.z/nativeTime+h*nativeTime);
        if(slai_perception::boundedArc(vel.z,g,nativeTime,authoredApex,authoredTime)&&SlaiRoofArc(from,vel,g,nativeTime,true,true)){
            plan={vel,{},nativeTime,0,false,true};return true;
        }
    }
    return false;
}
bool LaunchSlaiVerticalPlan(LIVE& l,STEP* st,const glm::vec3& target,const SlaiVerticalPlan& plan,float now)
{
    l.verticalOriginZ=l.pos.z;l.memoryJumpFrom=l.pos;
    l.verticalFlight=true;l.roofFlight=plan.secondAt>0;l.roofSecondPending=l.roofFlight;
    l.authoredFlight=plan.authored;
    l.flightHorizontalLimit=std::max(c_sSlaiRunCycle,std::min(kSlaiPadMaxSpeed,glm::length(glm::vec2(plan.velocity))));
    l.roofSecondAt=now+plan.secondAt;l.roofApex=plan.apex;
    l.jumping=true;l.memoryJumpFrom=l.pos;l.memoryJumpInterrupted=false;l.memoryWalkActive=false;l.jumpStarted=now;l.jumpDeadline=now+plan.flight+1.f;
    l.jumpGoal=target;l.jumpPath=nullptr;l.freeUntil=0;
    l.heading=std::atan2(l.jumpGoal.y-l.pos.y,l.jumpGoal.x-l.pos.x);SetStepPhysHeading(st->palo,l.heading);
    l.waterCrossFlight=plan.waterCross;
    l.verticalState=l.waterCrossFlight?"jump-water-cross":l.jumpGoal.z-l.pos.z>45?"jump-up":l.jumpGoal.z-l.pos.z<-45?"jump-down":"jump-across";
    // The proven player-style flight applies the checked velocity directly.
    // K2 on the JT clone is still experimental for authored links.
    const bool direct=plan.contextual||(plan.authored&&!std::getenv("SLY2N_SLAIK2AUTHORED"));
    if(direct||!StartSlaiK2(l,st,plan)){
        if(Distance(SlaiFeet(l.plo),l.pos)>8.f){
            l.jumping=false;l.verticalFlight=false;l.roofFlight=false;l.roofSecondPending=false;l.waterCrossFlight=false;
            l.nextJump=now+2.f;RememberSlaiFailure(l,target,true,now);return false;
        }
        RestartClip(l,l.jumpClip);
        st->nMotion=-1;st->vecVel=glm::vec3(0);st->pxpFloor=nullptr;
        SetAloVelocityTo(st->palo,plan.velocity);WakeAlo(st->palo);
    }
    l.state=l.verticalState;
    return true;
}
bool StepSlaiVertical(LIVE& l,const glm::vec3& intent,bool away,float now,float dt)
{
    STEP* st=PstepFromLo(l.plo);
    if(!st||!st->pxpFloor||!l.jumpClip||SlaiWetPoint(l.pos)) {l.verticalApproach=false;return false;}
    if(l.verticalApproach&&(now>=l.verticalUntil||away!=l.verticalAway||(!away&&Distance(intent,l.verticalIntent)>450))){
        if(now>=l.verticalUntil)RememberSlaiFailure(l,l.verticalTo,true,now);
        l.verticalApproach=false;
    }
    if(!l.verticalApproach){
        glm::vec3 ground=l.pos;
        if(!FDropOnGround(&ground,30,-35,false)||std::abs(ground.z-l.pos.z)>30)return false;
        if(now<l.nextVertical||now<l.nextJump)return false;
        l.nextVertical=now+(away?4.f:2.f);
        glm::vec2 f(intent-l.pos);if(away)f=-f;
        if(glm::length(f)<1)f=glm::vec2(std::cos(l.heading),std::sin(l.heading));else f=glm::normalize(f);
        const glm::vec2 side(-f.y,f.x);
        std::vector<glm::vec3> starts{l.pos};
        for(glm::vec2 off:{-f*90.f,side*90.f,-side*90.f}){
            if(away)break; // escape never walks to a distant takeoff point
            glm::vec3 q=l.pos+glm::vec3(off,0);
            if(FDropOnGround(&q,40,-50,false)&&std::abs(q.z-l.pos.z)<35&&SlaiVerticalFloor(q)&&GroundConnection(l.pos,q))starts.push_back(q);
        }
        struct Candidate {glm::vec3 from,to;float score;};
        std::vector<Candidate> candidates;
        if(!away){
            glm::vec3 target=intent;
            if(FDropOnGround(&target,65.f,-140.f,false)&&!SlaiWetPoint(target)&&!SlaiFailedGoalNear(l,target,true,now)){
                for(const auto& from:starts){
                    const float span=glm::length(glm::vec2(target-from));
                    if(slai_perception::naturalSurface(target.z-from.z,span)&&!GroundConnection(from,target))
                        candidates.push_back({from,target,Distance(l.pos,intent)+160.f-0.2f*Distance(l.pos,from)});
                }
            }
        }
        // Sample actual collision floors in distinct height bands, including downward.
        for(const auto& from:starts)for(float angle:{0.f,.55f,-.55f,1.1f,-1.1f})
        for(float r:{80.f,125.f,190.f,280.f,365.f,460.f}){
            if(away&&(std::abs(angle)>1.1f||r==190.f||r==365.f))continue;
            const glm::vec2 dir=f*std::cos(angle)+side*std::sin(angle);
            for(glm::vec2 band:{glm::vec2(280,-55),glm::vec2(600,280),glm::vec2(1000,600),glm::vec2(-55,-450)}){
                if(away&&band.x>280.f)continue;
                glm::vec3 q=from+glm::vec3(dir*r,0);
                if(!FDropOnGround(&q,band.x,band.y,false)||SlaiWetPoint(q)||
                    (now<l.blockedUntil&&Distance(q,l.blockedPos)<90)||SlaiFailedGoalNear(l,q,true,now))continue;
                if(r>slai_perception::maxSpan)continue;
                if(away&&(q.z-from.z>220.f||q.z-from.z<-150.f))continue;
                const float gain=(away?-1.f:1.f)*(Distance(l.pos,intent)-Distance(q,intent));
                if(gain<45)continue; // Every jump must make progress towards its current purpose.
                // Do not fill the limited arc-test budget with ordinary walkable endpoints.
                if(std::abs(q.z-from.z)<=65.f&&GroundConnection(from,q))continue;
                const float score=gain-0.22f*Distance(l.pos,from)-0.12f*r-(away?0.65f:0.18f)*std::abs(q.z-from.z);
                candidates.push_back({from,q,score});
            }
        }
        std::sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.score>b.score;});
        int checked=0;
        for(const auto& c:candidates){
            if(++checked>(away?5:12))break;
            SlaiVerticalPlan test;
            if(!PlanSlaiVertical(l,c.from,c.to,test))continue;
            l.verticalFrom=c.from;l.verticalTo=c.to;l.verticalIntent=intent;l.verticalAway=away;
            l.verticalApproach=true;l.verticalUntil=now+1.5f;
            std::printf("Slai: vertical plan from %.0f %.0f %.0f to %.0f %.0f %.0f\n",c.from.x,c.from.y,c.from.z,c.to.x,c.to.y,c.to.z);
            break;
        }
        if(!l.verticalApproach)return false;
    }
    const float distance=glm::length(glm::vec2(l.verticalFrom-l.pos));
    if(distance>18){
        if(!GroundConnection(l.pos,l.verticalFrom)){RememberSlaiFailure(l,l.verticalTo,true,now);l.verticalApproach=false;return false;}
        const float approachSpeed=away?std::min(SlaiRunSpeed(),distance*8.f):std::min(c_sSlaiWalk,distance*5.f);
        SlaiDrive(l,l.verticalFrom,approachSpeed,dt);PlayClip(l,away&&l.run?l.run:l.walk);
        l.state="jump-approach";return true;
    }
    SlaiVerticalPlan plan;
    l.verticalApproach=false;
    if(!PlanSlaiVertical(l,l.pos,l.verticalTo,plan)){RememberSlaiFailure(l,l.verticalTo,true,now);l.nextVertical=now+0.8f;return false;}
    return LaunchSlaiVerticalPlan(l,st,l.verticalTo,plan,now);
}
// Escape lookahead: prepare one physically validated jump ahead of the runner.
// Only use this when the ground continuation is blocked. Keep the ordinary
// 1000-unit ground legs as the default; do not hunt roofs during escape.
bool PrepareSlaiFleeJump(LIVE& l,const glm::vec3& along,const glm::vec3& threat,float now)
{
    STEP* st=PstepFromLo(l.plo);
    if(!st||!st->pxpFloor||!l.jumpClip||l.jumping||l.verticalApproach||
       now<l.nextJump||now<l.nextVertical||now<l.nextFleeJumpProbe||SlaiWetPoint(l.pos))return false;
    l.nextFleeJumpProbe=now+0.65f;
    glm::vec2 f(along-l.pos);const float len=glm::length(f);
    if(!std::isfinite(len)||len<20.f)return false;
    f/=len;const glm::vec2 side(-f.y,f.x);
    glm::vec3 safe(0);
    if(SlaiTraceEscapeLeg(l.pos,l.pos+glm::vec3(f*c_sSlaiFleeReserve,0),safe))return false;
    // Leave a run-up before the lip/obstacle, not a jump pressed against it.
    const float room=glm::length(glm::vec2(safe-l.pos));
    const float advance=std::max(0.f,room-55.f);
    glm::vec3 from=l.pos;
    if(advance>18.f){
        glm::vec3 q(0);
        if(!SlaiTraceEscapeLeg(l.pos,l.pos+glm::vec3(f*advance,0),q))return false;
        from=q;
    }
    if(!SlaiVerticalFloor(from))return false;
    struct Candidate{glm::vec3 to;float score;};
    std::vector<Candidate> candidates;
    for(float angle:{0.f,0.45f,-0.45f})for(float span:{120.f,200.f,300.f,390.f,460.f})
    for(glm::vec2 band:{glm::vec2(280,-40),glm::vec2(-40,-150)}){
        const glm::vec2 dir=f*std::cos(angle)+side*std::sin(angle);
        glm::vec3 q=from+glm::vec3(dir*span,0);
        if(!FDropOnGround(&q,band.x,band.y,false)||SlaiWetPoint(q)||
           q.z-from.z>280.f||q.z-from.z<-150.f||SlaiFailedGoalNear(l,q,true,now))continue;
        if(span>400.f&&!SlaiWaterBetween(from,q))continue;
        const float gain=Distance(q,threat)-Distance(from,threat);
        if(gain<45.f||glm::dot(glm::vec2(q-from),f)<room-advance+25.f||GroundConnection(from,q))continue;
        if(!SlaiVerticalFloor(q))continue;
        const float score=gain-0.45f*std::abs(q.z-from.z)-65.f*std::abs(angle);
        candidates.push_back({q,score});
    }
    std::sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.score>b.score;});
    int tested=0;
    for(const auto& c:candidates){
        if(++tested>4)break;
        SlaiVerticalPlan plan;
        if(!PlanSlaiVertical(l,from,c.to,plan)||plan.secondAt>0.f)continue;
        l.verticalFrom=from;l.verticalTo=c.to;l.verticalIntent=threat;l.verticalAway=true;
        l.verticalApproach=true;l.verticalUntil=now+1.5f;
        l.freeUntil=0;l.fleeLegClear=false;l.lastProgress=now;l.progressPos=l.pos;
        l.nextProgressCheck=now+0.5f;
        std::printf("Slai: flee jump prepared from %.0f %.0f %.0f to %.0f %.0f %.0f\n",from.x,from.y,from.z,c.to.x,c.to.y,c.to.z);
        return true;
    }
    return false;
}
// Correct horizontal drift toward a committed landing, preserving native vertical physics.
// Do not steer the intentional first vertical phase of a roof double jump.
// This controller is shared by the native motion slot and the AI fallback.
// Gravity is applied by the native motion slot, never here.
bool GuideSlaiPadMotion(LIVE& l,STEP* st,float now)
{
    if(l.padFlightOid<0||!l.jumping||!st||l.hp<=0||now<l.hurtUntil||now>=l.jumpDeadline)return false;
    const glm::vec3 feet=SlaiFeet(l.plo), current=VelAloPos(st->palo);
    if(!std::isfinite(current.x)||!std::isfinite(current.y)||!std::isfinite(current.z)||
       !std::isfinite(feet.x)||!std::isfinite(feet.y)||!std::isfinite(feet.z))return false;
    // The trigger can leave an obsolete floor reference during launch.
    // Never discard actual landing contact later in the flight.
    if(st->pxpFloor){
        if(now-l.jumpStarted<0.30f&&current.z>120.f)st->pxpFloor=nullptr;
        else return false;
    }
    const SOST* physics=Psost(st->palo);
    if(!physics||!std::isfinite(physics->dvGravity.z)||physics->dvGravity.z>=-1.f)return false;
    const glm::vec3 delta=l.jumpGoal-feet;
    float remain=SlaiFlightTime(current.z,-physics->dvGravity.z,delta.z);
    const bool ballistic=remain>0.035f;
    // The actual impulse can differ from the predicted one (e.g. PAD
    // replaces vz). Keep the committed horizontal direction while rising;
    // an invalid vertical intercept must not make the actor freeze on XY.
    if(!ballistic)remain=std::max(l.padFlightEnd-now,0.22f);
    glm::vec2 want=glm::vec2(delta)/std::max(remain,0.12f);
    const float speed=glm::length(want);
    if(speed>kSlaiPadMaxSpeed)want*=kSlaiPadMaxSpeed/speed;
    // The whole arc and landing were already checked at launch. Native
    // body contacts remain enabled; don't reject the escape from the pad
    // because a ray starting inside its trigger reports an obstruction.
    // No position writes, no second vertical impulse.
    st->nMotion=-1;st->vecVel=glm::vec3(0);
    l.pos=feet;
    if(glm::length(glm::vec2(delta))>15.f){
        FaceSlai(l,l.jumpGoal,std::clamp(g_clock.dt,0.f,0.05f));
        SetStepPhysHeading(st->palo,l.heading);
    }
    l.padBeforeXY=glm::length(glm::vec2(current));
    l.padWantedXY=glm::length(want);
    l.padActualTravel=glm::length(glm::vec2(feet-l.padLaunchFeet));
    // Apply after heading; otherwise the step heading change can affect
    // the velocity that we just wrote.
    SetAloVelocityTo(st->palo,glm::vec3(want,current.z));WakeAlo(st->palo);
    l.padStatus=ballistic?"Guiding native impulse":"Guiding (time fallback)";
    return true;
}
void SteerSlaiAir(LIVE& l,STEP* st,float now)
{
    if(!l.verticalFlight||l.roofSecondPending||st->pxpFloor||now<l.hurtUntil||now>=l.jumpDeadline)return;
    const SOST* physics=Psost(st->palo);
    if(!physics||!std::isfinite(physics->dvGravity.z)||physics->dvGravity.z>=-1.f)return;
    const float g=-physics->dvGravity.z;
    const glm::vec3 current=VelAloPos(st->palo), delta=l.jumpGoal-l.pos;
    if(!std::isfinite(current.x)||!std::isfinite(current.y)||!std::isfinite(current.z))return;
    const float remain=SlaiFlightTime(current.z,g,delta.z);
    if(remain<=0.035f)return;
    const float dt=std::clamp(g_clock.dt,0.f,0.05f);
    if(dt<=0.f)return;
    const glm::vec2 to(delta), old(current);
    glm::vec2 want=to/std::max(remain,0.12f);
    // A validated authored flight must not be clamped to the running
    // animation speed. PADs can require much larger lateral velocities.
    const bool guided=l.authoredFlight&&!l.k2Active;
    const float cap=guided?l.flightHorizontalLimit:c_sSlaiRunCycle;
    const float speed=glm::length(want);
    if(speed>cap)want*=cap/speed;
    glm::vec2 adjust=want-old;
    const float change=glm::length(adjust), maxChange=2200.f*dt;
    if(change<6.f)return;
    // Native step motion or a PAD event can zero lateral velocity. Restore
    // the checked horizontal intercept in that case, never the vertical impulse.
    if(!guided&&change>maxChange)adjust*=maxChange/change;
    const glm::vec2 next=old+adjust;
    const glm::vec3 velocity(next,current.z);
    // Check the short correction before applying it; do not inject movement through a wall.
    // The same body-width/height rays as the launch planner are used here.
    const float horizon=std::min(remain,0.12f);
    const glm::vec3 predicted=l.pos+velocity*horizon-glm::vec3(0,0,0.5f*g*horizon*horizon);
    const float nextSpeed=glm::length(next);
    const glm::vec2 side=nextSpeed>1.f?glm::vec2(-next.y,next.x)/nextSpeed:glm::vec2(1,0);
    // Short swept probes rather than re-running an entire ballistic planner every frame.
    for(float w:{0.f,-24.f,24.f}){
        const glm::vec3 off(side*w,0);
        if(SlaiWetPoint(predicted+off))return;
        for(float height:{18.f,75.f,145.f}){
            const glm::vec3 ray=off+glm::vec3(0,0,height);
            if(!SlaiClearLine(l.pos+ray,predicted+ray))return;
        }
    }
    SetAloVelocityTo(st->palo,velocity);WakeAlo(st->palo);
    if(glm::length(to)>15.f){FaceSlai(l,l.jumpGoal,dt);SetStepPhysHeading(st->palo,l.heading);}
}
bool StepSlaiJump(SW* psw,LIVE& l,STEP* st,float now)
{
    if(!l.jumping)return false;
    const float vz=VelAloPos(st->palo).z;
    if(l.padFlightOid>=0&&now-l.jumpStarted<0.30f&&vz>120.f)st->pxpFloor=nullptr;
    if(l.roofSecondPending && now>=l.roofSecondAt){
        l.roofSecondPending=false;
        const SOST* physics=Psost(st->palo);
        glm::vec3 vel(0);float t=0;
        // Replan from the actual feet. Cancel safely if the first jump hit a ceiling,
        // was interrupted by damage, or the target has ceased to be reachable.
        if(!st->pxpFloor&&now>=l.hurtUntil&&Distance(l.pos,l.roofApex)<95&&physics&&
            SlaiVerticalFloor(l.jumpGoal)&&SlaiRoofSecond(l.pos,l.jumpGoal,-physics->dvGravity.z,vel,t)){
            st->nMotion=-1;st->vecVel=glm::vec3(0);st->pxpFloor=nullptr;
            SetAloVelocityTo(st->palo,vel);WakeAlo(st->palo);RestartClip(l,l.doubleJumpClip);
            l.jumpDeadline=now+t+0.8f;
            std::printf("Slai: roof second jump\n");return true;
        }
        l.jumpDeadline=now+1.5f;
        RememberSlaiFailure(l,l.jumpGoal,true,now);
        std::printf("Slai: roof second jump cancelled\n");
    }
    glm::vec3 q=l.pos;
    const bool landed=!l.roofSecondPending&&now-l.jumpStarted>0.18f&&vz<100&&st->pxpFloor&&FDropOnGround(&q,30,-35,false)&&std::abs(q.z-l.pos.z)<30&&!SlaiWetPoint(q);
    if(l.k2Active){
        if(landed){
            // State 3 is the engine's landing phase; actual contact is required.
            if(l.k2.st<3)SetK2State(&l.k2,3);
            UpdateK2(&l.k2);StopSlaiK2(l);
        }else if(now>=l.jumpDeadline||now<l.hurtUntil||!l.k2.pasega||FAsegaRetracted(l.k2.pasega)){
            StopSlaiK2(l); // preserve physical flight, release native animation ownership
            if(now>=l.hurtUntil)PlayClip(l,l.jumpClip,false);
        }else if(!st->pxpFloor){
            UpdateK2(&l.k2);
            if(FK2Done(&l.k2)||l.k2.st>=3)StopSlaiK2(l);
        }
    }
    if(!landed&&(now<l.jumpDeadline||(l.verticalFlight&&now<l.jumpDeadline+1.5f&&!st->pxpFloor&&l.pos.z>l.jumpGoal.z-150.f)))
    {
        st->nMotion=-1;st->vecVel=glm::vec3(0);
        // PAD flight is owned by the native motion slot. Fallback only if
        // this actor's motion dispatch has not reached that slot recently.
        if(l.padFlightOid>=0){
            if(now-l.padNativeMotionAt>0.10f)GuideSlaiPadMotion(l,st,now);
        }else SteerSlaiAir(l,st,now);
        return true; // horizontal guidance only; never repeat the upward impulse
    }
    const bool vertical=l.verticalFlight, crossing=l.waterCrossFlight;
    const int flightPad=l.padFlightOid;const bool padExit=l.padFlightExit;
    const glm::vec3 flightFrom=l.padFlightFrom;
    l.padFlightOid=-1;l.padFlightExit=false;l.authoredFlight=false;l.flightHorizontalLimit=c_sSlaiRunCycle;
    const bool learnJump=!l.waterJump&&!l.memoryJumpInterrupted&&now>=l.hurtUntil;
    const auto jumpFrom=MemPoint(l.memoryJumpFrom),jumpTo=MemPoint(l.jumpGoal);
    l.jumpRecoveryAirborne=!landed&&!st->pxpFloor;
    l.waterCrossFlight=false;
    l.verticalFlight=false;l.jumping=false;l.roofSecondPending=false;l.roofFlight=false;st->nMotion=0;st->vecVel=glm::vec3(0);
    l.lastProgress=now;l.nextProgressCheck=now+0.5f;l.progressPos=l.pos;l.nextJump=now+(l.fleeing&&landed?0.65f:vertical?1.5f:3.f);
    if(landed)
    {
        const bool arrived=crossing
            ? glm::length(glm::vec2(q-l.jumpGoal))<=75.f && std::abs(q.z-l.jumpGoal.z)<=35.f
              && SlaiVerticalFloor(q) && GroundConnection(q,l.jumpGoal)
            : glm::length(glm::vec2(q-l.jumpGoal))<=85.f && std::abs(q.z-l.jumpGoal.z)<=35.f;
        if(learnJump){
            if(vertical&&!crossing)s_slaiMemory.jump(jumpFrom,jumpTo,arrived);
            if(arrived)s_slaiMemory.success(SlaiError::Jump,jumpFrom,jumpTo);
            else {LearnSlaiError(l,SlaiError::Jump,l.memoryJumpFrom,l.jumpGoal);l.failedGoals.push_back({l.jumpGoal,now+20.f,true});if(l.failedGoals.size()>12)l.failedGoals.pop_front();}
        }
        if(flightPad>=0){
            l.padStatus=arrived?"Landed at target":"Landed on other floor";
            std::printf("Slai: PAD %d landed (%s), error %.0f u, native ticks %u, moved XY %.0f\n",flightPad,arrived?"target":"other floor",Distance(q,l.jumpGoal),l.padNativeTicks,l.padActualTravel);
            if(!arrived||padExit){l.padAvoidOid=flightPad;l.padAvoidFrom=flightFrom;l.padAvoidUntil=now+15.f;}
        }
        if(l.meshChainActive){
            if(!arrived||l.meshChain.empty()||now<l.hurtUntil){l.meshChain.clear();l.meshChainActive=false;}
            else l.nextJump=now; // consecutive authored records, no artificial roof visit between them
        }
        if(arrived&&l.jumpPath){RememberPath(l,l.path);l.path=l.jumpPath;l.s=l.jumpS;l.dir=l.jumpDir;}
        else {float s=0;LO* path=FindPatrol(psw,l.pos,s,nullptr,150,true);glm::vec3 entry(0);
            if(path&&SamplePath(PcrvFromLo(path),s,entry)&&GroundConnection(l.pos,entry)){
                RememberPath(l,l.path);l.path=path;l.s=s;
            }else {l.path=nullptr;l.nextSearch=now;}}
        l.routeSince=now;
        if(vertical&&arrived&&SlaiAuthoredFooting(q)){
            l.safePos=q;l.hasSafePos=true;l.nextDrySample=now+0.35f;
            if(!crossing && q.z-l.verticalOriginZ>=55.f){
                l.roofVisitUntil=now+RandomRange(8.f,15.f);
                l.nextRoofExplore=l.roofVisitUntil;
                l.nextDescent=l.roofVisitUntil;
            }else if(!crossing && l.verticalOriginZ-q.z>=55.f){
                l.roofVisitUntil=0.f;l.nextRoofExplore=now+RandomRange(5.f,9.f);
                l.nextDescent=now+5.f;
            }
        }
        if(vertical){
            l.freeUntil=0;l.nextLocal=now;l.nextVertical=now+(arrived?1.5f:5.f);
            if(!arrived){l.nextJump=now+5.f;l.blockedPos=l.jumpGoal;l.blockedUntil=now+8;}
            l.state="landing";
        }
        std::printf("Slai: %s landed (%s)\n",crossing?"water crossing":"jump",arrived?"target":"other floor");
    }
    else {if(flightPad>=0){l.padAvoidOid=flightPad;l.padAvoidFrom=flightFrom;l.padAvoidUntil=now+15.f;l.padStatus="Flight timed out";std::printf("Slai: PAD %d flight timed out, native ticks %u, moved XY %.0f\n",flightPad,l.padNativeTicks,l.padActualTravel);}if(learnJump){if(vertical&&!crossing)s_slaiMemory.jump(jumpFrom,jumpTo,false);LearnSlaiError(l,SlaiError::Jump,l.memoryJumpFrom,l.jumpGoal);l.failedGoals.push_back({l.jumpGoal,now+20.f,true});if(l.failedGoals.size()>12)l.failedGoals.pop_front();}l.meshChain.clear();l.meshChainActive=false;l.path=nullptr;l.nextSearch=now;if(vertical){l.blockedPos=l.jumpGoal;l.blockedUntil=now+8;l.nextVertical=now+5.f;l.nextJump=now+5.f;}std::printf("Slai: jump timeout\n");}
    l.jumpPath=nullptr;
    if(vertical&&landed){l.hasCommandedGoal=false;} // resume ground decisions immediately
    return false;
}
// Water is not a grounded route. First attempt a native ballistic escape toward a dry ledge.
// A last-dry-position recovery is a bounded fallback, never an every-frame teleport.
void ResetSlaiNav(LIVE& l){l.navNodes.clear();l.navRoute.clear();l.navCursor=0;}
bool RecoverSlaiWater(SW* psw,LIVE& l,STEP* st,float now,float dt)
{
    ACTOR* actor=PactorFromLo(l.plo);
    bool wet=SlaiWetPoint(l.pos);
    // A water-exit message may lag a teleport or touchdown; corroborate the old contact.
    if(!wet && !l.waterCrossFlight && actor && actor->ploWater && actor->ploWater->fInWorld){
        if(OXA* ox=Poxa(static_cast<ALO*>(actor->ploWater)))
            wet=l.pos.x>=ox->posMin.x&&l.pos.x<=ox->posMax.x&&l.pos.y>=ox->posMin.y&&l.pos.y<=ox->posMax.y&&l.pos.z<ox->posMax.z-5&&l.pos.z+75>ox->posMin.z;
    }
    if(l.waterJump){
        if(StepSlaiJump(psw,l,st,now)){l.state="water-jump";return true;}
        l.waterJump=false;
        if(!wet){l.waterSince=0;return false;}
    }
    if(!wet){l.waterSince=0;return false;}
    if(l.waterSince==0){
        if((!l.jumping||!l.memoryJumpInterrupted)&&now>=l.hurtUntil){
            LearnSlaiError(l,SlaiError::Water,l.jumping?l.memoryJumpFrom:l.memoryWalkActive?l.memoryWalkFrom:l.pos,l.pos);
            if(l.jumping)LearnSlaiError(l,SlaiError::Jump,l.memoryJumpFrom,l.jumpGoal);
        }
        StopSlaiK2(l);if(l.waterCrossFlight){RememberSlaiFailure(l,l.jumpGoal,true,now);l.waterCrossFlight=false;std::printf("Slai: water crossing failed\n");}l.waterSince=now;l.padFlightOid=-1;l.padFlightExit=false;l.authoredFlight=false;l.verticalApproach=false;l.verticalFlight=false;l.jumping=false;l.jumpRecoveryAirborne=false;l.roofSecondPending=false;l.roofFlight=false;l.jumpPath=nullptr;ResetSlaiNav(l);l.path=nullptr;l.freeUntil=0;}
    if(now>=l.nextWaterTry && now-l.waterSince<2.2f){
        l.nextWaterTry=now+1.0f;
        SlaijumpPlan best;float score=1e20f;
        auto test=[&](glm::vec3 q){
            if(!FDropOnGround(&q,130,-85,false)||SlaiWetPoint(q))return;
            SlaijumpPlan plan;if(!PlanSlaiLanding(l,q,nullptr,0,1,plan))return;
            const float d=Distance(l.pos,q);if(d<score){score=d;best=plan;}
        };
        if(l.hasSafePos)test(l.safePos);
        for(float r:{110.f,200.f,300.f})for(int i=0;i<8;++i){const float a=i*0.78539816f;test(l.pos+glm::vec3(std::cos(a)*r,std::sin(a)*r,0));}
        if(best.flight>0){
            l.waterJump=true;l.jumping=true;l.memoryJumpFrom=l.pos;l.memoryJumpInterrupted=false;l.memoryWalkActive=false;l.jumpStarted=now;l.jumpDeadline=now+best.flight+0.8f;l.jumpGoal=best.target;
            l.jumpPath=nullptr;l.heading=std::atan2(best.velocity.y,best.velocity.x);SetStepPhysHeading(st->palo,l.heading);
            st->nMotion=-1;st->vecVel=glm::vec3(0);st->pxpFloor=nullptr;SetAloVelocityTo(st->palo,best.velocity);WakeAlo(st->palo);RestartClip(l,l.jumpClip);
            l.state="water-jump";std::printf("Slai: water escape jump\n");return true;
        }
    }
    if(now-l.waterSince>=2.2f){
        glm::vec3 safe=l.hasSafePos?l.safePos:l.spawn;
        if(!FDropOnGround(&safe,45,-60,false)||SlaiWetPoint(safe))safe=l.spawn;
        if(FDropOnGround(&safe,45,-60,false)&&!SlaiWetPoint(safe)){
            l.blockedPos=l.pos;l.blockedUntil=now+25;l.pos=safe;l.heading+=3.14159265f;PlaceAt(l.plo,safe,l.heading);
            l.path=nullptr;l.nextSearch=now+2;l.freeUntil=0;l.nextLocal=now;l.nextWaterTry=now+2;l.waterSince=0;
            l.lastProgress=now;l.progressPos=safe;l.nextProgressCheck=now+0.5f;PlaySlai(l,false);l.state="water-recover";
            std::printf("Slai: water recovery to dry ground\n");return true;
        }
    }
    l.state="water-recover";SlaiDrive(l,l.pos,0,dt);if(l.waterClip && now>=l.hurtUntil)PlayClip(l,l.waterClip);return true;
}
// A small private navigation graph: allow a detour to initially run toward the player,
// rather than insisting that every single step increases escape distance. No global navmesh yet.
bool StepSlaiDetour(LIVE& l,const glm::vec3& threat,bool stuck,float now,float dt)
{
    if(!l.navRoute.empty()){
        if(stuck){RememberSlaiFailure(l,l.navRoute.front(),false,now);ResetSlaiNav(l);l.navCooldown=now+0.7f;return false;}
        while(!l.navRoute.empty()&&Distance(l.pos,l.navRoute.front())<45)l.navRoute.pop_front();
        if(l.navRoute.empty()){ResetSlaiNav(l);l.navCooldown=now+0.7f;return false;}
        if(!SlaiEscapeConnection(l.pos,l.navRoute.front())){RememberSlaiFailure(l,l.navRoute.front(),false,now);ResetSlaiNav(l);l.navCooldown=now+0.7f;return false;}
        SlaiDrive(l,l.navRoute.front(),SlaiRunSpeed(),dt);PlaySlaiTravel(l,true,now,dt);l.state="flee-detour";return true;
    }
    if(l.navNodes.empty()){
        if(!stuck||now<l.navCooldown)return false;
        l.navNodes.push_back({l.pos,-1});l.navCursor=0;l.navStarted=now;l.navNext=now;
    }
    if(now>=l.navNext){
        l.navNext=now+0.07f;
        // Two nodes per slice; keep the physics queries bounded to avoid a large frame spike.
        for(int batch=0;batch<2 && l.navCursor<l.navNodes.size()&&l.navNodes.size()<56;++batch){
            const int idx=int(l.navCursor++);const glm::vec3 from=l.navNodes[idx].pos;
            for(int i=0;i<8&&l.navNodes.size()<56;++i){
                const float angle=i*0.78539816f;glm::vec3 q=from+glm::vec3(140*std::cos(angle),140*std::sin(angle),0);
                if(Distance(q,l.navNodes[0].pos)>800||!FDropOnGround(&q,50,-65,false)||SlaiWetPoint(q))continue;
                bool duplicate=false;for(const auto& n:l.navNodes)if(Distance(n.pos,q)<80){duplicate=true;break;}
                if(duplicate||SlaiFailedGoalNear(l,q,false,now)||!SlaiEscapeConnection(from,q))continue;
                l.navNodes.push_back({q,idx});
            }
        }
        int best=-1;float value=0;const float base=Distance(l.navNodes[0].pos,threat);
        for(size_t i=1;i<l.navNodes.size();++i){const auto& q=l.navNodes[i].pos;const float gain=Distance(q,threat)-base;const float score=gain+0.12f*Distance(q,l.navNodes[0].pos);if(score>value){best=int(i);value=score;}}
        if((best>0&&value>90)||l.navCursor>=l.navNodes.size()||l.navNodes.size()>=56||now-l.navStarted>=0.35f){
            if(best<0||value<55){ResetSlaiNav(l);l.navCooldown=now+4;return false;}
            for(int i=best;i>0;i=l.navNodes[i].parent)l.navRoute.push_front(l.navNodes[i].pos);
            l.navNodes.clear();l.navStarted=now;l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
            return StepSlaiDetour(l,threat,false,now,dt);
        }
    }
    SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);l.state="flee-plan";return true;
}
bool LiveGuard(LO* o)
{
    if (!o || !o->fInWorld || o->fRemoved || !FCidDerivedFrom(o->Cid(),0x38)) return false;
    // Only ordinary guards, not boss/special subclasses. Positive native HP required.
    GUARD* g = PguardFromLo(o);
    return g && FModSlaiOrdinaryGuard(o) && g->n33C > 0 && !FGuardState(g,42);
}
bool SlaiGuardSkipped(const LIVE& l,const LO* target,float now)
{
    return target && target->oid==l.skippedGuardOid && now<l.skippedGuardUntil;
}
bool SlaiLearnedGuardAvoid(const LIVE& l,const LO* target){
    if(!target||l.order==slainet_ui::Order::Attack)return false;
    const auto q=MemPoint(l.pos);
    return s_slaiMemory.avoid(SlaiError::GuardStall,q,q,int(target->oid),int(target->oidInstance))||
        s_slaiMemory.avoid(SlaiError::GuardDefeat,q,q,int(target->oid),int(target->oidInstance));
}
void SetSlaiCombatTarget(LIVE& l,LO* target,float now)
{
    if(!LiveGuard(target)||SlaiGuardSkipped(l,target,now)||l.attackTarget==target)return;
    CancelSlaiSwing(l);
    l.attackTarget=target;l.lastGuardSeen=now;l.combatNavTarget=nullptr;l.combatProbe=0;l.combatGoalValid=false;
    l.nextAttack=now;
    l.combatProgress.start(now,Distance(l.pos+glm::vec3(0,0,65),PosAloCenter(static_cast<ALO*>(target))),PguardFromLo(target)->n33C);
}
void AbandonSlaiCombat(LIVE& l,float now,bool skip)
{
    if(skip && LiveGuard(l.attackTarget)) {
        LearnSlaiError(l,SlaiError::GuardStall,l.pos,PosAloCenter(static_cast<ALO*>(l.attackTarget)),l.attackTarget);
        l.skippedGuardOid=l.attackTarget->oid;l.skippedGuardUntil=now+15.f;
        std::printf("Slai: combat stalled, skipping guard %d for 15s\n",l.skippedGuardOid);
    }
    CancelSlaiSwing(l);l.attackTarget=nullptr;l.combatNavTarget=nullptr;l.combatGoalValid=false;l.nextCombat=now+RandomRange(4,10);
    l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
    l.nextSearch=now;l.freeUntil=0;l.nextLocal=now;
}
LO* NearbyGuard(const LIVE& l,float now,const glm::vec3* protect=nullptr)
{
    const glm::vec3& pos=l.pos;
    LO* best = nullptr; float dist = 1500.0f*s_slaiProfile.enemyScale();
    for (GUARD* g : ApguardActive()) if (g && LiveGuard(g->palo) && !SlaiGuardSkipped(l,g->palo,now) && !SlaiLearnedGuardAvoid(l,g->palo))
    {
        const glm::vec3 q = PosAloCenter(g->palo);
        if(protect&&Distance(q,*protect)>1000.f)continue;
        float d = Distance(pos + glm::vec3(0,0,65),q);
        if (d < dist && SlaiClearLine(pos+glm::vec3(0,0,65),q)) { best=g->palo; dist=d; }
    }
    return best;
}
// The detector's entry layout differs between engine revisions. Only use
// a member when it is actually convertible to a LO pointer, and compare identity.
template<class E> bool SlaiDetectorTargets(const E& e,const LO* target)
{
    if constexpr(requires{static_cast<const LO*>(e.ploTarget);})if(static_cast<const LO*>(e.ploTarget)==target)return true;
    if constexpr(requires{static_cast<const LO*>(e.paloTarget);})if(static_cast<const LO*>(e.paloTarget)==target)return true;
    if constexpr(requires{static_cast<const LO*>(e.plo);})if(static_cast<const LO*>(e.plo)==target)return true;
    if constexpr(requires{static_cast<const LO*>(e.palo);})if(static_cast<const LO*>(e.palo)==target)return true;
    return false;
}
LO* SlaiThreatGuard(const LIVE& l)
{
    for(GUARD* g:ApguardActive())if(g&&LiveGuard(g->palo)&&int(g->palo->oid)==l.guardThreatOid&&int(g->palo->oidInstance)==l.guardThreatInstance)return g->palo;
    return nullptr;
}
void SampleSlaiThreats(LIVE& l,float now)
{
    if(now<l.guardProbe)return;
    l.guardProbe=now+0.18f;l.seenGuardRange=1e10f;
    const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
    float best=-1e20f;LO* chosen=nullptr;const char* reason="None";
    LO* incoming=nullptr;float closestIncoming=0.7f;
    if(g_psw)for(const auto& obj:g_psw->aploAll){
        LO* shot=obj.get();
        if(!shot||!shot->fInWorld||shot->fRemoved||!FCidDerivedFrom(shot->Cid(),0x4F)||!FLoActive(shot))continue;
        const glm::vec3 at=PosAloCenter(static_cast<ALO*>(shot)),delta=eye-at;
        if(Distance(eye,at)>1600.f)continue;
        const glm::vec3 velocity=VelAloPos(static_cast<ALO*>(shot));
        const float v2=glm::dot(velocity,velocity);if(v2<10000.f||!std::isfinite(v2))continue;
        const float t=glm::dot(delta,velocity)/v2;
        if(t<=0.f||t>=closestIncoming||glm::length(delta-velocity*t)>145.f||!SlaiClearLine(at,eye))continue;
        LO* launcher=PloProjectileLauncherActor(shot);
        if(LiveGuard(launcher)){incoming=launcher;closestIncoming=t;}
    }
    for(GUARD* g:ApguardActive())if(g&&g->palo){
        if(!LiveGuard(g->palo)){
            if(int(g->palo->oid)==l.guardHitOid&&int(g->palo->oidInstance)==l.guardHitInstance)l.guardHitUntil=0;
            if(int(g->palo->oid)==l.guardThreatOid&&int(g->palo->oidInstance)==l.guardThreatInstance){l.guardThreatUntil=0;l.guardRetreatUntil=0;}
            continue;
        }
        LO* guard=g->palo;const glm::vec3 q=PosAloCenter(g->palo);
        const float range=Distance(q,eye);
        if(range>2800.f*s_slaiProfile.enemyScale())continue;
        const bool hit=now<l.guardHitUntil&&int(guard->oid)==l.guardHitOid&&int(guard->oidInstance)==l.guardHitInstance;
        const bool visible=SlaiClearLine(eye,q);
        if(visible)l.seenGuardRange=std::min(l.seenGuardRange,range);
        bool alerted=false,seesSlai=false;
        if(g->pdet&&!g->pdet->fNever){
            for(const auto& entry:g->pdet->ae)if(entry.st==1){
                alerted=true;if(SlaiDetectorTargets(entry,l.plo))seesSlai=true;
            }
        }
        // Do not mistake every nearby patrolling guard for an attacking guard.
        // When the detector only exposes "sees someone", infer pressure from
        // actual facing, visibility and proximity / approach velocity.
        bool faces=false,closing=false;
        const glm::vec2 dir(eye-q);const float xy=glm::length(dir);
        if(xy>1.f)if(STEP* st=PstepFromLo(guard)){
            const float yaw=RadStepHeading(st);const glm::vec2 unit=dir/xy;
            faces=glm::dot(unit,glm::vec2(std::cos(yaw),std::sin(yaw)))>0.72f;
            closing=glm::dot(glm::vec2(VelAloPos(st->palo)),unit)>90.f;
        }
        const bool pressure=visible&&faces&&((alerted&&range<1500.f)||(closing&&range<520.f&&std::abs(q.z-eye.z)<220.f));
        const bool aimed=guard==incoming;
        if(!hit&&!aimed&&!seesSlai&&!pressure)continue;
        const float score=(hit?5000.f:aimed?4700.f:seesSlai?3500.f:alerted?2300.f:1200.f)-range;
        if(score>best){best=score;chosen=guard;reason=hit?"Recent guard attack":aimed?"Incoming guard projectile":seesSlai?"Guard detector":alerted?"Alerted guard facing Slai":"Guard approaching";}
    }
    if(chosen){
        l.guardThreatOid=int(chosen->oid);l.guardThreatInstance=int(chosen->oidInstance);
        l.guardThreatPos=PosAloCenter(static_cast<ALO*>(chosen));l.guardThreatReason=reason;
        l.guardThreatUntil=now+2.5f;
    }else if(now<l.guardHitUntil){
        // The aggressor may have streamed out, but the latest hit is still a danger.
        l.guardThreatOid=l.guardHitOid;l.guardThreatInstance=l.guardHitInstance;l.guardThreatPos=l.guardHitPos;
        l.guardThreatUntil=std::max(l.guardThreatUntil,l.guardHitUntil);l.guardThreatReason="Recent attack / last position";
    }else if(now>=l.guardThreatUntil){
        l.guardThreatOid=-1;l.guardThreatInstance=-1;l.guardThreatReason="None";
    }
    if(now<l.guardRetreatUntil&&now>=l.guardThreatUntil)l.guardThreatPos=l.guardRetreatPos;
}
void StrikeSlai(LIVE& l)
{
    LO* target = l.attackTarget;
    if (!LiveGuard(target) || SlaiGuardSkipped(l,target,g_clock.t)) return;
    const glm::vec3 q = PosAloCenter(static_cast<ALO*>(target));
    const glm::vec2 dir(q-l.pos);
    if (Distance(l.pos+glm::vec3(0,0,65),q)>kSlaiStrikeRange || !SlaiClearLine(l.pos+glm::vec3(0,0,65),q)) return;
    if(glm::length(dir)>1.f&&std::abs(std::remainder(std::atan2(dir.y,dir.x)-l.heading,6.2831853f))>0.8f)return;
    GUARD* original=PguardFromLo(target);
    if(!original)return;
    const int before=original->n33C;
    const bool alreadyKnockedOut=original->f330!=0;
    const int oid=int(target->oid), instance=int(target->oidInstance);
    SW* world=g_psw;
    const auto serial=world?world->serial:0;
    CTMSG m; m.ploSender=l.plo; m.ploReceiver=target; m.grfFilter=4; m.nState=-s_slaiProfile.strikeDamage();
    m.pos=q; m.vec=glm::vec3(std::cos(l.heading),std::sin(l.heading),0.0f)*150.0f;
    ALO* accepted=PaloAcceptContact(&m);
    // The guard registry owns the GUARD record, including after ordinary
    // unregistration. Never dereference a removed LO to obtain its identity.
    if(!world||g_psw!=world||world->serial!=serial)return;
    GUARD* guard=PguardFromLo(target);
    if(!guard||guard!=original)return;
    const bool confirmed=accepted==target;
    const bool knockedOut=!alreadyKnockedOut&&(guard->f330!=0||FGuardState(guard,42));
    const int actual=slainet::effectiveGuardDamage(before,guard->n33C,confirmed,knockedOut);
    if(actual>0){
        if(knockedOut||guard->n33C<=0){
            SlaiMemEvent(q,slainet_memory::Event::Guard);
            for(auto kind:{SlaiError::GuardStall,SlaiError::GuardDefeat})s_slaiMemory.success(kind,MemPoint(l.pos),MemPoint(q),oid,instance);
        }
        if(s_slaiProfile.owns(slainet::Strength)||s_slaiProfile.owns(slainet::Vampirism)){
            s_slaiProfile.successfulStrike();
            const int hpBefore=l.hp;
            l.hp+=s_slaiProfile.healFromDamage(actual,l.hp);
            SyncSlaiProfile(l);
            if(s_slaiProfile.owns(slainet::Vampirism))
                std::printf("SlaiNet: Vampirism guard %d damage %d%s heal %d HP %d -> %d / %d\n",oid,actual,knockedOut?" (knockout)":"",l.hp-hpBefore,hpBefore,l.hp,SlaiMaxHP());
        }
    }else if(s_slaiProfile.owns(slainet::Vampirism)&&std::getenv("SLY2N_HITDEBUG"))
        std::printf("SlaiNet: Vampirism no damage confirmed guard %d accepted %d HP %d -> %d flags 0x%X\n",oid,int(confirmed),before,guard->n33C,unsigned(m.grfAccepted));
}

bool SlaiMeshPath(LIVE& l,NAVREGION* reg,const glm::vec3& target,std::deque<glm::vec3>& route);
// Perception samples the world even while an attack, jump, flee or order
// owns motion. No pointer to a streamed or already collected pickup is stored.
void SampleSlaiRewards(LIVE& l,float now)
{
    SampleSlaiThreats(l,now);
    if(now<l.rewardProbe)return;
    l.rewardProbe=now+0.28f;l.nextPickupSearch=now;l.seenCoins=0;l.seenHeals=0;l.seenHighRewards=0;l.seenRewards.clear();
    const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
    auto candidates=ASlaiPickupTargets(eye,2000.f*s_slaiProfile.pickupScale());
    std::sort(candidates.begin(),candidates.end(),[&](const auto& a,const auto& b){return Distance(a.pos,eye)<Distance(b.pos,eye);});
    if(l.verticalReward){
        for(const auto& c:candidates)if(c.heal==l.verticalRewardHeal&&Distance(c.pos,l.verticalRewardPos)<125.f){l.verticalRewardSeen=now;break;}
    }
    for(const auto& c:candidates){
        if(!SlaiClearLine(eye,c.pos))continue;
        if(std::abs(c.pos.z-l.pos.z-65.f)>130.f)++l.seenHighRewards;
        if(c.heal)++l.seenHeals;else ++l.seenCoins;
        l.seenRewards.push_back({c.pos,c.heal});
        if(l.seenRewards.size()>=48)break;
    }
}
// Action arbitration is separate from sensing. A small detour never steals
// ownership from a strike, flight or explicit incompatible order.
bool StepSlaiPickup(LIVE& l,float now,float dt,bool healOnly,bool coinsOnly=false,float combatRange=-1.f)
{
    if(l.fleeing||l.jumping||l.hp<=0||now<l.hurtUntil||l.swingClip||l.theftPhase){
        l.pickupUntil=0;l.pickupStarted=0;return false;
    }
    const bool combat=combatRange>=0.f;
    if(combat&&now<l.combatPickupNext&&now>=l.combatPickupUntil)return false;
    if(l.pickupStarted>0&&now-l.pickupStarted>8.f){
        LearnSlaiError(l,SlaiError::Pickup,l.memoryWalkActive?l.memoryWalkFrom:l.pos,l.pickupGoal);
        l.pickupSkipPos=l.pickupGoal;l.pickupSkipUntil=now+30.f;l.pickupUntil=0;l.pickupStarted=0;
    }
    // A cached observation is rechecked against current collision and needs.
    // Prefer keeping the same reachable target instead of switching every scan.
    const SlaiMood mood=slainet_ui::effectivePersonality(s_slaiMood,l.order==slainet_ui::Order::Auto);
    LO* player=g_psw?PloPoCurrent(g_psw):nullptr;
    const bool valid=player&&player!=l.plo&&player->fInWorld&&!player->fRemoved&&FCidDerivedFrom(player->Cid(),0x34);
    const glm::vec3 playerPos=valid?PosAloCenter(static_cast<ALO*>(player)):glm::vec3(0);
    if(l.pickupHealOnly!=healOnly){l.pickupHealOnly=healOnly;l.nextPickupSearch=now;}
    const bool activeCombat=combat&&now<l.combatPickupUntil;
    float best=1e20f;glm::vec3 chosen(0);bool found=false,chosenHeal=false;std::deque<glm::vec3> chosenRoute;
    // Keep an active goal between scans, but expire it immediately on a new
    // perception sample if the coin has disappeared or becomes unreachable.
    if(now>=l.nextPickupSearch){
        l.nextPickupSearch=now+0.28f;
        int checkedCoins=0,checkedHeals=0,routeTests=0;
        for(const auto& c:l.seenRewards){
            if(c.heal?(coinsOnly||l.hp>=SlaiMaxHP()):(healOnly||!slainet::walletHasSpace(l.coins)))continue;
            if(mood==SlaiMood::Lovely&&valid&&Distance(c.pos,playerPos)>900.f)continue;
            const float distance=Distance(c.pos,l.pos);
            if(combat&&!slai_perception::combatReward(c.heal,l.hp,SlaiMaxHP(),combatRange,distance,activeCombat))continue;
            if(std::abs(c.pos.z-l.pos.z)>130.f||!SlaiClearLine(l.pos+glm::vec3(0,0,65),c.pos))continue;
            if(c.heal?++checkedHeals>8:++checkedCoins>12)continue;
            glm::vec3 q=c.pos;
            if(!FDropOnGround(&q,40,-150,false)||SlaiWetPoint(q)||std::abs(q.z-l.pos.z)>65.f)continue;
            if(now<l.pickupSkipUntil&&Distance(q,l.pickupSkipPos)<100.f)continue;
            if(AvoidSlaiError(SlaiError::Pickup,l.pos,q))continue;
            std::deque<glm::vec3> route;
            float cost=Distance(l.pos,q);
            if(!SlaiWalkConnection(l,l.pos,q)){
                // Combat detours must remain fast and local. During exploration,
                // allow a bounded native floor route around small obstacles.
                if(combat||++routeTests>3)continue;
                NAVREGION* reg=PregionAt(l.pos,false);
                if(!reg||PregionAt(q,false)!=reg||!SlaiMeshPath(l,reg,q,route)||route.empty())continue;
                glm::vec3 prev=l.pos;cost=0.f;
                for(const auto& waypoint:route){cost+=Distance(prev,waypoint);prev=waypoint;}
                if(Distance(prev,q)>20.f){
                    if(!SlaiWalkConnection(l,prev,q))continue;
                    cost+=Distance(prev,q);route.push_back(q);
                }
                if(cost>std::min(1900.f,distance*1.8f+200.f))continue;
            }
            float score=cost-(c.heal?550.f:0.f);
            if(mood==SlaiMood::Daring&&valid&&!c.heal&&Distance(c.pos,playerPos)<850.f)score-=350.f;
            if(l.pickupStarted>0&&l.pickupHeal==c.heal&&Distance(q,l.pickupGoal)<100.f)score-=250.f;
            if(score<best){best=score;chosen=q;chosenHeal=c.heal;found=true;chosenRoute=std::move(route);}
        }
        if(found){
            if(l.pickupStarted==0||l.pickupHeal!=chosenHeal||Distance(chosen,l.pickupGoal)>100.f)l.pickupStarted=now;
            l.pickupGoal=chosen;l.pickupHeal=chosenHeal;l.pickupUntil=now+0.5f;l.pickupRoute=std::move(chosenRoute);
        }else{l.pickupUntil=0;l.pickupStarted=0;}
    }
    if(now>=l.pickupUntil)return false;
    if(l.pickupHeal?(coinsOnly||l.hp>=SlaiMaxHP()):(healOnly||!slainet::walletHasSpace(l.coins)))return false;
    if(combat&&!slai_perception::combatReward(l.pickupHeal,l.hp,SlaiMaxHP(),combatRange,Distance(l.pos,l.pickupGoal),activeCombat))return false;
    if(combat)l.pickupRoute.clear();
    while(!l.pickupRoute.empty()&&Distance(l.pos,l.pickupRoute.front())<28.f)l.pickupRoute.pop_front();
    const glm::vec3 waypoint=l.pickupRoute.empty()?l.pickupGoal:l.pickupRoute.front();
    if(!SlaiWalkConnection(l,l.pos,waypoint)){LearnSlaiError(l,SlaiError::Pickup,l.pos,l.pickupGoal);l.pickupUntil=0;l.pickupStarted=0;return false;}
    if(combat&&!activeCombat){l.combatPickupUntil=now+(l.pickupHeal?2.3f:1.2f);l.combatPickupNext=l.combatPickupUntil+3.f;}
    l.state=l.pickupHeal?(combat?"combat-heal":"heal"):(combat?"combat-coin-detour":"pickup");
    l.restUntil=0;l.lastProgress=now;l.progressPos=l.pos;
    const float distance=glm::length(glm::vec2(waypoint-l.pos));
    if(distance>10){
        const bool run=(combat||slainet_memory::runForReward(distance,l.pickupHeal,l.hp,SlaiMaxHP()))&&l.run;
        SlaiDrive(l,waypoint,std::min(run?SlaiRunSpeed():c_sSlaiWalk,distance*4.f),dt);PlaySlaiTravel(l,run,now,dt);
    }else{SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);}
    return true;
}

// Join authored guard patrols via bounded, physically checked intermediate waypoints.
// No GUARD cast of Slai, no script execution, no movement by teleportation.
void ResetSlaiPatrolPlan(LIVE& l)
{
    l.patrolNodes.clear(); l.patrolEntries.clear(); l.patrolRoute.clear();
    l.patrolCursor=0; l.patrolTarget=nullptr;
}
bool SlaiPatrolSample(const CRV* c,float s,glm::vec3& q)
{
    if(!c||c->as.size()<2)return false;
    glm::vec3 tangent(0),raw(0);
    EvalCrvS(c,BoundS(c,s),&raw,&tangent);
    if(!std::isfinite(raw.x)||!std::isfinite(raw.y)||!std::isfinite(raw.z))return false;
    q=raw;
    // Preserve the authored floor level: don't project a roof route onto a street far below.
    return FDropOnGround(&q,100,-100,false)&&std::abs(q.z-raw.z)<=100&&!SlaiWetPoint(q);
}
bool TrySlaiPatrolWater(LIVE& l,const CRV* c,float now)
{
    STEP* st=PstepFromLo(l.plo);
    if(!c||!l.path||!st||!st->pxpFloor||!l.jumpClip||now<l.nextJump||now<l.nextWaterCrossProbe)return false;
    l.nextWaterCrossProbe=now+0.8f;
    glm::vec3 near(0);
    if(SlaiPatrolSample(c,l.s+l.dir*85.f,near)&&Distance(l.pos,near)>15.f&&GroundConnection(l.pos,near))return false;
    for(float offset:{130.f,190.f,250.f,310.f,370.f,430.f,480.f}){
        const float at=BoundS(c,l.s+l.dir*offset);
        glm::vec3 q(0),ahead(0);
        if(!SlaiPatrolSample(c,at,q)||!SlaiPatrolSample(c,at+l.dir*65.f,ahead)||Distance(q,ahead)<15.f||!GroundConnection(q,ahead))continue;
        if(LaunchSlaiWaterCross(l,q,l.path,at,l.dir,now))return true;
    }
    return false;
}
bool StepSlaiPatrolPlan(SW* psw,LIVE& l,bool request,bool stuck,float now,float dt)
{
    auto fail=[&](float delay){ResetSlaiPatrolPlan(l);l.patrolRetry=now+std::max(delay,8.0f);return false;};
    if(l.patrolTarget){
        if(stuck&&now-l.patrolStarted>1.3f){
            if(!l.patrolRoute.empty())RememberSlaiFailure(l,l.patrolRoute.front(),false,now);
            return fail(3.f);
        }
        while(!l.patrolRoute.empty()&&Distance(l.pos,l.patrolRoute.front())<30.f)l.patrolRoute.pop_front();
        if(l.patrolRoute.empty()){
            const CRV* c=PcrvFromLo(l.patrolTarget);glm::vec3 q(0);
            if(!SlaiPatrolSample(c,l.patrolTargetS,q)||Distance(l.pos,q)>55.f||!GroundConnection(l.pos,q))return fail(3.f);
            if(l.path!=l.patrolTarget)RememberPath(l,l.path);
            l.path=l.patrolTarget;l.s=l.patrolTargetS;l.dir=l.patrolTargetDir;
            l.routeSince=now;l.nextSwitch=now+6.f;l.nextDirection=now+2.f;
            l.freeUntil=0;l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
            std::printf("Slai: connected to native patrol %d\n",l.path->oid);
            ResetSlaiPatrolPlan(l);l.patrolRetry=now+10.f;
            l.state="patrol-joined";return false;
        }
        const glm::vec3 q=l.patrolRoute.front();
        if(!GroundConnection(l.pos,q)){
            if(l.patrolRoute.size()==1&&SlaiWaterBetween(l.pos,q)){
                if(now<l.nextJump){SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);l.lastProgress=now;return true;}
                if(LaunchSlaiWaterCross(l,q,l.patrolTarget,l.patrolTargetS,l.patrolTargetDir,now)){ResetSlaiPatrolPlan(l);l.patrolRetry=now+8.f;return true;}
                RememberSlaiFailure(l,q,true,now);
            }else RememberSlaiFailure(l,q,false,now);
            return fail(3.f);
        }
        SlaiDrive(l,q,c_sSlaiWalk,dt);PlaySlaiTravel(l,false,now,dt);l.state="patrol-connect";return true;
    }
    if(l.patrolNodes.empty()){
        if(!request||now<l.patrolRetry)return false;
        STEP* st=PstepFromLo(l.plo);if(!st||!st->pxpFloor)return false;
        // Gather nearby points from genuine patrol curves, including points beyond their nearest point.
        std::vector<SlaiPatrolEntry> rawEntries;
        for(LO* path:PatrolPaths(psw)){
            const CRV* c=PcrvFromLo(path);if(!c||c->as.size()<2)continue;
            glm::vec3 raw(0);float ns=0;NearestCrvAll(c,l.pos,&raw,nullptr,nullptr,&ns);
            if(!std::isfinite(ns)||Distance(l.pos,raw)>950.f)continue;
            const bool recent=std::find(l.recentPaths.begin(),l.recentPaths.end(),path)!=l.recentPaths.end();
            for(float offset:{0.f,180.f,-180.f,360.f,-360.f}){
                const float at=BoundS(c,ns+offset);glm::vec3 p(0),t(0);EvalCrvS(c,at,&p,&t);
                const float d=Distance(l.pos,p);
                if(!std::isfinite(d)||d<45.f||d>850.f||std::abs(p.z-l.pos.z)>160.f)continue;
                if(std::any_of(rawEntries.begin(),rawEntries.end(),[&](const SlaiPatrolEntry& e){return e.path==path&&std::abs(e.s-at)<35.f;}))continue;
                rawEntries.push_back({path,at,1,p,d+(path==l.path?140.f:0.f)+(recent?100.f:0.f)});
            }
        }
        std::sort(rawEntries.begin(),rawEntries.end(),[](const SlaiPatrolEntry& a,const SlaiPatrolEntry& b){return a.score<b.score;});
        int checked=0;
        for(auto e:rawEntries){
            if(++checked>18||l.patrolEntries.size()>=10)break;
            const CRV* c=PcrvFromLo(e.path);
            if(!SlaiPatrolSample(c,e.s,e.pos)||SlaiFailedGoalNear(l,e.pos,false,now))continue;
            bool exit=false;
            for(int dir:{1,-1}){glm::vec3 ahead(0);
                if(SlaiPatrolSample(c,e.s+dir*65.f,ahead)&&Distance(e.pos,ahead)>15.f&&GroundConnection(e.pos,ahead)&&!SlaiFailedGoalNear(l,ahead,false,now)){
                    e.dir=dir;exit=true;break;}}
            if(exit)l.patrolEntries.push_back(e);
        }
        if(l.patrolEntries.empty())return fail(4.f);
        l.patrolNodes.push_back({l.pos,-1});l.patrolCursor=0;l.patrolStarted=now;l.patrolNext=now;
    }
    if(now-l.patrolStarted>=0.9f||Distance(l.pos,l.patrolNodes.front().pos)>85.f)return fail(3.f);
    if(now>=l.patrolNext){
        l.patrolNext=now+0.08f;
        // Test one node per slice, using short links and a fixed maximum graph size.
        if(l.patrolCursor>=l.patrolNodes.size())return fail(3.f);
        const int idx=int(l.patrolCursor++);const glm::vec3 from=l.patrolNodes[idx].pos;
        // Try every short walking entry at this node before considering a water link.
        for(int pass=0;pass<2;++pass)for(const auto& e:l.patrolEntries){
            const float span=Distance(from,e.pos);
            if(span>500.f)continue;
            if(pass==0){
                if(span>185.f||!GroundConnection(from,e.pos))continue;
            }else{
                SlaiVerticalPlan crossing;
                if(SlaiFailedGoalNear(l,e.pos,true,now)||!PlanSlaiWaterCross(l,from,e.pos,crossing))continue;
            }
            l.patrolTarget=e.path;l.patrolTargetS=e.s;l.patrolTargetDir=e.dir;
            l.patrolRoute.push_front(e.pos);
            for(int i=idx;i>0;i=l.patrolNodes[i].parent)l.patrolRoute.push_front(l.patrolNodes[i].pos);
            l.patrolNodes.clear();l.patrolEntries.clear();l.patrolStarted=now;
            l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
            std::printf("Slai: native patrol connector %d (%zu waypoints)\n",e.path->oid,l.patrolRoute.size());
            return StepSlaiPatrolPlan(psw,l,false,false,now,dt);
        }
        for(int i=0;i<8&&l.patrolNodes.size()<56;++i){
            const float angle=i*0.78539816f;glm::vec3 q=from+glm::vec3(140.f*std::cos(angle),140.f*std::sin(angle),0);
            if(Distance(q,l.patrolNodes.front().pos)>800.f||!FDropOnGround(&q,50,-65,false)||SlaiWetPoint(q))continue;
            if(std::any_of(l.patrolNodes.begin(),l.patrolNodes.end(),[&](const SlaiNavNode& n){return Distance(n.pos,q)<75.f;}))continue;
            if(SlaiFailedGoalNear(l,q,false,now)||!GroundConnection(from,q))continue;
            l.patrolNodes.push_back({q,idx});
        }
    }
    SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);l.lastProgress=now;l.progressPos=l.pos;l.state="patrol-plan";return true;
}

// Reuse the world's original navmesh (NAVREGION) without pretending a JT is a GUARD.
// Physical validation remains mandatory: a guard mesh may include geometry Slai cannot use.
void ResetSlaiMesh(LIVE& l,bool keepChain=false)
{
    l.meshRoute.clear();l.meshJump=false;l.meshMode=-1;l.meshUntil=0;l.meshProgress.reset();
    if(!keepChain){l.meshChain.clear();l.meshChainActive=false;}
}
bool SlaiMeshFloor(const glm::vec3& raw,glm::vec3& q)
{
    q=raw;
    return std::isfinite(q.x)&&std::isfinite(q.y)&&std::isfinite(q.z)&&
        FDropOnGround(&q,65,-75,false)&&std::abs(q.z-raw.z)<=75.f&&!SlaiWetPoint(q);
}
bool SlaiMeshLeg(LIVE& l,NAVREGION* reg,const glm::vec3& from,const glm::vec3& to)
{
    if(SlaiFailedGoalNear(l,to,false,g_clock.t)||!SlaiWalkConnection(l,from,to))return false;
    // A mesh polygon is authoritative when both ends lie outside it. Permit leaving
    // a polygon if a dynamic object appeared around Slai, but never enter another.
    if(auto* poly=PpolyOnSegment(reg,from,to))
        if(!FPolyContains(poly,from)||FPolyContains(poly,to))return false;
    return true;
}
bool SlaiMeshPath(LIVE& l,NAVREGION* reg,const glm::vec3& target,std::deque<glm::vec3>& route)
{
    route.clear();if(!reg)return false;
    glm::vec4 pts[48];
    if(Distance(l.pos,target)<=260.f&&SlaiMeshLeg(l,reg,l.pos,target)&&!FNavBlocked(reg,l.pos,target,0)){
        route.push_back(target);return true;
    }
    const int count=CposNavPath(reg,l.pos,target,48,pts);
    if(count<2)return false;
    glm::vec3 last=l.pos;
    for(int i=1;i<count;++i){
        glm::vec3 q(0);if(!SlaiMeshFloor(glm::vec3(pts[i]),q))return false;
        if(Distance(last,q)<15.f)continue;
        // Split long mesh edges: avoid undersampling ramps or intervening obstacles.
        const int pieces=std::max(1,int(std::ceil(Distance(last,q)/260.f)));
        if(pieces>32||route.size()+size_t(pieces)>96)return false;
        const glm::vec3 start=last;
        for(int j=1;j<=pieces;++j){
            glm::vec3 p(0);if(!SlaiMeshFloor(glm::mix(start,q,float(j)/pieces),p))return false;
            if(!SlaiMeshLeg(l,reg,last,p)){
                // Native obstacle polygon: test a few outward corners, not an unbounded grid.
                NAVPOLY* poly=PpolyOnSegment(reg,last,p);
                if(!poly||poly->aposWorld.empty())return false;
                const glm::vec2 center((poly->posMin+poly->posMax)*0.5f);
                struct Candidate{glm::vec3 q;float cost;};std::vector<Candidate> candidates;
                for(const auto& v:poly->aposWorld){
                    glm::vec2 dir=glm::vec2(v)-center;float n=glm::length(dir);if(n<1.f)continue;
                    glm::vec3 q=glm::vec3(v)+glm::vec3(dir*(48.f/n),0);q.z=last.z;
                    candidates.push_back({q,Distance(last,q)+Distance(q,p)});
                }
                std::sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.cost<b.cost;});
                bool found=false;int checked=0;
                for(const auto& c:candidates){if(++checked>6)break;glm::vec3 q;
                    if(!SlaiMeshFloor(c.q,q)||PregionAt(q,false)!=reg||FNavBlocked(reg,last,q,0)||FNavBlocked(reg,q,p,0))continue;
                    if(!SlaiMeshLeg(l,reg,last,q)||!SlaiMeshLeg(l,reg,q,p))continue;
                    if(route.size()>=95)return false;route.push_back(q);found=true;break;}
                if(!found)return false;
            }
            route.push_back(p);last=p;
        }
    }
    // CposNavPath can truncate or project a target onto a different floor.
    if(route.empty()||Distance(last,target)>95.f){route.clear();return false;}
    if(Distance(last,target)>12.f){
        if(!SlaiWalkConnection(l,last,target)||(PregionAt(target,false)==reg&&FNavBlocked(reg,last,target,0))||route.size()>=96){route.clear();return false;}
        route.push_back(target);
    }
    return true;
}

// Map PADs have an authored endpoint (frame binding 1088). Keep takeoff,
// target and actual flight together; never call the map's mission script.
bool ReadSlaiPad(SW* psw,LIVE& l,OID oid,glm::vec3& from,glm::vec3& to,float now,bool checkFailure=true)
{
    LO* pad=PloFindSwObjectByOid(psw,oid);
    if(!pad||!pad->fInWorld||pad->fRemoved||pad->Cid()!=0x53||!pad->pframe)return false;
    CRef* ref=pad->pframe->PrefFindBinding(1088,1);if(!ref||ref->m_tagk!=TAGK_Vector)return false;
    from=PosAloCenter(static_cast<ALO*>(pad));to=ref->GetVector();
    if(!std::isfinite(from.x)||!std::isfinite(from.y)||!std::isfinite(from.z)||
       !std::isfinite(to.x)||!std::isfinite(to.y)||!std::isfinite(to.z))return false;
    if(!FDropOnGround(&from,100,-150,false)||SlaiWetPoint(from))return false;
    // Keep the authored high reference even if it is in the air or
    // directly above the spring. The actual landing is chosen separately.
    if(to.z-from.z<65.f||to.z-from.z>1800.f)return false;
    (void)l;(void)now;(void)checkFailure;
    return true;
}
// A native rebound supplies its own vz. Solve only the horizontal component
// if it already has enough height/time, checking the complete remaining arc.
bool PlanSlaiPadArc(const glm::vec3& from,const glm::vec3& to,float gravity,SlaiVerticalPlan& plan,float nativeVz=0.f,bool nativeOnly=false)
{
    if(!std::isfinite(gravity)||gravity<=1.f)return false;
    const glm::vec3 d=to-from;
    auto test=[&](float vz){
        const float t=SlaiFlightTime(vz,gravity,d.z);
        if(t<0.2f||t>3.5f||vz<=0.f)return false;
        const glm::vec3 vel(d.x/t,d.y/t,vz);
        if(!std::isfinite(vel.x)||!std::isfinite(vel.y)||glm::length(glm::vec2(vel))>kSlaiPadMaxSpeed||
           !SlaiRoofArc(from,vel,gravity,t,true,true))return false;
        plan={vel,{},t,0,false,true,true};return true;
    };
    if(nativeVz>120.f&&test(nativeVz))return true;
    if(nativeOnly||d.z<40.f||d.z>1800.f)return false;
    // More than one clearance margin avoids rejecting a useful map route
    // just because its lowest valid-looking parabola clips the edge.
    for(float margin:{100.f,160.f,240.f,320.f})
        if(test(std::sqrt(2.f*gravity*(d.z+margin))))return true;
    return false;
}
// A spring's authored target can be straight above its trigger, while
// the actual intention is the adjacent roof, coin, or other NAV surface.
// Check a bounded neighbourhood on the upper level, never invent a floor.
bool SelectSlaiPadLanding(LIVE& l,const glm::vec3& start,const glm::vec3& padFrom,
                         const glm::vec3& reference,const glm::vec3* interest,bool away,
                         float gravity,float now,glm::vec3& to,SlaiVerticalPlan& plan,
                         float nativeVz=0.f,bool nativeOnly=false)
{
    struct Landing {glm::vec3 point;float score;};
    std::vector<Landing> candidates;
    auto offer=[&](glm::vec3 p,bool authored){
        const float refHeight=reference.z;
        if(!FDropOnGround(&p,105.f,-165.f,false)||std::abs(p.z-refHeight)>175.f||
           p.z-padFrom.z<65.f||p.z-padFrom.z>1800.f||SlaiWetPoint(p)||
           !SlaiAuthoredFooting(p)||SlaiFailedGoalNear(l,p,true,now))return;
        for(const auto& c:candidates)if(Distance(c.point,p)<35.f)return;
        const float horizontal=glm::length(glm::vec2(p-padFrom));
        // Avoid a pointless straight-up-and-down loop when another safe
        // destination on the same level matches the current intention.
        float score=(authored?45.f:0.f)-0.10f*Distance(p,reference);
        if(interest){
            const float gain=(away?1.f:-1.f)*(Distance(p,*interest)-Distance(l.pos,*interest));
            if(gain<35.f)return;
            score+=gain;
        }else if(horizontal<75.f)score-=150.f;
        else score+=std::min(horizontal,250.f)*0.25f;
        candidates.push_back({p,score});
    };
    offer(reference,true);
    if(!candidates.empty()&&glm::length(glm::vec2(candidates.front().point-padFrom))>=100.f&&
       (!interest||(!away&&Distance(candidates.front().point,*interest)<100.f))){
        const auto candidate=candidates.front().point;
        if(PlanSlaiPadArc(start,candidate,gravity,plan,nativeVz,nativeOnly)){to=candidate;return true;}
    }
    // Exact intended XY if it is close to the authored exit and its
    // supporting surface is at the same upper level.
    if(interest&&!away&&glm::length(glm::vec2(*interest-reference))<=650.f&&
       std::abs(interest->z-reference.z)<=240.f)
        offer(glm::vec3(interest->x,interest->y,reference.z),false);
    glm::vec2 direction=interest?glm::vec2(*interest-reference):glm::vec2(std::cos(l.heading),std::sin(l.heading));
    if(away)direction=-direction;
    const float n=glm::length(direction);
    if(n>1.f)direction/=n;else direction=glm::vec2(std::cos(l.heading),std::sin(l.heading));
    const float heading=std::atan2(direction.y,direction.x);
    for(float radius:{180.f,350.f,550.f})for(float angle:{0.f,0.78539816f,-0.78539816f,1.57079633f,-1.57079633f,3.14159265f}){
        const float a=heading+angle;
        offer(reference+glm::vec3(radius*std::cos(a),radius*std::sin(a),0.f),false);
    }
    std::sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){return a.score>b.score;});
    int tested=0;
    for(const auto& c:candidates){
        if(++tested>8)break;
        if(PlanSlaiPadArc(start,c.point,gravity,plan,nativeVz,nativeOnly)){to=c.point;return true;}
    }
    return false;
}
void MarkSlaiPadAvoid(LIVE& l,int oid,const glm::vec3& from,float now){
    l.padAvoidOid=oid;l.padAvoidFrom=from;l.padAvoidUntil=now+15.f;
    l.nextPad=std::max(l.nextPad,now+3.f);
}
bool BeginSlaiPadFlight(LIVE& l,STEP* st,int oid,const glm::vec3& from,const glm::vec3& to,
                       const SlaiVerticalPlan& plan,float now,bool native,bool exit=false)
{
    if(!LaunchSlaiVerticalPlan(l,st,to,plan,now))return false;
    l.padFlightOid=oid;l.padFlightFrom=from;l.padFlightExit=exit;
    l.padLastOid=oid;l.padLastTarget=to;l.padLaunchFeet=l.pos;l.padFlightEnd=now+plan.flight;
    l.padNativeTicks=0;l.padNativeMotionAt=-1e6f;l.padActualTravel=0.f;
    l.padWantedXY=glm::length(glm::vec2(plan.velocity));l.padBeforeXY=l.padWantedXY;
    l.padStatus=native?"Native rebound acquired":"PAD flight launched";
    l.authoredFlight=true;l.flightHorizontalLimit=kSlaiPadMaxSpeed;
    l.nextPad=now+15.f;ResetSlaiPad(l);ResetSlaiMesh(l);ResetSlaiNav(l);ResetSlaiPatrolPlan(l);
    l.verticalApproach=false;l.state=l.verticalState=exit?"map-pad-exit":native?"map-pad-rebound":"map-pad-jump";
    l.worldDecision=exit?"Leave blocked map pad":"Guide impulse to selected landing";
    std::printf("Slai: PAD %d %s target %.0f %.0f %.0f, velocity %.0f %.0f %.0f, flight %.2f\n",
        oid,exit?"exit":native?"caught native rebound":"launch",to.x,to.y,to.z,plan.velocity.x,plan.velocity.y,plan.velocity.z,plan.flight);
    return true;
}
// If the native object has already lifted Slai before the 25u approach
// threshold, adopt that flight at once. Do not send an airborne actor back
// to the ground steering controller or repeatedly apply upward impulses.
bool AdoptSlaiPadBounce(SW* psw,LIVE& l,STEP* st,float now)
{
    if(!psw||!st||l.jumping||!l.jumpClip||now<l.hurtUntil||SlaiWetPoint(l.pos))return false;
    const glm::vec3 vel=VelAloPos(st->palo);
    if(!std::isfinite(vel.z)||vel.z<180.f||now<l.padAdoptProbe)return false;
    l.padAdoptProbe=now+0.07f;
    const SOST* physics=Psost(st->palo);if(!physics||!std::isfinite(physics->dvGravity.z)||physics->dvGravity.z>=-1.f)return false;
    const float gravity=-physics->dvGravity.z;
    int oid=-1;glm::vec3 from(0),to(0);float best=110.f;
    auto consider=[&](OID id){
        LO* object=PloFindSwObjectByOid(psw,id);
        if(!object||!object->fInWorld||object->fRemoved||object->Cid()!=0x53)return;
        const glm::vec3 raw=PosAloCenter(static_cast<ALO*>(object));
        if(glm::length(glm::vec2(l.pos-raw))>best+35.f||std::abs(l.pos.z-raw.z)>300.f)return;
        glm::vec3 a(0),b(0);if(!ReadSlaiPad(psw,l,id,a,b,now,false))return;
        const float span=glm::length(glm::vec2(l.pos-a));
        if(span>=best||l.pos.z<a.z-40.f||l.pos.z>a.z+170.f)return;
        best=span;oid=int(id);from=a;to=b;
    };
    if(l.padOid>=0)consider(OID(l.padOid));
    if(oid<0)for(OID id:l.reportedPads)consider(id);
    if(oid<0)return false;
    SlaiVerticalPlan plan;
    l.padLastOid=oid;l.padStatus="Native rebound detected";
    const bool avoiding=oid==l.padAvoidOid&&now<l.padAvoidUntil;
    const bool nativeOnly=now<l.nextJump||l.pos.z-from.z>85.f;
    // Retain the selected landing/goal across the ground-to-air transition.
    // Prefer keeping the real bounce impulse for all candidate surfaces.
    const bool selected=l.padOid==oid;
    const glm::vec3* intent=selected&&l.padMode!=0?&l.padIntent:
        l.verticalReward?&l.verticalRewardFloor:nullptr;
    const bool retreat=selected&&l.padMode==2;
    glm::vec3 landing(0);
    if(!avoiding){
        if(selected&&!SlaiFailedGoalNear(l,l.padLanding,true,now)&&SlaiAuthoredFooting(l.padLanding)&&
           PlanSlaiPadArc(l.pos,l.padLanding,gravity,plan,vel.z,true))
            return BeginSlaiPadFlight(l,st,oid,from,l.padLanding,plan,now,true);
        if(SelectSlaiPadLanding(l,l.pos,from,to,intent,retreat,gravity,now,landing,plan,vel.z,true))
            return BeginSlaiPadFlight(l,st,oid,from,landing,plan,now,true);
        if(!nativeOnly&&SelectSlaiPadLanding(l,l.pos,from,to,intent,retreat,gravity,now,landing,plan,vel.z,false))
            return BeginSlaiPadFlight(l,st,oid,from,landing,plan,now,true);
    }
    // A bad or recently failed pad must not trap the actor in an endless
    // vertical rebound. Try an adjacent dry landing using the existing vz.
    MarkSlaiPadAvoid(l,oid,from,now);
    for(float r:{180.f,260.f,340.f})for(int i=0;i<8;++i){
        const float a=l.heading+float(i)*0.78539816f;
        glm::vec3 q=from+glm::vec3(std::cos(a)*r,std::sin(a)*r,0.f);
        if(!FDropOnGround(&q,65.f,-90.f,false)||std::abs(q.z-from.z)>65.f||!SlaiAuthoredFooting(q))continue;
        if(!PlanSlaiPadArc(l.pos,q,gravity,plan,vel.z,true))continue;
        return BeginSlaiPadFlight(l,st,oid,from,q,plan,now,true,true);
    }
    l.padStatus="Rebound: no checked landing";
    ResetSlaiPad(l);
    return false; // no safe intercept: native physics still owns the fall
}
// Leave a rejected pad's trigger before attempting an unrelated path.
bool StepSlaiPadExit(LIVE& l,float now,float dt){
    if(l.padAvoidOid<0||now>=l.padAvoidUntil||glm::length(glm::vec2(l.pos-l.padAvoidFrom))>145.f||
       std::abs(l.pos.z-l.padAvoidFrom.z)>90.f)return false;
    for(float r:{200.f,280.f})for(int i=0;i<8;++i){
        const float a=l.heading+float(i)*0.78539816f;
        glm::vec3 q=l.padAvoidFrom+glm::vec3(std::cos(a)*r,std::sin(a)*r,0.f);
        if(!FDropOnGround(&q,55.f,-80.f,false)||std::abs(l.pos.z-q.z)>65.f||!SlaiWalkConnection(l,l.pos,q))continue;
        SlaiDrive(l,q,c_sSlaiWalk,dt);PlaySlaiTravel(l,false,now,dt);
        l.state="map-pad-exit";return true;
    }
    return false;
}
bool TrySlaiPad(SW* psw,LIVE& l,const glm::vec3* interest,bool away,float dt)
{
    STEP* st=PstepFromLo(l.plo);const float now=g_clock.t;
    const int mode=away?2:interest?1:0;
    if(!psw||!st||!l.jumpClip||now<l.hurtUntil){ResetSlaiPad(l);return false;}
    if(!st->pxpFloor||l.jumping||now<l.nextJump)return false;
    if(l.padOid>=0&&(now>=l.padUntil||mode!=l.padMode||(interest&&Distance(*interest,l.padIntent)>500.f)))ResetSlaiPad(l);
    if(l.padOid<0&&now<l.nextPad)return false;
    const SOST* physics=Psost(st->palo);if(!physics||!std::isfinite(physics->dvGravity.z)||physics->dvGravity.z>=-1.f)return false;
    const float g=-physics->dvGravity.z;
    glm::vec3 from(0),to(0);
    if(l.padOid<0){
        l.nextPad=now+1.5f;
        struct Candidate {OID oid;float score;glm::vec3 from,to;};std::vector<Candidate> candidates;
        for(OID oid:l.reportedPads){
            if(int(oid)==l.padAvoidOid&&now<l.padAvoidUntil)continue;
            glm::vec3 a(0),b(0);if(!ReadSlaiPad(psw,l,oid,a,b,now))continue;
            const float distance=Distance(l.pos,a);
            if(distance>(away?850.f:1550.f)||std::abs(a.z-l.pos.z)>100.f)continue;
            const float gain=interest?(away?1.f:-1.f)*(Distance(b,*interest)-Distance(l.pos,*interest)):100.f;
            // The authored reference is not necessarily the actual landing;
            // screen the real gain after choosing a supported upper surface.
            candidates.push_back({oid,gain-0.65f*distance,a,b});
        }
        std::sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){return a.score>b.score;});
        int tested=0;
        for(const auto& c:candidates){
            if(++tested>6)break;
            SlaiVerticalPlan plan;glm::vec3 landing(0);
            if(!SelectSlaiPadLanding(l,c.from,c.from,c.to,interest,away,g,now,landing,plan)){
                l.padLastOid=int(c.oid);l.padLastTarget=c.to;l.padStatus="No checked upper landing";
                l.padNativeTicks=0;l.padActualTravel=0.f;l.padWantedXY=0.f;l.padBeforeXY=0.f;continue;
            }
            std::deque<glm::vec3> route;
            if(Distance(l.pos,c.from)>25.f){
                if(SlaiWalkConnection(l,l.pos,c.from))route.push_back(c.from);
                else if(!SlaiMeshPath(l,PregionAt(l.pos,false),c.from,route))continue;
            }
            l.padOid=int(c.oid);l.padMode=mode;l.padIntent=interest?*interest:l.pos;
            l.padTakeoff=c.from;l.padLanding=landing;l.padProgress.reset();
            l.padLastOid=l.padOid;l.padLastTarget=landing;l.padStatus="Approaching selected landing";
            l.padNativeTicks=0;l.padActualTravel=0.f;l.padWantedXY=0.f;l.padBeforeXY=0.f;
            l.padRoute=std::move(route);l.padUntil=now+12.f;l.padCheck=now;
            ResetSlaiMesh(l);ResetSlaiNav(l);ResetSlaiPatrolPlan(l);
            l.verticalApproach=false;l.freeUntil=0;l.hasCommandedGoal=false;l.restUntil=0;l.nextRest=std::max(l.nextRest,now+12.f);
            std::printf("Slai: approaching authored pad %d\n",l.padOid);break;
        }
        if(l.padOid<0)return false;
    }
    if(!ReadSlaiPad(psw,l,OID(l.padOid),from,to,now)){ResetSlaiPad(l);return false;}
    l.padTakeoff=from;
    // Do not replace the chosen upper surface with the raw spring binding.
    to=l.padLanding;
    if(!SlaiAuthoredFooting(to)){l.padStatus="Landing no longer supported";ResetSlaiPad(l);return false;}
    while(!l.padRoute.empty()&&Distance(l.pos,l.padRoute.front())<(l.padRoute.size()==1?18.f:30.f))l.padRoute.pop_front();
    // Approach the actual trigger first. Do not pre-empt the map's
    // impulse at 65u as in v067. Only a pad that does not lift this
    // NPC gets one validated synthetic fallback.
    if(Distance(l.pos,from)<=25.f){
        if(l.padArrivedAt<0.f)l.padArrivedAt=now;
        const glm::vec3 current=VelAloPos(st->palo);
        if(now-l.padArrivedAt<0.35f||current.z>120.f){
            st->nMotion=-1;st->vecVel=glm::vec3(0);
            // Brake only while still on the ground, never erase a bounce.
            if(st->pxpFloor&&current.z<=120.f)SetAloVelocityTo(st->palo,glm::vec3(0,0,current.z));
            l.padStatus="Waiting for native impulse";l.state="map-pad-trigger";
            return true;
        }
        SlaiVerticalPlan plan;
        if(PlanSlaiPadArc(l.pos,to,g,plan)){
            const int oid=l.padOid;
            if(BeginSlaiPadFlight(l,st,oid,from,to,plan,now,false))return true;
        }
        RememberSlaiFailure(l,to,true,now);MarkSlaiPadAvoid(l,l.padOid,from,now);
        l.padStatus="No valid launch at trigger";ResetSlaiPad(l);return false;
    }
    l.padArrivedAt=-1.f;
    const glm::vec3 q=l.padRoute.empty()?from:l.padRoute.front();
    if(l.padProgress.stalled(l.pos,q,now)){
        RememberSlaiFailure(l,q,false,now);MarkSlaiPadAvoid(l,l.padOid,from,now);ResetSlaiPad(l);return false;
    }
    if(now>=l.padCheck){
        l.padCheck=now+0.22f;
        if(!SlaiWalkConnection(l,l.pos,q)){RememberSlaiFailure(l,q,false,now);MarkSlaiPadAvoid(l,l.padOid,from,now);ResetSlaiPad(l);return false;}
    }
    const float speed=away?SlaiRunSpeed():c_sSlaiWalk;
    SlaiDrive(l,q,std::min(speed,std::max(70.f,Distance(l.pos,q)*4.f)),dt);
    PlaySlaiTravel(l,away,now,dt);l.state="map-pad-approach";return true;
}
// Resolve the same sequence of positional records as JOBLINK. Only use
// records with real floor support; no pretending the JT has a guard job table.
float SlaiRoamNovelty(const LIVE& l,const glm::vec3& q);
bool SlaiAuthoredFloor(const glm::vec3& raw,glm::vec3& q)
{
    if(SlaiMeshFloor(raw,q))return true;
    q=raw;
    return std::isfinite(q.x)&&std::isfinite(q.y)&&std::isfinite(q.z)&&
        FDropOnGround(&q,150.f,-250.f,false)&&!SlaiWetPoint(q);
}
bool SlaiLinkPoints(const NAVLINK* link,std::deque<glm::vec3>& points)
{
    points.clear();
    if(!link||link->agoal.size()<2||link->agoal.size()>6)return false;
    for(size_t i=0;i<link->agoal.size();++i){
        const auto& goal=link->agoal[i];
        // Dedicated attachment controllers for pipes, chairs and bars are not yet available.
        if(goal.plo&&(FIsLoDerivedFrom(goal.plo,0xB)||FIsLoDerivedFrom(goal.plo,0xD)||
                     FIsLoDerivedFrom(goal.plo,0x13)||FIsLoDerivedFrom(goal.plo,0x27)))return false;
        const glm::vec3 raw=i==0?link->posBegin:PosGoal(goal,points.back());
        glm::vec3 q(0);
        if(!SlaiAuthoredFloor(raw,q))return false;
        if(points.empty()||Distance(q,points.back())>12.f)points.push_back(q);
    }
    return points.size()>=2&&PregionAt(points.front(),false)==link->pregionBegin&&
        PregionAt(points.back(),false)==link->pregionEnd;
}
bool SlaiMeshLink(LIVE& l,NAVREGION* reg,const glm::vec3& intent,bool away,
                  std::deque<glm::vec3>& route,glm::vec3& landing,bool& jump,bool preferUp=false,bool preferDown=false,bool roam=false,bool directed=false)
{
    jump=false;l.meshChain.clear();l.meshChainActive=false;if(!reg)return false;
    float best=-1e20f;bool found=false;
    int tested=0;
    auto links=AplinkWorld();
    links.erase(std::remove_if(links.begin(),links.end(),[&](const NAVLINK* link){
        return !link||!link->fResolved||link->pregionBegin!=reg;
    }),links.end());
    std::stable_sort(links.begin(),links.end(),[&](const NAVLINK* a,const NAVLINK* b){
        return Distance(l.pos,a->posBegin)<Distance(l.pos,b->posBegin);
    });
    for(NAVLINK* link:links){
        if(link->kind!=0&&link->kind!=1)continue;
        const bool isJump=link->kind==1;
        if(isJump&&(g_clock.t<l.nextJump||std::getenv("SLY2N_SLAIK2OFF")))continue;
        if((preferUp||preferDown)&&!isJump)continue;
        if(roam&&isJump)continue;
        if(Distance(l.pos,link->posBegin)>(preferUp||preferDown?2000.f:1100.f))continue;
        std::deque<glm::vec3> points;
        if(!SlaiLinkPoints(link,points)){if(std::getenv("SLY2N_SLAIVERTICALDEBUG"))std::printf("Slai: link %d rejected records\n",link->plo->oid);continue;}
        const auto from=points.front(),to=points.back();
        if(SlaiFailedGoalNear(l,to,isJump,g_clock.t))continue;
        const float gain=(away?-1.f:1.f)*(Distance(l.pos,intent)-Distance(to,intent));
        const float heightGain=std::abs(l.pos.z-intent.z)-std::abs(to.z-intent.z);
        const bool usefulHeight=directed&&!away&&heightGain>80.f&&gain>=-250.f;
        if(directed&&gain<40.f&&!usefulHeight)continue;
        if(roam){if(PregionAt(to,false)==reg||SlaiRoamNovelty(l,to)>220.f)continue;}
        else if(preferUp){if(to.z-from.z<55.f||(away&&gain<40.f))continue;}
        else if(preferDown){if(from.z-to.z<55.f||(away&&gain<40.f))continue;}
        else if(gain<40.f&&!usefulHeight)continue;
        if(++tested>(preferUp||preferDown?12:8))break;
        // Check every segment, not just the first/last positions of the link.
        bool pass=true;
        for(size_t i=1;i<points.size();++i){
            if(SlaiWalkConnection(l,points[i-1],points[i]))continue;
            SlaiVerticalPlan plan;
            if(!isJump||SlaiFailedGoalNear(l,points[i],true,g_clock.t)||
                !PlanSlaiAuthoredJump(l,points[i-1],points[i],plan)){pass=false;break;}
        }
        if(!pass){if(std::getenv("SLY2N_SLAIVERTICALDEBUG"))std::printf("Slai: link %d rejected physical arc\n",link->plo->oid);continue;}
        std::deque<glm::vec3> candidate;
        if(Distance(l.pos,from)>18.f){
            if(SlaiWalkConnection(l,l.pos,from))candidate.push_back(from);
            else if(!SlaiMeshPath(l,reg,from,candidate))continue;
        }
        if(!candidate.empty()&&Distance(candidate.back(),from)>12.f){
            if(!SlaiWalkConnection(l,candidate.back(),from))continue;
            candidate.push_back(from);
        }
        points.pop_front();
        if(!isJump)candidate.insert(candidate.end(),points.begin(),points.end());
        const float utility=roam?150.f-SlaiRoamNovelty(l,to):preferUp?0.45f*std::min(to.z-from.z,180.f)-0.25f*std::max(0.f,to.z-from.z-180.f):preferDown?0.30f*(from.z-to.z)+0.25f*std::clamp(gain,-200.f,200.f):gain;
        const float score=(directed?gain+0.35f*std::max(0.f,heightGain):utility)-0.35f*Distance(l.pos,from)-(isJump?55.f:0.f)
            -(preferUp||preferDown?0.65f*SlaiRoamNovelty(l,to):0.f);
        if(score>best){best=score;route=std::move(candidate);landing=to;found=true;jump=isJump;
            l.meshChain=isJump?std::move(points):std::deque<glm::vec3>{};}
    }
    return found;
}
// Continue a link after the actual arrival at each record. No saved LO/NAVLINK pointers.
bool StepSlaiLinkTail(LIVE& l,int mode,bool stuck,float speed,float now,float dt)
{
    if(!l.meshChainActive)return false;
    auto cancel=[&]{ResetSlaiMesh(l);l.meshRetry=now+0.5f;return false;};
    if(mode!=l.meshChainMode||l.meshChainGeneration!=NGenNav()||
       l.meshChainSerial!=NNavLinkSerial()||now>=l.meshChainUntil||now<l.hurtUntil||stuck)return cancel();
    STEP* st=PstepFromLo(l.plo);if(!st||!st->pxpFloor)return cancel();
    while(!l.meshChain.empty()&&Distance(l.pos,l.meshChain.front())<22.f)l.meshChain.pop_front();
    if(l.meshChain.empty())return cancel();
    const auto to=l.meshChain.front();
    if(SlaiWalkConnection(l,l.pos,to)){
        if(l.meshProgress.stalled(l.pos,to,now)){RememberSlaiFailure(l,to,false,now);return cancel();}
        SlaiDrive(l,to,speed,dt);PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);l.state="mesh-link-walk";return true;
    }
    if(now<l.nextJump){
        if(l.nextJump-now>2.f)return cancel();
        SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);l.state="mesh-link-wait";return true;
    }
    SlaiVerticalPlan plan;
    if(!PlanSlaiAuthoredJump(l,l.pos,to,plan)||!LaunchSlaiVerticalPlan(l,st,to,plan,now)){
        RememberSlaiFailure(l,to,true,now);return cancel();
    }
    l.meshChain.pop_front();
    std::printf("Slai: authored link leap dz %.0f flight %.2f remaining %zu\n",to.z-l.pos.z,plan.flight,l.meshChain.size());
    return true;
}
bool PlanSlaiRoamVertical(LIVE& l,NAVREGION* reg,const glm::vec3& intent,float now)
{
    if(!reg||!l.jumpClip||now<l.nextJump||now<l.nextRoofExplore||std::getenv("SLY2N_SLAIK2OFF"))return false;
    if(l.roofVisitUntil>now)return false;
    l.nextRoofExplore=now+RandomRange(3.f,5.f);
    const bool downFirst=l.roofVisitUntil>0.f;
    // Don't automatically climb further if a deliberate roof visit is over.
    const bool found=SlaiMeshLink(l,reg,intent,false,l.meshRoute,l.meshLanding,l.meshJump,!downFirst,downFirst);
    if(found)std::printf("Slai: voluntary authored vertical link, dz %.0f\n",l.meshLanding.z-l.pos.z);
    return found;
}
void SampleSlaiRoam(LIVE& l,float now)
{
    if(now<l.roamSampleAt)return;
    l.roamSampleAt=now+0.8f;
    if(l.roamHistory.empty()||Distance(l.pos,l.roamHistory.back())>200.f){
        l.roamHistory.push_back(l.pos);
        if(l.roamHistory.size()>18)l.roamHistory.pop_front();
    }
}
float SlaiRoamNovelty(const LIVE& l,const glm::vec3& q)
{
    float penalty=0.f;
    for(const auto& old:l.roamHistory)if(std::abs(old.z-q.z)<90.f)
        penalty=std::max(penalty,std::max(0.f,300.f-Distance(old,q)));
    return penalty;
}
// Sample potential destinations away from recent positions, not just patrol curves.
// A small shortlist limits native A* calls to three per planning attempt.
float SlaiExploreSpeed(LIVE& l,float now){
    if(now>=l.paceUntil){l.paceRun=RandomRange(0,1)<0.28f;l.paceUntil=now+(l.paceRun?RandomRange(2.f,4.f):RandomRange(5.f,12.f));}
    return l.paceRun&&l.run?SlaiRunSpeed():c_sSlaiWalk;
}
float SlaiMemoryGoalBias(const LIVE& l,const glm::vec3& q){
    return s_slaiMemory.rewardBias(MemPoint(q),slainet::walletHasSpace(l.coins),l.hp<SlaiMaxHP())-s_slaiMemory.visitPenalty(MemPoint(q))-1.5f*SlaiErrorRisk(SlaiError::Walk,l.pos,q);
}
bool PlanSlaiRoamMesh(LIVE& l,NAVREGION* reg,std::deque<glm::vec3>& route)
{
    if(!reg)return false;
    struct Goal{glm::vec3 p;float score;};std::vector<Goal> goals;
    const float jitter=RandomRange(-0.65f,0.65f);
    for(float angle:{0.f,0.75f,-0.75f,1.55f,-1.55f,2.4f,-2.4f,3.14159f}){
        const float a=l.heading+angle+jitter;
        const glm::vec3 dir(std::cos(a),std::sin(a),0);
        for(float length:{850.f,430.f}){
            glm::vec3 q(0),floor(0);
            if(!FKeepOnNav(reg,l.pos+dir*length,&q)||!SlaiMeshFloor(q,floor)||
               PregionAt(floor,false)!=reg||Distance(l.pos,floor)<150.f||SlaiFailedGoalNear(l,floor,false,g_clock.t))continue;
            if(std::any_of(goals.begin(),goals.end(),[&](const Goal& g){return Distance(g.p,floor)<100.f;}))continue;
            const float score=Distance(l.pos,floor)*0.45f+70.f*std::cos(angle)-1.4f*SlaiRoamNovelty(l,floor)+SlaiMemoryGoalBias(l,floor)+RandomRange(0,35);
            goals.push_back({floor,score});
        }
    }
    // A remembered reward site is a candidate, never a guaranteed pickup.
    // Only the current region's checked floor may be used for a normal walk.
    std::vector<Goal> remembered;
    if(slainet::walletHasSpace(l.coins)||l.hp<SlaiMaxHP())for(const auto& c:s_slaiMemory.cells){
        if(!c.coins&&!c.heals&&!c.guards)continue;
        const glm::vec3 q(c.p.x,c.p.y,c.p.z);const float dist=Distance(l.pos,q);
        if(dist<260.f||dist>1600.f||SlaiRoamNovelty(l,q)>100.f||SlaiFailedGoalNear(l,q,false,g_clock.t))continue;
        const float bias=SlaiMemoryGoalBias(l,q);if(bias<=10.f)continue;
        remembered.push_back({q,180.f+bias-0.09f*dist});
    }
    std::sort(remembered.begin(),remembered.end(),[](const Goal& a,const Goal& b){return a.score>b.score;});
    int memoryProbes=0;
    for(const auto& m:remembered){
        if(++memoryProbes>8)break;
        glm::vec3 floor(0);if(!SlaiMeshFloor(m.p,floor)||Distance(m.p,floor)>85.f||PregionAt(floor,false)!=reg)continue;
        if(std::any_of(goals.begin(),goals.end(),[&](const Goal& g){return Distance(g.p,floor)<100.f;}))continue;
        goals.push_back({floor,m.score});
    }
    std::sort(goals.begin(),goals.end(),[](const Goal& a,const Goal& b){return a.score>b.score;});
    int tested=0;
    for(const auto& g:goals){if(++tested>3)break;if(SlaiMeshPath(l,reg,g.p,route))return true;}
    route.clear();return false;
}
// Free exploration outside native regions (cars, gaps in streamed mesh etc.).
// Only commit to checked ground; use short emergency options if necessary.
bool StepSlaiRoamLocal(LIVE& l,bool stuck,float now,float dt)
{
    STEP* st=PstepFromLo(l.plo);if(!st||!st->pxpFloor)return false;
    if(stuck&&l.roamUntil>0.f){RememberSlaiFailure(l,l.roamGoal,false,now);l.roamUntil=0;l.roamProbeAt=now;}
    const float remaining=Distance(l.pos,l.roamGoal);
    bool active=now<l.roamUntil&&remaining>35.f;
    if(active&&now>=l.roamCheckAt){
        l.roamCheckAt=now+0.20f;l.roamClear=SlaiFleeLookahead(l.pos,l.roamGoal);
        if(!l.roamClear){RememberSlaiFailure(l,l.roamGoal,false,now);l.roamUntil=0;l.roamProbeAt=now;active=false;}
    }
    if((!active||remaining<140.f)&&now>=l.roamProbeAt){
        l.roamProbeAt=now+0.30f;
        bool found=false;float best=-1e20f;glm::vec3 next(0);
        for(float angle:{0.f,0.8f,-0.8f,1.6f,-1.6f,2.5f,-2.5f,3.14159f}){
            const float a=l.heading+angle;
            const glm::vec3 v(std::cos(a),std::sin(a),0);
            glm::vec3 q(0);const bool full=SlaiTraceEscapeLeg(l.pos,l.pos+v*420.f,q);
            float span=Distance(l.pos,q);
            if(!full&&span>=150.f){
                glm::vec3 trim(0);
                if(!SlaiTraceEscapeLeg(l.pos,l.pos+(q-l.pos)*((span-45.f)/span),trim))continue;
                q=trim;span=Distance(l.pos,q);
            }
            if(span<100.f||SlaiFailedGoalNear(l,q,false,now))continue;
            if(active&&(span<remaining+40.f||glm::dot(glm::vec2(v),glm::normalize(glm::vec2(l.roamGoal-l.pos)))<0.7f))continue;
            const float score=0.6f*span+45.f*std::cos(angle)-SlaiRoamNovelty(l,q)+SlaiMemoryGoalBias(l,q)+RandomRange(0,20);
            if(score>best){best=score;next=q;found=true;}
            if(angle==0.f&&full&&SlaiRoamNovelty(l,q)<50.f)break;
        }
        if(!found&&!active){glm::vec3 q(0);if(LocalGoal(l,l.pos,false,true,q)&&SlaiWalkConnection(l,l.pos,q)){next=q;found=true;}}
        if(found){
            l.roamGoal=next;l.roamUntil=now+3.f;l.roamClear=true;l.roamCheckAt=now+0.15f;active=true;
            if(stuck){l.lastProgress=now;l.walkWindowAt=now;l.walkUseful=0;l.walkTravel=0;}
        }
        else if(!active)return false;
    }
    if(!active||!l.roamClear)return false;
    const float speed=Distance(l.pos,l.roamGoal)>180.f?SlaiExploreSpeed(l,now):c_sSlaiWalk;SlaiDrive(l,l.roamGoal,speed,dt);PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);l.state="roam-free";return true;
}
bool StepSlaiMesh(LIVE& l,const glm::vec3& intent,bool interested,bool away,bool stuck,bool request,float speed,float now,float dt)
{
    const int mode=away?2:interested?1:0;
    if(l.meshMode!=mode||l.meshGeneration!=NGenNav()||l.meshSerial!=NNavLinkSerial()||now>=l.meshUntil||
       (interested&&!away&&Distance(intent,l.meshThreat)>500.f))ResetSlaiMesh(l);
    auto reject=[&]{ResetSlaiMesh(l);l.meshRetry=now+2.f;return false;};
    if(l.meshMode>=0){
        if(stuck){if(!l.meshRoute.empty())RememberSlaiFailure(l,l.meshRoute.front(),false,now);return reject();}
        // A long ground route must not starve rooftop exploration. Replace it
        // only if a fully validated vertical link has actually been found.
        if(mode==0&&!l.meshJump&&PlanSlaiRoamVertical(l,PregionAt(l.pos,false),intent,now)){
            l.meshUntil=now+22.f;l.meshCheck=0;l.lastProgress=now;l.hasCommandedGoal=false;
        }
        while(!l.meshRoute.empty()&&Distance(l.pos,l.meshRoute.front())<(l.meshJump&&l.meshRoute.size()==1?18.f:30.f)){l.meshRoute.pop_front();l.meshCheck=0;}
        if(!l.meshRoute.empty()){
            const auto q=l.meshRoute.front();
            if(l.meshProgress.stalled(l.pos,q,now)){RememberSlaiFailure(l,q,false,now);return reject();}
            if(now>=l.meshCheck){
                l.meshCheck=now+0.18f;
                NAVREGION* current=PregionAt(l.pos,false);
                const bool clear=current&&PregionAt(q,false)==current?SlaiMeshLeg(l,current,l.pos,q):SlaiWalkConnection(l,l.pos,q);
                if(!clear){RememberSlaiFailure(l,q,false,now);return reject();}
            }
            SlaiDrive(l,q,speed,dt);PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);l.state="mesh-walk";return true;
        }
        if(l.meshJump){
            l.meshChainActive=true;l.meshChainMode=mode;
            l.meshChainGeneration=NGenNav();l.meshChainSerial=NNavLinkSerial();l.meshChainUntil=now+45.f;
            ResetSlaiMesh(l,true);
            return StepSlaiLinkTail(l,mode,false,speed,now,dt);
        }
        // Completed a normal route: choose the next one immediately instead of
        // inserting a two-second idle at every endpoint.
        ResetSlaiMesh(l);l.meshRetry=now;
        if(!interested&&!away)request=true;
        else return false;
    }
    if(!request||now<l.meshRetry)return false;
    l.meshRetry=now+2.f;
    STEP* st=PstepFromLo(l.plo);if(!st||!st->pxpFloor)return false;
    NAVREGION* reg=PregionAt(l.pos,false);if(!reg)return false;
    // First try a path in the same region. For escape, favour endpoints away from the player,
    // but allow the intermediate route to go around an obstruction in either direction.
    glm::vec2 dir(intent-l.pos);if(away)dir=-dir;
    if(glm::length(dir)<1.f)dir=glm::vec2(std::cos(l.heading),std::sin(l.heading));else dir=glm::normalize(dir);
    const glm::vec2 side(-dir.y,dir.x);
    bool found=false;
    if(!interested&&!away){
        // Occasionally choose a connection to another region instead of endlessly
        // sampling destinations inside the same polygonal area.
        found=PlanSlaiRoamVertical(l,reg,intent,now);
        if(!found&&RandomRange(0,1)<0.30f)
            found=SlaiMeshLink(l,reg,intent,false,l.meshRoute,l.meshLanding,l.meshJump,false,false,true);
        if(!found)found=PlanSlaiRoamMesh(l,reg,l.meshRoute);
    }
    // If the actual goal is in this region, follow the full native path
    // instead of repeatedly selecting 360-unit proxy destinations.
    if(!found&&interested&&!away&&Distance(l.pos,intent)<2200.f){
        glm::vec3 q=intent;
        if(FDropOnGround(&q,65.f,-130.f,false)&&std::abs(q.z-intent.z)<=130.f&&
           PregionAt(q,false)==reg&&Distance(l.pos,q)>35.f)
            found=SlaiMeshPath(l,reg,q,l.meshRoute);
        if(!found)l.meshRoute.clear();
    }
    // A target on another authored floor deserves a real link before random local steps.
    if(!found&&interested&&!away&&std::abs(intent.z-l.pos.z)>100.f&&PregionAt(intent,false)!=reg){
        found=SlaiMeshLink(l,reg,intent,false,l.meshRoute,l.meshLanding,l.meshJump,false,false,false,true);
    }
    for(float angle:{0.f,0.8f,-0.8f,1.55f,-1.55f}){
        if(found||(!interested&&!away))break;
        const glm::vec2 f=dir*std::cos(angle)+side*std::sin(angle);
        glm::vec3 raw=l.pos+glm::vec3(f*(away?650.f:360.f),0),q(0),floor(0);
        if(!away&&Distance(l.pos,intent)<360.f&&angle==0.f)raw=intent;
        if(!FKeepOnNav(reg,raw,&q)||!SlaiMeshFloor(q,floor)||Distance(l.pos,floor)<80.f||
           PregionAt(floor,false)!=reg)continue;
        if(away&&Distance(floor,intent)<Distance(l.pos,intent)-(stuck?100.f:25.f))continue;
        if(SlaiMeshPath(l,reg,floor,l.meshRoute)){found=true;break;}
    }
    if(!found){
        if(!SlaiMeshLink(l,reg,intent,away,l.meshRoute,l.meshLanding,l.meshJump)){l.meshRoute.clear();return false;}
        found=true;
    }
    l.meshMode=mode;l.meshGeneration=NGenNav();l.meshSerial=NNavLinkSerial();l.meshThreat=intent;l.meshUntil=now+(l.meshJump?22.f:12.f);l.meshCheck=0;
    l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
    l.freeUntil=0;l.roamUntil=0;ResetSlaiPatrolPlan(l);ResetSlaiNav(l);l.verticalApproach=false;
    if(FPrint())std::printf("Slai: native mesh %s, %zu waypoints\n",l.meshJump?"jump link":"walk",l.meshRoute.size());
    return StepSlaiMesh(l,intent,interested,away,false,false,speed,now,dt);
}

// v0.5.7: reuse the physical-surface search and ballistic margin strategy
// of playable Carmelita. No camera visibility requirement for an autonomous JT.
// This is a separate planner from ordinary obstacle hops and water crossings.
bool PlanSlaiContextSurface(LIVE& l,const glm::vec3& from,const glm::vec3& to,SlaiVerticalPlan& plan)
{
    plan=SlaiVerticalPlan{};
    if(!SlaiAuthoredFooting(from)||!SlaiAuthoredFooting(to))return false;
    const SOST* ps=Psost(static_cast<ALO*>(l.plo));
    if(!ps||!std::isfinite(ps->dvGravity.z)||ps->dvGravity.z>=-1.f)return false;
    const float g=-ps->dvGravity.z;
    const glm::vec3 d=to-from;
    const float span=glm::length(glm::vec2(d));
    if(!slai_perception::naturalSurface(d.z,span)||std::abs(d.z)<55.f)return false;
    // Descend with a small hop where possible; climb with progressively more clearance.
    const float marginsUp[]={65.f,105.f,145.f,180.f};
    const float marginsDown[]={35.f,65.f,105.f,145.f};
    const float* margins=d.z<0.f?marginsDown:marginsUp;
    for(int i=0;i<4;++i){
        const float vz=std::sqrt(2.f*g*(std::max(0.f,d.z)+margins[i]));
        const float t=std::max((vz+std::sqrt(std::max(0.f,vz*vz-2.f*g*d.z)))/g,span/c_sSlaiRunCycle);
        const float maxFlight=d.z>300.f?slai_perception::maxFlight:2.2f;
        const float maxApex=d.z>300.f?std::min(slai_perception::maxApex,d.z+180.f):480.f;
        if(!std::isfinite(t)||t<0.25f||t>maxFlight)continue;
        const glm::vec3 v(d.x/t,d.y/t,d.z/t+0.5f*g*t);
        if(!slai_perception::boundedArc(v.z,g,t,maxApex,maxFlight)||!SlaiRoofArc(from,v,g,t,true,t>2.5f))continue;
        plan={v,{},t,0,false,false,true};return true;
    }
    return false;
}
// Target-directed travel, shared by cross-floor rewards and combat. Native
// links and pads take precedence over a physical improvised jump.
bool StepSlaiElevationToward(LIVE& l,const glm::vec3& target,float speed,float now,float dt)
{
    STEP* st=PstepFromLo(l.plo);if(!st||!st->pxpFloor||l.jumping||!l.jumpClip)return false;
    if(l.meshChainActive&&StepSlaiLinkTail(l,1,false,speed,now,dt))return true;
    if(l.padOid>=0&&TrySlaiPad(g_psw,l,&target,false,dt))return true;
    if(l.meshMode==1&&StepSlaiMesh(l,target,true,false,false,false,speed,now,dt))return true;
    if(l.verticalApproach&&StepSlaiVertical(l,target,false,now,dt))return true;
    const bool up=target.z-l.pos.z>75.f,down=l.pos.z-target.z>75.f;
    if(now>=l.meshRetry&&now>=l.nextJump){
        l.meshRetry=now+1.25f;
        NAVREGION* reg=PregionAt(l.pos,false);
        // Try vertical links that actually improve distance to this target.
        // If none exist, allow a walk link that takes us nearer.
        bool route=false;
        if(reg&&PregionAt(target,false)==reg&&Distance(l.pos,target)>35.f){
            route=SlaiMeshPath(l,reg,target,l.meshRoute);
            if(route){l.meshJump=false;l.meshChain.clear();l.meshChainActive=false;}
        }
        if(!route&&(up||down))route=SlaiMeshLink(l,reg,target,false,l.meshRoute,l.meshLanding,l.meshJump,up,down,false,true);
        if(!route)route=SlaiMeshLink(l,reg,target,false,l.meshRoute,l.meshLanding,l.meshJump,false,false,false,true);
        if(route){
            l.meshMode=1;l.meshGeneration=NGenNav();l.meshSerial=NNavLinkSerial();
            l.meshThreat=target;l.meshUntil=now+20.f;l.meshCheck=0;
            l.verticalApproach=false;
            if(StepSlaiMesh(l,target,true,false,false,false,speed,now,dt))return true;
        }
    }
    if(up&&TrySlaiPad(g_psw,l,&target,false,dt))return true;
    if(now>=l.nextJump||l.verticalApproach)if(StepSlaiVertical(l,target,false,now,dt))return true;
    // Ground travel toward the target may reach a better takeoff point.
    glm::vec3 q=l.pos;
    const glm::vec2 delta(target-l.pos);const float before=glm::length(delta);
    if(before>95.f&&LocalGoal(l,target,false,false,q)&&SlaiWalkConnection(l,l.pos,q)&&
       glm::length(glm::vec2(target-q))+40.f<before){
        SlaiDrive(l,q,speed,dt);PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);l.state="target-approach";return true;
    }
    return false;
}
void CancelSlaiVerticalReward(LIVE& l,float now,bool failed=false){
    if(!l.verticalReward)return;
    if(failed){
        l.pickupSkipPos=l.verticalRewardFloor;l.pickupSkipUntil=now+12.f;
        LearnSlaiError(l,SlaiError::Pickup,l.pos,l.verticalRewardFloor);
    }
    l.verticalReward=false;l.verticalRewardUntil=0.f;l.verticalRewardBlockedSince=0.f;l.verticalRewardProbe=now+0.7f;
    ResetSlaiMesh(l);ResetSlaiPad(l);l.verticalApproach=false;l.freeUntil=0;
}
bool StepSlaiElevatedReward(LIVE& l,float now,float dt,bool healOnly,bool coinsOnly)
{
    if(l.fleeing||l.jumping||l.hp<=0||now<l.hurtUntil||l.swingClip||l.theftPhase)return false;
    if(l.verticalReward){
        const bool needed=l.verticalRewardHeal?!coinsOnly&&l.hp<SlaiMaxHP():!healOnly&&slainet::walletHasSpace(l.coins);
        if(!needed||now-l.verticalRewardSeen>2.2f){CancelSlaiVerticalReward(l,now);return false;}
        if(now>=l.verticalRewardUntil||now>=l.verticalRewardProgress){CancelSlaiVerticalReward(l,now,true);return false;}
        const float d=Distance(l.pos,l.verticalRewardFloor);
        if(d+45.f<l.verticalRewardBest){l.verticalRewardBest=d;l.verticalRewardProgress=now+7.f;}
        // Ground movement has become practical: normal collector owns the last metres.
        if(std::abs(l.verticalRewardFloor.z-l.pos.z)<=65.f&&SlaiWalkConnection(l,l.pos,l.verticalRewardFloor)){
            CancelSlaiVerticalReward(l,now);l.nextPickupSearch=now;return StepSlaiPickup(l,now,dt,healOnly,coinsOnly);
        }
    }else{
        if(now<l.verticalRewardProbe)return false;
        l.verticalRewardProbe=now+0.55f;
        const SlaiMood mood=slainet_ui::effectivePersonality(s_slaiMood,l.order==slainet_ui::Order::Auto);
        LO* player=g_psw?PloPoCurrent(g_psw):nullptr;
        const bool valid=player&&player!=l.plo&&player->fInWorld&&!player->fRemoved&&FCidDerivedFrom(player->Cid(),0x34);
        const glm::vec3 playerPos=valid?PosAloCenter(static_cast<ALO*>(player)):glm::vec3(0);
        float best=1e20f;int checked=0;glm::vec3 floor(0),raw(0);bool heal=false,found=false;
        for(const auto& c:l.seenRewards){
            if(c.heal?(coinsOnly||l.hp>=SlaiMaxHP()):(healOnly||!slainet::walletHasSpace(l.coins)))continue;
            if(mood==SlaiMood::Lovely&&valid&&Distance(c.pos,playerPos)>900.f)continue;
            if(!slai_perception::reachableRewardHeight(c.pos.z-l.pos.z,Distance(c.pos,l.pos)))continue;
            if(++checked>24)break;
            glm::vec3 q=c.pos;
            if(!FDropOnGround(&q,40.f,-150.f,false)||SlaiWetPoint(q)||std::abs(q.z-l.pos.z)<=65.f)continue;
            if(now<l.pickupSkipUntil&&Distance(q,l.pickupSkipPos)<140.f)continue;
            if(AvoidSlaiError(SlaiError::Pickup,l.pos,q))continue;
            const float score=slai_perception::rewardCost(Distance(l.pos,q),q.z-l.pos.z,c.heal,l.hp,SlaiMaxHP());
            if(score<best){best=score;floor=q;raw=c.pos;heal=c.heal;found=true;}
        }
        if(!found)return false;
        // A route has a purpose: preserve this reward through visible/occluded
        // transitions, not a series of independent exploration decisions.
        l.verticalReward=true;l.verticalRewardHeal=heal;l.verticalRewardPos=raw;l.verticalRewardFloor=floor;
        l.verticalRewardBlockedSince=0.f;l.verticalRewardSeen=now;l.verticalRewardUntil=now+20.f;l.verticalRewardProgress=now+7.f;l.verticalRewardBest=Distance(l.pos,floor);
        l.pickupMotion=true;l.pickupGoal=floor;l.pickupUntil=0;l.pickupStarted=0;
        CancelSlaiBinoculars(l);ResetSlaiMesh(l);ResetSlaiPad(l);ResetSlaiNav(l);ResetSlaiPatrolPlan(l);l.verticalApproach=false;
        l.meshRetry=now;l.nextVertical=now;l.nextPad=now;l.restUntil=0;l.freeUntil=0;
        l.perceptionLast=heal?"Health on another floor":"Coins on another floor";
        std::printf("Slai: vertical reward at %.0f %.0f %.0f (dz %.0f)\n",floor.x,floor.y,floor.z,floor.z-l.pos.z);
    }
    const float speed=l.run?SlaiRunSpeed():c_sSlaiWalk;
    if(StepSlaiElevationToward(l,l.verticalRewardFloor,speed,now,dt)){
        l.verticalRewardBlockedSince=0.f;
        l.worldDecision=l.verticalRewardHeal?"Reach health on other floor":"Reach coins on other floor";l.state="reward-vertical";return true;
    }
    // A short navigation cooldown is not a lost goal. Remain alert, keep the
    // intention and let the next update retry; bounded by the progress lease.
    if(now>=l.nextJump){
        if(l.verticalRewardBlockedSince<=0.f)l.verticalRewardBlockedSince=now;
        if(now-l.verticalRewardBlockedSince>=2.6f){CancelSlaiVerticalReward(l,now,true);return false;}
    }else l.verticalRewardBlockedSince=0.f;
    l.worldDecision="Finding route to reward";
    l.state="reward-route-search";FaceSlai(l,l.verticalRewardFloor,dt);SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);return true;
}
bool StepSlaiRewardActions(LIVE& l,float now,float dt,bool healOnly,bool coinsOnly=false)
{
    if(l.verticalReward&&StepSlaiElevatedReward(l,now,dt,healOnly,coinsOnly))return true;
    // Compare opportunities by distance/height/need. An urgent nearby cure on
    // a lower or higher surface can win over an ordinary ground coin.
    float flat=1e20f,elevated=1e20f;
    for(const auto& c:l.seenRewards){
        if(c.heal?(coinsOnly||l.hp>=SlaiMaxHP()):(healOnly||!slainet::walletHasSpace(l.coins)))continue;
        const float dz=c.pos.z-l.pos.z-65.f,d=Distance(l.pos,c.pos);
        const float cost=slai_perception::rewardCost(d,dz,c.heal,l.hp,SlaiMaxHP());
        if(std::abs(dz)<=130.f)flat=std::min(flat,cost);
        else if(slai_perception::reachableRewardHeight(dz,d))elevated=std::min(elevated,cost);
    }
    if(elevated+140.f<flat&&StepSlaiElevatedReward(l,now,dt,healOnly,coinsOnly))return true;
    if(StepSlaiPickup(l,now,dt,healOnly,coinsOnly)){
        l.worldDecision=l.pickupHeal?"Collect health":"Collect coins";return true;
    }
    return StepSlaiElevatedReward(l,now,dt,healOnly,coinsOnly);
}
bool TrySlaiContextExplore(LIVE& l,const glm::vec3& intent,float speed,float now,float dt,int forced=0)
{
    STEP* st=PstepFromLo(l.plo);
    if(!st||!st->pxpFloor||!l.jumpClip||l.jumping||l.meshChainActive||l.meshJump||l.verticalApproach||
       now<l.nextRoofExplore||now<l.nextJump||now<l.hurtUntil||(!forced&&now<l.roofVisitUntil)||SlaiWetPoint(l.pos)||
       std::getenv("SLY2N_SLAIK2OFF"))return false;
    const bool down=forced?forced<0:l.roofVisitUntil>0.f;
    const bool debug=std::getenv("SLY2N_SLAIVERTICALDEBUG")!=nullptr;
    // Native link first, even while a long ground route or local roam is active.
    if(forced?SlaiMeshLink(l,PregionAt(l.pos,false),intent,false,l.meshRoute,l.meshLanding,l.meshJump,!down,down):PlanSlaiRoamVertical(l,PregionAt(l.pos,false),intent,now)){
        l.meshMode=0;l.meshGeneration=NGenNav();l.meshSerial=NNavLinkSerial();
        l.meshThreat=intent;l.meshUntil=now+22.f;l.meshCheck=0;
        l.freeUntil=0;l.roamUntil=0;ResetSlaiPatrolPlan(l);ResetSlaiNav(l);
        l.lastProgress=now;l.hasCommandedGoal=false;
        if(StepSlaiMesh(l,intent,false,false,false,false,speed,now,dt))return true;
    }
    if(!down&&TrySlaiPad(g_psw,l,nullptr,false,dt))return true;
    // No suitable authored connection. Sample real collision floors in all
    // directions and height bands, even if PregionAt returned null.
    l.nextRoofExplore=now+RandomRange(3.f,5.f);
    const glm::vec3 from=l.pos;
    struct Candidate{glm::vec3 p;float score;};std::vector<Candidate> goals;
    // Proven jumps are candidates from a similar launch point, not teleports.
    for(const auto& e:s_slaiMemory.edges){
        if(e.ok==0||e.ok<=e.fail||slainet_memory::distance(MemPoint(from),e.from)>120.f)continue;
        glm::vec3 q(e.to.x,e.to.y,e.to.z);const float dz=q.z-from.z;
        if((down?dz>-55.f:dz<100.f)||SlaiFailedGoalNear(l,q,true,now))continue;
        if(!slai_perception::naturalSurface(dz,glm::length(glm::vec2(q-from))))continue;
        goals.push_back({q,220.f+s_slaiMemory.jumpBias(MemPoint(from),MemPoint(q))-0.12f*Distance(from,q)});
    }
    const float rotate=RandomRange(-0.45f,0.45f);
    const float upBands[]={110.f,280.f,460.f,640.f,820.f,985.f};
    const float downBands[]={-65.f,-140.f,-215.f,-290.f,-365.f,-430.f};
    const float* bands=down?downBands:upBands;
    for(int i=0;i<6;++i){
        const float a=l.heading+rotate+float(i)*1.04719755f;
        const glm::vec2 dir(std::cos(a),std::sin(a));
        for(float r:{120.f,220.f,340.f,460.f})for(int j=0;j<6;++j){
            // Same band sampling as Carmelita, with contiguous down probes.
            glm::vec3 q=from+glm::vec3(dir*r,bands[j]);
            if(!FDropOnGround(&q,45.f,down?-120.f:-180.f,false)||SlaiWetPoint(q)||SlaiFailedGoalNear(l,q,true,now))continue;
            const float dz=q.z-from.z;
            if((down?dz>-55.f:dz<65.f)||!slai_perception::naturalSurface(dz,r))continue;
            if(std::any_of(goals.begin(),goals.end(),[&](const Candidate& c){return Distance(c.p,q)<75.f;}))continue;
            const float score=(down?-0.12f*std::abs(dz):(0.20f*std::min(dz,400.f)-0.07f*std::max(0.f,dz-400.f)))-0.12f*r
                -0.5f*SlaiRoamNovelty(l,q)+(PregionAt(q,false)?55.f:0.f)+s_slaiMemory.jumpBias(MemPoint(from),MemPoint(q));
            goals.push_back({q,score});
        }
    }
    std::stable_sort(goals.begin(),goals.end(),[](const Candidate& a,const Candidate& b){return a.score>b.score;});
    int tested=0;
    for(const auto& c:goals){
        if(++tested>8)break;
        SlaiVerticalPlan plan;
        if(!PlanSlaiContextSurface(l,from,c.p,plan))continue;
        ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);ResetSlaiNav(l);
        l.freeUntil=0;l.roamUntil=0;l.verticalApproach=false;l.hasCommandedGoal=false;
        if(LaunchSlaiVerticalPlan(l,st,c.p,plan,now)){
            std::printf("Slai: contextual %s dz %.0f flight %.2f (physical floor)\n",down?"descent":"climb",c.p.z-from.z,plan.flight);
            return true;
        }
        return false;
    }
    if(forced)l.orderResult=goals.empty()?"No elevated/lower floor found":std::to_string(goals.size())+" floors; "+std::to_string(std::min(tested,8))+" arcs rejected";
    if(debug)std::printf("Slai: contextual %s candidates %zu tested %d (no clear arc)\n",down?"descent":"climb",goals.size(),std::min(tested,8));
    return false;
}

// Proactive escape: assess physical floors during normal running, not just
// after a blocked ground leg. A failed search leaves the current route intact.
bool TrySlaiEscapeSurface(LIVE& l,const glm::vec3& threat,float now,float dt)
{
    STEP* st=PstepFromLo(l.plo);
    if(!st||!st->pxpFloor||!l.jumpClip||l.jumping||l.verticalApproach||l.meshJump||l.meshChainActive||
       now<l.nextEscapeSurface||now<l.nextJump||now<l.hurtUntil||SlaiWetPoint(l.pos)||
       std::getenv("SLY2N_SLAIK2OFF"))return false;
    l.nextEscapeSurface=now+0.9f;
    const glm::vec3 from=l.pos;
    glm::vec2 f(from-threat);const float len=glm::length(f);
    if(len>1.f)f/=len;else f=glm::vec2(std::cos(l.heading),std::sin(l.heading));
    const glm::vec2 side(-f.y,f.x);
    const float baseXY=glm::length(glm::vec2(from-threat));
    const float base=Distance(from+glm::vec3(0,0,65),threat);
    const bool down=l.escapePreferDown;l.escapePreferDown=!down;
    // Native vertical links first. Save the active ground route;
    // SlaiMeshLink writes its chain even on failure, so restore it if rejected.
    std::deque<glm::vec3> route,oldChain=l.meshChain;
    glm::vec3 landing(0);bool jump=false;
    if(SlaiMeshLink(l,PregionAt(from,false),threat,true,route,landing,jump,!down,down)&&jump){
        const float xyGain=glm::length(glm::vec2(landing-threat))-baseXY;
        const float gain=Distance(landing+glm::vec3(0,0,65),threat)-base;
        if(xyGain>=-30.f&&gain>=45.f){
            l.meshRoute=std::move(route);l.meshLanding=landing;l.meshJump=true;l.meshMode=2;
            l.meshGeneration=NGenNav();l.meshSerial=NNavLinkSerial();l.meshThreat=threat;
            l.meshUntil=now+12.f;l.meshCheck=0;l.freeUntil=0;l.roamUntil=0;
            ResetSlaiPatrolPlan(l);ResetSlaiNav(l);l.lastProgress=now;l.hasCommandedGoal=false;
            if(StepSlaiMesh(l,threat,true,true,false,false,SlaiRunSpeed(),now,dt))return true;
            return false;
        }
    }
    l.meshChain=std::move(oldChain);
    if(!down&&TrySlaiPad(g_psw,l,&threat,true,dt))return true;
    struct Candidate{glm::vec3 p;float score;};std::vector<Candidate> goals;
    const float upBands[]={110.f,280.f,460.f,640.f,820.f,985.f};
    const float downBands[]={-65.f,-140.f,-215.f,-290.f,-365.f,-430.f};
    const float* bands=down?downBands:upBands;
    // Alternate climb and descent sweeps. Avoid turning back toward Carmelita;
    // favour lateral exits, useful height separation and a clear landing.
    for(float angle:{0.f,0.65f,-0.65f,1.3f,-1.3f}){
        const glm::vec2 dir=f*std::cos(angle)+side*std::sin(angle);
        for(float r:{120.f,220.f,340.f,460.f})for(int j=0;j<6;++j){
            glm::vec3 q=from+glm::vec3(dir*r,bands[j]);
            if(!FDropOnGround(&q,45.f,down?-120.f:-180.f,false)||SlaiWetPoint(q)||SlaiFailedGoalNear(l,q,true,now))continue;
            const float dz=q.z-from.z;
            if((down?dz>-85.f:dz<65.f)||!slai_perception::naturalSurface(dz,r))continue;
            const float horizontalGain=glm::length(glm::vec2(q-threat))-baseXY;
            const float gain=Distance(q+glm::vec3(0,0,65),threat)-base;
            if(horizontalGain<-30.f||gain<45.f)continue;
            if(std::any_of(goals.begin(),goals.end(),[&](const Candidate& c){return Distance(c.p,q)<75.f;}))continue;
            const float score=gain+0.20f*std::min(std::abs(dz),1000.f)-0.25f*r-2.f*SlaiErrorRisk(SlaiError::Escape,from,q)-SlaiErrorRisk(SlaiError::Jump,from,q);
            goals.push_back({q,score});
        }
    }
    std::stable_sort(goals.begin(),goals.end(),[](const Candidate& a,const Candidate& b){return a.score>b.score;});
    int tested=0;
    for(const auto& c:goals){
        if(++tested>6)break;
        SlaiVerticalPlan plan;
        if(!PlanSlaiContextSurface(l,from,c.p,plan))continue;
        // An accepted launch can replace a ground route; a rejected arc cannot.
        if(!LaunchSlaiVerticalPlan(l,st,c.p,plan,now))return false;
        ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);ResetSlaiNav(l);
        l.freeUntil=0;l.roamUntil=0;l.verticalApproach=false;l.hasCommandedGoal=false;
        l.lastProgress=now;l.fleeSampleAt=0;
        l.state=down?"flee-jump-down":"flee-jump-up";
        l.verticalState=l.state;
        std::printf("Slai: reactive escape %s dz %.0f flight %.2f\n",down?"down":"up",c.p.z-from.z,plan.flight);
        return true;
    }
    if(std::getenv("SLY2N_SLAIVERTICALDEBUG"))std::printf("Slai: escape %s search: %zu floors, %d arcs rejected\n",down?"down":"up",goals.size(),std::min(tested,6));
    return false;
}

// Recovery when stranded above ground: prefer an authored downward link, then
// sample nearby lower floors. No teleport, no forced arrival, no reverse link.
bool TrySlaiDescent(LIVE& l,const glm::vec3& intent,bool interested,float speed,float now,float dt)
{
    STEP* st=PstepFromLo(l.plo);
    if(!st||!st->pxpFloor||!l.jumpClip||l.jumping||l.verticalApproach||l.meshMode>=0||
       now<l.nextJump||now<l.nextDescent||now<l.hurtUntil||SlaiWetPoint(l.pos))return false;
    l.nextDescent=now+4.f;
    NAVREGION* reg=PregionAt(l.pos,false);
    if(SlaiMeshLink(l,reg,intent,l.fleeing,l.meshRoute,l.meshLanding,l.meshJump,false,true)){
        l.meshMode=l.fleeing?2:interested?1:0;l.meshGeneration=NGenNav();l.meshSerial=NNavLinkSerial();
        l.meshThreat=intent;l.meshUntil=now+8.f;l.meshCheck=0;l.freeUntil=0;
        ResetSlaiPatrolPlan(l);ResetSlaiNav(l);
        l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
        std::printf("Slai: authored descent link\n");
        if(StepSlaiMesh(l,intent,interested,l.fleeing,false,false,speed,now,dt))return true;
    }
    struct Candidate{glm::vec3 to;float score;};std::vector<Candidate> candidates;
    // Small objects are often absent from NAVREGION. Probe all directions,
    // including behind Slai, rather than only towards the old street goal.
    const float base=Distance(l.pos,intent);
    for(float r:{100.f,170.f,260.f,380.f})for(int i=0;i<8;++i){
        const float a=l.heading+i*0.78539816f;
        glm::vec3 q=l.pos+glm::vec3(r*std::cos(a),r*std::sin(a),0);
        if(!FDropOnGround(&q,35.f,-550.f,false)||SlaiWetPoint(q)||
           l.pos.z-q.z<55.f||l.pos.z-q.z>550.f||SlaiFailedGoalNear(l,q,true,now))continue;
        // The shortlisted arc planner rejects walkable ramps before launch.
        const float gain=(l.fleeing?1.f:-1.f)*(Distance(q,intent)-base);
        const float score=0.25f*std::clamp(gain,-250.f,250.f)-0.35f*r-0.10f*(l.pos.z-q.z)+(PregionAt(q,false)?55.f:0.f);
        candidates.push_back({q,score});
    }
    std::sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b){return a.score>b.score;});
    int tested=0;
    for(const auto& c:candidates){
        if(++tested>6)break;
        SlaiVerticalPlan plan;
        if(!PlanSlaiDescent(l,l.pos,c.to,plan))continue;
        l.verticalApproach=false;l.freeUntil=0;ResetSlaiPatrolPlan(l);ResetSlaiNav(l);ResetSlaiMesh(l);
        if(LaunchSlaiVerticalPlan(l,st,c.to,plan,now)){
            std::printf("Slai: local descent hop\n");return true;
        }
        return false; // launch failure can change physics; re-evaluate next update
    }
    return false;
}
bool ChooseSlaiSpawn(SW* psw,const cane::mods::Guest& pg,glm::vec3& out,LO*& path,float& s){
    LO* player=PloPoCurrent(psw); if(!player||!PstepFromLo(player))return false;
    const glm::vec3 feet=SlaiFeet(player);
    path=nullptr;s=0;
    auto valid=[&](glm::vec3 q){return std::isfinite(q.x)&&std::isfinite(q.y)&&std::isfinite(q.z)&&SlaiVerticalFloor(q);};
    // Respect an explicitly configured route in its own world, but never require it.
    if(pg.patrol>=0){
        LO* p=PloFindSwObjectByOid(psw,pg.patrol);const CRV* c=PcrvFromLo(p);
        if(c&&c->as.size()>=2){glm::vec3 q(0),anchor(pg.at[0],pg.at[1],pg.at[2]);float ns=0;
            NearestCrvAll(c,anchor,nullptr,nullptr,nullptr,&ns);
            if(std::isfinite(ns)&&SamplePath(c,ns,q)&&valid(q)&&Distance(q,feet)>160.f){out=q;path=p;s=ns;return true;}
        }
    }
    glm::vec3 floor=feet;
    if(!FDropOnGround(&floor,60.f,-120.f,false)||SlaiWetPoint(floor))return false;
    glm::vec3 fallback(0);bool foundFallback=false;
    for(float radius:{400.f,650.f,260.f,850.f})for(int i=0;i<8;++i){
        const float ang=float(i)*0.7853981634f;
        glm::vec3 q=floor+glm::vec3(std::cos(ang)*radius,std::sin(ang)*radius,0.f);
        if(!FDropOnGround(&q,70.f,-100.f,false)||std::abs(q.z-floor.z)>80.f||!valid(q)||!GroundConnection(floor,q))continue;
        if(PregionAt(q,false)){out=q;return true;}
        if(!foundFallback){fallback=q;foundFallback=true;}
    }
    if(foundFallback){out=fallback;return true;}
    return false; // wait for a genuinely safe location instead of using origin
}
void PlaceSlaiSpawn(LIVE& l,const glm::vec3& q,LO* path,float s,float now){
    l.path=path;l.s=s;l.dir=1;l.hasSpawn=true;l.spawn=q;l.spawnS=s;l.spawnPath=path;l.spawnHeading=l.heading;
    l.pos=q;l.safePos=q;l.hasSafePos=true;l.progressPos=q;l.lastProgress=now;l.nextProgressCheck=now+0.5f;
    l.routeSince=now;l.nextRest=now+SlaiExploreTime();l.nextSwitch=now+3.f;l.nextShop=now+12.f;l.theftNext=now+RandomRange(15.f,30.f);
    ResetSocial(l,now,false);PlaceAt(l.plo,q,l.heading);
    std::printf("SlaiNet: spawned at %.0f %.0f %.0f (path %d)\n",q.x,q.y,q.z,path?path->oid:-1);
}
using SlaiOrder=slainet_ui::Order;
void ResetSlaiOrderMotion(LIVE& l,float now){
    CancelSlaiVerticalReward(l,now);
    l.curiosityUntil=0;l.curiosityLookUntil=0;l.curiosityActing=false;l.observedPlayer=false;l.lightExposure={};l.lightGoalValid=false;l.lightProbe=0.f;
    CancelSlaiTheft(l,now);CancelSlaiSwing(l);CancelSlaiBinoculars(l);ResetSocial(l,now,false);
    ResetSlaiMesh(l);ResetSlaiNav(l);ResetSlaiPatrolPlan(l);ResetSlaiPad(l);
    l.memoryWalkActive=false;l.fleeing=false;l.guardEscape=false;l.attackTarget=nullptr;l.restUntil=0;l.pickupUntil=0;l.pickupStarted=0;
    l.nextPickupSearch=now;l.nextCombat=now;l.nextRoofExplore=now;l.nextDescent=now;l.pickupMotion=false;l.combatPickupUntil=0;l.combatPickupNext=0;
    l.roamUntil=0;l.freeUntil=0;l.nextLocal=now;l.meshRetry=now;l.verticalApproach=false;
    l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
    l.fleeSampleAt=0;l.fleeBlockedUntil=0;l.fleeLegCheck=0;l.hasCommandedGoal=false;
    l.nextRest=now+2.f;l.orderProbe=now;l.nextFleeJumpProbe=now;l.nextRecovery=now;
    l.nextEscapeSurface=now;l.nextEscapeReview=now;l.pendingCarmThreat=false;
}
void FinishSlaiOrder(LIVE& l,float now,const char* result){
    l.orderResult=std::string(slainet_ui::orderName(l.order))+": "+result;
    std::printf("SlaiNet: %s\n",l.orderResult.c_str());
    l.order=SlaiOrder::Auto;l.orderInit=false;ResetSlaiOrderMotion(l,now);
}
// Returns true only when the order owns locomotion this step. Flee, combat and
// exploration use the existing AI below, not a second physics controller.
bool StepSlaiOrder(LIVE& l,bool validPlayer,const glm::vec3& pp,float d,float now,float dt){
    if(l.orderInit){
        ResetSlaiOrderMotion(l,now);l.orderInit=false;l.orderStartZ=l.pos.z;
        l.orderStartCoins=l.coins;l.orderHadTarget=false;
        if(l.order==SlaiOrder::Auto){l.orderResult="Autonomous restored";return false;}
    }
    if(l.order==SlaiOrder::Auto)return false;
    if(now>=l.orderUntil){const std::string why="time limit; "+l.orderResult;FinishSlaiOrder(l,now,why.c_str());return false;}
    auto hold=[&]{SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);};
    if(l.order==SlaiOrder::Up||l.order==SlaiOrder::Down){
        const int sign=l.order==SlaiOrder::Up?1:-1;
        if(sign*(l.pos.z-l.orderStartZ)>=55.f&&!l.meshChainActive&&!l.meshJump){FinishSlaiOrder(l,now,"height reached");return false;}
        const glm::vec3 intent=l.pos+glm::vec3(std::cos(l.heading)*500.f,std::sin(l.heading)*500.f,0);
        // Measure progress for both the launch approach and the link tail.
        if(now>=l.orderProbe){l.orderProbe=now+0.6f;if(Distance(l.pos,l.progressPos)>30.f){l.lastProgress=now;l.progressPos=l.pos;}}
        if(sign>0&&l.padOid>=0&&TrySlaiPad(g_psw,l,nullptr,false,dt))return true;
        if(StepSlaiLinkTail(l,0,now-l.lastProgress>3.f,c_sSlaiWalk,now,dt))return true;
        if(l.meshMode==0&&l.meshJump){
            if(StepSlaiMesh(l,intent,false,false,now-l.lastProgress>3.f,false,c_sSlaiWalk,now,dt))return true;
        }
        if(TrySlaiContextExplore(l,intent,c_sSlaiWalk,now,dt,sign)){l.orderResult="Vertical route accepted";return true;}
        l.state=sign>0?"order-climb-search":"order-descend-search";
        hold();return true;
    }
    if(l.order==SlaiOrder::Wait){l.state="order-wait";hold();return true;}
    if(l.order==SlaiOrder::Binoculars){
        if(!l.binocularIn||!l.binocularOut){FinishSlaiOrder(l,now,"animation unavailable");return false;}
        SlaiDrive(l,l.pos,0,dt);l.state="order-binoculars";
        if(!l.orderHadTarget){l.orderHadTarget=true;l.binocularPhase=1;l.binocularUntil=now+ClipTime(l.binocularIn,1.f);RestartClip(l,l.binocularIn);}
        if(!StepSlaiBinoculars(l,now)){FinishSlaiOrder(l,now,"completed");}return true;
    }
    if(l.order==SlaiOrder::Coins||l.order==SlaiOrder::Heal){
        bool heal=l.order==SlaiOrder::Heal;
        if(heal?l.hp>=SlaiMaxHP():!slainet::walletHasSpace(l.coins)||l.coins>l.orderStartCoins){FinishSlaiOrder(l,now,"completed");return false;}
        l.fleeing=false;
        if(StepSlaiRewardActions(l,now,dt,heal,!heal))return true;
        l.state=heal?"order-health-search":"order-coin-search";l.orderResult="No reachable pickup yet";hold();return true;
    }
    if(l.order==SlaiOrder::Follow){
        if(!validPlayer){FinishSlaiOrder(l,now,"no player");return false;}
        l.state="order-follow";
        if(d<=200.f&&std::abs(pp.z-l.pos.z-65.f)<125.f){hold();return true;}
        if(l.padOid>=0&&TrySlaiPad(g_psw,l,&pp,false,dt))return true;
        if(StepSlaiMesh(l,pp,true,false,false,true,c_sSlaiWalk,now,dt))return true;
        if(std::abs(pp.z-l.pos.z-65.f)>125.f&&TrySlaiPad(g_psw,l,&pp,false,dt))return true;
        glm::vec3 q=l.pos;if(LocalGoal(l,pp,false,false,q)){SlaiDrive(l,q,c_sSlaiWalk,dt);PlaySlaiTravel(l,false,now,dt);}else{hold();l.orderResult="No clear approach yet";}return true;
    }
    if(l.order==SlaiOrder::Flee){
        if(!validPlayer){FinishSlaiOrder(l,now,"no player");return false;}
        if(d>=c_sSlaiSafe){FinishSlaiOrder(l,now,"safe distance reached");return false;}
        l.fleeing=true;return false;
    }
    if(l.order==SlaiOrder::Attack){
        if(l.attacks.empty()){FinishSlaiOrder(l,now,"attack animation unavailable");return false;}
        if(l.orderHadTarget&&!LiveGuard(l.attackTarget)){FinishSlaiOrder(l,now,"target ended (lost or defeated)");return false;}
        if(!l.attackTarget){SetSlaiCombatTarget(l,NearbyGuard(l,now),now);if(!l.attackTarget){l.state="order-enemy-search";l.orderResult="No valid guard nearby";hold();return true;}}
        l.orderHadTarget=true;return false;
    }
    if(l.order==SlaiOrder::Pickpocket)return false; // handled by animation-gated AI below
    // Explore: autonomous reward goals and combat, without scheduled rests.
    l.nextRest=now+2.f;return false;
}

// Reuse existing ground tests and movement; no native player input or offensive
// cane geometry. The goal is a standoff point, not the guard's centre.
bool SlaiCombatDirectGoal(LIVE& l,const glm::vec3& target,float stride,glm::vec3& q){
    glm::vec2 dir(target-l.pos);const float len=glm::length(dir);
    if(len<=120.f)return false;
    dir/=len;q=l.pos+glm::vec3(dir*std::min(stride,len-120.f),0);
    return FDropOnGround(&q,40,-45,false)&&!SlaiWetPoint(q)&&SlaiWalkConnection(l,l.pos,q);
}
// In-game player-coin transfer only, never native PloTakePocket (mission prizes).
// Return true while this task owns movement/animation.
bool StepSlaiTheft(LIVE& l,LO* player,bool eligible,float now,float dt){
    const bool forced=l.order==SlaiOrder::Pickpocket;
    const bool daring=s_slaiMood==SlaiMood::Daring;
    const bool autonomous=l.order==SlaiOrder::Auto&&(s_slaiMood==SlaiMood::Default||daring);
    auto finish=[&](const char* result){CancelSlaiTheft(l,now);if(forced)FinishSlaiOrder(l,now,result);};
    if(!forced&&!autonomous){if(l.theftPhase)finish(l.theftCommitted?"completed":"interrupted");return false;}
    if(!l.theftPhase&&!forced&&now<l.theftNext)return false;
    auto reject=[&](const char* reason){
        if(l.theftPhase||forced)finish(l.theftCommitted?"completed":reason);
        return false;
    };
    if(!l.theftClip||l.theftTakeTime<=0.f)return reject(l.theftClipStatus);
    if(!eligible||!player)return reject("player or Slai unavailable");
    STEP* pst=PstepFromLo(player);ACTOR* pa=PactorFromLo(player);
    if(!pst||!pst->pxpFloor||!pa||!pa->dmg.pcount||*pa->dmg.pcount<=0)return reject("player not grounded or unavailable");
    if(l.theftPhase&&l.theftPlayer!=player)return reject("player changed");
    const glm::vec3 pf=SlaiFeet(player),pp=PosAloCenter(static_cast<ALO*>(player));
    const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
    const float h=RadStepHeading(pst);
    const glm::vec2 delta(l.pos-pf), forward(std::cos(h),std::sin(h));
    const float distance=glm::length(delta);
    const bool rear=distance>1.f&&glm::dot(delta/distance,forward)<-0.25f;
    if(std::abs(l.pos.z-pf.z)>=65.f||distance>=900.f)return reject("player out of ground range");
    if(!SlaiClearLine(eye,pp))return reject("no clear path to player");
    if(!l.theftTaken&&CSlaiPlayerCoins()<=0)return reject("player wallet empty");
    if(!l.theftTaken&&!slainet::walletHasSpace(l.coins))return reject("Slai wallet full");
    // Autonomous starts remain opportunistic. A manual order may approach from
    // any orientation; the original animation is still gated by the rear test.
    if(!l.theftPhase){
        if(!forced&&!rear)return false;
        if(!forced&&!daring&&RandomRange(0.f,1.f)>0.35f){l.theftNext=now+RandomRange(30.f,55.f);return false;}
        ResetSlaiMesh(l);ResetSlaiNav(l);ResetSlaiPatrolPlan(l);CancelSlaiBinoculars(l);
        ResetSocial(l,now,true);l.restUntil=0;l.verticalApproach=false;l.roamUntil=0;
        ResetSlaiPad(l);l.pickupUntil=0;l.pickupStarted=0;l.theftPhase=1;l.theftPlayer=player;l.theftDeadline=now+12.f;l.theftTaken=false;l.theftCommitted=false;
        ++s_slaiTheftAttempts;
    }
    if(l.theftPhase==2&&!rear&&!l.theftTaken)return reject("player turned before take");
    l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
    if(l.theftPhase==1){
        if(now>=l.theftDeadline){finish("approach timed out");return false;}
        l.state="pickpocket-sneak";
        if(forced)l.orderResult="Approaching player";
        if(distance>135.f||!rear){
            // Use the existing collision-safe NPC controller for a manual
            // approach too, instead of holding the idle pose indefinitely.
            glm::vec3 q=l.pos;
            glm::vec3 goal=pf+glm::vec3(forward*-112.f,0.f);
            if(!rear&&distance<240.f){
                const glm::vec2 side(-forward.y,forward.x);
                const float sign=glm::dot(delta,side)>=0.f?1.f:-1.f;
                goal=pf+glm::vec3(side*(sign*180.f)-forward*100.f,0.f);
            }
            const glm::vec2 dir(goal-l.pos);const float len=glm::length(dir);
            if(len<5.f){finish("no clear approach");return false;}
            q=l.pos+glm::vec3(dir*(std::min(95.f,len)/len),0.f);
            if(!FDropOnGround(&q,40.f,-45.f,false)||SlaiWetPoint(q)||!SlaiWalkConnection(l,l.pos,q)){
                if(!LocalGoal(l,goal,false,false,q)||SlaiWetPoint(q)||!SlaiWalkConnection(l,l.pos,q)||Distance(q,goal)>=Distance(l.pos,goal)){finish("no clear approach");return false;}
            }
            SlaiDrive(l,q,std::min(150.f,glm::length(glm::vec2(q-l.pos))*4.f),dt);PlayClip(l,l.walk,true,0.43f);return true;
        }
        FaceSlai(l,pp,dt);SlaiDrive(l,l.pos,0,dt);
        const glm::vec3 v=pp-l.pos;
        if(std::abs(std::remainder(std::atan2(v.y,v.x)-l.heading,6.2831853f))>0.45f)return true;
        ALO* a=static_cast<ALO*>(l.plo);
        if(PasegaFindAseg(l.theftClip,a)){finish("animation busy");return false;}
        ASEGA* previous=l.playing?PasegaFindAseg(l.playing,a):nullptr;
        ASEGA* anim=PasegaApplyAseg(l.theftClip,a,0.f,1.f,0x20);
        if(!anim){finish("animation unavailable");return false;}
        SetAsegaPriority(anim,20);if(previous&&previous!=anim)RetractAsega(previous);
        l.playing=l.theftClip;l.theftPhase=2;l.theftDeadline=now+l.theftDuration+0.5f;
        if(forced)l.orderResult="Playing native animation";
        std::printf("Slai: pickpocket started ASEG %d take %.3f duration %.3f\n",l.theftClip->oid,l.theftTakeTime,l.theftDuration);
    }
    l.state="pickpocket-animation";SlaiDrive(l,l.pos,0,dt);
    ASEGA* anim=PasegaFindAseg(l.theftClip,static_cast<ALO*>(l.plo));
    if(!anim||FAsegaRetracted(anim)||l.playing!=l.theftClip||!std::isfinite(anim->t)||now>=l.theftDeadline||distance>175.f){finish(l.theftCommitted?"completed":"animation interrupted");return true;}
    if(!l.theftTaken&&anim->t>=l.theftTakeTime){
        l.theftTaken=true; // consume the take event exactly once, including a failed debit
        const int before=CSlaiPlayerCoins(),roll=std::uniform_int_distribution<int>(0,99)(s_rng);
        const int amount=slainet::pickpocketAmount(roll,before,l.coins);
        if(amount>0){
            SetSlaiPlayerCoins(before-amount);
            // Credit only the confirmed decrease in the player's actual counter.
            const int debit=std::clamp(before-CSlaiPlayerCoins(),0,amount);
            if(debit>0){
                const int credited=slainet::creditCoins(l.coins,debit);
                l.theftCommitted=credited>0;SyncSlaiProfile(l);
                s_slaiTheftCoins+=credited;s_slaiTheftLast=credited;++s_slaiTheftSuccess;++s_slaiTheftSerial;
                s_slaiTheftNote="Slai stole "+std::to_string(credited)+" coins!";
                std::printf("SlaiNet: PICKPOCKET %d coins; player %d -> %d; wallet %d/1000\n",credited,before,CSlaiPlayerCoins(),l.coins);
            }
        }
    }
    if(anim->t>=l.theftDuration-0.02f){finish(l.theftCommitted?"completed":"no coins transferred");PlaySlai(l,false);}
    return true;
}
// Curiosity only interrupts free exploration. Never overrides explicit orders,
// combat, collection, theft, air motion or a route's active vertical controller.
void ClearSlaiCuriosity(LIVE& l,float now){
    if(l.curiosityUntil>0.f){l.curiosityNext=now+RandomRange(12.f,22.f);l.curiosityUntil=0;l.curiosityLookUntil=0;}l.curiosityActing=false;
}
void ObserveSlaiPlayer(LIVE& l,LO* player,bool valid,const glm::vec3& eye,float now){
    if(!valid){l.observedPlayer=false;return;}
    STEP* st=PstepFromLo(player);if(!st){l.observedPlayer=false;return;}
    const glm::vec3 feet=SlaiFeet(player);
    const bool ground=st->pxpFloor!=nullptr;
    if(l.observedPlayer&&l.observedPlayerGround&&!ground)l.observedTakeoff=l.observedPlayerFeet;
    if(l.observedPlayer&&!l.observedPlayerGround&&ground&&feet.z-l.observedTakeoff.z>140.f&&
       Distance(eye,feet)<1500.f&&SlaiClearLine(eye,feet+glm::vec3(0,0,65))){
        l.perceptionLast=SlaiStimulusName(3);
        if(now>=l.curiosityNext&&!l.curiosityUntil){l.curiosityTarget=feet;l.curiosityKind=3;l.curiosityUntil=now+9.f;l.curiosityLookUntil=0;}
    }
    if(!l.observedPlayer)l.observedTakeoff=feet;
    l.observedPlayer=true;l.observedPlayerGround=ground;l.observedPlayerFeet=feet;
}
void SampleSlaiStimuli(SW* psw,LIVE& l,float now){
    if(l.curiosityUntil>0&&now>=l.curiosityUntil)ClearSlaiCuriosity(l,now);
    // Always observe; only scheduling the optional investigation is throttled.
    const SlaiStimulus* best=nullptr;float bestDist=1e10f;
    const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
    for(const auto& e:s_slaiStimuli){
        if(e.world!=psw->serial||e.serial<=l.perceptionSeen||now-e.time>6.f||now<e.time)continue;
        const float d=Distance(eye,e.pos);
        // A broken object is audible nearby; loose coins require sight.
        if(d>(e.kind==1?900.f:1300.f)||std::abs(e.pos.z-l.pos.z)>220.f)continue;
        if(e.kind!=1&&!SlaiClearLine(eye,e.pos))continue;
        if(d<bestDist){best=&e;bestDist=d;}
    }
    l.perceptionSeen=s_slaiStimulusSerial;
    if(best){
        l.perceptionLast=SlaiStimulusName(best->kind);
        if(now>=l.curiosityNext&&!l.curiosityUntil){l.curiosityTarget=best->pos;l.curiosityKind=best->kind;l.curiosityUntil=now+9.f;l.curiosityLookUntil=0;}
    }
}
bool StepSlaiStimulus(LIVE& l,float now,float dt){
    if(l.curiosityUntil<=0)return false;
    l.curiosityActing=true;
    if(now>=l.curiosityUntil){ClearSlaiCuriosity(l,now);return false;}
    if(l.curiosityLookUntil>0&&now>=l.curiosityLookUntil){ClearSlaiCuriosity(l,now);return false;}
    const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
    glm::vec3 q=l.curiosityTarget;
    const bool canWalk=l.curiosityKind!=3&&Distance(eye,q)>190.f&&Distance(eye,q)<950.f&&
        FDropOnGround(&q,65,-180,false)&&!SlaiWetPoint(q)&&std::abs(q.z-l.pos.z)<65.f&&GroundConnection(l.pos,q)&&!AvoidSlaiError(SlaiError::Walk,l.pos,q);
    if(!l.curiosityLookUntil&&canWalk){
        l.state="curiosity-investigate";l.lastProgress=now;l.progressPos=l.pos;SlaiDrive(l,q,c_sSlaiWalk,dt);PlaySlaiTravel(l,false,now,dt);return true;
    }
    if(!l.curiosityLookUntil){l.curiosityLookUntil=now+1.6f;++l.curiosityCount;}
    l.state="curiosity-observe";FaceSlai(l,l.curiosityTarget,dt);SlaiDrive(l,l.pos,0,dt);PlaySlai(l,false);return true;
}
void StepSlaiLightSample(LIVE& l,LO* player,bool carm,float now,float dt){
    if(!carm){l.lightSample=-1;l.lightExposure={};l.lightGoalValid=false;l.lightProbe=0.f;l.lightRadii=glm::vec2(0);return;}
    if(now>=l.lightProbe){
        l.lightProbe=now+0.12f;const int old=l.lightSample;
        l.lightSample=NPcCarmGroundLight(player,l.pos,&l.lightCenter,&l.lightRadii);
        if(old!=1&&l.lightSample==1)l.perceptionLast="Entered ground light";
    }
    l.lightExposure.step(l.lightSample==1&&l.order==SlaiOrder::Auto&&s_slaiMood==SlaiMood::Default,dt);
    if(l.lightSample!=1){l.lightGoalValid=false;l.lightMoveProbe=0.f;}
}
bool StepSlaiLightAvoid(LIVE& l,LO* player,float now,float dt){
    if(l.lightSample!=1||l.lightExposure.level()<2)return false;
    if(now>=l.lightMoveProbe){
        l.lightMoveProbe=now+0.25f;l.lightGoalValid=false;
        const glm::vec2 v(l.pos-l.lightCenter);const float angle=glm::length(v)>5.f?std::atan2(v.y,v.x):l.heading;
        // Choose a checked local point outside the measured footprint, not a new perception radius.
        float bestInside=-1.f;
        for(float offset:{0.f,0.75f,-0.75f,1.5f,-1.5f,3.14159265f}){
            glm::vec3 q=l.pos+glm::vec3(220.f*std::cos(angle+offset),220.f*std::sin(angle+offset),0);
            if(!FDropOnGround(&q,65,-65,false)||SlaiWetPoint(q)||!GroundConnection(l.pos,q)||AvoidSlaiError(SlaiError::Walk,l.pos,q))continue;
            const int sample=NPcCarmGroundLight(player,q,nullptr);
            if(sample==0){l.lightGoal=q;l.lightGoalValid=true;break;}
            // Larger footprints may require more than one short step. Allow a
            // safe partial step away from the actual mesh center, never a guess
            // when the geometry is unavailable.
            const float gain=glm::length(glm::vec2(q-l.lightCenter))-glm::length(v);
            if(sample==1&&gain>std::max(30.f,bestInside)){bestInside=gain;l.lightGoal=q;l.lightGoalValid=true;}
        }
    }
    if(!l.lightGoalValid)return false;
    l.state="spotlight-step-away";l.lastProgress=now;l.progressPos=l.pos;SlaiDrive(l,l.lightGoal,c_sSlaiWalk,dt);PlaySlaiTravel(l,false,now,dt);return true;
}
void StepSlai(SW* psw,LIVE& l)
{
    if(!l.plo->fInWorld||l.plo->fRemoved||l.plo==PloPoCurrent(psw))return;
    SlaiCaneScope caneScope{l};SlaiCaneOff(l);
    const float now=g_clock.t,dt=std::clamp(g_clock.dt,0.0f,0.1f);
    if(FGamePausedForAi()||FSlaiSafeHouseOpen()||dt<=0)return;
    STEP* step=PstepFromLo(l.plo);if(!step)return;
    ALO* a=step->palo;
    l.pos=SlaiFeet(l.plo);
    auto hold=[&]{SlaiDrive(l,l.pos,0,dt);};
    s_slaiMemory.tick(dt);
    if(l.memoryWalkActive&&!l.jumping&&step->pxpFloor&&now>=l.hurtUntil&&Distance(l.pos,l.memoryWalkTo)<45.f&&Distance(l.memoryWalkFrom,l.memoryWalkTo)>50.f){
        s_slaiMemory.success(SlaiError::Walk,MemPoint(l.memoryWalkFrom),MemPoint(l.memoryWalkTo));l.memoryWalkActive=false;
    }
    if(now>=s_slaiMemorySaveAt){s_slaiMemorySaveAt=now+10.f;SaveSlaiMemory();}
    l.curiosityActing=false;
    if(l.hp<=0){l.padFlightOid=-1;l.padFlightExit=false;l.authoredFlight=false;l.verticalReward=false;l.guardEscape=false;l.guardThreatUntil=0;l.guardRetreatUntil=0;l.guardHitUntil=0;l.guardProbe=0;l.guardThreatOid=-1;l.guardHitOid=-1;l.worldDecision="Defeated";l.lightExposure={};l.lightSample=-1;l.lightProbe=0.f;l.lightGoalValid=false;ClearSlaiCuriosity(l,now);l.observedPlayer=false;l.seenRewards.clear();l.seenCoins=0;l.seenHeals=0;l.rewardProbe=0;l.pickupMotion=false;l.combatPickupUntil=0;l.combatPickupNext=0;}
    if(l.hp<=0)
    {
        CancelSlaiTheft(l,now);
        StopSlaiK2(l);
        ResetSlaiPatrolPlan(l);l.patrolRetry=now+3.f;
        l.state="defeated";if(l.order!=SlaiOrder::Auto||l.orderInit){l.order=SlaiOrder::Auto;l.orderInit=false;l.orderResult="Cancelled: defeated";}
        if(l.respawnAt==0){l.respawnAt=now+6;RestartClip(l,l.defeat);}
        if(now<l.respawnAt){hold();return;}
        std::printf("Slai: respawn, HP 0 -> %d\n",SlaiMaxHP());
        ResetSlaiPad(l);l.hp=SlaiMaxHP();SyncSlaiProfile(l);l.pickupUntil=0;l.pickupStarted=0;l.pickupSkipUntil=0;l.nextPickupSearch=now;l.respawnAt=0;l.hurtUntil=0;l.nextHit=now+2;l.nextGuardProjectileHit=now+2;
        CancelSlaiBinoculars(l);CancelSlaiSwing(l);l.attackTarget=nullptr;l.nextCombat=0;l.skippedGuardOid=-1;l.skippedGuardUntil=0;l.fleeing=false;l.restUntil=0;l.pendingCarmThreat=false;l.nextEscapeSurface=now;l.nextEscapeReview=now;
        ResetSocial(l,now,false);l.socialPlayer=nullptr;
        l.padFlightOid=-1;l.padAvoidOid=-1;l.padFlightExit=false;l.authoredFlight=false;l.verticalApproach=false;l.verticalFlight=false;l.nextVertical=now+3;l.jumping=false;l.jumpRecoveryAirborne=false;l.roofSecondPending=false;l.roofFlight=false;l.jumpPath=nullptr;l.nextJump=now+3;l.waterJump=false;l.waterCrossFlight=false;l.nextWaterCrossProbe=now+3;l.waterSince=0;ResetSlaiNav(l);
        l.path=l.spawnPath;l.s=l.spawnS;l.pos=l.spawn;l.heading=l.spawnHeading;
        ResetSlaiMesh(l);l.meshRetry=0;l.nextRoofExplore=now+3.f;l.nextDescent=now+2.f;l.roofVisitUntil=0.f;l.floorFitValid=false;l.nextFloorFit=0;
        l.memoryWalkActive=false;l.memoryJumpInterrupted=false;l.recentPaths.clear();l.failedGoals.clear();l.roamHistory.clear();l.roamUntil=0;l.roamProbeAt=now;l.roamSampleAt=now;l.walkSampleAt=0;l.hasCommandedGoal=false;l.nextReverse=now;l.nextRecovery=0;l.blockedUntil=0;l.freeUntil=0;l.nextLocal=now;l.nextPad=now+3;l.routeSince=now;l.lastProgress=now;l.nextProgressCheck=now+0.5f;l.progressPos=l.spawn;
        l.nextRest=now+SlaiExploreTime();l.nextSearch=now;l.nextSwitch=now+3;
        PlaceAt(l.plo,l.spawn,l.heading);PlaySlai(l,false);hold();return;
    }
    if(!l.hasSpawn)
    {
        if(now<l.nextSearch){hold();return;}l.nextSearch=now+1;
        glm::vec3 q(0);LO* path=nullptr;float s=0;
        if(!ChooseSlaiSpawn(psw,*l.pg,q,path,s)){hold();PlaySlai(l,false);return;}
        PlaceSlaiSpawn(l,q,path,s,now);hold();return;
    }
    // Background sensors update before any exclusive action can return.
    {
        LO* observed=PloPoCurrent(psw);
        const bool valid=observed&&observed!=l.plo&&observed->fInWorld&&!observed->fRemoved&&FCidDerivedFrom(observed->Cid(),0x34);
        const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
        SampleSlaiRewards(l,now);
        SampleSlaiStimuli(psw,l,now);
        ObserveSlaiPlayer(l,observed,valid,eye,now);
        StepSlaiLightSample(l,observed,valid&&FPcCarm(observed)&&!FPcGuardMoves()&&step->pxpFloor&&!l.jumping,now,dt);
    }
    // Perception is independent of the current animation / movement task.
    // Remember a valid R2 gesture during a jump or hit reaction; never abort
    // the in-air physics controller or change the original discovery cone.
    if((l.order==SlaiOrder::Auto||l.order==SlaiOrder::Explore)&&!(l.order==SlaiOrder::Auto&&s_slaiMood==SlaiMood::Lovely)&&!l.fleeing&&!l.pendingCarmThreat){
        LO* player=PloPoCurrent(psw);
        if(player&&player!=l.plo&&player->fInWorld&&!player->fRemoved&&FCidDerivedFrom(player->Cid(),0x34)&&FPcCarm(player)&&!FPcGuardMoves()){
            const glm::vec3 pp=PosAloCenter(static_cast<ALO*>(player)),eye=l.pos+glm::vec3(0,0,65);
            if(Distance(pp,eye)<=c_sSlaiObserve){
                if(STEP* pst=PstepFromLo(player))
                    if(FSlaiCarmGestureThreat(true,OidPcPuppetAnim(),RadStepHeading(pst),eye.x-pp.x,eye.y-pp.y)&&SlaiClearLine(eye,pp))l.pendingCarmThreat=true;
            }
        }
    }
    if(l.theftPhase&&(!step->pxpFloor||l.jumping||now<l.hurtUntil||l.pendingCarmThreat||g_transition.fPending)){
        const bool done=l.theftCommitted;CancelSlaiTheft(l,now);
        if(l.order==SlaiOrder::Pickpocket){l.order=SlaiOrder::Auto;l.orderInit=false;l.orderResult=done?"Pickpocket player: completed":"Pickpocket player: interrupted";}
    }
    if(l.swingClip && (!step->pxpFloor || l.jumping || now<l.hurtUntil))CancelSlaiSwing(l);
    ScanSlaiPads(psw,l);
    if(AdoptSlaiPadBounce(psw,l,step,now)){CancelSlaiTheft(l,now);CancelSlaiSwing(l);CancelSlaiBinoculars(l);return;}
    if(RecoverSlaiWater(psw,l,step,now,dt)){CancelSlaiTheft(l,now);l.roamUntil=0;if(l.swingClip)CancelSlaiSwing(l);CancelSlaiBinoculars(l);ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);return;}
    if(StepSlaiJump(psw,l,step,now)){CancelSlaiTheft(l,now);l.roamUntil=0;CancelSlaiBinoculars(l);ResetSlaiMesh(l,true);ResetSlaiPatrolPlan(l);if(!l.jumping)return;l.state=l.verticalFlight?l.verticalState:l.roofFlight?(l.roofSecondPending?"roof-jump":"roof-double"):"jump";return;}
    // Save a dry, stable location, not a water surface or submerged floor.
    if(step->pxpFloor && now>=l.nextDrySample){
        l.nextDrySample=now+0.35f;glm::vec3 q=l.pos;
        if(FDropOnGround(&q,35,-40,false)&&std::abs(q.z-l.pos.z)<30&&!SlaiWetPoint(q)){
            bool dry=true;for(glm::vec2 off:{glm::vec2(45,0),glm::vec2(-45,0),glm::vec2(0,45),glm::vec2(0,-45)}){
                glm::vec3 probe=q+glm::vec3(off,0);if(!FDropOnGround(&probe,35,-45,false)||SlaiWetPoint(probe)){dry=false;break;}}
            if(dry){l.safePos=q;l.hasSafePos=true;
                if(now>=l.memorySampleAt&&(!l.memoryHasSample||!slainet_memory::sameCell(MemPoint(q),MemPoint(l.memoryLastSample)))){
                    l.memorySampleAt=now+1.f;l.memoryHasSample=true;l.memoryLastSample=q;SlaiMemEvent(q,slainet_memory::Event::Visit);
                }
            }
        }
    }
    if(l.hasSafePos && !step->pxpFloor && l.pos.z<l.safePos.z-350)
    {
        ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);l.jumpRecoveryAirborne=false;l.pos=l.safePos;PlaceAt(l.plo,l.pos,l.heading);l.path=nullptr;l.nextSearch=now;l.lastProgress=now;hold();return;
    }
    if(step->pxpFloor)l.jumpRecoveryAirborne=false;
    if(l.jumpRecoveryAirborne && !step->pxpFloor && now>=l.hurtUntil){
        ResetSlaiPatrolPlan(l);l.verticalApproach=false;l.state="airborne-recover";
        step->nMotion=-1;step->vecVel=glm::vec3(0);return;
    }
    if(now<l.hurtUntil){ResetSlaiPad(l);l.roamUntil=0;CancelSlaiBinoculars(l);ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);l.verticalApproach=false;l.state="hurt";l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;if(step->pxpFloor)hold();else{step->nMotion=-1;step->vecVel=glm::vec3(0);}return;}
    // Airborne motion not claimed by a planned jump still belongs to
    // native gravity. Never issue a grounded hold/walk command mid-bounce.
    if(!step->pxpFloor){
        step->nMotion=-1;step->vecVel=glm::vec3(0);l.state="airborne";return;
    }
    // Do not automatically reattach a roaming actor to a patrol every half second.
    const CRV* c=PcrvFromLo(l.path);
    if(!c||c->as.size()<2){l.path=nullptr;c=nullptr;}
    // Resynchronize route progress to actual physical position, not an assumed kinematic distance.
    if(c){float nearS=l.s;glm::vec3 raw(0);NearestCrvAll(c,l.pos,&raw,nullptr,nullptr,&nearS);
    if(std::isfinite(nearS))l.s=BoundS(c,nearS);}
    LO* player=PloPoCurrent(psw);
    const bool validPlayer=player&&player!=l.plo&&player->fInWorld&&!player->fRemoved&&FCidDerivedFrom(player->Cid(),0x34);
    if(l.socialPlayer!=(validPlayer?player:nullptr))
    {
        ResetSocial(l,now,false);l.socialPlayer=validPlayer?player:nullptr;l.observedPlayer=false;l.lightProbe=0.f;l.lightExposure={};
    }
    const bool carm=validPlayer&&FPcCarm(player);
    // Light and loot already sampled before action arbitration.
    glm::vec3 pp=validPlayer?PosAloCenter(static_cast<ALO*>(player)):glm::vec3(0);
    const glm::vec3 eye=l.pos+glm::vec3(0,0,65);
    float d=validPlayer?Distance(pp,eye):1e10f;
    const bool seen=validPlayer&&d<=c_sSlaiDetect&&SlaiClearLine(eye,pp);
    // Trigger only while the actual R2 gesture is active and Slai is inside
    // Carmelita's original discovery cone. Slai's own facing is irrelevant.
    bool threat=false;
    if(carm&&!FPcGuardMoves()&&seen&&d<=c_sSlaiObserve)
        if(STEP* st=PstepFromLo(player))
            threat=FSlaiCarmGestureThreat(true,OidPcPuppetAnim(),
                RadStepHeading(st),eye.x-pp.x,eye.y-pp.y);
    if(l.pendingCarmThreat){
        if(carm&&d<c_sSlaiSafe&&(l.order==SlaiOrder::Auto||l.order==SlaiOrder::Explore))threat=true;
        l.pendingCarmThreat=false;
    }
    if(step->pxpFloor&&StepSlaiOrder(l,validPlayer,pp,d,now,dt))return;
    if(step->pxpFloor&&l.moodRevision!=s_slaiMoodRevision&&l.order==SlaiOrder::Auto){
        ResetSlaiOrderMotion(l,now);l.moodRevision=s_slaiMoodRevision;
        l.prankNext=now+RandomRange(10.f,20.f);l.prankDeadline=0;l.prankEscapeUntil=0;
        threat=false;
    }
    const SlaiMood mood=slainet_ui::effectivePersonality(s_slaiMood,l.order==SlaiOrder::Auto);
    const bool lovely=mood==SlaiMood::Lovely, scared=mood==SlaiMood::Scared, daring=mood==SlaiMood::Daring;
    const bool lightDefault=l.order==SlaiOrder::Auto&&mood==SlaiMood::Default;
    if(lightDefault&&l.lightExposure.level()>=3)threat=true;
    bool fearSource=false;
    if(scared){
        // Select nearest perceived threat, not necessarily the player. Keep escape hysteresis.
        float nearest=l.fleeing?c_sSlaiSafe:1800.f;
        glm::vec3 fearPos(0);
        if(validPlayer&&d<nearest&&(seen||l.fleeing)){nearest=d;fearPos=pp;fearSource=true;}
        for(GUARD* g:ApguardActive())if(g&&LiveGuard(g->palo)){
            const glm::vec3 q=PosAloCenter(g->palo);const float range=Distance(eye,q);
            if(range<nearest&&(SlaiClearLine(eye,q)||l.fleeing)){nearest=range;fearPos=q;fearSource=true;}
        }
        if(fearSource){pp=fearPos;d=nearest;}
        threat=fearSource;
    }else if(lovely){threat=false;l.pendingCarmThreat=false;}
    else if(daring&&carm&&now<l.prankEscapeUntil&&d<c_sSlaiSafe)threat=true;
    // Immediate world pressure outranks scheduled tasks, even with a full wallet.
    const bool autonomousContext=l.order==SlaiOrder::Auto||l.order==SlaiOrder::Explore;
    const bool guardDanger=autonomousContext&&(now<l.guardThreatUntil||now<l.guardRetreatUntil);
    LO* aggressor=guardDanger&&now<l.guardThreatUntil?SlaiThreatGuard(l):nullptr;
    const auto response=slai_perception::threatResponse(guardDanger,aggressor!=nullptr,
        now<l.guardRetreatUntil||(aggressor&&SlaiGuardSkipped(l,aggressor,now)),
        !l.attacks.empty(),scared,l.hp,SlaiMaxHP());
    const bool guardRetreat=response==slai_perception::Response::Retreat;
    const bool guardEngage=response==slai_perception::Response::Engage;
    l.worldDecision=l.following?"Follow player":"Explore";
    if(guardDanger){
        CancelSlaiVerticalReward(l,now);
        if(l.prankActive)CancelSlaiSwing(l);
        if(l.theftPhase)CancelSlaiTheft(l,now);
        l.restUntil=0;
        l.worldDecision=guardRetreat?"Avoid active threat":"Respond to active threat";
    }
    if(l.guardEscape!=guardRetreat){
        // Replan once when the source changes, instead of continuing a guard
        // escape away from Carmelita (or vice versa).
        l.guardEscape=guardRetreat;l.fleeing=false;l.verticalApproach=false;
        ResetSlaiNav(l);ResetSlaiMesh(l);ResetSlaiPad(l);l.freeUntil=0;
    }
    if(guardRetreat){
        pp=now<l.guardThreatUntil?l.guardThreatPos:l.guardRetreatPos;d=Distance(eye,pp);
        threat=true;
    }
    const bool keepEscape=guardRetreat||(scared?fearSource:!lovely&&carm&&d<c_sSlaiSafe&&autonomousContext);
    if(l.order==SlaiOrder::Flee&&validPlayer)l.fleeing=true;
    else if(!keepEscape&&l.fleeing){if(l.fleeing&&validPlayer&&d>=c_sSlaiSafe&&l.memoryWalkActive&&Distance(l.pos,l.memoryWalkTo)<110.f)s_slaiMemory.success(SlaiError::Escape,MemPoint(l.memoryWalkFrom),MemPoint(l.memoryWalkTo));if(l.fleeing&&l.verticalAway)l.verticalApproach=false;l.fleeing=false;if(mood==SlaiMood::Default)ResetSlaiNav(l);}
    else if(keepEscape&&threat&&!l.fleeing){
        ResetSlaiPad(l);l.pickupMotion=false;l.fleeing=true;l.nextDirection=now;l.freeUntil=0;l.nextLocal=now;l.verticalApproach=false;
        l.fleeSampleAt=0;l.fleeBlockedUntil=0;l.fleeLegCheck=0;l.fleeLegClear=false;l.nextFleeJumpProbe=now;
        l.nextEscapeSurface=now;l.nextEscapeReview=now;l.escapeThreatSample=pp;
        l.escapePreferDown=l.roofVisitUntil>0.f||pp.z+100.f<eye.z;
        l.pickupUntil=0;l.pickupStarted=0;l.nextPickupSearch=now;l.roamUntil=0;
        ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);ResetSlaiNav(l);
        l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
        std::printf("Slai: escape (%s)\n",slainet_ui::personalityName(mood));
    }
    if(l.fleeing){
        CancelSlaiBinoculars(l);
        if(l.following||l.visiting||l.followHolding)ResetSocial(l,now,true);
        CancelSlaiSwing(l);l.attackTarget=nullptr;l.restUntil=0;
    }
    if(scared&&l.attackTarget)AbandonSlaiCombat(l,now,false);
    if(guardEngage&&!l.fleeing&&!l.swingClip&&LiveGuard(aggressor)){
        if(l.attackTarget!=aggressor){
            ResetSlaiMesh(l);ResetSlaiPad(l);ResetSlaiNav(l);l.verticalApproach=false;
            l.pickupUntil=0;l.pickupStarted=0;l.pickupMotion=false;
            SetSlaiCombatTarget(l,aggressor,now);
        }
        // Real pressure is fresh evidence even when the shooter is behind a lip.
        l.lastGuardSeen=now;
    }
    // An optional coin/curiosity/idle decision must not erase a committed
    // map-link takeoff. Real threats still preempt on safe ground, while
    // senses continue to run even during the traversal.
    if(autonomousContext&&!guardDanger&&!threat&&!l.fleeing&&!l.swingClip&&!l.theftPhase&&
       StepSlaiPadExit(l,now,dt))return;
    if(autonomousContext&&!guardDanger&&!threat&&!l.fleeing&&!l.attackTarget&&!l.verticalReward&&!l.swingClip&&!l.theftPhase&&
       !(lightDefault&&l.lightExposure.level()>=2)&&!(l.hp*100<=SlaiMaxHP()*35&&l.seenHeals>0)){
        const float walkSpeed=c_sSlaiWalk;
        if(l.padOid>=0&&(l.padMode==0||(l.padMode==1&&l.following&&validPlayer)))
            if(TrySlaiPad(psw,l,l.padMode==1?&pp:nullptr,false,dt))return;
        if(l.meshChainActive&&(l.meshChainMode==0||(l.meshChainMode==1&&l.following&&validPlayer)))
            if(StepSlaiLinkTail(l,l.meshChainMode,false,walkSpeed,now,dt))return;
        if(l.meshJump&&(l.meshMode==0||(l.meshMode==1&&l.following&&validPlayer))){
            const int mode=l.meshMode;const glm::vec3 goal=mode==1?pp:l.meshThreat;
            if(StepSlaiMesh(l,goal,mode==1,false,false,false,walkSpeed,now,dt))return;
        }
    }
    const bool theftEligible=step->pxpFloor&&carm&&NPoEnabled(player)==1&&!FPcGuardMoves()&&
        !threat&&!guardDanger&&!l.fleeing&&!l.attackTarget&&!l.swingClip&&!l.prankActive&&l.hp*100>=SlaiMaxHP()*35&&
        !g_transition.fPending&&g_gamepause.c78==0;
    if(lightDefault&&!guardDanger&&l.lightExposure.level()>=2&&!l.fleeing&&!l.theftPhase&&!l.swingClip&&step->pxpFloor){
        CancelSlaiBinoculars(l);l.restUntil=0;
        if(StepSlaiLightAvoid(l,player,now,dt))return;
    }
    if(StepSlaiTheft(l,player,theftEligible&&!(lightDefault&&l.lightSample==1),now,dt))return;
    // StepSlaiTheft owns valid attempts and ends invalid manual orders.
    // Do not leave a manual order stuck in idle if an eligibility check fails.
    if(l.order==SlaiOrder::Pickpocket)FinishSlaiOrder(l,now,"no valid opportunity");
    if(daring&&!guardDanger&&!l.fleeing&&step->pxpFloor&&carm&&NPoEnabled(player)==1&&!FPcGuardMoves()&&
        !l.attackTarget&&l.hp*100>=SlaiMaxHP()*35&&g_gamepause.c78==0){
        // A playful single swing, never an ordinary combat target or a combo.
        STEP* pst=PstepFromLo(player);ACTOR* pa=PactorFromLo(player);
        const bool eligible=pst&&pst->pxpFloor&&pa&&pa->dmg.pcount&&*pa->dmg.pcount>1&&seen&&d<1100.f;
        if(l.prankActive){
            ASEGA* anim=l.swingClip?PasegaFindAseg(l.swingClip,a):nullptr;
            if(!eligible||!anim||FAsegaRetracted(anim)||now>=l.attackUntil){CancelSlaiSwing(l);l.prankNext=now+RandomRange(30,60);}
            else {
                FaceSlai(l,pp,dt);hold();l.state="daring-prank";
                if(!l.struck&&anim->t>=l.strikeAt){
                    l.struck=true;
                    const bool touch=d<=kSlaiStrikeRange&&SlaiClearLine(eye,pp);
                    CTMSG m; m.ploSender=l.plo;m.ploReceiver=player;m.grfFilter=0x200;m.nState=-1;
                    m.pos=pp;m.vec=glm::vec3(0.f);
                    l.prankEscapeUntil=now+12.f;
                    CancelSlaiSwing(l);
                    if(touch)FAcceptDamage(pa,&m);
                    return;
                }
                return;
            }
        }else if(eligible&&now>=l.prankNext&&!l.swingClip&&!l.attacks.empty()){
            if(l.prankDeadline<=0.f)l.prankDeadline=now+4.f;
            if(now>=l.prankDeadline){l.prankDeadline=0;l.prankNext=now+RandomRange(30,60);}
            else {
                const glm::vec3 v=pp-l.pos;
                const float angle=std::abs(std::remainder(std::atan2(v.y,v.x)-l.heading,6.2831853f));
                if(d<=kSlaiStartRange&&angle<0.45f&&StartSlaiSwing(l,now)){
                    l.prankActive=true;l.prankDeadline=0;l.restUntil=0;ResetSlaiMesh(l);CancelSlaiBinoculars(l);hold();l.state="daring-prank";return;
                }
                glm::vec3 q=l.pos;
                if(d>kSlaiStrikeRange&&SlaiCombatDirectGoal(l,pp,180.f,q)){
                    l.restUntil=0;CancelSlaiBinoculars(l);SlaiDrive(l,q,SlaiRunSpeed(),dt);PlaySlaiTravel(l,true,now,dt);l.state="daring-approach";return;
                }
                if(d<=kSlaiStartRange){FaceSlai(l,pp,dt);hold();return;}
                l.prankDeadline=0;l.prankNext=now+RandomRange(30,60);
            }
        }
    }else if(l.prankActive){CancelSlaiSwing(l);l.prankNext=now+RandomRange(30,60);}
    if(step->pxpFloor&&!l.fleeing)StepSlaiShop(l,now);
    // Combat persists through attack cooldowns; only an actual approach can translate the actor.
    if(!l.fleeing&&(l.order==SlaiOrder::Auto||l.order==SlaiOrder::Explore||l.order==SlaiOrder::Attack))
    {
        if(l.attackTarget&&!LiveGuard(l.attackTarget))AbandonSlaiCombat(l,now,false);
        const bool autonomous=l.order!=SlaiOrder::Attack;
        if(lovely&&l.attackTarget&&!(guardEngage&&l.attackTarget==aggressor)&&(!validPlayer||d>2000.f||Distance(PosAloCenter(static_cast<ALO*>(l.attackTarget)),pp)>1200.f))AbandonSlaiCombat(l,now,false);
        LO* defense=lovely&&validPlayer&&d<1700.f?NearbyGuard(l,now,&pp):nullptr;
        // A distant, opportunistic fight is not an emergency. If a visible
        // elevated reward becomes available, release that task at a safe
        // animation boundary. An active aggressor/defense always wins.
        if(autonomous&&!guardDanger&&!defense&&l.attackTarget&&!l.swingClip&&step->pxpFloor&&
           (!lovely||!validPlayer||d<1100.f)&&l.seenHighRewards>0&&
           Distance(eye,PosAloCenter(static_cast<ALO*>(l.attackTarget)))>650.f&&
           StepSlaiElevatedReward(l,now,dt,false,false)){
            AbandonSlaiCombat(l,now,false);
            if(l.roamUntil>now)l.roamUntil+=dt;
            return;
        }
        // Only protection of the player can initiate an optional fight before
        // loot. Self-defense was handled above, independently of this timer.
        if(!l.attackTarget&&now>=l.nextCombat&&!l.attacks.empty()&&defense&&
           slainet_ui::personalitySeeksGuard(mood,l.hp,SlaiMaxHP(),l.coins<slainet::walletMax||l.hp<SlaiMaxHP(),defense!=nullptr)){
            CancelSlaiVerticalReward(l,now);
            l.nextCombat=now+0.65f;SetSlaiCombatTarget(l,defense,now);
        }
        // A short reward detour can coexist with roaming/following. Preserve
        // social intent and the roam destination; replan movement on return.
        if(autonomous&&!guardDanger&&!l.attackTarget&&!defense&&step->pxpFloor&&!l.swingClip&&
           (!lovely||!validPlayer||d<1100.f)&&
           StepSlaiRewardActions(l,now,dt,false)){
            if(!l.pickupMotion){
                if(l.meshMode==0&&!l.meshRoute.empty()){l.roamGoal=l.meshRoute.back();l.roamUntil=now+6.f;l.roamCheckAt=now;l.roamClear=false;}
                CancelSlaiBinoculars(l);ResetSlaiPatrolPlan(l);ResetSlaiMesh(l);ResetSlaiPad(l);ResetSlaiNav(l);l.verticalApproach=false;l.pickupMotion=true;
            }
            if(l.roamUntil>now)l.roamUntil+=dt;
            return;
        }
        if(l.pickupMotion&&!l.attackTarget){
            CancelSlaiVerticalReward(l,now);
            l.pickupMotion=false;l.pickupUntil=0;l.pickupStarted=0;l.freeUntil=0;l.nextLocal=now;l.meshRetry=now;l.lastProgress=now;
            if(!l.following&&now<l.roamUntil&&Distance(l.pos,l.roamGoal)>80.f){
                NAVREGION* reg=PregionAt(l.pos,false);
                if(reg&&PregionAt(l.roamGoal,false)==reg&&SlaiMeshPath(l,reg,l.roamGoal,l.meshRoute)){
                    l.meshMode=0;l.meshJump=false;l.meshGeneration=NGenNav();l.meshSerial=NNavLinkSerial();
                    l.meshThreat=l.roamGoal;l.meshUntil=now+10.f;l.meshCheck=now;
                }
            }
        }
        if(!l.attackTarget&&now>=l.nextCombat&&!l.attacks.empty()&&
           (!autonomous||slainet_ui::personalitySeeksGuard(mood,l.hp,SlaiMaxHP(),l.coins<slainet::walletMax||l.hp<SlaiMaxHP(),defense!=nullptr))){
            l.nextCombat=now+0.65f;
            SetSlaiCombatTarget(l,lovely?defense:NearbyGuard(l,now),now);
        }
        if(l.attackTarget)
        {
            const glm::vec3 target=PosAloCenter(static_cast<ALO*>(l.attackTarget));const float dist=Distance(eye,target);
            const bool clear=SlaiClearLine(eye,target);if(clear)l.lastGuardSeen=now;
            if(dist>2500*s_slaiProfile.enemyScale()||now-l.lastGuardSeen>5.0f){
                if(guardDanger&&autonomous){
                    l.guardRetreatPos=target;l.guardRetreatUntil=now+5.f;
                    AbandonSlaiCombat(l,now,false);l.worldDecision="Threat out of reach / evade";hold();return;
                }
                AbandonSlaiCombat(l,now,false);
            }
            // Deliberate, bounded reward detours are not combat navigation failures.
            else if(autonomous&&step->pxpFloor&&!l.swingClip&&!l.meshChainActive&&!l.meshJump&&
                    (!lovely||!validPlayer||d<1100.f)&&(!guardDanger||l.hp*100<=SlaiMaxHP()*55)&&StepSlaiPickup(l,now,dt,guardDanger,false,dist)){
                if(!l.pickupMotion){ResetSlaiMesh(l);ResetSlaiNav(l);CancelSlaiBinoculars(l);l.pickupMotion=true;}
                l.combatProgress.deadline=now+5.f;l.combatGoalValid=false;l.combatProbe=now;
                return;
            }
            else if(l.combatProgress.expired(now,dist,PguardFromLo(l.attackTarget)->n33C)&&
                    !(l.padOid>=0&&l.padProgress.active&&now<l.padProgress.deadline&&now<l.padUntil)&&
                    !((l.meshMode==1||l.meshChainActive)&&l.meshProgress.active&&now<l.meshProgress.deadline&&
                      now<(l.meshChainActive?l.meshChainUntil:l.meshUntil))){
                // A failed fight is not permission to wander in front of an aggressor.
                if(guardDanger&&autonomous){
                    l.guardRetreatPos=target;l.guardRetreatUntil=now+6.f;AbandonSlaiCombat(l,now,true);
                    l.worldDecision="Combat route blocked / evade";hold();return;
                }
                AbandonSlaiCombat(l,now,true);
            }
            else
            {
                if(l.pickupMotion){l.pickupMotion=false;l.pickupUntil=0;l.pickupStarted=0;l.combatGoalValid=false;l.combatProbe=now;}
                // Keep follow/visit intent (especially Lovely), not its movement owner.
                CancelSlaiBinoculars(l);ResetSlaiPatrolPlan(l);l.restUntil=0;
                if(l.combatNavTarget!=l.attackTarget){
                    CancelSlaiVerticalReward(l,now);l.verticalApproach=false;
                    ResetSlaiPad(l);ResetSlaiMesh(l);l.meshRetry=now;l.nextVertical=now;l.combatNavTarget=l.attackTarget;
                    l.combatProbe=now;l.combatGoalValid=false;
                }
                const glm::vec3 v=target-l.pos;
                const float angle=std::abs(std::remainder(std::atan2(v.y,v.x)-l.heading,6.2831853f));
                const bool ready=clear&&dist<=kSlaiStartRange&&angle<0.45f&&step->pxpFloor;
                if(l.swingClip){
                    ASEGA* anim=PasegaFindAseg(l.swingClip,a);
                    const bool active=anim&&!FAsegaRetracted(anim)&&l.playing==l.swingClip;
                    const float clipTime=anim?anim->t:0.f;
                    const auto phase=SlaiSwingSample(active,step->pxpFloor!=nullptr,
                        l.struck,clipTime,l.strikeAt,now,l.attackUntil);
                    if(phase==SlaiSwingPhase::Cancel){CancelSlaiSwing(l);l.nextAttack=now+0.10f;}
                    else{
                        if(phase==SlaiSwingPhase::Strike){
                            l.struck=true;
                            if(FPrint())std::printf("Slai: swing ASEG %d contact at %.2f\n",l.swingClip->oid,anim->t);
                            LO* hitTarget=l.attackTarget;ASEG* hitClip=l.swingClip;
                            StrikeSlai(l);
                            // Contacts can synchronously interrupt the swing or remove a guard.
                            if(l.attackTarget!=hitTarget||l.swingClip!=hitClip||now<l.hurtUntil){hold();return;}
                            const bool owned=g_psw&&std::any_of(g_psw->aploAll.begin(),g_psw->aploAll.end(),[&](const auto& up){return up.get()==hitTarget;});
                            if(!owned||!LiveGuard(hitTarget)){AbandonSlaiCombat(l,now,false);hold();return;}
                        }
                        if(SlaiComboReady(l.struck,clipTime,l.swingComboAt)){
                            CancelSlaiSwing(l);l.nextAttack=now;
                        }else{
                            // Track a moving guard during wind-up. Ground checks prevent
                            // chasing through an obstacle or over a ledge during a swing.
                            glm::vec3 q=l.pos;
                            l.state="combat-swing";
                            if(!l.struck&&clear&&dist>145.f&&dist<=kSlaiStartRange+65.f&&
                               angle<0.65f&&SlaiCombatDirectGoal(l,target,65.f,q))SlaiDrive(l,q,300.f,dt);
                            else {FaceSlai(l,target,dt);hold();}
                            return;
                        }
                    }
                }
                if(ready&&now>=l.nextAttack&&!l.attacks.empty()){
                    ResetSlaiMesh(l);l.combatGoalValid=false;
                    if(StartSlaiSwing(l,now)){l.state="combat-swing";FaceSlai(l,target,dt);hold();return;}
                }
                // Close the distance at running speed; keep native routes across
                // updates instead of erasing them every combat frame.
                if(step->pxpFloor&&(dist>kSlaiStrikeRange||!clear)){
                    l.state="combat-approach";
                    if(now>=l.combatProbe||Distance(target,l.combatGoalTarget)>90.f){
                        l.combatProbe=now+0.18f;l.combatGoalTarget=target;
                        l.combatGoalValid=clear&&SlaiCombatDirectGoal(l,target,180.f,l.combatGoal);
                    }
                    const float speed=dist>350.f?SlaiRunSpeed():c_sSlaiWalk;
                    glm::vec3 guardFloor=target;
                    if(STEP* targetStep=PstepFromLo(l.attackTarget);targetStep&&targetStep->pxpFloor)guardFloor=SlaiFeet(l.attackTarget);
                    else if(!FDropOnGround(&guardFloor,65.f,-160.f,false))guardFloor=target-glm::vec3(0,0,65);
                    const bool otherFloor=std::abs(guardFloor.z-l.pos.z)>85.f;
                    if((otherFloor||l.verticalApproach||l.padOid>=0)&&StepSlaiElevationToward(l,guardFloor,speed,now,dt)){
                        l.state="combat-vertical";l.worldDecision="Reach enemy on other floor";return;
                    }
                    if(clear&&l.combatGoalValid&&Distance(l.pos,l.combatGoal)>12.f){
                        l.verticalApproach=false;
                        ResetSlaiMesh(l);SlaiDrive(l,l.combatGoal,speed,dt);PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);return;
                    }
                    if(StepSlaiLinkTail(l,1,false,speed,now,dt)||StepSlaiMesh(l,target-glm::vec3(0,0,65),true,false,false,true,speed,now,dt))return;
                    glm::vec3 q=l.pos;
                    if(LocalGoal(l,target,false,false,q)){SlaiDrive(l,q,c_sSlaiWalk,dt);PlaySlaiTravel(l,false,now,dt);return;}
                }
                l.state="combat-ready";FaceSlai(l,target,dt);hold();PlayClip(l,l.combatIdle?l.combatIdle:l.idle);return;
            }
        }
    }
    if(l.order==SlaiOrder::Attack){hold();return;}
    if(!l.fleeing&&guardDanger){
        // No valid combat route/target this frame. Make the next update evade
        // rather than falling through to a rest/roof/patrol choice.
        l.guardRetreatPos=l.guardThreatPos;l.guardRetreatUntil=std::max(l.guardRetreatUntil,now+3.f);
        l.worldDecision="Threat remains / seek cover";hold();return;
    }
    if(l.pickupMotion){l.pickupMotion=false;l.freeUntil=0;l.nextLocal=now;l.meshRetry=now;l.lastProgress=now;}
    l.pickupUntil=0;l.pickupStarted=0;
    const bool freeCuriosity=l.order==SlaiOrder::Auto&&!l.fleeing&&!scared&&!lovely&&step->pxpFloor&&
        !l.following&&!l.visiting&&!l.meshChainActive&&!l.meshJump&&!l.verticalApproach&&l.padOid<0&&!l.theftPhase&&!l.swingClip&&l.lightSample!=1;
    if(freeCuriosity){
        if(l.curiosityUntil>0){
            CancelSlaiBinoculars(l);l.restUntil=0;ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);
            if(StepSlaiStimulus(l,now,dt)){if(l.roamUntil>now)l.roamUntil+=dt;return;}
        }
    } // Perceived events survive busy states until their own expiry.
    // A visit is scheduled once, not rolled every frame. Travel and stay have distinct deadlines.
    if(lovely&&!l.fleeing&&validPlayer){
        l.visiting=false;
        if(!l.following){l.following=true;l.followHolding=false;l.holdUntil=0;l.freeUntil=0;l.nextLocal=now;l.lastProgress=now;l.progressPos=l.pos;}
    }else if(l.order==SlaiOrder::Auto&&!l.fleeing&&validPlayer&&!scared)
    {
        if(l.visiting&&((l.visitEnd>0&&now>=l.visitEnd)||
            (l.visitEnd==0&&now>=l.visitDeadline)||d>c_sSlaiVisitRange))
        {
            ResetSocial(l,now,true);
            l.nextRest=now+SlaiExploreTime();
            std::printf("Slai: visit ended\n");
        }
        if(!l.visiting&&!l.following&&now>=l.nextVisit)
        {
            l.nextVisit=now+RandomRange(60,120);
            // Nearby encounters use curiosity, not a second independent roll.
            if(d>c_sSlaiDetect&&d<=c_sSlaiVisitRange&&now>=l.socialCooldown&&
                now>=l.nextCuriosity&&RandomRange(0,1)<c_gSlaiVisitChance)
            {
                l.visiting=true;l.followHolding=false;l.holdUntil=0;l.followDeadline=0;
                l.visitDeadline=now+30;l.visitEnd=0;l.freeUntil=0;l.nextLocal=now;
                l.lastProgress=now;l.progressPos=l.pos;
                std::printf("Slai: spontaneous visit started\n");
            }
        }
        if(seen)l.lastPlayerSeen=now;
        const bool tracking=seen||(l.following&&d<=c_sSlaiDetect&&now-l.lastPlayerSeen<=2.0f);
        const bool wants=l.visiting||StepSlaiCuriosity(l,now,carm&&seen,carm&&tracking);
        if(wants&&!l.following)
        {
            l.following=true;l.followHolding=false;l.holdUntil=0;l.freeUntil=0;l.nextLocal=now;
            l.lastProgress=now;l.progressPos=l.pos;
        }
        else if(!wants&&l.following)
        {
            l.following=false;l.followHolding=false;l.holdUntil=0;l.freeUntil=0;l.nextLocal=now;
            l.verticalApproach=false;l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
            l.nextRest=now+SlaiExploreTime();
        }
    }
    const bool follow=validPlayer&&!l.fleeing&&l.following;
    const bool interested=follow||l.fleeing;
    if(interested){CancelSlaiBinoculars(l);ResetSlaiPatrolPlan(l);l.roamUntil=0;}
    else SampleSlaiRoam(l,now);
    float speed=interested?c_sSlaiWalk:SlaiExploreSpeed(l,now);bool move=true;
    if(interested)
    {
        if(l.restUntil>0){l.restUntil=0;l.nextRest=now+SlaiExploreTime();}
        if(l.fleeing)speed=l.run?SlaiRunSpeed():c_sSlaiWalk;
        else
        {
            const float stop=lovely?220.f:l.visiting?c_sSlaiVisitStop:c_sSlaiFollowStop;
            const float resume=lovely?370.f:l.visiting?c_sSlaiVisitResume:c_sSlaiFollowResume;
            // For visits, require sight before declaring arrival; don't wait behind a wall.
            if(!l.followHolding&&d<=stop&&std::abs(pp.z-l.pos.z-65.f)<=125.f&&(!l.visiting||seen))
            {
                l.followHolding=true;l.holdUntil=now+2;l.freeUntil=0;l.nextLocal=now;
                if(l.visiting&&l.visitEnd==0)l.visitEnd=now+RandomRange(10,20);
            }
            if(l.followHolding&&now>=l.holdUntil&&(d>=resume||std::abs(pp.z-l.pos.z-65.f)>125.f))
            {
                l.followHolding=false;l.freeUntil=0;l.nextLocal=now;
                l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
            }
            if(l.followHolding){move=false;if(seen)FaceSlai(l,pp,dt);}
            else speed=std::clamp((d-stop)*1.4f,90.0f,(d-stop>450.f&&l.run)?SlaiRunSpeed():c_sSlaiWalk);
        }
        glm::vec3 f(0),b(0);bool vf=SamplePath(c,l.s+180,f),vb=SamplePath(c,l.s-180,b);
        if(now>=l.nextDirection)
        {
            if(vf&&vb)
            {
                float df=Distance(f,pp),db=Distance(b,pp);
                if(std::abs(df-db)>70)l.dir=l.fleeing?(df>db?1:-1):(df<db?1:-1);
            }
            else if(vf!=vb)l.dir=vf?1:-1;
            l.nextDirection=now+1.5f;
        }
    }
    else
    {
        if(!l.meshChainActive&&!l.meshJump&&l.padOid<0&&now>=l.nextRest&&now>=l.restUntil){
            CancelSlaiBinoculars(l);
            l.restUntil=now+SlaiRestTime();l.nextRest=l.restUntil+SlaiExploreTime();
            l.restClip=l.idles.empty()?l.idle:l.idles[std::uniform_int_distribution<size_t>(0,l.idles.size()-1)(s_rng)];
            // A single roll per existing rest; never extend a rest or interrupt movement.
            if(step->pxpFloor && l.binocularIn && l.binocularOut &&
                l.restUntil-now>=ClipTime(l.binocularIn,1.f)+ClipTime(l.binocularOut,0.5f)+0.25f && RandomRange(0,1)<0.15f){
                l.binocularPhase=1;l.binocularUntil=now+ClipTime(l.binocularIn,1.f);
                RestartClip(l,l.binocularIn);
            }
        }
        if(now<l.restUntil){l.roamUntil=0;ResetSlaiMesh(l);ResetSlaiPatrolPlan(l);l.verticalApproach=false;l.state="rest";hold();
            if(!step->pxpFloor)CancelSlaiBinoculars(l);
            if(!StepSlaiBinoculars(l,now))PlayClip(l,l.restClip);
            l.lastProgress=now;l.walkSampleAt=0;return;}
        CancelSlaiBinoculars(l);
    }
    if(!move){ResetSlaiMesh(l);l.verticalApproach=false;l.state=l.visiting?"visit-rest":"observe";hold();l.actualSpeed=0;PlaySlai(l,false);l.lastProgress=now;l.progressPos=l.pos;return;}
    if(l.fleeing){
        // Measure actual progress against the previous frame's movement command,
        // not a new waypoint selected since the sample began.
        if(l.fleeSampleAt<=0.f||now-l.fleeSampleAt>0.20f){
            l.fleePreviousPos=l.pos;l.fleeWindowAt=now;l.fleeUseful=0;l.fleeTravel=0;
            l.lastProgress=now;
        }else if(l.hasCommandedGoal){
            const glm::vec2 delta(l.pos-l.fleePreviousPos), target(l.commandedGoal-l.fleePreviousPos);
            const float n=glm::length(target);
            if(n>1.f){l.fleeUseful+=std::clamp(glm::dot(delta,target/n),-n,n);l.fleeTravel+=glm::length(delta);}
        }
        l.fleePreviousPos=l.pos;l.fleeSampleAt=now;
        if(now-l.fleeWindowAt>=0.25f){
            if(SlaiUsefulTravel(l.fleeUseful,l.fleeTravel,true))l.lastProgress=now;
            l.fleeWindowAt=now;l.fleeUseful=0;l.fleeTravel=0;
        }
        l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;
    }else{
        if(l.walkSampleAt<=0.f||now-l.walkSampleAt>0.20f||!l.hasCommandedGoal){
            l.walkWindowAt=now;l.walkUseful=0;l.walkTravel=0;
            // Do not clear the stuck timer merely because a planner held position.
            if(now-l.walkSampleAt>0.20f)l.lastProgress=now;
        }else{
            const glm::vec2 delta(l.pos-l.walkPrevious),target(l.commandedGoal-l.walkPrevious);
            const float n=glm::length(target);
            if(n>1.f){l.walkUseful+=std::clamp(glm::dot(delta,target/n),-n,n);l.walkTravel+=glm::length(delta);}
        }
        l.walkPrevious=l.pos;l.walkSampleAt=now;
        if(now-l.walkWindowAt>=0.35f){
            if(SlaiUsefulTravel(l.walkUseful,l.walkTravel,false))l.lastProgress=now;
            l.walkWindowAt=now;l.walkUseful=0;l.walkTravel=0;
        }
        l.progressPos=l.pos;
    }
    const bool stuck=now-l.lastProgress>(l.fleeing?0.55f:0.85f), old=now-l.routeSince>30.0f;
    if(l.fleeing&&stuck&&l.hasCommandedGoal){
        const glm::vec2 dir(l.commandedGoal-l.pos);const float n=glm::length(dir);
        if(n>1.f){l.fleeBlockedDir=dir/n;l.fleeBlockedOrigin=l.pos;l.fleeBlockedUntil=now+2.5f;}
        RememberSlaiFailure(l,l.commandedGoal,false,now);
        l.freeUntil=0;l.nextLocal=now;l.fleeLegCheck=0;
    }
    l.state=l.fleeing?"flee":l.visiting?"visit":follow?"follow":"explore";
    // Use the current destination rather than an occasional random roof jump.
    glm::vec3 verticalGoal=interested?pp:l.pos+glm::vec3(std::cos(l.heading)*500.f,std::sin(l.heading)*500.f,0);
    if(!interested){
        if(l.meshMode==0&&!l.meshRoute.empty())verticalGoal=l.meshRoute.back();
        else if(now<l.roamUntil)verticalGoal=l.roamGoal;
    }
    if(l.verticalApproach&&!interested&&!l.verticalAway)verticalGoal=l.verticalIntent;
    if(l.padOid>=0&&TrySlaiPad(psw,l,interested?&pp:nullptr,l.fleeing,dt))return;
    if(l.fleeing&&step->pxpFloor){
        // Re-evaluate only on a material change in the pursuer's position.
        // Do not thrash routes every frame; preserve committed vertical links.
        if(now>=l.nextEscapeReview){
            l.nextEscapeReview=now+0.25f;
            if(Distance(pp,l.escapeThreatSample)>250.f){
                l.escapeThreatSample=pp;
                if(!l.meshJump&&!l.meshChainActive&&!l.verticalApproach){
                    const glm::vec3 q=l.meshMode==2&&!l.meshRoute.empty()?l.meshRoute.back():!l.navRoute.empty()?l.navRoute.back():l.freeGoal;
                    if(Distance(q,pp)<Distance(l.pos,pp)+25.f){
                        ResetSlaiMesh(l);ResetSlaiNav(l);l.freeUntil=0;l.nextLocal=now;l.meshRetry=now;l.fleeLegCheck=0;
                    }
                }
            }
        }
        if(TrySlaiEscapeSurface(l,pp,now,dt))return;
    }
    if(StepSlaiLinkTail(l,l.fleeing?2:interested?1:0,stuck,speed,now,dt))return;
    // Vertical links are now considered by the ordinary mesh planner at each
    // route boundary. Descend from non-mesh surfaces or if a roof visit ended.
    if(stuck&&l.meshMode>=0){
        if(!l.meshRoute.empty())RememberSlaiFailure(l,l.meshRoute.front(),false,now);
        ResetSlaiMesh(l);l.meshRetry=now;
    }
    // Intentional vertical exploration is independent of route completion,
    // patrol presence, being stuck, or the current NAVREGION.
    if(!interested&&TrySlaiContextExplore(l,verticalGoal,speed,now,dt))return;
    const bool descentDue=!l.fleeing&&!interested&&l.meshMode<0&&now>=l.nextDescent&&
        ((l.roofVisitUntil>0.f&&now>=l.roofVisitUntil)||!PregionAt(l.pos,false));
    if((stuck||descentDue)&&TrySlaiDescent(l,interested?pp:verticalGoal,interested,speed,now,dt))return;
    // Prefer the authored navmesh before the synthetic graph or speculative climbing.
    const bool requestMesh=stuck||(!interested&&(now>=l.roamUntil||Distance(l.pos,l.roamGoal)<140.f||now>=l.nextRoofExplore))||
        (follow&&!l.verticalApproach&&now>=l.meshRetry&&Distance(l.pos,pp)<1200.f&&!GroundConnection(l.pos,verticalGoal));
    if(!l.fleeing&&!l.verticalApproach&&StepSlaiMesh(l,interested?pp:verticalGoal,interested,false,stuck,requestMesh,speed,now,dt))return;
    // Roam freely when no native route is available; patrols are a fallback.
    if(!interested&&!l.verticalApproach&&StepSlaiRoamLocal(l,stuck,now,dt)){
        ResetSlaiPatrolPlan(l);return;
    }
    // Keep the existing water and patrol fallback when free navigation fails.
    if(!interested&&!l.verticalApproach&&l.patrolNodes.empty()&&!l.patrolTarget&&TrySlaiPatrolWater(l,c,now))return;
    if(!interested&&!l.verticalApproach){
        if(StepSlaiPatrolPlan(psw,l,stuck,stuck,now,dt))return;
        c=PcrvFromLo(l.path);if(c&&c->as.size()<2)c=nullptr;
    }
    const bool recover=stuck&&now>=l.nextRecovery&&l.navNodes.empty()&&l.navRoute.empty()&&!l.verticalApproach;
    if(recover){
        if(l.hasCommandedGoal)RememberSlaiFailure(l,l.commandedGoal,false,now);
        l.hasCommandedGoal=false;
        l.blockedPos=l.pos;l.blockedUntil=now+18;l.freeUntil=0;l.nextLocal=0;l.nextRecovery=now+1.0f;
    }
    if(l.fleeing){
        // Finish a committed jump approach before considering another ground leg.
        if(l.verticalApproach&&l.verticalAway){
            if(stuck||now>=l.verticalUntil){
                RememberSlaiFailure(l,l.verticalTo,true,now);l.verticalApproach=false;l.nextVertical=now+1.5f;
            }else if(StepSlaiVertical(l,pp,true,now,dt))return;
        }
        // Escape is a reactive ground-first task, not an exploration/roof search.
        bool blockedAhead=false;const glm::vec3 blockedGoal=l.freeGoal;
        const float remaining=glm::length(glm::vec2(l.freeGoal-l.pos));
        const bool activeFree=now<l.freeUntil&&remaining>65.f;
        if(activeFree&&now>=l.fleeLegCheck){
            l.fleeLegCheck=now+0.12f;
            l.fleeLegClear=SlaiFleeLookahead(l.pos,l.freeGoal);
            if(!l.fleeLegClear){blockedAhead=true;RememberSlaiFailure(l,l.freeGoal,false,now);l.nextLocal=now;l.freeUntil=0;}
        }
        const bool validFree=activeFree&&l.fleeLegClear&&!SlaiFailedGoalNear(l,l.freeGoal,false,now);
        auto runTo=[&](const glm::vec3& q){
            l.verticalApproach=false;SlaiDrive(l,q,speed,dt);
            PlaySlaiTravel(l,true,now,dt);l.state="flee-ground";
        };
        if(l.meshMode==2&&StepSlaiMesh(l,pp,true,true,stuck,false,speed,now,dt))return;
        if(!l.navRoute.empty()&&StepSlaiDetour(l,pp,stuck,now,dt))return;
        if(validFree&&!stuck){
            // Begin choosing the next leg with 300 units remaining. Continue the
            // old leg if no safe extension is available; do not stop to plan.
            if(remaining<=c_sSlaiFleeReserve&&now>=l.nextLocal){
                l.nextLocal=now+0.25f;glm::vec3 next(0);
                if(SlaiLongFleeGoal(l,pp,next,true)){
                    l.freeGoal=next;l.freeUntil=now+SlaiFleeLegTime(glm::length(glm::vec2(next-l.pos)));
                    l.fleeLegClear=true;l.fleeLegCheck=now+0.12f;
                }else if(PrepareSlaiFleeJump(l,l.freeGoal,pp,now)){
                    ResetSlaiNav(l);
                    if(StepSlaiVertical(l,pp,true,now,dt))return;
                    l.nextLocal=now; // a failed revalidation must not stop the runner
                }
            }
            ResetSlaiNav(l);runTo(l.freeGoal);return;
        }
        glm::vec3 candidate(0);
        const bool canProbe=now>=l.nextLocal||(!validFree&&l.freeUntil>0.f);
        bool found=false;
        if(canProbe){
            l.nextLocal=now+0.18f;l.freeUntil=0;
            found=LocalGoal(l,pp,true,false,candidate);
            // A long clear ground alternative wins. When only a short detour
            // is available, try the predicted obstacle crossing first.
            if(blockedAhead&&(!found||glm::length(glm::vec2(candidate-l.pos))<=260.f)&&
               PrepareSlaiFleeJump(l,blockedGoal,pp,now)){
                ResetSlaiNav(l);ResetSlaiMesh(l);
                if(StepSlaiVertical(l,pp,true,now,dt))return;
            }
            if(found&&Distance(candidate,pp)>Distance(l.pos,pp)+25.f){
                ResetSlaiNav(l);l.freeGoal=candidate;l.freeUntil=now+SlaiFleeLegTime(glm::length(glm::vec2(candidate-l.pos)));l.fleeLegClear=true;l.fleeLegCheck=now+0.12f;
                if(stuck){l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;}
                runTo(candidate);return;
            }
        }
        if((stuck||!found)&&!l.verticalApproach&&StepSlaiMesh(l,pp,true,true,stuck,true,speed,now,dt))return;
        if(!found&&stuck&&StepSlaiVertical(l,pp,true,now,dt))return;
        // A lateral or backwards ground move is preferable to standing still to plan.
        if(found){l.freeGoal=candidate;l.freeUntil=now+SlaiFleeLegTime(glm::length(glm::vec2(candidate-l.pos)));l.fleeLegClear=true;l.fleeLegCheck=now+0.12f;
            if(stuck){l.lastProgress=now;l.progressPos=l.pos;l.nextProgressCheck=now+0.5f;}
            runTo(candidate);return;}
        if(validFree){runTo(l.freeGoal);return;}
        if(StepSlaiDetour(l,pp,stuck,now,dt))return;
        if((stuck||l.verticalApproach)&&StepSlaiVertical(l,pp,true,now,dt))return;
        hold();PlaySlai(l,false);l.state="flee-blocked";return;
    }
    if(follow&&!l.verticalApproach&&std::abs(pp.z-l.pos.z-65.f)>125.f&&TrySlaiPad(psw,l,&pp,false,dt))return;
    if(l.verticalApproach||((stuck||(follow&&std::abs(pp.z-l.pos.z-65.f)>125.f))&&l.navNodes.empty()&&l.navRoute.empty()))
        if(StepSlaiVertical(l,verticalGoal,l.fleeing,now,dt))return;
    if(recover){
        if(TrySlaiPad(psw,l,interested?&pp:nullptr,l.fleeing,dt))return;
        if(StepSlaiVertical(l,verticalGoal,l.fleeing,now,dt))return;
    }
    // Follow/flee in the world, not merely along a path. Keep waypoints long enough to make progress.
    const bool freeMove=interested||!c||stuck||now<l.freeUntil;
    if(freeMove)
    {
        // Keep a valid waypoint until it is reached or its short lease expires.
        if((interested||!c||stuck)&&(now>=l.nextLocal)&&
            (now>=l.freeUntil||Distance(l.pos,l.freeGoal)<40||!GroundConnection(l.pos,l.freeGoal)||SlaiFailedGoalNear(l,l.freeGoal,false,now)))
        {
            l.nextLocal=now+0.6f;
            if(LocalGoal(l,pp,l.fleeing,!interested,l.freeGoal))l.freeUntil=now+1.5f;
            else l.freeUntil=0;
        }
        if(now<l.freeUntil&&GroundConnection(l.pos,l.freeGoal)&&!SlaiFailedGoalNear(l,l.freeGoal,false,now))
        {
            SlaiDrive(l,l.freeGoal,speed,dt);
            PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);
            return;
        }
        if(TrySlaiPad(psw,l,interested?&pp:nullptr,l.fleeing,dt))return;
        if(StepSlaiVertical(l,verticalGoal,l.fleeing,now,dt))return;
    }
    if((old||!c)&&!interested&&TrySlaiPad(psw,l,nullptr,false,dt))return;
    if(!c){
        if(now>=l.nextSwitch){
            l.nextSwitch=now+0.5f;
            if(SwitchPath(psw,l,l.fleeing?&pp:nullptr,true)){c=PcrvFromLo(l.path);l.nextSwitch=now+3.f;}
        }
        if(!c){hold();PlaySlai(l,false);return;}
    }
    const float look=std::clamp(speed*0.20f,55.0f,115.0f);
    glm::vec3 goal(0);
    auto findGoal=[&]{
        for(float distance:{look,look*0.5f,25.0f})
            if(SlaiPatrolSample(c,l.s+l.dir*distance,goal)&&glm::length(glm::vec2(goal-l.pos))>12&&GroundConnection(l.pos,goal)&&(now>=l.blockedUntil||Distance(goal,l.blockedPos)>100)&&!SlaiFailedGoalNear(l,goal,false,now))return true;
        return false;
    };
    bool ok=findGoal();
    bool switched=false;
    if(now>=l.nextSwitch&&(!ok||stuck||old||l.fleeing)){
        l.nextSwitch=now+0.5f;
        if(SwitchPath(psw,l,l.fleeing?&pp:nullptr,old||stuck||!ok)){
            c=PcrvFromLo(l.path);ok=findGoal();switched=ok;l.nextSwitch=now+3.f;
        }
    }
    if(!ok||(stuck&&!switched)){
        if(StepSlaiVertical(l,verticalGoal,l.fleeing,now,dt))return;
        if(now>=l.nextReverse){l.dir=-l.dir;l.nextReverse=now+1.5f;l.nextDirection=now+2.0f;ok=findGoal();}
    }
    if(!ok){hold();PlaySlai(l,false);return;}
    SlaiDrive(l,goal,speed,dt);
    PlaySlaiTravel(l,speed>c_sSlaiWalk,now,dt);
}

// after the world's load, before its start: each guest's copy made (started with the world's own objects) and placed
void OnLoaded(SW* psw)
{
    SaveSlaiMemory();s_slaiMemory=slainet_memory::Memory{};s_slaiMemorySaveAt=0;
    // Previous world may already be destroyed: never touch its actor transforms.
    for(LIVE& l:s_alive)if(l.k2Active&&l.k2.pasega)ReleaseAsega(l.k2.pasega);
    s_alive.clear();
    s_slaiStimuli.clear();
    s_pendingSlai.clear();
    s_spawningSlai = nullptr;
    s_readyPlayer = nullptr;
    s_readyAt = 0;
    if (!psw) return;
    s_serial = psw->serial;
    const std::string world = WorldNameOf(g_transition.iwrecCur);
    const auto guests = GuestsOf(world);
    for (const cane::mods::Guest* pg : guests)
    {
        if (WantsSlai(*pg)) {
            LoadSlaiProfile();s_slaiMemory.open(slainet_memory::mapPath(s_slaiProfilePath,g_transition.iwrecCur,world));s_slaiWorldGuest=*pg;
            if(pg->world!=world){s_slaiWorldGuest.patrol=-1;} // foreign coordinates/paths never reused
            s_pendingSlai.push_back(&s_slaiWorldGuest);continue;
        }
        const int iwrec = IwrecFrom(*pg);
        if (iwrec < 0)
        {
            std::fprintf(stderr, "mods: guest %s of %s: no level \"%s\"\n", pg->id.c_str(), world.c_str(), pg->from.c_str());
            continue;
        }
        if (PckwsKeptWorld(iwrec) != PCKWS_Ready)
        {
            std::fprintf(stderr, "mods: guest %s of %s: %s did not load\n", pg->id.c_str(), world.c_str(), pg->from.c_str());
            continue;
        }
        LO* ptmpl = PloKeptFind(iwrec, pg->object, 0);
        if (!ptmpl)
        {
            std::fprintf(stderr, "mods: guest %s of %s: %s has no object %d\n", pg->id.c_str(), world.c_str(), pg->from.c_str(), pg->object);
            continue;
        }
        LO* plo = PloPcCloneIntoWorld(psw, ptmpl, true);
        if (!plo) continue;
        s_alive.push_back({pg, plo});
        s_alive.back().fSlai = IsSlai(*pg, plo);
        std::printf("mods: guest %s in %s: %s's object %d (cid 0x%X) at %.0f %.0f %.0f\n", pg->id.c_str(), world.c_str(), pg->from.c_str(), pg->object,
                    plo->Cid(), pg->at[0], pg->at[1], pg->at[2]);
    }
}

// Use the exact rest-pose skin matrices captured by the kept-world loader.
// Never leave a skin pointed at a kept-world bone or at the original player.
void RestoreSlaiSkin(SW* psw,LO* root)
{
    std::unordered_map<const XF*,const XF*> map;
    std::vector<ALO*> parts;
    for(const auto& up:psw->aploAll)
    {
        LO* o=up.get();if(!o||PloModSlaiNamespace(o)!=root||!o->ploCloneOf||!FCidDerivedFrom(o->Cid(),0x30))continue;
        auto* dst=static_cast<ALO*>(o);const auto* src=static_cast<const ALO*>(o->ploCloneOf);parts.push_back(dst);
        for(size_t i=0;i<src->axf.size()&&i<dst->axf.size();++i)map[src->axf[i].get()]=dst->axf[i].get();
    }
    size_t count=0,missing=0;
    for(ALO* dst:parts)
    {
        const auto* src=static_cast<const ALO*>(dst->ploCloneOf);
        const auto* original=PaabindKept(src);if(!original)continue;
        auto copy=*original;
        bool complete=true;
        for(auto& group:copy)for(auto& b:group)if(b.pxfBone)
        {
            auto it=map.find(b.pxfBone);
            if(it==map.end()){complete=false;++missing;}else {b.pxfBone=it->second;++count;}
        }
        if(complete)SetAloBoneBindings(dst,copy); // leave the namespace-checked default if incomplete
    }
    std::printf("Slai: original skin bindings mapped %zu, missing %zu\n",count,missing);
}

void StartSlaiGuest(SW* psw, LIVE& l)
{
    if (l.plo->fRemoved || !l.plo->fInWorld) AddLo(psw, l.plo);
    SetLoSt(psw, l.plo, 1);
    ALO* palo = static_cast<ALO*>(l.plo);
    RestoreSlaiSkin(psw,l.plo);
    const SOST* authored=l.plo->ploCloneOf ? Psost(static_cast<ALO*>(l.plo->ploCloneOf)) : nullptr;
    const glm::vec3 gravity=authored && authored->dvGravity.z < -1 ? authored->dvGravity : glm::vec3(0,0,-1750.0f);
    if (STEP* st=PstepFromLo(l.plo))
    {
        st->fNoContacts=0;st->nMotion=0;st->vecVel=glm::vec3(0);
        if(st->isoeCustom<0||size_t(st->isoeCustom)>=palo->asoe.size()) { LoadStepPhysBase(palo); PostLoadStepPhys(palo); }
        if(st->isoeCustom>=0&&size_t(st->isoeCustom)<palo->asoe.size())SetSoeOn(palo,&palo->asoe[st->isoeCustom]);
    }
    if(XF* x=PxfPos(palo))SetXfMode(palo,x,1);
    if(XF* x=PxfRot(palo))SetXfMode(palo,x,1);
    SetAloCnstrLin(palo,0); // free translation including gravity
    SetAloCnstrAng(palo,4); // yaw only: no uncontrolled tumbling
    SetAloGravity(palo,gravity);
    const int iwrec = IwrecFrom(*l.pg);
    l.walk = dynamic_cast<ASEG*>(PloKeptFind(iwrec, 277, 0x6D));
    l.idle = dynamic_cast<ASEG*>(PloKeptFind(iwrec, 4576, 0x6D));
    auto clip = [&](int oid) { return dynamic_cast<ASEG*>(PloKeptFind(iwrec, oid, 0x6D)); };
    l.run=clip(126); l.jumpClip=clip(152); l.doubleJumpClip=clip(160); l.hurt=clip(222); l.shock=clip(223); l.defeat=clip(231);
    l.waterClip=clip(225);l.binocularIn=clip(235);l.binocularOut=clip(236);
    // Explicit asset ID identified in-game by the mod author. Use only 642,
    // and require the native take event before allowing a coin transfer.
    l.theftClip=nullptr;l.theftTakeTime=0.f;l.theftDuration=0.f;
    l.theftClipStatus="ASEG 642 missing";
    auto useTheftClip=[&](ASEG* candidate){
        if(!candidate)return false;
        l.theftClipStatus="ASEG 642: invalid duration/event";
        const ASEGD* data=PasegdOf(candidate);
        if(!data||!std::isfinite(data->tMax)||data->tMax<=0.f||data->tMax>5.f)return false;
        float take=0.f;
        for(const auto& events:data->aaev)for(const auto& ev:events)
            if(ev.kind==11&&ev.an[0]==0x167&&std::isfinite(ev.t)&&ev.t>0.f&&ev.t<data->tMax&&(take==0.f||ev.t<take))take=ev.t;
        if(take<=0.f){l.theftClipStatus="ASEG 642: no take event";return false;}
        l.theftClip=candidate;l.theftTakeTime=take;l.theftDuration=data->tMax;
        l.theftClipStatus="ASEG 642: Ready";return true;
    };
    // Same kept-world resolver used for walk/run/attack. A clone's local
    // resource can have its own instance ID; also check its source OID.
    if(!useTheftClip(clip(642))){
        for(const auto& obj:psw->aploAll){
            LO* o=obj.get();if(!o||PloModSlaiNamespace(o)!=l.plo)continue;
            if(o->oid!=642&&(!o->ploCloneOf||o->ploCloneOf->oid!=642))continue;
            if(useTheftClip(dynamic_cast<ASEG*>(o)))break;
        }
    }
    std::printf("Slai: pickpocket %s (resolved OID %d) take %.3f duration %.3f\n",l.theftClipStatus,l.theftClip?l.theftClip->oid:-1,l.theftTakeTime,l.theftDuration);
    // Inventory only: special traversal requires attachment/physics controllers.
    if(std::getenv("SLY2N_SLAICLIPS")){
        for(int oid:{172,174,189,171,257,260,149,154,147,158,146,4566,152,153,161,160,225,222,235,236})
            std::printf("Slai: ASEG %d %s\n",oid,clip(oid)?"found":"missing");
    }
    // Native resolver checks the three K2 event markers. Never play an unverified guard clip on Sly.
    l.nativeJumpTiming=nullptr;
    for(ASEG* candidate:{l.jumpClip,l.doubleJumpClip})if(candidate){
        const KIND2* k=Pk2ResolveAlo(palo,candidate);
        const bool valid=k&&std::isfinite(k->dt14)&&k->t22<k->t23&&k->t23<k->t24&&k->dt14>=0.25f&&k->dt14<=2.f;
        std::printf("Slai: ASEG %d native K2 markers %s\n",candidate->oid,valid?"compatible":"missing/invalid");
        if(valid&&candidate==l.jumpClip)l.nativeJumpTiming=k;
    }
    l.combatIdle=clip(5568); l.combatWalk=clip(129);
    for(int oid : {4576,4560,5543,5546,5552,5539}) if(auto* a=clip(oid)) l.idles.push_back(a);
    l.attacks.clear();l.swingClip=nullptr;l.lastSwingOid=-1;
    for(int oid : {291,290,288,287}) {
        if(auto* a=clip(oid)) { l.attacks.push_back(a);if(FPrint())std::printf("Slai: cane ASEG %d loaded\n",oid); }
        else std::fprintf(stderr,"Slai: cane ASEG %d missing\n",oid);
    }
    LoadSlaiProfile();l.coins=s_slaiProfile.coins;l.hp=s_slaiProfile.hp>0?s_slaiProfile.hp:SlaiMaxHP();
    SyncSlaiProfile(l);
    if (ACTOR* pa=PactorFromLo(l.plo)) { SetDmgCapacity(pa,SlaiMaxHP()); SetDmgCounter(pa,&l.hp); }
    // The automatic guest uses a nearby patrol, never the manifest's dummy origin.
    STEP* step = PstepFromLo(l.plo);
    l.pos = SlaiFeet(l.plo);
    l.heading = step ? step->radHeading : glm::radians(l.pg->heading);
    l.fPosition = true;
    l.nextSearch = g_clock.t;
    std::printf("Slai: independent guest; walk %d idle %d\n", l.walk ? l.walk->oid : -1, l.idle ? l.idle->oid : -1);
    if (!l.walk) std::fprintf(stderr, "Slai: missing ASEG 277 in source world; stays idle\n");
    std::printf("Slai: root collision shapes %zu, IK pairs %zu, floor mesh %d, gravity %.1f\n",palo->asoe.size(),palo->apair.size(),step?step->isoeCustom:-1,Psost(palo)?Psost(palo)->dvGravity.z:0.0f);
    PlaySlai(l, false);SlaiCaneOff(l);
}

// A player template carries mission script frames and object aliases. Keep only the isolated copy
// in a private namespace and register it BEFORE its native startup.
void PrepareSlaiCopy(SW* psw, LO* root, const std::vector<LO*>& objects)
{
    s_alive.push_back({s_spawningSlai, root});
    s_alive.back().fSlai = true;
    std::unordered_map<const XF*,XF*> xfmap;
    for (LO* obj : objects)
    {
        obj->ploNsRow = root;
        obj->pframe.reset();
        obj->psidebag.reset();
        if (!obj->ploCloneOf || !FCidDerivedFrom(obj->Cid(),0x30)) continue;
        const auto* src=static_cast<const ALO*>(obj->ploCloneOf);
        auto* dst=static_cast<ALO*>(obj);
        if(obj==root) FCopyKeptStep(dst,src);
        for (size_t i=0;i<src->axf.size() && i<dst->axf.size();++i)
            xfmap[src->axf[i].get()]=dst->axf[i].get();
    }
    auto remap=[&](XF* p)->XF* {
        auto it=xfmap.find(p); return it==xfmap.end()?p:it->second;
    };
    for (LO* obj : objects)
    {
        if (!obj->ploCloneOf || !FCidDerivedFrom(obj->Cid(),0x30)) continue;
        const auto* src=static_cast<const ALO*>(obj->ploCloneOf);
        auto* dst=static_cast<ALO*>(obj);
        for (auto& xf:dst->axf) { xf->pxfRef=remap(xf->pxfRef); xf->pxfOrigin=remap(xf->pxfOrigin); }
        for (auto& xf:dst->apxfRef) xf=remap(xf);
        for (auto& part:dst->apartxf) part.second=remap(part.second);
        for (auto& soe:dst->asoe) soe.pxf=remap(soe.pxf);
        for (auto& link:dst->alink) { link.pxf=remap(link.pxf); link.pxfTarget=remap(link.pxfTarget); }
        for (auto& chain:dst->achain) for (auto& e:chain.ae) e.pxf=remap(e.pxf);
        // CloneAloData omits the authored two-bone IK pairs. Restore only fully local pairs.
        for (const auto& pair:src->apair)
        {
            bool local=true;
            for (auto* p:pair.apxf) if (p && !xfmap.count(p)) local=false;
            if (!local) continue;
            auto q=pair;
            for (auto& p:q.apxf) p=remap(p);
            q.ptrkgWeight=nullptr; q.ptWeight=nullptr; // preserve authored rest twist
            dst->apair.push_back(q);
        }
    }
}

void TrySpawnSlai(SW* psw)
{
    if (s_pendingSlai.empty()) return;
    LO* player = PloPoCurrent(psw);
    if (!player || !player->fInWorld || player->fRemoved || !FCidDerivedFrom(player->Cid(), 0x34) || NPoEnabled(player) != 1 || FGamePausedForAi() || FSlaiSafeHouseOpen() || g_gamepause.c78 > 0)
    { s_readyPlayer = nullptr; return; }
    if (player != s_readyPlayer) { s_readyPlayer = player; s_readyAt = g_clock.t + 3.0f; return; }
    if (g_clock.t < s_readyAt) return;
    if(STEP* st=PstepFromLo(player);!st||!st->pxpFloor){s_readyAt=g_clock.t+0.5f;return;}
    const auto* pg = s_pendingSlai.front();
    glm::vec3 spawn(0);LO* spawnPath=nullptr;float spawnS=0;
    if(!ChooseSlaiSpawn(psw,*pg,spawn,spawnPath,spawnS)){s_readyAt=g_clock.t+1.f;return;}
    const int iwrec = IwrecFrom(*pg);
    if (iwrec >= 0 && PckwsKeptWorld(iwrec) != PCKWS_Ready){
        if(PckwsKeptWorld(iwrec)!=PCKWS_Loading)RequestPcKeptWorld(iwrec);
        s_readyAt=g_clock.t+2.f;return;
    }
    s_pendingSlai.erase(s_pendingSlai.begin());
    LO* tmpl = iwrec >= 0 ? PloKeptFind(iwrec, pg->object, 0x35) : nullptr;
    if (!tmpl) { std::fprintf(stderr, "Slai: deferred spawn failed; template unavailable\n"); return; }
    std::printf("Slai: deferred spawn after player selection (player oid %d)\n", player->oid);
    s_spawningSlai = pg;
    LO* clone = PloPcCloneIntoWorld(psw, tmpl, true, PrepareSlaiCopy);
    s_spawningSlai = nullptr;
    if (!clone) return;
    InitSlaiClone(psw, clone);
    StartSlaiGuest(psw, s_alive.back());
    PlaceSlaiSpawn(s_alive.back(),spawn,spawnPath,spawnS,g_clock.t);
    std::printf("Slai: deferred spawn complete; current player preserved: %d\n", PloPoCurrent(psw) == player);
}

// after the start: a guard's patrol (a path of this world, walked along and back, again and again)
void OnStarted(SW* psw)
{
    if (!psw || psw->serial != s_serial) return;
    for (LIVE& l : s_alive)
    {
        if (l.fSlai)
        {
            StartSlaiGuest(psw, l);
            continue;
        }
        Place(l.plo, *l.pg);   // (after the start: placed before, the start's records put it back where its template stands)
        if (FCidDerivedFrom(l.plo->Cid(), 0x34))
        {
            // Sly, Bentley or Murray as a character of the level (not the player): no gravity, held at its place, its idle
            // state machine's first animation looped (the player's +0x1028 part, gang.cpp psmIdle; else its +0x6F0 one)
            ALO* palo = static_cast<ALO*>(l.plo);
            if (SOST* ps = Psost(palo)) ps->dvGravity = glm::vec3(0.0f);
            l.fHold = true;
            ASEG* paseg = nullptr;
            for (const auto& [ib, ppart] : palo->apart)
                if ((ib == 0x1028 || ib == 0x6F0) && ppart && ppart->Cid() == 0x6F)
                    for (const SM::SMT& t : static_cast<SM*>(ppart)->asmt)
                        if (t.paseg && !paseg) paseg = t.paseg;
            if (paseg) PasegaEnsureAseg(paseg, palo, 0, 0.0f, 1.0f, 8);
            if (FPrint()) std::printf("mods: guest %s stands as a character (idle %d)\n", l.pg->id.c_str(), paseg ? paseg->oid : -1);
            continue;
        }
        GUARD* pgd = FCidDerivedFrom(l.plo->Cid(), 0x38) ? PguardFromLo(l.plo) : nullptr;
        if (!pgd) continue;
        if (l.pg->patrol < 0)
        {
            // (its own level's patrol names that level's paths: none here, it keeps its post)
            SetGuardPatrol(pgd, nullptr);
            continue;
        }
        LO* ppath = PloFindSwObjectByOid(psw, l.pg->patrol);
        if (!ppath)
        {
            std::fprintf(stderr, "mods: guest %s: no path %d in this world\n", l.pg->id.c_str(), l.pg->patrol);
            SetGuardPatrol(pgd, nullptr);
            continue;
        }
        auto* pl = static_cast<CMDLIST*>(PloNew(0x71, psw, nullptr, 0x2CB, -1));
        if (!pl) continue;
        // (label 1, along the path, back along it, back to label 1: the levels' own patrols' commands, ai.h CMD)
        PcmdAppend(pl, 9, 1);
        for (int fForward : {1, 0})
            if (CMD* pc = PcmdAppend(pl, 6, l.pg->patrol))
            {
                pc->n8 = fForward;
                pc->nC = -1;
            }
        PcmdAppend(pl, 10, 1);
        PostLoadCmdlist(pl);
        SetGuardPatrol(pgd, pl);
        if (FPrint()) std::printf("mods: guest %s walks along path %d\n", l.pg->id.c_str(), l.pg->patrol);
    }
}

// (SLY2N_GUESTPRINT: each guest's place every second)
void OnStep(SW* psw, bool)
{
    if (!psw || psw->serial != s_serial) return;
    TrySpawnSlai(psw);
    for (LIVE& l : s_alive)
    {
        if (l.fSlai) StepSlai(psw, l);
        else if (l.fHold) Place(l.plo, *l.pg);
    }
    if (!FPrint()) return;
    static int s_c = 0;
    if (++s_c % 60 != 0) return;
    for (const LIVE& l : s_alive)
        if (FCidDerivedFrom(l.plo->Cid(), 0x30))
        {
            const glm::vec3 p = PosAloCenter(static_cast<ALO*>(l.plo));
            std::printf("mods: guest %s at %.0f %.0f %.0f%s%s\n", l.pg->id.c_str(), p.x, p.y, p.z, l.plo->fInWorld ? "" : " (out of the world)",
                        l.plo->fRemoved ? " (removed)" : "");
            if(l.fSlai) if(STEP* st=PstepFromLo(l.plo))
                std::printf("Slai: floor %d, path %d, velocity %.1f, hp %d, fleeing %d\n",st->pxpFloor!=nullptr,l.path?l.path->oid:-1,glm::length(glm::vec2(VelAloPos(st->palo))),l.hp,l.fleeing);
        }
}

struct INIT
{
    INIT()
    {
        PCWORLDHOOKS h;
        h.pfnLoaded = OnLoaded;
        h.pfnStarted = OnStarted;
        h.pfnStep = OnStep;
        RegisterPcWorldHooks(h);
    }
} s_init;
}  // namespace

void RequestModGuestWorlds(const uint8_t* abChk)
{
    const auto& awrec = AwrecWorlds();
    int iwrec = -1;
    for (std::size_t i = 0; i < awrec.size(); ++i)
        if (std::memcmp(awrec[i].abRecord, abChk, 64) == 0) iwrec = int(i);
    for (const cane::mods::Guest* pg : GuestsOf(WorldNameOf(iwrec)))
        if (const int iwrecFrom = IwrecFrom(*pg); iwrecFrom >= 0) RequestPcKeptWorld(iwrecFrom);
}

bool FAddGuestArg(const std::string& arg)
{
    // FROM:OBJECT@X,Y,Z[,HEADING][:PATROL]
    const std::size_t at = arg.find('@');
    const std::size_t colon = arg.rfind(':', at);
    if (at == std::string::npos || colon == std::string::npos) return false;
    cane::mods::Guest g;
    g.world = "*";
    g.from = arg.substr(0, colon);
    g.object = std::atoi(arg.c_str() + colon + 1);
    std::string rest = arg.substr(at + 1);
    if (const std::size_t c2 = rest.find(':'); c2 != std::string::npos)
    {
        g.patrol = std::atoi(rest.c_str() + c2 + 1);
        rest.resize(c2);
    }
    float v[4] = {0, 0, 0, 0};
    const int n = std::sscanf(rest.c_str(), "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]);
    if (n < 3) return false;
    for (int i = 0; i < 3; ++i) g.at[i] = v[i];
    g.heading = v[3];
    g.id = "cli-" + std::to_string(g_disc.Aguest().size());
    g.name = g.from + " " + std::to_string(g.object);
    g_disc.AddGuest(g);
    return true;
}

int CModGuestsLive() { return int(s_alive.size()); }
LO* PloModGuestLive(int i) { return i >= 0 && i < int(s_alive.size()) ? s_alive[std::size_t(i)].plo : nullptr; }

// Used before the native player initialization: the guest is not the player.
bool FModSlaiGuest(const LO* plo)
{
    for (const LIVE& l : s_alive) if (l.fSlai && l.plo == plo) return true;
    return false;
}
// Native Sly motion slot runs immediately before the physics integration.
// A PAD flight must never pass through ground acceleration/braking there.
bool FModSlaiPadMotion(ALO* palo)
{
    if(!palo||FGamePausedForAi()||FSlaiSafeHouseOpen()||g_clock.dt<=0.f)return false;
    for(LIVE& l:s_alive){
        if(!l.fSlai||l.plo!=palo||!l.hasSpawn||l.hp<=0||!l.plo->fInWorld||l.plo->fRemoved)continue;
        STEP* st=PstepFromLo(l.plo);if(!st)return false;
        const float now=g_clock.t;
        if(!l.jumping&&l.padOid>=0){
            // Catch a real upward impulse before the generic STEP solver,
            // not after its floor acceleration has modified it.
            l.pos=SlaiFeet(l.plo);
            AdoptSlaiPadBounce(g_psw,l,st,now);
        }
        if(!GuideSlaiPadMotion(l,st,now))return false;
        l.padNativeMotionAt=now;++l.padNativeTicks;
        return true;
    }
    return false;
}
const LO* PloModSlaiNamespace(const LO* plo)
{
    if (!plo) return nullptr;
    if (FModSlaiGuest(plo)) return plo;
    if (plo->ploNsRow && FModSlaiGuest(plo->ploNsRow)) return plo->ploNsRow;
    return nullptr;
}
bool FModSlaiOrdinaryGuard(const LO* plo)
{
    if (!plo || !FCidDerivedFrom(plo->Cid(),0x38)) return false;
    // pcguard.cpp lists root 11539 as the ordinary flashlight guard across episodes.
    const CID cid=plo->Cid();
    if(cid==0x3B||cid==0x3C||cid==0x3F||cid==0x40||FCidDerivedFrom(cid,0x3B))return false;
    if(plo->oid==11539 || (plo->ploCloneOf && plo->ploCloneOf->oid==11539))return true;
    // Exclude named boss/special/script actors. The editor identifies ordinary guards
    // and swarmers by the authored shared-group name, not only by the base CID.
    if (g_psw && plo->igrp>=0 && size_t(plo->igrp)<g_psw->awe.size())
    {
        const WE& group=g_psw->awe[size_t(plo->igrp)];
        // Proxies can have their own instance OID; use the shared group's loaded root too.
        for(int i=0;i<group.cloLoaded && size_t(i)<group.aplo.size();++i){const LO* root=group.aplo[size_t(i)];if(root&&root->oid==11539&&root->Cid()==cid)return true;}
        std::string name=group.StrName();
        for(char& ch:name) ch=char(std::tolower(static_cast<unsigned char>(ch)));
        if(name.find("flashlight")!=std::string::npos || name.find("searchlight")!=std::string::npos)return true;
        if(name.find("boss")!=std::string::npos || name.find("carmelita")!=std::string::npos ||
           name.find("neyla")!=std::string::npos || name.find("dimitri")!=std::string::npos ||
           name.find("rajan")!=std::string::npos || name.find("contessa")!=std::string::npos) return false;
        // Known special scripted subclasses are intentionally excluded even with a matching name.
        if(name.find("swarm")!=std::string::npos) return true;
        if(plo->Cid()==0x3A || plo->Cid()==0x3B || plo->Cid()==0x3C || plo->Cid()==0x3F || plo->Cid()==0x40) return false;
        if(name.find("guard")!=std::string::npos) return true;
    }
    return plo->Cid()==0x38 || plo->Cid()==0x39;
}

// Secondary activation viewpoint. Never changes the current player or camera.
bool FModSlaiActivationCenter(const SW* psw, glm::vec3* out)
{
    if (!psw || psw != g_psw || psw->serial != s_serial || !out) return false;
    for (const LIVE& l : s_alive)
    {
        if (!l.fSlai || !l.plo || !l.hasSpawn || l.hp <= 0 || !l.plo->fInWorld || l.plo->fRemoved) continue;
        const glm::vec3 p = SlaiFeet(l.plo);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
        *out = p;
        return true;
    }
    return false;
}

bool FModSlaiTargetable(const LO* plo)
{
    for (const LIVE& l : s_alive) if (l.fSlai && l.plo == plo)
        return plo && plo->fInWorld && !plo->fRemoved && l.hasSpawn && l.hp > 0;
    return false;
}
const char* SzModSlaiState(const LO* plo)
{
    for(const LIVE& l:s_alive)if(l.fSlai&&l.plo==plo)return l.state;
    return "?";
}
int* PnModSlaiHealth(const LO* plo)
{
    for (LIVE& l : s_alive) if (l.fSlai && l.plo == plo) return &l.hp;
    return nullptr;
}

int NModSlaiCoins(const LO* plo)
{
    for(const LIVE& l:s_alive)if(l.fSlai&&l.plo==plo)return l.coins;
    return 0;
}
bool FModSlaiPickupsActive()
{
    // A configured but not-yet-spawned guest must not modify pickups in cutscenes.
    for(const LIVE& l:s_alive)if(l.fSlai&&l.hasSpawn&&l.plo&&l.plo->fInWorld&&!l.plo->fRemoved)return true;
    return false;
}
bool FModSlaiWantsPickup(const LO* plo,bool heal)
{
    if(!plo||!FModSlaiTargetable(plo))return false;
    for(const LIVE& l:s_alive)if(l.fSlai&&l.plo==plo)
        return g_clock.t>=l.hurtUntil && (heal?l.hp<SlaiMaxHP():slainet::walletHasSpace(l.coins));
    return false;
}
bool FModSlaiTakePickup(LO* plo,bool heal,const glm::vec3& pos)
{
    if(!FModSlaiWantsPickup(plo,heal)||!SlaiClearLine(SlaiFeet(plo)+glm::vec3(0,0,65),pos))return false;
    for(LIVE& l:s_alive)if(l.fSlai&&l.plo==plo){
        if(heal){const int before=l.hp;l.hp=std::min(SlaiMaxHP(),l.hp+25);
            std::printf("Slai: charm HP %d -> %d / %d\n",before,l.hp,SlaiMaxHP());}
        else{
            const int before=l.coins;
            if(slainet::creditCoins(l.coins,1)!=1)return false;
            std::printf("Slai: coin wallet %d -> %d / %d\n",before,l.coins,slainet::walletMax);
        }
        SlaiMemEvent(pos,heal?slainet_memory::Event::Heal:slainet_memory::Event::Coin);
        if(l.pickupStarted>0&&Distance(pos,l.pickupGoal)<150.f)s_slaiMemory.success(SlaiError::Pickup,MemPoint(l.memoryWalkActive?l.memoryWalkFrom:l.pos),MemPoint(l.pickupGoal));
        if(l.verticalReward&&heal==l.verticalRewardHeal&&Distance(pos,l.verticalRewardPos)<140.f)CancelSlaiVerticalReward(l,g_clock.t);
        SyncSlaiProfile(l);l.pickupUntil=0;l.pickupStarted=0;l.pickupRoute.clear();l.nextPickupSearch=g_clock.t;l.rewardProbe=0.f;if(l.combatPickupUntil>g_clock.t)l.combatPickupUntil=g_clock.t;return true;
    }
    return false;
}

// Called before native player damage/mission transitions. Slai owns his reaction and respawn.
bool FModSlaiAcceptDamage(LO* plo, const CTMSG* hit)
{
    if (!hit || !hit->ploSender || hit->ploSender == plo) return false;
    const bool electric=FPcCarmProjectile(hit->ploSender);
    for (LIVE& l : s_alive) if (l.fSlai && l.plo == plo)
    {
        const bool projectile=FCidDerivedFrom(hit->ploSender->Cid(),0x4F);
        LO* launcher=projectile?PloProjectileLauncherActor(hit->ploSender):nullptr;
        const bool guardShot=!electric&&launcher&&FModSlaiOrdinaryGuard(launcher);
        const float now=g_clock.t;
        LO* knownAttacker=guardShot?launcher:hit->ploSender;
        if(l.hasSpawn&&l.hp>0&&!FGamePausedForAi()&&hit->nState<0&&hit->grfFilter>1&&
           hit->grfFilter!=0x100000&&hit->grfFilter!=0x80000&&LiveGuard(knownAttacker)){
            l.guardHitOid=int(knownAttacker->oid);l.guardHitInstance=int(knownAttacker->oidInstance);
            l.guardHitPos=PosAloCenter(static_cast<ALO*>(knownAttacker));l.guardHitUntil=now+8.f;l.guardProbe=0.f;
        }
        const char* rejected=nullptr;
        if (!l.hasSpawn || l.hp<=0) rejected="not active";
        else if (FGamePausedForAi()) rejected="paused";
        else if (g_clock.t<l.nextHit) rejected="immunity";
        else if(hit->nState>=0 || hit->grfFilter<=1 || hit->grfFilter==0x100000 || hit->grfFilter==0x80000) rejected="not damage";
        else if(guardShot && now<l.nextGuardProjectileHit) rejected="guard shot recovery";
        // Raw contact times (including rejected contacts), not a count of unique shots fired.
        if(guardShot && std::getenv("SLY2N_SLAIGUARD"))
            std::printf("Slai: guard-shot contact t=%.3f guard=%d projectile=%d result=%s next=%.3f\n",now,launcher->oid,hit->ploSender->oid,rejected?rejected:"accepted",l.nextGuardProjectileHit);
        if(rejected)
        {
            if(electric || std::getenv("SLY2N_SLAIGUARD"))
                std::printf("Slai: ignored hit from %d: %s (state %d filter 0x%x HP %d)\n",hit->ploSender->oid,rejected,hit->nState,hit->grfFilter,l.hp);
            return false;
        }
        // Scale Carmelita contacts to Slai's own HP; preserve other authored hits.
        const int before=l.hp;
        const int64_t damage=electric?s_slaiProfile.electricDamage():-int64_t(hit->nState);
        l.hp -= int(std::min<int64_t>(l.hp,damage));
        if(l.hp<before){
            SlaiMemEvent(SlaiFeet(l.plo),slainet_memory::Event::Danger);
            if(l.fleeing&&(l.jumping||l.hasCommandedGoal))LearnSlaiError(l,SlaiError::Escape,l.jumping?l.memoryJumpFrom:l.memoryWalkActive?l.memoryWalkFrom:l.pos,l.jumping?l.jumpGoal:l.commandedGoal);
            if(l.jumping)l.memoryJumpInterrupted=true;
            l.memoryWalkActive=false;
        }
        SyncSlaiProfile(l);
        std::printf("Slai: hit from %d, %s, damage %d, HP %d -> %d / %d\n",hit->ploSender->oid,electric?"electric":"normal",before-l.hp,before,l.hp,SlaiMaxHP());
        StopSlaiK2(l);l.meshChain.clear();l.meshChainActive=false;CancelSlaiBinoculars(l);CancelSlaiSwing(l);l.nextHit=g_clock.t+1.0f; l.restUntil=0;
        if(l.visiting||l.following||l.followHolding)ResetSocial(l,g_clock.t,true);
        if(STEP* step=PstepFromLo(l.plo)) step->vecVel=glm::vec3(0);
        LO* attacker=hit->ploSender;
        if(!LiveGuard(attacker)&&projectile)attacker=launcher;
        if(l.hp<=0&&LiveGuard(attacker))LearnSlaiError(l,SlaiError::GuardDefeat,SlaiFeet(l.plo),PosAloCenter(static_cast<ALO*>(attacker)),attacker);
        if(!(l.order==SlaiOrder::Auto&&s_slaiMood==SlaiMood::Scared)&&LiveGuard(attacker)&&!SlaiGuardSkipped(l,attacker,now)){SetSlaiCombatTarget(l,attacker,now);l.lastGuardSeen=now;l.nextCombat=0;}
        if (l.hp <= 0) { l.respawnAt=g_clock.t+6.0f; RestartClip(l,l.defeat); }
        else { ASEG* reaction=electric && l.shock?l.shock:l.hurt;
            float stun=ClipTime(reaction,0.6f);
            if(guardShot){
                STEP* step=PstepFromLo(l.plo);
                stun=SlaiGuardShotStun(stun,l.jumping||!step||!step->pxpFloor);
            }
            l.hurtUntil=now+stun;
            if(!electric)l.nextHit=std::max(l.nextHit,l.hurtUntil+0.75f); // preserve existing common recovery
            if(guardShot)l.nextGuardProjectileHit=SlaiGuardShotDeadline(now,l.hurtUntil);
            l.nextRest=g_clock.t+SlaiExploreTime(); RestartClip(l,reaction); }
        return true;
    }
    return false;
}

// Experimental fallback for Carmelita's in-game projectile against a Slai guest only.
LO* PloModSlaiShotContact(const glm::vec3& a,const glm::vec3& b,glm::vec3* hit)
{
    const glm::vec3 v=b-a; const float len2=glm::dot(v,v);
    if (len2<0.0001f) return nullptr;
    LO* best=nullptr; float tbest=2.0f;
    for (const LIVE& l:s_alive) if (FModSlaiTargetable(l.plo))
    {
        // Approximate upright torso using a small set of overlapping spheres at the feet position.
        for(float z:{30.0f,70.0f,110.0f})
        {
            const glm::vec3 center=SlaiFeet(l.plo)+glm::vec3(0,0,z), w=a-center;
            const float r=35.0f, B=glm::dot(w,v), C=glm::dot(w,w)-r*r;
            const float disc=B*B-len2*C;
            if(disc<0) continue;
            const float t=C<=0?0.0f:(-B-std::sqrt(disc))/len2;
            if(t<0||t>1||t>=tbest) continue;
            const glm::vec3 q=a+t*v;
            if(!SlaiClearLine(a,q)) continue;
            best=l.plo; tbest=t; if(hit)*hit=q;
        }
    }
    return best;
}

// Event bridge: no actor ownership or modification; only short-lived world positions.
void NotifySlaiStimulus(int kind,const glm::vec3& pos){
    if(!g_psw||g_psw->serial!=s_serial||!slai_perception::finite({pos.x,pos.y,pos.z})||(kind!=1&&kind!=2))return;
    const float now=g_clock.t;
    for(auto it=s_slaiStimuli.rbegin();it!=s_slaiStimuli.rend();++it){
        if(now-it->time>0.4f)break;
        if(it->world==s_serial&&it->kind==kind&&Distance(it->pos,pos)<180.f)return;
    }
    s_slaiStimuli.push_back({++s_slaiStimulusSerial,s_serial,now,kind,pos});
    while(s_slaiStimuli.size()>32)s_slaiStimuli.pop_front();
}
// SlaiNet read-only UI bridge (future debug menu).
unsigned GrfModSlaiUpgrades(){return s_slaiProfile.mask;}
int NModSlaiMaxHealth(){return SlaiMaxHP();}
int NModSlaiWalletCapacity(){return slainet::walletMax;}
int NModSlaiSavedCoins(){return s_slaiProfile.coins;}
int NModSlaiLastPurchase(){return s_slaiProfile.lastPurchase;}
float GModSlaiPickupRangeScale(){return s_slaiProfile.pickupScale();}
float GModSlaiEnemyRangeScale(){return s_slaiProfile.enemyScale();}

namespace slainet_ui {
static LIVE* active(const SW* world){
    if(!world||world!=g_psw||world->serial!=s_serial)return nullptr;
    for(auto& l:s_alive)if(l.fSlai&&l.hasSpawn&&l.plo&&l.plo->fInWorld&&!l.plo->fRemoved&&l.plo!=PloPoCurrent(g_psw))return &l;
    return nullptr;
}
Snapshot snapshot(const SW* world){
    Snapshot r;r.personality=s_slaiMood;r.loaded=s_slaiProfileLoaded;r.autoBuy=s_slaiAutoBuy&&!std::getenv("SLY2N_SLAINET_NOAUTO");r.writable=s_slaiProfileWritable&&!s_slaiSaveWarned;
    r.hp=s_slaiProfile.hp;r.maxHP=SlaiMaxHP();r.coins=s_slaiProfile.coins;r.mask=s_slaiProfile.mask;r.run=SlaiRunSpeed();r.lastPurchase=s_slaiProfile.lastPurchase;
    r.purchaseSerial=s_slaiPurchaseSerial;r.purchaseNote=s_slaiPurchaseNote;
    r.theftSerial=s_slaiTheftSerial;r.theftNote=s_slaiTheftNote;r.theftCoins=s_slaiTheftCoins;r.theftLast=s_slaiTheftLast;
    r.theftAttempts=s_slaiTheftAttempts;r.theftSuccess=s_slaiTheftSuccess;
    r.memoryCells=int(s_slaiMemory.cells.size());r.memoryEdges=int(s_slaiMemory.edges.size());r.memoryWritable=s_slaiMemory.writable&&!s_slaiMemorySaveError;
    for(const auto& c:s_slaiMemory.cells){r.memoryCoins+=c.coins;r.memoryHeals+=c.heals;r.memoryGuards+=c.guards;r.memoryDanger+=c.danger;}
    for(const auto& e:s_slaiMemory.edges){r.memoryJumpOK+=e.ok;r.memoryJumpFail+=e.fail;}
    r.errorLast=slainet_memory::errorName(s_slaiMemory.lastError);r.errorRecovered=int(s_slaiMemory.recovered);
    r.errorRecords=int(s_slaiMemory.errors.size());
    for(const auto& m:s_slaiMemory.errors){r.errorCounts[int(m.kind)]+=int(m.count);if(m.wait>0)++r.errorCooldowns;}
    if(auto* l=active(world)){
        r.active=true;r.hp=l->hp;r.coins=l->coins;r.state=l->state;r.order=l->order;r.result=l->orderResult;
        r.theftClipReady=l->theftClip!=nullptr;r.theftClipStatus=l->theftClipStatus;r.theftState=l->theftPhase==1?"Sneaking":l->theftPhase==2?"Animation":"Idle";
        r.lightSample=l->lightSample;r.lightExposure=l->lightExposure.seconds;r.curiosityCount=l->curiosityCount;
        r.perceptionLast=l->perceptionLast;r.curiosityState=l->curiosityUntil>g_clock.t?(l->curiosityActing?(l->curiosityLookUntil>0?"Observing":"Investigating"):"Noticed / pending"):"Idle";
        r.seenCoins=l->seenCoins;r.seenHeals=l->seenHeals;r.seenGuard=l->seenGuardRange<1e9f;r.combatIntent=l->attackTarget!=nullptr;
        r.seenHighRewards=l->seenHighRewards;r.guardDanger=g_clock.t<l->guardThreatUntil||g_clock.t<l->guardRetreatUntil;
        r.guardReason=r.guardDanger?(g_clock.t<l->guardThreatUntil?l->guardThreatReason:"Recent threat / blocked combat"):"None";r.worldDecision=l->worldDecision;
        r.verticalReward=l->verticalReward;r.rewardGoalZ=l->verticalReward?l->verticalRewardFloor.z:l->pickupGoal.z;
        r.lightRadiusX=l->lightRadii.x;r.lightRadiusY=l->lightRadii.y;
        r.mapPad=l->padFlightOid>=0?l->padFlightOid:l->padOid;r.padFlight=l->padFlightOid>=0;r.rewardIntent=l->pickupMotion;
        r.padLastOid=l->padLastOid;r.padNativeTicks=l->padNativeTicks;r.padStatus=l->padStatus;
        r.padWantedXY=l->padWantedXY;r.padBeforeXY=l->padBeforeXY;r.padActualTravel=l->padActualTravel;
        r.padTargetX=l->padLastTarget.x;r.padTargetY=l->padLastTarget.y;r.padTargetZ=l->padLastTarget.z;
        if(STEP* st=PstepFromLo(l->plo)){const auto v=VelAloPos(st->palo);const float xy=glm::length(glm::vec2(v));r.flightXY=std::isfinite(xy)?xy:0.f;r.flightZ=std::isfinite(v.z)?v.z:0.f;}
        r.shopGoal=l->shopGoal;r.seconds=int(std::ceil(std::max(0.f,l->orderUntil-g_clock.t)));
        auto pos=SlaiFeet(l->plo);r.x=pos.x;r.y=pos.y;r.z=pos.z;
        r.jumping=l->jumping;r.mesh=l->meshMode>=0;r.link=l->meshJump||l->meshChainActive;
        r.goalZ=l->jumping?l->jumpGoal.z:l->padOid>=0?l->padLanding.z:l->meshJump?l->meshLanding.z:l->hasCommandedGoal?l->commandedGoal.z:pos.z;
    }return r;
}
bool command(SW* world,Order order,float seconds){
    auto* l=active(world);if(!l||l->hp<=0)return false;
    l->order=order;l->orderInit=true;l->orderUntil=g_clock.t+std::clamp(seconds,5.f,120.f);
    l->orderResult="Queued for next grounded update";return true;
}
bool addCoins(SW* world,int amount){
    auto* l=active(world);if(!l||l->hp<=0||amount<=0||amount>slainet::walletMax)return false;
    const int before=l->coins;
    if(!slainet::creditCoins(l->coins,amount))return false;
    SyncSlaiProfile(*l);
    std::printf("SlaiNet: DEBUG wallet %d -> %d / %d\n",before,l->coins,slainet::walletMax);
    return true;
}
bool buy(SW* world,int id){auto* l=active(world);if(!l||l->jumping||l->fleeing||l->swingClip||l->attackTarget||g_clock.t<l->hurtUntil)return false;return BuySlaiUpgrade(*l,id,g_clock.t);}
bool editUpgrade(SW* world,int id,bool enabled){
    auto* l=active(world);
    if(!l||l->hp<=0||id<0||id>=slainet::Count||!s_slaiProfileLoaded)return false;
    s_slaiProfile.hp=l->hp;s_slaiProfile.coins=l->coins;
    if(!s_slaiProfile.editUpgrade(static_cast<slainet::Upgrade>(id),enabled))return false;
    l->hp=s_slaiProfile.hp;l->shopGoal=-1;l->nextShop=g_clock.t+12.f;
    if(ACTOR* pa=PactorFromLo(l->plo))SetDmgCapacity(pa,SlaiMaxHP());
    if(!enabled)s_slaiAutoBuy=false; // do not immediately undo an intentional debug removal
    SaveSlaiProfile();
    std::printf("SlaiNet: DEBUG %s %s; wallet %d/%d; HP %d/%d; upgrades 0x%X\n",
        enabled?"granted":"removed",slainet::items[id].name,l->coins,slainet::walletMax,l->hp,SlaiMaxHP(),s_slaiProfile.mask);
    return true;
}
// Deliberate debug relocation, not a second AI movement controller. Check the
// destination completely before touching the current activity or actor state.
bool teleportToPlayer(SW* world){
    auto* l=active(world);
    if(!l||l->hp<=0||g_transition.fPending||FGamePausedForAi()||FSlaiSafeHouseOpen()||g_gamepause.c78>0)return false;
    LO* player=PloPoCurrent(world);
    if(!player||player==l->plo||!player->fInWorld||player->fRemoved||!FCidDerivedFrom(player->Cid(),0x34)||NPoEnabled(player)!=1)return false;
    STEP* pst=PstepFromLo(player);STEP* st=PstepFromLo(l->plo);
    if(!pst||!pst->pxpFloor||!st)return false;
    glm::vec3 floor=SlaiFeet(player);
    if(!std::isfinite(floor.x)||!std::isfinite(floor.y)||!std::isfinite(floor.z)||!FDropOnGround(&floor,60.f,-80.f,false)||SlaiWetPoint(floor))return false;
    glm::vec3 dest(0);bool found=false;float best=-1e30f;
    const float heading=RadStepHeading(pst);
    if(!std::isfinite(heading))return false;
    for(float radius:{180.f,260.f,380.f,500.f})for(int i=0;i<8;++i){
        const float ang=heading+3.14159265f+float(i)*0.7853981634f;
        glm::vec3 q=floor+glm::vec3(std::cos(ang)*radius,std::sin(ang)*radius,0.f);
        if(!FDropOnGround(&q,65.f,-90.f,false)||std::abs(q.z-floor.z)>75.f||!SlaiVerticalFloor(q)||!GroundConnection(floor,q))continue;
        bool occupied=false;
        for(const auto& up:world->aploAll){
            LO* other=up.get();
            if(!other||other==l->plo||other->fRemoved||!other->fInWorld||!FCidDerivedFrom(other->Cid(),0x33)||!PstepFromLo(other))continue;
            const glm::vec3 d=SlaiFeet(other)-q;
            if(glm::length(glm::vec2(d))<100.f&&std::abs(d.z)<140.f){occupied=true;break;}
        }
        if(occupied)continue;
        const float score=(PregionAt(q,false)?1000.f:0.f)-radius;
        if(!found||score>best){found=true;best=score;dest=q;}
    }
    if(!found){l->orderResult="Teleport: no safe nearby floor";return false;}
    const float now=g_clock.t;
    StopSlaiK2(*l);ResetSlaiOrderMotion(*l,now);SlaiCaneOff(*l);
    l->order=Order::Auto;l->orderInit=false;l->orderUntil=0;l->orderHadTarget=false;
    l->padFlightOid=-1;l->padAvoidOid=-1;l->padFlightExit=false;l->authoredFlight=false;l->memoryWalkActive=false;l->memoryJumpInterrupted=false;l->jumping=false;l->jumpRecoveryAirborne=false;l->verticalFlight=false;l->verticalAway=false;
    l->roofFlight=false;l->roofSecondPending=false;l->waterJump=false;l->waterCrossFlight=false;l->waterSince=0;
    l->jumpPath=nullptr;l->path=nullptr;l->socialPlayer=nullptr;l->hasCommandedGoal=false;
    l->failedGoals.clear();l->recentPaths.clear();l->roamHistory.clear();l->walkSampleAt=0;l->roamSampleAt=now;l->roamProbeAt=now;
    l->blockedUntil=0;l->pickupSkipUntil=0;l->patrolRetry=now;l->navCooldown=now;l->floorFitValid=false;l->nextFloorFit=0;
    l->roofVisitUntil=0;l->nextRoofExplore=now+3.f;l->nextDescent=now+3.f;l->nextVertical=now+1.f;l->nextJump=now+1.f;
    l->nextSearch=now;l->nextWaterCrossProbe=now+1.f;l->nextShop=now+12.f;
    l->pos=dest;l->safePos=dest;l->hasSafePos=true;l->progressPos=dest;l->lastProgress=now;l->nextProgressCheck=now+0.5f;
    l->actualSpeed=0;l->heading=heading;l->state="teleported";l->orderResult="Teleport: completed; autonomous";
    st->nMotion=0;st->vecVel=glm::vec3(0);PlaceAt(l->plo,dest,heading);PlaySlai(*l,false);
    std::printf("SlaiNet: DEBUG teleport to %.0f %.0f %.0f\n",dest.x,dest.y,dest.z);
    return true;
}
void setAutoBuy(bool enabled){s_slaiAutoBuy=enabled;}
bool setPersonality(Personality p){
    if(!validPersonality(p))return false;
    if(s_slaiMood!=p){s_slaiMood=p;++s_slaiMoodRevision;std::printf("SlaiNet: personality %s\n",personalityName(p));}
    return true;
}
std::vector<std::string> history(){
    static std::vector<std::string> cached;static unsigned serial=~0u;static bool loaded=false;
    if(serial==s_slaiPurchaseSerial&&loaded==s_slaiProfileLoaded)return cached;
    serial=s_slaiPurchaseSerial;loaded=s_slaiProfileLoaded;
    std::deque<std::string> rows;
    if(s_slaiProfileLoaded){std::ifstream f(s_slaiProfilePath+".purchases.log");std::string line;while(std::getline(f,line)){rows.push_back(line);if(rows.size()>12)rows.pop_front();}}
    if(rows.empty())cached.assign(s_slaiSessionHistory.rbegin(),s_slaiSessionHistory.rend());
    else cached.assign(rows.rbegin(),rows.rend());
    return cached;
}
}
