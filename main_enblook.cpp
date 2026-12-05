// ENBLook Android - a post-process pass over the finished frame (what the PC "ENB" look is made of in colour terms):
// bloom, sharpening, exposure/contrast/saturation, warm tint and vignette. It runs in OS_ScreenSwapBuffers, just before the frame is shown:
// the frame is copied to a texture and drawn back through a fragment shader. Settings are in ENBLook.ini and are re-read while the game runs.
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

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <time.h>
#include <set>
#include <string>
#include <vector>

MYMODCFG(net.enblook.mod, ENBLook Android, 0.1.0, Custom)

#define TAG "ENBLook"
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
    if (access(unprotected.c_str(), W_OK) == 0) return unprotected + "/ENBLook/";
    Dl_info info;
    if (dladdr((void*)&OnModLoad, &info) && info.dli_fname)
    {
        std::string p = info.dli_fname;
        size_t pos = p.rfind("/mods");
        if (pos != std::string::npos) return p.substr(0, pos) + "/ENBLook/";
    }
    return "/storage/emulated/0/Android/data/" + GetPackageName() + "/files/ENBLook/";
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

// ---------------------------------------------------------------- minimal OpenGL ES 2 declarations (loaded with dlsym)
typedef unsigned int GLenum; typedef unsigned int GLuint; typedef int GLint; typedef int GLsizei; typedef float GLfloat;
typedef unsigned char GLboolean; typedef char GLchar; typedef unsigned int GLbitfield; typedef void GLvoid; typedef intptr_t GLsizeiptr;
#define GL_TRUE 1
#define GL_FALSE 0
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE0 0x84C0
#define GL_FRAMEBUFFER 0x8D40
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#define GL_ARRAY_BUFFER 0x8892
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_VIEWPORT 0x0BA2
#define GL_SCISSOR_BOX 0x0C10
#define GL_SCISSOR_TEST 0x0C11
#define GL_DEPTH_TEST 0x0B71
#define GL_BLEND 0x0BE2
#define GL_CULL_FACE 0x0B44
#define GL_STENCIL_TEST 0x0B90
#define GL_DITHER 0x0BD0
#define GL_COLOR_WRITEMASK 0x0C23
#define GL_DEPTH_WRITEMASK 0x0B72
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_LINEAR 0x2601
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_RGB 0x1907
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FLOAT 0x1406
#define GL_TRIANGLE_STRIP 0x0005
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED 0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE 0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE 0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE 0x8625
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED 0x886A
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889F
#define GL_VERTEX_ATTRIB_ARRAY_POINTER 0x8645
#define GL_ERROR_NONE 0

#define GLF(ret, name, args) static ret (*name) args = nullptr;
GLF(void, p_glGetIntegerv, (GLenum, GLint*))
GLF(GLboolean, p_glIsEnabled, (GLenum))
GLF(void, p_glEnable, (GLenum))
GLF(void, p_glDisable, (GLenum))
GLF(void, p_glBindFramebuffer, (GLenum, GLuint))
GLF(void, p_glBindBuffer, (GLenum, GLuint))
GLF(void, p_glActiveTexture, (GLenum))
GLF(void, p_glBindTexture, (GLenum, GLuint))
GLF(void, p_glGenTextures, (GLsizei, GLuint*))
GLF(void, p_glTexParameteri, (GLenum, GLenum, GLint))
GLF(void, p_glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))
GLF(void, p_glCopyTexSubImage2D, (GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei))
GLF(void, p_glViewport, (GLint, GLint, GLsizei, GLsizei))
GLF(void, p_glScissor, (GLint, GLint, GLsizei, GLsizei))
GLF(void, p_glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))
GLF(void, p_glDepthMask, (GLboolean))
GLF(GLuint, p_glCreateShader, (GLenum))
GLF(void, p_glShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*))
GLF(void, p_glCompileShader, (GLuint))
GLF(void, p_glGetShaderiv, (GLuint, GLenum, GLint*))
GLF(void, p_glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))
GLF(GLuint, p_glCreateProgram, ())
GLF(void, p_glAttachShader, (GLuint, GLuint))
GLF(void, p_glBindAttribLocation, (GLuint, GLuint, const GLchar*))
GLF(void, p_glLinkProgram, (GLuint))
GLF(void, p_glGetProgramiv, (GLuint, GLenum, GLint*))
GLF(void, p_glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))
GLF(void, p_glUseProgram, (GLuint))
GLF(GLint, p_glGetUniformLocation, (GLuint, const GLchar*))
GLF(void, p_glUniform1i, (GLint, GLint))
GLF(void, p_glUniform2f, (GLint, GLfloat, GLfloat))
GLF(void, p_glUniform3f, (GLint, GLfloat, GLfloat, GLfloat))
GLF(void, p_glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat))
GLF(void, p_glEnableVertexAttribArray, (GLuint))
GLF(void, p_glDisableVertexAttribArray, (GLuint))
GLF(void, p_glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))
GLF(void, p_glGetVertexAttribiv, (GLuint, GLenum, GLint*))
GLF(void, p_glGetVertexAttribPointerv, (GLuint, GLenum, void**))
GLF(void, p_glDrawArrays, (GLenum, GLint, GLsizei))
GLF(GLenum, p_glGetError, ())

