// See modworld.h.
#include "modworld.h"

#include "cls.h"
#include "actor.h"
#include "clock.h"
#include "jump.h"
#include "menu.h"
#include "shop.h"
#include "sound.h"
#include "activate.h"
#include "lo.h"
#include "po.h"
#include "routetele.h"
#include "so.h"
#include "sw.h"
#include "transition.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <map>

namespace
{
void PutLe32(uint8_t* p, uint32_t u)
{
    p[0] = uint8_t(u);
    p[1] = uint8_t(u >> 8);
    p[2] = uint8_t(u >> 16);
    p[3] = uint8_t(u >> 24);
}

std::map<int, int> s_mpiwrecFilter;              // a new world's record -> its template's record
std::map<int, const CDisc::MODWORLD*> s_mpiwrecMod;

struct ARMED
{
    const cane::mods::Entry* pe = nullptr;
    bool fArmed = false;
};
std::vector<ARMED> s_aarmed;   // this world's sphere entries
uint32_t s_leoneArrivalSector = 0;
int s_leoneArrivalLoad = -1;
bool s_leoneArrivalIsTheater = false;
bool s_clubArrival = false;
bool s_policeArrival = false;
bool s_policeArrivalIsInterior = false;
bool s_clubArrivalIsInterior = false;
// Venice V035: use the player's native floor contact, not PAD overlap events.
// These 19 placed ALOs exist in V034; the original Sly3 class 0x5E is not a Sly2 PAD.
float s_tVeniceBounce = -1000.0f;

bool FVeniceBounceOid(OID oid)
{
    return (oid >= 182000 && oid <= 182006) || (oid >= 183000 && oid <= 183011);
}
LO* PloVeniceBounceOwner(LO* plo)
{
    for (int i = 0; plo && i < 16; ++i, plo = plo->paloParent)
        if (FVeniceBounceOid(plo->oid) && plo->fInWorld && !plo->fRemoved) return plo;
    return nullptr;
}

void UpdateVeniceBounce(SW* psw)
{
    const auto* pm = PmodworldOfRecord(g_transition.iwrecCur);
    if (!pm || pm->package != "venecia" || pm->w.id != "venice") return;
    if (g_clock.dt <= 0.0f || g_routetele.fPending || FMenuShown() || FShopShown()) return;
    if (g_clock.t < s_tVeniceBounce) s_tVeniceBounce = -1000.0f;
    if (g_clock.t - s_tVeniceBounce < 0.45f) return;
    LO* player = PloPoCurrent(psw);
    if (!player || !player->fInWorld || player->fRemoved) return;
    ACTOR* pa = PactorFromLo(player);
    if (!pa || !pa->palo || pa->nSubDF4 != -1 || pa->fNoContacts) return;
    // Do not interrupt ledges, scripted target launches, recovery or gadgets.
    const int st = pa->jump.state;
    if (st > 5 && st != 7) return;
    const XP* floor = pa->pxpFloor;
    if (!floor || floor->xpk != 0xE || floor->normal.z < 0.65f) return;
    // FindStepFloor records the support as end 1 (the player's probe is end 0).
    const XPD& support = floor->axpd[1];
    LO* pad = PloVeniceBounceOwner(support.palo);
    if (!pad && support.psoe) pad = PloVeniceBounceOwner(support.psoe->palo);
    if (!pad) pad = PloVeniceBounceOwner(support.paloRoot);
    if (!pad) return;
    glm::vec3 v = VelAloPos(pa->palo);
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || v.z > 65.0f) return;
    // Ignore floor probes that merely see a surface below the actor.
    const float dz = PosAloCenter(pa->palo).z + pa->vecBase.z - support.pos.z;
    if (!std::isfinite(dz) || dz < -35.0f || dz > 60.0f) return;
    const float speed = std::sqrt(v.x*v.x + v.y*v.y);
    if (speed > 300.0f) { v.x *= 300.0f/speed; v.y *= 300.0f/speed; }
    v.z = 1150.0f; // provisional rebound strength, not a decoded Sly3 constant
    // Same launch state as pad.cpp's LaunchActorTo, but vertical and steerable.
    // Set velocity before SetJumpKind, which reads it for its heading/speed.
    SetAloVelocityTo(pa->palo, v);
    SetJumpKind(&pa->jump, 8, 0, nullptr);
    pa->jump.n40 = 3;
    pa->jump.vecA0 = glm::vec3(v.x, v.y, 0.0f);
    pa->jump.g34 = 1.0f;
    pa->pxpFloor = nullptr;
    s_tVeniceBounce = g_clock.t;
    if (CSndPlain* snd = PsndNewPlain(2)) snd->SetSource(pad); // native PAD sound
    std::printf("Venice bounce: object %d, player %d, vz %.0f\n", pad->oid, player->oid, v.z);
}
}  // namespace

