#pragma once
#include <glm/vec3.hpp>
struct LO;
struct SW;
struct GUARD;
// Independent, opt-in player controller. No asset data or mission scripts.
bool FGuestPlayer3(const LO* p);
bool FGuestAim3();
bool FGuestIdleReady3();
bool FGuestJumpSelect3();
bool BeginGuestPlayer3(SW* sw, LO* p);
void EndGuestPlayer3(SW* sw);
bool StepGuestPlayer3(GUARD* pg);
bool FGuestJumpTarget3(glm::vec3* target);
bool FPlanGuestJump3(const glm::vec3& from,glm::vec3* goal,glm::vec3* velocity,float* duration,float gravity);
bool FGuestClearLine3(const glm::vec3& a,const glm::vec3& b);
