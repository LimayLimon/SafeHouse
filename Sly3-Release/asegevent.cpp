#include "regionids.h"
// The ASEG events the world side handles (asega.h g_pfnAsegaEventOther; orig 0x00131290's kinds): 7 / 8 an
// object added / removed (0x210338: by its oid around the animation's object, faded over ag[0] when an ALO,
// 0x1F7C68 / 0x1F7BF8; reversed while the animation plays backwards).

#include "pcguest3.h"
#include "pcloader.h"
#include "activate.h"
#include "game/sly3.h"
#include "worldglobals.h"
#include "alo.h"
#include "screenrt.h"
#include "actor.h"
#include "rumble.h"
#include "animfind.h"
#include "aseg.h"
#include "asega.h"
#include "clock.h"
#include "shd.h"
#include "sm.h"
#include "brx.h"
#include "cls.h"
#include "cm.h"
#include "emitter.h"
#include "objmethod.h"
#include "sw.h"
#include "sound.h"
#include <array>
#include <random>
#include <unordered_set>
#include "guard.h"
#include "xf.h"
#include "pccharacter.h"
#include "combo3.h"
#include "game/scptgame3.h"
#include "pe.h"
#include "debugmenu.h"
#include "projectile.h"
#include "update.h"   // (PC addition, debug menu only: Carmelita's moveset)
#include <algorithm>
#include <bit>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unordered_map>

// orig 0x001DFD58 (a SCPT object's start; set by the SCPT side)
constinit void (*g_pfnStartScpt)(LO* plo, int n) = nullptr;

namespace
{
LO* PloAround(LO* ploOwner, OID oid)
{
    // orig 0x210338: PloFindSwObject(4, oid, owner), including the owner itself (0x15E3E8).
    // Pooled objects share an OID: a death event must fade its own instance, not the first global match.
    return PloFindSwNearest(ploOwner, oid);
}

// orig 0x001F7D90 / 0x001F7D10: the fade's speed and value (0: removed, else added back)
void SetFade(ALO* palo, float gValue, bool fValue, float dg)
{
    palo->dgFade = dg;
    if (!fValue) return;
    palo->gFade = gValue;
    if (gValue <= 0.0f) RemoveLo(g_psw, palo);
    else AddLo(g_psw, palo);
}

// orig 0x00210338
void AddRemoveByOid(bool fOn, OID oid, LO* ploOwner, float g)
{
    LO* plo = PloAround(ploOwner, oid);
    if(FDebugEncounterInstance(ploOwner) && (!plo || !FLoInParentChain(plo,ploOwner))) return;
    if (std::getenv("SLY2N_ADDREMDBG"))
        std::printf("addrem t %.3f on %d oid %d owner %d -> %p cid 0x%X parent %d\n", g_clock.t, int(fOn), oid, ploOwner ? ploOwner->oid : -1, (void*)plo,
                    plo ? plo->Cid() : 0, plo && plo->paloParent ? plo->paloParent->oid : -1);
    SwitchLoFaded(plo, fOn, g);
}
}  // namespace

// orig 0x001F7D90: the fade's rate (+0x130); a nonzero one also puts the object in the world (vt slot 8) and turns
// its update on (+0x40 | 2: UpdateAlo runs the fade, which removes it at 0)
void SetFadeRate(ALO* palo, float dg)
{
    if (dg != 0.0f)
    {
        AddLo(g_psw, palo);
        if (palo->iupd >= 0) g_psw->aupd[static_cast<size_t>(palo->iupd)].grf |= 2;
        else palo->grfUpd |= 2;
    }
    palo->dgFade = dg;
}

// orig: 0x001F7BF8 (the authored fade-out duration, also exposed by splice method 127) (orig3: 0x2412C8, the same C in the Sly 3 decomp)
void FadeAloOut(ALO* palo, float dt)
{
    if (dt <= 0.0f) SetFade(palo, 0.0f, true, 0.0f);
    else SetFadeRate(palo, -1.0f / dt);
}

// orig: 0x001F7C68 (fade in; a removed object starts at zero after AddLo resets it)
void FadeAloIn(ALO* palo, float dt)
{
    if (dt <= 0.0f) SetFade(palo, 1.0f, true, 0.0f);
    else
    {
        if (palo->fRemoved)
        {
            AddLo(g_psw, palo);
            palo->gFade = 0.0f;
        }
        SetFadeRate(palo, 1.0f / dt);
    }
}