int IwrecOfWorldArg(const std::string& arg)
{
    const auto& awrec = AwrecWorlds();
    std::string name = arg;
    // "@id" or a package's world id: that new world's name
    const std::string id = !arg.empty() && arg[0] == '@' ? arg.substr(1) : arg;
    for (const CDisc::MODWORLD& m : g_disc.AmodWorld())
        if (m.w.id == id || (m.package + "/" + m.w.id) == id) name = m.w.name;
    int iwrec = IwrecOfWorldName(awrec, name);
    if (iwrec < 0)   // (any case: "paris")
        for (std::size_t i = 0; i < awrec.size() && iwrec < 0; ++i)
        {
            std::string n = g_disc.SzWorldName(awrec[i].fk.isector), a = name;
            for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
            for (char& c : a) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (!n.empty() && n == a && awrec[i].fk.cb) iwrec = int(i);
        }
    return iwrec;
}

int IwrecOfWorldName(const std::vector<WREC>& awrec, const std::string& name)
{
    const uint32_t isector = g_disc.IsectorOfWorldName(name);
    if (!isector) return -1;
    for (std::size_t i = 0; i < awrec.size(); ++i)
        if (awrec[i].fk.isector == isector && awrec[i].fk.cb) return int(i);
    return -1;
}

void AppendModWorldRecords(std::vector<WREC>& awrec)
{
    const auto& amod = g_disc.AmodWorld();
    if (amod.empty() || awrec.empty()) return;
    // (a list from a world file has the disc's records only; one made before has the new worlds of then: made again)
    awrec.erase(std::remove_if(awrec.begin(), awrec.end(), [](const WREC& w) {
        return w.fk.isector >= CDisc::ISECTOR_MODWORLD && w.fk.isector < CDisc::ISECTOR_MODWORLD + 0x100000u;
    }), awrec.end());
    const std::size_t cdisc = awrec.size();
    for (std::size_t i = 0; i < amod.size(); ++i)
    {
        const CDisc::MODWORLD& m = amod[i];
        WREC w;
        w.fk.isector = m.isector;
        w.fk.cb = 1;
        w.fk.id = 0x7F000000u + (m.isector - CDisc::ISECTOR_MODWORLD);   // (stable: the sector's slot)
        // (the key as FkFromRecord decodes it: sector = (w0 ^ w34) + 0xCA0, cb = w4 ^ w3C, id = w8 ^ w38)
        PutLe32(w.abRecord + 0x00, m.isector - 0xCA0u);
        PutLe32(w.abRecord + 0x04, w.fk.cb);
        PutLe32(w.abRecord + 0x08, w.fk.id);
        std::memcpy(w.abRecord + 0x10, "SafeHouse mod", 13);
        w.slot = m.w.episode;
        w.kind = m.w.kind;
        w.fMain = false;
        const int iwrec = int(awrec.size());
        int filter = iwrec;
        const uint32_t isectorTpl = m.w.templateWorld.empty() ? 0 : g_disc.IsectorOfWorldName(m.w.templateWorld);
        for (std::size_t k = 0; k < cdisc && isectorTpl; ++k)
            if (awrec[k].fk.isector == isectorTpl) { filter = int(k); break; }
        s_mpiwrecFilter[iwrec] = filter;
        s_mpiwrecMod[iwrec] = &m;
        awrec.push_back(w);
    }
}

int IwrecFilterOf(int iwrec)
{
    const auto it = s_mpiwrecFilter.find(iwrec);
    return it != s_mpiwrecFilter.end() ? it->second : iwrec;
}

