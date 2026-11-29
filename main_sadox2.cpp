// SA_DOX 2.0 (Android / SA 2.x arm64) - stage 1: bloom, colour grading, sun glare + rays, experimental SSAO, rain overlay.
// Pure GLES3 post-process drawn at the end of CPostEffects::Render. Written from scratch for AML.
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <GLES3/gl3.h>

MYMODCFG(net.sadox2.mod, SA_DOX 2.0, 2.0.0, Custom)

static FILE* g_Log = nullptr;
static void LogF(const char* fmt, ...)
{
    char b[400]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
    __android_log_print(ANDROID_LOG_INFO, "SA_DOX2", "%s", b);
    if (g_Log) { fprintf(g_Log, "%s\n", b); fflush(g_Log); }
}
extern "C" __attribute__((visibility("default"))) void OnModLoad();

// ---------------------------------------------------------------- helpers (same approach as the other mods)
static std::string GetPackageName()
{
    char buf[256] = {0}; int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd >= 0) { read(fd, buf, sizeof(buf) - 1); close(fd); }
    return buf[0] ? std::string(buf) : std::string("com.rockstargames.gtasa");
}
static std::string DetectDir()
{
    std::string u = "/storage/emulated/0/Android_unprotected/data/" + GetPackageName();
    if (access(u.c_str(), W_OK) == 0) return u + "/SA_DOX2/";
    Dl_info info;
    if (dladdr((void*)&OnModLoad, &info) && info.dli_fname)
    { std::string p = info.dli_fname; size_t pos = p.rfind("/mods"); if (pos != std::string::npos) return p.substr(0, pos) + "/SA_DOX2/"; }
    return "/storage/emulated/0/Android/data/" + GetPackageName() + "/files/SA_DOX2/";
}
static uintptr_t ResolveExact(const char* name)
{
    struct Ctx { std::string path; uintptr_t bias = 0; } ctx;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* d) -> int {
        Ctx* c = (Ctx*)d;
        if (info->dlpi_name && strstr(info->dlpi_name, "libGTASA.so")) { c->path = info->dlpi_name; c->bias = info->dlpi_addr; return 1; }
        return 0; }, &ctx);
    if (ctx.path.empty()) return 0;
    int fd = open(ctx.path.c_str(), O_RDONLY); if (fd < 0) return 0;
    struct stat st; if (fstat(fd, &st) != 0) { close(fd); return 0; }
    void* map = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0); close(fd);
    if (map == MAP_FAILED) return 0;
    uintptr_t result = 0; const uint8_t* base = (const uint8_t*)map; const Elf64_Ehdr* eh = (const Elf64_Ehdr*)base;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) == 0 && eh->e_shoff && eh->e_shnum)
    {
        const Elf64_Shdr* sh = (const Elf64_Shdr*)(base + eh->e_shoff);
        for (int i = 0; i < eh->e_shnum && !result; ++i)
        {
            if (sh[i].sh_type != SHT_DYNSYM && sh[i].sh_type != SHT_SYMTAB) continue;
            const Elf64_Sym* syms = (const Elf64_Sym*)(base + sh[i].sh_offset);
            const char* strs = (const char*)(base + sh[sh[i].sh_link].sh_offset);
            size_t n = sh[i].sh_size / sizeof(Elf64_Sym);
            for (size_t k = 0; k < n; ++k)
                if (syms[k].st_value && strcmp(strs + syms[k].st_name, name) == 0) { result = ctx.bias + syms[k].st_value; break; }
        }
    }
    munmap(map, st.st_size); return result;
}

// ---------------------------------------------------------------- game interfaces
struct Vec3 { float x, y, z; };
typedef int   (*OSGet_t)();
typedef bool  (*CanSeeOut_t)();
typedef float*(*FrameGetLTM_t)(void* frame);
typedef bool  (*LOS_t)(const Vec3&, const Vec3&, void* colPoint, void*& entity, bool, bool, bool, bool, bool, bool, bool, bool);
static OSGet_t OS_W, OS_H; static CanSeeOut_t CanSeeOut; static FrameGetLTM_t RwFrameGetLTM_; static LOS_t ProcessLOS;
static float* g_SunX; static float* g_SunY; static uint8_t* g_SunBlockedByClouds; static float* g_Rain;
static float* g_NearClip; static float* g_FarClip; static int* g_StoredIdx; static Vec3* g_VecToSun; static void** g_Scene;

