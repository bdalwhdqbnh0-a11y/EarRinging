// GunHeat Android - the weapon heats up while the player shoots; a hot weapon smokes more, and keeps smoking for a while after the last shot.
// It uses the game's own muzzle smoke ("gunsmoke"): Fx_c::TriggerGunshot is called again with the flash switched off, which creates only the smoke.
#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>

#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <string>

MYMODCFG(net.gunheat.mod, GunHeat Android, 0.1.0, Custom)

#define TAG "GunHeat"
static FILE* g_Log = nullptr;
static void LogF(const char* lvl, const char* fmt, ...)
{
    char buf[500];
    va_list a; va_start(a, fmt); vsnprintf(buf, sizeof(buf), fmt, a); va_end(a);
    __android_log_print(ANDROID_LOG_INFO, TAG, "%s", buf);
    if (g_Log) { fprintf(g_Log, "[%s] %s\n", lvl, buf); fflush(g_Log); }
}
#define LOGI(...) LogF("I", __VA_ARGS__)
#define LOGE(...) LogF("E", __VA_ARGS__)

extern "C" __attribute__((visibility("default"))) void OnModLoad();
static std::string g_Dir;

static std::string GetPackageName()
{
    char buf[256] = {0};
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd >= 0) { read(fd, buf, sizeof(buf) - 1); close(fd); }
    return buf[0] ? std::string(buf) : std::string("com.rockstargames.gtasa");
}
static std::string DetectDir()
{
    std::string unprotected = "/storage/emulated/0/Android_unprotected/data/" + GetPackageName();
    if (access(unprotected.c_str(), W_OK) == 0) return unprotected + "/GunHeat/";
    Dl_info info;
    if (dladdr((void*)&OnModLoad, &info) && info.dli_fname)
    {
        std::string p = info.dli_fname;
        size_t pos = p.rfind("/mods");
        if (pos != std::string::npos) return p.substr(0, pos) + "/GunHeat/";
    }
    return "/storage/emulated/0/Android/data/" + GetPackageName() + "/files/GunHeat/";
}

static uintptr_t ResolveExact(const char* name)
{
    struct Ctx { std::string path; uintptr_t bias = 0; } ctx;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* data) -> int {
        Ctx* c = (Ctx*)data;
        if (info->dlpi_name && strstr(info->dlpi_name, "libGTASA.so"))
        { c->path = info->dlpi_name; c->bias = info->dlpi_addr; return 1; }
        return 0;
    }, &ctx);
    if (ctx.path.empty()) return 0;
    int fd = open(ctx.path.c_str(), O_RDONLY);
    if (fd < 0) return 0;
    struct stat st; fstat(fd, &st);
    void* map = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return 0;
    uintptr_t result = 0;
    const Elf64_Ehdr* eh = (const Elf64_Ehdr*)map;
    const Elf64_Shdr* sh = (const Elf64_Shdr*)((const char*)map + eh->e_shoff);
    for (int i = 0; i < eh->e_shnum && !result; ++i)
    {
        if (sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM) continue;
        const Elf64_Sym* syms = (const Elf64_Sym*)((const char*)map + sh[i].sh_offset);
        size_t n = sh[i].sh_size / sizeof(Elf64_Sym);
        const char* strs = (const char*)map + sh[sh[i].sh_link].sh_offset;
        for (size_t k = 0; k < n; ++k)
            if (syms[k].st_value && strcmp(strs + syms[k].st_name, name) == 0)
            { result = ctx.bias + syms[k].st_value; break; }
    }
    munmap(map, st.st_size);
    return result;
}
template <class T> static bool Install(const char* sym, void* hook, T* orig)
{
    uintptr_t a = ResolveExact(sym);
    if (!a) { LOGE("symbol not found: %s", sym); return false; }
    aml->Hook((void*)a, hook, (void**)orig);
    LOGI("hooked %s at %p", sym, (void*)a);
    return true;
}

// ---------------------------------------------------------------- settings (GunHeat.ini)
static int   g_Enabled = 1, g_MaxPuffs = 3, g_LingerMs = 8000, g_PuffMs = 350, g_Sparks = 6;
static float g_SparkForce = 1.0f, g_SparkLife = 1.0f;
static float g_PerShot = 0.04f, g_MinHeat = 0.30f, g_Cool = 0.10f;

