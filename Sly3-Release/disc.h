#pragma once

// The game names a file by its 64-byte key. The extraction manifest maps its absolute start sector to a local file.
// The same keys can read the original disc directly. Only the USA ISO9660 directory lists SLY3.WAD at sector 0xCA0.
// The executable is read for its data tables only.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// A file on the disc: the decoded form of the game's 64-byte keyed record (the CHK/FK records of the original:
// isector = (w[0x00] ^ w[0x34]) + 0xCA0, cb = w[0x04] ^ w[0x3C], id = w[0x08] ^ w[0x38]).
struct FK
{
    uint32_t isector = 0;
    uint32_t cb = 0;
    uint32_t id = 0;
};

// The disc's region (regions.md). The port's code is the same for every region: it reads the executable's data
// tables at the USA executable's addresses and CDisc translates them to the disc's executable.
enum class DISCREGION
{
    Usa,      // SCUS-97316 (the decomp's executable)
    Europe,   // SCES-52529 v1.00 and v2.01: 11 languages, 50 Hz
    Japan,    // SCPS-15090
    Korea,    // SCKA-20063: the European build's program (its tables and ids) with Korean text, 60 Hz
};

struct REGIONRANGE
{
    uint32_t vaUsa;   // the first USA address of the range (each range runs to the next one's start)
    int32_t dva;      // the region's address minus the USA address
};

// A word of another region's executable set back to the USA executable's value when the disc is opened (the Japanese
// build's field offsets).
struct REGIONPATCH
{
    uint32_t vaUsa;
    uint32_t u;
};

// Decodes a 64-byte record as the original does (0x20E890, 0x1B3BD0, 0x1FC510).
FK FkFromRecord(const void* record64);

