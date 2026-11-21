// ConvictionDeniableOpsNPCs - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe
// retail 1.04 or the Ubisoft Connect 2015 build; any other build leaves the game alone).
//
// Addresses in the comments are retail 1.04; each one in the code is scc::VA(retail, Ubisoft Connect).
//
// Gives every Deniable Ops map enemies whose voices and character models fit the map's setting and tier.
//
// Why vanilla sounds and looks the same everywhere (see notes\deniable-ops-npcs.md for the full write-up):
//   * Solo English: AEAIController::SetType (0x512770) copies the controller's m_BarkClass (+0x44A) into
//     the pawn (+0x6C5), then, on a coop level (engine+0xD4 = LevelInfo.bIsCoop) with exactly one player
//     (GameInfo+0x3C4 = pPlayerList.Num), replaces it with m_AlternateBarkClass (+0x441). Every Russian
//     controller has a US alternate (USMerc / USElite), so solo Deniable Ops is all English. The bark
//     bank loader (0x6C2EFA) matches: solo Hunter / Last Stand / Infiltration only loads USELIT + USMERC.
//   * Same models: each map's per-black-box (tier) spawners use the same lego preset sets on every map
//     (Banya thugs / Yastreb security / Black Arrow mercs / Russian soldiers / Spetsnaz); the DLC maps
//     never set m_NPCClass, so every tier is EliteController with USElite barks.
//
// What this plugin does (all of it configurable in ConvictionDeniableOpsNPCs.ini):
//   1. KeepNativeVoicesInSolo: 0x5127CF jne -> jmp, so the alternate (English) bark class is never used.
//   2. ParseExtraBarkFamilies: the barks.xml filter (0x6C3447) also keeps ArabicSoldier / USThug families
//      on coop levels, like it already does for the Russian and USElite / USMerc ones.
//   3. LoadBarkBanks: in Deniable Ops modes, the bank loader (mid-hook 0x6C3D12) loads the listed
//      Barks_* packages instead of its solo / coop pick (banks the level list already loaded are skipped).
//   4. Spawner init (0x6AFEB8, vtable +0x168, before the presets are registered with the spawn manager):
//      per map / mode / black box, replaces m_arrLegoPresets (+0x410) and optionally m_NPCClass (+0x38A).
//      Last Stand spawners get the extra presets their swap list needs.
//   5. Spawn (0x6AFAAE): sets the new NPC's bark class (controller +0x44A / +0x441, pawn +0x6C5) from the
//      tier's Voice or the map's VoiceMap.
//   6. Last Stand mesh pick (0x6C4569, vtable +0x4B0): picks the wave's mesh as vanilla does, then swaps
//      its preset set for the map's replacement (LastStand.Swap).
//   7. SoloBarkFilter: in solo Deniable Ops, Russian bark lines that talk about two intruders ("them",
//      "the other one", ...) listed in [SoloExcludeBarks] are skipped (bark manager vtable +0xD8).
//   8. Weapons (spawner init too): per tier, m_arrStartingInventory (+0x3FC) is rebuilt from the gun /
//      grenade templates the level's spawners hold; Last Stand's four category lists likewise.
// Co-op: every choice (map name, preset shuffle, picks) comes from data both peers share, so both PCs
// spawn the same enemies when both run the plugin with the same INI (see Rand / GetMap).
// Every address is checked against its expected bytes first; a mismatch disables only the feature
// that needs it.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <share.h>
#define SCC_LOG_LOCK  // Log() serialises on g_logLock
#include "scc.h"

using scc::g_log;
using scc::g_logLock;
using scc::OpenLog;
using scc::Log;
using scc::Trim;
using scc::CheckBytes;
using scc::WriteCode;

