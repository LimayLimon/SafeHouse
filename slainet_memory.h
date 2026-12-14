#pragma once
// Bounded, per-map spatial experience. No engine pointers or unchecked movement.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <string>
#include <vector>
namespace slainet_memory {
struct Point {float x=0,y=0,z=0;};
inline bool valid(Point p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z)&&std::abs(p.x)<1e7f&&std::abs(p.y)<1e7f&&std::abs(p.z)<1e7f;}
inline float distance(Point a,Point b){return std::hypot(std::hypot(a.x-b.x,a.y-b.y),a.z-b.z);}
inline bool sameCell(Point a,Point b){return std::floor(a.x/200)==std::floor(b.x/200)&&std::floor(a.y/200)==std::floor(b.y/200)&&std::floor(a.z/200)==std::floor(b.z/200);}
inline void bump(unsigned& n){if(n<10000)++n;}
struct Cell {Point p;unsigned visits=0,coins=0,heals=0,guards=0,danger=0;};
struct Edge {Point from,to;unsigned ok=0,fail=0;};
enum class Event {Visit,Coin,Heal,Guard,Danger};
struct Memory {
    static constexpr size_t maxCells=512,maxEdges=2048;
    std::vector<Cell> cells;std::vector<Edge> edges;
    std::string file;bool dirty=false,writable=true;
    void event(Point p,Event e){
        if(!valid(p)||file.empty())return;
        auto it=std::find_if(cells.begin(),cells.end(),[&](const Cell& c){return sameCell(p,c.p);});
        if(it==cells.end()){
            if(cells.size()>=maxCells){
                // Evict the least informative cell, not a repeatedly useful reward location.
                it=std::min_element(cells.begin(),cells.end(),[](const Cell& a,const Cell& b){auto score=[](const Cell& c){return c.visits+4*(c.coins+c.heals+c.guards+c.danger);};return score(a)<score(b);});
                *it=Cell{p};
            }else{cells.push_back(Cell{p});it=std::prev(cells.end());}
        }
        switch(e){case Event::Visit:bump(it->visits);break;case Event::Coin:bump(it->coins);break;case Event::Heal:bump(it->heals);break;case Event::Guard:bump(it->guards);break;case Event::Danger:bump(it->danger);break;}
        dirty=true;
    }
    void jump(Point from,Point to,bool success){
        if(file.empty()||!valid(from)||!valid(to)||distance(from,to)<55)return;
        auto it=std::find_if(edges.begin(),edges.end(),[&](const Edge& e){return sameCell(from,e.from)&&sameCell(to,e.to);});
        if(it==edges.end()){
            if(edges.size()>=maxEdges){it=std::min_element(edges.begin(),edges.end(),[](const Edge& a,const Edge& b){return a.ok+a.fail<b.ok+b.fail;});*it=Edge{from,to};}
            else{edges.push_back(Edge{from,to});it=std::prev(edges.end());}
        }
        bump(success?it->ok:it->fail);dirty=true;
    }
    float rewardBias(Point p,bool coins,bool heal)const{
        float best=0;
        for(const auto& c:cells){const float d=distance(c.p,p);if(d>350)continue;
            const float need=(coins?std::min(c.coins,8u)*12.f:0.f)+(heal?std::min(c.heals,8u)*24.f:0.f)+((coins||heal)?std::min(c.guards,8u)*8.f:0.f);
            best=std::max(best,std::max(0.f,need-std::min(c.danger,8u)*(heal?14.f:6.f)-std::min(c.visits,20u)*2.f)*(1.f-d/350.f));
        }return best;
    }
    float visitPenalty(Point p)const{for(const auto& c:cells)if(sameCell(c.p,p))return std::min(c.visits,12u)*8.f;return 0;}
    float jumpBias(Point from,Point to)const{float score=0;for(const auto& e:edges)if(distance(from,e.from)<130&&distance(to,e.to)<130){score=std::clamp(35.f*float(e.ok)-45.f*float(e.fail),-160.f,140.f);break;}return score;}
    bool save(){
        if(!dirty||file.empty())return true;
        if(!writable)return false;
        const std::string tmp=file+".tmp";std::ofstream out(tmp,std::ios::trunc);
        if(!out)return false;
        out.precision(9);out<<"SLAIMEM 1 "<<cells.size()<<' '<<edges.size()<<'\n';
        for(const auto& c:cells)out<<c.p.x<<' '<<c.p.y<<' '<<c.p.z<<' '<<c.visits<<' '<<c.coins<<' '<<c.heals<<' '<<c.guards<<' '<<c.danger<<'\n';
        for(const auto& e:edges)out<<e.from.x<<' '<<e.from.y<<' '<<e.from.z<<' '<<e.to.x<<' '<<e.to.y<<' '<<e.to.z<<' '<<e.ok<<' '<<e.fail<<'\n';
        out.close();if(!out){std::remove(tmp.c_str());return false;}
        std::error_code ec;std::filesystem::rename(tmp,file,ec);if(ec){std::remove(tmp.c_str());return false;}dirty=false;return true;
    }
    void open(const std::string& path){
        cells.clear();edges.clear();file=path;dirty=false;writable=true;
        std::error_code ec;const bool exists=std::filesystem::exists(file,ec);if(ec){writable=false;return;}if(!exists)return;
        std::ifstream in(file);std::string magic;int version=0;size_t nc=0,ne=0;
        if(!(in>>magic>>version>>nc>>ne)||magic!="SLAIMEM"||version!=1||nc>maxCells||ne>maxEdges){writable=false;return;}
        std::vector<Cell> a;std::vector<Edge> b;
        for(size_t i=0;i<nc;++i){Cell c;if(!(in>>c.p.x>>c.p.y>>c.p.z>>c.visits>>c.coins>>c.heals>>c.guards>>c.danger)||!valid(c.p)||std::max({c.visits,c.coins,c.heals,c.guards,c.danger})>10000){writable=false;return;}a.push_back(c);}
        for(size_t i=0;i<ne;++i){Edge e;if(!(in>>e.from.x>>e.from.y>>e.from.z>>e.to.x>>e.to.y>>e.to.z>>e.ok>>e.fail)||!valid(e.from)||!valid(e.to)||e.ok>10000||e.fail>10000){writable=false;return;}b.push_back(e);}
        cells=std::move(a);edges=std::move(b);
    }
};
inline std::string mapPath(const std::string& profile,int world,const std::string& name){uint32_t h=2166136261u;for(unsigned char c:name){h^=c;h*=16777619u;}return profile+".memory."+std::to_string(world)+"."+std::to_string(h)+".dat";}
// Pace decisions are held by the caller and based on distance/need, not frame rolls.
inline bool seekGuard(int hp,int maxHp,int coins,int capacity){return hp>0&&maxHp>0&&hp*100>=maxHp*35&&(coins<capacity||hp<maxHp);}
inline bool runForReward(float distance,bool heal,int hp,int maxHp){return distance>420.f||(heal&&hp*2<maxHp&&distance>170.f);}
}
