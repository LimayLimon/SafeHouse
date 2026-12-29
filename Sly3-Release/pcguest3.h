#pragma once
#include <glm/vec3.hpp>
struct LO;
struct SW;
struct GUARD;
// Independent, opt-in player controller. No asset data or mission scripts.
bool FGuestPlayer3(const LO* p);
bool FGuestBaron3(const LO* p);
bool FGuestEcto3(const LO* p);
// Ecto-only hit recovery: reserve the reaction at the first accepted HP loss.
bool FGuestBaronDamageProtected3(const LO* p);
void NoteGuestBaronDamage3(const LO* p,int oldHp,int newHp);
bool FGuestEctoDamageProtected3(const LO* p);
void NoteGuestEctoDamage3(const LO* p,int oldHp,int newHp);
LO* PloGuestPlayer3();
LO* PloGuestOriginalPlayer3();
bool FGuestAim3();
bool FGuestIdleReady3();
bool FGuestJumpSelect3();
bool BeginGuestPlayer3(SW* sw, LO* p, LO* originalPlayer, bool tsao=false, bool ecto=false, bool baron=false);
void EndGuestPlayer3(SW* sw);
bool StepGuestPlayer3(GUARD* pg);
bool FGuestJumpTarget3(glm::vec3* target);
bool FGuestJumpCursor3(glm::vec3* target);
bool FPlanGuestJump3(const glm::vec3& from,glm::vec3* goal,glm::vec3* velocity,float* duration,float gravity,float maxSpan=2000.f,float maxRise=1500.f,float maxApex=2000.f);
bool FGuestClearLine3(const glm::vec3& a,const glm::vec3& b);

bool FGuestCombatClear3(const glm::vec3& a,const glm::vec3& b,const LO* from,const LO* to);

bool FGuestWet3(const glm::vec3& q);
bool FGuestFooting3(glm::vec3* q);

void SetGuestScriptHud3(LO* p);
bool FGuestScriptHud3(const LO* p);
