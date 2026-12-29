#include <execinfo.h>
#if defined(__linux__)
#include <link.h>    // (debug: SLY3_FIELDAUDIT, the module base for caller offsets)
#include <unistd.h>
#endif
#include <map>
#include <tuple>
#include <unordered_map>
#include <memory>
#include <set>
#include "wr.h"
#include "game/sly3.h"
#include "worldglobals.h"
#include "brx.h"
#include "pcloader.h"
#include "ai.h"
#include "sm.h"
#include <cstring>
#include "game/cond3.h"
#include "game/scpt3.h"
#include "breakable.h"
#include "hide.h"
#include "vehiclehooks.h"
#include "booty.h"
#include "objmethod.h"
#include "sidebag.h"
#include "frame.h"
#include "gc.h"

#include "activate.h"
#include "animfind.h"
#include "trigger.h"
#include "sound.h"
#include "clock.h"

#include "alo.h"

#include "bis.h"
#include "disc.h"
#include "editrec.h"
#include "readtrace.h"
#include "sw.h"
#include "shd.h"
#include "splicemap.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <string>

BRXSTATS g_brxstats;
WALK g_walk;
WORLD_VALUE(g_brxstats);   // (PC: moved aside while a kept world loads, worldglobals.h)

// The world filter (orig 0x3E1110, read by 0x210A88): the world record index being loaded; -1 matches anything.
int g_nFilterCur = -1;
WORLD_VALUE(g_nFilterCur);   // (PC: moved aside while a kept world loads, worldglobals.h)
// A kept world's prefix also replaces the Sly 3 script world index, display flags
// and condition set. Restore all three before live actors run their spawn scripts.
// In Venice a reused guard selects its body and behaviour using <world-index>.
WORLD_VALUE(g_nFilterCur3);
WORLD_VALUE(g_grfGame3);
WORLD_VALUE(g_condset3);

// orig3: 0x151C98 FFilterMatches (Sly 2 0x13FAD0; game/cond3.h: no filter, the current one -1, or the world's index
// in the list)
bool FFilterMatches(int cfilter, const int16_t* afilter) { return FFilterMatches3(cfilter, afilter); }

// CBinaryInputStream::Skip (0x1179B8)
void SkipBytes(CBinaryInputStream* pbis, size_t cb) { pbis->Skip(cb); }

namespace
{
std::vector<LO*> s_aploLoading;  // the objects whose loads are running, innermost last

void LoadLoBody(LO* plo, CBinaryInputStream* pbis)
{
    s_aploLoading.push_back(plo);
    try
    {
        plo->pcls->pfnLoad(plo, pbis);
    }
    catch (...)
    {
        s_aploLoading.pop_back();
        throw;
    }
    s_aploLoading.pop_back();
}
}

namespace
{
constexpr uint32_t VA_AEOPID = S3VA(0x2AC880);  // the option descriptors (orig3 0x32CA80), 0x28 bytes each
constexpr uint32_t CB_EOPID = sly3::CB_EOPID;

// Sly 2's EOPID table (game/gen/eopid2.inc) and the Sly 3 -> Sly 2 EOPID map
struct EOPID2ROW { int eopid, k; uint32_t grf, pfnArray, pfnScript, c18, pfnGet; };
constexpr EOPID2ROW c_aeopid2[] = {
#define EOPID2(e, k, g, a, s, c, p) {e, k, g, a, s, c, p},
#include "game/gen/eopid2.inc"
#undef EOPID2
};
const EOPID2ROW* Peopid2(int e2) { return e2 >= 0 && e2 < int(std::size(c_aeopid2)) ? &c_aeopid2[e2] : nullptr; }
int Eopid2FromEopid3(int e3)
{
    static const std::vector<int> s_a = [] {
        std::vector<int> a(sly3::CEOPID, -1);
        for (const auto& r : sly3::gen::aeopid)
            if (r.v3 >= 0 && r.v3 < sly3::CEOPID) a[size_t(r.v3)] = int(r.v2);
        return a;
    }();
    return e3 >= 0 && e3 < int(s_a.size()) ? s_a[size_t(e3)] : -1;
}

struct EOPID
{
    int k;            // +0x00: the option's kind (OTYP)
    int grf;          // +0x04
    int c18;          // +0x18: the field offset (grf 0x80) or the CRef count (grf 0x400)
    uint32_t pfnGet;  // +0x24: the sub-object getter (grf 0x2000), a GCC 2.95 PMF's function
    uint32_t pfnArray;  // +0x08: the function a CRef-array option (grf 0x400) is handed to
    uint32_t pfnScript;  // +0x10: the method's thunk the scripts call (a copy's attach, 0x1CAEC8: grf 1 without 0x400)
};

EOPID EopidFromIndex(int i)
{
    const uint32_t va = VA_AEOPID + static_cast<uint32_t>(i) * CB_EOPID;
    EOPID e;
    e.k = static_cast<int>(g_disc.U32Elf(va));
    e.grf = static_cast<int>(g_disc.U32Elf(va + 4));
    e.c18 = static_cast<int>(g_disc.U32Elf(va + 0x18));
    e.pfnGet = g_disc.U32Elf(va + 0x24);
    e.pfnArray = g_disc.U32Elf(va + 0x08);
    e.pfnScript = g_disc.U32Elf(va + 0x10);
    // (Sly 3) A field option (grf 0x80 / 0x10, no CRef array) is stored at its Sly 2 twin's offset and getter
    // (game/gen/eopid2.inc, eopidmap.inc), the ones the copied code reads (U32Field(0x206378, 0xF8)); the value's
    // kind stays Sly 3's (the data's). Options with no twin keep Sly 3's (no copied code names them).
    if ((e.grf & 0x90) && !(e.grf & 0x401))
        if (const EOPID2ROW* p2 = Peopid2(Eopid2FromEopid3(i)); p2 && (p2->grf & 0x90) && !(p2->grf & 0x401) &&
                                                               ((p2->grf ^ e.grf) & 0x2000) == 0)
        {
            // (a set-only Sly 2 twin (grf 0x10) has no +0x18 (0): its field is its +0x10, ibSet; 7 Sly 3 records were
            // stored at offset 0 natively, e.g. EOPID 1622's LM at +0x40 of the twin 1402)
            e.c18 = static_cast<int>((p2->grf & 0x80) ? p2->c18 : p2->pfnScript);
            e.pfnGet = p2->pfnGet;
        }
    return e;
}

}  // namespace

