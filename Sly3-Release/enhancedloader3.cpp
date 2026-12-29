#include "enhancedloader3.h"
#include "game/sly3.h"
#include "lo.h"
#include "alo.h"
#include "glob.h"
#include "sw.h"
#include "regionids.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace {
using C=EnhancedCharacter3;
constexpr std::array<EnhancedSource3,6> catalog{{
    {C::Carmelita,"Carmelita",3,2409,2413,"carmelita",sly3::CID_CARMELITA,28,true},
    {C::Octavio,"Octavio",3,2409,2413,"v_lion_boss",0x3e,139542,true},
    {C::PandaKing,"Panda King",23,-1,-1,"panda_king",sly3::CID_PANDA_KING,30,true},
    {C::Tsao,"Tsao",26,3584,3617,"npc_prince",0x41,-1,false},
    {C::Ecto,"Ecto",3,2409,2413,"ecto_swarmer",0x3a,56250,true},
    {C::Baron,"Baron Rojo",21,-1,3303,"npc_baron",0x3f,96174,false},
}};
static_assert(catalog.size()==static_cast<size_t>(C::Count));
LO* TemplateIn(SW* sw,const EnhancedSource3& def){
    if(!sw)return nullptr;
    LO* found=nullptr;
    for(const WE& we:sw->awe){
        std::string name=we.StrName();
        if(name.starts_with("FK$X"))name.erase(0,4);
        if(name!=def.group||we.cloLoaded<=0)continue;
        for(size_t i=0;i<std::min(size_t(we.cloLoaded),we.aplo.size());++i){
            LO* q=we.aplo[i];
            if(!q||q->Cid()!=def.cid||q->ploCloneOf||q->iclone!=0||q->paloParent)continue;
            if(def.oidUsa>=0&&q->oid!=sly3::OidFromUsa(def.oidUsa))continue;
            auto* a=dynamic_cast<ALO*>(q);
            if(!a||!a->pglobset||a->pglobset->aglob.empty())continue;
            if(found&&found!=q){std::printf("enhanced loader: ambiguous %s template\n",def.name);return nullptr;}
            found=q;
        }
    }
    return found;
}
}
const EnhancedSource3& EnhancedSourceDef3(EnhancedCharacter3 character){
    return catalog.at(static_cast<size_t>(character));
}
bool FEnhancedWorldKeys3(int world,int* job,int* checkpoint){
    for(const auto& def:catalog)if(def.world==world){
        if(job)*job=def.job;
        if(checkpoint)*checkpoint=def.checkpoint;
        return true;
    }
    return false;
}
PCKWS EnhancedSourceState3(EnhancedCharacter3 character){
    return PckwsKeptWorld(EnhancedSourceDef3(character).world);
}
PCKWS RequestEnhancedSource3(EnhancedCharacter3 character){
    const auto& def=EnhancedSourceDef3(character);
    if(PckwsKeptWorld(def.world)==PCKWS_None){
        SetPcKeptWorldKeys(def.world,def.job,def.checkpoint);
        RequestPcKeptWorld(def.world);
        std::printf("enhanced loader: requesting %s source %d\n",def.name,def.world);
    }
    return PckwsKeptWorld(def.world);
}
LO* PloEnhancedTemplate3(SW* running,int runningWorld,EnhancedCharacter3 character){
    const auto& def=EnhancedSourceDef3(character);
    if(def.residentPreferred&&runningWorld==def.world)
        if(LO* q=TemplateIn(running,def))return q;
    return TemplateIn(PswKeptWorld(def.world),def);
}
SW* PswEnhancedResourceOrigin3(SW* running,const LO* object){
    if(!object)return nullptr;
    const int world=IwrecOfPcResource3(object);
    // A foreign resource must never silently use the destination's OIDs.
    return world>=0?PswKeptWorld(world):running;
}
LO* PloEnhancedScopedResource3(SW* source,const LO* context,int oid,int cid){
    if(!source||!context||oid<0)return nullptr;
    while(context->ploCloneOf)context=context->ploCloneOf;
    const auto& objects=AploOfOid(source,oid);
    auto valid=[&](LO* q){return q&&q->oid==oid&&!q->ploCloneOf&&q->iclone==0&&(!cid||q->Cid()==cid);};
    auto unique=[&](auto predicate,bool& any)->LO*{
        LO* found=nullptr;bool ambiguous=false;any=false;
        for(LO* q:objects)if(valid(q)&&predicate(q)){
            any=true;if(found&&found!=q)ambiguous=true;else found=q;
        }
        return ambiguous?nullptr:found;
    };
    bool any=false;
    for(const LO* parent=context;parent;parent=parent->paloParent){
        LO* q=unique([&](LO* o){return FLoInParentChain(o,parent);},any);
        if(any)return q;
    }
    if(context->igrp>=0){
        LO* q=unique([&](LO* o){return o->igrp==context->igrp;},any);
        if(any)return q;
    }
    return unique([](LO*){return true;},any);
}
