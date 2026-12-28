// PC addition, not in the original game: other worlds' files loaded while the current world keeps running (debug menu
// only: pcloader.h).
#include "pcloader.h"
#include "xfmath.h"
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
// A kept world's sound id in its own bank (false: its bank is the running world's, or not loaded).
bool FKeptSound(int iwrec, int sfxid, uint32_t* phbank, int* pisound, int* pkind)
{
    const KEPT* pk = PkFind(iwrec);
    if (!pk || !pk->fOwnBank) return false;
    const SOUNDMGR& s = pk->sound;
    const int isound = sfxid >= 0 && sfxid < int(s.aisoundFromId.size()) ? s.aisoundFromId[size_t(sfxid)] : -1;
    *phbank = pk->hbank;
    *pisound = isound >= 0 && isound < int(s.aflagsSound.size()) ? isound : -1;
    *pkind = *pisound >= 0 ? s.aflagsSound[size_t(*pisound)] : 0;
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
    if (s_mpcopyiwrec.empty()) return nullptr;
    const auto it = s_mpcopyiwrec.find(plo);
    const KEPT* pk = it != s_mpcopyiwrec.end() ? PkFind(it->second) : nullptr;
    if (!pk) return nullptr;
    const SHD* pFirst = nullptr;
    const SHD* pFound = nullptr;
    for (const auto& p : pk->shds.ashd)
    {
        if (!(p->grfshd & 0x40)) continue;   // (as PshdOfId: the particles' draw records)
        if (!pFirst) pFirst = p.get();
        if (p->id == id) { pFound = p.get(); break; }
    }
    if (static const bool s_f = std::getenv("SLY2N_PCSHDDBG") != nullptr; s_f)
        std::printf("pc loader: copy %d (cid 0x%X) shader 0x%X: %s\n", plo->oid, plo->Cid(), id, pFound ? "its world's" : "not found (its first)");
    return pFound ? pFound : pFirst;
}

// The kept models a copy's emitters draw their particles with (and the explosions their pieces): the renderer finds a
// model by its glob set among the scene's, so each gets a copy here, out of the world (made at the next step)
std::vector<ALO*> s_apaloModelWanted;
std::unordered_set<const ALO*> s_setModelCopied;
uint32_t s_serialModels = 0;

LO* PloPcCopyFind(const LO* ploNear, int32_t oid)
{
    if (s_mpcopyiwrec.empty()) return nullptr;
    const auto it = s_mpcopyiwrec.find(ploNear);
    const KEPT* pk = it != s_mpcopyiwrec.end() ? PkFind(it->second) : nullptr;
    if (!pk || !pk->psw) return nullptr;
    // its own copy tree (the projectile flying, not its template)
    const LO* ptop = ploNear;
    while (ptop->paloParent && s_mpcopyiwrec.count(ptop->paloParent)) ptop = ptop->paloParent;
    for (const auto& [pv, iwrec] : s_mpcopyiwrec)
    {
        const LO* p = static_cast<const LO*>(pv);
        if (iwrec == pk->iwrec && p->oid == oid && FLoInParentChain(p, ptop)) return const_cast<LO*>(p);
    }
    // its kept world: the nearest to its template (the guest's posed parts are found there: they move with it)
    const LO* ptmpl = ploNear->ploCloneOf;
    LO* ploAny = nullptr;
    for (const LO* panc = ptmpl ? static_cast<const LO*>(ptmpl->paloParent) : nullptr; panc; panc = panc->paloParent)
        for (const auto& up : pk->psw->aploAll)
            if (up->oid == oid && FLoInParentChain(up.get(), panc)) return up.get();
    for (const auto& up : pk->psw->aploAll)
        if (up->oid == oid) { ploAny = up.get(); break; }
    return ploAny;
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

const SHD* PshdPcKeptOfCopy(const LO* plo, int32_t id)
{
    if (!plo || s_mpcopyiwrec.empty()) return nullptr;
    const auto it = s_mpcopyiwrec.find(plo);
    const KEPT* pk = it != s_mpcopyiwrec.end() ? PkFind(it->second) : nullptr;
    if (!pk || pk->pckws != PCKWS_Ready) return nullptr;
    for (auto itS = pk->shds.ashd.rbegin(); itS != pk->shds.ashd.rend(); ++itS)
        if ((*itS)->id == id) return itS->get();
    return nullptr;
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
    const int iw=IwrecOfPcCopy(owner);
    const SOUNDMGR* mgr=nullptr;
    uint32_t bank=0;
    if(iw>=0){
        const KEPT* pk=PkFind(iw);
        if(!pk||pk->pckws!=PCKWS_Ready)return nullptr;
        mgr=&pk->sound;
        if(pk->fOwnBank)bank=pk->hbank;
        else if(std::memcmp(pk->sound.keyBank,g_sound.keyBank,sizeof(g_sound.keyBank))==0)bank=g_sound.hbank;
    }else if(g_transition.iwrecCur==3){
        mgr=&g_sound;bank=g_sound.hbank;
    }
    if(!mgr||!bank||size_t(sfxid)>=mgr->aisoundFromId.size())return nullptr;
    const int i=mgr->aisoundFromId[size_t(sfxid)];
    if(i<0||size_t(i)>=mgr->aflagsSound.size())return nullptr;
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

static LO* PloPcCloneIntoWorldImpl(SW* psw, LO* ptmpl, bool fAdd, ALO* paloParent, bool fNativeOnly, bool fPlayableCarm=false)
{
    if (!psw || !ptmpl) return nullptr;
    const std::size_t i0 = psw->aploLoad.size();
    LO* plo = PloCloneLo(ptmpl, psw, paloParent, fNativeOnly, fPlayableCarm);
    if (!plo) return nullptr;
    if (!fAdd) RemoveLo(psw, plo);   // (as a proxy's spare: out of the world until used)
    std::vector<LO*> anew(psw->aploLoad.begin() + std::ptrdiff_t(i0), psw->aploLoad.end());
    if (fNativeOnly)
        for (LO* p : anew) p->ploNs = paloParent ? static_cast<LO*>(paloParent) : plo;
    // (its sounds from its kept world's bank)
    int iwrecTmpl = -1;
    for (const KEPT* pk : s_akept)
        if (pk->psw && ptmpl->pcls && std::any_of(pk->psw->aploAll.begin(), pk->psw->aploAll.end(), [&](const auto& up) { return up.get() == ptmpl; })) iwrecTmpl = pk->iwrec;
    if (iwrecTmpl >= 0)
        for (LO* p : anew) s_mpcopyiwrec[p] = iwrecTmpl;
    if (s_fWorldStarting) return plo;   // (the world's start starts it with its own objects)
    // the world runs: its start's parts for the new objects alone (StartSw: the records, bone bindings, ASEG / SM tables,
    // then each object's slot-15 start in creation order); its start scripts run with the world's next deferred events
    if(fPlayableCarm){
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
    const bool bodyOK=!fPlayableCarm||FOwnCarmBindings3(anew,plo,true);
    auto* previousCarm=g_pguard3F;
    // Initialize side tables even for a rejected copy, then retire it.
    for (LO* p : anew) StartLoadedLo(psw, p);
    if(fPlayableCarm)g_pguard3F=previousCarm;
    // its emitters and explosions (the world's were built at its first update: the RC chopper's shots and bombs burst
    // with their own explosions, R44)
    AddEmittersOfNewLos(psw, anew);
    psw->aploLoad.erase(psw->aploLoad.begin() + std::ptrdiff_t(i0), psw->aploLoad.end());
    if(!bodyOK){RemoveLo(psw,plo);return nullptr;}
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