// ---------------------------------------------------------------- PC: where field options live (LO::afield)
// The original stores an option's value in the object at its record's offset: the loader at ibFile (+0x18, 0x150AE8),
// a script's seto! at ibSet (+0x10, 0x201110; the same offset when both are set), the game's code reads the struct.
// Natively the values live in LO::afield, keyed by (sub-object getter, offset), and the code copied from Sly 2 reads
// Sly 2's offsets: an option with a Sly 2 twin (eopidmap.inc) is stored at the twin's offset and getter (EopidFromIndex),
// one without at Sly 3's. This is the one place that decides it, for the loader, the splice's seto! / the field getter
// (spliceglue.cpp) and the code written from Sly 3 (LO::U32Field3 / SetField3: the original's offsets, translated
// here). Where a translated option's words would land on the words of an option stored at Sly 3's offset (21 pairs in
// 14 classes, e.g. the water's flow (Sly 2's +0x160) on its Sly 3 field +0x168, EOPID 927), the second is stored apart
// (FIELD_TAG3 | its Sly 3 offset: only U32Field3 reaches it), as no two such options share a word in the original.
namespace
{
constexpr uint32_t FIELD_TAG3 = 0x40000000u;

// the words an option's value fills (the loader's stores: kind 1 one float, 10 two, 2 / 9 / 11 three, else one word)
int CwordField(int k) { return k == 1 ? 1 : k == 10 ? 2 : (k == 2 || k == 9 || k == 11) ? 3 : 1; }

bool FFieldRecord(uint32_t grf) { return (grf & 0x90) && !(grf & 0x401); }

// the original's key: (the record's sub-object getter (grf 0x2000), ibFile (grf 0x80) or ibSet (grf 0x10))
OPTFIELDKEY Sly3FieldKey(int eopid)
{
    OPTFIELDKEY key;
    if (eopid < 0 || eopid >= sly3::CEOPID) return key;
    const uint32_t va = VA_AEOPID + static_cast<uint32_t>(eopid) * CB_EOPID;
    const uint32_t grf = g_disc.U32Elf(va + 4);
    if (!FFieldRecord(grf)) return key;
    key.fValid = true;
    key.pfnGet = (grf & 0x2000) ? g_disc.U32Elf(va + 0x24) : 0;
    key.ib = g_disc.U32Elf(va + ((grf & 0x80) ? 0x18 : 0x10));
    return key;
}

// the key without the class's collisions: the Sly 2 twin's (EopidFromIndex), else Sly 3's
OPTFIELDKEY TranslatedFieldKey(int eopid)
{
    OPTFIELDKEY key = Sly3FieldKey(eopid);
    if (!key.fValid) return key;
    const uint32_t grf = g_disc.U32Elf(VA_AEOPID + static_cast<uint32_t>(eopid) * CB_EOPID + 4);
    if (const EOPID2ROW* p2 = Peopid2(Eopid2FromEopid3(eopid)); p2 && FFieldRecord(p2->grf) && ((p2->grf ^ grf) & 0x2000) == 0)
    {
        key.ib = (p2->grf & 0x80) ? p2->c18 : p2->pfnScript;
        key.pfnGet = (grf & 0x2000) ? p2->pfnGet : 0;
    }
    return key;
}

struct CLASSFIELDS
{
    std::unordered_map<int, OPTFIELDKEY> mpeopidkey;                                  // EOPID -> where it is stored
    std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> mpword3;   // the original's word -> its store
};

// the class's field options (its list D_00279AD0[cid], the splice's EopidFromOptid table: the inherited ones too)
std::vector<int> AeopidFieldsOfClass(int cid)
{
    std::vector<int> a;
    if (cid < 0 || cid >= sly3::CCLASS) return a;
    const uint32_t vaTable = S3VA(0x279AD0);
    const uint32_t c = g_disc.U32Elf(vaTable + uint32_t(cid) * 8), va = g_disc.U32Elf(vaTable + uint32_t(cid) * 8 + 4);
    if (c == 0 || c > 4096 || !va) return a;
    for (uint32_t i = 0; i < c; ++i)
    {
        const int eopid = static_cast<int>((g_disc.U32Elf(va + i * 8 + 4) - VA_AEOPID) / CB_EOPID);
        if (eopid >= 0 && eopid < sly3::CEOPID && FFieldRecord(g_disc.U32Elf(VA_AEOPID + uint32_t(eopid) * CB_EOPID + 4)))
            a.push_back(eopid);
    }
    std::sort(a.begin(), a.end());
    a.erase(std::unique(a.begin(), a.end()), a.end());
    return a;
}

const CLASSFIELDS* PclassFields(int cid)
{
    static std::vector<std::unique_ptr<CLASSFIELDS>> s_a(sly3::CCLASS);
    if (cid < 0 || cid >= sly3::CCLASS) return nullptr;
    if (s_a[size_t(cid)]) return s_a[size_t(cid)].get();
    auto pcf = std::make_unique<CLASSFIELDS>();
    const std::vector<int> aeopid = AeopidFieldsOfClass(cid);
    using WORD = std::pair<uint32_t, uint32_t>;
    auto words = [](const OPTFIELDKEY& k, int eopid) {
        std::vector<WORD> a;
        const int c = CwordField(static_cast<int>(g_disc.U32Elf(VA_AEOPID + uint32_t(eopid) * CB_EOPID)));
        for (int i = 0; i < c; ++i) a.emplace_back(k.pfnGet, k.ib + 4u * uint32_t(i));
        return a;
    };
    auto overlap3 = [&](int e1, int e2) {   // (the two share a word in the original too: an alias the game has)
        const std::vector<WORD> a1 = words(Sly3FieldKey(e1), e1), a2 = words(Sly3FieldKey(e2), e2);
        for (const WORD& w : a1)
            if (std::find(a2.begin(), a2.end(), w) != a2.end()) return true;
        return false;
    };
    std::map<WORD, int> mpwordeopid;   // the words the translated options fill
    for (int eopid : aeopid)
    {
        const OPTFIELDKEY k = TranslatedFieldKey(eopid);
        if (k == Sly3FieldKey(eopid)) continue;
        pcf->mpeopidkey[eopid] = k;
        for (const WORD& w : words(k, eopid)) mpwordeopid.emplace(w, eopid);
    }
    for (int eopid : aeopid)
    {
        OPTFIELDKEY k = TranslatedFieldKey(eopid);
        if (!(k == Sly3FieldKey(eopid))) continue;
        for (const WORD& w : words(k, eopid))
            if (auto it = mpwordeopid.find(w); it != mpwordeopid.end() && !overlap3(it->second, eopid))
            {
                k.ib |= FIELD_TAG3;
                break;
            }
        pcf->mpeopidkey[eopid] = k;
    }
    for (int eopid : aeopid)
    {
        const std::vector<WORD> a3 = words(Sly3FieldKey(eopid), eopid), a = words(pcf->mpeopidkey[eopid], eopid);
        for (size_t i = 0; i < a3.size(); ++i) pcf->mpword3.emplace(a3[i], a[i]);
    }
    s_a[size_t(cid)] = std::move(pcf);
    return s_a[size_t(cid)].get();
}
}

OPTFIELDKEY OptionFieldKey(int cid, int eopid3)
{
    if (const CLASSFIELDS* pcf = PclassFields(cid))
        if (auto it = pcf->mpeopidkey.find(eopid3); it != pcf->mpeopidkey.end()) return it->second;
    return TranslatedFieldKey(eopid3);   // (an option outside the class's list: no collision to resolve)
}

OPTFIELDKEY Sly3OptionFieldKey(int eopid3) { return Sly3FieldKey(eopid3); }

void FieldWordFromSly3(int cid, uint32_t pfnGet3, uint32_t ib3, uint32_t* ppfnGet, uint32_t* pib)
{
    *ppfnGet = pfnGet3;
    *pib = ib3;
    if (const CLASSFIELDS* pcf = PclassFields(cid))
        if (auto it = pcf->mpword3.find({pfnGet3, ib3}); it != pcf->mpword3.end())
        {
            *ppfnGet = it->second.first;
            *pib = it->second.second;
        }
}

namespace
{
OPTFIELDKEY LoadFieldKeyImpl(int cid, int eopid)
{
    OPTFIELDKEY key;
    if (eopid < 0 || eopid >= sly3::CEOPID) return key;
    // (the loader masks the record's flags with 0x2580: a field is stored for grf 0x80 without 0x401)
    const uint32_t grf = g_disc.U32Elf(VA_AEOPID + static_cast<uint32_t>(eopid) * CB_EOPID + 4);
    if (!(grf & 0x80) || (grf & 0x401)) return key;
    return OptionFieldKey(cid, eopid);
}
}

namespace
{
// The value of an option of kind k read by the field (grf 0x80) and setter paths of 0x13E818 (the same reads).
OPTVAL ReadOptionValue(int k, CBinaryInputStream* pbis)
{
    OPTVAL v;
    v.k = k;
    switch (k < 24 ? k : 24)
    {
    case 0: v.n = pbis->U8Read(); break;
    case 5: case 6: v.n = pbis->S32Read(); break;
    case 1: v.ag[0] = pbis->F32Read(); break;
    case 10:
        v.ag[0] = pbis->F32Read();
        v.ag[1] = pbis->F32Read();
        break;
    case 2: case 9: case 11:
    case 4:  // euler angles (the original makes a matrix of them, 0x11B570)
        for (int i = 0; i < 3; ++i) v.ag[i] = pbis->F32Read();
        break;
    case 3: case 12:
        for (int i = 0; i < 4; ++i) v.ag[i] = pbis->F32Read();
        break;
    case 13:   // a colour (orig3 0x150AE8: through 0x236908, the 3-D mode's adjustment)
    {
        uint32_t u = pbis->U32Read();
        AdjustRgba(&u);
        v.n = static_cast<int32_t>(u);
        break;
    }
    case 22:
    {
        const int c = pbis->U16Read();
        v.an.resize(c);
        pbis->Read(static_cast<std::size_t>(c) * 2, v.an.data());
        break;
    }
    case 8: case 18: case 24:
    {
        const int cls = (k & ~0x8000) >> 12;
        if (cls == 1) v.n = static_cast<int32_t>(pbis->U32Read());
        else if (cls == 2) v.n = pbis->S32Read();  // an object's oid (resolved now or after the load)
        break;
    }
    default: v.n = pbis->S16Read(); break;
    }
    return v;
}
}

// (debug: SLY3_FIELDAUDIT=DIR, brx.h) the native reads of afield: (cid, getter, offset, caller) -> count
namespace
{
struct FIELDAUDIT
{
    std::string dir;
    std::map<std::tuple<int, uint32_t, uint32_t, uintptr_t, char>, uint64_t> mpcount;
    ~FIELDAUDIT()
    {
        uintptr_t base = 0;
#if defined(__linux__)
        dl_iterate_phdr([](dl_phdr_info* pi, size_t, void* pv) { *static_cast<uintptr_t*>(pv) = pi->dlpi_addr; return 1; }, &base);
        const std::string path = dir + "/reads." + std::to_string(getpid()) + ".tsv";
#else
        const std::string path = dir + "/reads.tsv";
#endif
        if (std::FILE* pf = std::fopen(path.c_str(), "w"))
        {
            for (const auto& [k, c] : mpcount)
                std::fprintf(pf, "%d\t0x%X\t0x%X\t0x%lX\t%llu\t%c\n", std::get<0>(k), std::get<1>(k), std::get<2>(k),
                             static_cast<unsigned long>(std::get<3>(k) - base), static_cast<unsigned long long>(c), std::get<4>(k));
            std::fclose(pf);
        }
    }
};
FIELDAUDIT* PfieldAudit()
{
    static FIELDAUDIT* s_p = [] {
        const char* sz = std::getenv("SLY3_FIELDAUDIT");
        if (!sz || !*sz) return static_cast<FIELDAUDIT*>(nullptr);
        static FIELDAUDIT s_audit;
        s_audit.dir = sz;
        return &s_audit;
    }();
    return s_p;
}
}