// ---------------------------------------------------------------- settings (SA_DOX2.ini, re-read automatically when edited)
struct Cfg
{
    int   Enabled = 1;
    // bloom
    int   Bloom = 1; float BloomThreshold = 0.62f, BloomKnee = 0.25f, BloomIntensity = 0.55f;
    // grading
    int   Grading = 1; float Exposure = 1.0f, Contrast = 1.08f, Saturation = 1.10f, Vibrance = 0.25f, Gamma = 1.0f;
    float ShadowR = 0.96f, ShadowG = 1.0f, ShadowB = 1.05f, HighR = 1.05f, HighG = 1.0f, HighB = 0.94f;
    float Vignette = 0.22f, Sharpen = 0.25f;
    // sun
    int   Sun = 1; float SunIntensity = 1.0f, SunSize = 1.0f, SunRays = 1.0f, SunGhosts = 1.0f, SunR = 1.0f, SunG = 0.84f, SunB = 0.58f; int SunOcclusion = 1;
    // SSAO (experimental, needs depth blit support, switches itself off if the driver refuses)
    int   SSAO = 0; float AORadius = 1.6f, AOStrength = 0.9f;
    // rain
    int   Rain = 1; float RainAmount = 1.0f, WetLook = 1.0f;
    int   SwapRB = 0;
} C;
static std::string g_Dir; static time_t g_CfgMTime = 0;
static const char* kDefaultIni =
"; SA_DOX 2.0 settings. Save the file while the game runs - changes are picked up within a few seconds.\n"
"Enabled=1\n\n; --- Bloom\nBloom=1\nBloomThreshold=0.62\nBloomKnee=0.25\nBloomIntensity=0.55\n\n"
"; --- Colour grading\nGrading=1\nExposure=1.0\nContrast=1.08\nSaturation=1.10\nVibrance=0.25\nGamma=1.0\n"
"ShadowR=0.96\nShadowG=1.0\nShadowB=1.05\nHighR=1.05\nHighG=1.0\nHighB=0.94\nVignette=0.22\nSharpen=0.25\n\n"
"; --- Sun glare, haze, rays, ghosts\nSun=1\nSunIntensity=1.0\nSunSize=1.0\nSunRays=1.0\nSunGhosts=1.0\nSunR=1.0\nSunG=0.84\nSunB=0.58\nSunOcclusion=1\n\n"
"; --- Experimental ambient occlusion (0 = off). Heavy; turns itself off if unsupported.\nSSAO=0\nAORadius=1.6\nAOStrength=0.9\n\n"
"; --- Rain streaks + wet look\nRain=1\nRainAmount=1.0\nWetLook=1.0\n\n; set to 1 if red and blue look swapped\nSwapRB=0\n";
static void LoadConfig()
{
    std::string p = g_Dir + "SA_DOX2.ini"; struct stat st;
    if (stat(p.c_str(), &st) != 0) { FILE* w = fopen(p.c_str(), "w"); if (w) { fputs(kDefaultIni, w); fclose(w); } return; }
    g_CfgMTime = st.st_mtime; FILE* f = fopen(p.c_str(), "r"); if (!f) return;
    struct Item { const char* k; float* f; int* i; };
    Item items[] = {
        {"Enabled",0,&C.Enabled},{"Bloom",0,&C.Bloom},{"BloomThreshold",&C.BloomThreshold,0},{"BloomKnee",&C.BloomKnee,0},{"BloomIntensity",&C.BloomIntensity,0},
        {"Grading",0,&C.Grading},{"Exposure",&C.Exposure,0},{"Contrast",&C.Contrast,0},{"Saturation",&C.Saturation,0},{"Vibrance",&C.Vibrance,0},{"Gamma",&C.Gamma,0},
        {"ShadowR",&C.ShadowR,0},{"ShadowG",&C.ShadowG,0},{"ShadowB",&C.ShadowB,0},{"HighR",&C.HighR,0},{"HighG",&C.HighG,0},{"HighB",&C.HighB,0},
        {"Vignette",&C.Vignette,0},{"Sharpen",&C.Sharpen,0},
        {"Sun",0,&C.Sun},{"SunIntensity",&C.SunIntensity,0},{"SunSize",&C.SunSize,0},{"SunRays",&C.SunRays,0},{"SunGhosts",&C.SunGhosts,0},
        {"SunR",&C.SunR,0},{"SunG",&C.SunG,0},{"SunB",&C.SunB,0},{"SunOcclusion",0,&C.SunOcclusion},
        {"SSAO",0,&C.SSAO},{"AORadius",&C.AORadius,0},{"AOStrength",&C.AOStrength,0},
        {"Rain",0,&C.Rain},{"RainAmount",&C.RainAmount,0},{"WetLook",&C.WetLook,0},{"SwapRB",0,&C.SwapRB}};
    char line[160];
    while (fgets(line, sizeof(line), f))
    {
        char* eq = strchr(line, '='); if (!eq || line[0] == ';') continue; *eq = 0; float v = (float)atof(eq + 1);
        for (auto& it : items) if (!strcmp(line, it.k)) { if (it.f) *it.f = v; else *it.i = (int)v; break; }
    }
    fclose(f);
}
static void ReloadIfChanged()
{
    struct stat st; if (stat((g_Dir + "SA_DOX2.ini").c_str(), &st) == 0 && st.st_mtime != g_CfgMTime) { LoadConfig(); LogF("config reloaded"); }
}

