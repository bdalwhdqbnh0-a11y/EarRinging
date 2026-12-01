// CombatFX Android - loads the 'Combat FX Upgrade' (WarButler) particle systems (.fxs) and their PNG textures into the game's own FX engine.
// The PC mod uses EffectLoader (DK22Pac): every models/effects/<name>/<name>.fxs is added to the loaded effects project and its PNGs to the effects TXD.
// Here the same is done at the end of FxManager_c::LoadFxProject: PNG -> RwRaster -> RwTexture (added to the effects TXD),
// then each .fxs is parsed by the game's own FxManager_c::LoadFxSystemBP (through a virtual file served by a ReadLine hook).
// Systems loaded later are put at the head of the list, so FindFxSystemBP finds them before the originals.
#include <mod/amlmod.h>
#include <mod/config.h>
#include <mod/logger.h>

#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <zlib.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <set>
#include <string>
#include <vector>

MYMODCFG(net.combatfx.mod, CombatFX Android, 0.1.0, Custom)

#define TAG "CombatFX"
static FILE* g_Log = nullptr;
static void LogF(const char* lvl, const char* fmt, ...)
{
    char buf[600];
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
    if (access(unprotected.c_str(), W_OK) == 0) return unprotected + "/CombatFX/";
    Dl_info info;
    if (dladdr((void*)&OnModLoad, &info) && info.dli_fname)
    {
        std::string p = info.dli_fname;
        size_t pos = p.rfind("/mods");
        if (pos != std::string::npos) return p.substr(0, pos) + "/CombatFX/";
    }
    return "/storage/emulated/0/Android/data/" + GetPackageName() + "/files/CombatFX/";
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

// ---------------------------------------------------------------- settings (CombatFX.ini)
static int g_Enabled = 1, g_LoadTex = 1, g_LoadSys = 1, g_Override = 1, g_MaxTex = 256, g_PoolKB = 4096, g_SwapRB = 0;
static std::string g_Skip;
static std::string g_ExpMap = "0:explosion_grenade,1:explosion_molotov,2:explosion_rocket,3:explosion_rocket,6:explosion_satchel,8:explosion_grenadelauncher";
static int g_ExpType = -1; // type of the explosion being created right now // comma separated folder-name prefixes to skip, lower case

static void WriteIni(FILE* f)
{
    fprintf(f, "; CombatFX Android settings\n[Settings]\nEnabled=1\n"
               "; 1 = load the PNG textures, 1 = load the .fxs particle systems\nLoadTextures=1\nLoadSystems=1\n"
               "; 1 = a PNG with the same name as a texture already in the game replaces it, 0 = keep the game's texture\nOverrideTextures=1\n"
               "; biggest texture side in pixels (256 default; use 128 if the game runs out of memory)\nMaxTextureSize=256\n"
               "; memory (KB) reserved for the new effects (the game has only 512 KB)\nPoolKB=4096\n"
               "; 1 = swap red and blue if the colours of the textures look wrong (orange fire looks blue)\nSwapRB=0\n"
               "; folders whose name starts with one of these are skipped, e.g. Skip=gf_,tree_hit\nSkip=\n"
               "; which effect each explosion type uses (what IMFX does on PC): type:effect,type:effect  (types: 0 grenade, 1 molotov, 2 rocket, 3 weak rocket, 4 car, 5 quick car, 6 bomb/satchel, 7 aircraft, 8 tank grenade, 9 small, 10 tiny)\n"
               "ExplosionMap=0:explosion_grenade,1:explosion_molotov,2:explosion_rocket,3:explosion_rocket,6:explosion_satchel,8:explosion_grenadelauncher\n");
}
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
static std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static void LoadConfig()
{
    std::string path = g_Dir + "CombatFX.ini";
    FILE* f = fopen(path.c_str(), "r");
    if (!f) { f = fopen(path.c_str(), "w"); if (f) { WriteIni(f); fclose(f); } return; }
    char line[512]; std::string k, v;
    while (fgets(line, sizeof(line), f))
    {
        if (!ParseKV(line, k, v)) continue;
        int i = atoi(v.c_str());
        if (k == "Enabled") g_Enabled = i; else if (k == "LoadTextures") g_LoadTex = i; else if (k == "LoadSystems") g_LoadSys = i;
        else if (k == "OverrideTextures") g_Override = i; else if (k == "MaxTextureSize") g_MaxTex = i; else if (k == "PoolKB") g_PoolKB = i;
        else if (k == "SwapRB") g_SwapRB = i; else if (k == "Skip") g_Skip = Lower(v); else if (k == "ExplosionMap") g_ExpMap = v;
    }
    fclose(f);
    if (g_MaxTex < 16) g_MaxTex = 16; if (g_MaxTex > 1024) g_MaxTex = 1024;
    if (g_PoolKB < 512) g_PoolKB = 512; if (g_PoolKB > 32768) g_PoolKB = 32768;
}
static bool Skipped(const std::string& folder)
{
    if (g_Skip.empty()) return false;
    std::string low = Lower(folder), tok; size_t p = 0;
    while (p <= g_Skip.size())
    {
        size_t q = g_Skip.find(',', p); if (q == std::string::npos) q = g_Skip.size();
        tok = g_Skip.substr(p, q - p);
        while (!tok.empty() && tok[0] == ' ') tok.erase(0, 1);
        while (!tok.empty() && tok.back() == ' ') tok.pop_back();
        if (!tok.empty() && low.compare(0, tok.size(), tok) == 0) return true;
        p = q + 1;
    }
    return false;
}

// ---------------------------------------------------------------- PNG decoder (8 bit, not interlaced; gray, rgb, palette, +alpha)
static bool ReadFile(const std::string& path, std::vector<uint8_t>& out)
{
    FILE* f = fopen(path.c_str(), "rb"); if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return false; }
    out.resize((size_t)n);
    size_t r = fread(out.data(), 1, (size_t)n, f); fclose(f);
    return r == (size_t)n;
}
static uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static int Paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}
static bool DecodePng(const std::vector<uint8_t>& d, int& W, int& H, std::vector<uint8_t>& rgba, const char** err)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (d.size() < 33 || memcmp(d.data(), sig, 8)) { *err = "not a png"; return false; }
    size_t p = 8; int bd = 0, ct = 0, il = 0; W = H = 0;
    std::vector<uint8_t> idat, plte, trns;
    while (p + 12 <= d.size())
    {
        uint32_t len = BE32(&d[p]); const uint8_t* t = &d[p + 4]; const uint8_t* body = &d[p + 8];
        if (p + 12 + (size_t)len > d.size()) break;
        if (!memcmp(t, "IHDR", 4) && len >= 13) { W = (int)BE32(body); H = (int)BE32(body + 4); bd = body[8]; ct = body[9]; il = body[12]; }
        else if (!memcmp(t, "PLTE", 4)) plte.assign(body, body + len);
        else if (!memcmp(t, "tRNS", 4)) trns.assign(body, body + len);
        else if (!memcmp(t, "IDAT", 4)) idat.insert(idat.end(), body, body + len);
        else if (!memcmp(t, "IEND", 4)) break;
        p += 12 + len;
    }
    if (W <= 0 || H <= 0 || W > 8192 || H > 8192) { *err = "bad size"; return false; }
    if (bd != 8) { *err = "bit depth is not 8"; return false; }
    if (il) { *err = "interlaced png"; return false; }
    int ch = (ct == 0) ? 1 : (ct == 2) ? 3 : (ct == 3) ? 1 : (ct == 4) ? 2 : (ct == 6) ? 4 : 0;
    if (!ch) { *err = "colour type"; return false; }
    if (ct == 3 && plte.size() < 3) { *err = "no palette"; return false; }
    size_t stride = (size_t)W * ch, rawLen = (stride + 1) * (size_t)H;
    std::vector<uint8_t> raw(rawLen);
    uLongf outLen = (uLongf)rawLen;
    int zr = uncompress(raw.data(), &outLen, idat.data(), (uLong)idat.size());
    if (zr != Z_OK || outLen != rawLen) { *err = "inflate failed"; return false; }
    std::vector<uint8_t> img(stride * (size_t)H);
    for (int y = 0; y < H; ++y)
    {
        int ft = raw[(stride + 1) * y]; const uint8_t* src = &raw[(stride + 1) * y + 1];
        uint8_t* dst = &img[stride * y]; const uint8_t* up = y ? &img[stride * (y - 1)] : nullptr;
        for (size_t x = 0; x < stride; ++x)
        {
            int a = x >= (size_t)ch ? dst[x - ch] : 0, b = up ? up[x] : 0, c = (up && x >= (size_t)ch) ? up[x - ch] : 0, v = src[x];
            switch (ft) { case 1: v += a; break; case 2: v += b; break; case 3: v += (a + b) / 2; break; case 4: v += Paeth(a, b, c); break; default: break; }
            dst[x] = (uint8_t)v;
        }
    }
    rgba.assign((size_t)W * H * 4, 255);
    for (int i = 0; i < W * H; ++i)
    {
        const uint8_t* s = &img[(size_t)i * ch]; uint8_t* o = &rgba[(size_t)i * 4];
        switch (ct)
        {
        case 0: o[0] = o[1] = o[2] = s[0]; if (trns.size() >= 2 && s[0] == trns[1]) o[3] = 0; break;
        case 2: o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; if (trns.size() >= 6 && s[0] == trns[1] && s[1] == trns[3] && s[2] == trns[5]) o[3] = 0; break;
        case 3: { int ix = s[0]; if ((size_t)ix * 3 + 2 < plte.size()) { o[0] = plte[ix * 3]; o[1] = plte[ix * 3 + 1]; o[2] = plte[ix * 3 + 2]; } o[3] = (size_t)ix < trns.size() ? trns[ix] : 255; break; }
        case 4: o[0] = o[1] = o[2] = s[0]; o[3] = s[1]; break;
        default: o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = s[3]; break;
        }
    }
    return true;
}
static int Pow2For(int v, int cap) { int p = 1; while (p < v && p < cap) p <<= 1; return p; }
// area average when shrinking, bilinear when enlarging
static void Resize(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh, int dstStride, int swapRB)
{
    float fx = (float)sw / dw, fy = (float)sh / dh;
    for (int y = 0; y < dh; ++y)
        for (int x = 0; x < dw; ++x)
        {
            float acc[4] = { 0, 0, 0, 0 }; float wsum = 0;
            if (fx <= 1.0f && fy <= 1.0f)
            {
                float sx = (x + 0.5f) * fx - 0.5f, sy = (y + 0.5f) * fy - 0.5f;
                int x0 = (int)floorf(sx), y0 = (int)floorf(sy); float tx = sx - x0, ty = sy - y0;
                for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i)
                {
                    int xx = std::min(std::max(x0 + i, 0), sw - 1), yy = std::min(std::max(y0 + j, 0), sh - 1);
                    float w = (i ? tx : 1 - tx) * (j ? ty : 1 - ty); const uint8_t* s = src + ((size_t)yy * sw + xx) * 4;
                    float a = s[3] * w; acc[0] += s[0] * a; acc[1] += s[1] * a; acc[2] += s[2] * a; acc[3] += a; wsum += w;
                }
                float A = acc[3];
                uint8_t* o = dst + (size_t)y * dstStride + (size_t)x * 4;
                float r = A > 0 ? acc[0] / A : 0, g = A > 0 ? acc[1] / A : 0, b = A > 0 ? acc[2] / A : 0;
                o[0] = (uint8_t)(swapRB ? b : r); o[1] = (uint8_t)g; o[2] = (uint8_t)(swapRB ? r : b); o[3] = (uint8_t)(wsum > 0 ? A / wsum : 0);
            }
            else
            {
                int x0 = (int)floorf(x * fx), x1 = std::max(x0 + 1, (int)ceilf((x + 1) * fx)), y0 = (int)floorf(y * fy), y1 = std::max(y0 + 1, (int)ceilf((y + 1) * fy));
                x1 = std::min(x1, sw); y1 = std::min(y1, sh); x0 = std::min(x0, sw - 1); y0 = std::min(y0, sh - 1);
                float n = 0;
                for (int yy = y0; yy < y1; ++yy) for (int xx = x0; xx < x1; ++xx)
                { const uint8_t* s = src + ((size_t)yy * sw + xx) * 4; float a = (float)s[3]; acc[0] += s[0] * a; acc[1] += s[1] * a; acc[2] += s[2] * a; acc[3] += a; n += 1; }
                uint8_t* o = dst + (size_t)y * dstStride + (size_t)x * 4; float A = acc[3];
                float r = A > 0 ? acc[0] / A : 0, g = A > 0 ? acc[1] / A : 0, b = A > 0 ? acc[2] / A : 0;
                o[0] = (uint8_t)(swapRB ? b : r); o[1] = (uint8_t)g; o[2] = (uint8_t)(swapRB ? r : b); o[3] = (uint8_t)(n > 0 ? A / n : 0);
            }
        }
}

