#ifdef SLY_RUNTIME_BEHAVIOR
#include "modloader.h"
#endif
#include "disc.h"
#include "langids.h"
#include "worldparts.h"
#include "bis.h"
#include "cls.h"
#include "convert.h"
#include "game/items3.h"
#include "modgadget.h"
#include "game/sly3.h"

#include "../platform/brx_decompress.h"
#include "../platform/mod_package.h"
#include "../platform/platform.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <filesystem>

#include <nlohmann/json.hpp>

CDisc g_disc;
void (*g_pfnNoteKeyRecord)(const void* record64, KEYK keyk, int id, int lang) = nullptr;

namespace
{
constexpr uint32_t SECTOR = 2048;

uint32_t Le32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint16_t Le16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }

#ifdef __SWITCH__
// (the Switch) The files read in pieces (the disc image, the streams' files: music, dialog, movies, banks) kept open, a
// few at a time, rather than opened for each read: on the SD card an open costs most of a small read's time. Each file
// has its own lock, so a world's load and the sound thread's stream read apart; reads of one file take turns.
class COpenFiles
{
public:
    // cb bytes at ib (fewer at the file's end: *pcbRead); the file's size in *pcbFile. False: it cannot be opened.
    bool FRead(const std::string& path, uint64_t ib, void* pv, size_t cb, size_t* pcbRead, uint64_t* pcbFile)
    {
        const std::shared_ptr<ENT> e = Ent(path);
        *pcbRead = 0;
        if (!e) return false;
        std::lock_guard<std::mutex> lock(e->mtx);
        *pcbFile = e->cb;
        const size_t cbRead = size_t(std::min<uint64_t>(cb, ib < e->cb ? e->cb - ib : 0));
        if (!cbRead) return true;
        e->in.clear();
        e->in.seekg(static_cast<std::streamoff>(ib));
        e->in.read(static_cast<char*>(pv), static_cast<std::streamsize>(cbRead));
        *pcbRead = size_t(e->in.gcount());
        return true;
    }

private:
    struct ENT
    {
        std::mutex mtx;
        std::ifstream in;
        std::string path;
        uint64_t cb = 0, tick = 0;
    };
    std::shared_ptr<ENT> Ent(const std::string& path)
    {
        std::lock_guard<std::mutex> lock(m_mtx);
        ++m_tick;
        for (const auto& e : m_aent)
            if (e->path == path)
            {
                e->tick = m_tick;
                return e;
            }
        auto e = std::make_shared<ENT>();
        e->in.open(cane::path(path), std::ios::binary);
        if (!e->in) return nullptr;
        e->in.seekg(0, std::ios::end);
        e->cb = uint64_t(e->in.tellg());
        e->path = path;
        e->tick = m_tick;
        // (the least recently read one closed; a reader holding it finishes first: shared)
        if (m_aent.size() >= kMax)
            m_aent.erase(std::min_element(m_aent.begin(), m_aent.end(), [](const auto& a, const auto& b) { return a->tick < b->tick; }));
        m_aent.push_back(e);
        return e;
    }
    static constexpr size_t kMax = 8;
    std::mutex m_mtx;
    uint64_t m_tick = 0;
    std::vector<std::shared_ptr<ENT>> m_aent;
};
COpenFiles s_openfiles;
#endif

bool ReadAt(const std::string& path, uint64_t offset, void* data, size_t cb)
{
#ifdef __SWITCH__
    size_t cbRead = 0;
    uint64_t cbFile = 0;
    return s_openfiles.FRead(path, offset, data, cb, &cbRead, &cbFile) && cbRead == cb;
#else
    std::ifstream in(cane::path(path), std::ios::binary);
    if (!in) return false;
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(static_cast<char*>(data), static_cast<std::streamsize>(cb));
    return static_cast<size_t>(in.gcount()) == cb;
#endif
}