// ---------------------------------------------------------------- sun visibility (occlusion with smoothing)
static float g_Vis = 0.f; static int g_Frame = 0; static float g_Target = 0.f; static double g_LastT = 0;
static double NowSec() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }
static bool CameraPos(Vec3& p)
{
    if (!g_Scene || !RwFrameGetLTM_) return false;
    char* cam = (char*)g_Scene[1]; if (!cam) return false;           // Scene = { RpWorld*, RwCamera* }
    void* frame = *(void**)(cam + 8); if (!frame) return false;      // RwObjectHasFrame.object.parent
    float* m = RwFrameGetLTM_(frame); if (!m) return false;
    p = {m[12], m[13], m[14]}; return true;                          // RwMatrix.pos
}
static float MeasureSunClear()
{
    Vec3 o; if (!CameraPos(o)) return 1.f;
    Vec3 d = g_VecToSun[*g_StoredIdx]; float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z); if (l < 1e-4f) return 1.f;
    d = {d.x / l, d.y / l, d.z / l};
    // two vectors perpendicular to the sun direction for the 5 sample rays
    Vec3 up = fabsf(d.z) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
    Vec3 a = {d.y * up.z - d.z * up.y, d.z * up.x - d.x * up.z, d.x * up.y - d.y * up.x}; float al = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z);
    a = {a.x / al, a.y / al, a.z / al};
    Vec3 b = {d.y * a.z - d.z * a.y, d.z * a.x - d.x * a.z, d.x * a.y - d.y * a.x};
    const float off[5][2] = {{0, 0}, {0.05f, 0}, {-0.05f, 0}, {0, 0.05f}, {0, -0.05f}};
    int clear = 0; alignas(16) char col[160];
    for (int i = 0; i < 5; ++i)
    {
        Vec3 dir = {d.x + a.x * off[i][0] + b.x * off[i][1], d.y + a.y * off[i][0] + b.y * off[i][1], d.z + a.z * off[i][0] + b.z * off[i][1]};
        Vec3 t = {o.x + dir.x * 350.f, o.y + dir.y * 350.f, o.z + dir.z * 350.f}; void* ent = nullptr;
        memset(col, 0, sizeof(col));
        bool hit = ProcessLOS(o, t, col, ent, true, false, false, true, false, false, false, false);
        if (!hit) ++clear;
    }
    return clear / 5.f;
}

// ---------------------------------------------------------------- GL helpers
static const char* kVS =
"#version 300 es\n"
"out vec2 uv;\n"
"void main(){ vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

static const char* kFS_Bright =
"#version 300 es\nprecision highp float;\nin vec2 uv; out vec4 o;\n"
"uniform sampler2D tex; uniform vec2 texel; uniform float thr; uniform float knee;\n"
"void main(){\n"
" vec3 c = 0.25 * (texture(tex, uv + texel*vec2(-1.,-1.)).rgb + texture(tex, uv + texel*vec2(1.,-1.)).rgb + texture(tex, uv + texel*vec2(-1.,1.)).rgb + texture(tex, uv + texel*vec2(1.,1.)).rgb);\n"
" float l = max(c.r, max(c.g, c.b));\n"
" float w = smoothstep(thr - knee, thr + knee, l);\n"
" o = vec4(c * w, 1.0); }\n";

static const char* kFS_Blur =
"#version 300 es\nprecision highp float;\nin vec2 uv; out vec4 o;\n"
"uniform sampler2D tex; uniform vec2 dir;\n"
"void main(){\n"
" vec3 s = texture(tex, uv).rgb * 0.2270270270;\n"
" s += (texture(tex, uv + dir*1.3846153846).rgb + texture(tex, uv - dir*1.3846153846).rgb) * 0.3162162162;\n"
" s += (texture(tex, uv + dir*3.2307692308).rgb + texture(tex, uv - dir*3.2307692308).rgb) * 0.0702702703;\n"
" o = vec4(s, 1.0); }\n";

static const char* kFS_Down =
"#version 300 es\nprecision highp float;\nin vec2 uv; out vec4 o;\n"
"uniform sampler2D tex; uniform vec2 texel;\n"
"void main(){ o = vec4(0.25 * (texture(tex, uv + texel*vec2(-1.,-1.)).rgb + texture(tex, uv + texel*vec2(1.,-1.)).rgb + texture(tex, uv + texel*vec2(-1.,1.)).rgb + texture(tex, uv + texel*vec2(1.,1.)).rgb), 1.0); }\n";