namespace
{
uint32_t U32FieldRaw(const LO* plo, uint32_t pfnGetter, uint32_t ib, uint32_t uDefault)
{
    const uint64_t key = (uint64_t(pfnGetter) << 32) | ib;
    for (const auto& [k, u] : plo->afield)
        if (k == key) return u;
    return uDefault;
}
void SetFieldRaw(LO* plo, uint32_t pfnGetter, uint32_t ib, uint32_t u)
{
    const uint64_t key = (uint64_t(pfnGetter) << 32) | ib;
    if (static const int s_ib = std::getenv("SLY2N_FIELDPRINT") ? int(std::strtol(std::getenv("SLY2N_FIELDPRINT"), nullptr, 0)) : -1; s_ib == int(ib))
        std::printf("field %d +0x%X = %u (getter 0x%X)\n", plo->oid, ib, u, pfnGetter);  // (debug: a field's stores)
    if (static const int s_oid = std::getenv("SLY2N_FIELDOID") ? std::atoi(std::getenv("SLY2N_FIELDOID")) : -2; s_oid == plo->oid)   // (-2: off; -1 is an unnamed object)
        std::printf("field %d +0x%X = 0x%X (getter 0x%X)\n", plo->oid, ib, u, pfnGetter);  // (debug: an object's stores)
    for (auto& [k, uOld] : plo->afield)
        if (k == key) { uOld = u; return; }
    plo->afield.emplace_back(key, u);
}
inline void NoteFieldAccess(const LO* plo, uint32_t pfnGetter, uint32_t ib, char ch, void* pvCaller)
{
    if (FIELDAUDIT* pa = PfieldAudit()) [[unlikely]]
        ++pa->mpcount[{plo->Cid(), pfnGetter, ib, reinterpret_cast<uintptr_t>(pvCaller), ch}];
}
}

uint32_t LO::U32Field(uint32_t pfnGetter, uint32_t ib, uint32_t uDefault) const
{
    NoteFieldAccess(this, pfnGetter, ib, 'r', __builtin_return_address(0));
    return U32FieldRaw(this, pfnGetter, ib, uDefault);
}

void LO::SetField(uint32_t pfnGetter, uint32_t ib, uint32_t u)
{
    NoteFieldAccess(this, pfnGetter, ib, 'w', __builtin_return_address(0));
    SetFieldRaw(this, pfnGetter, ib, u);
}

uint32_t LO::U32Field3(uint32_t pfnGetter3, uint32_t ib3, uint32_t uDefault) const
{
    uint32_t pfn, ib;
    FieldWordFromSly3(Cid(), pfnGetter3, ib3, &pfn, &ib);
    NoteFieldAccess(this, pfn, ib, 'R', __builtin_return_address(0));
    return U32FieldRaw(this, pfn, ib, uDefault);
}

void LO::SetField3(uint32_t pfnGetter3, uint32_t ib3, uint32_t u)
{
    uint32_t pfn, ib;
    FieldWordFromSly3(Cid(), pfnGetter3, ib3, &pfn, &ib);
    NoteFieldAccess(this, pfn, ib, 'W', __builtin_return_address(0));
    SetFieldRaw(this, pfn, ib, u);
}

// orig 0x0013E690 RefReadOption
OPTVAL RefReadOption(int k, CBinaryInputStream* pbis)
{
    LOADFN(0x13E690);
    OPTVAL v;
    v.k = k;
    switch (k)
    {
    case 0: v.n = pbis->U8Read() != 0; v.tagk = TAGK_Bool; break;
    case 1: v.ag[0] = pbis->F32Read(); v.tagk = TAGK_F32; break;
    case 2: case 9:
        for (int i = 0; i < 3; ++i) v.ag[i] = pbis->F32Read();
        v.tagk = k == 2 ? TAGK_Vector : TAGK_Clq;
        break;
    case 5: case 6: v.n = pbis->S32Read(); v.tagk = TAGK_S32; break;
    case 7: case 14: case 15: case 16: case 17: case 19: case 20: case 21: case 23:
        v.n = pbis->S16Read();
        v.tagk = TAGK_S32;
        break;
    case 10:
        v.ag[0] = pbis->F32Read();
        v.ag[1] = pbis->F32Read();
        v.tagk = TAGK_Lm;
        break;
    default:
        if (((k & ~0x8000) >> 12) == 1)
        {
            v.n = static_cast<int32_t>(pbis->U32Read());
            v.tagk = TAGK_S32;
        }
        else v.tagk = TAGK_Void;
        break;
    }
    return v;
}

// orig 0x0013E818 LoadOptionFromBrx
void LoadOptionFromBrx(OPT& opt, LO* plo, int eopid, int grf, CBinaryInputStream* pbis)
{
    LOADFN(0x13E818);
    const EOPID e = EopidFromIndex(eopid);
    opt.eopid = eopid;
    opt.grf = grf;
    if (static const char* s_sz = std::getenv("SLY3_OPTLOADOID"); s_sz && plo && (std::atoi(s_sz) == plo->oid || std::atoi(s_sz) == -1))  // (debug: an object's loaded options; -1 all)
        std::fprintf(stderr, "optload %d: eopid %d grf 0x%X (descriptor grf 0x%X k %d c18 0x%X)\n", plo->oid, eopid, grf, e.grf, e.k, e.c18);
    // the methods called at the load: 0x100B10 (option 26) queues RemoveLo for the start (0x1A5D30); 0x100A90
    // (option 25) is AddLo (vt slot 8)
    if (plo && (grf & 0x400) && e.pfnArray == S3FN(0x100B10))
    {
        plo->fRemoveAtStart = true;
        if (static const char* s_sz = std::getenv("SLY3_RMSTARTPRINT"); s_sz && (!*s_sz || std::atoi(s_sz) == plo->oid))  // (debug)
            std::printf("load: %d (cid 0x%X) removed at the start by option eopid %d grf 0x%X\n", plo->oid, plo->Cid(), eopid, grf);
    }
    if (plo && (grf & 0x400) && e.pfnArray == S3FN(0x100A90)) AddLo(g_psw, plo);
    const std::size_t ifieldEdit = g_peditrec && plo ? g_peditrec->afield.size() : std::size_t(-1);   // (PC: the map editor)
    if (grf & 0x401)
    {
        if (ifieldEdit != std::size_t(-1)) g_peditrec->afield.push_back({plo, EDITFK_OptionArray, 0, eopid, e.k, pbis->m_ib});
        // c CRefs (each a value, or a list of U8 count values of one kind) handed to the EOPID's function
        for (int i = 0; i < e.c18; ++i)
        {
            int w = pbis->U16Read();
            if (w & 0x8000)
            {
                w &= ~0x8000;
                OPTVAL list;
                list.k = w | 0x8000;
                const int c = pbis->U8Read();
                for (int j = 0; j < c; ++j) list.alist.push_back(RefReadOption(w, pbis));
                opt.aval.push_back(std::move(list));
            }
            else opt.aval.push_back(RefReadOption(w, pbis));
        }
        if (ifieldEdit != std::size_t(-1)) g_peditrec->afield[ifieldEdit].ibEnd = pbis->m_ib;
        // a method the loader calls (grf 0x400: the EOPID's +0x08 thunk) with a native body (objmethod.h)
        if (plo && (grf & 0x400) && e.pfnArray != S3FN(0x100A90) && e.pfnArray != S3FN(0x100B10))
        {
            if (PFNOBJMETHOD pfn = PfnObjectMethod(e.pfnArray); !pfn && std::getenv("SLY2N_METHODPRINT"))
                std::printf("load method %d of %d (cid 0x%X): pfn 0x%X (no body)\n", eopid, plo->oid, plo->Cid(), e.pfnArray);
            else if (pfn)
            {
                std::vector<CRef> aref;
                for (const OPTVAL& v : opt.aval) aref.push_back(RefFromOptionValue(v));
                pfn(plo, aref);
            }
        }
        // a copy's attach (PspareAcquire 0x1CAEC8 masks the record's flags with 0x2031: no 0x400) calls the record's
        // +0x10 thunk, the one the scripts call, not the loader's +0x08. They differ for options 26 (Remove now, not at
        // the start), 233, 243..248 (a guard's kind entries resolved at once: 0x207BC8 / 0x207CF8 / 0x207E08 / 0x207F50),
        // 364 / 365 and 1040..1044; the records of flag 1 alone have no loader thunk at all. Natively the attach ran the
        // loader's: a pooled Waterpump rat's walk entry (243 from its door proxy) was left unresolved and the rat came
        // out of the door in its bind pose (R09).
        else if (plo && (grf & 1) && !(grf & 0x400))
        {
            if (e.pfnScript == S3FN(0x100B88)) RemoveLo(g_psw, plo);    // SplLoRemove: vt slot 9 now
            else if (e.pfnScript == S3FN(0x100A90)) AddLo(g_psw, plo);  // vt slot 8
            else if (PFNOBJMETHOD pfn = PfnObjectMethod(e.pfnScript))
            {
                std::vector<CRef> aref;
                for (const OPTVAL& v : opt.aval) aref.push_back(RefFromOptionValue(v));
                pfn(plo, aref);
            }
            else if (std::getenv("SLY2N_METHODPRINT"))
                std::printf("attach method %d of %d (cid 0x%X): pfn 0x%X (no body)\n", eopid, plo->oid, plo->Cid(), e.pfnScript);
        }
        return;
    }
    // the sub-object getter runs before the value is stored (0x1F7B98 makes the 0x12 child it returns)
    LO* pchildField = nullptr;
    if (plo && (grf & 0x2000) && e.pfnGet == 0x1F7B98 && FIsLoDerivedFrom(plo, S3CID(0x30)))
        pchildField = PloEnsureChild391(static_cast<ALO*>(plo));
    // orig 0x20A9C0: the guard's default attack is a real child action. The
    // range options must create/register it before storing fields on it.
    if (plo && (grf & 0x2000) && e.pfnGet == 0x20A9C0 && FIsLoDerivedFrom(plo, S3CID(0x38)))
    {
        for (const OPT& action : plo->aopt)
            if (action.eopid == S3EOPID(233) && !action.aval.empty())
            {
                pchildField = PloFindSwNearest(plo, action.aval[0].n);
                break;
            }
        if (!pchildField)
        {
            pchildField = PloNew(S3CID(0x78), g_psw, static_cast<ALO*>(plo), 0x2CC, -1);
            OPT action;
            action.eopid = S3EOPID(233);
            OPTVAL oid;
            oid.tagk = TAGK_S32;
            oid.n = 0x2CC;
            action.aval.push_back(oid);
            plo->aopt.push_back(std::move(action));
        }
    }
    if (g_peditrec && plo) g_peditrec->afield.push_back({plo, EDITFK_Option, 0, eopid, e.k, pbis->m_ib});   // (PC: the map editor, editrec.h)
    OPTVAL v = ReadOptionValue(e.k, pbis);
    if (ifieldEdit != std::size_t(-1) && ifieldEdit < g_peditrec->afield.size()) g_peditrec->afield[ifieldEdit].ibEnd = pbis->m_ib;
    if (const int e2 = Eopid2FromEopid3(eopid); pchildField && e.pfnGet == 0x20A9C0 && e2 >= 235 && e2 <= 242)
    {
        // The same properties on an explicit action (353..359 / 363).
        static constexpr int aeopid[] = {353, 354, 355, 356, 357, 358, 359, 363};
        OPT actionField;
        actionField.eopid = sly3::Eopid3FromEopid2(aeopid[e2 - 235]);
        actionField.grf = grf & ~0x2000;
        actionField.aval.push_back(v);
        pchildField->aopt.push_back(std::move(actionField));
    }
    // a space warp's entry fields (the getters 0x22C4D8 / 0x22C4F8: EOPIDs 947..961) and its current entry (964)
    if (plo && FIsLoDerivedFrom(plo, S3CID(0x73)) && !(grf & 0x100)) FLoadWrOption(plo, eopid, v.ag.data(), v.n);
    // the booty's current record (the getter 0x13C4D8: EOPIDs 1155 / 1161..1163, booty.cpp)
    if (plo && (grf & 0x2000) && e.pfnGet == 0x13C4D8) SetBootyRecordField(plo, static_cast<uint32_t>(e.c18), v);
    if ((grf & 0x90) && plo)
    {
        // a field of the object (or of the sub-object the getter returns) at offset c18
        // orig: 0x13E818 stores through the getter's returned object. A generated
        // target point is an actual child, so its authored flags belong to it.
        LO* pfield = pchildField ? pchildField : plo;
        const OPTFIELDKEY key = OptionFieldKey(plo->Cid(), eopid);   // (the twin's offset, as e.c18; brx.h)
        const uint32_t pfn = pchildField ? 0 : key.pfnGet;
        // 0x13E818 stores both floats of kind 10 (e.g. a job marker's in/out radii), just as it stores vectors.
        const uint32_t cg = e.k == 1 ? 1 : e.k == 10 ? 2 : (e.k == 2 || e.k == 9 || e.k == 11) ? 3 : 0;
        if (cg)
            for (uint32_t i = 0; i < cg; ++i)
            {
                uint32_t u;
                std::memcpy(&u, &v.ag[i], 4);
                pfield->SetField(pfn, key.ib + 4 * i, u);
            }
        else pfield->SetField(pfn, key.ib, static_cast<uint32_t>(v.n));
    }
    // the setters (grf 0x100) the activation keeps: option 13 the radius (vt slot 42), 14 the kind (0x1A6CA8)
    if (plo && (grf & 0x100) && !(grf & 0x2000))  // (the attach's 0x20 is mapped to 0x100: activate.cpp)
    {
        if (eopid == S3EOPID(13)) SetLoRadius(g_psw, plo, v.ag[0]);
        else if (eopid == S3EOPID(14)) SetLoSt(g_psw, plo, v.n);
        else if (eopid == S3EOPID(32)) plo->fMaskOwn = v.n & 1;  // 0x1A6E38
        else if (PFNOBJSETTER pfnSet = PfnObjectSetter(eopid)) pfnSet(plo, RefFromOptionValue(v));
    }
    opt.aval.push_back(std::move(v));
}

