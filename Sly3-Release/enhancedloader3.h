#pragma once
#include "pcloader.h"

// Source descriptors for the optional enhanced profiles. This contains no
// bundled game assets: all resources remain in the user's installed world files.
enum class EnhancedCharacter3 { Carmelita, Octavio, PandaKing, Tsao, Ecto, Baron, Count };
struct EnhancedSource3 {
    EnhancedCharacter3 character;
    const char* name;
    int world, job, checkpoint;
    const char* group;
    int cid, oidUsa; // -1 when the exact group and class identify the template
    bool residentPreferred;
};
const EnhancedSource3& EnhancedSourceDef3(EnhancedCharacter3 character);
bool FEnhancedWorldKeys3(int world,int* job,int* checkpoint);
PCKWS RequestEnhancedSource3(EnhancedCharacter3 character);
PCKWS EnhancedSourceState3(EnhancedCharacter3 character);
LO* PloEnhancedTemplate3(SW* running,int runningWorld,EnhancedCharacter3 character);
SW* PswEnhancedResourceOrigin3(SW* running,const LO* object);
// Resolve a retained object's resource by nearest ancestor, then unique
// source group, then unique source world. An ambiguous match is rejected.
LO* PloEnhancedScopedResource3(SW* source,const LO* context,int oid,int cid=0);