// ---------------------------------------------------------------- game functions
static bool (*LoadFxProject_orig)(void*, char*) = nullptr;
static bool (*ReadLine_orig)(unsigned long, char*, int) = nullptr;
static void* (*g_LoadSysBP)(void*, char*, unsigned long) = nullptr;
static void* (*g_FindBP)(void*, char*) = nullptr;
static void* (*RwRasterCreate_)(int, int, int, int) = nullptr;
static uint8_t* (*RwRasterLock_)(void*, uint8_t, int) = nullptr;
static void* (*RwRasterUnlock_)(void*) = nullptr;
static void* (*RwTextureCreate_)(void*) = nullptr;
static void* (*RwTextureSetName_)(void*, const char*) = nullptr;
static void* (*RwTexDictAdd_)(void*, void*) = nullptr;
static void* (*RwTexDictCur_)() = nullptr;
static void* (*RwTexDictFind_)(void*, const char*) = nullptr;
static void (*TxdPush_)() = nullptr;
static void (*TxdSet_)(int, const char*) = nullptr;
static void (*TxdPop_)() = nullptr;
static void* (*MemMalloc_)(size_t) = nullptr;

// virtual text file served to the game's ReadLine
struct VFile { std::vector<std::string> lines; size_t pos = 0; };
static VFile g_VF;
static bool ReadLine_hook(unsigned long f, char* buf, int size)
{
    if (f != (unsigned long)&g_VF) return ReadLine_orig(f, buf, size);
    if (g_VF.pos >= g_VF.lines.size() || size < 1) { if (size > 0) buf[0] = 0; return false; }
    const std::string& s = g_VF.lines[g_VF.pos++];
    size_t n = std::min(s.size(), (size_t)(size - 1));
    memcpy(buf, s.data(), n); buf[n] = 0;
    return true;
}