static const char* kFS_AO =
"#version 300 es\nprecision highp float;\nin vec2 uv; out vec4 o;\n"
"uniform sampler2D depthTex; uniform vec2 texel; uniform float nearZ; uniform float farZ; uniform float radius; uniform float strength; uniform float aspect;\n"
"float lin(float d){ float z = d * 2.0 - 1.0; return 2.0 * nearZ * farZ / (farZ + nearZ - z * (farZ - nearZ)); }\n"
"float hash(vec2 p){ return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }\n"
"void main(){\n"
" float d = texture(depthTex, uv).r; if (d >= 0.99995) { o = vec4(1.0); return; }\n"
" float z = lin(d);\n"
" float rUV = clamp(radius * 0.9 / z, 0.004, 0.06);\n"
" float rot = hash(gl_FragCoord.xy) * 6.2831853; float occ = 0.0;\n"
" for (int i = 0; i < 10; ++i) {\n"
"  float a = rot + float(i) * 2.399963; float r = rUV * sqrt((float(i) + 0.5) / 10.0);\n"
"  vec2 off = vec2(cos(a) / aspect, sin(a)) * r;\n"
"  float sz = lin(texture(depthTex, uv + off).r);\n"
"  float diff = z - sz;\n"
"  occ += smoothstep(0.03 * z, 0.12 * z + 0.05, diff) * (1.0 - smoothstep(radius, radius * 2.5, diff));\n"
" }\n"
" float ao = 1.0 - strength * occ / 10.0;\n"
" ao = mix(ao, 1.0, smoothstep(60.0, 220.0, z));\n"
" o = vec4(vec3(clamp(ao, 0.0, 1.0)), 1.0); }\n";

static const char* kFS_Comp =
"#version 300 es\nprecision highp float;\nin vec2 uv; out vec4 o;\n"
"uniform sampler2D scene; uniform sampler2D bloomA; uniform sampler2D bloomB; uniform sampler2D aoTex;\n"
"uniform vec2 texel; uniform float aspect; uniform float time;\n"
"uniform float useBloom; uniform float bloomI; uniform float useAO; uniform vec2 aoTexel;\n"
"uniform float useGrade; uniform float exposure; uniform float contrast; uniform float saturation; uniform float vibrance; uniform float invGamma;\n"
"uniform vec3 shTint; uniform vec3 hiTint; uniform float vignette; uniform float sharpen;\n"
"uniform vec2 sunUV; uniform float sunVis; uniform vec3 sunCol; uniform float sunSize; uniform float sunRays; uniform float sunGhosts;\n"
"uniform float rain; uniform float wet; uniform float swapRB;\n"
"float hash(vec2 p){ return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }\n"
"void main(){\n"
" vec3 c = texture(scene, uv).rgb;\n"
" if (sharpen > 0.0) { vec3 n = texture(scene, uv + vec2(texel.x, 0.)).rgb + texture(scene, uv - vec2(texel.x, 0.)).rgb + texture(scene, uv + vec2(0., texel.y)).rgb + texture(scene, uv - vec2(0., texel.y)).rgb; c += (c - n * 0.25) * sharpen; }\n"
" if (useAO > 0.5) { float a = 0.0; for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) a += texture(aoTex, uv + vec2(float(x), float(y)) * aoTexel).r; a /= 9.0; c *= a; }\n"
" if (useBloom > 0.5) { c += (texture(bloomA, uv).rgb * 0.6 + texture(bloomB, uv).rgb * 0.8) * bloomI; }\n"
// sun glare (additive)
" if (sunVis > 0.001) {\n"
"  vec2 d = (uv - sunUV) * vec2(aspect, 1.0); float r = length(d) / sunSize;\n"
"  float focus = clamp(1.35 - length((sunUV - 0.5) * vec2(2.0)) * 0.75, 0.0, 1.0); focus = focus * focus * (3.0 - 2.0 * focus);\n"
"  float haze = 0.20 * (0.35 + 0.65 * focus) / (1.0 + r * r * 3.0);\n"
"  float halo = 0.55 * (0.5 + 0.5 * focus) * exp(-r * r * 38.0);\n"
"  float core = 0.9 * exp(-r * r * 900.0);\n"
"  float ang = atan(d.y, d.x); float rays = pow(abs(sin(ang * 7.0 + time * 0.03)), 6.0) * 0.6 + pow(abs(sin(ang * 13.0 - time * 0.02 + 1.7)), 10.0) * 0.4;\n"
"  rays *= sunRays * 0.22 * (0.4 + 0.6 * focus) * exp(-r * 2.2);\n"
"  vec3 g = sunCol * (haze + halo + rays) + vec3(1.0, 0.97, 0.9) * core;\n"
"  if (sunGhosts > 0.0 && focus > 0.05) {\n"
"   vec2 ctr = vec2(0.5); const float tt[3] = float[3](0.45, 0.95, 1.55); const float ss[3] = float[3](0.07, 0.12, 0.05);\n"
"   const vec3 tc[3] = vec3[3](vec3(1.0, 0.7, 0.4), vec3(0.5, 0.8, 1.0), vec3(0.9, 1.0, 0.6));\n"
"   for (int i = 0; i < 3; ++i) { vec2 gp = mix(sunUV, ctr, tt[i]); vec2 gd = (uv - gp) * vec2(aspect, 1.0); float rr = length(gd) / ss[i]; g += tc[i] * (0.10 * sunGhosts * focus) * smoothstep(1.0, 0.0, rr) * (0.4 + 0.6 * smoothstep(0.5, 1.0, rr)); }\n"
"  }\n"
"  c += g * sunVis; }\n"
// rain: wet look + streaks
" if (rain > 0.01) {\n"
"  float l0 = dot(c, vec3(0.299, 0.587, 0.114)); c = mix(vec3(l0), c, 1.0 + 0.12 * rain * wet); c *= 1.0 - 0.10 * rain * wet;\n"
"  float streak = 0.0;\n"
"  for (int i = 0; i < 3; ++i) {\n"
"   float sc = 90.0 + float(i) * 70.0; vec2 p = vec2(uv.x * aspect * sc + float(i) * 13.1, uv.y * sc * 0.18 + time * (5.0 + float(i) * 2.2));\n"
"   vec2 cell = floor(p); vec2 f = fract(p); float h = hash(cell + float(i) * 7.3);\n"
"   float on = step(1.0 - 0.18 * rain, h); float line = smoothstep(0.08, 0.0, abs(f.x - 0.5)) * smoothstep(0.0, 0.5, f.y) * smoothstep(1.0, 0.5, f.y);\n"
"   streak += on * line * (0.18 - float(i) * 0.04); }\n"
"  c += vec3(0.75, 0.82, 0.9) * streak * rain; }\n"
" if (useGrade > 0.5) {\n"
"  c *= exposure; float l = dot(c, vec3(0.299, 0.587, 0.114));\n"
"  c = mix(vec3(l), c, saturation);\n"
"  float mx = max(c.r, max(c.g, c.b)); float mn = min(c.r, min(c.g, c.b)); c = mix(vec3(l), c, 1.0 + vibrance * (1.0 - (mx - mn)));\n"
"  c = (c - 0.5) * contrast + 0.5;\n"
"  c *= mix(shTint, hiTint, smoothstep(0.0, 1.0, l));\n"
"  c = pow(max(c, vec3(0.0)), vec3(invGamma));\n"
"  vec2 q = (uv - 0.5) * vec2(aspect, 1.0); c *= 1.0 - vignette * smoothstep(0.35, 1.1, length(q)); }\n"
" c += (hash(gl_FragCoord.xy + time) - 0.5) / 255.0;\n"
" if (swapRB > 0.5) c = c.bgr;\n"
" o = vec4(clamp(c, 0.0, 1.0), 1.0); }\n";