namespace {

// ---------------------------------------------------------------------------------------------
// Game addresses (Conviction_game.exe, image base 0x400000, no ASLR): scc::VA(retail 1.04, Ubisoft Connect)
// ---------------------------------------------------------------------------------------------
const DWORD VA_LinLoad = scc::VA(0x013A2348, 0x013A3404);  // linear (UMD stream) load mode
const DWORD FN_SpawnerInit = scc::VA(0x006AFEB8, 0x006B015C);   // void __thiscall(spawner): class tables + preset registration
const DWORD FN_Spawn = scc::VA(0x006AFAAE, 0x006AFD52);         // APawn* __thiscall(spawner, spawnPoint)
const DWORD FN_LSPickMesh = scc::VA(0x006C4569, 0x006C491E);    // void* __thiscall(lastStandSpawner, spawnPoint)
const DWORD FN_LSInit = scc::VA(0x006C498D, 0x006C4D42);        // Last Stand vtable +0x168 (calls FN_SpawnerInit)
const DWORD FN_CoopPickMesh = scc::VA(0x006ADFF6, 0x006AE29A);  // vtable +0x4B0 of the other coop spawners
const DWORD FN_GetEngine = scc::VA(0x00792C63, 0x00792ECC);
const DWORD FN_StrCtor = scc::VA(0x0040C571, 0x0040C7B3);       // FString(const char*), __thiscall, ret 4
const DWORD FN_FindObject = scc::VA(0x0044E286, 0x0044EAE1);    // UObject* __cdecl(UClass*, UObject* outer, const char*, int exact)
const DWORD FN_LoadObject = scc::VA(0x0044EBB0, 0x0044F40B);    // UObject* __cdecl(UClass*, UObject* outer, const char*, const char* file, DWORD flags, void*)
const DWORD FN_LegoPresetClass = scc::VA(0x0041A5C4, 0x0041B1AF);  // UClass* __cdecl()
const DWORD FN_SpawnMgrLookup = scc::VA(0x0059F37C, 0x0059F5FE);   // void* __thiscall(spawnManager, FName preset)
const DWORD FN_ArrayAdd = scc::VA(0x0087D941, 0x007F9EE3);      // int __thiscall(TArray<void*>*, void** item)
const DWORD FN_GetLevelInfo = scc::VA(0x00592735, 0x00592CA9);  // ALevelInfo* __cdecl()

const DWORD SITE_BankMode = scc::VA(0x006C3D12, 0x006C40C7);    // mov eax,[ecx+2Ch]; mov eax,[eax+7FCh]  (9 bytes)
const DWORD RET_BankMode = scc::VA(0x006C3D1B, 0x006C40D0);     // SITE_BankMode + 9: movzx edi,[eax+3FCh]
const DWORD RET_BankDone = scc::VA(0x006C3DD4, 0x006C4189);     // after the continuation's xor ebx,ebx
const DWORD SITE_AltBark = scc::VA(0x005127CF, 0x00512F62);     // jne 0x5127E7 (skip the alternate unless 1 player)
const DWORD SITE_BarkFamily = scc::VA(0x006C3447, 0x006C37FC);  // cmp ecx,11h / je / cmp ecx,12h / jne / jmp (12 bytes)

const DWORD VT_CoopSpawner = scc::VA(0x0104D834, 0x0104D89C);
const DWORD VT_FaceoffSpawner = scc::VA(0x0104DD2C, 0x0104DD94);
const DWORD VT_HunterSpawner = scc::VA(0x0104E224, 0x0104E28C);
const DWORD VT_MultiBBHunterSpawner = scc::VA(0x0104E71C, 0x0104E784);
const DWORD VT_RussianSpySpawner = scc::VA(0x0104EC14, 0x0104EC7C);
const DWORD VT_LastStandSpawner = scc::VA(0x01064574, 0x010645DC);

// Field offsets
constexpr DWORD ACTOR_BlackBox = 0x40;    // m_iOriginalBlackBoxID (vtable +0x478 returns it)
constexpr DWORD OBJ_Name = 0x20;          // FName
constexpr DWORD SP_NPCClass = 0x38A;      // byte, eSpawnerNpcClasses
constexpr DWORD SP_LastMesh = 0x3F8;      // m_iLastSelectedMesh (round robin)
constexpr DWORD SP_Presets = 0x410;       // TArray<ULegoPreset*> {data, num, max}
constexpr DWORD SP_SpawnMgr = 0x4BC;
constexpr DWORD LS_Waves = 0x4D0;         // TArray<sCoopLastStandWaveInfo> (0x50 each)
constexpr DWORD LS_WaveID = 0x524;
constexpr DWORD WAVE_Size = 0x50;
constexpr DWORD WAVE_Class = 0x20;
constexpr DWORD WAVE_Meshes = 0x40;       // TArray<sLastStandMeshInfo> (0x2C each in memory)
constexpr DWORD MESH_Size = 0x2C;
constexpr DWORD MESH_Weight = 0x28;
constexpr DWORD LI_GameInfo = 0x7FC;
constexpr DWORD LI_TimeSeconds = 0x688;
constexpr DWORD GI_Mode = 0x3FC;
constexpr DWORD PAWN_Controller = 0xA38;
constexpr DWORD PAWN_Controller2 = 0x3D0;
constexpr DWORD PAWN_Bark = 0x6C5;
constexpr DWORD CTRL_Pawn = 0x388;
constexpr DWORD CTRL_AltBark = 0x441;
constexpr DWORD CTRL_Bark = 0x44A;
constexpr DWORD ACTOR_Level = 0x134;     // ULevel*
constexpr DWORD ACTOR_Flags = 0xA8;      // bit 1: enabled in the current mode
constexpr DWORD LEVEL_Actors = 0x28;     // TArray<AActor*> {data, count, max}
constexpr DWORD SP_Inventory = 0x3FC;    // m_arrStartingInventory: item templates; one weapon + every non-weapon
constexpr DWORD LS_Inventory = 0x4E4;    // Last Stand pistol / shotgun / SMG / assault lists, 0x10 apart
constexpr DWORD LS_InvStride = 0x10;
constexpr DWORD ITEM_Flags = 0x574;      // bit 2: weapon (0x6AEF07 hands out one of these)
constexpr DWORD BM_LevelInfo = 0x2C;
constexpr DWORD BM_List = 0x94;           // TArray<byte> bark classes of the level

// hex = the bytes expected on retail 1.04; ubi = the Ubisoft Connect bytes where they differ (embedded
// addresses), else null (same bytes).
struct Sig {
    DWORD va;
    const char* hex;
    const char* what;
    const char* ubi = nullptr;
};
const char* SigHex(const Sig& s) { return s.ubi && scc::GameBuild() == scc::BUILD_UBI2015 ? s.ubi : s.hex; }

const Sig kCoreSigs[] = {
    {FN_GetLevelInfo, "E8 29 05 20 00 85 C0 74 0C 8B 10 8B C8 FF 92 04 01 00 00", "GetLevelInfo",
     "E8 1E 02 20 00 85 C0 74 0C 8B 10 8B C8 FF 92 04 01 00 00"},
    {scc::VA(0x00795B97, 0x004A4AEF), "8B 41 40 C3", "actor+0x40 black box id"},
};
const Sig kModelSigs[] = {
    {FN_SpawnerInit, "55 8B EC 51 53 56 57 8B F9 E8", "ECoopSpawner class/preset init"},
    {scc::VA(0x006B03C1, 0x006B0665), "8D 87 10 04 00 00 50 E8", "init registers spawner+0x410 presets"},
    {FN_FindObject, "55 8B EC 51 33 C0 83 7D 0C FF 57 0F 94 C0", "StaticFindObject"},
    {FN_LoadObject, "55 8B EC 51 6A 01 6A 01 8D 45 10 50 8D 45 0C 50", "StaticLoadObject"},
    {FN_LegoPresetClass, "83 3D 28 9D 42 01 00 75 15 68 24 D8 F3 00", "ULegoPreset::StaticClass",
     "83 3D E8 AD 42 01 00 75 15 68 7C D8 F3 00"},
    {FN_ArrayAdd, "56 6A 04 6A 01 8B F1 E8", "TArray<ptr>::AddItem"},
    {scc::VA(0x006AD7CF, 0x006ADA73), "0F B6 81 8A 03 00 00", "spawner+0x38A npc class"},
    {scc::VA(0x006AE028, 0x006AE2CC), "8D 8F F8 03 00 00 8B 01 40 99 8D B7 10 04 00 00", "spawner+0x3F8 / +0x410 mesh pick"},
};
const Sig kVoiceSigs[] = {
    {FN_Spawn, "55 8B EC 83 EC 54 53 56 8B D9 57 89", "ECoopSpawner::SpawnNPC"},
    {scc::VA(0x006B04DE, 0x006B0782), "8D 88 38 0A 00 00", "pawn+0xA38 controller"},
    {scc::VA(0x005127AC, 0x00512F3F), "88 88 C5 06 00 00", "pawn+0x6C5 bark class"},
    {scc::VA(0x005127D1, 0x00512F64), "8A 86 41 04 00 00", "controller+0x441 alternate bark class"},
    {scc::VA(0x004C1208, 0x004C1605), "8A 80 4A 04 00 00", "controller+0x44A bark class"},
};
const Sig kLastStandSigs[] = {
    {FN_LSPickMesh, "55 8B EC 51 56 8B F1 83 BE BC 04 00 00 00", "LastStandSpawner mesh pick"},
    {FN_SpawnMgrLookup, "56 8B F1 8D 44 24 08 50 8D 4E 3C E8", "SpawnManager lookup"},
    {scc::VA(0x006C4479, 0x006C482E), "8A 40 20 83 A6 40 04 00 00 00 88 86 8A 03 00 00", "wave+0x20 npc class"},
    {scc::VA(0x006C458B, 0x006C4940), "8B 86 24 05 00 00 3B 86 D4 04 00 00", "spawner+0x524 wave id / +0x4D0 waves"},
};
const Sig kBankSigs[] = {
    {SITE_BankMode, "8B 41 2C 8B 80 FC 07 00 00 0F B6 B8 FC 03 00 00", "bank loader mode check"},
    {scc::VA(0x006C3DD2, 0x006C4187), "33 DB FF 75 04 8D 4D 00 53 E8", "bank loader continuation"},
    {scc::VA(0x006C3C60, 0x006C4015), "8B 81 94 00 00 00 8B 4D 58 8A 04 01 3C 0E", "bank loader level list"},
    {scc::VA(0x006C3D94, 0x006C4149), "E8 ?? ?? ?? ?? 8B 58 48 8B 3B 83 EC 14 8B CC 68 E8 C1 F4 00 03 FE E8", "vanilla bank load call",
     "E8 ?? ?? ?? ?? 8B 58 48 8B 3B 83 EC 14 8B CC 68 2C C2 F4 00 03 FE E8"},
    {FN_GetEngine, "83 3D 78 21 3A 01 00 75 09", "GetEngine", "83 3D 38 32 3A 01 00 75 09"},
    {FN_StrCtor, "33 C0 56 8B F1 57 8B 7C 24 0C 89 46 04 89 46 08", "FString(const char*)"},
};
const Sig kWeaponSigs[] = {
    {scc::VA(0x006AFE50, 0x006B00F4), "8D 86 FC 03 00 00 50", "spawner+0x3FC starting inventory"},
    {scc::VA(0x006AEF4E, 0x006AF1F2), "F6 80 74 05 00 00 04", "item+0x574 weapon bit"},
    {scc::VA(0x006C40D6, 0x006C448B), "8B 86 E4 04 00 00", "Last Stand pistol list"},
    {scc::VA(0x006C4106, 0x006C44BB), "8B 86 F4 04 00 00", "Last Stand shotgun list"},
    {scc::VA(0x006C4133, 0x006C44E8), "8B 86 04 05 00 00", "Last Stand SMG list"},
    {scc::VA(0x006C4151, 0x006C4506), "8B 86 14 05 00 00", "Last Stand assault list"},
    {scc::VA(0x0053EC78, 0x0053F3A7), "8B 8B 34 01 00 00", "actor+0x134 level"},
};
const Sig kAltSig = {scc::VA(0x005127CC, 0x00512F5F), "39 78 04 75 16 8A 86 41 04 00 00 84 C0", "SetType alternate bark check"};
const Sig kFamilySig = {SITE_BarkFamily, "83 F9 11 74 E7 83 F9 12 75 20 EB E0", "barks.xml family filter"};

// ---------------------------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------------------------
const char* const kClassNames[15] = {"Elite", "NSA", "Merc", "Thug", "RussianSpy", "Policeman", "RussianThug",
                                     "RussianSoldier", "RussianSwat", "Spetsnaz", "AzeriGuard", "CoopRussianElite",
                                     "CoopRussianSplinterCell", "CoopRussianPMC", "CoopRussianSoldier"};

struct VoiceName {
    const char* name;
    const char* bank;
    int id;  // EchelonLevelInfo.eBarkClass
};
const VoiceName kVoices[] = {
    {"ArabicSoldier", "ARABSO", 14}, {"RussianSoldier", "RUSOLD", 15}, {"RussianThug", "RUTHUG", 16},
    {"USElite", "USELIT", 17},       {"USMerc", "USMERC", 18},         {"USThug", "USTHUG", 19},
};

const char* ModeName(int m) {
    switch (m) {
    case 1: return "Hunter";
    case 2: return "Story";
    case 3: return "LastStand";
    case 4: return "FaceOff";
    case 5: return "Infiltration";
    }
    return "?";
}
bool IsDeniableOps(int m) { return m == 1 || m == 3 || m == 4 || m == 5; }

const char* VoiceLabel(int id) {
    for (const VoiceName& v : kVoices)
        if (v.id == id) return v.name;
    return "?";
}

// ---------------------------------------------------------------------------------------------
// Config / log
// ---------------------------------------------------------------------------------------------
struct Bank {
    char path[32];  // "Barks_RUSOLD"
    int id;
};

struct Config {
    bool enabled = true;
    bool keepNativeVoices = true;
    bool parseFamilies = true;
    bool models = true;
    bool voices = true;
    bool lastStand = true;
    bool weapons = true;
    bool allowLoad = false;  // also StaticLoadObject presets the level does not import
    bool allModeTextures = true;  // create .ass textures of every game mode, not just the current one
    DWORD loadFlags = 0;
    int maxIndex = 40;
    bool shuffle = true;
    bool log = false;
    bool logSpawns = false;
    bool soloBarkFilter = true;  // skip [SoloExcludeBarks] Russian lines in solo matches
    bool logBarkFilter = false;
    Bank banks[6];
    int nBanks = 0;
};
Config g_cfg;
char g_dir[MAX_PATH];
char g_ini[MAX_PATH];

bool ReadStr(const char* sec, const char* key, char* out, DWORD n) {
    GetPrivateProfileStringA(sec, key, "", out, n, g_ini);
    // allow trailing ";" comments
    char* c = strstr(out, " ;");
    if (c) *c = 0;
    Trim(out);
    return out[0] != 0;
}

// Splits on ',' (also accepts ';' as separator inside values). Returns next token or nullptr.
char* NextToken(char** cur) {
    char* s = *cur;
    if (!s) return nullptr;
    while (*s == ' ' || *s == '\t' || *s == ',') ++s;
    if (!*s) { *cur = s; return nullptr; }
    char* e = s;
    while (*e && *e != ',') ++e;
    if (*e) *e++ = 0;
    *cur = e;
    Trim(s);
    return s;
}

int ParseVoice(const char* s) {
    if (!s || !*s || !_stricmp(s, "Default") || !_stricmp(s, "None")) return -1;
    for (const VoiceName& v : kVoices)
        if (!_stricmp(s, v.name) || !_stricmp(s, v.bank)) return v.id;
    Log("Unknown voice '%s' (use ArabicSoldier, RussianSoldier, RussianThug, USElite, USMerc, USThug)", s);
    return -1;
}

int ParseClass(const char* s) {
    if (!s || !*s) return -1;
    for (int i = 0; i < 15; ++i)
        if (!_stricmp(s, kClassNames[i])) return i;
    char* end;
    long v = strtol(s, &end, 10);
    if (!*end && v >= 0 && v < 15) return (int)v;
    Log("Unknown NPC class '%s'", s);
    return -1;
}

void LoadConfig() {
    snprintf(g_ini, sizeof(g_ini), "%s\\ConvictionDeniableOpsNPCs.ini", g_dir);
    const char* S = "General";
    g_cfg.enabled = GetPrivateProfileIntA(S, "Enabled", 1, g_ini) != 0;
    g_cfg.keepNativeVoices = GetPrivateProfileIntA(S, "KeepNativeVoicesInSolo", 1, g_ini) != 0;
    g_cfg.parseFamilies = GetPrivateProfileIntA(S, "ParseExtraBarkFamilies", 1, g_ini) != 0;
    g_cfg.models = GetPrivateProfileIntA(S, "Models", 1, g_ini) != 0;
    g_cfg.voices = GetPrivateProfileIntA(S, "Voices", 1, g_ini) != 0;
    g_cfg.lastStand = GetPrivateProfileIntA(S, "LastStandSwaps", 1, g_ini) != 0;
    g_cfg.weapons = GetPrivateProfileIntA(S, "Weapons", 1, g_ini) != 0;
    g_cfg.allowLoad = GetPrivateProfileIntA(S, "LoadMissingPresets", 0, g_ini) != 0;
    g_cfg.allModeTextures = GetPrivateProfileIntA(S, "BuildAllModeTextures", 1, g_ini) != 0;
    g_cfg.loadFlags = (DWORD)GetPrivateProfileIntA(S, "LoadFlags", 0, g_ini);
    g_cfg.maxIndex = (int)GetPrivateProfileIntA(S, "MaxPresetIndex", 40, g_ini);
    if (g_cfg.maxIndex < 1) g_cfg.maxIndex = 1;
    if (g_cfg.maxIndex > 64) g_cfg.maxIndex = 64;
    g_cfg.shuffle = GetPrivateProfileIntA(S, "ShufflePresets", 1, g_ini) != 0;
    g_cfg.log = GetPrivateProfileIntA(S, "Log", 0, g_ini) != 0;
    g_cfg.logSpawns = GetPrivateProfileIntA(S, "LogSpawns", 0, g_ini) != 0;
    g_cfg.soloBarkFilter = GetPrivateProfileIntA(S, "SoloBarkFilter", 1, g_ini) != 0;
    g_cfg.logBarkFilter = GetPrivateProfileIntA(S, "LogBarkFilter", 0, g_ini) != 0;

    char buf[256];
    g_cfg.nBanks = 0;
    if (ReadStr(S, "LoadBarkBanks", buf, sizeof(buf))) {
        char* cur = buf;
        for (char* t; (t = NextToken(&cur)) != nullptr;) {
            const char* name = !_strnicmp(t, "Barks_", 6) ? t + 6 : t;
            int id = -1;
            for (const VoiceName& v : kVoices)
                if (!_stricmp(name, v.bank) || !_stricmp(name, v.name)) { id = v.id; name = v.bank; }
            if (id < 0 || g_cfg.nBanks >= 6) continue;
            bool dup = false;
            for (int i = 0; i < g_cfg.nBanks; ++i) dup |= g_cfg.banks[i].id == id;
            if (dup) continue;
            snprintf(g_cfg.banks[g_cfg.nBanks].path, sizeof(g_cfg.banks[0].path), "Barks_%s", name);
            g_cfg.banks[g_cfg.nBanks].id = id;
            ++g_cfg.nBanks;
        }
    }
}

bool CheckAll(const Sig* s, size_t n, const char* feature) {
    bool ok = true;
    for (size_t i = 0; i < n; ++i) {
        if (!CheckBytes(s[i].va, SigHex(s[i]))) {
            Log("Signature mismatch at %08lX (%s): %s disabled", s[i].va, s[i].what, feature);
            ok = false;
        }
    }
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------
inline int& I32(BYTE* p, DWORD off) { return *reinterpret_cast<int*>(p + off); }
inline BYTE*& PTR(BYTE* p, DWORD off) { return *reinterpret_cast<BYTE**>(p + off); }

// Random numbers for the preset shuffle, the round-robin start and the Last Stand picks. Each spawner has
// its own xorshift state, seeded from data both co-op peers share (map, mode, tier, spawner kind and the
// spawner's object name from the level package), so both PCs make the same choices in the same order and
// the game's own (synced) RNG is never drawn from. Outside a networked session a per-launch salt is mixed
// in, so solo matches still differ between launches.
const DWORD G_NetSession = scc::VA(0x0142DFC4, 0x0142F084);  // != 0: networked lockstep session
DWORD g_soloSalt = 0;

bool Networked() {
    __try {
        return *reinterpret_cast<volatile DWORD*>(G_NetSession) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

DWORD Rand(DWORD& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}
float RandF(DWORD& s) { return (Rand(s) >> 8) * (1.0f / 16777216.0f); }

// FNV-1a over a string, case-insensitive.
DWORD HashStr(DWORD h, const char* str) {
    for (; str && *str; ++str) h = (h ^ (BYTE)tolower((BYTE)*str)) * 16777619u;
    return h;
}
DWORD HashInt(DWORD h, DWORD v) {
    for (int i = 0; i < 4; ++i, v >>= 8) h = (h ^ (v & 0xFF)) * 16777619u;
    return h;
}

bool WriteJmp(DWORD at, const void* to, size_t len) {
    BYTE b[16];
    if (len < 5 || len > sizeof(b)) return false;
    b[0] = 0xE9;
    *reinterpret_cast<DWORD*>(b + 1) = reinterpret_cast<DWORD>(to) - (at + 5);
    for (size_t i = 5; i < len; ++i) b[i] = 0x90;
    return WriteCode(at, b, len);
}

// Copies `n` prologue bytes (verified, no relative instructions) and jumps back after them.
void* MakeTrampoline(DWORD target, size_t n) {
    auto t = static_cast<BYTE*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!t) return nullptr;
    memcpy(t, reinterpret_cast<void*>(target), n);
    t[n] = 0xE9;
    *reinterpret_cast<DWORD*>(t + n + 1) = (target + n) - reinterpret_cast<DWORD>(t + n + 5);
    FlushInstructionCache(GetCurrentProcess(), t, 32);
    return t;
}

// ---------------------------------------------------------------------------------------------
// Current map (UMD name)
//   1. From the session (what the travel-URL builder 0x7C5C22 uses: map id = Session::GetInt(0),
//      entry = MapList::Find(id), name = FString at entry+0x44). Independent of other mods.
//   2. Fallback, outside networked sessions only: the last UMDS\<map>.umd opened (CreateFile import hook).
// ---------------------------------------------------------------------------------------------
const DWORD VA_Session = scc::VA(0x0142DFB8, 0x0142F078);        // Session* g_pSession
const DWORD FN_SessionGetInt = scc::VA(0x00845154, 0x00845338);  // int __thiscall Session::GetInt(int idx); 0 = map id
const DWORD FN_MapList = scc::VA(0x004ED6C8, 0x004EDAA7);        // MapList* __cdecl() (singleton)
const DWORD FN_MapListFind = scc::VA(0x008554CB, 0x00855770);    // MapEntry* __thiscall(MapList*, int id)
constexpr DWORD MAP_Name = 0x44;                // FString {char* data, int num, int max}

const Sig kSessionSigs[] = {
    {scc::VA(0x007C5C25, 0x007C6100),
     "8B 0D B8 DF 42 01 83 EC 14 56 6A 00 E8 1E F5 07 00 50 E8 8C 7A D2 FF 8B C8 E8 88 F8 08 00 8B 0D B8 DF 42 01 "
     "8B F0 85 F6 74 32 57 E8 96 F6 07 00 83 7E 48 00 8B 7E 20 74 05 8B 76 44",
     "travel URL builder: session map id -> map list entry +0x44 name",
     "8B 0D 78 F0 42 01 83 EC 14 56 6A 00 E8 27 F2 07 00 50 E8 90 79 D2 FF 8B C8 E8 52 F6 08 00 8B 0D 78 F0 42 01 "
     "8B F0 85 F6 74 32 57 E8 9F F3 07 00 83 7E 48 00 8B 7E 20 74 05 8B 76 44"},
    {FN_SessionGetInt, "8B 41 28 85 C0 74 18 8B 40 5C 8B 4C 24 04", "Session::GetInt"},
    {FN_MapList, "83 3D 40 EC 41 01 00 75 37", "map list singleton", "83 3D 00 FD 41 01 00 75 37"},
    {FN_MapListFind, "55 8B EC 51 53 56 8B F1 57 8B 7E 08", "map list find by id"},
};
bool g_sessionOk = false;

CRITICAL_SECTION g_mapLock;
char g_map[64] = "";        // from CreateFile
char g_lastMap[64] = "";    // last name reported in the log
bool g_warnedNetMap = false;

bool StartsWithI(const char* s, const char* prefix) { return _strnicmp(s, prefix, strlen(prefix)) == 0; }

// "..\Maps\Sparse.C01_MafiaClub.umd" -> "C01_MafiaClub"
void NormalizeMapName(const char* in, char* out, size_t n) {
    const char* b = in;
    for (const char* p = in; *p; ++p)
        if (*p == '\\' || *p == '/') b = p + 1;
    if (StartsWithI(b, "Sparse.")) b += 7;
    strncpy_s(out, n, b, _TRUNCATE);
    char* q = strchr(out, '?');  // URL options
    if (q) *q = 0;
    char* dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

using SessionGetIntFn = int(__fastcall*)(void* self, void*, int idx);
using MapListFn = BYTE*(__cdecl*)();
using MapListFindFn = BYTE*(__fastcall*)(void* self, void*, int id);

bool SessionMapRaw(char* out, size_t n) {
    out[0] = 0;
    if (!g_sessionOk) return false;
    __try {
        void* sess = *reinterpret_cast<void**>(VA_Session);
        if (!sess) return false;
        int id = reinterpret_cast<SessionGetIntFn>(FN_SessionGetInt)(sess, nullptr, 0);
        BYTE* list = reinterpret_cast<MapListFn>(FN_MapList)();
        if (!list) return false;
        BYTE* e = reinterpret_cast<MapListFindFn>(FN_MapListFind)(list, nullptr, id);
        if (!e) return false;
        const char* s = *reinterpret_cast<const char**>(e + MAP_Name);
        int len = *reinterpret_cast<int*>(e + MAP_Name + 4);
        if (!s || len <= 1 || len > 260) return false;
        size_t i = 0;
        for (; i + 1 < n && i < static_cast<size_t>(len) && s[i]; ++i) out[i] = s[i];
        out[i] = 0;
        return out[0] != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

void GetMap(char* out, size_t n) {
    char raw[MAX_PATH];
    const char* src = "session";
    if (SessionMapRaw(raw, sizeof(raw))) {
        NormalizeMapName(raw, out, n);
    } else if (Networked()) {
        // The file fallback is this PC's own load history, which the other player may not share: in a
        // networked session only the session's map name counts, else both PCs stay vanilla.
        out[0] = 0;
        if (!g_warnedNetMap) Log("Networked session but no map name from the session: spawners left vanilla");
        g_warnedNetMap = true;
        g_lastMap[0] = 0;
        return;
    } else {
        src = "file";
        EnterCriticalSection(&g_mapLock);
        strncpy_s(out, n, g_map, _TRUNCATE);
        LeaveCriticalSection(&g_mapLock);
        raw[0] = 0;
    }
    if (out[0]) g_warnedNetMap = false;
    if (out[0] && _stricmp(out, g_lastMap) != 0) {
        strncpy_s(g_lastMap, out, _TRUNCATE);
        if (raw[0])
            Log("Map: %s (from session, raw '%s')", out, raw);
        else
            Log("Map: %s (from %s)", out, src);
    }
}

void OnFileOpened(const char* path) {
    const char* slash = strrchr(path, '\\');
    const char* slash2 = strrchr(path, '/');
    if (slash2 > slash) slash = slash2;
    if (!slash) return;
    const char* name = slash + 1;
    size_t len = strlen(name);
    if (len < 5 || _stricmp(name + len - 4, ".umd") != 0) return;
    {
        char dir[MAX_PATH];
        size_t dl = (size_t)(slash - path);
        if (dl >= sizeof(dir)) return;
        memcpy(dir, path, dl);
        dir[dl] = 0;
        const char* d = strrchr(dir, '\\');
        const char* d2 = strrchr(dir, '/');
        if (d2 > d) d = d2;
        if (_stricmp(d ? d + 1 : dir, "UMDS") != 0) return;
    }
    char base[64];
    size_t bl = len - 4;
    if (bl >= sizeof(base)) return;
    memcpy(base, name, bl);
    base[bl] = 0;
    const char* b = base;
    if (StartsWithI(b, "Sparse.")) b += 7;
    if (_stricmp(b, "Sparse") == 0 || _stricmp(b, "Conviction") == 0 || StartsWithI(b, "PEC-") ||
        StartsWithI(b, "loc-") || _stricmp(b, "dynamicxbox") == 0)
        return;
    bool changed = false;
    EnterCriticalSection(&g_mapLock);
    if (_stricmp(g_map, b) != 0) {
        strcpy_s(g_map, b);
        changed = true;
    }
    LeaveCriticalSection(&g_mapLock);
    if (changed) Log("Level package: %s", b);
}

using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileA_t g_origCreateFileA = nullptr;
CreateFileW_t g_origCreateFileW = nullptr;

HANDLE WINAPI Hook_CreateFileA(LPCSTR fn, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags,
                               HANDLE tmpl) {
    HANDLE h = g_origCreateFileA(fn, acc, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE && fn) {
        __try {
            OnFileOpened(fn);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return h;
}

HANDLE WINAPI Hook_CreateFileW(LPCWSTR fn, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags,
                               HANDLE tmpl) {
    HANDLE h = g_origCreateFileW(fn, acc, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE && fn) {
        __try {
            char a[MAX_PATH * 2];
            if (WideCharToMultiByte(CP_ACP, 0, fn, -1, a, sizeof(a), nullptr, nullptr) > 0) OnFileOpened(a);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return h;
}

int PatchIAT(HMODULE mod) {
    auto base = reinterpret_cast<BYTE*>(mod);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    auto& dirEnt = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dirEnt.VirtualAddress) return 0;
    int patched = 0;
    for (auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dirEnt.VirtualAddress); imp->Name; ++imp) {
        const char* dll = reinterpret_cast<const char*>(base + imp->Name);
        if (_stricmp(dll, "kernel32.dll") != 0 && _stricmp(dll, "kernelbase.dll") != 0) continue;
        if (!imp->OriginalFirstThunk) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
        auto funcs = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++funcs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            void* repl = nullptr;
            if (strcmp(reinterpret_cast<char*>(ibn->Name), "CreateFileA") == 0) {
                if (!g_origCreateFileA) g_origCreateFileA = reinterpret_cast<CreateFileA_t>(funcs->u1.Function);
                repl = reinterpret_cast<void*>(&Hook_CreateFileA);
            } else if (strcmp(reinterpret_cast<char*>(ibn->Name), "CreateFileW") == 0) {
                if (!g_origCreateFileW) g_origCreateFileW = reinterpret_cast<CreateFileW_t>(funcs->u1.Function);
                repl = reinterpret_cast<void*>(&Hook_CreateFileW);
            }
            if (!repl || reinterpret_cast<void*>(funcs->u1.Function) == repl) continue;
            DWORD old;
            if (VirtualProtect(&funcs->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) {
                funcs->u1.Function = reinterpret_cast<ULONG_PTR>(repl);
                VirtualProtect(&funcs->u1.Function, sizeof(void*), old, &old);
                ++patched;
            }
        }
    }
    return patched;
}

void InstallFileHooks() {
    // Chain to whatever the exe's import table already holds (another plugin's hook, if one loaded
    // earlier), not straight to kernel32, so earlier hooks keep working.
    const char* mods[] = {nullptr, "Lead3DEngine.dll", "Lead3DOffline.dll", "LeadD3DRender.dll", "LeadD3DRenderR.dll"};
    for (const char* m : mods) {
        HMODULE h = m ? GetModuleHandleA(m) : GetModuleHandleA(nullptr);
        if (h) Log("IAT hook %s: %d entries", m ? m : "Conviction_game.exe", PatchIAT(h));
    }
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    if (!g_origCreateFileA) g_origCreateFileA = reinterpret_cast<CreateFileA_t>(GetProcAddress(k32, "CreateFileA"));
    if (!g_origCreateFileW) g_origCreateFileW = reinterpret_cast<CreateFileW_t>(GetProcAddress(k32, "CreateFileW"));
}

// ---------------------------------------------------------------------------------------------
// Game calls
// ---------------------------------------------------------------------------------------------
using GetLevelInfoFn = BYTE*(__cdecl*)();
using StaticClassFn = void*(__cdecl*)();
using FindObjectFn = void*(__cdecl*)(void* cls, void* outer, const char* name, int exact);
using LoadObjectFn = void*(__cdecl*)(void* cls, void* outer, const char* name, const char* file, DWORD flags, void* sandbox);
using ArrayAddFn = int(__fastcall*)(void* arr, void*, void** item);
using LookupFn = void*(__fastcall*)(BYTE* mgr, void*, DWORD fname);

int CurrentMode() {
    BYTE* li = reinterpret_cast<GetLevelInfoFn>(FN_GetLevelInfo)();
    if (!li) return -1;
    BYTE* gi = PTR(li, LI_GameInfo);
    if (!gi) return -1;
    return gi[GI_Mode];
}

void* FindPreset(const char* path) {
    void* cls = reinterpret_cast<StaticClassFn>(FN_LegoPresetClass)();
    if (!cls) return nullptr;
    return reinterpret_cast<FindObjectFn>(FN_FindObject)(cls, nullptr, path, 0);
}

// Text buffer the engine formats load errors into (ObjectNotFound, PackageNotFound, ...).
const DWORD VA_ErrorText = scc::VA(0x013C6668, 0x013C7728);

void* LoadPreset(const char* path) {
    void* cls = reinterpret_cast<StaticClassFn>(FN_LegoPresetClass)();
    if (!cls) return nullptr;
    char* err = reinterpret_cast<char*>(VA_ErrorText);
    err[0] = err[1] = 0;
    void* o = reinterpret_cast<LoadObjectFn>(FN_LoadObject)(cls, nullptr, path, nullptr, g_cfg.loadFlags, nullptr);
    if (!o && err[0]) {
        if (err[1]) Log("    load %s: %.300s", path, err);
        else Log("    load %s: %.300ls", path, reinterpret_cast<const wchar_t*>(err));
    }
    return o;
}

// LoadMissingPresets for the map being set up: its section's key, else [General].
bool g_loadNow = false;

// A package the level's linear stream holds later (or not at all for this mode) is read behind or out
// of the stream; 0x4314F4 then dereferences a null chunk (0x4315AA). Only safe when a re-read fix
// serves such reads from the archive.
bool LoadSafe() {
    return (VA_LinLoad && !*reinterpret_cast<int*>(VA_LinLoad)) || scc::LinearRereadOn();
}

void* GetPreset(const char* path) {
    void* o = FindPreset(path);
    if (!o && g_loadNow) o = LoadPreset(path);
    return o;
}

// Loads one Barks_* package exactly the way the game's bank loader does:
//   obj = GetEngine()->[+0x48]; obj->vfunc[0x198](FString by value, 0x14 bytes on the stack).
void LoadBank(const char* path) {
    DWORD getEngine = FN_GetEngine, strCtor = FN_StrCtor;
    __asm {
        mov eax, getEngine
        call eax
        mov ebx, [eax + 0x48]
        mov edi, [ebx]
        add edi, 0x198
        sub esp, 0x14
        mov dword ptr [esp + 0x10], 0
        mov ecx, esp
        push path
        mov eax, strCtor
        call eax
        mov ecx, ebx
        call dword ptr [edi]
    }
}

// ---------------------------------------------------------------------------------------------
// Preset lists
// ---------------------------------------------------------------------------------------------
constexpr int kMaxPresets = 160;

int AddUnique(void** out, int n, void* o) {
    if (!o) return n;
    for (int i = 0; i < n; ++i)
        if (out[i] == o) return n;
    if (n < kMaxPresets) out[n++] = o;
    return n;
}

// item: "Pkg" (every Pkg.PkgNN), "Pkg:00/03/07" (those numbers) or "Pkg.Object" (one preset).
int ResolveItem(const char* item, void** out, int n) {
    char path[160];
    if (strchr(item, '.')) {
        int before = n;
        n = AddUnique(out, n, GetPreset(item));
        if (n == before) Log("  preset %s not found", item);
        return n;
    }
    char pkg[96];
    const char* colon = strchr(item, ':');
    size_t pl = colon ? (size_t)(colon - item) : strlen(item);
    if (pl == 0 || pl >= sizeof(pkg)) return n;
    memcpy(pkg, item, pl);
    pkg[pl] = 0;
    Trim(pkg);
    int before = n;
    if (colon) {
        char idx[128];
        strncpy_s(idx, colon + 1, _TRUNCATE);
        char* ctx = nullptr;
        for (char* t = strtok_s(idx, "/ ", &ctx); t; t = strtok_s(nullptr, "/ ", &ctx)) {
            snprintf(path, sizeof(path), "%s.%s%s", pkg, pkg, t);
            n = AddUnique(out, n, GetPreset(path));
        }
    } else {
        bool have[64] = {};
        int found = 0;
        for (int i = 0; i < g_cfg.maxIndex; ++i) {
            snprintf(path, sizeof(path), "%s.%s%02d", pkg, pkg, i);
            void* o = FindPreset(path);
            if (o) {
                have[i] = true;
                ++found;
                n = AddUnique(out, n, o);
            }
        }
        if (g_loadNow) {
            int fails = 0;
            for (int i = 0; i < g_cfg.maxIndex; ++i) {
                if (have[i]) {
                    fails = 0;
                    continue;
                }
                snprintf(path, sizeof(path), "%s.%s%02d", pkg, pkg, i);
                void* o = LoadPreset(path);
                if (o) {
                    ++found;
                    fails = 0;
                    n = AddUnique(out, n, o);
                } else if (++fails >= (found ? 3 : 2)) {
                    break;  // not on this map, or past the set's last number
                }
            }
        }
    }
    if (n == before)
        Log("  no presets found for %s%s", item, g_loadNow ? "" : " (not loaded by this level)");
    else
        Log("    %s: %d presets", item, n - before);
    return n;
}

int ResolveList(const char* list, void** out, int n) {
    char buf[1024];
    strncpy_s(buf, list, _TRUNCATE);
    char* cur = buf;
    for (char* t; (t = NextToken(&cur)) != nullptr;) n = ResolveItem(t, out, n);
    return n;
}

void Shuffle(void** a, int n, DWORD& rng) {
    for (int i = n - 1; i > 0; --i) {
        int j = (int)(Rand(rng) % (DWORD)(i + 1));
        void* t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
}

void ArrayAdd(BYTE* arr, void* item) { reinterpret_cast<ArrayAddFn>(FN_ArrayAdd)(arr, nullptr, &item); }

// ---------------------------------------------------------------------------------------------
// Per-spawner state (game thread only)
// ---------------------------------------------------------------------------------------------
struct SpawnerVoice {
    BYTE* sp;
    int voice;              // -1 = use the class map
    signed char map[15];    // npc class -> bark class, -1 = keep
};
SpawnerVoice g_voices[128];
int g_voiceNext = 0;

SpawnerVoice* VoiceSlot(BYTE* sp, bool create) {
    for (SpawnerVoice& v : g_voices)
        if (v.sp == sp) return &v;
    if (!create) return nullptr;
    SpawnerVoice* v = &g_voices[g_voiceNext];
    g_voiceNext = (g_voiceNext + 1) % 128;
    return v;
}

struct LSSwap {
    char from[64];
    int n;
    void* objs[64];
};
struct LSInfo {
    BYTE* sp;
    DWORD rng;  // this spawner's random state (SpawnerSeed)
    int nSwaps;
    LSSwap swaps[12];
};
LSInfo g_ls[8];
int g_lsNext = 0;

LSInfo* LSSlot(BYTE* sp, bool create) {
    for (LSInfo& l : g_ls)
        if (l.sp == sp) return &l;
    if (!create) return nullptr;
    LSInfo* l = &g_ls[g_lsNext];
    g_lsNext = (g_lsNext + 1) % 8;
    return l;
}

// Both tables are keyed by spawner pointers: emptied on every new level and checkpoint reload (the
// spawner inits that follow fill them again), so a new spawner at an old address gets nothing stale.
scc::LevelWatch g_tableWatch;

void ForgetSpawnerTables() {
    memset(g_voices, 0, sizeof(g_voices));
    memset(g_ls, 0, sizeof(g_ls));
    g_voiceNext = 0;
    g_lsNext = 0;
}

enum Kind { K_Other, K_Story, K_Hunter, K_MultiBB, K_FaceOff, K_LastStand };
Kind KindOf(BYTE* sp) {
    const DWORD vt = *reinterpret_cast<DWORD*>(sp);
    if (!vt) return K_Other;
    if (vt == VT_CoopSpawner || vt == VT_RussianSpySpawner) return K_Story;
    if (vt == VT_HunterSpawner) return K_Hunter;
    if (vt == VT_MultiBBHunterSpawner) return K_MultiBB;
    if (vt == VT_FaceoffSpawner) return K_FaceOff;
    if (vt == VT_LastStandSpawner) return K_LastStand;
    return K_Other;
}
const char* KindName(Kind k) {
    switch (k) {
    case K_Story: return "Story";
    case K_Hunter: return "Hunter";
    case K_MultiBB: return "MultiBBHunter";
    case K_FaceOff: return "FaceOff";
    case K_LastStand: return "LastStand";
    default: return "Other";
    }
}

// "<Mode>.BB<n>.<field>" first, then "BB<n>.<field>".
bool TierKey(const char* map, int mode, int bb, const char* field, char* out, DWORD n) {
    char key[64];
    snprintf(key, sizeof(key), "%s.BB%d.%s", ModeName(mode), bb, field);
    if (ReadStr(map, key, out, n)) return true;
    snprintf(key, sizeof(key), "BB%d.%s", bb, field);
    return ReadStr(map, key, out, n);
}

void ParseClassVoiceMap(const char* list, signed char* map) {
    char buf[512];
    strncpy_s(buf, list, _TRUNCATE);
    char* cur = buf;
    for (char* t; (t = NextToken(&cur)) != nullptr;) {
        char* c = strchr(t, ':');
        if (!c) continue;
        *c = 0;
        Trim(t);
        char* v = c + 1;
        Trim(v);
        int cls = ParseClass(t);
        int voice = ParseVoice(v);
        if (cls >= 0) map[cls] = (signed char)voice;
    }
}

void ParseClassMap(const char* list, signed char* map) {
    char buf[512];
    strncpy_s(buf, list, _TRUNCATE);
    char* cur = buf;
    for (char* t; (t = NextToken(&cur)) != nullptr;) {
        char* c = strchr(t, ':');
        if (!c) continue;
        *c = 0;
        Trim(t);
        char* v = c + 1;
        Trim(v);
        int a = ParseClass(t), b = ParseClass(v);
        if (a >= 0) map[a] = (signed char)b;
    }
}

void SetupLastStand(BYTE* sp, const char* map, DWORD seed) {
    LSInfo* info = LSSlot(sp, true);
    memset(info, 0, sizeof(*info));
    info->sp = sp;
    info->rng = seed;
    char buf[1024];
    if (!g_cfg.lastStand || !ReadStr(map, "LastStand.Swap", buf, sizeof(buf))) return;

    int added = 0;
    char* cur = buf;
    for (char* t; (t = NextToken(&cur)) != nullptr && info->nSwaps < 12;) {
        char* gt = strchr(t, '>');
        if (!gt) continue;
        *gt = 0;
        char* from = t;
        char* to = gt + 1;
        Trim(from);
        Trim(to);
        LSSwap& s = info->swaps[info->nSwaps];
        strncpy_s(s.from, from, _TRUNCATE);
        void* objs[kMaxPresets];
        int n = 0;
        char* ctx = nullptr;
        for (char* item = strtok_s(to, "+", &ctx); item; item = strtok_s(nullptr, "+", &ctx)) {
            Trim(item);
            n = ResolveItem(item, objs, n);
        }
        if (n > 64) n = 64;
        s.n = n;
        memcpy(s.objs, objs, n * sizeof(void*));
        for (int i = 0; i < n; ++i) {
            // Init runs again on a reload; don't append the same preset twice.
            void** data = *reinterpret_cast<void***>(sp + SP_Presets);
            int num = I32(sp, SP_Presets + 4);
            bool have = false;
            for (int k = 0; k < num && data && !have; ++k) have = data[k] == objs[i];
            if (have) continue;
            ArrayAdd(sp + SP_Presets, objs[i]);  // registered with the spawn manager by the init
            ++added;
        }
        Log("  LastStand swap %s -> %s: %d presets", s.from, to, n);
        if (n > 0) ++info->nSwaps;
    }
    Log("  LastStand: %d swaps, %d presets added (spawner now lists %d)", info->nSwaps, added, I32(sp, SP_Presets + 4));
}

void RewriteWaveClasses(BYTE* sp, const char* map) {
    char buf[512];
    if (!ReadStr(map, "LastStand.ClassMap", buf, sizeof(buf))) return;
    signed char cm[15];
    memset(cm, -1, sizeof(cm));
    ParseClassMap(buf, cm);
    BYTE* waves = PTR(sp, LS_Waves);
    int nw = I32(sp, LS_Waves + 4);
    int changed = 0;
    for (int w = 0; waves && w < nw && w < 64; ++w) {
        BYTE& c = waves[w * WAVE_Size + WAVE_Class];
        if (c < 15 && cm[c] >= 0) {
            c = (BYTE)cm[c];
            ++changed;
        }
    }
    Log("  LastStand: %d of %d wave classes remapped", changed, nw);
}

// ---------------------------------------------------------------------------------------------
// Map values of what the spawner init changes (+0x38A class, +0x410 presets, Last Stand wave classes).
// Init runs again on the same spawners at a checkpoint reload, with the fields as the checkpoint left
// them (this plugin's values): each init first puts the map's values back, then applies the current
// settings, so nothing is applied twice (a class map A:B, B:C stays one step) and a setting switched
// off goes back to vanilla. A new spawner at an old address is told apart by its level, the map load
// counter and its fields (they must still hold what the last init wrote).
// ---------------------------------------------------------------------------------------------
constexpr int kSnapWaves = 64;
constexpr int kMaxInv = 48;   // items per inventory list
constexpr int kInvLists = 5;  // starting inventory, then Last Stand pistol / shotgun / SMG / assault
struct Snap {
    BYTE* sp;
    BYTE* level;
    DWORD gen;        // scc::LevelGen() at the first init (LoadMap bumps it after its inits)
    BYTE cls0, clsW;  // map / written class
    int nPre0, nPreW;  // -1 = more than kMaxPresets (left alone)
    void* pre0[kMaxPresets];
    void* preW[kMaxPresets];
    int nWaves;       // -1 = more than kSnapWaves (left alone)
    BYTE waves0[kSnapWaves], wavesW[kSnapWaves];
    int nInv0[kInvLists], nInvW[kInvLists];  // -1 = not this kind's list, or too long (left alone)
    void* inv0[kInvLists][kMaxInv];
    void* invW[kInvLists][kMaxInv];
};
constexpr int kMaxSnaps = 128;
Snap g_snaps[kMaxSnaps];
int g_snapNext = 0;

int ReadPresets(BYTE* sp, void** out) {
    void** data = *reinterpret_cast<void***>(sp + SP_Presets);
    int num = I32(sp, SP_Presets + 4);
    if (num < 0 || num > kMaxPresets || (num && !data)) return -1;
    if (num) memcpy(out, data, num * sizeof(void*));
    return num;
}

void SetPresets(BYTE* sp, void* const* p, int n) {
    I32(sp, SP_Presets + 4) = 0;
    for (int i = 0; i < n; ++i) ArrayAdd(sp + SP_Presets, p[i]);
}

DWORD InvOffset(int list) { return list == 0 ? SP_Inventory : LS_Inventory + (DWORD)(list - 1) * LS_InvStride; }
int InvLists(Kind kind) { return kind == K_LastStand ? kInvLists : 1; }

int ReadInv(BYTE* sp, int list, void** out) {
    DWORD off = InvOffset(list);
    void** data = *reinterpret_cast<void***>(sp + off);
    int num = I32(sp, off + 4);
    if (num < 0 || num > kMaxInv || (num && !data)) return -1;
    if (num) memcpy(out, data, num * sizeof(void*));
    return num;
}

void SetInv(BYTE* sp, int list, void* const* p, int n) {
    DWORD off = InvOffset(list);
    I32(sp, off + 4) = 0;
    for (int i = 0; i < n; ++i) ArrayAdd(sp + off, p[i]);
}

int ReadWaves(BYTE* sp, BYTE* out) {
    BYTE* waves = PTR(sp, LS_Waves);
    int nw = I32(sp, LS_Waves + 4);
    if (nw < 0 || nw > kSnapWaves || (nw && !waves)) return -1;
    for (int w = 0; w < nw; ++w) out[w] = waves[w * WAVE_Size + WAVE_Class];
    return nw;
}

// The spawner still holds what the last init wrote.
bool Holds(const Snap& s, BYTE* sp, Kind kind) {
    if (kind == K_LastStand) {
        BYTE w[kSnapWaves];
        int nw = ReadWaves(sp, w);
        if (nw != s.nWaves || (nw > 0 && memcmp(w, s.wavesW, nw))) return false;
    } else if (sp[SP_NPCClass] != s.clsW) {
        return false;
    }
    void* p[kMaxPresets];
    int np = ReadPresets(sp, p);
    if (np != s.nPreW || (np > 0 && memcmp(p, s.preW, np * sizeof(void*)))) return false;
    for (int l = 0; l < InvLists(kind); ++l) {
        void* inv[kMaxInv];
        int ni = ReadInv(sp, l, inv);
        if (ni != s.nInvW[l] || (ni > 0 && memcmp(inv, s.invW[l], ni * sizeof(void*)))) return false;
    }
    return true;
}

// This spawner's snapshot. A re-init gets the map's values back into the spawner first.
Snap* SnapFor(BYTE* sp, Kind kind, BYTE* level, bool* reinit) {
    DWORD gen = scc::LevelGen();
    Snap* s = nullptr;
    for (Snap& x : g_snaps)
        if (x.sp == sp) {
            s = &x;
            break;
        }
    *reinit = s && s->level == level && gen - s->gen <= 1 && Holds(*s, sp, kind);
    if (*reinit) {
        if (kind != K_LastStand) sp[SP_NPCClass] = s->cls0;
        if (s->nPre0 >= 0) SetPresets(sp, s->pre0, s->nPre0);
        BYTE* waves = PTR(sp, LS_Waves);
        if (kind == K_LastStand && waves)
            for (int w = 0; w < s->nWaves; ++w) waves[w * WAVE_Size + WAVE_Class] = s->waves0[w];
        for (int l = 0; l < InvLists(kind); ++l)
            if (s->nInv0[l] >= 0) SetInv(sp, l, s->inv0[l], s->nInv0[l]);
        return s;
    }
    if (!s) {
        s = &g_snaps[g_snapNext];
        g_snapNext = (g_snapNext + 1) % kMaxSnaps;
    }
    s->sp = sp;
    s->level = level;
    s->gen = gen;
    s->cls0 = sp[SP_NPCClass];
    s->nPre0 = ReadPresets(sp, s->pre0);
    s->nWaves = kind == K_LastStand ? ReadWaves(sp, s->waves0) : 0;
    for (int l = 0; l < kInvLists; ++l) s->nInv0[l] = l < InvLists(kind) ? ReadInv(sp, l, s->inv0[l]) : -1;
    return s;
}

void RecordWritten(Snap* s, BYTE* sp, Kind kind) {
    s->clsW = sp[SP_NPCClass];
    s->nPreW = ReadPresets(sp, s->preW);
    if (kind == K_LastStand && s->nWaves > 0) ReadWaves(sp, s->wavesW);
    for (int l = 0; l < kInvLists; ++l) s->nInvW[l] = l < InvLists(kind) ? ReadInv(sp, l, s->invW[l]) : -1;
}

const char* SoundName(void* snd, char* out, size_t n);
bool g_nameOk = false;  // FN_NameStr checked

// Seed of one spawner's random state: the same on both co-op peers (see Rand).
DWORD SpawnerSeed(BYTE* sp, const char* map, int mode, int bb, Kind kind) {
    DWORD h = HashStr(2166136261u, map);
    h = HashInt(h, (DWORD)mode);
    h = HashInt(h, (DWORD)bb);
    h = HashInt(h, (DWORD)kind);
    if (g_nameOk) {
        char name[160];
        __try {
            SoundName(sp, name, sizeof(name));  // the spawner's object name, from the level package
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            name[0] = 0;
        }
        h = HashStr(h, name);
    }
    if (!Networked()) h ^= g_soloSalt;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    return h ? h : 1;
}

// ---------------------------------------------------------------------------------------------
// Weapons: every gun / grenade template any spawner of the level holds, by name (GI_Gun_Assault_M468,
// GI_Grenade_Frag, ...). A tier's list picks from these, so only guns the map has can be used.
// ---------------------------------------------------------------------------------------------
const char* BaseName(void* obj, char* out, size_t n);
bool g_weaponsOk = false;  // kWeaponSigs and FN_NameStr checked

struct Gun {
    void* obj;
    char name[48];
    bool enabled;  // enabled in the current mode (preferred: its spawner is live)
};
constexpr int kMaxGuns = 48;
Gun g_guns[kMaxGuns];
int g_nGuns = 0;

bool ActorEnabled(void* a) { return (static_cast<BYTE*>(a)[ACTOR_Flags] & 2) != 0; }
bool IsWeapon(void* item) { return (static_cast<BYTE*>(item)[ITEM_Flags] & 4) != 0; }

void AddGun(void* o) {
    if (!o) return;
    char name[64];
    BaseName(o, name, sizeof(name));
    if (_strnicmp(name, "GI_", 3) || strlen(name) >= sizeof(g_guns[0].name)) return;
    bool en = ActorEnabled(o);
    for (int i = 0; i < g_nGuns; ++i)
        if (!_stricmp(g_guns[i].name, name)) {
            if (en && !g_guns[i].enabled) {
                g_guns[i].obj = o;
                g_guns[i].enabled = true;
            }
            return;
        }
    if (g_nGuns >= kMaxGuns) return;
    g_guns[g_nGuns].obj = o;
    g_guns[g_nGuns].enabled = en;
    strcpy_s(g_guns[g_nGuns].name, name);
    ++g_nGuns;
}

void AddGunsFrom(BYTE* sp, DWORD off) {
    void** data = *reinterpret_cast<void***>(sp + off);
    int num = I32(sp, off + 4);
    if (!data || num <= 0 || num > 256) return;
    for (int i = 0; i < num; ++i) AddGun(data[i]);
}

// Rebuilt for every spawner set up (cheap; the level's actor order is the same on both co-op peers).
void BuildGunPool(BYTE* sp) {
    g_nGuns = 0;
    BYTE* level = PTR(sp, ACTOR_Level);
    if (!level) return;
    BYTE** actors = reinterpret_cast<BYTE**>(PTR(level, LEVEL_Actors));
    int count = I32(level, LEVEL_Actors + 4);
    if (!actors || count <= 0) return;
    for (int i = 0; i < count; ++i) {
        BYTE* a = actors[i];
        if (!a) continue;
        Kind k = KindOf(a);
        if (k == K_Other) continue;
        AddGunsFrom(a, SP_Inventory);
        if (k == K_LastStand)
            for (int l = 1; l < kInvLists; ++l) AddGunsFrom(a, InvOffset(l));
    }
}

// "M468", "Assault_M468" or "GI_Gun_Assault_M468".
const Gun* FindGun(const char* tok) {
    size_t tl = strlen(tok);
    for (int i = 0; i < g_nGuns; ++i) {
        const char* n = g_guns[i].name;
        size_t len = strlen(n);
        if (!_stricmp(n, tok)) return &g_guns[i];
        if (len > tl && n[len - tl - 1] == '_' && !_stricmp(n + len - tl, tok)) return &g_guns[i];
    }
    return nullptr;
}

void LogGunPool() {
    char line[1024];
    size_t len = 0;
    line[0] = 0;
    for (int i = 0; i < g_nGuns && len + 48 < sizeof(line); ++i)
        len += snprintf(line + len, sizeof(line) - len, "%s%s%s", i ? ", " : "", g_guns[i].name + 3,
                        g_guns[i].enabled ? "" : "*");
    Log("  weapons on this map (* = only in spawners of other modes): %s", line);
}

// "<gun>[*weight], <grenade>, ...". Guns repeat by weight (the spawner picks one at random); every
// non-weapon is handed to every enemy, so each counts once.
int ParseWeapons(const char* list, void** out, bool* anyWeapon) {
    char buf[1024];
    strncpy_s(buf, list, _TRUNCATE);
    char* cur = buf;
    int n = 0;
    *anyWeapon = false;
    for (char* t; (t = NextToken(&cur)) != nullptr;) {
        int w = 1;
        char* star = strchr(t, '*');
        if (star) {
            *star = 0;
            Trim(t);
            w = atoi(star + 1);
            if (w < 1) w = 1;
            if (w > 16) w = 16;
        }
        const Gun* g = FindGun(t);
        if (!g) {
            Log("  weapon %s: not on this map", t);
            continue;
        }
        if (IsWeapon(g->obj)) {
            *anyWeapon = true;
        } else {
            bool dup = false;
            for (int i = 0; i < n; ++i) dup |= out[i] == g->obj;
            if (dup) continue;
            w = 1;
        }
        for (int i = 0; i < w && n < kMaxInv; ++i) out[n++] = g->obj;
    }
    return n;
}

void SetupWeapons(BYTE* sp, Kind kind, const char* map, int mode, int bb) {
    char buf[1024];
    bool ls = kind == K_LastStand;
    if (ls ? !ReadStr(map, "LastStand.Weapons", buf, sizeof(buf)) : !TierKey(map, mode, bb, "Weapons", buf, sizeof(buf)))
        return;
    BuildGunPool(sp);
    LogGunPool();
    void* items[kMaxInv];
    bool anyWeapon;
    int n = ParseWeapons(buf, items, &anyWeapon);
    if (!ls) {
        if (!anyWeapon) {
            Log("  weapons: no gun resolved from '%s'; vanilla kept", buf);
            return;
        }
        SetInv(sp, 0, items, n);
        Log("  weapons -> %d items (%s)", n, buf);
        return;
    }
    // Last Stand: each category the list names replaces that category's list; the others stay.
    static const char* const kCat[4] = {"_Pistol_", "Shotgun", "_SMG_", "_Assault_"};
    for (int c = 0; c < 4; ++c) {
        void* cat[kMaxInv];
        int nc = 0;
        for (int i = 0; i < n; ++i) {
            char name[64];
            if (IsWeapon(items[i]) && strstr(BaseName(items[i], name, sizeof(name)), kCat[c])) cat[nc++] = items[i];
        }
        if (nc == 0) continue;
        SetInv(sp, 1 + c, cat, nc);
        Log("  Last Stand %s guns -> %d", kCat[c], nc);
    }
}

// The settings' changes to one spawner (its fields hold the map's values).
void Customize(BYTE* sp, Kind kind, SpawnerVoice* sv) {
    int mode = CurrentMode();
    if (!IsDeniableOps(mode)) return;
    char map[64];
    GetMap(map, sizeof(map));
    if (!map[0]) {
        Log("Spawner %p: map unknown, left vanilla", sp);
        return;
    }
    int bb = I32(sp, ACTOR_BlackBox);
    DWORD rng = SpawnerSeed(sp, map, mode, bb, kind);
    Log("%s %s BB%d spawner %p (%s): class %s, %d presets", map, ModeName(mode), bb, sp, KindName(kind),
        sp[SP_NPCClass] < 15 ? kClassNames[sp[SP_NPCClass]] : "?", I32(sp, SP_Presets + 4));

    char buf[1024];
    g_loadNow = ReadStr(map, "LoadMissingPresets", buf, sizeof(buf)) ? atoi(buf) != 0 : g_cfg.allowLoad;
    if (g_loadNow && !LoadSafe()) {
        g_loadNow = false;
        Log("  LoadMissingPresets off: no linear re-read fix is on (the load would crash)");
    }
    if (g_cfg.weapons && g_weaponsOk) SetupWeapons(sp, kind, map, mode, bb);
    // Voices: map-wide class map, then the tier's voice.
    if (g_cfg.voices) {
        if (ReadStr(map, "VoiceMap", buf, sizeof(buf))) ParseClassVoiceMap(buf, sv->map);
        if (kind == K_LastStand && ReadStr(map, "LastStand.VoiceMap", buf, sizeof(buf)))
            ParseClassVoiceMap(buf, sv->map);
        if (kind != K_LastStand && TierKey(map, mode, bb, "Voice", buf, sizeof(buf))) sv->voice = ParseVoice(buf);
        if (kind == K_LastStand && ReadStr(map, "LastStand.Voice", buf, sizeof(buf))) sv->voice = ParseVoice(buf);
    }

    if (kind == K_LastStand) {
        RewriteWaveClasses(sp, map);
        if (g_cfg.models) SetupLastStand(sp, map, rng);
        return;
    }

    if (TierKey(map, mode, bb, "Class", buf, sizeof(buf))) {
        int cls = ParseClass(buf);
        if (cls >= 0) {
            sp[SP_NPCClass] = (BYTE)cls;
            Log("  class -> %s", kClassNames[cls]);
        }
    }
    if (g_cfg.models && TierKey(map, mode, bb, "Presets", buf, sizeof(buf))) {
        void* objs[kMaxPresets];
        int n = ResolveList(buf, objs, 0);
        if (n > 0) {
            if (g_cfg.shuffle) Shuffle(objs, n, rng);
            I32(sp, SP_Presets + 4) = 0;
            for (int i = 0; i < n; ++i) ArrayAdd(sp + SP_Presets, objs[i]);
            I32(sp, SP_LastMesh) = (int)(Rand(rng) % (DWORD)n);
            Log("  presets -> %d (%s)", n, buf);
        } else {
            Log("  presets: nothing resolved from '%s'; vanilla kept", buf);
        }
    }
    if (sv->voice >= 0) Log("  voice -> %s", VoiceLabel(sv->voice));
}

void OnSpawnerInit(BYTE* sp) {
    if (!g_cfg.enabled) return;
    Kind kind = KindOf(sp);
    if (kind == K_Other) return;
    BYTE* li = reinterpret_cast<GetLevelInfoFn>(FN_GetLevelInfo)();
    if (g_tableWatch.Changed(li, li ? *reinterpret_cast<float*>(li + LI_TimeSeconds) : 0.0f)) ForgetSpawnerTables();

    SpawnerVoice* sv = VoiceSlot(sp, true);
    sv->sp = sp;
    sv->voice = -1;
    memset(sv->map, -1, sizeof(sv->map));
    if (kind == K_LastStand) {
        LSInfo* l = LSSlot(sp, false);
        if (l) memset(l, 0, sizeof(*l));
    }
    if (kind == K_Story) return;

    bool reinit = false;
    Snap* snap = SnapFor(sp, kind, li, &reinit);
    if (reinit) Log("Spawner %p re-initialised (checkpoint reload): map class / presets / waves put back first", sp);
    if (g_cfg.models || g_cfg.voices || g_cfg.weapons) Customize(sp, kind, sv);
    RecordWritten(snap, sp, kind);
}

void OnSpawned(BYTE* sp, BYTE* pawn) {
    if (!g_cfg.enabled || !g_cfg.voices || KindOf(sp) == K_Other) return;
    SpawnerVoice* sv = VoiceSlot(sp, false);
    if (!sv) return;
    int v = sv->voice;
    BYTE cls = sp[SP_NPCClass];
    if (v < 0 && cls < 15) v = sv->map[cls];
    if (v < 0) return;
    BYTE* ctrl = PTR(pawn, PAWN_Controller);
    if (!ctrl) ctrl = PTR(pawn, PAWN_Controller2);
    if (!ctrl || PTR(ctrl, CTRL_Pawn) != pawn) {
        Log("Spawned pawn %p has no matching controller; voice left alone", pawn);
        return;
    }
    if (g_cfg.logSpawns)
        Log("Spawned %p (class %u): bark %u alt %u pawn %u -> %s", pawn, cls, ctrl[CTRL_Bark], ctrl[CTRL_AltBark],
            pawn[PAWN_Bark], VoiceLabel(v));
    ctrl[CTRL_Bark] = (BYTE)v;
    ctrl[CTRL_AltBark] = 0;
    pawn[PAWN_Bark] = (BYTE)v;
}

// Weighted pick over the current wave's meshes (as 0x6C4569 does), with the map's set swaps applied.
void* LastStandPick(BYTE* sp) {
    LSInfo* info = LSSlot(sp, false);
    if (!info || info->nSwaps == 0) return nullptr;
    BYTE* mgr = PTR(sp, SP_SpawnMgr);
    if (!mgr || I32(sp, SP_Presets + 4) == 0) return nullptr;
    int w = I32(sp, LS_WaveID), nw = I32(sp, LS_Waves + 4);
    BYTE* waves = PTR(sp, LS_Waves);
    if (!waves || w < 0 || w >= nw) return nullptr;
    BYTE* wave = waves + w * WAVE_Size;
    BYTE* ents = PTR(wave, WAVE_Meshes);
    int ne = I32(wave, WAVE_Meshes + 4);
    if (!ents || ne <= 0) return nullptr;
    float total = 0;
    for (int i = 0; i < ne; ++i) {
        float f = *reinterpret_cast<float*>(ents + i * MESH_Size + MESH_Weight);
        if (f > 0) total += f;
    }
    if (total <= 0) return nullptr;
    float r = RandF(info->rng) * total, acc = 0;
    BYTE* e = ents + (ne - 1) * MESH_Size;
    for (int i = 0; i < ne; ++i) {
        float f = *reinterpret_cast<float*>(ents + i * MESH_Size + MESH_Weight);
        if (f <= 0) continue;
        acc += f;
        if (r < acc) {
            e = ents + i * MESH_Size;
            break;
        }
    }
    const char* name = *reinterpret_cast<const char**>(e);
    int len = I32(e, 4);
    if (!name || len <= 1) return nullptr;
    char set[96];
    int k = 0;
    while (k < (int)sizeof(set) - 1 && name[k] && name[k] != '.') {
        set[k] = name[k];
        ++k;
    }
    set[k] = 0;
    void* preset = nullptr;
    for (int i = 0; i < info->nSwaps; ++i) {
        if (_stricmp(info->swaps[i].from, set) == 0) {
            preset = info->swaps[i].objs[Rand(info->rng) % (DWORD)info->swaps[i].n];
            break;
        }
    }
    if (!preset) preset = FindPreset(name);  // unswapped entry: the wave's own preset
    if (!preset) return nullptr;
    return reinterpret_cast<LookupFn>(FN_SpawnMgrLookup)(mgr, nullptr, *reinterpret_cast<DWORD*>(static_cast<BYTE*>(preset) + OBJ_Name));
}

// Bank loader, Deniable Ops only. Returns 1 when it handled the mode-specific banks.
int __cdecl BankHook(BYTE* bm) {
    __try {
        if (!g_cfg.enabled || g_cfg.nBanks == 0) return 0;
        BYTE* li = PTR(bm, BM_LevelInfo);
        BYTE* gi = li ? PTR(li, LI_GameInfo) : nullptr;
        if (!gi) return 0;
        int mode = gi[GI_Mode];
        if (!IsDeniableOps(mode)) return 0;
        BYTE* list = PTR(bm, BM_List);
        int n = I32(bm, BM_List + 4);
        char done[128] = "";
        for (int i = 0; i < g_cfg.nBanks; ++i) {
            int id = g_cfg.banks[i].id;
            bool byList = false;
            if (id == 14 || id == 17 || id == 18 || id == 19)  // the level-list loop loads these four
                for (int j = 0; list && j < n && j < 64; ++j) byList |= list[j] == id;
            if (byList) continue;
            LoadBank(g_cfg.banks[i].path);
            strcat_s(done, " ");
            strcat_s(done, g_cfg.banks[i].path + 6);
        }
        Log("Bark banks (%s):%s", ModeName(mode), done[0] ? done : " none needed");
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("Bark bank load faulted; vanilla banks follow");
        return 0;
    }
}

__declspec(naked) void Hook_BankMode() {
    __asm {
        pushad
        push ecx
        call BankHook
        add esp, 4
        test eax, eax
        popad
        jnz handled
        mov eax, [ecx + 0x2C]
        mov eax, [eax + 0x7FC]
        push RET_BankMode
        ret
    handled:
        xor ebx, ebx
        push RET_BankDone
        ret
    }
}

// ---------------------------------------------------------------------------------------------
// Solo bark filter
//   The Russian bark lines were recorded for two-player co-op: many say "them", "both of them",
//   "the other one", "he's got a partner"... With KeepNativeVoicesInSolo they now play in solo too.
//   [SoloExcludeBarks] lists those variations (by sound name). In a solo match, the bark manager's
//   play slot (vtable +0xD8, 0x6C1B11) is wrapped: before vanilla takes the person's next variation
//   (round robin, record +8), the index is moved past excluded ones; if every variation of that
//   state is excluded, the bark is refused (as if its Delay had not elapsed).
//
//   int __thiscall Play(barkMgr, state, personRec, pawn, a4, a5), ret 0x14
//   personRec (0x24 bytes): +0x08 next variation index, +0x14 variation array (0x0C each:
//   +0 USound*, +4 alternate USound* (radio copy), +8 play count), +0x18 variation count.
// ---------------------------------------------------------------------------------------------
const DWORD VT_BarkManager = scc::VA(0x01063F54, 0x01063FBC);
constexpr DWORD SLOT_BarkPlay = 0xD8;
const DWORD FN_BarkPlay = scc::VA(0x006C1B11, 0x006C1EC6);
const DWORD FN_NameStr = scc::VA(0x0045BBCC, 0x0045C373);    // const char* __thiscall(nameTable, int index)
const DWORD VA_NameTable = scc::VA(0x014180B0, 0x01419170);  // ecx for FN_NameStr
constexpr DWORD ENG_IsCoopLevel = 0xD4;
constexpr DWORD GI_PlayerCount = 0x3C4;     // pPlayerList.Num
constexpr DWORD PREC_Next = 0x08;
constexpr DWORD PREC_Vars = 0x14;
constexpr DWORD PREC_Count = 0x18;
constexpr DWORD VAR_Size = 0x0C;

const Sig kBarkFilterSigs[] = {
    {FN_BarkPlay, "55 8B EC 83 EC 44 53 56 8B 75 08 8B 46 2C 3B 46 1C", "bark play"},
    {scc::VA(0x006C1BBC, 0x006C1F71), "8B 45 0C 83 78 18 00", "bark play: person record +0x18 count"},
    {scc::VA(0x006C1C5B, 0x006C2010), "8B 4D 0C 8B 41 08 89 83 E4 00 00 00 8B 51 14 89 45 C4 6B C0 0C", "bark play: +0x08 index / +0x14 variations"},
    {scc::VA(0x006C1D27, 0x006C20DC), "C2 14 00", "bark play: ret 14h"},
    {FN_NameStr, "55 8B EC 56 8B F1 EB 08 6A 00 FF 15 2C 93 F2 00", "FName -> string"},
    {FN_GetEngine, "83 3D 78 21 3A 01 00 75 09", "GetEngine", "83 3D 38 32 3A 01 00 75 09"},
};

// Excluded sound names: one block holding a sorted array of lowercase strings (binary search) and
// the strings themselves. A reload builds a new block and swaps the pointer, so a bark playing at
// the same time keeps reading the old one; the old block is freed on the reload after that.
struct ExclTable {
    int n;
    char* names[1];  // n entries, then the string data
};
ExclTable* volatile g_excl = nullptr;
ExclTable* g_exclRetired = nullptr;
bool g_filterLog = false;

int CmpStr(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

int ExclCount() {
    const ExclTable* t = g_excl;
    return t ? t->n : 0;
}

// Name part of one [SoloExcludeBarks] line into out (empty for a blank / comment line).
void ExclName(const char* p, char* out, size_t size) {
    char line[160];
    strncpy_s(line, p, _TRUNCATE);
    char* eq = strchr(line, '=');
    if (eq) *eq = 0;
    char* sc = strchr(line, ';');
    if (sc) *sc = 0;
    Trim(line);
    const char* name = strrchr(line, '.') ? strrchr(line, '.') + 1 : line;  // allow "DareStudio.X"
    strncpy_s(out, size, name, _TRUNCATE);
    _strlwr_s(out, size);
}

void LoadSoloExcludes() {
    // GetPrivateProfileSection returns every line of the section ("key=value" or bare names), NUL-separated.
    DWORD cap = 1 << 18;
    char* buf = static_cast<char*>(malloc(cap));
    if (!buf) return;
    DWORD n = GetPrivateProfileSectionA("SoloExcludeBarks", buf, cap, g_ini);
    int count = 0;
    size_t bytes = 0;
    char name[160];
    for (char* p = buf; p < buf + n && *p; p += strlen(p) + 1) {
        ExclName(p, name, sizeof(name));
        if (!name[0]) continue;
        ++count;
        bytes += strlen(name) + 1;
    }
    size_t head = sizeof(ExclTable) + (count ? count - 1 : 0) * sizeof(char*);
    ExclTable* t = static_cast<ExclTable*>(malloc(head + bytes));
    if (t) {
        t->n = 0;
        char* str = reinterpret_cast<char*>(t) + head;
        for (char* p = buf; p < buf + n && *p && t->n < count; p += strlen(p) + 1) {
            ExclName(p, name, sizeof(name));
            if (!name[0]) continue;
            size_t len = strlen(name) + 1;
            memcpy(str, name, len);
            t->names[t->n++] = str;
            str += len;
        }
        if (t->n) qsort(t->names, t->n, sizeof(char*), CmpStr);
        ExclTable* old = static_cast<ExclTable*>(InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&g_excl), t));
        free(g_exclRetired);
        g_exclRetired = old;
    }
    free(buf);
}

bool IsExcludedName(const ExclTable* t, const char* name) {
    if (!t || !t->n || !name || !*name) return false;
    char low[160];
    strncpy_s(low, name, _TRUNCATE);
    _strlwr_s(low);
    const char* key = low;
    return bsearch(&key, t->names, t->n, sizeof(char*), CmpStr) != nullptr;
}

using NameStrFn = const char*(__fastcall*)(void* table, void* edx, int index);
const char* SoundName(void* snd, char* out, size_t n) {
    out[0] = 0;
    if (!snd) return out;
    DWORD fname = *reinterpret_cast<DWORD*>(static_cast<BYTE*>(snd) + OBJ_Name);
    const char* s = reinterpret_cast<NameStrFn>(FN_NameStr)(*reinterpret_cast<void**>(VA_NameTable), nullptr,
                                                           (int)(fname & 0x7FFFF));
    DWORD num = fname >> 19;
    if (num) snprintf(out, n, "%s_%lu", s ? s : "", num - 1);
    else strncpy_s(out, n, s ? s : "", _TRUNCATE);
    return out;
}

// The object's name without its instance number ("GI_Gun_Pistol_P228" for GI_Gun_Pistol_P228_5).
const char* BaseName(void* obj, char* out, size_t n) {
    DWORD fname = *reinterpret_cast<DWORD*>(static_cast<BYTE*>(obj) + OBJ_Name);
    const char* s = reinterpret_cast<NameStrFn>(FN_NameStr)(*reinterpret_cast<void**>(VA_NameTable), nullptr,
                                                           (int)(fname & 0x7FFFF));
    strncpy_s(out, n, s ? s : "", _TRUNCATE);
    return out;
}

// Solo = co-op level with one player, in a Deniable Ops mode.
bool SoloDeniableOps(BYTE* mgr) {
    BYTE* eng = reinterpret_cast<BYTE* (*)()>(FN_GetEngine)();
    if (!eng || !I32(eng, ENG_IsCoopLevel)) return false;
    BYTE* li = PTR(mgr, BM_LevelInfo);
    BYTE* gi = li ? PTR(li, LI_GameInfo) : nullptr;
    return gi && IsDeniableOps(gi[GI_Mode]) && I32(gi, GI_PlayerCount) == 1;
}

// Returns false when the bark must be refused (every variation excluded).
bool FilterVariation(BYTE* mgr, BYTE* rec, BYTE* pawn) {
    const ExclTable* excl = g_excl;  // read once: a reload may swap in a new table
    if (!excl || !excl->n || !rec || !pawn) return true;
    BYTE cls = pawn[PAWN_Bark];
    if (cls != 15 && cls != 16) return true;  // RussianSoldier / RussianThug
    if (!SoloDeniableOps(mgr)) return true;
    int n = I32(rec, PREC_Count);
    BYTE* vars = PTR(rec, PREC_Vars);
    if (n <= 0 || !vars) return true;
    int start = I32(rec, PREC_Next);
    if (start < 0 || start >= n) start = 0;
    char name[160];
    static int s_shown = 0;  // the first few resolved names go to the log, to confirm the matching works
    for (int k = 0; k < n; ++k) {
        int i = (start + k) % n;
        void* snd = *reinterpret_cast<void**>(vars + i * VAR_Size);
        SoundName(snd, name, sizeof(name));
        if (s_shown < 5 && k == 0) {
            ++s_shown;
            Log("Solo bark filter: next line '%s' (%s)", name, IsExcludedName(excl, name) ? "excluded" : "allowed");
        }
        if (!IsExcludedName(excl, name)) {
            if (g_filterLog && k) Log("Solo bark: skipped %d excluded line(s), playing %s", k, name);
            I32(rec, PREC_Next) = i;
            return true;
        }
    }
    if (g_filterLog) Log("Solo bark refused: all %d lines excluded (e.g. %s)", n, name);
    return false;
}

using BarkPlayFn = int(__fastcall*)(BYTE* mgr, void* edx, BYTE* state, BYTE* rec, BYTE* pawn, DWORD a4, DWORD a5);

int __fastcall Hook_BarkPlay(BYTE* mgr, void* edx, BYTE* state, BYTE* rec, BYTE* pawn, DWORD a4, DWORD a5) {
    bool ok = true;
    __try {
        if (g_cfg.soloBarkFilter) ok = FilterVariation(mgr, rec, pawn);  // off only after a reload
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = true;
    }
    if (!ok) return 0;
    return reinterpret_cast<BarkPlayFn>(FN_BarkPlay)(mgr, edx, state, rec, pawn, a4, a5);
}

bool g_barkHooked = false;

void InstallSoloBarkFilter() {
    LoadSoloExcludes();
    if (g_barkHooked) {
        Log("Solo bark filter: %d excluded Russian lines", ExclCount());
        return;
    }
    if (!ExclCount()) {
        Log("Solo bark filter: [SoloExcludeBarks] is empty");
        return;
    }
    if (!CheckAll(kBarkFilterSigs, _countof(kBarkFilterSigs), "SoloBarkFilter")) return;
    if (*reinterpret_cast<DWORD*>(VT_BarkManager + SLOT_BarkPlay) != FN_BarkPlay) {
        Log("Bark manager +0xD8 holds %08lX, expected %08lX: SoloBarkFilter disabled",
            *reinterpret_cast<DWORD*>(VT_BarkManager + SLOT_BarkPlay), FN_BarkPlay);
        return;
    }
    DWORD* slot = reinterpret_cast<DWORD*>(VT_BarkManager + SLOT_BarkPlay);
    DWORD old;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return;
    *slot = reinterpret_cast<DWORD>(&Hook_BarkPlay);
    VirtualProtect(slot, 4, old, &old);
    g_barkHooked = true;
    Log("Solo bark filter installed (%d excluded Russian lines)", ExclCount());
}

// ---------------------------------------------------------------------------------------------
// Function hooks
// ---------------------------------------------------------------------------------------------
using SpawnerInitFn = void(__fastcall*)(BYTE* sp, void*);
using SpawnFn = BYTE*(__fastcall*)(BYTE* sp, void*, void* point);
using PickFn = void*(__fastcall*)(BYTE* sp, void*, void* point);
SpawnerInitFn g_origInit;
SpawnFn g_origSpawn;
PickFn g_origPick;

void __fastcall Hook_SpawnerInit(BYTE* sp, void* edx) {
    __try {
        OnSpawnerInit(sp);  // with Models and Voices off it only puts the map's values back
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("Spawner %p: override faulted, rest left vanilla", sp);
    }
    g_origInit(sp, edx);
}

BYTE* __fastcall Hook_Spawn(BYTE* sp, void* edx, void* point) {
    BYTE* pawn = g_origSpawn(sp, edx, point);
    if (pawn) {
        __try {
            OnSpawned(sp, pawn);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log("Voice override faulted for pawn %p", pawn);
        }
    }
    return pawn;
}

void* __fastcall Hook_LSPick(BYTE* sp, void* edx, void* point) {
    void* r = nullptr;
    if (g_cfg.enabled && g_cfg.models && g_cfg.lastStand) {  // the settings SetupLastStand needs
        __try {
            r = LastStandPick(sp);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            r = nullptr;
        }
    }
    return r ? r : g_origPick(sp, edx, point);
}

bool HookEntry(DWORD target, size_t n, void* repl, void** orig) {
    void* t = MakeTrampoline(target, n);
    if (!t) return false;
    *orig = t;
    return WriteJmp(target, repl, n);
}

bool VtHolds(DWORD vt, DWORD slot, DWORD fn) { return *reinterpret_cast<DWORD*>(vt + slot) == fn; }

// Every texture in a map's .ass carries a game-mode mask (AvailabilityFlags). l3d::AssetPack::LoadMips
// (Lead3DEngine +0x12798) only creates the ones matching l3d::SetCurrentGameMode, so presets the level
// uses in other modes only (Story bodyguards, Last Stand vice cops, ...) render black in Hunter.
// Dropping the "je skip" after the mask test creates all of them: about 15-30 MB more per map.
void PatchModeTextures() {
    HMODULE l3d = GetModuleHandleA("Lead3DEngine.dll");
    if (!l3d) {
        Log("Lead3DEngine.dll not loaded: BuildAllModeTextures disabled");
        return;
    }
    const DWORD sig = reinterpret_cast<DWORD>(l3d) + 0x127F1;
    if (!CheckBytes(sig, "8B 46 10 8D 7E 04 81 3F AD 08 86 B0 89 45 F0 74 11 68 ?? ?? ?? ?? 8D 4D F0 E8 ?? ?? ?? ?? 84 C0 74 65")) {
        Log("Signature mismatch at Lead3DEngine+127F1 (AssetPack::LoadMips mode test): BuildAllModeTextures disabled");
        return;
    }
    const BYTE nops[2] = {0x90, 0x90};
    Log(WriteCode(sig + 0x20, nops, 2) ? "Texture packs: textures of every game mode created" : "Mode texture patch failed");
}

// Startup checks passed, and the hooks / patches written so far (a reload adds the ones new settings need;
// each is written at most once and checks the settings when it runs).
bool g_installed = false;
bool g_altPatched = false;
int g_altSig = 0;  // 0 not checked, 1 ok, -1 mismatch
bool g_bankTried = false, g_initTried = false, g_spawnTried = false, g_lsTried = false;
bool g_initHooked = false;

// KeepNativeVoicesInSolo: the jne at SITE_AltBark (0x75) becomes jmp (0xEB). Read when an enemy's bark
// type is set.
void ApplyAltBark() {
    if (g_cfg.keepNativeVoices == g_altPatched || g_altSig < 0) return;
    if (g_altSig == 0) {
        g_altSig = CheckBytes(kAltSig.va, SigHex(kAltSig)) ? 1 : -1;
        if (g_altSig < 0) {
            Log("Signature mismatch at %08lX (%s): KeepNativeVoicesInSolo disabled", kAltSig.va, kAltSig.what);
            return;
        }
    }
    const BYTE op = g_cfg.keepNativeVoices ? 0xEB : 0x75;
    if (WriteCode(SITE_AltBark, &op, 1)) {
        g_altPatched = g_cfg.keepNativeVoices;
        Log(g_altPatched ? "Solo alternate (English) barks disabled" : "Solo alternate (English) barks restored");
    } else {
        Log("Alt bark patch failed");
    }
}

void InstallHooks() {
    if (g_cfg.soloBarkFilter && !g_barkHooked) InstallSoloBarkFilter();
    if (g_cfg.nBanks > 0 && !g_bankTried) {
        g_bankTried = true;
        if (CheckAll(kBankSigs, _countof(kBankSigs), "LoadBarkBanks"))
            Log(WriteJmp(SITE_BankMode, reinterpret_cast<void*>(&Hook_BankMode), 9) ? "Bark bank hook installed (%d banks)"
                                                                                   : "Bark bank hook failed",
                g_cfg.nBanks);
    }
    if (!(g_cfg.models || g_cfg.voices || g_cfg.weapons)) return;
    if (!g_initTried) {
        g_initTried = true;
        if (CheckAll(kModelSigs, _countof(kModelSigs), "spawner overrides")) {
            g_initHooked = true;  // as at startup before: the spawn / Last Stand hooks only need these signatures
            Log(HookEntry(FN_SpawnerInit, 5, reinterpret_cast<void*>(&Hook_SpawnerInit),
                          reinterpret_cast<void**>(&g_origInit))
                    ? "Spawner init hook installed"
                    : "Spawner init hook failed");
        }
    }
    if (!g_initHooked) return;
    if (g_cfg.voices && !g_spawnTried) {
        g_spawnTried = true;
        if (CheckAll(kVoiceSigs, _countof(kVoiceSigs), "voices"))
            Log(HookEntry(FN_Spawn, 6, reinterpret_cast<void*>(&Hook_Spawn), reinterpret_cast<void**>(&g_origSpawn))
                    ? "Spawn hook installed"
                    : "Spawn hook failed");
    }
    if (g_cfg.models && g_cfg.lastStand && !g_lsTried) {
        g_lsTried = true;
        if (CheckAll(kLastStandSigs, _countof(kLastStandSigs), "Last Stand swaps"))
            Log(HookEntry(FN_LSPickMesh, 5, reinterpret_cast<void*>(&Hook_LSPick), reinterpret_cast<void**>(&g_origPick))
                    ? "Last Stand mesh hook installed"
                    : "Last Stand mesh hook failed");
    }
}

// scc::InstallLevelGen() only knows the retail LoadMap call (0x7A186A -> 0x795364). The Ubisoft Connect
// LoadMap makes the same call at 0x7A1D92 (-> 0x7955A6, thiscall(engine, float), ret 4). Same shared
// counter, flag and stub, so whichever mod comes first hooks the site once.
bool InstallLevelGenAnyBuild() {
    if (scc::GameBuild() != scc::BUILD_UBI2015) return scc::InstallLevelGen();
    scc::LevelShared* s = scc::LevelBlock();
    if (!s) return false;
    if (s->hooked) return true;
    scc::PatchLock lock;
    if (s->hooked) return true;
    if (!CheckBytes(0x007955A6, "83 3D ?? ?? ?? ?? 00 75 25 F3 0F 10 44 24 04")) return false;
    int r = scc::ChainCall5(0x007A1D92, 0x007955A6, reinterpret_cast<void*>(&scc::LevelLoadStub), &scc::g_levelNext);
    if (r > 0) s->hooked = 1;
    return r > 0;
}

void Install() {
    const int build = scc::GameBuild();
    Log("Game build: %s", scc::BuildName(build));
    if (build == scc::BUILD_UNKNOWN) {
        Log("Conviction_game.exe is not retail 1.04 or Ubisoft Connect 2015; disabled");
        return;
    }
    if (GetModuleHandleA(nullptr) != reinterpret_cast<HMODULE>(0x400000)) {
        Log("Unexpected image base; disabled");
        return;
    }
    if (g_cfg.allModeTextures) PatchModeTextures();
    if (!CheckAll(kCoreSigs, _countof(kCoreSigs), "everything")) return;
    if (!InstallLevelGenAnyBuild()) Log("Map load counter not available: re-inits are told apart by level and fields only");
    g_sessionOk = CheckAll(kSessionSigs, _countof(kSessionSigs), "map name from session (file fallback only)");
    g_nameOk = CheckBytes(FN_NameStr, "55 8B EC 56 8B F1 EB 08 6A 00 FF 15 2C 93 F2 00");
    if (!g_nameOk) Log("Signature mismatch at %08lX (FName -> string): spawner seeds use map / mode / tier only", FN_NameStr);
    g_weaponsOk = g_nameOk && CheckAll(kWeaponSigs, _countof(kWeaponSigs), "weapons");
    bool vtOk = VtHolds(VT_HunterSpawner, 0x168, FN_SpawnerInit) && VtHolds(VT_FaceoffSpawner, 0x168, FN_SpawnerInit) &&
                VtHolds(VT_MultiBBHunterSpawner, 0x168, FN_SpawnerInit) && VtHolds(VT_CoopSpawner, 0x168, FN_SpawnerInit) &&
                VtHolds(VT_LastStandSpawner, 0x168, FN_LSInit) && VtHolds(VT_LastStandSpawner, 0x4B0, FN_LSPickMesh) &&
                VtHolds(VT_HunterSpawner, 0x4B0, FN_CoopPickMesh) && VtHolds(VT_HunterSpawner, 0x4AC, FN_Spawn) &&
                // Last Stand init calls FN_SpawnerInit
                CheckBytes(scc::VA(0x006C4AAB, 0x006C4E60), build == scc::BUILD_UBI2015 ? "E8 F7 B2 FE FF" : "E8 08 B4 FE FF");
    if (!vtOk) {
        Log("Spawner vtables differ from the expected build; disabled");
        return;
    }

    g_installed = true;
    ApplyAltBark();
    if (g_cfg.parseFamilies) {
        if (CheckBytes(kFamilySig.va, SigHex(kFamilySig))) {
            // lea eax,[ecx-0Eh]; cmp eax,5; jbe 0x6C3433 (coop-level check); jmp 0x6C3471; nop; nop
            const BYTE code[12] = {0x8D, 0x41, 0xF2, 0x83, 0xF8, 0x05, 0x76, 0xE4, 0xEB, 0x20, 0x90, 0x90};
            Log(WriteCode(SITE_BarkFamily, code, sizeof(code)) ? "barks.xml: ArabicSoldier..USThug families kept on coop levels"
                                                                 : "Bark family patch failed");
        } else {
            Log("Signature mismatch at %08lX (%s): ParseExtraBarkFamilies disabled", kFamilySig.va, kFamilySig.what);
        }
    }
    g_filterLog = g_cfg.logBarkFilter;
    InstallHooks();
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        InitializeCriticalSection(&g_logLock);
        InitializeCriticalSection(&g_mapLock);
        GetModuleFileNameA(mod, g_dir, MAX_PATH);
        char* s = strrchr(g_dir, '\\');
        if (s) *s = 0;
        LoadConfig();
        if (g_cfg.log) {
            g_log = OpenLog(g_dir, "ConvictionDeniableOpsNPCs");
        }
        g_soloSalt = GetTickCount() ^ (GetCurrentProcessId() << 16);  // solo only (SpawnerSeed)
        Log("ConvictionDeniableOpsNPCs loaded (enabled=%d)", g_cfg.enabled);
        if (g_cfg.enabled) {
            Install();
            if (scc::GameBuild() != scc::BUILD_UNKNOWN) InstallFileHooks();
        }
    }
    return TRUE;
}

// Re-reads this mod's INI and applies every setting that can change while the game runs.
// Called by Conviction.Sync on the game thread, outside a running co-op match. Returns 1.
// Spawner, voice, bank and bark-filter settings (and the per-map sections) are read when a level's spawners
// init / enemies spawn / banks load / a bark plays, so they apply from the next map or checkpoint reload. Enabled,
// ParseExtraBarkFamilies and BuildAllModeTextures stay as they were at startup (restart).
extern "C" __declspec(dllexport) int __cdecl ConvictionReload() {
    if (!g_dir[0]) return 1;
    Config old = g_cfg;
    LoadConfig();
    g_cfg.enabled = old.enabled;
    g_cfg.parseFamilies = old.parseFamilies;
    g_cfg.allModeTextures = old.allModeTextures;
    g_filterLog = g_cfg.logBarkFilter;
    Log("Settings reloaded (Conviction.Sync): enabled=%d KeepNativeVoicesInSolo=%d SoloBarkFilter=%d Models=%d "
        "LastStandSwaps=%d Voices=%d Weapons=%d ShufflePresets=%d banks=%d",
        g_cfg.enabled, g_cfg.keepNativeVoices, g_cfg.soloBarkFilter, g_cfg.models, g_cfg.lastStand, g_cfg.voices,
        g_cfg.weapons, g_cfg.shuffle, g_cfg.nBanks);
    if (g_installed && g_cfg.enabled) {
        ApplyAltBark();
        if (g_barkHooked) LoadSoloExcludes();  // the [SoloExcludeBarks] list may have changed
        InstallHooks();
    }
    return 1;
}