struct FileEnt { std::string folder, path, name; };
static void ListDir(const std::string& dir, std::vector<std::string>& subs, std::vector<std::string>& files)
{
    DIR* d = opendir(dir.c_str()); if (!d) return;
    while (dirent* e = readdir(d))
    {
        if (e->d_name[0] == '.') continue;
        std::string full = dir + e->d_name; struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) subs.push_back(e->d_name); else files.push_back(e->d_name);
    }
    closedir(d);
}
static bool EndsWith(const std::string& s, const char* ext) { size_t n = strlen(ext); return s.size() >= n && Lower(s.substr(s.size() - n)) == ext; }

static int g_TexNew = 0, g_TexRep = 0, g_TexFail = 0, g_SysOk = 0, g_SysFail = 0;
static void AddTexture(void* dict, const std::string& name, const std::string& path, std::set<std::string>& seen)
{
    std::string key = Lower(name);
    if (seen.count(key)) return;
    seen.insert(key);
    void* existing = RwTexDictFind_(dict, key.c_str());
    if (existing && !g_Override) return;
    std::vector<uint8_t> file, rgba; int W = 0, H = 0; const char* err = "";
    if (!ReadFile(path, file)) { LOGE("texture %s: cannot read file", key.c_str()); ++g_TexFail; return; }
    if (!DecodePng(file, W, H, rgba, &err)) { LOGE("texture %s: %s", key.c_str(), err); ++g_TexFail; return; }
    int dw = Pow2For(W, g_MaxTex), dh = Pow2For(H, g_MaxTex);
    void* ras = RwRasterCreate_(dw, dh, 32, 0x504);
    if (!ras) { LOGE("texture %s: RwRasterCreate(%d,%d) failed", key.c_str(), dw, dh); ++g_TexFail; return; }
    uint8_t* px = RwRasterLock_(ras, 0, 1);
    if (!px) { LOGE("texture %s: RwRasterLock failed", key.c_str()); ++g_TexFail; return; }
    int stride = *(int*)((uint8_t*)ras + 0x24);
    if (stride < dw * 4 || stride > dw * 16) stride = dw * 4;
    Resize(rgba.data(), W, H, px, dw, dh, stride, g_SwapRB);
    RwRasterUnlock_(ras);
    if (existing)
    {   // keep the texture object (the game's old systems point to it), only give it the new picture
        *(void**)existing = ras; ++g_TexRep;
    }
    else
    {
        void* tex = RwTextureCreate_(ras);
        if (!tex) { LOGE("texture %s: RwTextureCreate failed", key.c_str()); ++g_TexFail; return; }
        RwTextureSetName_(tex, key.c_str());
        RwTexDictAdd_(dict, tex); ++g_TexNew;
    }
    LOGI("texture %-24s %dx%d -> %dx%d %s (stride %d)", key.c_str(), W, H, dw, dh, existing ? "replaced" : "added", stride);
}