struct Prog { GLuint id = 0; };
static GLuint Compile(GLenum type, const char* src)
{
    GLuint s = glCreateShader(type); glShaderSource(s, 1, &src, nullptr); glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char b[1024]; glGetShaderInfoLog(s, sizeof(b), nullptr, b); LogF("shader compile error: %s", b); glDeleteShader(s); return 0; }
    return s;
}
static GLuint MakeProg(const char* fs, const char* name)
{
    GLuint v = Compile(GL_VERTEX_SHADER, kVS), f = Compile(GL_FRAGMENT_SHADER, fs); if (!v || !f) { LogF("program %s failed", name); return 0; }
    GLuint p = glCreateProgram(); glAttachShader(p, v); glAttachShader(p, f); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char b[1024]; glGetProgramInfoLog(p, sizeof(b), nullptr, b); LogF("link error (%s): %s", name, b); return 0; }
    glDeleteShader(v); glDeleteShader(f); return p;
}
struct RT { GLuint tex = 0, fbo = 0; int w = 0, h = 0; };
static void MakeRT(RT& r, int w, int h, bool withFbo = true)
{
    if (r.tex) { glDeleteTextures(1, &r.tex); r.tex = 0; } if (r.fbo) { glDeleteFramebuffers(1, &r.fbo); r.fbo = 0; }
    r.w = w; r.h = h; glGenTextures(1, &r.tex); glBindTexture(GL_TEXTURE_2D, r.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (withFbo) { glGenFramebuffers(1, &r.fbo); glBindFramebuffer(GL_FRAMEBUFFER, r.fbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r.tex, 0); }
}

static GLuint pBright, pBlur, pDown, pAO, pComp, g_Vao;
static RT rtScene, rtB4a, rtB4b, rtB8a, rtB8b, rtAO, rtDepth; static GLuint depthFbo = 0, depthTex = 0;
static int g_VW = 0, g_VH = 0; static bool g_GLReady = false, g_GLFailed = false, g_AOBroken = false; static GLint g_DepthFmt = 0;

static bool InitGL()
{
    const char* ver = (const char*)glGetString(GL_VERSION); LogF("GL_VERSION: %s", ver ? ver : "?");
    if (!ver || !strstr(ver, "OpenGL ES 3")) { LogF("context is not GLES3 - SA_DOX 2.0 disabled"); return false; }
    pBright = MakeProg(kFS_Bright, "bright"); pBlur = MakeProg(kFS_Blur, "blur"); pDown = MakeProg(kFS_Down, "down");
    pAO = MakeProg(kFS_AO, "ao"); pComp = MakeProg(kFS_Comp, "composite");
    if (!pBright || !pBlur || !pDown || !pComp) return false;
    if (!pAO) g_AOBroken = true;
    glGenVertexArrays(1, &g_Vao); return true;
}
static void EnsureTargets(int w, int h)
{
    if (w == g_VW && h == g_VH) return; g_VW = w; g_VH = h;
    MakeRT(rtScene, w, h, false);
    MakeRT(rtB4a, w / 4, h / 4); MakeRT(rtB4b, w / 4, h / 4); MakeRT(rtB8a, w / 8, h / 8); MakeRT(rtB8b, w / 8, h / 8);
    MakeRT(rtAO, w / 2, h / 2);
    if (depthTex) { glDeleteTextures(1, &depthTex); depthTex = 0; } if (depthFbo) { glDeleteFramebuffers(1, &depthFbo); depthFbo = 0; }
    g_DepthFmt = 0;
    LogF("targets %dx%d", w, h);
}
// try to build a depth texture + FBO that glBlitFramebuffer can copy the default depth buffer into
static bool EnsureDepth(int w, int h)
{
    if (depthFbo) return true;
    const GLenum fmts[2] = {GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT16};
    for (int k = 0; k < 2; ++k)
    {
        while (glGetError() != GL_NO_ERROR) {}
        glGenTextures(1, &depthTex); glBindTexture(GL_TEXTURE_2D, depthTex);
        glTexImage2D(GL_TEXTURE_2D, 0, fmts[k], w, h, 0, GL_DEPTH_COMPONENT, fmts[k] == GL_DEPTH_COMPONENT24 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &depthFbo); glBindFramebuffer(GL_FRAMEBUFFER, depthFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTex, 0);
        GLenum none = GL_NONE; glDrawBuffers(1, &none); glReadBuffer(GL_NONE);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR) { g_DepthFmt = (GLint)fmts[k]; return true; }
        glDeleteFramebuffers(1, &depthFbo); depthFbo = 0; glDeleteTextures(1, &depthTex); depthTex = 0;
    }
    return false;
}