// PAL 0x19977C..0x19979C sets the starting opacity, adds the instance, then
// starts the fade. A reused instance can have its update disabled. FadeAloIn
// re-enables it in the active table or in the flags pending registration.
void FadeInSpawnedAlo3(ALO* palo)
{
    SetFade(palo, 0.01f, true, 0.0f);
    FadeAloIn(palo, 0.5f);
}

// orig 0x00210338's part after the find (also the SCPT commands 0x2C / 0x2D)
void SwitchLoFaded(LO* plo, bool fOn, float g)
{
    if (!plo) return;
    if (g != 0.0f && FCidDerivedFrom(plo->Cid(), S3CID(0x30)))
    {
        ALO* palo = static_cast<ALO*>(plo);
        if (fOn) FadeAloIn(palo, g);
        else FadeAloOut(palo, g);
        return;
    }
    if (fOn) AddLo(g_psw, plo);
    else RemoveLo(g_psw, plo);
}

namespace
{
// orig: the ASEGA's +0x5C (a looping event sound kept while it plays)
std::unordered_map<const ASEGA*, CSndRef>& MpSndAsega()
{
    static std::unordered_map<const ASEGA*, CSndRef> s_mp;
    WORLD_TABLE_LOCAL(s_mp);   // (PC: moved aside while a kept world loads, worldglobals.h)
    return s_mp;
}
// One successful vocal start per attack clip, even if the script marker
// fires after the clip's start callback.
std::unordered_set<const ASEGA*>& SetEncounterSongClips()
{
    static std::unordered_set<const ASEGA*> clips;
    WORLD_TABLE_LOCAL(clips);
    return clips;
}
std::unordered_set<const ASEGA*>& SetEncounterActiveSongClips()
{
    static std::unordered_set<const ASEGA*> clips;
    WORLD_TABLE_LOCAL(clips);
    return clips;
}
}  // namespace

bool FEncounterSongInProgress3(const LO* plo)
{
    for(const ASEGA* a:SetEncounterActiveSongClips())
        if(a && a->palo==plo && a->paseg && !FAsegaRetracted(a) &&
           a->t < PasegdOf(a->paseg)->tMax - 0.001f) return true;
    return false;
}
void PlayEncounterVocal3(ASEGA* a)
{
    if (!a || !a->palo || !FDebugEncounterActor(a->palo) || SetEncounterSongClips().count(a)) return;
    if(SetEncounterActiveSongClips().insert(a).second){
        NoteEncounterSongAttempt3(a->palo);
        StopEncounterAmbientVoice3();
    }
    static std::mt19937 rng(0xE1201366u);
    static int last=-1;
    std::array<int,3> ids{1366,1367,1368};
    std::shuffle(ids.begin(),ids.end(),rng);
    if(auto it=std::find(ids.begin(),ids.end(),last); it!=ids.end()) std::iter_swap(it,ids.end()-1);
    for(int id:ids) {
        if(FPlayEncounterVoice3(id,a->palo,nullptr,1)) {
            SetEncounterSongClips().insert(a);
            last=id;
            return;
        }
    }
}
// orig3: 0x25DB38's pitch terms (Sly 2's 0x210740 used the shrink controller's value instead): a STEPGUARD source
// (Sly 3 cid 0x3A) adds its option 498's field +0x11DC (EOPID 371, a per-guard pitch) and 1.0 while it is shrunk (its
// mode +0x112C 14 / 16: the native modes 8 / 13, guard.cpp SetGuardMode); then SW +0x4F50 (no writer in the executable:
// 0). SLY3_ASEGPITCH2=1: Sly 2's rule (clamp(2 - 2 x scale, 0, 1)), as before
float GSoundPitchOffset(LO* pso)
{
    float g = 0.0f;
    if (!pso || !FCidDerivedFrom(pso->Cid(), S3CID(0x38))) return g;
    const GUARD* pg = PguardFromLo(pso);
    if (static const bool s_fSly2 = std::getenv("SLY3_ASEGPITCH2") != nullptr; s_fSly2)
    {
        if (pg && pg->pscaleFC4) g += std::clamp(2.0f - 2.0f * pg->pscaleFC4->pos.x / pg->gScale3, 0.0f, 1.0f);
        return g;
    }
    g += std::bit_cast<float>(pso->U32Field(0, 0x11DC, 0));
    if (pg && (pg->nMode == 8 || pg->nMode == 13)) g += 1.0f;
    return g;
}

