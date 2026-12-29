#pragma once

#include <glm/vec3.hpp>

// The thrown objects (class 0x4F and its variants: the guards' strikes, Bentley's darts): projectile.cpp.

struct ALO;
struct LO;

// orig 0x13BC60: the launcher that threw it (+0x200)
void SetProjectileLauncher(ALO* palo, LO* plaunch);
// orig 0x13B860 (orig3 0x14CE20): the projectile's end now (its blast)
void EndProjectileNow(ALO* palo);
// (Sly 3: +0x1E8, the owner 0x161610 sets: the guards' hit handler 0x251C08 ignores their own owner's) null: none
LO* PloProjectileLauncher(LO* plo);
// (Bentley's darts, 0x1357C0) the flight ends within g (0x13B5C8); the contact kind the end sends (0: its +0x1EC)
void ExpireProjectileIn(ALO* palo, float g);
void SetProjectileFilter(ALO* palo, unsigned grf);

// orig 0x1B2398 / 0x1D6B00: target's local aim point under its predicted transform chain.
glm::vec3 PredictProjectileAim(LO* target, const glm::vec3& point, float dt);
// orig 0x1B1E38: after the ALO's removal, release the flight animation and motion controller.
void OnRemoveMissile(LO* plo);

struct PROJECTILEWATERMSG { LO* water; LO* target; };

int OidGuestWaveEffect3(LO* p);
bool FLaunchGuestWave3(ALO* q,LO* actor,LO* effect,const glm::vec3& origin,const glm::vec3& direction,bool useNativeDamage=false);
bool FGuestWaveVisual3(const LO* q);
void PrepareGuestWaveSlot3(ALO* q);

// Independent ballistic guest launch; preserves authored gravity, contact and damage fields.
bool FLaunchGuestBallistic3(ALO* q, LO* actor, LO* effect, const glm::vec3& origin, const glm::vec3& velocity, float fuseSeconds=0.f, int blastDamage=0);

// Imported Panda King's installed homing missile, independent of the source map's scripts.
bool FLaunchPandaRocket3(ALO* q, LO* actor, LO* target, const glm::vec3& origin, const glm::vec3& point);