// PC addition (the map editor, editrec.h; Sly 2's, with Sly 3's table): an option's descriptor, and a new value applied
// to the live object the way the loader applies it. Only the editor calls these.
bool FEditorOptionInfo(int eopid, int& k, int& grf)
{
    if (eopid < 0 || eopid >= sly3::CEOPID) return false;
    const EOPID e = EopidFromIndex(eopid);
    k = e.k;
    grf = e.grf;
    return true;
}

int CEditorOptionRefs(int eopid)
{
    if (eopid < 0 || eopid >= sly3::CEOPID) return 0;
    const EOPID e = EopidFromIndex(eopid);
    return (e.grf & 0x400) ? e.c18 : 0;
}

bool FEditorApplyOption(LO* plo, int eopid, const void* pv, std::size_t cb, const char** pwhy)
{
    const char* why = nullptr;
    int k = 0, grf = 0;
    if (!plo || !FEditorOptionInfo(eopid, k, grf)) why = "no such option";
    else
    {
        grf &= 0x2580;
        if (grf & 0x401) why = "a method or list option (applied at the load)";
        else if (grf & 0x2000) why = "a sub-object's option (made at the load)";
        else if (FIsLoDerivedFrom(plo, S3CID(0x73))) why = "a space warp's entry (built at the load)";
        else if (k == 22 || k == 3 || k == 4 || k == 12) why = "this kind is not applied live";
        else if (!(grf & 0x190)) why = "read once at the load";
    }
    if (!why)
    {
        std::vector<std::uint8_t> ab(static_cast<const std::uint8_t*>(pv), static_cast<const std::uint8_t*>(pv) + cb);
        CBinaryInputStream bis;
        bis.OpenBuffer(std::move(ab));
        EDITRECORDER* precSave = g_peditrec;
        g_peditrec = nullptr;
        OPT opt;
        LoadOptionFromBrx(opt, plo, eopid, grf & 0x2580, &bis);
        g_peditrec = precSave;
        bool fReplaced = false;
        for (OPT& o : plo->aopt)
            if (o.eopid == eopid) { o = opt; fReplaced = true; break; }
        if (!fReplaced) plo->aopt.push_back(std::move(opt));
    }
    if (pwhy) *pwhy = why;
    return !why;
}

// orig 0x0013F810 LoadOptionsFromBrx (orig3: 0x1519C8, the same C in the Sly 3 decomp)
void LoadOptionsFromBrx(std::vector<OPT>& aopt, LO* plo, CBinaryInputStream* pbis)
{
    LOADFN(0x13F810);
    // Record the list boundary while the loader knows it. Never guess it from
    // a matching byte pattern elsewhere in an object's payload.
    if (g_peditrec && plo && !g_peditrec->aobj.empty())
    {
        auto& current = g_peditrec->aobj.back();
        if (current.plo == plo && !current.ibOptions) current.ibOptions = pbis->m_ib;
    }
    for (int n; (n = pbis->S16Read()) >= 0;)
    {
        const int grf = static_cast<int>(g_disc.U32Elf(VA_AEOPID + static_cast<uint32_t>(n) * CB_EOPID + 4)) & 0x2580;
        OPT opt;
        LoadOptionFromBrx(opt, plo, n, grf, pbis);
        aopt.push_back(std::move(opt));
    }
}

bool FIsLoDerivedFrom(const LO* plo, CID cid) { return plo && FCidDerivedFrom(plo->Cid(), cid); }

void LOSINK::Append(LO* plo)
{
    if (fStack)
    {
        // orig 0x13FA30: 0x1A58D0(po, 0, 0) = SetLoParent(po, null) (vt slot 10 0x1A5900): a shared object leaves its
        // parent for the world's root (and so is not part of the parent's clones); flags 48..51 = n (the object
        // and an ALO's children); slot 25 (m, 1)
        if (plo->paloParent) SetLoParentActivation(g_psw, plo, nullptr);
        for (LO* ploOwner = PloLoading(); ploOwner; ploOwner = nullptr)
        {
            auto& a = ploOwner->aploOwned;
            a.erase(std::remove(a.begin(), a.end(), plo), a.end());
        }
        auto set = [&](auto&& self, LO* p) -> void {
            p->grf = (p->grf & ~(0xFull << 48)) | (uint64_t(n & 0xF) << 48);
            if (FIsLoDerivedFrom(p, S3CID(0x30)))
                for (LO* pc : static_cast<ALO*>(p)->aploChild) self(self, pc);
        };
        set(set, plo);
        // TODO(M3): vt slot 25 (SetLoKey) with m; 0x1A58D0
        return;
    }
    if (papo) papo->push_back(plo);
}

