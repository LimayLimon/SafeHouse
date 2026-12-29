// PC addition, not in the original game: other worlds' files loaded while the current world keeps running (debug menu
// only: pcloader.h).
#include "pcloader.h"
#include "enhancedloader3.h"
// Only the two RNG counters are needed here. Avoid the unrelated SMP type
// defined by xfmath.h; frame.h includes the splice SMP.
#include <cstdint>
extern uint32_t g_uRandState;
extern uint64_t g_cRandLibc;
#include "game/sly3.h"

#include "activate.h"
#include "audio.h"
#include "emitter.h"
#include "snd989.h"
#include "anim.h"
#include "asega.h"
#include "bone.h"
#include "glob.h"
#include "guard.h"
#include "brx.h"
#include "lo.h"
#include "shd.h"
#include "sound.h"
#include "spliceglue.h"
#include "sw.h"
#include "transition.h"
#include "update.h"
#include "worldaccess.h"
#include "worldglobals.h"
#include "game/task3.h"
#include "game/guru3.h"
#include "frame.h"
#include "gc.h"
#include "animfind.h"
#ifdef __SWITCH__
#include "../platform/switch/runtime.h"   // (AtGameEnd)
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

void ReleaseSwRuntimeTables();   // sw.cpp

namespace
{
struct KEPT
{
    int iwrec = -1;
    PCKWS pckws = PCKWS_None;
    FK fk{};
    std::future<std::vector<uint8_t>> fut;   // the background read
    SW* psw = nullptr;                       // never freed: its objects are drawn and pointed at until the game ends
    SHDS shds;                               // its textures and shaders (moved out of the game's tables)
    std::unordered_map<const ALO*, std::vector<std::vector<GLOBBONEBIND>>> mpaabind;   // its rest-pose bone bindings
    SOUNDMGR sound;                          // its music block (its bank's key, its sound table)
    bool fOwnBank = false;                   // its bank is not the running world's: loaded (hbank, loopers in sound)
    uint32_t hbank = 0;
};
std::vector<KEPT*> s_akept;
std::unordered_map<int, std::pair<int, int>> s_mpkeys;   // (Sly 3: SetPcKeptWorldKeys)
bool s_fWorldStarting = false;
std::unordered_map<const void*, int> s_mpsourceiwrec; // retained originals, lifetime of kept worlds
std::unordered_set<const LO*> s_statusGuestRoots;
uint64_t s_statusSerial=0;
std::unordered_map<const void*, int> s_mpcopyiwrec;   // the running world's copies' objects -> their kept world (sounds)   // between a world's load and its start (copies start with the world)

KEPT* PkFind(int iwrec)
{
    for (KEPT* p : s_akept)
        if (p->iwrec == iwrec) return p;
    return nullptr;
}

// (with the registering source file's name: kept in the files' name order, Linux's link order, so the hooks run in the
// same order on Windows, whose CRT runs the static initializers in reverse: PACKAGING.md section 7)
std::vector<std::pair<const char*, PCWORLDHOOKS>>& Ahooks()
{
    static std::vector<std::pair<const char*, PCWORLDHOOKS>> s_a;
    return s_a;
}

// The file's objects in a world of their own. While a world runs, the loader's global tables are moved aside first and
// moved back after (worldglobals.h): the running world sees nothing of it.
void Instantiate(KEPT* pk, std::vector<uint8_t> ab)
{
    const auto t0 = std::chrono::steady_clock::now();
    SW* pswRun = g_psw;
    // Loading an object library runs constructors that roll random variants.
    // They must not advance patrolling actors' random stream in the live world.
    const auto liveSeed = g_uRandState;
    const auto liveDraws = g_cRandLibc;
    const bool fCheck = pswRun && std::getenv("SLY2N_GLOBALDIFF");
    if (fCheck) SnapshotGlobalsForDiff();
    std::unique_ptr<WGSTASH> pstash = PwgStashWorldGlobals();   // (also inside a transition: the tables kept as they are)
    SW* psw = new SW();
    psw->filter = pk->iwrec;
    pk->psw = psw;
    std::size_t cbRead = 0, cbFile = 0;
    g_psoundKeptLoad = &pk->sound;   // (its music block read aside: the running world's bank and streams untouched)
    g_fKeptWorldLoad = true;
    // (Sly 3: its option block chosen by the keys asked for, sw.cpp; the running game's keys back after)
    const OID oidJobRun = g_gametasks3.oidJob, oidChkRun = g_gametasks3.oidChk;
    const OID oidJobKeptRun = g_gametasks3.oidJobKept; // LoadSwFromBrx consumes this key.
    g_gametasks3.oidJobKept = -1;
    if (auto it = s_mpkeys.find(pk->iwrec); it != s_mpkeys.end()) g_gametasks3.oidJob = it->second.first, g_gametasks3.oidChk = it->second.second;
    const bool fOk = FLoadWorldBytes(psw, pk->fk, std::move(ab), "", &cbRead, &cbFile);
    g_gametasks3.oidJob = oidJobRun, g_gametasks3.oidChk = oidChkRun;
    g_gametasks3.oidJobKept = oidJobKeptRun;
    g_psoundKeptLoad = nullptr;
    g_psw = psw;
    // the records' run-time parts, the ASEG / SM fields and the bone bindings, as a world start makes them (no object's
    // PostLoad: nothing applies itself, no script runs)
    InitWorldAnimationRecords(psw);
    for (const auto& plo : psw->aploAll)
    {
        plo->iupd = -1;          // (in no update table: its flags are its own)
        plo->fInWorld = false;   // (no world hooks when its records move)
        if (!FCidDerivedFrom(plo->Cid(), S3CID(0x30))) continue;
        const ALO* palo = static_cast<const ALO*>(plo.get());
        if (const auto* paabind = PaabindOfAlo(palo)) pk->mpaabind[palo] = *paabind;
    }
    // its side tables released (the stashed tables come back below; inside a transition the next load resets them)
    ResetAsegas();
    ReleaseSwRuntimeTables();
    ResetWorldLoadTables();
    pk->shds = std::move(g_shds);   // (its records stay where they are: the meshes point at them)
    g_shds = SHDS{};
    g_psw = pswRun;
    InstallSpliceHooks(pswRun);
    g_fKeptWorldLoad = false;
    if (pstash) RestoreWorldGlobals(std::move(pstash));
    if (pswRun)
    {
        g_uRandState = liveSeed;
        g_cRandLibc = liveDraws;
    }
    if (fCheck) ReportGlobalsDiff("kept world load");
    // its sound bank: its objects' and animations' sound ids are its own table's into its own bank (most worlds have
    // their own): loaded beside the running world's, kept (PsndNewPcKept, the copies' sounds)
    if (std::memcmp(pk->sound.keyBank, g_sound.keyBank, sizeof(g_sound.keyBank)) != 0)
    {
        std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
        const FK fkBank = FkFromRecord(pk->sound.keyBank);
        if (fkBank.cb != 0) pk->hbank = snd_BankLoadByLoc(fkBank.isector, 0);
        snd_ResolveBankXREFS();
        pk->fOwnBank = pk->hbank != 0;
        for (std::size_t i = 0; i < pk->sound.aflagsSound.size(); ++i)
            if (pk->hbank && pk->sound.aflagsSound[i] != 2 && snd_IsSoundALooper(pk->hbank, static_cast<int>(i))) pk->sound.aflagsSound[i] = 2;
    }
    pk->pckws = fOk ? PCKWS_Ready : PCKWS_Failed;
    if(fOk)for(const auto& o:psw->aploAll)s_mpsourceiwrec[o.get()]=pk->iwrec;
    if (std::getenv("SLY2N_PCLOADPRINT"))
    {
        int cSame = 0, cDiff = 0;
        for (size_t i = 0; i < pk->sound.aisoundFromId.size() && i < g_sound.aisoundFromId.size(); ++i)
            (pk->sound.aisoundFromId[i] == g_sound.aisoundFromId[i] ? cSame : cDiff)++;
        std::printf("pc loader: world %d bank %s the running world's (sound table %zu / %zu ids, %d same, %d differ)\n", pk->iwrec,
                    std::memcmp(pk->sound.keyBank, g_sound.keyBank, sizeof(g_sound.keyBank)) == 0 ? "is" : "is not",
                    pk->sound.aisoundFromId.size(), g_sound.aisoundFromId.size(), cSame, cDiff);
        for (int id : {279, 280, 149, 250})
            if (id < int(pk->sound.aisoundFromId.size()) && id < int(g_sound.aisoundFromId.size()))
                std::printf("pc loader:   sound id %d: bank sound %d (running world: %d)\n", id, pk->sound.aisoundFromId[size_t(id)], g_sound.aisoundFromId[size_t(id)]);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("pc loader: world %d kept (%zu objects, %zu bytes of its file, %.0f ms on the game thread%s)%s\n", pk->iwrec, psw->aploAll.size(),
                cbFile, ms, pswRun ? ", the world running" : "", fOk ? "" : " FAILED");
}
// A retained world can initially share the live bank. On a later world
// transition that bank is unloaded; reopen the exact retained source then.
// Call with the recursive sound lock held.
uint32_t BankForKeptWorld3(KEPT* pk)
{
    if(!pk||pk->pckws!=PCKWS_Ready)return 0;
    if(pk->hbank&&snd_BankSoundCount(pk->hbank)>0)return pk->hbank;
    pk->hbank=0;pk->fOwnBank=false;
    const FK source=FkFromRecord(pk->sound.keyBank);
    if(!source.cb)return 0;
    const FK live=FkFromRecord(g_sound.keyBank);
    if(g_sound.hbank&&live.cb&&source.isector==live.isector&&
       snd_BankSoundCount(g_sound.hbank)>0)return g_sound.hbank;
    pk->hbank=snd_BankLoadByLoc(source.isector,0);
    pk->fOwnBank=pk->hbank!=0;
    if(pk->fOwnBank){
        snd_ResolveBankXREFS();
        std::printf("enhanced audio: retained world %d bank reopened (%d sounds)\n",
                    pk->iwrec,snd_BankSoundCount(pk->hbank));
    }
    return pk->hbank;
}
// A kept world's sound ID in its exact bank (false: source bank unavailable).
bool FKeptSound(int iwrec, int sfxid, uint32_t* phbank, int* pisound, int* pkind)
{
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    KEPT* pk = PkFind(iwrec);
    if(!pk||pk->pckws!=PCKWS_Ready)return false;
    const uint32_t bank=BankForKeptWorld3(pk);
    if(!bank)return false;
    const SOUNDMGR& s = pk->sound;
    const int isound = sfxid >= 0 && sfxid < int(s.aisoundFromId.size()) ? s.aisoundFromId[size_t(sfxid)] : -1;
    *phbank = bank;
    *pisound = isound >= 0 && isound < int(s.aflagsSound.size()) && isound < snd_BankSoundCount(bank) ? isound : -1;
    *pkind = *pisound >= 0 ? (snd_IsSoundALooper(bank,*pisound)?2:s.aflagsSound[size_t(*pisound)]) : 0;
    return true;
}

// (sound.h's hook: a sound whose source is a copy's object plays from its kept world's bank; found by address only)
bool FPcSndBank(const void* psrc, int sfxid, uint32_t* phbank, int* pisound, int* pkind)
{
    if (s_mpcopyiwrec.empty()) return false;
    const auto it = s_mpcopyiwrec.find(psrc);
    if (static const bool s_fSrc = std::getenv("SLY2N_SNDSRC") != nullptr; s_fSrc)   // (debug: which source a sound has)
        std::printf("sndsrc: sfx %d src %p = %d (cid 0x%X)%s\n", sfxid, psrc, static_cast<const LO*>(psrc)->oid, static_cast<const LO*>(psrc)->Cid(),
                    it != s_mpcopyiwrec.end() ? " a copy" : "");
    return it != s_mpcopyiwrec.end() && FKeptSound(it->second, sfxid, phbank, pisound, pkind);
}

// (emitter.h's hooks: a copy's emitter draws with its kept world's shaders, and the objects its options name (its
// source, its particles' models) are found among its own copies first, then in its kept world near its template)
const SHD* PshdPcCopy(const LO* plo, int32_t id)
{
    return PshdPcParticleOfCopy3(plo,id);
}

// The kept models a copy's emitters draw their particles with (and the explosions their pieces): the renderer finds a
// model by its glob set among the scene's, so each gets a copy here, out of the world (made at the next step)
std::vector<ALO*> s_apaloModelWanted;
std::unordered_set<const ALO*> s_setModelCopied;
uint32_t s_serialModels = 0;

LO* PloPcCopyFind(const LO* ploNear, int32_t oid)
{
    if(!ploNear)return nullptr;
    const int iw=IwrecOfPcResource3(ploNear);
    const KEPT* pk=PkFind(iw);
    if(!pk||!pk->psw||pk->pckws!=PCKWS_Ready)return nullptr;
    const LO* ptop=ploNear;
    while(ptop->paloParent&&IwrecOfPcResource3(ptop->paloParent)==iw)ptop=ptop->paloParent;
    // A local resource must be in this instance's ancestry, not merely
    // in the same kept world. Prefer the narrowest owner scope.
    if(g_psw)for(const LO* scope=ploNear;scope;scope=scope==ptop?nullptr:scope->paloParent){
        LO* one=nullptr;bool ambiguous=false;
        for(LO* p:AploOfOid(g_psw,oid)){
            if(!p||p->oid!=oid||IwrecOfPcResource3(p)!=iw||!FLoInParentChain(p,scope))continue;
            if(one&&one!=p)ambiguous=true;else one=p;
        }
        if(one&&!ambiguous)return one;
        if(ambiguous)break; // try the exact source, never arbitrary local row
    }
    return PloEnhancedScopedResource3(pk->psw,ploNear,oid);
}

LO* PloPcCopyFindModel(const LO* ploNear, int32_t oid)
{
    LO* plo = PloPcCopyFind(ploNear, oid);
    if (static const bool s_f = std::getenv("SLY2N_PCSHDDBG") != nullptr; s_f && s_mpcopyiwrec.count(ploNear))
        std::printf("pc loader: copy %d names %d: %s\n", ploNear->oid, oid, plo ? (s_mpcopyiwrec.count(plo) ? "a copy" : "its world's") : "none");
    if (g_psw && g_psw->serial != s_serialModels)
    {
        s_serialModels = g_psw->serial;
        s_setModelCopied.clear();
        s_apaloModelWanted.clear();
    }
    if (plo && !s_mpcopyiwrec.count(plo) && FCidDerivedFrom(plo->Cid(), S3CID(0x30)))
    {
        ALO* palo = static_cast<ALO*>(plo);
        if (palo->pglobset && !palo->pglobset->aglob.empty() && !s_setModelCopied.count(palo) &&
            std::find(s_apaloModelWanted.begin(), s_apaloModelWanted.end(), palo) == s_apaloModelWanted.end())
            s_apaloModelWanted.push_back(palo);
    }
    return plo;
}

struct INITPCLOADER
{
    INITPCLOADER()
    {
        g_pfnPcSndBank = FPcSndBank;
        g_pfnPcShdOfLo = PshdPcCopy;
        g_pfnPcFindOid = PloPcCopyFindModel;
    }
} s_initpcloader;
}  // namespace

int IwrecOfPcCopy(const LO* plo)
{
    const auto it = s_mpcopyiwrec.find(plo);
    return it != s_mpcopyiwrec.end() ? it->second : -1;
}

// A proxy can clone a clone without registering a new explicit map entry.
int IwrecOfPcResource3(const LO* plo)
{
    for(const LO* q=plo;q;q=q->ploCloneOf){
        if(auto it=s_mpcopyiwrec.find(q);it!=s_mpcopyiwrec.end())return it->second;
        if(auto it=s_mpsourceiwrec.find(q);it!=s_mpsourceiwrec.end())return it->second;
    }
    return -1;
}
const SHD* PshdPcKeptOfCopy(const LO* plo, int32_t id)
{
    const KEPT* pk=PkFind(IwrecOfPcResource3(plo));
    if(!pk||pk->pckws!=PCKWS_Ready)return nullptr;
    for(auto it=pk->shds.ashd.rbegin();it!=pk->shds.ashd.rend();++it)
        if((*it)->id==id)return it->get();
    return nullptr;
}
const SHD* PshdPcParticleOfCopy3(const LO* plo,int32_t id)
{
    const int iw=IwrecOfPcResource3(plo);
    const KEPT* pk=PkFind(iw);
    if(!pk||pk->pckws!=PCKWS_Ready)return nullptr;
    const uint64_t key=uint64_t(uint32_t(iw))<<32|uint32_t(id);
    // Retained source worlds and their immutable shader records live for the
    // session; repeated shots can reuse this resolution, including failures.
    static std::unordered_map<uint64_t,const SHD*> cache;
    if(auto it=cache.find(key);it!=cache.end())return it->second;
    const SHD* best=nullptr;
    int score=-1;bool hadTextured=false;
    for(const auto& item:pk->shds.ashd){
        const SHD* p=item.get();
        if(p->id!=id)continue;
        // Prefer a complete textured record; Sly 3 PE shaders need not
        // carry the legacy 0x40 emitter flag. Never substitute arbitrary IDs.
        bool textured=!p->atex.empty()&&!p->atex[0].apbmp.empty();
        hadTextured=hadTextured||textured;
        bool valid=textured;
        if(textured)for(size_t frame=0;frame<p->atex[0].apbmp.size();++frame){
            const auto sel=TexselFromShd(p,int(frame),0);
            const auto* bmp=sel.pbmp;
            if(!bmp||!bmp->pab||!bmp->dx||!bmp->dy){valid=false;break;}
            if(bmp->psm!=0&&(bmp->psm!=0x13&&bmp->psm!=0x14)){valid=false;break;}
            if(bmp->psm!=0&&(!sel.pclut||!sel.pclut->pargba)){valid=false;break;}
        }
        if(textured&&!valid)continue;
        const int rank=(valid?4:0)+((p->grfshd&0x40)?2:0);
        if(rank>score){best=p;score=rank;}
    }
    // If an authored texture exists but cannot be decoded, an untextured
    // placeholder of that ID must not replace its visible shape.
    if(hadTextured&&score<4)best=nullptr;
    cache.emplace(key,best);
    if(std::getenv("SLY3_IMPORTED_FXDBG")||!best)
        std::printf("imported fx: world %d object %d shader %d %s\n",iw,plo?plo->oid:-1,id,best?"source":"missing");
    return best;
}
LO* PloPcKeptEffect3(const LO* context,int oid)
{
    if(oid<=0||!context)return nullptr;
    const KEPT* pk=PkFind(IwrecOfPcResource3(context));
    if(!pk||pk->pckws!=PCKWS_Ready||!pk->psw)return nullptr;
    return PloEnhancedScopedResource3(pk->psw,context,oid,sly3::CID_PE);
}

void SetPcKeptWorldKeys(int iwrec, int oidJob, int oidChk) { s_mpkeys[iwrec] = {oidJob, oidChk}; }

int CImportPcKeptDialogs(int iwrec, const int* aid, int cid)
{
    const KEPT* pk = PkFind(iwrec);
    if (!pk || pk->pckws != PCKWS_Ready) return 0;
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    int c = 0;
    for (int i = 0; i < cid; ++i)
    {
        if (PstreamFindDialog(aid[i])) continue;
        for (const SNDSTREAM& st : pk->sound.adialog)
            if (st.id == aid[i]) { g_sound.adialog.push_back(st); ++c; break; }
    }
    return c;
}

CSnd* PsndNewPcKept(int iwrec, int sfxid)
{
    uint32_t hbank = 0;
    int isound = -1, kind = 0;
    if (FKeptSound(iwrec, sfxid, &hbank, &isound, &kind)) return PsndNewPlainBank(sfxid, hbank, isound, kind);
    return PsndNewPlain(sfxid);
}

CSnd* PsndNewGuestBank3(const LO* owner,int sfxid)
{
    if(!owner||sfxid<0)return nullptr;
    std::lock_guard<std::recursive_mutex> lock(g_mtxSound);
    const int iw=IwrecOfPcResource3(owner);
    const SOUNDMGR* mgr=nullptr;
    uint32_t bank=0;
    if(iw>=0){
        KEPT* pk=PkFind(iw);
        if(!pk||pk->pckws!=PCKWS_Ready)return nullptr;
        mgr=&pk->sound;
        bank=BankForKeptWorld3(pk);
    }else{ // A genuinely resident object uses the current world's bank.
        mgr=&g_sound;bank=g_sound.hbank;
    }
    if(!mgr||!bank||size_t(sfxid)>=mgr->aisoundFromId.size())return nullptr;
    const int i=mgr->aisoundFromId[size_t(sfxid)];
    if(i<0||size_t(i)>=mgr->aflagsSound.size()||i>=snd_BankSoundCount(bank))return nullptr;
    const int kind=snd_IsSoundALooper(bank,i)?2:mgr->aflagsSound[size_t(i)];
    return PsndNewPlainBank(sfxid,bank,i,kind);
}

CSnd* PsndNewPcCarmFootstep(int iwrec, int sfxid)
{
    const KEPT* pk = PkFind(iwrec);
    if (!pk || pk->pckws != PCKWS_Ready || sfxid < 0 || sfxid >= int(pk->sound.aisoundFromId.size())) return nullptr;
    int i = pk->sound.aisoundFromId[size_t(sfxid)];
    if (i < 0 || i >= int(pk->sound.aflagsSound.size())) return nullptr;
    uint32_t b = pk->hbank;
    if (!b && std::memcmp(pk->sound.keyBank, g_sound.keyBank, sizeof(pk->sound.keyBank)) == 0) b = g_sound.hbank;
    if (!b || pk->sound.aflagsSound[size_t(i)] == 2 || snd_IsSoundALooper(b, i)) return nullptr;
    return PsndNewPlainBank(sfxid, b, i, pk->sound.aflagsSound[size_t(i)]);
}

void RequestPcKeptWorld(int iwrec)
{
    if (PkFind(iwrec)) return;
    // Other subsystems may request a source first; use the shared default
    // checkpoint unless they supplied an explicit one.
    if(!s_mpkeys.count(iwrec)){
        int job=-1,checkpoint=-1;
        if(FEnhancedWorldKeys3(iwrec,&job,&checkpoint))SetPcKeptWorldKeys(iwrec,job,checkpoint);
    }
    KEPT* pk = new KEPT;
    pk->iwrec = iwrec;
    s_akept.push_back(pk);
    const std::vector<WREC>& awrec = AwrecWorlds();
    if (iwrec < 0 || iwrec >= int(awrec.size()) || !awrec[size_t(iwrec)].fk.cb)
    {
        pk->pckws = PCKWS_Failed;
        std::printf("pc loader: world %d has no file\n", iwrec);
        return;
    }
    pk->fk = awrec[size_t(iwrec)].fk;
    pk->pckws = PCKWS_Loading;
    // (the disc's reads open their own file: safe beside the game thread's)
    const FK fk = pk->fk;
#ifdef __SWITCH__
    static const int s_atGameEnd = CaneSwitch::AtGameEnd([] {
        for (KEPT* p : s_akept)
            if (p->fut.valid()) p->fut.wait();   // (ends its thread)
    });
    (void)s_atGameEnd;
#endif
    pk->fut = std::async(std::launch::async, [fk] {
        try
        {
            // (format 3: the world without its level, the groups its index marks "level": the guests, guards and
            // bosses are in groups of their own; disc.h ReadWorldReduced)
            return g_disc.ReadWorldReduced(fk);
        }
        catch (const std::exception& e)
        {
            std::fprintf(stderr, "pc loader: read failed: %s\n", e.what());
            return std::vector<uint8_t>();
        }
    });
}

PCKWS PckwsKeptWorld(int iwrec)
{
    const KEPT* pk = PkFind(iwrec);
    return pk ? pk->pckws : PCKWS_None;
}

bool FPcKeptWorldsLoading()
{
    for (const KEPT* p : s_akept)
        if (p->pckws == PCKWS_Loading) return true;
    return false;
}

bool FWaitForPcKeptReads()
{
    // Do not call get() here. The regular game-thread pump owns instantiation.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (const KEPT* p : s_akept)
    {
        if (p->pckws != PCKWS_Loading) continue;
        if (!p->fut.valid() || p->fut.wait_until(deadline) != std::future_status::ready)
        {
            std::fprintf(stderr, "pc loader: world %d startup read did not finish in time\n", p->iwrec);
            return false;
        }
    }
    return true;
}

SW* PswKeptWorld(int iwrec)
{
    const KEPT* pk = PkFind(iwrec);
    return pk && pk->pckws == PCKWS_Ready ? pk->psw : nullptr;
}

LO* PloKeptFind(int iwrec, int oid, CID cidBase)
{
    SW* psw = PswKeptWorld(iwrec);
    if (!psw) return nullptr;
    for (const auto& plo : psw->aploAll)
        if (plo->oid == oid && plo->iclone == 0 && !plo->ploCloneOf && (cidBase == S3CID(0) || FCidDerivedFrom(plo->Cid(), cidBase))) return plo.get();
    return nullptr;
}

const std::vector<std::vector<GLOBBONEBIND>>* PaabindKept(const ALO* palo)
{
    for (const KEPT* p : s_akept)
        if (auto it = p->mpaabind.find(palo); it != p->mpaabind.end()) return &it->second;
    return nullptr;
}

SHDS* PshdsKept(int iwrec)
{
    KEPT* pk = PkFind(iwrec);
    return pk && pk->pckws == PCKWS_Ready ? &pk->shds : nullptr;
}

// Copy the existing rest-pose binding values instead of computing a new
// inverse from a potentially animated NPC. Never leave a skinned character
// referencing another instance's transforms (including a previous guest).
static bool FOwnCarmBindings3(const std::vector<LO*>& anew,LO* root,bool fRestore)
{
    std::unordered_map<const XF*,XF*> map;
    std::unordered_set<const XF*> own;
    for(LO* o:anew) {
        if(!FCidDerivedFrom(o->Cid(),S3CID(0x30)))continue;
        auto* dst=static_cast<ALO*>(o);
        const LO* original=o->ploCloneOf;
        if(!original||!FCidDerivedFrom(original->Cid(),S3CID(0x30)))continue;
        auto* src=static_cast<const ALO*>(original);
        for(size_t i=0;i<dst->axf.size();++i) {
            own.insert(dst->axf[i].get());
            if(i<src->axf.size())map.emplace(src->axf[i].get(),dst->axf[i].get());
        }
    }
    unsigned count=0,restored=0;
    for(LO* o:anew) {
        if(!FCidDerivedFrom(o->Cid(),S3CID(0x30)))continue;
        auto* dst=static_cast<ALO*>(o);
        if(!dst->pglobset)continue;
        const auto* current=PaabindOfAlo(dst);
        const auto* src=static_cast<const ALO*>(o->ploCloneOf);
        const auto* rest=src?PaabindOfAlo(src):nullptr;
        if(!rest && src)rest=PaabindKept(src);
        if(!current) {
            for(const GLOB& g:dst->pglobset->aglob)if(!g.abone.empty())return false;
            continue;
        }
        auto bindings=*current;
        for(size_t i=0;i<dst->pglobset->aglob.size();++i) {
            const GLOB& g=dst->pglobset->aglob[i];
            if(g.abone.empty())continue;
            if(i>=bindings.size()||bindings[i].size()!=g.abone.size())return false;
            for(size_t j=0;j<bindings[i].size();++j) {
                auto& b=bindings[i][j];
                if(fRestore && rest && i<rest->size() && j<(*rest)[i].size()){
                    const auto& r=(*rest)[i][j];
                    if(r.pxfBone) {
                        auto it=map.find(r.pxfBone);
                        if(it!=map.end()){b=r;b.pxfBone=it->second;++restored;}
                        if(!b.pxfBone){
                            std::printf("enhanced carm: missing bound bone oid %d group %zu bone %zu\n",o->oid,i,j);
                            return false;
                        }
                        // If the original's bone is already foreign, don't
                        // import its matrix. Only accept a locally bound record.
                    }
                }
                if(b.pxfBone && !own.contains(b.pxfBone)) {
                    std::printf("enhanced carm: rejected foreign bone oid %d group %zu bone %zu\n",o->oid,i,j);
                    return false;
                }
                // Ref/origin chains used by a bound transform must also stay
                // inside this copy (unowned base records are engine globals).
                if(b.pxfBone) {
                    std::vector<const XF*> check{b.pxfBone};
                    std::unordered_set<const XF*> seen;
                    while(!check.empty()){
                        const XF* q=check.back();check.pop_back();
                        if(!q||!seen.insert(q).second||!q->palo)continue;
                        if(!own.contains(q)){
                            std::printf("enhanced carm: rejected external skeletal reference oid %d\n",o->oid);
                            return false;
                        }
                        check.push_back(q->pxfRef);check.push_back(q->pxfOrigin);
                    }
                }
                for(int col=0;col<4;++col)for(int row=0;row<4;++row)
                    if(!std::isfinite(b.matBind[col][row]))return false;
                ++count;
            }
        }
        if(fRestore)SetAloBoneBindings(dst,bindings);
    }
    if(fRestore)std::printf("enhanced carm: private bindings %u, original rest matrices %u (root %d)\n",count,restored,root->oid);
    return count>0;
}

bool FValidatePcPlayableCarm3(SW* psw,LO* root)
{
    if(!psw||!root)return false;
    std::vector<LO*> own;
    for(const auto& p:psw->aploAll)
        if(p->ploCloneOf && (p->ploNs==root || FLoInParentChain(p.get(),root)))own.push_back(p.get());
    return FOwnCarmBindings3(own,root,false);
}

static LO* PloPcCloneIntoWorldImpl(SW* psw, LO* ptmpl, bool fAdd, ALO* paloParent, bool fNativeOnly, bool fPlayableCarm=false, bool fPrivateBones=false, bool fGuestStatus=false)
{
    if (!psw || !ptmpl) return nullptr;
    const std::size_t i0 = psw->aploLoad.size();
    LO* plo = PloCloneLo(ptmpl, psw, paloParent, fNativeOnly, fPlayableCarm, fPrivateBones, fGuestStatus||fPlayableCarm);
    if (!plo) return nullptr;
    if(fGuestStatus||fPlayableCarm){
        if(s_statusSerial!=psw->serial){s_statusGuestRoots.clear();s_statusSerial=psw->serial;}
        s_statusGuestRoots.insert(plo);
    }
    if (!fAdd) RemoveLo(psw, plo);   // (as a proxy's spare: out of the world until used)
    std::vector<LO*> anew(psw->aploLoad.begin() + std::ptrdiff_t(i0), psw->aploLoad.end());
    if (fNativeOnly)
        for (LO* p : anew) p->ploNs = paloParent ? static_cast<LO*>(paloParent) : plo;
    // (its sounds from its kept world's bank)
    const int iwrecTmpl=IwrecOfPcResource3(ptmpl);
    if (iwrecTmpl >= 0)
        for (LO* p : anew) s_mpcopyiwrec[p] = iwrecTmpl;
    if (s_fWorldStarting) return plo;   // (the world's start starts it with its own objects)
    // the world runs: its start's parts for the new objects alone (StartSw: the records, bone bindings, ASEG / SM tables,
    // then each object's slot-15 start in creation order); its start scripts run with the world's next deferred events
    if(fPrivateBones) {
        // Preserve local authored aliases, without exposing the root as a story placement.
        for(LO* o:anew)if(o!=plo&&o->ploCloneOf){
            const OID old=o->oidInstance;o->oidInstance=o->ploCloneOf->oidInstance;
            NoteOidInstanceChanged(psw,o,old);
        }
    }
    if(fPlayableCarm||fPrivateBones){
        std::unordered_map<const XF*,XF*> map;
        for(LO* o:anew)if(FCidDerivedFrom(o->Cid(),S3CID(0x30))&&o->ploCloneOf){
            auto* dst=static_cast<ALO*>(o);
            auto* src=static_cast<const ALO*>(o->ploCloneOf);
            for(size_t i=0;i<dst->axf.size()&&i<src->axf.size();++i)
                map.emplace(src->axf[i].get(),dst->axf[i].get());
        }
        auto remap=[&](XF*& q){if(auto it=map.find(q);it!=map.end())q=it->second;};
        for(LO* o:anew)if(FCidDerivedFrom(o->Cid(),S3CID(0x30))){
            auto* dst=static_cast<ALO*>(o);
            for(auto& q:dst->axf){remap(q->pxfRef);remap(q->pxfOrigin);}
            for(XF*& q:dst->apxfRef)remap(q);
            for(auto& part:dst->apartxf)remap(part.second);
        }
    }
    InitAnimationRecordsOf(anew);
    const bool bodyOK=!(fPlayableCarm||fPrivateBones)||FOwnCarmBindings3(anew,plo,true);
    auto* previousCarm=g_pguard3F;
    // Disable the NPC-only decorations before any post-load activation,
    // but do not modify an NPC encounter or the retained resource itself.
    if(fGuestStatus)for(LO* o:APcImportedIdleStatusFx3(psw,plo))o->fRemoveAtStart=true;
    // Initialize side tables even for a rejected copy, then retire it.
    for (LO* p : anew) StartLoadedLo(psw, p);
    if(fPlayableCarm||fPrivateBones)g_pguard3F=previousCarm;
    // its emitters and explosions (the world's were built at its first update: the RC chopper's shots and bombs burst
    // with their own explosions, R44)
    AddEmittersOfNewLos(psw, anew);
    psw->aploLoad.erase(psw->aploLoad.begin() + std::ptrdiff_t(i0), psw->aploLoad.end());
    if(!bodyOK){RemoveLo(psw,plo);return nullptr;}
    if(fGuestStatus)HidePcImportedIdleStatusFx3(psw,plo,APcImportedIdleStatusFx3(psw,plo));
    return plo;
}

LO* PloPcCloneIntoWorld(SW* psw, LO* ptmpl, bool fAdd, ALO* paloParent)
{
    return PloPcCloneIntoWorldImpl(psw, ptmpl, fAdd, paloParent, false);
}
LO* PloPcCloneNativeEncounter(SW* psw, LO* ptmpl, ALO* paloParent)
{
    return PloPcCloneIntoWorldImpl(psw, ptmpl, true, paloParent, true);
}

LO* PloPcClonePlayableCarm3(SW* psw, LO* ptmpl)
{
    return PloPcCloneIntoWorldImpl(psw,ptmpl,true,nullptr,true,true);
}

LO* PloPcClonePlayableGuest3(SW* psw, LO* ptmpl)
{
    return PloPcCloneIntoWorldImpl(psw,ptmpl,true,nullptr,true,false,true,true);
}

LO* PloPcCloneGuestNoStatus3(SW* psw,LO* ptmpl)
{
    return PloPcCloneIntoWorldImpl(psw,ptmpl,true,nullptr,true,false,false,true);
}

// Verified in the installed Venice and China object metadata: placement
// aliases and prototype/child OIDs of the sleeping and dazed decorations.
// They predate the first PAL/USA numbering difference.
static bool FStatusOid3(int oid)
{
    switch(oid){
    case 8758:case 8760:case 8762:case 8764:case 8768:
    case 8777:case 8779:case 8780:case 8781:case 8783:case 8790:
    case 8792:case 8794:case 8795:return true;
    default:return false;
    }
}
bool FPcSourceIdleStatusFx3(const SW* origin,const LO* object,const LO* root)
{
    if(!object||object==root)return false;
    const auto statusGroup=[&](int g){
        if(!origin||g<0||size_t(g)>=origin->awe.size())return false;
        std::string name=origin->awe[size_t(g)].StrName();
        if(name.starts_with("FK$X"))name.erase(0,4);
        return name.starts_with("dazed_bird")||name.starts_with("pe_cuckoo_stars")||
               name.starts_with("pe_npc_sleeping_")||name=="explode_npc_fx_stars";
    };
    for(const LO* p=object;p&&p!=root;p=p->paloParent){
        for(const LO* src=p;src;src=src->ploCloneOf){
            if(src==root)break;
            if(FStatusOid3(src->oid)||FStatusOid3(src->oidInstance))return true;
            if(statusGroup(src->igrp)||statusGroup(src->ichannel))return true;
            if(origin)if(auto it=origin->mpproxy.find(const_cast<LO*>(src));it!=origin->mpproxy.end()&&statusGroup(it->second.iwe))
                return true;
        }
    }
    return false;
}
bool FPcGuestStatusEffect3(const SW* world,const LO* root,const LO* q)
{
    if(!world||!root||!root->ploCloneOf||!q||q==root)return false;
    // Placed proxies can be flattened in the clone's transform hierarchy.
    // The instance namespace is also an ownership marker, not a global ID.
    bool owned=FLoInParentChain(q,root)||(q->ploNs&&FLoInParentChain(q->ploNs,root));
    auto frameOwned=[&](const XF* xf){return xf&&xf->palo&&FLoInParentChain(xf->palo,root);};
    if(!owned){
        if(const auto* x=dynamic_cast<const LOX*>(q))owned=frameOwned(x->pxf);
        if(const auto* a=dynamic_cast<const ALO*>(q))
            for(const auto& x:a->axf)if(frameOwned(x->pxfRef)||frameOwned(x->pxfOrigin)){owned=true;break;}
    }
    if(!owned)return false;
    const int iw=IwrecOfPcResource3(root);
    const SW* origin=iw>=0?PswKeptWorld(iw):world;
    if(FStatusOid3(q->oid)||FStatusOid3(q->oidInstance))return true;
    return (iw<0&&FPcSourceIdleStatusFx3(world,q,root))||
        (q->ploCloneOf&&FPcSourceIdleStatusFx3(origin,q->ploCloneOf,root->ploCloneOf));
}
bool FHidePcGuestStatusDraw3(const SW* world,const LO* q)
{
    if(!world||!q||world->serial!=s_statusSerial||s_statusGuestRoots.empty())return false;
    // Source group/namespace names can identify an effect even when the
    // proxy has a different OID in the destination (or another region).
    if(q->Cid()!=sly3::CID_PE&&!q->ploCloneOf&&!q->ploNs)return false;
    for(const LO* root:s_statusGuestRoots)
        if(root->fInWorld&&FPcGuestStatusEffect3(world,root,q))return true;
    return false;
}
// A destination-map emitter can resolve a coincidentally equal frame OID
// onto a guest although the emitter itself isn't a child of that guest.
bool FHidePcStatusAtFrame3(const SW* world,const LO* effect,const LO* frame)
{
    if(!world||!effect||!frame||world->serial!=s_statusSerial||s_statusGuestRoots.empty())return false;
    bool guestFrame=false;
    for(const LO* root:s_statusGuestRoots)
        if(root->fInWorld&&(frame==root||FLoInParentChain(frame,root)||
           (frame->ploNs&&FLoInParentChain(frame->ploNs,root)))){guestFrame=true;break;}
    if(!guestFrame)return false;
    const int iw=IwrecOfPcResource3(effect);
    const SW* origin=iw>=0?PswKeptWorld(iw):world;
    return FPcSourceIdleStatusFx3(world,effect,nullptr)||
        (effect->ploCloneOf&&FPcSourceIdleStatusFx3(origin,effect->ploCloneOf,nullptr));
}
std::vector<LO*> APcImportedIdleStatusFx3(SW* world,LO* root)
{
    std::vector<LO*> effects;
    if(!world||!root||!root->ploCloneOf)return effects;
    for(const auto& item:world->aploAll)
        if(FPcGuestStatusEffect3(world,root,item.get()))effects.push_back(item.get());
    return effects;
}
void HidePcImportedIdleStatusFx3(SW* world,LO* root,const std::vector<LO*>& effects)
{
    if(!world||!root||!root->ploCloneOf)return;
    for(LO* q:effects){
        if(!FPcGuestStatusEffect3(world,root,q))continue;
        SetLoVisible(world,q,false);
        if(!q->fRemoved){
            if(std::getenv("SLY3_IMPORTED_FXDBG"))std::printf("guest %d: suppress status %d alias %d\n",root->oid,q->oid,q->oidInstance);
            RemoveLo(world,q);
        }
    }
}

// Preserve the original, reusable character groups rather than reauthoring
// their attacks. Never copy a world, its job/task objects or arbitrary scenery.
void RetirePcPandaBundle3(SW* psw, PCPANDABUNDLE3& b)
{
    if (!psw) return;
    for (LO* root:b.roots) if (root && !root->fRemoved) RemoveLo(psw,root);
}

bool FImportPcPandaBundle3(SW* psw, PCPANDABUNDLE3& b)
{
    if (b.attempted) return b.actor != nullptr;
    const int sourceWorld=EnhancedSourceDef3(EnhancedCharacter3::PandaKing).world;
    if (!psw || EnhancedSourceState3(EnhancedCharacter3::PandaKing)!=PCKWS_Ready) return false;
    b.attempted=true;
    SW* src=PswKeptWorld(sourceWorld);
    if (!src || src==psw) return false;
    auto nameOf=[](const WE& w){
        std::string n=w.StrName();
        if(n.starts_with("FK$X"))n.erase(0,4);
        return n;
    };
    auto allowed=[](const std::string& n){
        return n=="panda_king" || n.starts_with("panda_king_") ||
            n=="aim_manager_panda_king" || n=="goal_object_panda" ||
            n.starts_with("xps_panda_") || n.starts_with("psys_") ||
            n=="explode_murray_impact" || n=="pe_character_bubbles_m" ||
            n=="xps_murray_fire" || n=="pe_npc_whack_trail" ||
            n=="xps_npc_whack_die" || n=="explode_npc_whack" || n=="dirt_chunk";
    };
    std::vector<int> groups;
    int actorGroup=-1;
    for(size_t i=0;i<src->awe.size();++i){
        std::string n=nameOf(src->awe[i]);
        if(n=="panda_king")actorGroup=int(i);
        if((n=="panda_king"||n.starts_with("panda_king_")||n=="aim_manager_panda_king"||n=="goal_object_panda"||n.starts_with("xps_panda_"))&&src->awe[i].cloLoaded>0)
            groups.push_back(int(i));
    }
    if(actorGroup<0 || std::find(groups.begin(),groups.end(),actorGroup)==groups.end()) {
        std::printf("panda bundle: character group missing\n");return false;
    }
    // Include local resource groups reached by actual proxy links. Reject
    // references to story/map groups before mutating the running world.
    std::unordered_set<const LO*> seen;
    bool preflight=true;
    std::function<void(const LO*)> walk=[&](const LO* o){
        if(!o || !seen.insert(o).second)return;
        if(o->Cid()==sly3::CID_MISSION||o->Cid()==sly3::CID_TASK){preflight=false;return;}
        if(auto it=src->mpproxy.find(const_cast<LO*>(o));it!=src->mpproxy.end()){
            const int g=it->second.iwe;
            if(g<0 || size_t(g)>=src->awe.size()||!allowed(nameOf(src->awe[g]))){
                std::printf("panda bundle: unsupported proxy dependency %d group %d (%s)\n",o->oid,g,g>=0&&size_t(g)<src->awe.size()?nameOf(src->awe[g]).c_str():"invalid");
                preflight=false;return;
            }
            if(std::find(groups.begin(),groups.end(),g)==groups.end())groups.push_back(g);
        }
        for(const LO* child:o->aploOwned) if(child)walk(child);
    };
    LO* sourceActor=nullptr;
    size_t totalRoots=0;
    for(size_t j=0;j<groups.size()&&preflight;++j){
        const int g=groups[j];const WE& w=src->awe[g];
        if(w.cloLoaded<=0 || w.cinst<=0 || w.cinst>128 ||
           size_t(w.cloLoaded)>w.aplo.size()){std::printf("panda bundle: invalid pool %s loaded %d rows %d\n",nameOf(w).c_str(),w.cloLoaded,w.cinst);preflight=false;break;}
        totalRoots+=size_t(w.cinst)*size_t(w.cloLoaded);
        if(totalRoots>1200 || groups.size()>64){preflight=false;break;}
        for(int i=0;i<w.cloLoaded;++i){
            LO* root=w.aplo[i];
            if(!root){preflight=false;break;}
            if(g==actorGroup&&sly3::FIsPandaKing3(root)&&!root->ploCloneOf){
                if(sourceActor&&sourceActor!=root)preflight=false;
                sourceActor=root;
            }
            walk(root);
        }
    }
    if(!preflight||!sourceActor){
        std::printf("panda bundle: dependency preflight failed (groups %zu, roots %zu, actor %d)\n",
            groups.size(),totalRoots,sourceActor?sourceActor->oid:-1);return false;
    }
    // Source group indices are not valid in another map. Append the new pools
    // and translate every proxy to its own destination group.
    std::unordered_map<int,int> translated;
    for(int g:groups){
        const WE& from=src->awe[g];
        const int dst=int(psw->awe.size());translated[g]=dst;
        WE w;
        std::memcpy(w.achName,from.achName,sizeof(w.achName));
        w.cinst=g==actorGroup?1:from.cinst;w.cloLoaded=from.cloLoaded;
        w.x60=from.x60;w.aposRest=from.aposRest;w.amatRest=from.amatRest;
        w.amatRootRest=from.amatRootRest;
        psw->awe.push_back(std::move(w));
    }
    const size_t i0=psw->aploLoad.size();
    std::unordered_map<const LO*,LO*> actorObjects;
    bool ok=true;
    for(int g:groups){
        const WE& from=src->awe[g];const int di=translated[g];
        WE& to=psw->awe[di];
        for(int row=0;row<to.cinst;++row)
            for(int i=0;i<from.cloLoaded;++i){
                LO* original=from.aplo[i];
                const size_t first=psw->aploLoad.size();
                LO* root=PloCloneLo(original,psw,nullptr,false,false,true);
                if(!root){ok=false;continue;}
                b.roots.push_back(root);to.aplo.push_back(root);
                if(original==sourceActor)b.actor=root;
                std::unordered_map<const LO*,LO*> rowObjects;
                for(size_t k=first;k<psw->aploLoad.size();++k){
                    LO* o=psw->aploLoad[k];const LO* orig=o->ploCloneOf;
                    if(!orig){ok=false;continue;}
                    s_mpcopyiwrec[o]=sourceWorld;
                    if(nameOf(from).starts_with("panda_king_ammo_")){
                        o->pframe.reset();o->iframe=-1;
                    }
                    o->igrp=di;o->iclone=row;o->ploNs=root;o->ploNsRow=root;
                    // Preserve authored alias on player-owned proxy objects,
                    // but discard inherited placement alias on the pool root.
                    if(o==root){const OID old=o->oidInstance;o->oidInstance=-1;NoteOidInstanceChanged(psw,o,old);}
                    rowObjects[orig]=o;
                    if(original==sourceActor)actorObjects[orig]=o;
                    if(auto it=src->mpproxy.find(const_cast<LO*>(orig));it!=src->mpproxy.end()){
                        auto ti=translated.find(it->second.iwe);
                        if(ti==translated.end()){ok=false;continue;}
                        PROXYSTREAM st=it->second;st.iwe=ti->second;st.airow.clear();
                        for(auto& bind:st.abind){
                            bind.ploBound=nullptr;
                            if(bind.pframe){
                                auto clone=PframeNew();bind.pframe->CloneTo(clone.get());
                                bind.pframe=std::move(clone);g_gc.AddRootFrame(bind.pframe.get());
                            }
                        }
                        psw->mpproxy[o]=std::move(st);
                    }
                }
                // Restore each resource's local flight/particle animation references.
                for(const auto& [orig,o]:rowObjects)
                    if(auto* dst=dynamic_cast<ALO*>(o))
                        if(auto* fromA=dynamic_cast<const ALO*>(orig)){
                            dst->apart.clear();
                            for(const auto& [slot,part]:fromA->apart)
                                if(auto it=rowObjects.find(part);it!=rowObjects.end())
                                    dst->apart.emplace_back(slot,it->second);
                        }
            }
        if(to.aplo.size()!=size_t(to.cinst)*size_t(to.cloLoaded))ok=false;
        to.aploRowOwner.assign(to.cinst,nullptr);to.amatRow.assign(to.cinst,glm::mat4(1.f));
        to.afRowLocked.assign(to.cinst,0);
    }
    // The actor's original gauge may be a separate screen object. Use only its
    // authored gauge reference, never a similarly numbered gauge in this map.
    LO* srcGauge=nullptr;
    // 7465 is reused by Carmelita, Sly and Panda. The China actor owns
    // the Panda sprite set; never resolve the first global matching OID.
    for(LO* o:AploOfOid(src,7465))
        if(o&&o->Cid()==0xA3&&!o->ploCloneOf&&FLoInParentChain(o,sourceActor)){
            srcGauge=o;break;
        }
    if(!srcGauge)std::printf("panda bundle: owned Panda HUD 7465 missing\n");
    if(srcGauge && srcGauge->Cid()==0xA3 && b.actor){
        if(auto it=actorObjects.find(srcGauge);it!=actorObjects.end())b.gauge=it->second;
        else{
            const size_t first=psw->aploLoad.size();
            b.gauge=PloCloneLo(srcGauge,psw,static_cast<ALO*>(b.actor));
            if(b.gauge)for(size_t k=first;k<psw->aploLoad.size();++k){
                LO* o=psw->aploLoad[k];s_mpcopyiwrec[o]=sourceWorld;
                o->igrp=b.actor->igrp;o->ploNs=b.actor;o->ploNsRow=b.actor;
            }
        }
    }
    std::vector<LO*> anew(psw->aploLoad.begin()+std::ptrdiff_t(i0),psw->aploLoad.end());
    // Rebind copied transforms to their own records, not the kept template.
    std::unordered_map<const XF*,XF*> xf;
    for(auto& [orig,o]:actorObjects)
        if(auto* a=dynamic_cast<const ALO*>(orig);a)
            if(auto* d=dynamic_cast<ALO*>(o);d)
                for(size_t i=0;i<a->axf.size()&&i<d->axf.size();++i)xf[a->axf[i].get()]=d->axf[i].get();
    auto remap=[&](XF*& q){if(auto it=xf.find(q);it!=xf.end())q=it->second;};
    for(auto& [orig,o]:actorObjects)if(auto* a=dynamic_cast<ALO*>(o)){
        for(auto& x:a->axf){remap(x->pxfRef);remap(x->pxfOrigin);}
        for(XF*& x:a->apxfRef)remap(x);
        for(auto& part:a->apartxf)remap(part.second);
    }
    // The generic clone copies transforms but not the loaded named-part table.
    // Rebuild it using only this actor's copied objects (including posted clips/SMs).
    if(b.actor) {
        auto* dst=static_cast<ALO*>(b.actor);
        auto* orig=static_cast<const ALO*>(sourceActor);
        dst->apart.clear();
        unsigned missing=0;
        for(const auto& [slot,part]:orig->apart){
            if(auto it=actorObjects.find(part);it!=actorObjects.end())dst->apart.emplace_back(slot,it->second);
            else if(part){
                ++missing;
                std::printf("panda bundle: unmapped named part 0x%X oid %d class %d\n",slot,part->oid,part->Cid());
            }
        }
        std::printf("panda bundle: mapped named parts %zu/%zu (missing %u)\n",dst->apart.size(),orig->apart.size(),missing);
    }
    InitAnimationRecordsOf(anew);
    std::vector<LO*> body;
    for(auto& [orig,o]:actorObjects)body.push_back(o);
    ok=ok&&b.actor&&FOwnCarmBindings3(body,b.actor,true);
    // Keep every imported resource dormant until the player activates it.
    // Start the objects exactly once so native animation/particle records exist.
    if(ok){
        for(LO* o:anew)StartLoadedLo(psw,o);
        AddEmittersOfNewLos(psw,anew);
    }
    psw->aploLoad.erase(psw->aploLoad.begin()+std::ptrdiff_t(i0),psw->aploLoad.end());
    if(ok)ok=sly3::FInitImportedPanda3(b.actor);
    RetirePcPandaBundle3(psw,b);
    if(!ok){
        // A failed import must not dispatch the imported local script frames.
        for(LO* o:anew){o->pframe.reset();o->iframe=-1;}
        b.actor=nullptr;b.gauge=nullptr;
    }
    std::printf("panda bundle: groups %zu roots %zu objects %zu body %s gauge %d\n",
        groups.size(),b.roots.size(),anew.size(),ok?"ready":"rejected",b.gauge?b.gauge->oid:-1);
    return ok;
}

void PumpPcKeptWorlds(SW* psw)
{
    if (!psw) s_mpcopyiwrec.clear();   // (inside a transition: the old world's copies are gone)
    for (KEPT* pk : s_akept)
    {
        if (pk->pckws != PCKWS_Loading || !pk->fut.valid()) continue;
        // (a world runs: one per step, when its read is done; none runs (a transition): wait for it)
        if (psw && pk->fut.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
        std::vector<uint8_t> ab = pk->fut.get();
        if (ab.empty())
        {
            pk->pckws = PCKWS_Failed;
            continue;
        }
        Instantiate(pk, std::move(ab));
        if (psw) break;
    }
}

void RegisterPcWorldHooks(const PCWORLDHOOKS& hooks, const char* pszFile)
{
    const char* pszBase = pszFile;
    for (const char* pch = pszFile; *pch; ++pch)
        if (*pch == '/' || *pch == '\\') pszBase = pch + 1;
    auto& a = Ahooks();
    auto it = a.end();
    while (it != a.begin() && std::strcmp((it - 1)->first, pszBase) > 0) --it;
    a.insert(it, {pszBase, hooks});
}

void OnPcWorldLoaded(SW* psw)
{
    s_fWorldStarting = true;
    for (const auto& [pszFile, h] : Ahooks())
        if (h.pfnLoaded) h.pfnLoaded(psw);
}

void OnPcWorldStarted(SW* psw)
{
    s_fWorldStarting = false;
    for (const auto& [pszFile, h] : Ahooks())
        if (h.pfnStarted) h.pfnStarted(psw);
}

void OnPcWorldStep(SW* psw, bool fDebugKeys)
{
    if (fDebugKeys) PumpPcKeptWorlds(psw);
    // (the models the copies' particles use: their copies, out of the world, so the scene has their meshes)
    if (psw && psw->serial != s_serialModels)
    {
        s_serialModels = psw->serial;
        s_setModelCopied.clear();
        s_apaloModelWanted.clear();
    }
    if (psw && !s_apaloModelWanted.empty())
    {
        const std::vector<ALO*> apalo = std::move(s_apaloModelWanted);
        s_apaloModelWanted.clear();
        for (ALO* palo : apalo)
            if (s_setModelCopied.insert(palo).second)
            {
                PloPcCloneIntoWorld(psw, palo, false);
                if (std::getenv("SLY2N_PCCHARPRINT")) std::printf("pc loader: model %d copied for the copies' particles\n", palo->oid);
            }
    }
    for (const auto& [pszFile, h] : Ahooks())
        if (h.pfnStep) h.pfnStep(psw, fDebugKeys);
}