const CDisc::MODWORLD* PmodworldOfRecord(int iwrec)
{
    const auto it = s_mpiwrecMod.find(iwrec);
    return it != s_mpiwrecMod.end() ? it->second : nullptr;
}

bool FModWorldRecord(int iwrec) { return PmodworldOfRecord(iwrec) != nullptr; }

// Teatro Leone: operate the main door only when both custom worlds are registered.
// No fixed world record number and no changes to either world's normal spawn.
bool FLeoneOperaWarp(SW* psw, bool request)
{
    if (!psw || g_transition.fPending || g_transition.wipes != WIPES_Idle) return false;
    const auto* from = PmodworldOfRecord(g_transition.iwrecCur);
    if (!from) return false;
    const bool toTheater = from->w.id == "venice" && from->package == "venecia";
    const bool toVenice = from->w.id == "teatro-leone" && from->package == "teatro-leone";
    if (!toTheater && !toVenice) return false;
    const char* destId = toTheater ? "teatro-leone" : "venice";
    const char* destPackage = toTheater ? "teatro-leone" : "venecia";
    const auto& records = AwrecWorlds();
    int dest = -1;
    for (int i = 0; i < static_cast<int>(records.size()); ++i)
    {
        const auto* to = PmodworldOfRecord(i);
        if (to && to->w.id == destId && to->package == destPackage && records[i].fk.cb)
        { dest = i; break; }
    }
    if (dest < 0)
    {
        std::fprintf(stderr, "Teatro Leone opera: destination %s not registered (install/enable both worlds)\n", destId);
        return false;
    }
    if (request)
    {
        s_leoneArrivalSector = records[dest].fk.isector;
        s_leoneArrivalLoad = g_cTransitionLoads + 1;
        s_leoneArrivalIsTheater = toTheater;
        s_clubArrival = false;
        s_policeArrival = false;
        std::printf("Teatro Leone opera: warp to %s, record %d\n", destId, dest);
        RequestWorldWarp(psw, dest, -1, 0x30A);
    }
    return true;
}

// Club Octavio: independent connection to the basement door in Venice.
bool FClubDoorWarp(SW* psw, bool request)
{
    if (!psw || g_transition.fPending || g_transition.wipes != WIPES_Idle) return false;
    const auto* from = PmodworldOfRecord(g_transition.iwrecCur);
    if (!from) return false;
    const bool toClub = from->w.id == "venice" && from->package == "venecia";
    const bool toVenice = from->w.id == "club-privato-di-octavio" && from->package == "teatro-leone";
    if (!toClub && !toVenice) return false;
    const char* destId = toClub ? "club-privato-di-octavio" : "venice";
    const char* destPackage = toClub ? "teatro-leone" : "venecia";
    const auto& records = AwrecWorlds();
    for (int i = 0; i < static_cast<int>(records.size()); ++i)
    {
        const auto* to = PmodworldOfRecord(i);
        if (!to || to->w.id != destId || to->package != destPackage || !records[i].fk.cb) continue;
        if (request)
        {
            s_leoneArrivalSector = records[i].fk.isector;
            s_leoneArrivalLoad = g_cTransitionLoads + 1;
            s_clubArrival = true;
            s_policeArrival = false;
            s_clubArrivalIsInterior = toClub;
            std::printf("Octavio club: warp to %s, record %d\n", destId, i);
            RequestWorldWarp(psw, i, -1, 0x30A);
        }
        return true;
    }
    if (request) std::fprintf(stderr, "Octavio club: destination %s is not registered\n", destId);
    return false;
}