LO* PloLoading() { return s_aploLoading.empty() ? nullptr : s_aploLoading.back(); }

int IspliceBlockCur(SW* psw);  // splicemap.cpp (debug)
// orig 0x0013E3C8 PloNew
LO* PloNew(CID cid, SW* psw, ALO* paloParent, OID oid, int iframe)
{
    CLS* pcls = PclsFromCid(cid);
    if (!pcls || !pcls->pfnNew)
        throw std::runtime_error("PloNew: class " + StrClassName(cid) + " cannot be created");
    LO* plo = pcls->pfnNew();
    plo->pcls = pcls;
    plo->paloParent = paloParent;
    plo->oid = oid;
    plo->iframe = iframe;
    if (iframe >= 0) plo->pframe = PframeFromIsplice(iframe, psw);  // orig 0x1FFA40 + 0x256EE0
    // (debug: SLY2N_IFRAMELIST=1: every object bound to a splice module, with its parent)
    if (static const bool s_f = std::getenv("SLY2N_IFRAMELIST") != nullptr; s_f && iframe >= 0)
        std::printf("iframe: oid %d cid 0x%X block %d module %d parent %d\n", int(oid), int(cid), IspliceBlockCur(psw),
                    iframe, paloParent ? int(paloParent->oid) : -1);
    if (static const char* s_sz = std::getenv("SLY2N_FRAMEOF"); s_sz && (s_sz[0] == 'm' ? std::atoi(s_sz + 1) == iframe : std::atoi(s_sz) == oid))  // (debug: an object's module; "mN": the objects of module N)
        std::printf("frameof %d (cid 0x%X): module %d frame %p\n", oid, cid, iframe, (void*)plo->pframe.get());
    plo->igrp = psw->iwe;
    plo->ichannel = psw->iweChannel;
    if (const char* sz = std::getenv("SLY3_NEWDBG"); sz && std::atoi(sz) == oid)
    {
        void* apv[24];
        std::fprintf(stderr, "new %d iwe %d cid 0x%X parent %d:\n", oid, psw->iwe, cid, paloParent ? paloParent->oid : -1);
        backtrace_symbols_fd(apv, backtrace(apv, 24), 2);
    }
    plo->ploNsRow = paloParent ? paloParent->ploNsRow : nullptr;  // InitLo 0x1A5270: +0x3C from the parent
    psw->aploAll.emplace_back(plo);
    psw->mpcidaplo[cid].push_back(plo);  // orig: the oid and cid lists
    // InitLo (vt slot 7): the object joins its parent (before its removed children), its activation fields;
    // OnAdd (slot 11) when in the world, slot 23 when its root is active (TODO(M3): the classes' InitLo bodies)
    if (paloParent)
    {
        auto& a = paloParent->aploChild;
        a.insert(std::find_if(a.begin(), a.end(), [](const LO* p) { return p->fRemoved; }), plo);
    }
    InitLoActivation(psw, plo);
    // orig: 0x00211D08 / 0x00211E40: failure and modal screen InitLo.
    // These defaults precede LoadOptionsFromBrx, so authored overrides still win.
    if (pcls->PfnOrig(7) == 0x211D08 || pcls->PfnOrig(7) == 0x211E40)
        plo->SetField(0, 0xB0, 1);
    // orig: 0x00183900 (cid 0x58's InitLo, hide.cpp): its fields and contact bytes, before the load's options
    if (pcls->PfnOrig(7) == 0x183900) InitHide(plo);
    // orig: 0x00184F50 (the hooks' InitLo, cid 0x13): 0x21D278's +0xE8 0x17E / +0xEC 25 / +0xF4 -1, then +0xE8 1 (the
    // jump target's grfHook bit), +0x12C 8, +0x130 9, before the load's options
    if (pcls->PfnOrig(7) == 0x184F50)
    {
        plo->SetField(0, 0xE8, 1);
        const float g = 25.0f;
        uint32_t u;
        std::memcpy(&u, &g, 4);
        plo->SetField(0, 0xEC, u);
        plo->SetField(0, 0xF4, 0xFFFFFFFFu);
        plo->SetField(0, 0x12C, 8);
        plo->SetField(0, 0x130, 9);
    }
    // orig: 0x001320C8 (the barriers' InitLo, barrier.cpp): a physics root (flag bit 34)
    if (pcls->PfnOrig(7) == 0x1320C8)
    {
        void InitBarrier(LO * plo);
        InitBarrier(plo);
    }
    psw->aploLoad.push_back(plo);  // orig +0x39E4
    if (!s_aploLoading.empty()) s_aploLoading.back()->aploOwned.push_back(plo);
    // the thrown objects' InitLo 0x13A9E8 (projectile.cpp): updated every frame (+0x40 |= 2)
    if (FCidDerivedFrom(cid, S3CID(0x4F))) plo->grfUpd |= 0x2;
    // the touch pads' InitLo 0x148BB0 (pad.cpp): updated every frame (+0x40 |= 2)
    if (FCidDerivedFrom(cid, S3CID(0x53))) plo->grfUpd |= 0x2;
    // class 0x60's InitLo 0x1B0B78 (bird.cpp): updated every frame (+0x40 |= 2)
    if (cid == S3CID(0x60)) plo->grfUpd |= 0x2;
    // (Sly 3) the booty stands: USE's InitLo 0x1A1D70 (0x1C9118(p, 2): updated every frame), for their update 0x14E7E0
    // (booty.cpp UpdateBootyStand3: a player walking up to one uses it)
    if (cid == S3CID(0x25)) plo->grfUpd |= 0x2;
    // orig0x1D4E68: ammunition pickups update until the position record rests.
    if (cid == S3CID(0x6C)) plo->grfUpd |= 0x2;
    // InitLo bodies (vt slot 7) that make objects
    if (FCidDerivedFrom(cid, S3CID(0x38)))
    {
        // orig 0x205EB8 (the guards' InitLo): the world's one 0x7D (oid 1622, 0x205E70: SW +0x3DD48C) and the
        // guard's own 0x10 object (oid 648, no parent: +0xF64)
        if (!psw->plo7D) psw->plo7D = PloNew(S3CID(0x7D), psw, nullptr, 0x656, -1);
        LO* pdet = PloNew(S3CID(0x10), psw, nullptr, 0x288, -1);
        SetLoSt(psw, pdet, 2);  // (0x205EB8: kind 2, never active)
        void OnGuardInitLo(LO* pguard, LO* ploDetector);  // guardstart.cpp (+0xF64)
        OnGuardInitLo(plo, pdet);
    }
    return plo;
}

// orig 0x0013E510 PloCloneLo
LO* PloCloneLo(LO* plo, SW* psw, ALO* paloParent)
{
    return PloCloneLo(plo, psw, paloParent, false);
}