static int ParseKV(const char* line, std::string& k, std::string& v)
{
    while (*line == ' ' || *line == '\t') ++line;
    if (*line == ';' || *line == '[' || *line == '#' || !*line || *line == '\n' || *line == '\r') return 0;
    const char* eq = strchr(line, '='); if (!eq) return 0;
    k.assign(line, eq - line); v.assign(eq + 1);
    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
    while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
    while (!v.empty() && (v[0] == ' ' || v[0] == '\t')) v.erase(0, 1);
    return 1;
}
static void WriteIni(FILE* f)
{
    fprintf(f, "; GunHeat Android settings\n[Settings]\nEnabled=1\n"
               "; heat added by each shot (0.04 = full heat after about 25 shots)\nHeatPerShot=0.04\n"
               "; above this heat (0-1) the weapon smokes more\nMinHeat=0.30\n"
               "; heat lost per second when you stop shooting\nCoolPerSecond=0.10\n"
               "; extra smoke puffs per shot at full heat (0-8)\nMaxExtraPuffs=3\n"
               "; seconds the hot weapon keeps smoking after the last shot\nLingerSeconds=8\n"
               "; sparks at the muzzle on every shot (0 = off; more at high heat), their speed and their life time\nSparkCount=6\nSparkForce=1.0\nSparkLife=1.0\n"
               "; milliseconds between puffs after you stop shooting (smaller = more smoke)\nPuffEveryMs=350\n");
}
static void LoadConfig()
{
    std::string path = g_Dir + "GunHeat.ini";
    FILE* f = fopen(path.c_str(), "r");
    if (!f) { f = fopen(path.c_str(), "w"); if (f) { WriteIni(f); fclose(f); } return; }
    char line[256]; std::string k, v;
    while (fgets(line, sizeof(line), f))
    {
        if (!ParseKV(line, k, v)) continue;
        float x = (float)atof(v.c_str());
        if (k == "Enabled") g_Enabled = (int)x; else if (k == "HeatPerShot") g_PerShot = x; else if (k == "MinHeat") g_MinHeat = x;
        else if (k == "CoolPerSecond") g_Cool = x; else if (k == "MaxExtraPuffs") g_MaxPuffs = (int)x;
        else if (k == "SparkCount") g_Sparks = (int)x; else if (k == "SparkForce") g_SparkForce = x; else if (k == "SparkLife") g_SparkLife = x;
        else if (k == "LingerSeconds") g_LingerMs = (int)(x * 1000.f); else if (k == "PuffEveryMs") g_PuffMs = (int)x;
    }
    fclose(f);
    g_PerShot = std::min(std::max(g_PerShot, 0.001f), 1.0f); g_MinHeat = std::min(std::max(g_MinHeat, 0.0f), 0.95f);
    g_Cool = std::min(std::max(g_Cool, 0.0f), 5.0f); g_MaxPuffs = std::min(std::max(g_MaxPuffs, 0), 8);
    g_Sparks = std::min(std::max(g_Sparks, 0), 40); g_SparkForce = std::min(std::max(g_SparkForce, 0.05f), 10.f); g_SparkLife = std::min(std::max(g_SparkLife, 0.1f), 5.f);
    g_LingerMs = std::min(std::max(g_LingerMs, 0), 60000); g_PuffMs = std::min(std::max(g_PuffMs, 60), 5000);
}