uint32_t Crc32(const uint8_t* p, size_t cb)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < cb; ++i)
    {
        crc ^= p[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// The retail executables whose tables the port reads.
struct KNOWNDISC
{
    const char* szName;
    const char* szBoot;      // the executable's name in the root directory
    uint32_t cb, crc;
    DISCREGION region;
    const REGIONRANGE* amap;
    size_t cmap;
    const REGIONPATCH* apatch;  // the field offsets set back to the USA ones (the Japanese build's layouts)
    size_t cpatch;
    int iregionLanguages;       // the boot's region (0x1613D0: the USA build sets none: 0)
    uint32_t vaLanguageLabels;  // the title's "Triangle: Language" labels (the European build's 0x1DE1F8)
};
const KNOWNDISC s_adisc[] = {
    {"USA (SCUS-97464)", sly3::BOOT_FILE, sly3::ELF_SIZE, sly3::ELF_CRC32, DISCREGION::Usa, nullptr, 0, nullptr, 0, 0, 0},
    {"Europe v1.00 (SCES-53409)", sly3::pal::BOOT_FILE, sly3::pal::ELF_SIZE, sly3::pal::ELF_CRC32,
     DISCREGION::Europe, nullptr, 0, nullptr, 0, 4, sly3::pal::VA_LANGUAGE_LABELS},
    // (one language: the title has no language labels)
    {"Korea (SCKA-20063)", sly3::korea::BOOT_FILE, sly3::korea::ELF_SIZE, sly3::korea::ELF_CRC32,
     DISCREGION::Korea, nullptr, 0, nullptr, 0, 6, 0},
};

// Each range is supported by a matching table in the PAL ELF. Addresses outside these tables keep their original value.
struct PALTABLE { uint32_t vaUsa, vaPal, size; };
constexpr PALTABLE s_palTables[] = {
    {sly3::VA_CLASS_OPTION_LISTS, 0x2CCE80, sly3::VA_CLASS_OPTIONS - sly3::VA_CLASS_OPTION_LISTS},  // class option records
    {sly3::VA_CLASS_OPTIONS, sly3::pal::VA_CLASS_OPTIONS, 8 * sly3::CCLASS},
    {sly3::VA_WORLD_NAMES, sly3::pal::VA_WORLD_NAMES, 4 * sly3::CWORLD},
    {sly3::VA_WORLD_EPISODES, sly3::pal::VA_WORLD_EPISODES, 4 * sly3::CWORLD},
    {sly3::VA_EPISODE_WORLDS, sly3::pal::VA_EPISODE_WORLDS, 9 * 4},
    {sly3::VA_WORLD_KEYS, sly3::pal::VA_WORLD_KEYS, sly3::CB_KEY * sly3::CWORLD},
    {0x317530, 0x317BF0, 0x10},  // ride and vehicle forward vector, the warps' default axis
    {0x317550, 0x317C10, 0x10},  // sea wave vertical axis
    {0x3179F8, sly3::pal::VA_MOVIE_KEYS, 21 * sly3::CB_KEY},
    {0x317F38, 0x3188B8, 2 * sly3::CB_KEY},  // the repeated logos
    {0x31ED98, 0x31F718, 0x31EF87 - 0x31ED98},  // world names
    {0x3210E0, 0x321A60, 0x50},  // code panel digits
    {0x321300, 0x321C80, 0xC0},  // particle emitters' default blocks and payloads
    {0x3213C0, 0x321D40, 0x101},  // episode page task paths
    {0x325E00, 0x326750, 0x2C},  // sea battle rank texts and the largest float
    {0x326ED0, 0x327830, 0x10C},  // sound moods and their steps
    {0x327740, 0x3280A0, 0x6BE},  // job and challenge paths
    {sly3::VA_EOPIDS, sly3::pal::VA_EOPIDS, sly3::CB_EOPID * sly3::CEOPID},
    {sly3::VA_CLASSES, sly3::pal::VA_CLASSES, 0x14 * sly3::CCLASS},
    {S3VA(0x2BFBD0), sly3::pal::VA_LANGUAGES, 8 * 8},
    {sly3::VA_BIFS, sly3::pal::VA_BIFS, 12 * sly3::CBIF},
    {0x342890, 0x343210, 84 * 12},  // Bentley parts and clips
    {0x342DC0, 0x343740, 12},  // the players' common part
    {0x342DD0, 0x343750, 59 * 12},  // common actor parts and clips
    {sly3::VA_ITEMS, 0x343A18, sly3::CB_ITEM * sly3::C_ITEM},  // gadget use, ownership and text
    {0x344070, 0x3449F0, 2 * 12},  // animated overlay photograph transforms
    {0x344088, 0x344A08, 4 * 12},  // Carmelita's shot and charge parts
    {0x344880, 0x345200, 0x18},  // code panel objects
    {0x3448E0, 0x345260, 4},  // episode chooser open flag
    {0x3448E8, 0x345268, 0x164},  // episode chooser backdrop parts and groups
    {0x344A50, 0x3453D0, 0x390},  // page entries followed by page lists
    {0x344DE0, 0x345760, 0x24},  // episode chooser page movie pointers
    {0x344E08, 0x345788, 0x80},  // episode chooser parts
    {0x344E88, 0x345808, 0x24},
    {0x344EB0, 0x345830, 0x24},
    {0x344ED8, 0x345858, 0x24},
    {0x344F00, 0x345880, 0x24},  // episode name text IDs
    {0x344F28, 0x3458A8, 10 * 12},  // Bentley's Fishing Pole parts and clips
    {0x345140, 0x345AC0, 117 * 12},  // Sly parts, clips and post-load bindings
    {0x345710, 0x346090, 0x90},  // camera settings
    {0x345860, 0x3461E0, 9 * 12},  // tumble lock parts and scripts
    {0x345920, 0x3462A0, 0x345FAC - 0x345920},  // pause, options and save pages
    {0x345FB0, 0x346930, 12},  // vehicle attachment part
    {0x345FD8, 0x346A60, 127 * 12},  // Murray parts and clips
    {0x346650, 0x3470D8, 49 * 12},  // Panda King parts and clips
    {0x3468A0, 0x347328, 53 * 12},  // Penelope parts and clips, including her scripted walk
    {0x346B30, 0x3475B8, 9 * 0x3C},  // pocket rewards by episode
    {0x346D50, 0x3477D8, 9 * 0x3C},  // pocket rewards for guard kinds 1 and 2
    {0x346FC0, 0x347A40, 12},  // pickup state machine part
    {0x347FF0, 0x348A70, 3 * 12},  // rowboat seat and oar points
    {0x348BE0, 0x349660, (15 + 11 + 8) * 0x20},  // Sly, Bentley and Murray gadget menus
    {0x349070, 0x349AF0, 64 * 12},  // loot values and localized text IDs
    {0x349370, 0x349DF0, 0x30},  // ThiefNet row IDs, spacing and row count
    {0x3493A8, 0x349E28, 0x40 + 9 * 4},  // the title's language menu: the languages' names and the page's animations
    {0x349460, 0x349EE0, 43 * 12},  // Guru parts and clips
    {0x3496B8, 0x34A138, 6 * 12},  // the diver level's attacker clips
    {0x349938, 0x34A3B8, 9 * 4},  // power-ups owned at world load
    {0x349960, 0x34A3E0, 0x274},  // episode job and challenge lists and weights
    {0x349CD0, 0x34A750, 13 * 12},  // diver movement and reaction clips
    {0x34E650, 0x34F0D0, 0x36ADD0 - 0x34E650},  // vtables
};

// The Korean executable is the European program linked again: every table above is there in the same order with the same
// contents, moved by one of three distances (its constant data grew twice). A table's Korean address follows from the
// European one.
struct KOREANMOVE { uint32_t vaPalEnd, d; };
constexpr KOREANMOVE s_korMoves[] = {
    {0x2EF3E4, 0x900},
    {0x32C000, 0xAD0},
    {0xFFFFFFFF, 0xA80},
};

uint32_t VaKoreaOfPal(uint32_t vaPal)
{
    for (const KOREANMOVE& move : s_korMoves)
        if (vaPal < move.vaPalEnd) return vaPal + move.d;
    return vaPal;
}

// The functions the tables point to (vtables, option descriptors, menu pages, emitter methods) and what turns the
// disc's address into the USA one: the build's functions are the USA build's in the same order, moved range by range.
// Taken from every table above in the three executables: 3,304 functions, each with one address per disc.
struct CODERANGE { uint32_t first, last; int32_t dToUsa; };
constexpr CODERANGE s_palCode[] = {
    {0x151A70, 0x16F9E0,     8},
    {0x16FC30, 0x18C800,  0x10},
    {0x197408, 0x1C9FB0, -0x2A0},
    {0x1CA6A8, 0x1CA6A8, -0x2A8},
    {0x1CAE10, 0x1CAE10, -0x350},
    {0x1D0F50, 0x1D1B90, -0x3A0},
    {0x1D1D78, 0x1D1D78, -0x3A8},
    {0x1D2538, 0x1DAC20, -0x3C0},
    {0x1DB250, 0x1F9758, -0x478},
    {0x1FB1C8, 0x221EB8, -0x460},
    {0x2220C8, 0x2255F0, -0x4C0},
    {0x2267F8, 0x2595F8, -0x668},
    {0x25E620, 0x264A38, -0x670},
    {0x26A7D8, 0x2700C8, -0x688},
    {0x274250, 0x290AA0, -0x6A0},
    {0x29BB20, 0x2C06E0, -0x680},
};
constexpr CODERANGE s_korCode[] = {
    {0x121498, 0x14F6C8, -0x3E8},
    {0x151E58, 0x16FDC8, -0x3E0},
    {0x170018, 0x180598, -0x3D8},
    {0x182640, 0x18CF20, -0x710},
    {0x197B28, 0x1CA6D0, -0x9C0},
    {0x1CADC8, 0x1CADC8, -0x9C8},
    {0x1CB530, 0x1CB530, -0xA70},
    {0x1D1670, 0x1D1888, -0xAC0},
    {0x1D1F58, 0x1D22D8, -0xAE8},
    {0x1D24C0, 0x1D24C0, -0xAF0},
    {0x1D2C80, 0x1DB368, -0xB08},
    {0x1DB970, 0x1F9E78, -0xB98},
    {0x1FB8E8, 0x213F68, -0xB80},
    {0x214558, 0x225CB8, -0xB88},
    {0x226EC0, 0x259CC0, -0xD30},
    {0x25ECE8, 0x265100, -0xD38},
    {0x26B0C0, 0x2709B0, -0xF70},
    {0x274B38, 0x291388, -0xF88},
    {0x29C420, 0x2C0FE0, -0xF80},
};

template <size_t N>
uint32_t VaUsaOfCode(const CODERANGE (&a)[N], uint32_t va)
{
    for (const CODERANGE& range : a)
        if (va >= range.first && va <= range.last) return uint32_t(int64_t(va) + range.dToUsa);
    return va;
}

// A file of the image's root directory (ISO 9660): its sector and size.
bool FFindRootFile(const std::string& path, const std::string& name, uint32_t& lba, uint32_t& cb)
{
    uint8_t pvd[SECTOR];
    if (!ReadAt(path, 16ull * SECTOR, pvd, SECTOR) || std::memcmp(pvd + 1, "CD001", 5) != 0) return false;
    const uint32_t lbaRoot = Le32(pvd + 156 + 2), cbRoot = Le32(pvd + 156 + 10);
    if (cbRoot == 0 || cbRoot > 64 * SECTOR) return false;
    std::vector<uint8_t> ab(cbRoot);
    if (!ReadAt(path, uint64_t(lbaRoot) * SECTOR, ab.data(), ab.size())) return false;
    for (size_t o = 0; o < ab.size();)
    {
        const uint8_t cbRec = ab[o];
        if (cbRec == 0) { o = (o / SECTOR + 1) * SECTOR; continue; }
        if (o + cbRec > ab.size() || cbRec < 34) break;
        std::string n(reinterpret_cast<const char*>(&ab[o + 33]), ab[o + 32]);
        if (const size_t semi = n.find(';'); semi != std::string::npos) n.resize(semi);
        if (n == name)
        {
            lba = Le32(&ab[o + 2]);
            cb = Le32(&ab[o + 10]);
            return true;
        }
        o += cbRec;
    }
    return false;
}

// SYSTEM.CNF's BOOT2 = cdrom0:\NAME;1 -> NAME
std::string SzBootFile(const std::string& path)
{
    uint32_t lba = 0, cb = 0;
    if (!FFindRootFile(path, "SYSTEM.CNF", lba, cb) || cb > 4096) return "";
    std::string s(cb, '\0');
    if (!ReadAt(path, uint64_t(lba) * SECTOR, s.data(), cb)) return "";
    const size_t i = s.find("cdrom0:\\");
    if (i == std::string::npos) return "";
    const size_t j = s.find(';', i);
    return s.substr(i + 8, j == std::string::npos ? std::string::npos : j - i - 8);
}

uint32_t VaLookup(const REGIONRANGE* a, size_t c, uint32_t va)
{
    // the last range starting at or before va
    size_t lo = 0, hi = c;
    while (lo < hi)
    {
        const size_t mid = (lo + hi) / 2;
        if (a[mid].vaUsa <= va) lo = mid + 1;
        else hi = mid;
    }
    return lo == 0 ? va : uint32_t(int64_t(va) + a[lo - 1].dva);
}

#ifdef SLY_RUNTIME_BEHAVIOR
// FRavelWorldFrom locates the final Align(16) from the end of Objects.bin.
// The replacement can have a different amount of padding, including none
// for an empty two-byte group. Adjust only this load's copy of the index.
void PrepareLevelAlignment(nlohmann::json& index, const std::string& relDir,
                           const std::map<std::string, const std::vector<uint8_t>*>& patches)
{
    std::set<std::string> seen;
    for (auto& entry : index.at("parts"))
    {
        if (!entry.contains("file")) continue;
        const auto rel = relDir + "/" + entry.at("file").get<std::string>();
        const auto it = patches.find(rel);
        if (it == patches.end()) continue;
        if (entry.contains("hex") || entry.value("format","bin") != "bin" || !seen.insert(rel).second)
            throw std::runtime_error("level file binding changed");
        const auto& bytes = *it->second;
        // A verified placement pair also supplies an equal-size group table.
        // Its only change is the capacity of the groups used by new proxies.
        // Never reinterpret the table as variable-length object records.
        if (entry.at("kind") == "groups" && entry.at("file") == "World/Groups.bin" &&
            entry.at("size") == bytes.size()) continue;
        if (entry.at("kind") != "objects") throw std::runtime_error("level object binding changed");
        std::vector<WORLDOBJREC> records;
        std::string error;
        if (!FParseObjects(bytes.data(),bytes.size(),entry.at("group").get<int>(),records,error))
            throw std::runtime_error(error);
        const size_t end = records.empty() ? 2 : records.back().ib + records.back().cb;
        const size_t padding = bytes.size() - end;
        entry["aligns"] = nlohmann::json::array({{padding,padding}});
    }
    if (seen.size() != patches.size()) throw std::runtime_error("missing level object binding");
}
#endif
}

FK FkFromRecord(const void* record64)
{
    const uint8_t* p = static_cast<const uint8_t*>(record64);
    FK fk;
    fk.isector = (Le32(p + 0x00) ^ Le32(p + 0x34)) + sly3::WAD_LBA;
    fk.cb = Le32(p + 0x04) ^ Le32(p + 0x3C);
    fk.id = Le32(p + 0x08) ^ Le32(p + 0x38);
    return fk;
}

bool CDisc::FOpen(const std::string& path, std::string& error)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path p = cane::path(path);
    if (fs::is_directory(p, ec)) return FOpenConverted(path, error);
    if (p.filename() == "extraction_manifest.json") return FOpenConverted(cane::utf8(p.parent_path()), error);
    // a disc image (the developer option)
    const std::string szBoot = SzBootFile(path);
    uint32_t lba = 0, cb = 0;
    if (szBoot.empty() || !FFindRootFile(path, szBoot, lba, cb) || cb < 0x1000 || cb > 0x800000)
    {
        error = "cannot read " + path + " (no PS2 boot executable)";
        return false;
    }
    std::vector<uint8_t> elf(cb);
    if (!ReadAt(path, uint64_t(lba) * SECTOR, elf.data(), elf.size()))
    {
        error = "cannot read " + path;
        return false;
    }
    if (!FRecognize(szBoot, std::move(elf), path, error)) return false;
    m_path = path;
    m_fConverted = false;
    ResolveModFiles();
#ifdef SLY_RUNTIME_BEHAVIOR
    if (this == &g_disc)
        slyforge::ModLoader::discover(m_fDiscoverPackages ? m_dirMods : "", SzRegion(), m_aidPackage, m_mpModPath);
#endif
    OpenWorldParts(cane::utf8(p.parent_path()));
    return true;
}