// Debug encounters use native object records but never attach mission script frames.
LO* PloCloneLo(LO* plo, SW* psw, ALO* paloParent, bool fNativeOnly)
{
    return PloCloneLo(plo,psw,paloParent,fNativeOnly,false);
}
LO* PloCloneLo(LO* plo, SW* psw, ALO* paloParent, bool fNativeOnly, bool fPlayableCarm, bool fPreserveParts, bool fSkipStatusFx)
{
    if (!plo) return nullptr;
    LO* ploNew = PloNew(plo->Cid(), psw, paloParent, plo->oid, -1);
    // vt slot 40 (CloneLo): TODO(M3) the class's clone bodies; the loader's data is copied here
    ploNew->ploCloneOf = plo;
    ploNew->iframe = fNativeOnly ? -1 : plo->iframe;
    ploNew->aopt = plo->aopt;
    ploNew->afield = plo->afield;
    if (!fNativeOnly) CloneEmbeddedTriggerActions(plo, ploNew);
    CloneAmbientSoundRecords(plo, ploNew);
    {
        // (the native tables the load's methods and setters fill: copied as CloneLo 0x1A6730 copies the object)
        void ClonePocketData(LO* source, LO* target);         // pocket.cpp
        void CloneProjectileData(const LO* source, LO* target);  // projectile.cpp
        void CloneBootyData(const LO* source, LO* target);    // booty.cpp
        ClonePocketData(plo, ploNew);
        CloneProjectileData(plo, ploNew);
        CloneBootyData(plo, ploNew);
    }
    // (s3-plane) a command list's commands, appended by the load's methods (scptai.cpp): a copy's list was empty, so a
    // copy's guard got no orders: Ep5's boarding captain (proxy 56246's 46470, told the list 45104 of the in-world copy
    // of 44989) stayed where its proxy put him, 100000 above the sea, and fell
    if (const CMDLIST* pl = dynamic_cast<const CMDLIST*>(plo))
        if (CMDLIST* plNew = dynamic_cast<CMDLIST*>(ploNew); plNew && plNew->acmd.empty())
            for (const auto& pc : pl->acmd) plNew->acmd.push_back(std::make_unique<CMD>(*pc));
    if (FIsLoDerivedFrom(plo, S3CID(0x16)))
    {
        // orig: 0x1A6730 copies these value fields with the shape; geometry remains shared.
        auto* src = static_cast<LOXSHAPE*>(plo);
        auto* dst = static_cast<LOXSHAPE*>(ploNew);
        dst->posBound = src->posBound;
        dst->radiusBoundSquared = src->radiusBoundSquared;
    }
    // 0x1A6730: the object's own frame cloned (0x127E90) and its sidebag cloned into it (0x12AB78): a copy's scripts
    // keep their own per-instance values
    if (!fNativeOnly && plo->pframe)
    {
        ploNew->pframe = PframeNew();
        plo->pframe->CloneTo(ploNew->pframe.get());
    }
    if (!fNativeOnly && plo->psidebag)
    {
        ploNew->psidebag = PsidebagNew();
        plo->psidebag->CloneTo(ploNew->psidebag.get(), ploNew->pframe.get());
    }
    ploNew->grfLoad = plo->grfLoad;
    ploNew->st = plo->st;  // (the activation kind and radius copied with the object, not the mask: TODO the exact
    ploNew->sRadius = plo->sRadius;  // CloneLo 0x1A6730)
    ploNew->fRemoveAtStart = plo->fRemoveAtStart;  // (the deferred callbacks +0x34 go with the copy)
    ploNew->fMaskOwn = plo->fMaskOwn;
    // a streaming proxy's copy streams the same group (PROXY's CloneLo 0x1CA7B8: its binds copied)
    if (auto it = psw->mpproxy.find(plo); it != psw->mpproxy.end())
    {
        PROXYSTREAM ps = it->second;
        ps.airow.clear();
        // orig: 0x001CA7B8: a cloned proxy owns a clone of each bind's frame (0x127E90), rooted by 0x259A88.
        for (PROXYBIND& bind : ps.abind)
        {
            // The playable clone keeps local missile streaming options,
            // not a mission's frame or a pointer to its attached instance.
            if(fPlayableCarm){bind.pframe.reset();bind.ploBound=nullptr;continue;}
            if (!bind.pframe) continue;
            auto pframe = PframeNew();
            bind.pframe->CloneTo(pframe.get());
            bind.pframe = std::move(pframe);
            g_gc.AddRootFrame(bind.pframe.get());
        }
        psw->mpproxy[ploNew] = std::move(ps);
    }
    ploNew->igrp = plo->igrp;
    if (psw->iweChannel < 0) ploNew->ichannel = plo->ichannel;  // (a copy made while a group loads is in that group's channel)
    {
        const OID oidOld = ploNew->oidInstance;
        ploNew->oidInstance = fNativeOnly ? -1 : plo->oidInstance;
        NoteOidInstanceChanged(psw, ploNew, oidOld);
    }
    if (!fNativeOnly && FIsLoDerivedFrom(plo, S3CID(0x72)))
    {
        void CloneScptData(LO* ploSrc, LO* ploDst);  // scpt.cpp: orig 0x1DFBF8 (SCPT's vt slot 41)
        CloneScptData(plo, ploNew);
        // orig3: 0x2250C0's record (+0x40 count, +0x44 commands) goes with the copy (the object's CloneLo copies it):
        // a proxy instance's script (e.g. the Ep3 hack's spawners 78434: their SCPT 78440, started by their attach
        // event 17) runs the template's commands; natively the copies had none and their enemies 78461 never came
        if (const auto* ps = dynamic_cast<const LOSCPT3*>(plo))
            if (auto* pd = dynamic_cast<LOSCPT3*>(ploNew)) pd->acmd = ps->acmd;
    }
    if (FIsLoDerivedFrom(plo, S3CID(0x73))) CloneWrData(plo, ploNew);  // 0x22B748 (0x89's items too)
    CloneBreakableData(plo, ploNew);   // (the breakable's fields, copied with the object)
    if (FIsLoDerivedFrom(plo, S3CID(0x30))) CloneAloData(static_cast<ALO*>(plo), static_cast<ALO*>(ploNew));
    else if (FIsLoDerivedFrom(plo, S3CID(3)))
    {
        // a LOX: its matrix, its reference (into the parent's records: the copy's parent's)
        const LOX* p = static_cast<LOX*>(plo);
        LOX* q = static_cast<LOX*>(ploNew);
        q->mat = p->mat;
        q->ixfRef = p->ixfRef;
        q->pxf = p->pxf;
        if (p->pxf && p->paloParent && paloParent)
            for (size_t i = 0; i < p->paloParent->axf.size() && i < paloParent->axf.size(); ++i)
                if (p->paloParent->axf[i].get() == p->pxf) q->pxf = paloParent->axf[i].get();
        // a path (cid 0x0A family: the pipes / ledges / rails of the proxies' instances) and a point set (cid 8 / 9):
        // the loaded points (the original's CloneLo copies the object, its curve's arrays shared)
        if (const LOXPATH* pp = dynamic_cast<const LOXPATH*>(plo))
            if (LOXPATH* qp = dynamic_cast<LOXPATH*>(ploNew))
            {
                qp->fE0 = pp->fE0;
                qp->nE4 = pp->nE4;
                qp->an = pp->an;
                qp->avecF4 = pp->avecF4;
                qp->avec140 = pp->avec140;
                qp->avec144 = pp->avec144;
            }
        if (const LOXPTS* pp = dynamic_cast<const LOXPTS*>(plo))
            if (LOXPTS* qp = dynamic_cast<LOXPTS*>(ploNew))
            {
                qp->avec = pp->avec;
                qp->ax1 = pp->ax1;
                qp->ax2 = pp->ax2;
            }
        // an emitter: its loaded colours and mesh (0x15C320 / the EMITB the clone shares)
        if (const LOXEMIT* pe = dynamic_cast<const LOXEMIT*>(plo))
            if (LOXEMIT* qe = dynamic_cast<LOXEMIT*>(ploNew))
            {
                qe->nColors = pe->nColors;
                qe->argba = pe->argba;
                if (pe->pemitmesh) qe->pemitmesh = std::make_unique<LOXEMIT::EMITMESH>(*pe->pemitmesh);
            }
    }
    // a screen object (SPRITESET): its loaded state and its sprite data (shared, read only), as CloneLo copies the
    // object (PC: v_ext's two-player HUD and score board copied onto another hub, copsmap3.h)
    if (const SPRITESET* ps = dynamic_cast<const SPRITESET*>(plo))
        if (SPRITESET* pd = dynamic_cast<SPRITESET*>(ploNew))
        {
            pd->f = ps->f;
            pd->g90 = ps->g90;
            pd->u94 = ps->u94, pd->u98 = ps->u98, pd->uBC = ps->uBC;
            std::memcpy(pd->abKey, ps->abKey, sizeof pd->abKey);
            pd->csprite = ps->csprite;
            pd->cgroup = ps->cgroup;
            pd->aanim = ps->aanim;
            pd->pso = ps->pso;
        }
    CloneVehicle(plo, ploNew);  // orig0x1D1410, independent attachment BASICs
    // the hierarchy: what the object loaded is cloned with it (an ALO's children under the copy)
    s_aploLoading.push_back(ploNew);
    const std::vector<LO*> aploOwned = plo->aploOwned;
    for (size_t i = 0; i < aploOwned.size(); ++i)
    {
        LO* pc = aploOwned[i];
        if(fSkipStatusFx&&pc){
            const int iw=IwrecOfPcResource3(pc);
            const SW* origin=iw>=0?PswKeptWorld(iw):psw;
            if(FPcSourceIdleStatusFx3(origin,pc,plo)){
                std::printf("enhanced clone: excluded status object %d alias %d\n",pc->oid,pc->oidInstance);
                continue;
            }
        }
        // the classes' CloneLo bodies: a grouper (0x15C320) clones only its children derived from cid 0x1E
        // (the others were posted at load and carry bit 57, which CloneAlo 0x1F66F0 skips); a zone (0x221140)
        // only its first child (+0x10C)
        if (FIsLoDerivedFrom(plo, S3CID(0x1F)) && !FIsLoDerivedFrom(pc, S3CID(0x1E))) continue;
        if (FIsLoDerivedFrom(plo, S3CID(0x0F)) && i > 0) continue;
        if (pc->fRemoved) {
            // Imported native player bundles need the authored clips/SMs
            // and named parts even if the source loader posted them.
            const auto* a=dynamic_cast<const ALO*>(plo);
            const bool named=a&&std::any_of(a->apart.begin(),a->apart.end(),[&](const auto& pair){return pair.second==pc;});
            if(!fPreserveParts||(!named&&!FCidDerivedFrom(pc->Cid(),sly3::CID_ASEG)&&pc->Cid()!=sly3::CID_SM&&pc->Cid()!=0x9E&&pc->Cid()!=0xA3&&
                (fNativeOnly||(pc->Cid()!=sly3::CID_PE&&pc->Cid()!=sly3::CID_PROXY))))continue;
        }
        if (fNativeOnly && (FCidDerivedFrom(pc->Cid(), S3CID(0x72)) ||
            (!fPlayableCarm && pc->Cid() == sly3::CID_PROXY) || pc->Cid() == sly3::CID_MISSION ||
            pc->Cid() == sly3::CID_TASK || dynamic_cast<CMDLIST*>(pc))) continue;
        LO* pcNew = PloCloneLo(pc, psw, pc->paloParent == plo ? static_cast<ALO*>(ploNew) : paloParent, fNativeOnly, fPlayableCarm, fPreserveParts, fSkipStatusFx);
        if(fPreserveParts&&pc->fRemoved&&pcNew)pcNew->fRemoveAtStart=true;
        // orig: 0x0015C320 (the grouper's CloneLo: each entry of its list +0xE0 / +0xE4 cloned into the copy's list):
        // the copy's explosions are the ones a breakable's item 7 bursts
        if (FIsLoDerivedFrom(plo, S3CID(0x1F)))
            if (const LOXCHILD* pg = dynamic_cast<const LOXCHILD*>(plo))
                if (LOXCHILD* pgNew = dynamic_cast<LOXCHILD*>(ploNew))
                    if (std::find(pg->aploChild.begin(), pg->aploChild.end(), pc) != pg->aploChild.end()) pgNew->aploChild.push_back(pcNew);
    }
    s_aploLoading.pop_back();
    return ploNew;
}