static void LoadBlock(void* mgr, const FileEnt& fe, const std::vector<std::string>& lines)
{
    g_VF.lines = lines; g_VF.pos = 0;
    std::string sysName;
    for (auto& l : lines) if (l.compare(0, 6, "NAME: ") == 0) { sysName = l.substr(6); break; }
    char tmp[256] = { 0 };
    LOGI("loading system %s (%zu lines) from %s", sysName.c_str(), lines.size(), fe.folder.c_str());
    g_LoadSysBP(mgr, tmp, (unsigned long)&g_VF);
    char nm[128]; snprintf(nm, sizeof(nm), "%s", sysName.c_str());
    void* bp = g_FindBP(mgr, nm);
    LOGI("  -> %s, lines used %zu/%zu", bp ? "found in list" : "NOT FOUND in list", g_VF.pos, lines.size());
    if (bp) ++g_SysOk; else ++g_SysFail;
}

// one file may hold several systems, each starting with an FX_SYSTEM_DATA: line
static void LoadSystemFile(void* mgr, const FileEnt& fe)
{
    std::vector<uint8_t> raw;
    if (!ReadFile(fe.path, raw)) { LOGE("system %s: cannot read file", fe.name.c_str()); ++g_SysFail; return; }
    std::vector<std::string> blk; bool started = false; int blocks = 0; std::string cur;
    for (size_t i = 0; i <= raw.size(); ++i)
    {
        if (i == raw.size() || raw[i] == '\n')
        {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            if (cur.compare(0, 15, "FX_SYSTEM_DATA:") == 0)
            {
                if (started && !blk.empty()) { LoadBlock(mgr, fe, blk); ++blocks; }
                blk.clear(); started = true;
            }
            else if (started) blk.push_back(cur);
            cur.clear();
        }
        else cur.push_back((char)raw[i]);
    }
    if (started && !blk.empty()) { LoadBlock(mgr, fe, blk); ++blocks; }
    if (!blocks) { LOGE("system %s: no FX_SYSTEM_DATA header", fe.name.c_str()); ++g_SysFail; }
}