// (mod packages, platform/mod_package.h) the mod folders and their files: <mods>/Packages/<id>/files/ of the fitting
// packages in load order, the loose mods folder (its Packages/ left out), the command line's packages; a later folder's
// file wins. No package: the loose folder's files, as before.
void CDisc::ResolveModFiles()
{
    namespace fs = std::filesystem;
    m_mpModPath.clear();
    m_setMod.clear();
    m_aidPackage.clear();
    m_modLuaSources.clear();
    m_mpCustomTask.clear();
    m_adirModRoots.clear();
    if (this == &g_disc) sly3::ClearGadgetDefinitions();
    auto addTasks = [&](const cane::mods::Manifest& pkg) {
        for (const cane::mods::CustomTasks& ct : cane::mods::customTasks(pkg))
            for (int oid : ct.tasks) m_mpCustomTask[{ct.world, oid}] = pkg.id;   // (a later package's listing wins)
    };
    auto addRoot = [&](const fs::path& dirRoot) {
        std::error_code ec;
        if (dirRoot.empty() || !fs::is_directory(dirRoot, ec)) return;
        m_adirModRoots.push_back(cane::utf8(dirRoot));
        for (fs::recursive_directory_iterator it(dirRoot, fs::directory_options::skip_permission_denied, ec), end; it != end; ++it)
        {
            const auto& e = *it;
            if (it.depth()==0 && (e.path().filename()==cane::mods::kPackagesFolder || e.path().filename()==".slyforge"))
            {
                it.disable_recursion_pending();
                continue;
            }
            if (!e.is_regular_file()) continue;
            const std::string rel = cane::utf8(e.path().lexically_relative(dirRoot).generic_u8string());
            if (rel.rfind(std::string(cane::mods::kPackagesFolder) + "/", 0) == 0) continue;   // (the packages themselves)
            m_setMod.insert(rel);
            m_mpModPath[rel] = cane::utf8(e.path());
        }
    };
    auto addPackage = [&](const cane::mods::Manifest& pkg) {
        addRoot(pkg.filesDir());
        if (this == &g_disc) sly3::LoadGadgetDefinitions(pkg.filesDir(), pkg.id);
        m_aidPackage.push_back(pkg.id);
        addTasks(pkg);
        std::erase_if(m_modLuaSources, [&](const auto& source) { return source.first == pkg.id; });
        if (pkg.hasLua()) m_modLuaSources.emplace_back(pkg.id, cane::utf8(pkg.luaPath()));
    };
    const char* const szRegion = SzRegion();
    if (m_fDiscoverPackages && !m_dirMods.empty())
    {
#ifdef SLY_RUNTIME_BEHAVIOR
        const bool guestReader = this == &g_disc;
#else
        constexpr bool guestReader = false;
#endif
        const cane::mods::Resolved r = cane::mods::discover(cane::path(m_dirMods) / cane::mods::kPackagesFolder, "sly3", szRegion, 0, guestReader);
        for (const std::string& msg : r.messages) std::fprintf(stderr, "mods: package %s\n", msg.c_str());
        for (const cane::mods::Manifest& pkg : r.packages) addPackage(pkg);
    }
    if (!m_dirMods.empty()) addRoot(cane::path(m_dirMods));
#ifdef SLY_RUNTIME_BEHAVIOR
    if (this == &g_disc) slyforge::ModLoader::resetOverlay();
#endif
    for (const std::string& dirPkg : m_adirPackagesExtra)
    {
        cane::mods::Manifest pkg;
        std::string err;
        if (!cane::mods::readManifest(cane::path(dirPkg), pkg, err)) { std::fprintf(stderr, "mods: package %s\n", err.c_str()); continue; }
        if (const std::string why = cane::mods::mismatch(pkg, "sly3", szRegion, 0); !why.empty())
        {
            std::fprintf(stderr, "mods: package %s: skipped, %s\n", pkg.id.c_str(), why.c_str());
            continue;
        }
#ifdef SLY_RUNTIME_BEHAVIOR
        if (slyforge::ModLoader::staged()) {
            if (this == &g_disc) slyforge::ModLoader::stageOverlay(pkg.id, pkg.filesDir());
            continue;
        }
#endif
        addPackage(pkg);
    }
    for (const std::string& id : m_aidPackage) std::printf("mods: package %s\n", id.c_str());
    if (this == &g_disc) sly3::LoadGadgetOverrides(m_mpModPath);
}