// ---------------------------------------------------------------- game side
struct CVec { float x, y, z; };
static void (*Gunshot_orig)(void*, void*, CVec*, CVec*, bool) = nullptr;
static void (*TimerUpdate_orig)() = nullptr;
// Fx_c::AddSparks(this, CVector& pos, CVector& dir, float force, int count, CVector across, uint8 blur, float spread, float life)
static void (*g_AddSparks)(void*, CVec&, CVec&, float, int, CVec, unsigned char, float, float) = nullptr;
static int g_SparkLog = 0;
// bigger, longer smoke ("gunsmoke_hot", loaded by CombatFX from CombatFX/effects/gunsmoke_hot/); falls back to the game's own muzzle smoke
static uint8_t* g_FxMan = nullptr;
static void* (*g_CreateFx)(void*, char*, void*, void*, unsigned char) = nullptr;
static void* (*g_FindBP)(void*, char*) = nullptr;
static void (*g_PlayAndKill)(void*) = nullptr;
static int g_HotLog = 0, g_HotFallback = 0;
static bool HotPuff(const CVec& pos)
{
    if (!g_FxMan || !g_CreateFx || !g_FindBP || !g_PlayAndKill) return false;
    static char name[] = "gunsmoke_hot";
    if (!g_FindBP(g_FxMan, name)) return false;
    CVec p = pos;
    void* fx = g_CreateFx(g_FxMan, name, &p, nullptr, 0);
    if (!fx) return false;
    g_PlayAndKill(fx);
    if (g_HotLog++ < 3) LOGI("hot smoke created at %.1f %.1f %.1f", p.x, p.y, p.z);
    return true;
}
static void Sparks(void* fx, const CVec& pos, const CVec& dir, float heat)
{
    if (!g_AddSparks || g_Sparks <= 0) return;
    CVec p = pos, d = dir, zero = {0, 0, 0};
    float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (l > 0.0001f) { d.x /= l; d.y /= l; d.z /= l; } else d = CVec{0, 0, 1};
    int n = g_Sparks + (int)(heat * g_Sparks);
    g_AddSparks(fx, p, d, g_SparkForce, n, zero, 0, 0.1f, g_SparkLife);
    if (g_SparkLog++ < 3) LOGI("sparks: %d at heat %.2f", n, heat);
}
static void* (*g_FindPlayer)(int) = nullptr;
static uint32_t* g_Now = nullptr;           // CTimer::m_snTimeInMilliseconds (stops while the game is paused)

static void* g_Fx = nullptr;                // Fx_c object (first argument of TriggerGunshot)
static float g_Heat = 0.f;
static uint32_t g_LastShot = 0, g_LastPuff = 0, g_LastTick = 0;
static CVec g_Off = {0, 0, 0}, g_ShotDir = {0, 1, 0};   // muzzle position relative to the player, direction
static int g_Weapon = -1;
static int g_Shots = 0, g_Puffs = 0;

static CVec EntityPos(void* ent)
{
    uint8_t* e = (uint8_t*)ent;
    void* mat = *(void**)(e + 0x18);
    const float* p = mat ? (const float*)((uint8_t*)mat + 0x30) : (const float*)(e + 0x8);
    return CVec{ p[0], p[1], p[2] };
}
static int PlayerWeapon(void* ped)
{
    uint8_t* p = (uint8_t*)ped; int slot = *(p + 0x8dc);
    return (slot >= 0 && slot < 13) ? *(int*)(p + 0x730 + slot * 32) : -1;
}
static bool PlayerAlive(void* ped) { return ped != nullptr; }

static void Gunshot_hook(void* fx, void* ent, CVec* pos, CVec* dir, bool flash)
{
    Gunshot_orig(fx, ent, pos, dir, flash);
    if (!g_Enabled || !g_Now || !g_FindPlayer || !ent || !flash) return;
    void* pl = g_FindPlayer(0);
    if (ent != pl) return;
    g_Fx = fx;
    uint32_t now = *g_Now;
    g_Heat = std::min(1.0f, g_Heat + g_PerShot);
    g_LastShot = now; g_LastPuff = now; g_Weapon = PlayerWeapon(pl);
    CVec pp = EntityPos(pl);
    g_Off = CVec{ pos->x - pp.x, pos->y - pp.y, pos->z - pp.z }; g_ShotDir = *dir;
    ++g_Shots;
    Sparks(fx, *pos, *dir, g_Heat);
    if (g_Shots <= 3 || g_Shots % 50 == 0) LOGI("shot %d: weapon %d heat %.2f", g_Shots, g_Weapon, g_Heat);
    if (g_Heat > g_MinHeat && g_MaxPuffs > 0)
    {
        int n = (int)((g_Heat - g_MinHeat) / (1.0f - g_MinHeat) * g_MaxPuffs + 0.5f);
        for (int i = 0; i < n; ++i)
        {
            if (!HotPuff(*pos)) { if (g_HotFallback++ < 1) LOGI("gunsmoke_hot not available - using the game's smoke"); Gunshot_orig(fx, ent, pos, dir, false); }
            ++g_Puffs;
        }
    }
}

