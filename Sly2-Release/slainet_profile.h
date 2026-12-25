#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <string>
#include "slai_apotheosis.h"

// Standalone, versioned Slai profile; never modifies the game's save files.
namespace slainet {
enum Upgrade { Vitality1, Vitality2, Vampirism, Strength, FastRun, DesperateMeasures, TreasureHunter, SixthSense, Count };
struct Item { const char* name; int cost; };
inline constexpr Item items[Count] = {{"Vitalidad I",200},{"Vitalidad II",350},{"Vampirismo",500},{"Fuerza",400},{"Carrera Rapida",250},{"Medidas desesperadas",500},{"Cazatesoros",200},{"Sexto sentido",300}};
inline constexpr int walletMax=1000;
// One wallet policy for ordinary pickups, autonomous search, and debug credits.
inline constexpr int clampWallet(int coins) { return std::clamp(coins,0,walletMax); }
inline constexpr bool walletHasSpace(int coins) { return clampWallet(coins)<walletMax; }
inline constexpr int creditCoins(int& coins,int amount) {
    coins=clampWallet(coins);
    const int accepted=std::clamp(amount,0,walletMax-coins);
    coins+=accepted;
    return accepted;
}
// Native knockout reactions can bypass the guard's numeric HP counter.
// A newly confirmed knockout consumes the remaining effective HP; a blocked
// or rejected contact must not award any health.
inline constexpr int effectiveGuardDamage(int before, int after, bool accepted, bool newlyKnockedOut) {
    if(!accepted||before<=0)return 0;
    if(newlyKnockedOut)return before;
    return before-std::clamp(after,0,before);
}
// Exact 100-outcome loot table, sampled once at the native take event.
inline constexpr int pickpocketReward(int roll) {
    return roll<0||roll>=100?0:roll<5?1:roll<55?5:roll<80?10:roll<95?15:25;
}
inline constexpr int pickpocketAmount(int roll,int playerCoins,int walletCoins) {
    return std::min(pickpocketReward(roll),std::min(std::max(0,playerCoins),walletMax-clampWallet(walletCoins)));
}
struct Profile {
    unsigned mask=0;
    int coins=0, hp=150, strengthRemainder=0, vampRemainder=0, lastPurchase=-1;
    bool owns(Upgrade u) const { return (mask & (1u<<u))!=0; }
    int maxHP(bool apotheosis=false) const { return ((apotheosis?slai_apotheosis::baseHP:150)*(100+(owns(Vitality1)?5:0)+(owns(Vitality2)?10:0))+50)/100; }
    float run() const { return owns(FastRun)?750.f:700.f; }
    float pickupScale() const { return owns(TreasureHunter)?1.4f:1.f; }
    float enemyScale() const { return owns(SixthSense)?1.25f:1.f; }
    int electricDamage() const { return owns(DesperateMeasures)?17:20; }
    int strikeDamage(bool apotheosis=false) const { const int base=apotheosis?slai_apotheosis::damagePercent/10:10; return owns(Strength)?(base*115+strengthRemainder)/100:base; }
    void successfulStrike(bool apotheosis=false) { if(owns(Strength)) strengthRemainder=((apotheosis?slai_apotheosis::damagePercent/10:10)*115+strengthRemainder)%100; }
    int healFromDamage(int actual, int currentHP, bool apotheosis=false) {
        if(!owns(Vampirism)||actual<=0||currentHP<=0) return 0;
        const int cap=maxHP(apotheosis);
        if(currentHP>=cap) { vampRemainder=0;return 0; }
        const int n=(apotheosis?slai_apotheosis::vampPercent:35)*std::min(actual,100000)+vampRemainder;
        const int heal=std::min(cap-currentHP,n/100);
        vampRemainder=currentHP+heal>=cap?0:n%100;
        return heal;
    }
    bool eligible(Upgrade u) const { return u>=0&&u<Count&&!owns(u)&&(u!=Vitality2||owns(Vitality1)); }
    bool buy(Upgrade u) {
        if(!eligible(u)||coins<items[u].cost) return false;
        int old=maxHP(); coins-=items[u].cost;mask|=1u<<u;lastPurchase=u;
        if(hp>0) hp=std::min(maxHP(),hp+maxHP()-old);
        return true;
    }
    // Debug edit: no debit, refund or fake purchase. Keep the vitality prerequisite.
    bool editUpgrade(Upgrade u,bool enabled) {
        if(u<0||u>=Count||owns(u)==enabled)return false;
        const int old=maxHP();
        if(enabled){
            if(u==Vitality2&&!owns(Vitality1))return false;
            mask|=1u<<u;
        }else{
            mask&=~(1u<<u);
            if(u==Vitality1)mask&=~(1u<<Vitality2);
        }
        if(hp>0)hp=std::min(maxHP(),hp+std::max(0,maxHP()-old));
        if(!owns(Strength))strengthRemainder=0;
        if(!owns(Vampirism))vampRemainder=0;
        if(lastPurchase>=0&&lastPurchase<Count&&!owns(static_cast<Upgrade>(lastPurchase)))lastPurchase=-1;
        return true;
    }
    void normalize() {
        mask&=(1u<<Count)-1; if(owns(Vitality2))mask|=1u<<Vitality1;
        coins=clampWallet(coins);hp=std::clamp(hp,0,maxHP());
        strengthRemainder=std::clamp(strengthRemainder,0,99);vampRemainder=std::clamp(vampRemainder,0,99);
        if(lastPurchase<0||lastPurchase>=Count||!owns(static_cast<Upgrade>(lastPurchase)))lastPurchase=-1;
    }
};
inline std::string path() { const char* p=std::getenv("SLY2N_SLAINET_SAVE");return p&&*p?p:"slainet_v1.dat"; }
// 0 = absent, 1 = valid, -1 = unreadable or malformed. Never overwrite malformed profiles.
inline int load(const std::string& file,Profile& p) {
    FILE* f=std::fopen(file.c_str(),"r");if(!f){return errno==ENOENT?0:-1;}
    Profile candidate;char magic[32]{};int version=0;
    int n=std::fscanf(f,"%31s %d %u %d %d %d %d %d",magic,&version,&candidate.mask,&candidate.coins,&candidate.hp,&candidate.strengthRemainder,&candidate.vampRemainder,&candidate.lastPurchase);
    std::fclose(f);
    if(n!=8||std::string(magic)!="SLAINET"||version!=1)return -1;
    candidate.normalize();p=candidate;return 1;
}
inline bool save(const std::string& file,const Profile& p) {
    const std::string temp=file+".tmp";FILE* f=std::fopen(temp.c_str(),"w");if(!f)return false;
    const bool wrote=std::fprintf(f,"SLAINET 1 %u %d %d %d %d %d\n",p.mask,p.coins,p.hp,p.strengthRemainder,p.vampRemainder,p.lastPurchase)>0;
    const bool closed=std::fclose(f)==0;
    if(!wrote||!closed||std::rename(temp.c_str(),file.c_str())!=0){std::remove(temp.c_str());return false;}return true;
}
}