class CDisc
{
public:
    // Opens the converted files (a folder with extraction_manifest.json, or that file) or a disc image; finds the
    // boot executable and recognizes the retail USA, Europe v1.00 or Korea disc. With converted files, a file of
    // the mods folder (SetModsDirectory) at the same relative path replaces the installed one.
    bool FOpen(const std::string& path, std::string& error);
    // The mods folder (before FOpen; empty: none).
    void SetModsDirectory(const std::string& dir) { m_dirMods = dir; }
    // Mod packages (platform/mod_package.h, shared with Sly 2; before FOpen): fDiscover: the fitting packages of
    // <mods folder>/Packages in their load order, under the loose mods folder's files; adirExtra: packages (their
    // folders, with mod.json) loaded last, over everything (--mod-package DIR).
    void SetModPackages(bool fDiscover, const std::vector<std::string>& adirExtra)
    {
        m_fDiscoverPackages = fDiscover;
        m_adirPackagesExtra = adirExtra;
    }
    // (the map editor) The world parts read through pfn instead (rel relative to the installation; its project over
    // the installation), no mods folder or package; null: as usual.
    void SetPartReader(std::function<bool(const std::string& rel, std::vector<uint8_t>& ab)> pfn) { m_pfnPartRead = std::move(pfn); }
    // The packages FOpen loaded (ids, in load order).
    [[nodiscard]] const std::vector<std::string>& AidPackages() const { return m_aidPackage; }
    [[nodiscard]] const std::vector<std::pair<std::string, std::string>>& ModLuaSources() const { return m_modLuaSources; }
    // (PC: the map editor's new jobs) The loaded packages' custom tasks (mod.json "custom_tasks", mod_package.h): the
    // package that lists task oid of world (SzWorldName's name); "" when none does. FCustomTasks: any package lists one.
    [[nodiscard]] bool FCustomTasks() const { return !m_mpCustomTask.empty(); }
    [[nodiscard]] std::string IdPackageOfTask(const std::string& world, int oid) const
    {
        const auto it = m_mpCustomTask.find({world, oid});
        return it != m_mpCustomTask.end() ? it->second : std::string();
    }
    // The folders mod files come from, lowest priority first (the packages' files/ in load order, the loose mods
    // folder, the command line's packages): world parts, Textures/, Text/ and Languages/ are read from each (a later
    // one's file or string winning).
    [[nodiscard]] const std::vector<std::string>& AdirModRoots() const { return m_adirModRoots; }
    // (Sly 3) a disc-image installation's world parts (<dir>/Worlds/worlds.json, ConvertWorldsCommand): the worlds read
    // from their parts, the mods folder's over them
    void OpenWorldParts(const std::string& dir);
    void DisableWorldParts() { m_fNoWorldParts = true; }
    // The shared languages folder (langstore.h; before FOpen; empty: none): manifest paths "@languages/<rest>" are
    // <dir>/<rest> (the languages an installation keeps there, shared with the other regions' installations).
    void SetLanguagesDirectory(const std::string& dir) { m_dirLanguages = dir; }
    [[nodiscard]] const std::string& DirLanguages() const { return m_dirLanguages; }
    // (languages, langstore.h) a file outside the installation served at a sector of its own (from
    // ISECTOR_EXTERNAL on), on converted files and disc images alike; the same path gets the same sector. Only while
    // nothing streams (at start, before the game runs).
    uint32_t IsectorExternal(const std::string& path);
    static constexpr uint32_t ISECTOR_EXTERNAL = 0xE0000000u;
    // The manifest's "name" of the file at isector ("2054 Prologue"; "" when none or on a disc image).
    [[nodiscard]] std::string SzFileName(uint32_t isector) const;
    // True: the converted files; false: a disc image (the developer option).
    [[nodiscard]] bool FConverted() const { return m_fConverted; }
    // The boot executable's name (SCUS_973.16, SCES_525.29, SCPS_150.90).
    [[nodiscard]] const std::string& SzExecutable() const { return m_szExe; }
    // A file of the image's ISO 9660 root (the converter: the executable, SYSTEM.CNF); false with converted files.
    bool FReadRootFile(const std::string& name, std::vector<uint8_t>& ab) const;
    [[nodiscard]] DISCREGION Region() const { return m_region; }
    // Its name in the extraction manifest, mod packages and scripts: "USA", "Europe", "Japan", "Korea".
    [[nodiscard]] const char* SzRegion() const;
    // The European build's program: the European and the Korean discs. Their tables and their text, dialog line, option
    // and object ids are the same; what the two differ in (languages, buttons, 50 / 60 Hz, logo) asks Region().
    [[nodiscard]] bool FEuropeanBuild() const { return m_region == DISCREGION::Europe || m_region == DISCREGION::Korea; }
    // The movie ids of the boot's two logos (i: 0 or 1).
    [[nodiscard]] uint32_t IdMovieLogo(int i) const;
    [[nodiscard]] const char* SzDisc() const { return m_szDisc; }
    [[nodiscard]] bool FIsOpen() const { return !m_path.empty(); }

    // A locally installed dialogue file, even if its world is not loaded.
    bool FFindInstalledDialog(int idDisc, const std::string& language, FK& fk) const;