static void Pass(GLuint prog, const RT* dst, GLuint dstFbo, int vx, int vy, int vw, int vh)
{
    glBindFramebuffer(GL_FRAMEBUFFER, dst ? dst->fbo : dstFbo); glViewport(vx, vy, vw, vh); glUseProgram(prog);
}
static void Tex(int unit, GLuint tex, const char* name, GLuint prog)
{
    glActiveTexture(GL_TEXTURE0 + unit); glBindTexture(GL_TEXTURE_2D, tex); glUniform1i(glGetUniformLocation(prog, name), unit);
}
static void U1(GLuint p, const char* n, float v) { glUniform1f(glGetUniformLocation(p, n), v); }
static void U2(GLuint p, const char* n, float a, float b) { glUniform2f(glGetUniformLocation(p, n), a, b); }
static void U3(GLuint p, const char* n, float a, float b, float c) { glUniform3f(glGetUniformLocation(p, n), a, b, c); }
static void Draw() { glDrawArrays(GL_TRIANGLES, 0, 3); }

// ---------------------------------------------------------------- the effect
static float g_SunVisSmooth = 0.f;
static float UpdateSunVisibility(float W, float H, float dt, float sx, float sy)
{
    bool outside = CanSeeOut ? CanSeeOut() : true;
    bool onScreenish = sx > -0.3f * W && sx < 1.3f * W && sy > -0.3f * H && sy < 1.3f * H;     // game stores 1e6 when the sun is behind the camera
    float want = 0.f;
    if (outside && onScreenish)
    {
        if ((g_Frame++ % 3) == 0) g_Target = C.SunOcclusion ? MeasureSunClear() : 1.f;
        want = g_Target;
        if (g_SunBlockedByClouds && *g_SunBlockedByClouds) want *= 0.45f;
        if (g_Rain) want *= fmaxf(0.f, 1.f - 1.4f * *g_Rain);
    }
    float k = fminf(1.f, dt * (want > g_SunVisSmooth ? 4.f : 7.f)); g_SunVisSmooth += (want - g_SunVisSmooth) * k;
    return g_SunVisSmooth;
}