// Interpol portal: both worlds must be registered. No template world replacement.
bool FPoliceDoorWarp(SW* psw, bool request)
{
    if (!psw || g_transition.fPending || g_transition.wipes != WIPES_Idle) return false;
    const auto* from = PmodworldOfRecord(g_transition.iwrecCur);
    if (!from) return false;
    const auto isPolice = [](const CDisc::MODWORLD* p) {
        return p && (p->w.id == "comisar-a-de-venecia" || p->w.name == "Comisar\xc3\xad" "a de Venecia");
    };
    const bool toPolice = from->w.id == "venice" && from->package == "venecia";
    if (!toPolice && !isPolice(from)) return false;
    const auto& records = AwrecWorlds();
    for (int i = 0; i < static_cast<int>(records.size()); ++i)
    {
        const auto* to = PmodworldOfRecord(i);
        if (!to || !records[i].fk.cb) continue;
        if (toPolice ? !isPolice(to) : (to->w.id != "venice" || to->package != "venecia")) continue;
        if (request)
        {
            s_leoneArrivalSector = records[i].fk.isector;
            s_leoneArrivalLoad = g_cTransitionLoads + 1;
            s_clubArrival = false;
            s_policeArrival = true;
            s_policeArrivalIsInterior = toPolice;
            std::printf("Interpol: warp to %s, record %d\n", to->w.id.c_str(), i);
            RequestWorldWarp(psw, i, -1, 0x30A);
        }
        return true;
    }
    if (request) std::fprintf(stderr, "Interpol: destination not registered\n");
    return false;
}

void OnModWorldStarted(SW* psw, int iwrec, bool fCheckpoint)
{
    s_aarmed.clear();
    s_tVeniceBounce = -1000.0f;
    if (!psw) return;
    const auto& awrec = AwrecWorlds();
    std::string world;
    if (iwrec >= 0 && iwrec < int(awrec.size())) world = g_disc.SzWorldName(awrec[std::size_t(iwrec)].fk.isector);
    // a new world's spawn
    if (const CDisc::MODWORLD* pm = PmodworldOfRecord(iwrec); pm && pm->w.hasSpawn && !fCheckpoint)
    {
        g_routetele = ROUTETELE{};
        g_routetele.fPending = true;
        g_routetele.x = pm->w.spawn[0];
        g_routetele.y = pm->w.spawn[1];
        g_routetele.z = pm->w.spawn[2];
        g_routetele.h = pm->w.spawn[3];
        g_routetele.fH = true;
        std::printf("mods: new world \"%s\" (record %d): the player at its spawn %.0f %.0f %.0f\n", world.c_str(), iwrec,
                    pm->w.spawn[0], pm->w.spawn[1], pm->w.spawn[2]);
    }
    if (s_leoneArrivalSector && g_cTransitionLoads >= s_leoneArrivalLoad)
    {
        const bool match = g_cTransitionLoads == s_leoneArrivalLoad && iwrec >= 0 &&
            iwrec < static_cast<int>(awrec.size()) && awrec[iwrec].fk.isector == s_leoneArrivalSector;
        const bool clubArrival = s_clubArrival;
        const bool policeArrival = s_policeArrival;
        s_policeArrival = false;
        s_clubArrival = false;
        s_leoneArrivalSector = 0;
        s_leoneArrivalLoad = -1;
        if (match)
        {
            // The supplied point is approximate; keep heading inherited from the destination.
            g_routetele = ROUTETELE{};
            g_routetele.fPending = true;
            if (policeArrival)
            {
                // Door transfers use the doorway coordinates, not the normal office spawn.
                g_routetele.x = s_policeArrivalIsInterior ? -1227.0f : -7882.0f;
                g_routetele.y = s_policeArrivalIsInterior ? 5184.0f : 2459.0f;
                g_routetele.z = s_policeArrivalIsInterior ? 1989.0f : 200.0f;
            }
            else if (clubArrival)
            {
                g_routetele.x = s_clubArrivalIsInterior ? -5836.0f : 11353.0f;
                g_routetele.y = s_clubArrivalIsInterior ? 1554.0f : 8063.0f;
                g_routetele.z = s_clubArrivalIsInterior ? 224.0f : 400.0f;
            }
            else if (s_leoneArrivalIsTheater)
            {
                // Verified entrance spawn from the user's teatro-leone editor mod.json.
                // Use it even if a stale package has a different normal spawn.
                g_routetele.x = -7152.1767578125f;
                g_routetele.y = -11513.2197265625f;
                g_routetele.z = 1051.70947265625f;
                g_routetele.h = -3.141592264175415f;
                g_routetele.fH = true;
            }
            else
            {
                g_routetele.x = 9888.0f;
                g_routetele.y = 7857.0f;
                g_routetele.z = 576.0f;
            }
            if (LO* cur = PloPoCurrent(psw); (!cur || cur->Cid() == 0x46) && !psw->mpcidaplo[0x35].empty())
            {
                LO* sly = psw->mpcidaplo[0x35][0];
                if (!sly->fInWorld) AddLo(psw, sly);
                EnablePo(psw, sly, 1);
                g_transition.ploPlayer = PloPoCurrent(psw);
            }
            std::printf("%s: arrival in %s at %.0f %.0f %.0f\n",
                        policeArrival ? "Interpol" : (clubArrival ? "Octavio club" : "Teatro Leone opera"),
                        policeArrival ? (s_policeArrivalIsInterior ? "Comisaria" : "Venice") :
                        clubArrival ? (s_clubArrivalIsInterior ? "Club Privato di Octavio" : "Venice") :
                                      (s_leoneArrivalIsTheater ? "Teatro Leone" : "Venice"),
                        g_routetele.x, g_routetele.y, g_routetele.z);
        }
    }
    if (world.empty()) return;
    for (const cane::mods::Entry& e : g_disc.Aentry())
    {
        if (e.world != world) continue;
        const int iwrecTo = IwrecOfWorldName(awrec, e.to);
        if (iwrecTo < 0)
        {
            std::fprintf(stderr, "mods: an entry of %s leads to \"%s\", which is not there\n", world.c_str(), e.to.c_str());
            continue;
        }
        if (e.exit >= 0)
        {
            // an exit object (class 0x1A, LOXSHAPE): its world key (+0x144) and point (+0x150)
            LO* pexit = nullptr;
            for (LO* plo : psw->mpcidaplo[0x1A])
                if (plo->oid == e.exit) pexit = plo;
            auto* px = dynamic_cast<LOXSHAPE*>(pexit);
            if (!px)
            {
                std::fprintf(stderr, "mods: %s has no exit %d (an entry to %s)\n", world.c_str(), e.exit, e.to.c_str());
                continue;
            }
            std::array<uint8_t, 64> key{};
            std::memcpy(key.data(), awrec[std::size_t(iwrecTo)].abRecord, 64);
            if (px->aabKey.empty()) px->aabKey.push_back(key);
            else px->aabKey[0] = key;
            px->aabKey.resize(1);   // (no movies before a mod's world)
            if (e.point >= 0) px->SetField(0, 0x150, uint32_t(e.point));
            std::printf("mods: exit %d of %s leads to %s (record %d)\n", e.exit, world.c_str(), e.to.c_str(), iwrecTo);
        }
        else s_aarmed.push_back({&e, false});
    }
}

