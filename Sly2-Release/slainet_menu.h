#pragma once
#include <string>
#include <vector>
struct SW;
namespace slainet_ui {
enum class Order { Auto, Up, Down, Flee, Attack, Coins, Heal, Follow, Explore, Binoculars, Wait };
inline const char* orderName(Order o) {
    switch(o){case Order::Up:return "Climb";case Order::Down:return "Descend";case Order::Flee:return "Flee";case Order::Attack:return "Attack guard";case Order::Coins:return "Collect coins";case Order::Heal:return "Find health";case Order::Follow:return "Follow player";case Order::Explore:return "Explore";case Order::Binoculars:return "Binoculars";case Order::Wait:return "Wait";default:return "Autonomous";}
}
struct Snapshot {
    bool active=false, loaded=false, autoBuy=true, writable=true;
    int hp=150, maxHP=150, coins=0, lastPurchase=-1, shopGoal=-1, seconds=0;
    unsigned mask=0, purchaseSerial=0;
    float x=0,y=0,z=0, goalZ=0, run=700;
    bool mesh=false,jumping=false,link=false;
    Order order=Order::Auto;
    std::string state="Not spawned", result="No order", purchaseNote;
};
Snapshot snapshot(const SW* world);
bool command(SW* world,Order order,float seconds);
bool addCoins(SW* world,int amount);
bool buy(SW* world,int id);
bool editUpgrade(SW* world,int id,bool enabled);
bool teleportToPlayer(SW* world);
void setAutoBuy(bool enabled);
std::vector<std::string> history();
}