static void Tick()
{
    if (!g_Enabled || !g_Now || !g_FindPlayer) return;
    uint32_t now = *g_Now;
    if (g_LastTick == 0 || now < g_LastTick) { g_LastTick = now; return; }
    float dt = (now - g_LastTick) / 1000.f; g_LastTick = now;
    if (dt > 0.5f) dt = 0.5f;
    if (g_Heat <= 0.f) return;
    if (now - g_LastShot > 120) g_Heat = std::max(0.f, g_Heat - g_Cool * dt);
    // keep smoking after the shooting stopped
    if (g_Heat > g_MinHeat && g_Fx && (int)(now - g_LastShot) > 200 && (int)(now - g_LastShot) < g_LingerMs)
    {
        void* pl = g_FindPlayer(0);
        if (!PlayerAlive(pl) || PlayerWeapon(pl) != g_Weapon) return;
        int every = (int)(g_PuffMs * (2.0f - g_Heat));
        if ((int)(now - g_LastPuff) >= every)
        {
            g_LastPuff = now;
            CVec pp = EntityPos(pl);
            CVec pos = { pp.x + g_Off.x, pp.y + g_Off.y, pp.z + g_Off.z }, dir = g_ShotDir;
            if (!HotPuff(pos)) Gunshot_orig(g_Fx, pl, &pos, &dir, false);
            ++g_Puffs;
            if (g_Puffs <= 3) LOGI("lingering smoke puff (heat %.2f)", g_Heat);
        }
    }
}
static void TimerUpdate_hook()
{
    TimerUpdate_orig();
    Tick();
}

extern "C" __attribute__((visibility("default"))) void OnModLoad()
{
    g_Dir = DetectDir();
    mkdir(g_Dir.c_str(), 0777);
    g_Log = fopen((g_Dir + "log.txt").c_str(), "w");
    LOGI("GunHeat OnModLoad, dir=%s", g_Dir.c_str());
    LoadConfig();
    LOGI("settings: enabled=%d perShot=%.3f minHeat=%.2f cool=%.2f/s extraPuffs=%d linger=%dms puffEvery=%dms", g_Enabled, g_PerShot, g_MinHeat, g_Cool, g_MaxPuffs, g_LingerMs, g_PuffMs);
    if (!g_Enabled) return;
    *(void**)&g_FindPlayer = (void*)ResolveExact("_Z13FindPlayerPedi");
    g_Now = (uint32_t*)ResolveExact("_ZN6CTimer22m_snTimeInMillisecondsE");
    if (!g_FindPlayer || !g_Now) { LOGE("FindPlayerPed or CTimer missing: mod stopped"); return; }
    *(void**)&g_AddSparks = (void*)ResolveExact("_ZN4Fx_c9AddSparksER7CVectorS1_fiS0_hff");
    g_FxMan = (uint8_t*)ResolveExact("g_fxMan");
    *(void**)&g_CreateFx = (void*)ResolveExact("_ZN11FxManager_c14CreateFxSystemEPcP5RwV3dP11RwMatrixTagh");
    *(void**)&g_FindBP = (void*)ResolveExact("_ZN11FxManager_c14FindFxSystemBPEPc");
    *(void**)&g_PlayAndKill = (void*)ResolveExact("_ZN10FxSystem_c11PlayAndKillEv");
    LOGI("fx manager %p create %p find %p play %p", g_FxMan, (void*)g_CreateFx, (void*)g_FindBP, (void*)g_PlayAndKill);
    LOGI("AddSparks %s", g_AddSparks ? "found" : "NOT found - no sparks");
    if (!Install("_ZN4Fx_c14TriggerGunshotEP7CEntityR7CVectorS3_b", (void*)Gunshot_hook, &Gunshot_orig)) return;
    Install("_ZN6CTimer6UpdateEv", (void*)TimerUpdate_hook, &TimerUpdate_orig);
}