void UpdateModEntries(SW* psw)
{
    if (!psw || g_transition.fPending || g_transition.wipes != WIPES_Idle) return;
    UpdateVeniceBounce(psw); // must run even when this world has no sphere exits
    if (s_aarmed.empty()) return;
    LO* ppo = PloPoCurrent(psw);
    if (!ppo || !FCidDerivedFrom(ppo->Cid(), 0x30)) return;
    const glm::vec3 pos = PosAloCenter(static_cast<ALO*>(ppo));
    for (ARMED& a : s_aarmed)
    {
        const cane::mods::Entry& e = *a.pe;
        const bool fIn = glm::length(pos - glm::vec3(e.at[0], e.at[1], e.at[2])) <= e.radius;
        if (!fIn) { a.fArmed = true; continue; }
        if (!a.fArmed) continue;   // (started inside: armed once the player has left the sphere)
        a.fArmed = false;
        const int iwrecTo = IwrecOfWorldName(AwrecWorlds(), e.to);
        if (iwrecTo < 0) continue;
        std::printf("mods: entry of %s at %.0f %.0f %.0f: to %s (record %d)\n", e.world.c_str(), e.at[0], e.at[1], e.at[2], e.to.c_str(), iwrecTo);
        RequestTransition(psw, AwrecWorlds()[std::size_t(iwrecTo)].abRecord, e.point >= 0 ? e.point : 0x189, -1, 0, 0x30A);
        return;
    }
}