EDITRECORDER* g_peditrec = nullptr;   // (PC: the map editor, editrec.h; null but while the editor loads a world)

// orig3 0x151D80 LoadSwObjsFromBrx (Sly 2 0x13FB40). Sly 3's header: S8 mode; mode 1: U8 n1, U8 n2, S16 filters[n1]
// (world indices), S32 conditions[n2] (0x151D10 against the static camera's); then S16 cid, S32 oid, S16 n (the
// splice module), S32 cb (the body's size). Mode 1 objects that fail are skipped, except MISSIONs / TASKs (made and
// loaded, +0x50 / +0x40 = 1); modes 2 / 3 are the shared objects (Sly 2's k -2 / -1: 0x405 anywhere / 0x805 in the
// group); 0 and the rest plain.
void LoadSwObjsFromBrx(SW* psw, ALO* paloParent, CBinaryInputStream* pbis, LOSINK* psink)
{
    LOADFN(sly3::FN_LOAD_SW_OBJS);
    LOSINK sinkStack;
    sinkStack.fStack = true;
    const std::size_t ibListEdit = pbis->m_ib;   // (PC: the map editor, editrec.h)
    int c = pbis->S16Read();
    if (c <= 0) return;
    do
    {
        int16_t as[128];
        int32_t acond[128];
        const std::size_t ibHeader = pbis->m_ib;
        const int mode = pbis->S8Read();
        int n1 = 0, n2 = 0;
        if (mode == 1)
        {
            n1 = pbis->U8Read();
            n2 = pbis->U8Read();
            if (n1 > 128 || n2 > 128) throw std::runtime_error("LoadSwObjsFromBrx: filter list too long");
            for (int i = 0; i < n1; ++i) as[i] = pbis->S16Read();
            for (int i = 0; i < n2; ++i) acond[i] = pbis->S32Read();
        }
        LOSINK* psinkCur = psink;
        const CID cid = pbis->S16Read();
        const OID oid = pbis->S32Read();
        if (const char* sz = std::getenv("SLY3_NEWDBG"); sz && std::atoi(sz) == oid)
        {
            std::fprintf(stderr, "load %d mode %d iwe %d filter", oid, mode, psw->iwe);
            for (int i = 0; i < n1; ++i) std::fprintf(stderr, " %d", as[i]);
            std::fprintf(stderr, " conds");
            for (int i = 0; i < n2; ++i) std::fprintf(stderr, " %d", acond[i]);
            std::fprintf(stderr, " (filter now %d, cond now %d)\n", g_nFilterCur3, g_condset3.cond);
        }
        const int n = pbis->S16Read();
        const int cb = pbis->S32Read();
        if (cid < 0 || cid >= CID_Max) throw std::runtime_error("LoadSwObjsFromBrx: class " + std::to_string(cid) + " outside the class table");
        if (cb < 0) throw std::runtime_error("LoadSwObjsFromBrx: negative body size");
        if (g_walk.fOn)
        {
            WALKOBJ o;
            o.ib = ibHeader;
            o.igrp = psw->iweChannel;
            o.mode = mode;
            o.cid = cid;
            o.oid = oid;
            o.n = n;
            o.cb = cb;
            o.afilter.assign(as, as + n1);
            o.acond.assign(acond, acond + n2);
            ++g_walk.mpcidc[cid];
            ++g_walk.mpmodec[mode];
            g_walk.aobj.push_back(std::move(o));
            pbis->Skip(std::size_t(cb));
            continue;
        }
        if (mode == 1)
        {
            if (!FFilterMatches3(n1, as) || !FConditionsMatch3(n2, acond))
            {
                if (cid == sly3::CID_MISSION || cid == sly3::CID_TASK)
                {
                    // missions and tasks are always created, marked at +0x50 / +0x40
                    LO* plo = PloNew(cid, psw, paloParent, oid, -1);
                    plo->fMission = true;
                    ++g_brxstats.cmission;
                    extern std::unordered_map<int, int> g_mpoidiwrecTask;   // (debug harness: autoplay.cpp)
                    if (n1 > 0) g_mpoidiwrecTask[oid] = as[0];
                    if (g_peditrec) g_peditrec->aobj.push_back({plo, cid, oid, g_peditrec->depth, ibHeader, pbis->m_ib, std::size_t(cb), 0, ibListEdit});
                    if (g_peditrec) ++g_peditrec->depth;
                    if (plo->pcls->pfnLoad) LoadLoBody(plo, pbis);
                    else
                    {
                        pbis->Skip(cb);   // (TODO(sly3): the MISSION 0x185EB8 / TASK 0x187F08 loaders)
                        ++g_brxstats.mpcidcNoLoader[cid];
                    }
                    if (g_peditrec) --g_peditrec->depth;
                    if (psink) psink->Append(plo);
                }
                else
                {
                    if (g_peditrec) g_peditrec->aobj.push_back({nullptr, cid, oid, g_peditrec->depth, ibHeader, pbis->m_ib, std::size_t(cb), 0, ibListEdit});
                    pbis->Skip(cb);
                    ++g_brxstats.cskipFilter;
                }
                continue;
            }
        }
        else if (mode == 2 || mode == 3)
        {
            // an object of a shared group: loaded once (mode 2: anywhere, 0x405; mode 3: per group instance, 0x805)
            if (mode == 2)
            {
                ++g_brxstats.cshared2;
                if (PloFindSwObjectByOid(psw, oid))
                {
                    pbis->Skip(cb);
                    ++g_brxstats.cskipShared;
                    continue;
                }
                sinkStack.n = 1;
            }
            else
            {
                ++g_brxstats.cshared1;
                bool fFound = false;
                for (LO* p : psw->mpcidaplo[cid])
                    if (p->oid == oid && p->igrp == psw->iwe) { fFound = true; break; }
                if (fFound)
                {
                    pbis->Skip(cb);
                    ++g_brxstats.cskipShared;
                    continue;
                }
                sinkStack.n = 0;
            }
            psinkCur = &sinkStack;
            sinkStack.m = (psw->iwe << 16) | 0xFFFF;
        }
        ++g_brxstats.cobj;
        // (Sly 3 development: every object is read tolerantly. A class with a checked Sly 3 loader (loaders.cpp
        // RegisterLoaders) runs it; an ALO-derived class without one gets its ALO part (orig3 0x23C0B8) read; any other
        // is made with no data. Whatever is left of the body, or a body whose read fails, is skipped by its size and
        // counted per class (g_brxstats.mpcidcSkipped / mpcidcError; SLY3_LOADERR=1 prints each).)
        const std::size_t ibStart = pbis->m_ib;
        const std::size_t sLoading = s_aploLoading.size();
        const int depthEdit = g_peditrec ? g_peditrec->depth : 0;   // (PC: the map editor; a failed read's depth restored)
        try
        {
            if (FCidDerivedFrom(cid, sly3::CID_PROXY))
            {
                ++g_brxstats.cproxy;
                extern void LoadProxyFromBrx(SW*, ALO*, CID, OID, int, CBinaryInputStream*, LOSINK*);
                std::size_t iobjEdit = 0;
                if (g_peditrec)
                {
                    iobjEdit = g_peditrec->aobj.size();
                    g_peditrec->aobj.push_back({nullptr, cid, oid, g_peditrec->depth, ibHeader, ibStart, std::size_t(cb), 0, ibListEdit});
                    g_peditrec->ibProxyMatrix = 0;
                    ++g_peditrec->depth;
                }
                const std::size_t cploBefore = g_peditrec ? psw->aploAll.size() : 0;
                LoadProxyFromBrx(psw, paloParent, cid, oid, n, pbis, psinkCur);
                if (g_peditrec)
                {
                    --g_peditrec->depth;
                    g_peditrec->aobj[iobjEdit].ibMatrix = g_peditrec->ibProxyMatrix;
                    // (the proxy's own object, when it made one: the first made with its oid)
                    for (std::size_t i = cploBefore; i < psw->aploAll.size(); ++i)
                        if (psw->aploAll[i]->oid == oid && psw->aploAll[i]->Cid() == cid) { g_peditrec->aobj[iobjEdit].plo = psw->aploAll[i].get(); break; }
                }
            }
            else
            {
                LO* plo = PloNew(cid, psw, paloParent, oid, n);
                if (g_peditrec) g_peditrec->aobj.push_back({plo, cid, oid, g_peditrec->depth, ibHeader, ibStart, std::size_t(cb), 0, ibListEdit});
                if (g_peditrec) ++g_peditrec->depth;
                if (plo->pcls->pfnLoad) LoadLoBody(plo, pbis);
                else if (FCidDerivedFrom(cid, sly3::CID_ALO))
                {
                    s_aploLoading.push_back(plo);
                    LoadAloFromBrx(plo, pbis);
                    s_aploLoading.pop_back();
                    ++g_brxstats.mpcidcAloOnly[cid];
                }
                else ++g_brxstats.mpcidcNoLoader[cid];
                if (g_peditrec) --g_peditrec->depth;
                if (psinkCur) psinkCur->Append(plo);
            }
        }
        catch (const std::exception& e)
        {
            if (g_peditrec) g_peditrec->depth = depthEdit;
            s_aploLoading.resize(std::min(s_aploLoading.size(), sLoading));
            ++g_brxstats.mpcidcError[cid];
            if (std::getenv("SLY3_LOADERR"))
                std::fprintf(stderr, "load error: %s oid %d at %zu: %s\n", StrClassName(cid).c_str(), int(oid), ibStart, e.what());
        }
        const std::size_t ibEnd = ibStart + static_cast<std::size_t>(cb);
        if (pbis->m_ib != ibEnd)
        {
            if (pbis->m_ib > ibEnd) ++g_brxstats.ccbMismatch;   // (a read past the body: a wrong loader)
            if (pbis->m_ib > ibEnd || g_brxstats.mpcidcNoLoader.count(cid) == 0) ++g_brxstats.mpcidcSkipped[cid];
            if (std::getenv("SLY3_LOADERR") && pbis->m_ib > ibEnd)
                std::fprintf(stderr, "load: %s oid %d read %zu bytes, its record says %d\n", StrClassName(cid).c_str(), int(oid),
                             pbis->m_ib - ibStart, cb);
            pbis->m_ib = ibEnd;
        }
    } while (--c != 0);
}
int OidOfLo(const LO* plo) { return plo ? plo->oid : -1; }
int CidOfLo(const LO* plo) { return plo ? static_cast<int>(plo->Cid()) : -1; }