static void LoadAll(void* mgr)
{
    int slot = *(int*)((uint8_t*)mgr + 0x50);
    std::string root = g_Dir + "effects/";
    { std::vector<std::string> a, b; ListDir(root, a, b); if (a.empty() && b.empty()) root = g_Dir; }
    LOGI("mod folder: %s  txd slot %d", root.c_str(), slot);

    std::vector<FileEnt> pngs, fxs;
    std::vector<std::string> subs, files; ListDir(root, subs, files);
    std::sort(subs.begin(), subs.end());
    for (auto& f : files) { FileEnt e{ "", root + f, f }; if (EndsWith(f, ".png")) pngs.push_back(e); else if (EndsWith(f, ".fxs")) fxs.push_back(e); }
    for (auto& s : subs)
    {
        if (Skipped(s)) { LOGI("skipped folder %s", s.c_str()); continue; }
        std::vector<std::string> a, b; ListDir(root + s + "/", a, b); std::sort(b.begin(), b.end());
        for (auto& f : b) { FileEnt e{ s, root + s + "/" + f, f }; if (EndsWith(f, ".png")) pngs.push_back(e); else if (EndsWith(f, ".fxs")) fxs.push_back(e); }
    }
    LOGI("found %zu png, %zu fxs", pngs.size(), fxs.size());
    if (pngs.empty() && fxs.empty()) { LOGE("nothing to load - copy the 'effects' folder into %s", g_Dir.c_str()); return; }

    TxdPush_(); TxdSet_(slot, nullptr);
    void* dict = RwTexDictCur_();
    LOGI("effects txd dict = %p", dict);
    if (dict && g_LoadTex)
    {
        std::set<std::string> seen;
        for (auto& e : pngs) AddTexture(dict, e.name.substr(0, e.name.size() - 4), e.path, seen);
        LOGI("textures: %d added, %d replaced, %d failed", g_TexNew, g_TexRep, g_TexFail);
    }
    if (g_LoadSys)
    {
        uint8_t* pool = (uint8_t*)mgr + 0x100;
        // the game's pool is a plain bump allocator of 512 KB with no limit check - give it a bigger buffer first
        if (MemMalloc_)
        {
            size_t sz = (size_t)g_PoolKB * 1024; void* nb = MemMalloc_(sz);
            if (nb) { memset(nb, 0, sz); *(void**)pool = nb; *(uint32_t*)(pool + 8) = (uint32_t)sz; LOGI("fx pool enlarged to %d KB (used offset %u)", g_PoolKB, *(uint32_t*)(pool + 0xc)); }
            else LOGE("could not allocate the bigger fx pool, keeping 512 KB");
        }
        for (auto& e : fxs)
        {
            uint32_t used = *(uint32_t*)(pool + 0xc), size = *(uint32_t*)(pool + 8);
            if (used + 200 * 1024 > size) { LOGE("fx pool nearly full (%u of %u) - stop before %s", used, size, e.name.c_str()); break; }
            LoadSystemFile(mgr, e);
        }
        LOGI("systems: %d loaded, %d failed, pool used %u of %u", g_SysOk, g_SysFail, *(uint32_t*)(pool + 0xc), *(uint32_t*)(pool + 8));
    }
    TxdPop_();
}