typedef void* EGLDisplay_; typedef void* EGLSurface_;
static EGLDisplay_ (*p_eglGetCurrentDisplay)() = nullptr;
static EGLSurface_ (*p_eglGetCurrentSurface)(int) = nullptr;
static unsigned (*p_eglQuerySurface)(EGLDisplay_, EGLSurface_, int, int*) = nullptr;
static bool LoadGL()
{
    void* he = dlopen("libEGL.so", RTLD_NOW);
    if (he) { *(void**)&p_eglGetCurrentDisplay = dlsym(he, "eglGetCurrentDisplay"); *(void**)&p_eglGetCurrentSurface = dlsym(he, "eglGetCurrentSurface"); *(void**)&p_eglQuerySurface = dlsym(he, "eglQuerySurface"); }
    if (!p_eglQuerySurface || !p_eglGetCurrentSurface || !p_eglGetCurrentDisplay) LOGE("EGL functions not found - the viewport size will be used");
    void* h = dlopen("libGLESv2.so", RTLD_NOW);
    if (!h) { LOGE("libGLESv2.so not found"); return false; }
    bool ok = true;
#define L(n) *(void**)&p_##n = dlsym(h, #n); if (!p_##n) { LOGE("missing GL function %s", #n); ok = false; }
    L(glGetIntegerv) L(glIsEnabled) L(glEnable) L(glDisable) L(glBindFramebuffer) L(glBindBuffer) L(glActiveTexture) L(glBindTexture) L(glGenTextures)
    L(glTexParameteri) L(glTexImage2D) L(glCopyTexSubImage2D) L(glViewport) L(glScissor) L(glColorMask) L(glDepthMask) L(glCreateShader) L(glShaderSource)
    L(glCompileShader) L(glGetShaderiv) L(glGetShaderInfoLog) L(glCreateProgram) L(glAttachShader) L(glBindAttribLocation) L(glLinkProgram) L(glGetProgramiv)
    L(glGetProgramInfoLog) L(glUseProgram) L(glGetUniformLocation) L(glUniform1i) L(glUniform2f) L(glUniform3f) L(glUniform4f) L(glEnableVertexAttribArray)
    L(glDisableVertexAttribArray) L(glVertexAttribPointer) L(glGetVertexAttribiv) L(glGetVertexAttribPointerv) L(glDrawArrays) L(glGetError)
#undef L
    return ok;
}