// The converted files: the manifest's files by disc sector, with packages and loose mods over them.
bool CDisc::FOpenConverted(const std::string& dir, std::string& error)
{
    namespace fs = std::filesystem;
    const fs::path root = cane::path(dir);
    nlohmann::json m;
    try
    {
        std::ifstream in(root / "extraction_manifest.json");
        if (!in)
        {
            error = dir + " has no extraction_manifest.json: install Sly 3 again from the launcher";
            return false;
        }
        in >> m;
        if (m.value("game", "") != "sly3" || m.value("format", "") != "sly3-files")
        {
            error = dir + ": not a converted Sly 3 installation";
            return false;
        }
        if (m.value("format_version", 0) != SLY2_FILES_FORMAT && m.value("format_version", 0) != SLY2_FILES_FORMAT_WAV &&
            m.value("format_version", 0) != SLY2_FILES_FORMAT_PS2)
        {
            error = dir + ": installed with another version of the converter: install Sly 3 again from the launcher";
            return false;
        }
        m_szExe = m.at("executable").get<std::string>();
        if (std::none_of(std::begin(s_adisc), std::end(s_adisc), [&](const KNOWNDISC& disc) { return m_szExe == disc.szBoot; }))
        {
            error = dir + ": unknown Sly 3 executable in the extraction manifest";
            return false;
        }
        // Package compatibility depends on the region recognized from the original executable.
        std::ifstream inElf(root / cane::path(m_szExe), std::ios::binary);
        if (!inElf)
        {
            error = dir + ": the executable " + m_szExe + " is missing";
            return false;
        }
        std::vector<uint8_t> elf;
        elf.assign(std::istreambuf_iterator<char>(inElf), std::istreambuf_iterator<char>());
        if (!FRecognize(m_szExe, std::move(elf), dir, error)) return false;
        ResolveModFiles();
#ifdef SLY_RUNTIME_BEHAVIOR
        if (this == &g_disc)
            slyforge::ModLoader::discover(m_fDiscoverPackages ? m_dirMods : "", SzRegion(),
                                         m_aidPackage, m_mpModPath, root, &m);
#endif
        m_afile.clear();
        m_mpDialogFiles.clear();
        m_mpsectorWorldName.clear();
        // Music/ and Movies/ files also match by their number: "Music/28.wav" or "Music/28 My Song.wav" replaces
        // "Music/28 Paris.wav" (the names may change between converter versions and differ between discs); a movie's
        // sound tracks too ("Movies/French/2062.wav")
        auto keyOfNumber = [](const std::string& rel) -> std::string {
            const auto slash = rel.rfind('/');
            const std::string dir = slash == std::string::npos ? "" : rel.substr(0, slash);
            if (dir != "Music" && dir != "Movies" && !(dir.rfind("Movies/", 0) == 0 && dir.find('/', 7) == std::string::npos)) return "";
            const std::string name = rel.substr(slash + 1);
            const auto dot = name.rfind('.');
            std::size_t n = 0;
            while (n < name.size() && std::isdigit(static_cast<unsigned char>(name[n]))) ++n;
            if (n == 0 || dot == std::string::npos || (n < name.size() && name[n] != ' ' && name[n] != '.')) return "";
            std::string ext = name.substr(dot);
            for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
            return dir + "/" + std::to_string(std::stoul(name.substr(0, std::min<std::size_t>(n, 9)))) + ext;
        };
        std::map<std::string, std::string> mpnumberMod;
        for (const std::string& rel : m_setMod)
            if (const std::string k = keyOfNumber(rel); !k.empty()) mpnumberMod.emplace(k, rel);
        // the mods folder's file for an installed path: the same path, else the same number
        auto relModOf = [&](const std::string& relIn) -> std::string {
            const std::string rel = relIn.rfind("@languages/", 0) == 0 ? "Languages/" + relIn.substr(11) : relIn;
            if (m_mpModPath.count(rel)) return rel;
            if (const std::string k = keyOfNumber(rel); !k.empty())
                if (const auto it = mpnumberMod.find(k); it != mpnumberMod.end()) return it->second;
            return "";
        };
        auto withExt = [](const std::string& rel, const char* ext) {
            const auto dot = rel.rfind('.');
            return (dot == std::string::npos ? rel : rel.substr(0, dot)) + ext;
        };
        m_cmod = 0;
        m_mpsectorName.clear();
        // (an installation's languages in the shared languages folder, langstore.h: "@languages/French/...". Their mods
        // are Mods/Languages/French/..., as langstore.cpp takes them.)
        auto pathInstalled = [&](const std::string& rel) -> fs::path {
            if (rel.rfind("@languages/", 0) == 0) return cane::path(m_dirLanguages) / cane::path(rel.substr(11));
            return root / cane::path(rel);
        };
        TranslateOldManifest(m, cane::path(m_dirLanguages));   // (lines in a languages folder that was renumbered)
        for (const auto& f : m.at("files"))
        {
            const std::string rel = f.at("path").get<std::string>();
            if (rel.find("..") != std::string::npos) continue;
            const std::string kind = f.value("kind", "");
            if (kind == "dialog" && f.contains("line") && f.contains("language")) {
                std::string lang = f.value("language", "");
                for (char& ch : lang) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                const int line = f.value("line", -1);
                const FK fk{f.at("sector").get<uint32_t>(), f.value("disc_size", uint32_t(0)),
                            f.value("id", uint32_t(0))};
                if (line >= 0 && !lang.empty()) m_mpDialogFiles[{line,lang}].push_back(fk);
            }
            if (f.contains("name")) m_mpsectorName[f.at("sector").get<uint32_t>()] = f.at("name").get<std::string>();
            FILEENT ent;
            ent.fDecompressed = f.value("decompressed", false);
            ent.rel = rel;
            std::string relMod = relModOf(rel);
            // (format 3) a world as its parts: its index; a whole world file in the mods folder (Mods/.../<World>.brx,
            // as before format 3) replaces it all, else each part the mods folder has replaces that part (FRavelWorld)
            if (kind == "world" && f.value("layout", "") == "parts")
            {
                ent.fParts = true;
                const std::string suffix = ".world.json";
                if (rel.size() > suffix.size() && rel.compare(rel.size() - suffix.size(), suffix.size(), suffix) == 0)
                    if (const std::string relBrx = relModOf(rel.substr(0, rel.size() - suffix.size()) + ".brx"); !relBrx.empty())
                    {
                        relMod = relBrx;
                        ent.fParts = false;
                    }
                if (ent.fParts)
                {
                    const std::string dirParts = rel.substr(0, rel.rfind('/') + 1) + "World/";
                    for (auto it = m_setMod.lower_bound(dirParts); it != m_setMod.end() && it->compare(0, dirParts.size(), dirParts) == 0; ++it) ++m_cmod;
                }
            }
            // the other formats the game reads at the same path: a dialog line as WAV or FLAC, and the PS2 formats of
            // earlier installations (a VPK the music or ambience's WAV, a VAG a dialog line's, a PSS a movie's M2V and
            // sound): the game reads either (spiop.cpp, fmv.cpp)
            bool fLegacy = false;
            const std::vector<const char*> aext = kind == "music" || kind == "ambience" ? std::vector<const char*>{".wav", ".vpk"}
                                                : kind == "dialog" ? std::vector<const char*>{".wav", ".flac", ".vag"}
                                                : kind == "movie" ? std::vector<const char*>{".pss"} : std::vector<const char*>{};
            for (const char* ext : aext)
                if (relMod.empty() && withExt(rel, ext) != rel)
                {
                    relMod = relModOf(withExt(rel, ext));
                    fLegacy = !relMod.empty() && !std::strcmp(ext, ".pss");
                }
            if (!relMod.empty())
            {
                ent.path = m_mpModPath.at(relMod);
                ent.fMod = true;
                ++m_cmod;
            }
            else ent.path = cane::utf8(pathInstalled(rel));
            ent.pathInstalled = cane::utf8(pathInstalled(rel));
            // the file's parts: a movie's sound tracks ("audio": [{"track", "path"}]), a bank's samples ("samples":
            // [{"offset", "path"}]); each can be replaced on its own
            auto addParts = [&](const char* name, const char* key, const char* prefix) {
                if (fLegacy || !f.contains(name)) return;
                for (const auto& p : f.at(name))
                {
                    const std::string relPart = p.at("path").get<std::string>();
                    if (relPart.find("..") != std::string::npos) continue;
                    std::string relPartMod = relModOf(relPart);
                    for (const char* ext : {".wav", ".flac"})   // (a movie's sound track: either)
                        if (relPartMod.empty() && !std::strcmp(prefix, "audio")) relPartMod = relModOf(withExt(relPart, ext));
                    if (!relPartMod.empty()) ++m_cmod;
                    ent.mppart[prefix + std::to_string(p.at(key).get<uint32_t>())] =
                        relPartMod.empty() ? cane::utf8(pathInstalled(relPart)) : m_mpModPath.at(relPartMod);
                }
            };
            addParts("audio", "track", "audio");
            addParts("samples", "offset", "sample");
            if (kind == "world" && f.contains("name"))
            {
                m_mpsectorWorldName[f.at("sector").get<uint32_t>()] = f.at("name").get<std::string>();
                if (f.contains("copies"))
                    for (const auto& c : f.at("copies")) m_mpsectorWorldName[c.get<uint32_t>()] = f.at("name").get<std::string>();
            }
            if (f.contains("copies"))
                for (const auto& c : f.at("copies")) m_afile.emplace_back(c.get<uint32_t>(), ent);
            m_afile.emplace_back(f.at("sector").get<uint32_t>(), std::move(ent));
        }
        std::sort(m_afile.begin(), m_afile.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    catch (const std::exception& e)
    {
        error = dir + "/extraction_manifest.json: " + e.what();
        return false;
    }
    m_path = dir;
    m_fConverted = true;
    if (m_cmod) std::printf("mods: %d files from %s\n", m_cmod, m_dirMods.c_str());
    return true;
}

std::string CDisc::SzWorldName(uint32_t isector) const
{
    const auto it = m_mpsectorWorldName.find(isector);
    return it != m_mpsectorWorldName.end() ? it->second : std::string();
}

bool CDisc::FRecognize(const std::string& szBoot, std::vector<uint8_t>&& elf, const std::string& where, std::string& error)
{
    const uint32_t cb = uint32_t(elf.size());
    const uint32_t crc = Crc32(elf.data(), elf.size());
    const KNOWNDISC* pdisc = nullptr;
    for (const KNOWNDISC& d : s_adisc)
        if (szBoot == d.szBoot && cb == d.cb && crc == d.crc) pdisc = &d;
    if (!pdisc || std::memcmp(elf.data(), "\x7F" "ELF", 4) != 0 || Le32(elf.data() + 0x18) != 0x100008)
    {
        error = where + " is not a supported Sly 3 disc (USA SCUS-97464, Europe v1.00 SCES-53409 or Korea SCKA-20063)";
        return false;
    }
    // the two loadable segments (the program; the IOP modules)
    const uint32_t phoff = Le32(elf.data() + 0x1C);
    const uint16_t phentsize = Le16(elf.data() + 0x2A), phnum = Le16(elf.data() + 0x2C);
    int cseg = 0;
    m_vaHi = 0;
    for (uint16_t i = 0; i < phnum && cseg < 2; ++i)
    {
        const uint8_t* ph = elf.data() + phoff + size_t(i) * phentsize;
        if (Le32(ph) != 1) continue;  // PT_LOAD
        m_aseg[cseg++] = {Le32(ph + 8), Le32(ph + 4), Le32(ph + 0x10)};
        if (cseg == 1) m_vaHi = Le32(ph + 8) + Le32(ph + 0x14);
    }
    if (cseg != 2)
    {
        error = where + ": unexpected executable layout";
        return false;
    }
    m_abElf = std::move(elf);
    m_szExe = szBoot;
    m_region = pdisc->region;
    m_szDisc = pdisc->szName;
    m_amap = pdisc->amap;
    m_iregionLanguages = pdisc->iregionLanguages;
    m_vaLanguageLabels = pdisc->vaLanguageLabels;
    m_cmap = pdisc->cmap;
    m_amapInverse.clear();
    for (size_t i = 0; i < m_cmap; ++i) m_amapInverse.push_back({uint32_t(int64_t(m_amap[i].vaUsa) + m_amap[i].dva), -m_amap[i].dva});
    std::sort(m_amapInverse.begin(), m_amapInverse.end(), [](const REGIONRANGE& a, const REGIONRANGE& b) { return a.vaUsa < b.vaUsa; });
    // the Japanese build's classes have other layouts: the executable's field offsets (the option descriptors, the
    // actors' part tables, ...) are set to the USA ones, which the port's objects use
    for (size_t i = 0; i < pdisc->cpatch; ++i)
    {
        const uint32_t va = VaRegion(pdisc->apatch[i].vaUsa);
        for (const SEG& seg : m_aseg)
            if (va >= seg.va && va + 4 <= seg.va + seg.cb)
                std::memcpy(m_abElf.data() + seg.offset + (va - seg.va), &pdisc->apatch[i].u, 4);
    }
    if (m_region != DISCREGION::Usa) std::printf("disc: %s\n", m_szDisc);
    return true;
}

bool CDisc::FReadRootFile(const std::string& name, std::vector<uint8_t>& ab) const
{
    if (m_fConverted) return false;
    uint32_t lba = 0, cb = 0;
    if (!FFindRootFile(m_path, name, lba, cb)) return false;
    ab.resize(cb);
    return ReadAt(m_path, uint64_t(lba) * SECTOR, ab.data(), ab.size());
}

const CDisc::FILEENT* CDisc::PentFind(uint32_t isector) const
{
    const auto it = std::lower_bound(m_afile.begin(), m_afile.end(), isector, [](const auto& e, uint32_t s) { return e.first < s; });
    return it != m_afile.end() && it->first == isector ? &it->second : nullptr;
}

const CDisc::FILEENT* CDisc::PentFindAny(uint32_t isector) const
{
    if (isector >= ISECTOR_EXTERNAL)
        return isector - ISECTOR_EXTERNAL < m_aentExternal.size() ? &m_aentExternal[isector - ISECTOR_EXTERNAL] : nullptr;
    return m_fConverted ? PentFind(isector) : nullptr;
}

uint32_t CDisc::IsectorExternal(const std::string& path)
{
    if (const auto it = m_mppathExternal.find(path); it != m_mppathExternal.end()) return it->second;
    FILEENT ent;
    ent.path = ent.pathInstalled = path;
    m_aentExternal.push_back(std::move(ent));
    const uint32_t isector = ISECTOR_EXTERNAL + uint32_t(m_aentExternal.size() - 1);
    m_mppathExternal.emplace(path, isector);
    return isector;
}

std::string CDisc::SzFileName(uint32_t isector) const
{
    const auto it = m_mpsectorName.find(isector);
    return it != m_mpsectorName.end() ? it->second : std::string();
}

uint32_t CDisc::VaRegion(uint32_t vaUsa) const
{
    if (FEuropeanBuild())
        for (const PALTABLE& table : s_palTables)
            if (vaUsa >= table.vaUsa && vaUsa - table.vaUsa < table.size)
                return (m_region == DISCREGION::Korea ? VaKoreaOfPal(table.vaPal) : table.vaPal) + (vaUsa - table.vaUsa);
    return m_amap ? VaLookup(m_amap, m_cmap, vaUsa) : vaUsa;
}

uint32_t CDisc::VaUsa(uint32_t vaRegion) const
{
    if (FEuropeanBuild())
    {
        const bool fKorea = m_region == DISCREGION::Korea;
        for (const PALTABLE& table : s_palTables)
        {
            const uint32_t vaTable = fKorea ? VaKoreaOfPal(table.vaPal) : table.vaPal;
            if (vaRegion >= vaTable && vaRegion - vaTable < table.size) return table.vaUsa + (vaRegion - vaTable);
        }
        return fKorea ? VaUsaOfCode(s_korCode, vaRegion) : VaUsaOfCode(s_palCode, vaRegion);
    }
    return m_amap ? VaLookup(m_amapInverse.data(), m_amapInverse.size(), vaRegion) : vaRegion;
}

std::vector<uint8_t> CDisc::ReadFile(const FK& fk) const
{
    if (m_fConverted || fk.isector >= ISECTOR_EXTERNAL)
    {
        const FILEENT* pent = PentFindAny(fk.isector);
        if (!pent) throw std::runtime_error("no installed file for the key at sector " + std::to_string(fk.isector) + " (id " + std::to_string(fk.id) + ")");
#ifdef __SWITCH__
        // (the whole file in one read: its size first)
        size_t cbRead = 0;
        uint64_t cbFile = 0;
        if (!s_openfiles.FRead(pent->path, 0, nullptr, 0, &cbRead, &cbFile)) throw std::runtime_error("cannot read " + pent->path);
        std::vector<uint8_t> ab(static_cast<std::size_t>(cbFile));
        if (!s_openfiles.FRead(pent->path, 0, ab.data(), ab.size(), &cbRead, &cbFile) || cbRead != ab.size())
            throw std::runtime_error("cannot read " + pent->path);
        return ab;
#else
        std::ifstream in(cane::path(pent->path), std::ios::binary);
        if (!in) throw std::runtime_error("cannot read " + pent->path);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
#endif
    }
    std::vector<uint8_t> ab(fk.cb);
    if (!ReadAt(m_path, uint64_t(fk.isector) * SECTOR, ab.data(), ab.size()))
        throw std::runtime_error("disc read failed at sector " + std::to_string(fk.isector));
    return ab;
}

bool CDisc::FReadFileBytes(uint32_t isector, uint64_t ib, void* pv, std::size_t cb) const
{
    if (!m_fConverted && isector < ISECTOR_EXTERNAL) return ReadAt(m_path, uint64_t(isector) * SECTOR + ib, pv, cb);
    const FILEENT* pent = PentFindAny(isector);
    if (!pent)
    {
        std::fprintf(stderr, "disc: no installed file at sector 0x%X\n", isector);
        return false;
    }
#ifdef __SWITCH__
    std::memset(pv, 0, cb);
    size_t cbRead = 0;
    uint64_t cbFile = 0;
    if (!s_openfiles.FRead(pent->path, ib, pv, cb, &cbRead, &cbFile)) return false;
    return cbRead == std::size_t(std::min<uint64_t>(cb, ib < cbFile ? cbFile - ib : 0));
#else
    std::ifstream in(cane::path(pent->path), std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const uint64_t cbFile = uint64_t(in.tellg());
    std::memset(pv, 0, cb);
    if (ib >= cbFile) return true;
    in.seekg(static_cast<std::streamoff>(ib));
    const std::size_t cbRead = std::size_t(std::min<uint64_t>(cb, cbFile - ib));
    in.read(static_cast<char*>(pv), static_cast<std::streamsize>(cbRead));
    return static_cast<size_t>(in.gcount()) == cbRead;
#endif
}

bool CDisc::FFindInstalledDialog(int idDisc, const std::string& language, FK& fk) const
{
    if (!m_fConverted) return false;
    std::string lang = language;
    for (char& ch : lang) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    const auto it = m_mpDialogFiles.find({idDisc,lang});
    if (it == m_mpDialogFiles.end()) return false;
    for (const FK& candidate : it->second) {
        const uint64_t cb = CbFile(candidate.isector,candidate.cb);
        if (!cb || cb > UINT32_MAX) continue;
        fk = candidate;
        fk.cb = static_cast<uint32_t>(cb);
        return true;
    }
    return false;
}
std::string CDisc::PathOf(uint32_t isector) const
{
    const FILEENT* pent = PentFindAny(isector);
    return pent ? pent->path : std::string();
}

std::string CDisc::PathPart(uint32_t isector, const std::string& key) const
{
    const FILEENT* pent = m_fConverted ? PentFind(isector) : nullptr;
    if (!pent) return "";
    const auto it = pent->mppart.find(key);
    return it != pent->mppart.end() ? it->second : std::string();
}

std::string CDisc::PathInstalled(uint32_t isector) const
{
    const FILEENT* pent = PentFindAny(isector);
    return pent ? pent->pathInstalled : std::string();
}

bool CDisc::FModded(uint32_t isector) const
{
    const FILEENT* pent = m_fConverted ? PentFind(isector) : nullptr;
    return pent && pent->fMod;
}

uint64_t CDisc::CbFile(uint32_t isector, uint64_t cbKey) const
{
    if (!m_fConverted && isector < ISECTOR_EXTERNAL) return cbKey;
    const FILEENT* pent = PentFindAny(isector);
    std::error_code ec;
    const uint64_t cb = pent ? std::filesystem::file_size(cane::path(pent->path), ec) : 0;
    return ec ? 0 : cb;
}

std::vector<uint8_t> CDisc::ReadWorld(const FK& fk) const { return ReadWorldParts(fk, false); }
std::vector<uint8_t> CDisc::ReadWorldReduced(const FK& fk) const
{
    // (Sly 3: the whole world until the reduced form is made for Sly 3's layout: its group records carry each group's
    // size, which an emptied group changes, and its empty shader / collision blocks are not Sly 2's 8 / 4 zero bytes;
    // QOL3_2026-11-10.md "Round 4". SLY3_KEPTREDUCED=1 tries it: --world-reduced W shows the load failing.)
    static const bool s_fReduced = std::getenv("SLY3_KEPTREDUCED") != nullptr;
    return ReadWorldParts(fk, s_fReduced);
}

void CDisc::OpenWorldParts(const std::string& dir)
{
    namespace fs = std::filesystem;
    m_mpsectorWorldParts.clear();
    m_dirWorldParts.clear();
    const fs::path root = cane::path(dir);
    std::error_code ec;
    if (m_fNoWorldParts || std::getenv("SLY3_NOWORLDPARTS") || !fs::is_regular_file(root / "Worlds" / "worlds.json", ec)) return;
    nlohmann::json m;
    try
    {
        std::ifstream in(root / "Worlds" / "worlds.json");
        in >> m;
        if (m.value("format", "") != "sly3-worlds") return;
        // the mod files (relative, "/" separated; the packages' and the loose folder's, ResolveModFiles): a part at the
        // same path replaces it; Worlds/<name>.brx (a whole world, decompressed) replaces the world
        int cmod = 0;
        for (const auto& w : m.at("worlds"))
        {
            FILEENT ent;
            ent.rel = w.at("path").get<std::string>();
            if (ent.rel.find("..") != std::string::npos) continue;
            ent.fParts = true;
            ent.path = cane::utf8(root / cane::path(ent.rel));
            const std::string relBrx = "Worlds/" + w.value("name", std::string()) + ".brx";
            if (const auto it = m_mpModPath.find(relBrx); it != m_mpModPath.end())
            {
                ent.fParts = false;
                ent.fMod = ent.fDecompressed = true;
                ent.path = it->second;
                ++cmod;
            }
            else
            {
                const std::string dirParts = ent.rel.substr(0, ent.rel.rfind('/') + 1);
                for (auto it = m_setMod.lower_bound(dirParts); it != m_setMod.end() && it->compare(0, dirParts.size(), dirParts) == 0; ++it) ++cmod;
            }
            // (the world's name, SzWorldName: a disc image's installation has no extraction manifest to name it; the
            // packages' custom tasks and the text mods' "worlds" name worlds so)
            if (const std::string name = w.value("name", std::string()); !name.empty()) m_mpsectorWorldName.try_emplace(w.at("sector").get<uint32_t>(), name);
            m_mpsectorWorldParts[w.at("sector").get<uint32_t>()] = std::move(ent);
        }
        m_dirWorldParts = dir;
        std::printf("world parts: %zu worlds from %s%s\n", m_mpsectorWorldParts.size(), cane::utf8(root / "Worlds").c_str(),
                    cmod ? (", " + std::to_string(cmod) + " mod files").c_str() : "");
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "world parts: %s: %s (the disc's worlds are read)\n", cane::utf8(root / "Worlds" / "worlds.json").c_str(), e.what());
        m_mpsectorWorldParts.clear();
    }
}

std::vector<uint8_t> CDisc::ReadWorldParts(const FK& fk, bool fReduced) const
{
    // (Sly 3, a disc-image installation's world parts) a whole world mod (decompressed), else the parts below
    const FILEENT* pentParts = nullptr;
    if (!m_fConverted)
        if (const auto it = m_mpsectorWorldParts.find(fk.isector); it != m_mpsectorWorldParts.end())
        {
            if (!it->second.fParts)
            {
                std::vector<uint8_t> ab;
                std::ifstream in(cane::path(it->second.path), std::ios::binary);
                ab.assign(std::istreambuf_iterator<char>(in), {});
                if (!ab.empty()) return ab;
            }
            else pentParts = &it->second;
        }
    // (format 3) a world's parts put back together (worldparts.h): each part the mods folder's, else the installed one
    if (const FILEENT* pent = m_fConverted ? PentFind(fk.isector) : pentParts; pent && pent->fParts)
    {
        const std::string relDir = pent->rel.substr(0, pent->rel.rfind('/') == std::string::npos ? 0 : pent->rel.rfind('/'));
        std::vector<uint8_t> ab;
        std::string error;
        const std::filesystem::path root = cane::path(m_fConverted ? m_path : m_dirWorldParts);
        auto ravel = [&](bool fMods) {
            try
            {
                const std::string indexPath = fMods ? pent->path : cane::utf8(root / cane::path(pent->rel));
                std::ifstream in(cane::path(indexPath));
                if (!in) throw std::runtime_error("cannot read " + indexPath);
                nlohmann::json index;
                in >> index;
                const std::set<int> setDrop = fReduced ? SetLevelGroups(index) : std::set<int>();
                const PFNKEEPOBJ pfnKeep = setDrop.empty() ? PFNKEEPOBJ() : PFNKEEPOBJ([](const WORLDOBJREC& r) { return FCidDerivedFrom(r.cid, S3CID(6)); });
                const auto* psetDrop = setDrop.empty() ? nullptr : &setDrop;
                if (m_pfnPartRead)  // the map editor reads its project over the installed world
                    return FRavelWorldFrom(index, m_pfnPartRead, ab, error, pfnKeep, psetDrop, relDir);
                auto partPath = [&](const std::string& rel) {
                    if (fMods)
                        if (const auto it = m_mpModPath.find(rel); it != m_mpModPath.end()) return it->second;
                    return cane::utf8(root / cane::path(rel));
                };
#ifdef SLY_RUNTIME_BEHAVIOR
                // A v3 guest never joins the general mod roots. Substitute the
                // bytes covered by the grant only in their original world.
                if (fMods && m_fConverted && this == &g_disc)
                {
                    const auto patches = slyforge::ModLoader::levelParts(pent->rel);
                    if (!patches.empty())
                    {
                        PrepareLevelAlignment(index,relDir,patches);
                        size_t applied = 0;
                        const bool ok = FRavelWorldFrom(index, [&](const std::string& rel, std::vector<uint8_t>& bytes) {
                            if (const auto it = patches.find(rel); it != patches.end())
                            {
                                bytes = *it->second;
                                ++applied;
                                return true;
                            }
                            std::ifstream file(cane::path(partPath(rel)), std::ios::binary | std::ios::ate);
                            const std::streamoff size = file.tellg();
                            if (size < 0 || !file.seekg(0)) return false;
                            bytes.resize(size_t(size));
                            return size == 0 || bool(file.read(reinterpret_cast<char*>(bytes.data()), size));
                        }, ab, error, pfnKeep, psetDrop, relDir);
                        if (ok && applied != patches.size()) throw std::runtime_error("missing level patch");
                        if (ok) std::printf("sly-runtime: applied %zu level parts to %s\n", applied, pent->rel.c_str());
                        return ok;
                    }
                }
#endif
                return FRavelWorld(index, relDir, partPath, ab, error, pfnKeep, psetDrop);
            }
            catch (const std::exception& e)
            {
                error = e.what();
                return false;
            }
        };
        if (m_pfnPartRead)
        {
            if (!ravel(false)) throw std::runtime_error(pent->rel + ": " + error);
        }
        else if (!ravel(true))
        {
            // (a mod's part that does not compile, a script's typo: said, and the world loads as installed)
            std::fprintf(stderr, "mods: %s: %s: the world loads without its mods\n", pent->rel.c_str(), error.c_str());
            if (!ravel(false)) throw std::runtime_error(pent->rel + ": " + error);
        }
        return ab;
    }
    std::vector<uint8_t> ab = ReadFile(fk);
    if (m_fConverted)
        if (const FILEENT* pent = PentFind(fk.isector); pent && pent->fDecompressed) return ab;
    return cane::decompressBrx(ab);
}

namespace
{
// SLY2_ELFLOG=file: every executable range the port reads (USA addresses), for tools/regioncheck.py
void LogElfRead(uint32_t va, uint32_t cb)
{
    static FILE* s_pf = [] { const char* sz = std::getenv("SLY2_ELFLOG"); return sz ? std::fopen(sz, "a") : nullptr; }();
    if (!s_pf) return;
    static std::set<std::pair<uint32_t, uint32_t>> s_set;
    if (s_set.insert({va, cb}).second) { std::fprintf(s_pf, "%06X %X\n", va, cb); std::fflush(s_pf); }
}
}

const uint8_t* CDisc::PbElf(uint32_t va, uint32_t cb) const
{
    LogElfRead(va, cb);
    va = VaRegion(va);
    for (const SEG& seg : m_aseg)
        if (va >= seg.va && va + cb <= seg.va + seg.cb) return m_abElf.data() + seg.offset + (va - seg.va);
    throw std::out_of_range("address outside the executable's data");
}

const uint8_t* CDisc::PbElfOwn(uint32_t va, uint32_t cb) const
{
    for (const SEG& seg : m_aseg)
        if (va >= seg.va && va + cb <= seg.va + seg.cb) return m_abElf.data() + seg.offset + (va - seg.va);
    throw std::out_of_range("address outside the executable's data");
}

uint32_t CDisc::U32Elf(uint32_t va) const
{
    const uint32_t w = Le32(PbElf(va, 4));
    // (the classes' option lists hold only descriptor addresses and option ids, and one of the European build's
    // descriptors is at 0x340000: every address there is one)
    if (FEuropeanBuild() && va >= sly3::VA_CLASS_OPTION_LISTS && va < sly3::VA_CLASS_OPTIONS) return VaUsa(w);
    // (a float or a count in this range would be a denormal or above 1M: the tables have none; a multiple of
    // 0x10000 is a packed value, e.g. the option descriptors' 0x2B0000 / 0x230000, not an address)
    if ((m_amap || FEuropeanBuild()) && w >= m_aseg[0].va && w < m_vaHi && (w & 0xFFFF) != 0)
        return VaUsa(w);
    return w;
}

std::string CDisc::StrElf(uint32_t va) const
{
    const char* p = reinterpret_cast<const char*>(PbElf(va, 1));
    return std::string(p, strnlen(p, 256));
}

uint32_t CDisc::VaMovieKeys(int& count) const
{
    count = FEuropeanBuild() ? sly3::pal::CMOVIE_KEY : sly3::CMOVIE_KEY;
    return m_region == DISCREGION::Europe ? sly3::pal::VA_MOVIE_KEYS : m_region == DISCREGION::Korea ? sly3::korea::VA_MOVIE_KEYS : sly3::VA_MOVIE_KEYS;
}

const char* CDisc::SzRegion() const
{
    switch (m_region)
    {
    case DISCREGION::Europe: return "Europe";
    case DISCREGION::Japan: return "Japan";
    case DISCREGION::Korea: return "Korea";
    default: return "USA";
    }
}

uint32_t CDisc::IdMovieLogo(int i) const
{
    if (i) return sly3::MOVIE_LOGO_B;
    return m_region == DISCREGION::Europe ? sly3::pal::MOVIE_LOGO_A : m_region == DISCREGION::Korea ? sly3::korea::MOVIE_LOGO_A : sly3::MOVIE_LOGO_A;
}

std::vector<std::pair<uint32_t, FK>> CDisc::ElfKeys() const
{
    // Both tables return addresses in this disc's own ELF. The European build's movie table has localized records too.
    std::vector<std::pair<uint32_t, FK>> keys;
    for (int i = 0; i < sly3::CWORLD; ++i)
    {
        const FK fk = FkWorld(i);
        if (fk.cb) keys.emplace_back(VaRegion(sly3::VA_WORLD_KEYS + sly3::CB_KEY * uint32_t(i)), fk);
    }
    int movieCount = 0;
    const uint32_t vaMovies = VaMovieKeys(movieCount);
    for (int i = 0; i < movieCount; ++i)
    {
        const uint32_t va = vaMovies + sly3::CB_KEY * uint32_t(i);
        FK fk = FkFromRecord(PbElfOwn(va, sly3::CB_KEY));
        fk.cb &= ~sly3::CB_MOVIE_FLAGS;
        bool fDup = false;
        for (const auto& [vaOther, fkOther] : keys) fDup |= fkOther.isector == fk.isector;
        if (fk.cb && !fDup) keys.emplace_back(va, fk);
    }
    return keys;
}

const uint8_t* CDisc::PbMovieKey(int index) const
{
    int count = 0;
    const uint32_t base = VaMovieKeys(count);
    return index < 0 || index >= count ? nullptr : PbElfOwn(base + sly3::CB_KEY * uint32_t(index), sly3::CB_KEY);
}

FK CDisc::FkWorld(int iworld) const
{
    if (iworld < 0 || iworld >= sly3::CWORLD) return FK{};
    const uint8_t* pb = PbElf(sly3::VA_WORLD_KEYS + sly3::CB_KEY * uint32_t(iworld), sly3::CB_KEY);
    bool fEmpty = true;
    for (uint32_t i = 0; i < sly3::CB_KEY; ++i) fEmpty &= pb[i] == 0;
    return fEmpty ? FK{} : FkFromRecord(pb);
}

std::string CDisc::SzWorldElf(int iworld) const
{
    if (iworld < 0 || iworld >= sly3::CWORLD) return "";
    if (FEuropeanBuild())
    {
        const uint32_t va = Le32(PbElf(sly3::VA_WORLD_NAMES + 4u * uint32_t(iworld), 4));
        const char* name = reinterpret_cast<const char*>(PbElfOwn(va, 1));
        return std::string(name, strnlen(name, 256));
    }
    return StrElf(U32Elf(sly3::VA_WORLD_NAMES + 4u * uint32_t(iworld)));
}

int CDisc::IepisodeOfWorld(int iworld) const
{
    if (iworld < 0 || iworld >= sly3::CWORLD) return -1;
    return int(U32Elf(sly3::VA_WORLD_EPISODES + 4u * uint32_t(iworld)));
}

int CDisc::IworldFromName(const std::string& name) const
{
    for (int i = 0; i < sly3::CWORLD; ++i)
        if (SzWorldElf(i) == name) return i;
    return -1;
}