// (at a world's load: the old world's ASEGAs are freed, and a new ASEGA at a freed one's address must not inherit
// its sound)
static std::unordered_map<const ASEGA*,std::vector<CSndRef>>& GuestSongSounds(){
    static std::unordered_map<const ASEGA*,std::vector<CSndRef>> sounds;
    return sounds;
}
static void StopGuestSongSounds(const ASEGA* a){
    auto& m=GuestSongSounds();auto it=m.find(a);
    if(it==m.end())return;
    for(auto& snd:it->second)if(snd)snd->Stop(0.0f);
    m.erase(it);
}
void ResetAsegaSounds()
{
    SetEncounterSongClips().clear();
    SetEncounterActiveSongClips().clear();
    for(auto& item:GuestSongSounds())for(auto& snd:item.second)if(snd)snd->Stop(0.0f);
    GuestSongSounds().clear();
    MpSndAsega().clear();
}
// orig: 0x00130B18's 0x258040(+0x5C, 0): a retracted ASEGA lets its kept looper go (not stopped: a stop is an event of
// its clip), so a later ASEGA at the same address neither stops nor replaces it
void ReleaseAsegaSound(const ASEGA* pasega) {
    StopGuestSongSounds(pasega);
    SetEncounterSongClips().erase(pasega);
    const bool wasSong=SetEncounterActiveSongClips().erase(pasega)!=0;
    if(wasSong && pasega && pasega->palo && !FEncounterSongInProgress3(pasega->palo)){
        // Retraction is the real cancellation signal, e.g. a hit reaction.
        // A hit that does not interrupt the animation leaves the vocal alone.
        StopEncounterSongVoice3(pasega->palo);
        NoteEncounterSongEnded3(pasega->palo);
        std::printf("encounter song: clip ended/retracted; vocal stopped\n");
    }
    if(pasega&&FGuestPlayer3(pasega->palo)){
        auto it=MpSndAsega().find(pasega);
        if(it!=MpSndAsega().end()&&it->second)it->second->Stop(0.0f);
    }
    MpSndAsega().erase(pasega);
}
namespace
{

// orig 0x00210740 (event kind 0: the sound idSnd at the object id (-1: the ASEGA's), falloff [x, y], volume k, pitch
// g plus GSoundPitchOffset; a looper kept by the ASEGA)
void PlayAsegaSound(ASEGA* pasega, LO* ploOwner, const ASEGEV* pev)
{
    const int idSnd = pev->an[0];
    if (idSnd == -1) return;
    if (FPcCarm(pasega->palo)) return;   // (PC addition, debug menu only: Sly's steps muted under Carmelita's, pccharacter.h)
    LO* pso = pev->an[1] == -1 ? static_cast<LO*>(pasega->palo) : PloAround(ploOwner, pev->an[1]);
    if(FDebugEncounterInstance(ploOwner) && (!pso || !FLoInParentChain(pso,ploOwner))) pso=ploOwner;
    if (static const char* s_sz = std::getenv("SLY2N_SNDSTART"); s_sz && std::atoi(s_sz) == idSnd)   // (debug)
        std::printf("aseg sound %d: aseg %d asega %p palo %d source an1 %d -> %d (cid 0x%X inworld %d) falloff %d %d vol %.2f pitch %.2f\n", idSnd,
                    pasega->paseg ? pasega->paseg->oid : -1, static_cast<void*>(pasega), pasega->palo ? pasega->palo->oid : -1, pev->an[1],
                    pso ? pso->oid : -1, pso ? int(pso->Cid()) : 0, pso ? int(pso->fInWorld) : -1, pev->an[2], pev->an[3], pev->ag[2], pev->ag[0]);
    // A foreign Panda animation must address its own installed bank, not
    // the same numeric sound in Venice or another destination.
    CSnd* psnd = IwrecOfPcCopy(ploOwner)==23 ? PsndNewGuestBank3(ploOwner,idSnd) : PsndNewPlain(idSnd);
    if(!psnd)return;
    psnd->SetSource(pso);
    psnd->SetFalloff(static_cast<float>(pev->an[2]), static_cast<float>(pev->an[3]));
    psnd->SetVolume(pev->ag[2]);
    psnd->SetPitch(pev->ag[0] + GSoundPitchOffset(pso));
    psnd->SetDoppler(pev->ag[1]);   // orig3 0x25DB38: 0x245130(snd, the event's second float)
    if (psnd->Kind() == 2) MpSndAsega()[pasega] = CSndRef(psnd);
}

// orig 0x002108E8 (event kind 1: the kept sound stopped when it is id (-1: any)) (orig3: 0x25DCA8, the same code in Sly 3)
void StopAsegaSound(ASEGA* pasega, int id)
{
    auto it = MpSndAsega().find(pasega);
    if (it == MpSndAsega().end() || !it->second) return;
    CSndPlain* p = dynamic_cast<CSndPlain*>(it->second.get());
    if (id != -1 && (!p || p->m_sfxid != id)) return;
    it->second->Stop(0.0f);
    MpSndAsega().erase(it);
}

void OnAsegaEvent(ASEGA* pasega, ASEGEV* pev)
{
    LO* ploOwner = pasega->palo ? static_cast<LO*>(pasega->palo) : static_cast<LO*>(pasega->paseg);  // 0x131270
    if(FGuestPlayer3(pasega->palo)){
        auto own=[&](int oid)->LO*{
            if(oid==-1)return ploOwner;
            LO* q=PloFindSwChild(ploOwner,oid);
            return q&&FLoInParentChain(q,ploOwner)?q:nullptr;
        };
        if(pev->kind==0){
            if(pasega->svt<0.f||!ploOwner->fInWorld)return;
            const int id=pev->an[0];
            // Jump SFX are played by the guest controller at actual takeoff/landing.
            // Suppress authored timed/end sounds here to avoid duplicated or unrelated effects.
            if(pasega->paseg&&(pasega->paseg->oid==25221||sly3::OidToUsa(pasega->paseg->oid)==25221)){
                if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest jump: suppressed SFX %d\n",id);
                return;
            }
            CSnd* snd=PsndNewGuestBank3(ploOwner,id);
            if(!snd){
                if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest av: missing origin SFX %d clip %d\n",id,pasega->paseg->oid);
                return;
            }
            LO* source=own(pev->an[1]);
            if(!source||!source->fInWorld)source=ploOwner;
            if(!FCidDerivedFrom(source->Cid(),S3CID(0x30)))source=ploOwner;
            snd->SetSource(source);
            snd->SetFalloff(float(pev->an[2]),float(pev->an[3]));
            snd->SetVolume(pev->ag[2]);
            snd->SetPitch(pev->ag[0]+GSoundPitchOffset(source));
            snd->SetDoppler(pev->ag[1]);
            if(pasega->paseg&&sly3::OidToUsa(pasega->paseg->oid)==145527){
                auto& a=GuestSongSounds()[pasega];
                if(a.size()<128)a.emplace_back(snd);
            }
            if(snd->Kind()==2){
                auto& slot=MpSndAsega()[pasega];
                if(slot)slot->Stop(0.0f);
                slot=CSndRef(snd);
            }
            if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest av: SFX %d clip %d source %d\n",id,pasega->paseg->oid,source->oid);
        }else if(pev->kind==1){
            StopAsegaSound(pasega,pev->an[0]);
        }else if(pev->kind==17&&pasega->svt>=0.f&&ploOwner->fInWorld){
            if(pasega->paseg&&sly3::OidToUsa(pasega->paseg->oid)==148058){
                const auto* d=PasegdOf(pasega->paseg);
                if(d&&pev->t>=d->tMax*.45f)return; // landing effect is placed by the guest controller
            }
            LO* effect=own(pev->an[0]);
            const bool ok=effect&&FPeOneShot(effect)&&FTriggerPeFromGuestAnimation3(effect,ploOwner);
            if(std::getenv("SLY3_GUESTAVDBG"))std::printf("guest av: PE %d clip %d %s\n",pev->an[0],pasega->paseg->oid,ok?"started":"unavailable or not owned");
        }
        // No script, camera, projectile, explosion, HUD timer, collision or object-add events.
        return;
    }
    const bool fReverse = pasega->svt < 0.0f;
    static const bool s_fPrint = std::getenv("SLY2N_TASKDEBUG") != nullptr;
    if (s_fPrint)
        std::fprintf(stderr, "aseg event kind %d oid %d g %.3f (aseg %d object %d svt %.2f)\n", pev->kind, pev->an[0], pev->ag[0],
                     pasega->paseg ? pasega->paseg->oid : -1, pasega->palo ? pasega->palo->oid : -1, pasega->svt);
    switch (pev->kind)
    {
    case 0: PlayAsegaSound(pasega, ploOwner, pev); break;
    case 1: StopAsegaSound(pasega, pev->an[0]); break;
    // orig: 0x00131290 case 2 -> 0x0014F750 JoltCm(the camera, the jolt's kind (an S16 word)): e.g. the elephants'
    // stomps in Elephant Rampage's crawl scene (ASEG 106965 at 1.17 s and 3 s, with the rumbles); natively dropped
    case 2: JoltCm(&g_cm, pev->an[0]); break;
    case 7:
    case 8: AddRemoveByOid((pev->kind == 7) != fReverse, pev->an[0], ploOwner, pev->ag[0]); break;
    case 4:
        // an ASEG played (0x12F9B8 from 0), a script object (cid 0x72) started (0x1DFD58: the actors' SCPT)
        if (LO* plo = PloAround(ploOwner, pev->an[0]))
        {
            if(FDebugEncounterInstance(ploOwner) &&
               (!FLoInParentChain(plo,ploOwner) || FCidDerivedFrom(plo->Cid(), S3CID(0x72)))) break;
            if (static const bool s_f = std::getenv("SLY3_ASEG4PRINT") != nullptr; s_f)
                std::printf("aseg4: aseg %d object %d -> %d cid 0x%X scripts %d\n", pasega->paseg ? pasega->paseg->oid : -1, ploOwner ? ploOwner->oid : -1, plo->oid, unsigned(plo->Cid()), int(FScripts3Active()));
            if (FCidDerivedFrom(plo->Cid(), S3CID(0x6D))) ApplyAseg(static_cast<ASEG*>(plo), nullptr, 0.0f, 1.0f, 0, nullptr);
            // (Sly 3: 0x138270 case 4 starts a SCPT (0x87) with 0x225EE8(scpt, 0): the Sly 3 runner (scptgame3); the copied
            // Sly 2 starter found no Sly 2 script and nothing ran, e.g. the prize / loot hold-up clip 751's title card
            // script 7333 (card 7331, strings 849 / 850), s3-ui round 4)
            else if (FCidDerivedFrom(plo->Cid(), S3CID(0x72)) && FScripts3Active())
            {
                if (static const bool s_f = std::getenv("SLY3_SCPTPRINT") != nullptr; s_f)
                    std::printf("scpt3: aseg %d (object %d) starts SCPT %d\n", pasega->paseg ? pasega->paseg->oid : -1, ploOwner ? ploOwner->oid : -1, plo->oid);
                StartScptOfLo3(plo, nullptr);
            }
            else if (FCidDerivedFrom(plo->Cid(), S3CID(0x72)) && g_pfnStartScpt) g_pfnStartScpt(plo, 0);
            // (Sly 3's 0x138270 case 4 adds: a fade object (0x8A, StartFadeLo 0x17D7D0) and a projectile (0x59, 0x14CE20))
            else if (FCidDerivedFrom(plo->Cid(), S3CID(0x74))) StartFadeLo(plo);
            else if (FCidDerivedFrom(plo->Cid(), S3CID(0x4F))) EndProjectileNow(static_cast<ALO*>(plo));
        }
        break;
    case 13: case 14: case 15: case 16:
    {
        // 0x210408 / 0x2104A0: the object (an[0], -1: the ASEGA's own) shown / hidden by its mesh group an[1]
        // (0x1F6978 / 0x1F69F8), or its collision entries an[1] on / off (0x1F6AC8 / 0x1F6B48); reversed backwards
        const bool fOn = ((pev->kind == 13 || pev->kind == 15) != fReverse);
        LO* plo = pev->an[0] == -1 ? static_cast<LO*>(pasega->palo) : PloAround(ploOwner, pev->an[0]);
        if (!plo || !FCidDerivedFrom(plo->Cid(), S3CID(0x30))) break;
        if(FDebugEncounterInstance(ploOwner) && !FLoInParentChain(plo,ploOwner)) break;
        if (static const char* s_szOid = std::getenv("SLY2N_SCENEOID"); s_szOid && plo->oid == std::atoi(s_szOid))
            std::printf("asegev kind %d an %d %d aseg %d asega palo %d owner %d t %.3f ev.t %.3f rev %d\n", pev->kind, pev->an[0], pev->an[1],
                        pasega->paseg ? pasega->paseg->oid : -1, pasega->palo ? pasega->palo->oid : -1, ploOwner ? ploOwner->oid : -1, g_clock.t, pev->t, int(fReverse));
        if (pev->kind <= 14) ShowAloGlobs(static_cast<ALO*>(plo), pev->an[1], fOn);
        else SetAloSoesByTag(static_cast<ALO*>(plo), pev->an[1], fOn);
        break;
    }
    case 17:
    {
        // orig: 0x00210538 (an authored explosion, optionally with a source / touched object and scale)
        LO* ploEffect = PloAround(ploOwner, pev->an[0]);
        if (!ploEffect) break;
        // (Sly 3: 0x25D940 starts a particle effect (PE 0x2D) instead: 0x1FE728, the effects code's TriggerPe)
        if (FCidDerivedFrom(ploEffect->Cid(), sly3::CID_PE))
        {
            // (m_ext's turrets play ASEG 42872, whose event launches 16965's kind-2 RIPs: once relaunched without end by
            // the trails, now bounded (s3-prologue round 4: 0..96 RIPs along prologue_rope, as main's own count). The
            // particles draw from their own random stream (the survey's played routes keep the game's stream);
            // SLY3_ASEGPE=0 turns these effects off (debug).)
            static const bool s_fOn = [] { const char* psz = std::getenv("SLY3_ASEGPE"); return !psz || std::atoi(psz) != 0; }();
            if (s_fOn && (!pasega->palo || pasega->palo->fInWorld)) {
                if(PloDebugEncounterRoot(ploOwner)) TriggerPeFromEncounterAnimation(ploEffect,ploOwner);
                else TriggerPeFromAnimation(ploEffect);
            }
            break;
        }
        BURSTPARAMS bp;
        bp.grf = 1;
        bp.plo = pev->an[1] != -1 ? PloAround(ploOwner, pev->an[1]) : nullptr;
        if (!bp.plo) bp.plo = ploEffect;
        if(LO* root=PloDebugEncounterRoot(ploOwner);root && !FLoInParentChain(bp.plo,root))
            bp.plo=root;
        if (pev->an[2] != -1)
        {
            bp.ploTouch = PloAround(ploOwner, pev->an[2]);
            if (bp.ploTouch) bp.grf |= 0x20;
        }
        if (pev->ag[0] != 1.0f)
        {
            bp.g8 = pev->ag[0];
            bp.grf |= 0x18;
        }
        ExplodeLo(ploEffect, &bp);
        break;
    }
    case 20: SetEyesClosedOf(ploOwner, pev->an[0], pev->an[1], pev->ag[0]); break;  // 0x210678 (the eyes)
    case 3:
    {
        // 0x187E28 (rumk, dt)
        char sz[64];
        std::snprintf(sz, sizeof(sz), "aseg %d event 3, object %d", pasega->paseg ? pasega->paseg->oid : -1,
                      pasega->palo ? pasega->palo->oid : -1);
        TriggerJoyRumbleRumk(pev->an[0], pev->ag[0], sz);
        break;
    }
    case 24:
        // 0x143090 (Sly 3 0x155AB8, on a player-derived actor): the head's look ranges from the event's 24 bytes:
        // pan (+0x1120), tilt (+0x1128), the roll at the pan's ends (+0x1130) (Sly 3 actor +0x11F0..)
        if (ACTOR* pa = pasega->palo && FCidDerivedFrom(pasega->palo->Cid(), S3CID(0x34)) ? PactorFromLo(pasega->palo) : nullptr)
        {
            std::memcpy(pa->lmPan, pev->ab.data(), 8);
            std::memcpy(pa->lmTilt, pev->ab.data() + 8, 8);
            std::memcpy(&pa->g1130, pev->ab.data() + 16, 4);
            std::memcpy(&pa->g1134, pev->ab.data() + 20, 4);
        }
        break;
    // 18 / 19: the HUD timer (0x1618F8 / 0x161958; Sly 3 0x185420 at the ASEGA's time / 0x185480)
    case 18: if(!FDebugEncounterInstance(ploOwner)) StartHudTimer(pasega->t, g_psw); break;
    case 19: if(!FDebugEncounterInstance(ploOwner)) StopHudTimer(); break;
    // 25 / 26 (orig3 0x138270): the actor's combo definition an[0] (found by kind 1) put first in its combo list
    // +0x10EC (0x1399F0) / taken out (0x1399A0); reversed backwards. The Guru's disappearance (clip 34997) chains its
    // definitions so.
    case 25: case 26:
        if (FScripts3Active() && pasega->palo && FCidDerivedFrom(pasega->palo->Cid(), S3CID(0x34)))
            if (ACTOR* pa = PactorFromLo(pasega->palo))
                sly3::SetCombo3Listed(pa, pev->an[0], (pev->kind == 25) != fReverse);
        break;
    // 22 / 23: 0x241A38 (the object's +0xA4 picked from its list +0xA0 by id, -1 none)
    default: ++g_cAsegaEventDropped; break;
    }
}

struct INITASEGEVENTS
{
    INITASEGEVENTS()
    {
        g_pfnAsegaEventOther = OnAsegaEvent;
        // orig: 0x00105B68 (option 244) -> 0x0015C150: burst through slot 51 with empty parameters.
        RegisterObjectMethod(0x105B68, [](LO* plo, const std::vector<CRef>&) {
            ExplodeLo(plo);
            return CRef(TAGK_Void);
        });
        // orig: 0x00105BE0 (option 616) -> 0x0015C198: the scripted
        // parameterized burst uses the same slot51 parameter block.
        RegisterObjectMethod(0x105BE0, [](LO* plo, const std::vector<CRef>& a) {
            BURSTPARAMS bp;
            bp.grf = static_cast<uint32_t>(NArg(a, 0));
            bp.plo = PloArg(a, 1);
            if (a.size() > 2) bp.dir = a[2].GetVector();
            if (a.size() > 3) bp.pos = a[3].GetVector();
            bp.g8 = GArg(a, 4);
            bp.gC = GArg(a, 5);
            ExplodeLo(plo, &bp);
            return CRef(TAGK_Void);
        });
        // orig: 0x00101108 / 0x00101190 (EOPIDs 55 / 56, options 127 / 128)
        RegisterObjectMethod(0x101108, [](LO* plo, const std::vector<CRef>& a) {
            if (FCidDerivedFrom(plo->Cid(), S3CID(0x30))) FadeAloOut(static_cast<ALO*>(plo), GArg(a, 0));
            return CRef(TAGK_Void);
        });
        RegisterObjectMethod(0x101190, [](LO* plo, const std::vector<CRef>& a) {
            if (FCidDerivedFrom(plo->Cid(), S3CID(0x30))) FadeAloIn(static_cast<ALO*>(plo), GArg(a, 0));
            return CRef(TAGK_Void);
        });
        // EOPID 114 (option 222, a float field at ASEG +0x74, read only): the clip's length tMax. Mojo Trap Action's
        // switches (use 59310's s0) set their reload (+1590) from 1 / max(crusher clip 32560's length, option 1591),
        // which the lever's return clip 60051 takes as its speed: without it the traps re-armed after 1.3 s, not 5 s
        RegisterObjectGetter(114, [](LO* plo) {
            CRef r;
            if (FCidDerivedFrom(plo->Cid(), S3CID(0x6D))) r.SetF32(PasegdOf(static_cast<ASEG*>(plo))->tMax);
            return r;
        });
        // orig: 0x001F7D90 (EOPID 58, option 130): the authored fade rate also enables updates.
        RegisterObjectSetter(58, [](LO* plo, const CRef& r) {
            if (FCidDerivedFrom(plo->Cid(), S3CID(0x30))) SetFadeRate(static_cast<ALO*>(plo), GArg({r}, 0));
        });
    }
} s_initasegevents;
}