// ---------------------------------------------------------------- settings (ENBLook.ini, re-read every few seconds)
static int   g_Enabled = 1;
static float g_Bloom = 0.35f, g_Thr = 0.55f, g_Rad = 7.f, g_Sharp = 0.35f;
static float g_Expo = 1.0f, g_Contrast = 1.08f, g_Sat = 1.08f, g_Vig = 0.25f;
static float g_TintR = 1.03f, g_TintG = 1.0f, g_TintB = 0.95f;
static time_t g_IniTime = 0;
static void WriteIni()
{
    FILE* f = fopen((g_Dir + "ENBLook.ini").c_str(), "w"); if (!f) return;
    fprintf(f, "; ENBLook settings - saved changes are used within a few seconds, no restart needed\n[Settings]\nEnabled=1\n"
               "; glow of bright parts (0 = none, 0.35 default, 1 = strong)\nBloom=0.35\n; brightness (0..1) above which things glow\nBloomThreshold=0.55\n; glow size in pixels\nBloomRadius=7\n"
               "; sharpening (0 = none)\nSharpen=0.35\n; picture brightness / contrast / colour strength (1 = unchanged)\nExposure=1.0\nContrast=1.08\nSaturation=1.08\n"
               "; dark corners (0 = none)\nVignette=0.25\n; colour tint, 1 = unchanged (warm: red up, blue down)\nTintR=1.03\nTintG=1.0\nTintB=0.95\n");
    fclose(f);
}
static void LoadConfig()
{
    std::string path = g_Dir + "ENBLook.ini";
    struct stat st; if (stat(path.c_str(), &st) != 0) { WriteIni(); if (stat(path.c_str(), &st) != 0) return; }
    g_IniTime = st.st_mtime;
    FILE* f = fopen(path.c_str(), "r"); if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f))
    {
        char* p = line; while (*p == ' ' || *p == '\t') ++p;
        if (*p == ';' || *p == '[' || *p == '#') continue;
        char* eq = strchr(p, '='); if (!eq) continue; *eq = 0;
        std::string k = p; while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        float v = (float)atof(eq + 1);
#define K(n, var) if (!strcasecmp(k.c_str(), n)) { var = v; continue; }
        if (!strcasecmp(k.c_str(), "Enabled")) { g_Enabled = (int)v; continue; }
        K("Bloom", g_Bloom) K("BloomThreshold", g_Thr) K("BloomRadius", g_Rad) K("Sharpen", g_Sharp) K("Exposure", g_Expo) K("Contrast", g_Contrast)
        K("Saturation", g_Sat) K("Vignette", g_Vig) K("TintR", g_TintR) K("TintG", g_TintG) K("TintB", g_TintB)
#undef K
    }
    fclose(f);
    if (g_Rad < 1.f) g_Rad = 1.f; if (g_Rad > 40.f) g_Rad = 40.f;
}

// ---------------------------------------------------------------- the pass
static const char* kVS =
    "attribute vec2 a_pos; varying vec2 uv;\n"
    "void main(){ uv = a_pos * 0.5 + 0.5; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
static const char* kFS =
    "precision mediump float;\n"
    "varying vec2 uv; uniform sampler2D t; uniform vec2 px;\n"
    "uniform vec4 p0; uniform vec4 p1; uniform vec3 tint;\n"
    "void main(){\n"
    "  vec3 c = texture2D(t, uv).rgb;\n"
    "  vec3 bl = vec3(0.0); vec3 gl = vec3(0.0);\n"
    "  float r = p0.z;\n"
    "  for (int i = 0; i < 8; i++) {\n"
    "    float a = float(i) * 0.785398;\n"
    "    vec2 d = vec2(cos(a), sin(a)) * px;\n"
    "    vec3 s1 = texture2D(t, uv + d * r).rgb;\n"
    "    vec3 s2 = texture2D(t, uv + d * r * 2.6).rgb;\n"
    "    bl += s1;\n"
    "    gl += max(s1 - p0.y, 0.0) * 1.4 + max(s2 - p0.y, 0.0);\n"
    "  }\n"
    "  bl *= 0.125; gl *= 0.125 * 1.2;\n"
    "  c += (c - bl) * p0.w;\n"
    "  c += gl * p0.x * 2.0;\n"
    "  c *= p1.x * tint;\n"
    "  float l = dot(c, vec3(0.299, 0.587, 0.114));\n"
    "  c = mix(vec3(l), c, p1.z);\n"
    "  c = (c - 0.5) * p1.y + 0.5;\n"
    "  vec2 q = (uv - 0.5) * vec2(1.1, 1.0);\n"
    "  c *= 1.0 - p1.w * dot(q, q) * 2.0;\n"
    "  gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

static GLuint g_Prog = 0, g_Tex = 0;
static GLint g_uT, g_uPx, g_uP0, g_uP1, g_uTint;
static int g_TexW = 0, g_TexH = 0;
static bool g_Failed = false;
static int g_Frame = 0;