struct CVec { float x, y, z; };
static unsigned long long (*AddExplosion_orig)(void*, void*, int, CVec, unsigned, unsigned char, float, unsigned char) = nullptr;
static unsigned long long AddExplosion_hook(void* victim, void* creator, int type, CVec pos, unsigned time, unsigned char sound, float shake, unsigned char vis)
{
    g_ExpType = type;
    unsigned long long r = AddExplosion_orig(victim, creator, type, pos, time, sound, shake, vis);
    g_ExpType = -1;
    return r;
}
static void* (*CreateFx_orig)(void*, char*, void*, void*, unsigned char) = nullptr;
static const char* MapExplosion(int type, char* outName, size_t n)
{
    std::string m = g_ExpMap; size_t p = 0;
    while (p < m.size())
    {
        size_t q = m.find(',', p); if (q == std::string::npos) q = m.size();
        std::string tok = m.substr(p, q - p); size_t c = tok.find(':');
        if (c != std::string::npos && atoi(tok.c_str()) == type)
        {
            std::string nm = tok.substr(c + 1);
            while (!nm.empty() && nm[0] == ' ') nm.erase(0, 1);
            while (!nm.empty() && nm.back() == ' ') nm.pop_back();
            snprintf(outName, n, "%s", nm.c_str()); return outName;
        }
        p = q + 1;
    }
    return nullptr;
}
static int g_FxLogCount = 0;
static void* CreateFx_hook(void* self, char* name, void* pos, void* mat, unsigned char flag)
{
    if (g_ExpType >= 0 && name && strncmp(name, "explosion_", 10) == 0)
    {
        char nn[96]; const char* to = MapExplosion(g_ExpType, nn, sizeof(nn));
        if (g_FxLogCount < 60) { ++g_FxLogCount; LOGI("explosion type %d asked for '%s' -> %s", g_ExpType, name, to ? to : "(no change)"); }
        if (to && g_FindBP(self, nn)) name = nn;
    }
    return CreateFx_orig(self, name, pos, mat, flag);
}