OPTFIELDKEY LoadFieldKey(int cid, int eopid3) { return LoadFieldKeyImpl(cid, eopid3); }

static std::string StrFieldIb(const OPTFIELDKEY& k)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%X", k.ib);
    return k.fValid ? b : "-";
}

// (debug, brx.h) --option-fields PATH: for every class (its option list D_00279AD0[cid], orig3: the splice's
// EopidFromOptid table) and every field option (grf 0x80 / 0x10, no 0x401): the key the loader stores the value at and
// the key the splice's seto! stores it at, beside the Sly 3 record's own offsets (+0x18 ibFile / +0x10 ibSet) and the
// Sly 2 twin's. Writes the table; prints the mismatches (both stores exist and differ; one store missing).
// (debug, brx.h) SLY3_OPTVALDUMP=FRAME:PATH: every object's stored field options at the original's offsets
void DumpOptionValues3(const char* path)
{
    std::FILE* pf = std::fopen(path, "w");
    if (!pf || !g_psw) { if (pf) std::fclose(pf); return; }
    std::fprintf(pf, "oid\tcid\teopid\tib3\tvalue\n");
    for (const std::unique_ptr<LO>& up : g_psw->aploAll)
    {
        const LO* plo = up.get();
        if (!plo || plo->afield.empty()) continue;
        const int cid = plo->Cid();
        for (int eopid : AeopidFieldsOfClass(cid))
        {
            const OPTFIELDKEY k3 = Sly3FieldKey(eopid);
            if (!k3.fValid || k3.pfnGet) continue;   // (sub-objects: not at the object's own offsets)
            const int c = CwordField(static_cast<int>(g_disc.U32Elf(VA_AEOPID + uint32_t(eopid) * CB_EOPID)));
            for (int i = 0; i < c; ++i)
            {
                uint32_t pfn, ib;
                FieldWordFromSly3(cid, 0, k3.ib + 4u * uint32_t(i), &pfn, &ib);
                const uint64_t key = (uint64_t(pfn) << 32) | ib;
                for (const auto& [k, u] : plo->afield)
                    if (k == key) { std::fprintf(pf, "%d\t0x%X\t%d\t0x%X\t0x%08X\n", plo->oid, cid, eopid, k3.ib + 4u * uint32_t(i), u); break; }
            }
        }
    }
    std::fclose(pf);
}

int OptionFieldsCommand(const char* path)
{
    std::FILE* pf = std::fopen(path, "w");
    if (!pf)
    {
        std::fprintf(stderr, "option-fields: cannot write %s\n", path);
        return 1;
    }
    std::fprintf(pf, "cid\tclass\teopid\toptid\tk\tgrf\tload_get\tload_ib\tset_get\tset_ib\ts3_file\ts3_set\ts3_get\teopid2\tgrf2\tib2_file\tib2_set\tstatus\n");
    const uint32_t vaTable = S3VA(0x279AD0);
    int crow = 0, cmismatch = 0, cnoset = 0, cnoload = 0, cmap3 = 0, ctag = 0;
    std::set<int> seteopidMismatch, seteopidNoset;
    for (int cid = 0; cid < sly3::CCLASS; ++cid)
    {
        const uint32_t c = g_disc.U32Elf(vaTable + uint32_t(cid) * 8);
        const uint32_t a = g_disc.U32Elf(vaTable + uint32_t(cid) * 8 + 4);
        if (c == 0 || c > 4096 || !a) continue;
        const char* szClass = sly3::SzClassName(cid);
        for (uint32_t i = 0; i < c; ++i)
        {
            const int optid = static_cast<int>(g_disc.U32Elf(a + i * 8));
            const int eopid = static_cast<int>((g_disc.U32Elf(a + i * 8 + 4) - VA_AEOPID) / CB_EOPID);
            if (eopid < 0 || eopid >= sly3::CEOPID) continue;
            const uint32_t va = VA_AEOPID + uint32_t(eopid) * CB_EOPID;
            const uint32_t grf = g_disc.U32Elf(va + 4);
            if (!(grf & 0x90) || (grf & 0x401)) continue;
            ++crow;
            const OPTFIELDKEY kl = LoadFieldKey(cid, eopid), ks = SetterFieldKey(cid, eopid);
            const int e2 = Eopid2FromEopid3(eopid);
            const EOPID2ROW* p2 = Peopid2(e2);
            const char* szStatus = "ok";
            if (kl.fValid && ks.fValid && !(kl == ks)) { szStatus = "MISMATCH"; ++cmismatch; seteopidMismatch.insert(eopid); }
            else if (kl.fValid && !ks.fValid && (grf & 0x10)) { szStatus = "NOSET"; ++cnoset; seteopidNoset.insert(eopid); }
            else if (!kl.fValid && ks.fValid && (grf & 0x80)) { szStatus = "NOLOAD"; ++cnoload; }
            // (the code's reads at the original's offset, LO::U32Field3, find the option where it is stored)
            const OPTFIELDKEY k3 = Sly3FieldKey(eopid), kStore = OptionFieldKey(cid, eopid);
            uint32_t pfn3, ib3;
            FieldWordFromSly3(cid, k3.pfnGet, k3.ib, &pfn3, &ib3);
            if (!std::strcmp(szStatus, "ok") && (pfn3 != kStore.pfnGet || ib3 != kStore.ib)) { szStatus = "SLY3MAP"; ++cmap3; }
            std::fprintf(pf, "%d\t%s\t%d\t%d\t%d\t0x%X\t0x%X\t%s\t0x%X\t%s\t0x%X\t0x%X\t0x%X\t%d\t0x%X\t0x%X\t0x%X\t%s\n", cid,
                         szClass ? szClass : "?", eopid, optid, static_cast<int>(g_disc.U32Elf(va)), grf, kl.pfnGet,
                         StrFieldIb(kl).c_str(),
                         ks.pfnGet,
                         StrFieldIb(ks).c_str(),
                         g_disc.U32Elf(va + 0x18), g_disc.U32Elf(va + 0x10), g_disc.U32Elf(va + 0x24), e2, p2 ? p2->grf : 0,
                         p2 ? p2->c18 : 0, p2 ? p2->pfnScript : 0, szStatus);
            if (kStore.ib & FIELD_TAG3) ++ctag;
            if (std::strcmp(szStatus, "ok"))
                std::printf("%-8s cid 0x%02X %-14s eopid %4d optid %4d grf 0x%04X: load %s(0x%X, 0x%X) set %s(0x%X, 0x%X) [Sly 3 +0x18 0x%X +0x10 0x%X; Sly 2 %d]\n",
                            szStatus, cid, szClass ? szClass : "?", eopid, optid, grf, kl.fValid ? "" : "none ", kl.pfnGet, kl.ib,
                            ks.fValid ? "" : "none ", ks.pfnGet, ks.ib, g_disc.U32Elf(va + 0x18), g_disc.U32Elf(va + 0x10), e2);
        }
    }
    std::fclose(pf);
    std::printf("option-fields: %d (class, field option) rows; %d MISMATCH (%zu EOPIDs), %d NOSET (%zu EOPIDs), %d NOLOAD, %d SLY3MAP; "
                "%d stored apart (FIELD_TAG3)\n", crow, cmismatch, seteopidMismatch.size(), cnoset, seteopidNoset.size(), cnoload, cmap3, ctag);
    return 0;
}