static GLuint Compile(GLenum type, const char* src)
{
    GLuint s = p_glCreateShader(type); p_glShaderSource(s, 1, &src, nullptr); p_glCompileShader(s);
    GLint ok = 0; p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512] = {0}; p_glGetShaderInfoLog(s, 511, nullptr, log); LOGE("shader compile failed: %s", log); return 0; }
    return s;
}
static bool BuildProgram()
{
    GLuint vs = Compile(GL_VERTEX_SHADER, kVS), fs = Compile(GL_FRAGMENT_SHADER, kFS);
    if (!vs || !fs) return false;
    g_Prog = p_glCreateProgram(); p_glAttachShader(g_Prog, vs); p_glAttachShader(g_Prog, fs);
    p_glBindAttribLocation(g_Prog, 0, "a_pos"); p_glLinkProgram(g_Prog);
    GLint ok = 0; p_glGetProgramiv(g_Prog, GL_LINK_STATUS, &ok);
    if (!ok) { char log[512] = {0}; p_glGetProgramInfoLog(g_Prog, 511, nullptr, log); LOGE("program link failed: %s", log); return false; }
    g_uT = p_glGetUniformLocation(g_Prog, "t"); g_uPx = p_glGetUniformLocation(g_Prog, "px");
    g_uP0 = p_glGetUniformLocation(g_Prog, "p0"); g_uP1 = p_glGetUniformLocation(g_Prog, "p1"); g_uTint = p_glGetUniformLocation(g_Prog, "tint");
    p_glGenTextures(1, &g_Tex);
    LOGI("shader ready: program %u texture %u", g_Prog, g_Tex);
    return true;
}

static void (*Swap_orig)() = nullptr;
static void Pass()
{
    GLint fb0 = 0; p_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb0);
    if (fb0 != 0) { static int n = 0; if (n < 5) { ++n; LOGI("frame skipped: framebuffer %d is bound at swap time", fb0); } return; }   // only the real screen is processed
    GLint vp[4]; p_glGetIntegerv(GL_VIEWPORT, vp);
    int w = vp[2], h = vp[3];
    if (p_eglQuerySurface)
    {
        EGLDisplay_ d = p_eglGetCurrentDisplay(); EGLSurface_ sf = p_eglGetCurrentSurface(0x3059 /* EGL_DRAW */);
        int sw = 0, sh = 0;
        if (d && sf && p_eglQuerySurface(d, sf, 0x3057 /* EGL_WIDTH */, &sw) && p_eglQuerySurface(d, sf, 0x3056 /* EGL_HEIGHT */, &sh) && sw > 64 && sh > 64) { w = sw; h = sh; }
    }
    int gvp[4] = { vp[0], vp[1], vp[2], vp[3] };
    vp[0] = 0; vp[1] = 0;
    if (w < 64 || h < 64) return;
    if (!g_Prog && !BuildProgram()) { g_Failed = true; return; }

    // ---- save the game's state
    GLint prog, arrBuf, elBuf, actTex, fbo, tex2d, sc[4], cm[4], dm;
    p_glGetIntegerv(GL_CURRENT_PROGRAM, &prog); p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &arrBuf); p_glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &elBuf);
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &actTex); p_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo); p_glGetIntegerv(GL_SCISSOR_BOX, sc);
    p_glGetIntegerv(GL_COLOR_WRITEMASK, cm); p_glGetIntegerv(GL_DEPTH_WRITEMASK, &dm);
    GLboolean eSc = p_glIsEnabled(GL_SCISSOR_TEST), eDe = p_glIsEnabled(GL_DEPTH_TEST), eBl = p_glIsEnabled(GL_BLEND), eCu = p_glIsEnabled(GL_CULL_FACE), eSt = p_glIsEnabled(GL_STENCIL_TEST), eDi = p_glIsEnabled(GL_DITHER);
    GLint aEn, aBuf, aSize, aType, aNorm, aStride; void* aPtr = nullptr;
    p_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &aEn); p_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &aBuf);
    p_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &aSize); p_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &aType);
    p_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &aNorm); p_glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &aStride);
    p_glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &aPtr);
    p_glActiveTexture(GL_TEXTURE0);
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2d);

    // ---- copy the frame, draw it back through the shader
    p_glBindTexture(GL_TEXTURE_2D, g_Tex);
    if (w != g_TexW || h != g_TexH)
    {
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
        g_TexW = w; g_TexH = h; LOGI("frame texture %dx%d (viewport %d,%d)", w, h, vp[0], vp[1]);
    }
    p_glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vp[0], vp[1], w, h);
    p_glDisable(GL_SCISSOR_TEST); p_glDisable(GL_DEPTH_TEST); p_glDisable(GL_BLEND); p_glDisable(GL_CULL_FACE); p_glDisable(GL_STENCIL_TEST); p_glDisable(GL_DITHER);
    p_glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); p_glDepthMask(GL_FALSE);
    p_glBindBuffer(GL_ARRAY_BUFFER, 0);
    static const GLfloat quad[8] = { -1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f };
    p_glUseProgram(g_Prog);
    p_glUniform1i(g_uT, 0); p_glUniform2f(g_uPx, 1.f / w, 1.f / h);
    p_glUniform4f(g_uP0, g_Bloom, g_Thr, g_Rad, g_Sharp); p_glUniform4f(g_uP1, g_Expo, g_Contrast, g_Sat, g_Vig); p_glUniform3f(g_uTint, g_TintR, g_TintG, g_TintB);
    p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    p_glViewport(0, 0, w, h);
    p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    p_glViewport(gvp[0], gvp[1], gvp[2], gvp[3]);

    // ---- put the game's state back
    p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)aBuf);
    if (aEn) { p_glVertexAttribPointer(0, aSize, (GLenum)aType, (GLboolean)aNorm, aStride, aPtr); p_glEnableVertexAttribArray(0); }
    else { p_glVertexAttribPointer(0, aSize ? aSize : 4, aType ? (GLenum)aType : GL_FLOAT, (GLboolean)aNorm, aStride, aPtr); p_glDisableVertexAttribArray(0); }
    p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)arrBuf);
    p_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)elBuf);
    p_glBindTexture(GL_TEXTURE_2D, (GLuint)tex2d); p_glActiveTexture((GLenum)actTex);
    p_glUseProgram((GLuint)prog);
    p_glColorMask(cm[0], cm[1], cm[2], cm[3]); p_glDepthMask((GLboolean)dm);
    if (eSc) p_glEnable(GL_SCISSOR_TEST); if (eDe) p_glEnable(GL_DEPTH_TEST); if (eBl) p_glEnable(GL_BLEND); if (eCu) p_glEnable(GL_CULL_FACE); if (eSt) p_glEnable(GL_STENCIL_TEST); if (eDi) p_glEnable(GL_DITHER);
    p_glScissor(sc[0], sc[1], sc[2], sc[3]);
    GLenum e = p_glGetError(); if (e != GL_ERROR_NONE && g_Frame < 600) LOGE("GL error 0x%x after the pass", e);
}