static bool LoadFxProject_hook(void* self, char* path)
{
    bool r = LoadFxProject_orig(self, path);
    LOGI("LoadFxProject(%s) = %d", path ? path : "(null)", (int)r);
    if (r && g_Enabled) LoadAll(self);
    return r;
}

extern "C" __attribute__((visibility("default"))) void OnModLoad()
{
    g_Dir = DetectDir();
    mkdir(g_Dir.c_str(), 0777);
    g_Log = fopen((g_Dir + "log.txt").c_str(), "w");
    LOGI("CombatFX OnModLoad, dir=%s", g_Dir.c_str());
    LoadConfig();
    LOGI("settings: enabled=%d textures=%d systems=%d override=%d maxTex=%d poolKB=%d swapRB=%d skip='%s'", g_Enabled, g_LoadTex, g_LoadSys, g_Override, g_MaxTex, g_PoolKB, g_SwapRB, g_Skip.c_str());
    if (!g_Enabled) return;
#define R(var, sym) *(void**)&var = (void*)ResolveExact(sym); if (!var) LOGE("missing symbol %s", sym);
    R(g_LoadSysBP, "_ZN11FxManager_c14LoadFxSystemBPEPcy")
    R(g_FindBP, "_ZN11FxManager_c14FindFxSystemBPEPc")
    R(RwRasterCreate_, "_Z14RwRasterCreateiiii")
    R(RwRasterLock_, "_Z12RwRasterLockP8RwRasterhi")
    R(RwRasterUnlock_, "_Z14RwRasterUnlockP8RwRaster")
    R(RwTextureCreate_, "_Z15RwTextureCreateP8RwRaster")
    R(RwTextureSetName_, "_Z16RwTextureSetNameP9RwTexturePKc")
    R(RwTexDictAdd_, "_Z25RwTexDictionaryAddTextureP15RwTexDictionaryP9RwTexture")
    R(RwTexDictCur_, "_Z25RwTexDictionaryGetCurrentv")
    R(RwTexDictFind_, "_Z31RwTexDictionaryFindNamedTextureP15RwTexDictionaryPKc")
    R(TxdPush_, "_ZN9CTxdStore14PushCurrentTxdEv")
    R(TxdSet_, "_ZN9CTxdStore13SetCurrentTxdEiPKc")
    R(TxdPop_, "_ZN9CTxdStore13PopCurrentTxdEv")
    R(MemMalloc_, "_ZN10CMemoryMgr6MallocEm")
#undef R
    if (!g_LoadSysBP || !g_FindBP || !RwRasterCreate_ || !RwRasterLock_ || !RwRasterUnlock_ || !RwTextureCreate_ || !RwTextureSetName_ || !RwTexDictAdd_ || !RwTexDictCur_ || !RwTexDictFind_ || !TxdPush_ || !TxdSet_ || !TxdPop_)
    { LOGE("required symbols are missing - CombatFX is off"); return; }
    if (!Install("_Z8ReadLineyPci", (void*)ReadLine_hook, &ReadLine_orig)) return;
    Install("_ZN10CExplosion12AddExplosionEP7CEntityS1_14eExplosionType7CVectorjhfh", (void*)AddExplosion_hook, &AddExplosion_orig);
    Install("_ZN11FxManager_c14CreateFxSystemEPcP5RwV3dP11RwMatrixTagh", (void*)CreateFx_hook, &CreateFx_orig);
    Install("_ZN11FxManager_c13LoadFxProjectEPc", (void*)LoadFxProject_hook, &LoadFxProject_orig);
}
