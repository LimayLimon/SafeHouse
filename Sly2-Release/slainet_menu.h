#pragma once
#include <array>
#include <string>
#include <vector>
struct SW;
namespace slainet_ui {
enum class Personality { Default, Lovely, Scared, Daring };
inline const char* personalityName(Personality p) {
    switch(p){case Personality::Lovely:return "Lovely";case Personality::Scared:return "Scared";case Personality::Daring:return "Daring";default:return "Default";}
}
inline bool validPersonality(Personality p){return p==Personality::Default||p==Personality::Lovely||p==Personality::Scared||p==Personality::Daring;}
inline Personality effectivePersonality(Personality p,bool autonomous){return autonomous?p:Personality::Default;}
inline bool personalitySeeksGuard(Personality p,int hp,int maxHp,bool needsRewards,bool defensiveTarget){
    if(p==Personality::Scared||hp<=0||maxHp<=0)return false;
    if(p==Personality::Lovely)return defensiveTarget;
    return hp*100>=maxHp*35&&(p==Personality::Daring||needsRewards);
}
enum class Order { Auto, Up, Down, Flee, Attack, Coins, Heal, Follow, Explore, Binoculars, Wait, Pickpocket };
inline const char* orderName(Order o) {
    switch(o){case Order::Up:return "Climb";case Order::Down:return "Descend";case Order::Flee:return "Flee";case Order::Attack:return "Attack guard";case Order::Coins:return "Collect coins";case Order::Heal:return "Find health";case Order::Follow:return "Follow player";case Order::Explore:return "Explore";case Order::Binoculars:return "Binoculars";case Order::Wait:return "Wait";case Order::Pickpocket:return "Pickpocket player";default:return "Autonomous";}
}
struct Snapshot {
    bool active=false, loaded=false, autoBuy=true, writable=true;
    int hp=150, maxHP=150, coins=0, lastPurchase=-1, shopGoal=-1, seconds=0;
    unsigned mask=0, purchaseSerial=0, theftSerial=0;
    int theftCoins=0,theftLast=0,theftAttempts=0,theftSuccess=0;
    int lightSample=-1,curiosityCount=0;
    float lightExposure=0,lightRadiusX=0,lightRadiusY=0;
    int seenCoins=0,seenHeals=0,mapPad=-1,seenHighRewards=0;
    bool guardDanger=false,verticalReward=false;float rewardGoalZ=0.f;
    std::string guardReason="None",worldDecision="Explore";
    bool seenGuard=false,combatIntent=false,rewardIntent=false;
    std::string perceptionLast="None",curiosityState="Idle";
    bool theftClipReady=false;
    std::string theftNote,theftState="Idle",theftClipStatus="Slai inactive";
    int memoryCells=0,memoryEdges=0,memoryCoins=0,memoryHeals=0,memoryGuards=0,memoryDanger=0,memoryJumpOK=0,memoryJumpFail=0;
    bool memoryWritable=true;
    std::array<int,7> errorCounts{};
    int errorRecords=0,errorCooldowns=0,errorRecovered=0;
    std::string errorLast="None";
    float x=0,y=0,z=0, goalZ=0, run=700;
    bool mesh=false,jumping=false,link=false,padFlight=false;
    float flightXY=0.f,flightZ=0.f;
    int padLastOid=-1;unsigned padNativeTicks=0;
    float padWantedXY=0.f,padBeforeXY=0.f,padActualTravel=0.f;
    float padTargetX=0.f,padTargetY=0.f,padTargetZ=0.f;
    std::string padStatus="No pad flight";
    Order order=Order::Auto;
    Personality personality=Personality::Default;
    std::string state="Not spawned", result="No order", purchaseNote;
};
Snapshot snapshot(const SW* world);
bool command(SW* world,Order order,float seconds);
bool addCoins(SW* world,int amount);
bool buy(SW* world,int id);
bool editUpgrade(SW* world,int id,bool enabled);
bool teleportToPlayer(SW* world);
void setAutoBuy(bool enabled);
bool setPersonality(Personality p);
std::vector<std::string> history();
}