static void Swap_hook()
{
    ++g_Frame;
    if (g_Enabled && !g_Failed && g_Frame > 120) Pass();
    if ((g_Frame % 180) == 0) { struct stat st; if (stat((g_Dir + "ENBLook.ini").c_str(), &st) == 0 && st.st_mtime != g_IniTime) { LoadConfig(); LOGI("settings re-read: enabled=%d bloom=%.2f thr=%.2f rad=%.1f sharp=%.2f expo=%.2f contrast=%.2f sat=%.2f vig=%.2f tint=%.2f/%.2f/%.2f", g_Enabled, g_Bloom, g_Thr, g_Rad, g_Sharp, g_Expo, g_Contrast, g_Sat, g_Vig, g_TintR, g_TintG, g_TintB); } }
    Swap_orig();
}

extern "C" __attribute__((visibility("default"))) void OnModLoad()
{
    g_Dir = DetectDir();
    mkdir(g_Dir.c_str(), 0777);
    g_Log = fopen((g_Dir + "log.txt").c_str(), "w");
    LOGI("ENBLook OnModLoad, dir=%s", g_Dir.c_str());
    LoadConfig();
    LOGI("settings: enabled=%d bloom=%.2f thr=%.2f rad=%.1f sharp=%.2f expo=%.2f contrast=%.2f sat=%.2f vig=%.2f tint=%.2f/%.2f/%.2f", g_Enabled, g_Bloom, g_Thr, g_Rad, g_Sharp, g_Expo, g_Contrast, g_Sat, g_Vig, g_TintR, g_TintG, g_TintB);
    if (!LoadGL()) return;
    Install("_Z20OS_ScreenSwapBuffersv", (void*)Swap_hook, &Swap_orig);
}