    // A file's bytes.
    std::vector<uint8_t> ReadFile(const FK& fk) const;
    // A world-format file's bytes, decompressed (worlds, screen files: LZSS on the disc, stored decompressed).
    std::vector<uint8_t> ReadWorld(const FK& fk) const;
    // (PC: the guest characters' kept worlds, pcloader.h) the world without its level: the groups its index marks
    // "level" loaded empty (worldparts.h). A world that is not in parts (an older installation, a mod's whole file, a
    // disc image) or SLY2N_KEPTFULL=1: the whole world (ReadWorld).
    std::vector<uint8_t> ReadWorldReduced(const FK& fk) const;
    // cb bytes at offset ib of the file that starts at sector isector (streams: banks, music, dialog, movies).
    // Converted files: the bytes past the file's end read as zeros; false when no file starts there. A disc image:
    // the image's bytes (past the file, the next sectors'), false past the image's end.
    bool FReadFileBytes(uint32_t isector, uint64_t ib, void* pv, std::size_t cb) const;
    // The size of the file at isector: the installed (or modded) file's; on a disc image the key's cbKey.
    [[nodiscard]] uint64_t CbFile(uint32_t isector, uint64_t cbKey) const;
    // Converted files: the file at isector (the installed one or the mods folder's); "" on a disc image.
    [[nodiscard]] std::string PathOf(uint32_t isector) const;
    // A part of the file at isector (a movie's sound track "audio<track>", a bank's sample "sample<offset>"): its file,
    // the mods folder's when it has one; "" when the file has no such part (or on a disc image).
    [[nodiscard]] std::string PathPart(uint32_t isector, const std::string& key) const;
    // The installed file at isector, never the mods folder's ("" on a disc image).
    [[nodiscard]] std::string PathInstalled(uint32_t isector) const;
    // The file at isector comes from the mods folder.
    [[nodiscard]] bool FModded(uint32_t isector) const;
    [[nodiscard]] const std::string& Path() const { return m_path; }
    [[nodiscard]] const std::string& DirMods() const { return m_dirMods; }
    // The files the mods folder replaces.
    [[nodiscard]] int CModFiles() const { return m_cmod; }
    // The name of the world file at isector (the manifest's: "Paris", "Front End"); "" when unknown (a disc image).
    [[nodiscard]] std::string SzWorldName(uint32_t isector) const;

    // The executable's loaded image (segment 0x100000..), for reading data tables at their original addresses.
    // va is always a USA executable address: on another region's disc it is translated to that executable's.
    [[nodiscard]] const uint8_t* PbElf(uint32_t va, uint32_t cb) const;
    // A word at va. A word that is an address in the executable (a pointer in a table: a function, a string, another
    // table) is returned as the USA address, so the port compares and follows addresses the same on every disc.
    uint32_t U32Elf(uint32_t va) const;
    std::string StrElf(uint32_t va) const;

    // The worlds' and movies' file keys, each file once, with addresses in the disc's own ELF.
    std::vector<std::pair<uint32_t, FK>> ElfKeys() const;
    [[nodiscard]] const uint8_t* PbMovieKey(int index) const;
    // orig3 0x25E070: world iworld's key (0..39; empty for world 1, sampler_menu), its name (0x2EDE48: "m_ext") and
    // its episode (0x2EDF10: sly3::EPISODE); the world of a name, -1 when none.
    [[nodiscard]] FK FkWorld(int iworld) const;
    [[nodiscard]] std::string SzWorldElf(int iworld) const;
    [[nodiscard]] int IepisodeOfWorld(int iworld) const;
    [[nodiscard]] int IworldFromName(const std::string& name) const;

    // The disc executable's own data at its own address (data the USA executable has not: the European build's
    // language labels), and that table's address (0 when the disc has none).
    [[nodiscard]] const uint8_t* PbElfOwn(uint32_t vaRegion, uint32_t cb) const;
    [[nodiscard]] uint32_t VaLanguageLabels() const { return m_vaLanguageLabels; }
    // the region's index in the executable's language table 0x2BFBD0 (orig 0x2E1E58, set at boot by 0x1613D0)
    [[nodiscard]] int IregionLanguages() const { return m_iregionLanguages; }