static void RenderPost()
{
    // ---- save the GL state the game relies on
    GLint prog, fbD, fbR, vp[4], actTex, vao; GLint tb[5]; GLboolean cm[4];
    GLboolean eBlend = glIsEnabled(GL_BLEND), eDepth = glIsEnabled(GL_DEPTH_TEST), eCull = glIsEnabled(GL_CULL_FACE), eScis = glIsEnabled(GL_SCISSOR_TEST), eSten = glIsEnabled(GL_STENCIL_TEST);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog); glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbD); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &fbR);
    glGetIntegerv(GL_VIEWPORT, vp); glGetIntegerv(GL_ACTIVE_TEXTURE, &actTex); glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao); glGetBooleanv(GL_COLOR_WRITEMASK, cm);
    for (int i = 0; i < 5; ++i) { glActiveTexture(GL_TEXTURE0 + i); glGetIntegerv(GL_TEXTURE_BINDING_2D, &tb[i]); }
    int vx = vp[0], vy = vp[1], vw = vp[2], vh = vp[3];
    if (vw < 64 || vh < 64) { glActiveTexture(actTex); return; }

    double now = NowSec(); float dt = g_LastT > 0 ? (float)(now - g_LastT) : 0.016f; g_LastT = now; if (dt > 0.1f) dt = 0.1f;
    static int frame = 0; if ((++frame % 180) == 0) ReloadIfChanged();
    while (glGetError() != GL_NO_ERROR) {}

    EnsureTargets(vw, vh);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // 1) copy the finished scene
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, rtScene.tex);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbD);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vx, vy, vw, vh);

    // 2) optional depth copy for SSAO
    bool useAO = C.SSAO && !g_AOBroken && pAO && depthTex != 0;
    if (C.SSAO && !g_AOBroken && pAO)
    {
        if (EnsureDepth(vw, vh))
        {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbD); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, depthFbo);
            while (glGetError() != GL_NO_ERROR) {}
            glBlitFramebuffer(vx, vy, vx + vw, vy + vh, 0, 0, vw, vh, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            if (glGetError() != GL_NO_ERROR) { g_AOBroken = true; LogF("depth blit refused by the driver - SSAO disabled"); }
            else useAO = true;
        }
        else { g_AOBroken = true; LogF("cannot build a depth target - SSAO disabled"); }
    }
    if (g_AOBroken) useAO = false;

    glBindVertexArray(g_Vao);
    const float invW = 1.f / vw, invH = 1.f / vh;
    bool useBloom = C.Bloom != 0;

    // 3) bloom chain
    if (useBloom)
    {
        Pass(pBright, &rtB4a, 0, 0, 0, rtB4a.w, rtB4a.h); Tex(0, rtScene.tex, "tex", pBright); U2(pBright, "texel", invW, invH); U1(pBright, "thr", C.BloomThreshold); U1(pBright, "knee", fmaxf(C.BloomKnee, 0.01f)); Draw();
        Pass(pBlur, &rtB4b, 0, 0, 0, rtB4b.w, rtB4b.h); Tex(0, rtB4a.tex, "tex", pBlur); U2(pBlur, "dir", 1.f / rtB4a.w, 0.f); Draw();
        Pass(pBlur, &rtB4a, 0, 0, 0, rtB4a.w, rtB4a.h); Tex(0, rtB4b.tex, "tex", pBlur); U2(pBlur, "dir", 0.f, 1.f / rtB4a.h); Draw();
        Pass(pDown, &rtB8a, 0, 0, 0, rtB8a.w, rtB8a.h); Tex(0, rtB4a.tex, "tex", pDown); U2(pDown, "texel", 1.f / rtB4a.w, 1.f / rtB4a.h); Draw();
        Pass(pBlur, &rtB8b, 0, 0, 0, rtB8b.w, rtB8b.h); Tex(0, rtB8a.tex, "tex", pBlur); U2(pBlur, "dir", 1.f / rtB8a.w, 0.f); Draw();
        Pass(pBlur, &rtB8a, 0, 0, 0, rtB8a.w, rtB8a.h); Tex(0, rtB8b.tex, "tex", pBlur); U2(pBlur, "dir", 0.f, 1.f / rtB8a.h); Draw();
    }
    // 4) ambient occlusion
    if (useAO)
    {
        Pass(pAO, &rtAO, 0, 0, 0, rtAO.w, rtAO.h); Tex(0, depthTex, "depthTex", pAO); U2(pAO, "texel", invW, invH);
        U1(pAO, "nearZ", g_NearClip ? *g_NearClip : 0.9f); U1(pAO, "farZ", g_FarClip ? *g_FarClip : 3000.f);
        U1(pAO, "radius", C.AORadius); U1(pAO, "strength", C.AOStrength); U1(pAO, "aspect", (float)vw / vh); Draw();
    }

    // 5) composite straight back into the game's framebuffer
    float W = (float)OS_W(), H = (float)OS_H(); float sx = g_SunX ? *g_SunX : -1e6f, sy = g_SunY ? *g_SunY : -1e6f;
    float sunVis = C.Sun ? UpdateSunVisibility(W, H, dt, sx, sy) * C.SunIntensity : 0.f;
    float rain = (C.Rain && g_Rain) ? fminf(1.f, *g_Rain * C.RainAmount) : 0.f;
    bool outsideNow = CanSeeOut ? CanSeeOut() : true; if (!outsideNow) rain = 0.f;

    Pass(pComp, nullptr, fbD, vx, vy, vw, vh);
    Tex(0, rtScene.tex, "scene", pComp); Tex(1, rtB4a.tex, "bloomA", pComp); Tex(2, rtB8a.tex, "bloomB", pComp); Tex(3, rtAO.tex, "aoTex", pComp);
    U2(pComp, "texel", invW, invH); U1(pComp, "aspect", (float)vw / vh); U1(pComp, "time", (float)fmod(now, 1000.0));
    U1(pComp, "useBloom", useBloom ? 1.f : 0.f); U1(pComp, "bloomI", C.BloomIntensity); U1(pComp, "useAO", useAO ? 1.f : 0.f); U2(pComp, "aoTexel", 1.f / rtAO.w, 1.f / rtAO.h);
    bool g = C.Grading != 0; U1(pComp, "useGrade", g ? 1.f : 0.f); U1(pComp, "exposure", C.Exposure); U1(pComp, "contrast", C.Contrast);
    U1(pComp, "saturation", C.Saturation); U1(pComp, "vibrance", C.Vibrance); U1(pComp, "invGamma", 1.f / fmaxf(C.Gamma, 0.2f));
    U3(pComp, "shTint", C.ShadowR, C.ShadowG, C.ShadowB); U3(pComp, "hiTint", C.HighR, C.HighG, C.HighB); U1(pComp, "vignette", g ? C.Vignette : 0.f); U1(pComp, "sharpen", C.Sharpen);
    U2(pComp, "sunUV", sx / W, 1.f - sy / H); U1(pComp, "sunVis", sunVis); U3(pComp, "sunCol", C.SunR, C.SunG, C.SunB);
    U1(pComp, "sunSize", fmaxf(C.SunSize, 0.1f)); U1(pComp, "sunRays", C.SunRays); U1(pComp, "sunGhosts", C.SunGhosts);
    U1(pComp, "rain", rain); U1(pComp, "wet", C.WetLook); U1(pComp, "swapRB", C.SwapRB ? 1.f : 0.f);
    Draw();

    GLenum err = glGetError(); static int errLogged = 0; if (err != GL_NO_ERROR && errLogged++ < 5) LogF("GL error 0x%x after post pass", err);

    // ---- restore
    glBindVertexArray(vao);
    for (int i = 4; i >= 0; --i) { glActiveTexture(GL_TEXTURE0 + i); glBindTexture(GL_TEXTURE_2D, tb[i]); }
    glActiveTexture(actTex); glUseProgram(prog);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbD); glBindFramebuffer(GL_READ_FRAMEBUFFER, fbR); glViewport(vp[0], vp[1], vp[2], vp[3]);
    glColorMask(cm[0], cm[1], cm[2], cm[3]);
    if (eBlend) glEnable(GL_BLEND); if (eDepth) glEnable(GL_DEPTH_TEST); if (eCull) glEnable(GL_CULL_FACE); if (eScis) glEnable(GL_SCISSOR_TEST); if (eSten) glEnable(GL_STENCIL_TEST);
}