    // USA address <-> the disc executable's address (identity on the USA disc).
    [[nodiscard]] uint32_t VaRegion(uint32_t vaUsa) const;
    [[nodiscard]] uint32_t VaUsa(uint32_t vaRegion) const;

private:
    bool FOpenConverted(const std::string& dir, std::string& error);
    bool FRecognize(const std::string& szBoot, std::vector<uint8_t>&& elf, const std::string& where, std::string& error);
    struct FILEENT
    {
        std::string path;        // the installed file, or the mods folder's
        std::string pathInstalled;
        bool fDecompressed = false;  // a world-format file stored decompressed
        bool fMod = false;           // the mods folder's
        bool fParts = false;         // (format 3) a world as its parts: path is its index (worldparts.h)
        std::string rel;             // its path in the installation ("/" separated)
        std::map<std::string, std::string> mppart;  // its parts' files (PathPart)
    };
    const FILEENT* PentFind(uint32_t isector) const;
    // PentFind on converted files, an external file on either (nullptr: a disc image's sector)
    const FILEENT* PentFindAny(uint32_t isector) const;
    mutable std::vector<FILEENT> m_aentExternal;
    std::vector<uint8_t> ReadWorldParts(const FK& fk, bool fReduced) const;

    std::string m_path;
    bool m_fConverted = false;
    std::string m_szExe;
    std::string m_dirMods;
    std::string m_dirLanguages;
    std::unordered_map<std::string, uint32_t> m_mppathExternal;   // (IsectorExternal: path -> ISECTOR_EXTERNAL + index)
    std::map<uint32_t, std::string> m_mpsectorName;      // (SzFileName)
    std::set<std::string> m_setMod;   // the mods folder's files (relative, "/" separated)
    // (mod packages, ResolveModFiles) every mod file (relative, "/" separated) -> its file: the packages' files/ in load
    // order, then the loose mods folder, then the command line's packages (a later one winning)
    void ResolveModFiles();
    std::map<std::string, std::string> m_mpModPath;
    std::function<bool(const std::string& rel, std::vector<uint8_t>& ab)> m_pfnPartRead;   // (SetPartReader)
    bool m_fDiscoverPackages = true;
    std::vector<std::string> m_adirPackagesExtra;
    std::vector<std::string> m_aidPackage;
    std::vector<std::pair<std::string, std::string>> m_modLuaSources;
    std::map<std::pair<std::string, int>, std::string> m_mpCustomTask;   // (FCustomTasks)
    std::vector<std::string> m_adirModRoots;
    std::map<uint32_t, FILEENT> m_mpsectorWorldParts;   // (Sly 3, OpenWorldParts) the worlds' indices by their sector
    std::string m_dirWorldParts;                        // their installation folder
    bool m_fNoWorldParts = false;
    int m_cmod = 0;
    std::map<uint32_t, std::string> m_mpsectorWorldName;  // (the world files' names, every copy's sector)
    std::map<std::pair<int,std::string>, std::vector<FK>> m_mpDialogFiles;
    std::vector<std::pair<uint32_t, FILEENT>> m_afile;  // sorted by sector
    std::vector<uint8_t> m_abElf;  // the ELF file
    [[nodiscard]] uint32_t VaMovieKeys(int& count) const;   // the movie key table at the disc's own address
    DISCREGION m_region = DISCREGION::Usa;
    const char* m_szDisc = "";
    uint32_t m_vaLanguageLabels = 0;
    int m_iregionLanguages = 0;
    struct SEG { uint32_t va, offset, cb; };
    SEG m_aseg[2] = {};
    uint32_t m_vaHi = 0;                         // the end of the executable's image (bss included)
    const REGIONRANGE* m_amap = nullptr;         // USA -> region, sorted by vaUsa
    size_t m_cmap = 0;
    std::vector<REGIONRANGE> m_amapInverse;      // region -> USA ({vaRegion, -dva}), sorted
};

extern CDisc g_disc;

// Well-known keys in the executable. Sly 2 had a boot world (93: the world records) and a front-end world (57);
// Sly 3 boots straight into m_ext (world 35, orig3 0x1C6EA8) and its title and menus run over it, so both name m_ext's
// key until the copied front end is re-derived.
constexpr uint32_t VA_FK_BOOT_WORLD = 0x2EDFD8 + 0x40 * 35;  // orig3: sly3::VA_WORLD_KEYS + 64 * sly3::WORLD_PROLOGUE
constexpr uint32_t VA_FK_FRONTEND = VA_FK_BOOT_WORLD;