typedef void (*PostRender_t)();
static PostRender_t PostRender_orig = nullptr;
static void PostRender_hook()
{
    PostRender_orig();
    if (!C.Enabled || g_GLFailed) return;
    if (!g_GLReady) { g_GLReady = InitGL(); if (!g_GLReady) { g_GLFailed = true; return; } }
    RenderPost();
}

extern "C" __attribute__((visibility("default"))) void OnModLoad()
{
    g_Dir = DetectDir(); mkdir(g_Dir.c_str(), 0777); g_Log = fopen((g_Dir + "log.txt").c_str(), "w");
    LogF("SA_DOX 2.0 OnModLoad dir=%s", g_Dir.c_str()); LoadConfig();
    *(void**)&OS_W = (void*)ResolveExact("_Z17OS_ScreenGetWidthv"); *(void**)&OS_H = (void*)ResolveExact("_Z18OS_ScreenGetHeightv");
    *(void**)&CanSeeOut = (void*)ResolveExact("_ZN5CGame25CanSeeOutSideFromCurrAreaEv");
    *(void**)&RwFrameGetLTM_ = (void*)ResolveExact("_Z13RwFrameGetLTMP7RwFrame");
    *(void**)&ProcessLOS = (void*)ResolveExact("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    g_SunX = (float*)ResolveExact("_ZN8CCoronas10SunScreenXE"); g_SunY = (float*)ResolveExact("_ZN8CCoronas10SunScreenYE");
    g_SunBlockedByClouds = (uint8_t*)ResolveExact("_ZN8CCoronas18SunBlockedByCloudsE"); g_Rain = (float*)ResolveExact("_ZN8CWeather4RainE");
    g_NearClip = (float*)ResolveExact("_ZN5CDraw13ms_fNearClipZE"); g_FarClip = (float*)ResolveExact("_ZN5CDraw12ms_fFarClipZE");
    g_StoredIdx = (int*)ResolveExact("_ZN10CTimeCycle20m_CurrentStoredValueE"); g_VecToSun = (Vec3*)ResolveExact("_ZN10CTimeCycle13m_VectorToSunE"); g_Scene = (void**)ResolveExact("Scene");
    if (!OS_W || !OS_H) { LogF("OS_ScreenGet* missing - mod disabled"); return; }
    if (!g_SunX || !g_SunY || !g_StoredIdx || !g_VecToSun || !ProcessLOS || !g_Scene || !RwFrameGetLTM_) { LogF("sun symbols missing - sun effect off"); C.Sun = 0; }
    uintptr_t a = ResolveExact("_ZN12CPostEffects6RenderEv");
    if (!a) { LogF("CPostEffects::Render not found"); return; }
    aml->Hook((void*)a, (void*)PostRender_hook, (void**)&PostRender_orig);
    LogF("hooked CPostEffects::Render at %p", (void*)a);
}
