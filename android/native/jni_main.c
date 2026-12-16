/* JNI host for BioShock Remastered (Win32 D3D11 -> DXVK Native -> Vulkan on Android arm64-v8a). */
#define _GNU_SOURCE
#include "tmrt.h"
#ifdef AC_LAZY_JIT
#include "ac_jit.h"
#endif
#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <pthread.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_status[512] = "";
#define TAIL_LINES 60
static char g_tail[TAIL_LINES][256];
static int g_tail_n;
static char g_paths[4][1024];
static FILE *g_logfile;
static int g_boot_ok_marked = 0;

static void log_sink(int level, const char *line) {
    int prio = level == TM_LOG_ERR ? ANDROID_LOG_ERROR : level == TM_LOG_WARN ? ANDROID_LOG_WARN : ANDROID_LOG_INFO;
    __android_log_print(prio, "BioShockRemastered", "[%u] %s", tm_thread_id(), line);
    pthread_mutex_lock(&g_mu);
    snprintf(g_tail[g_tail_n % TAIL_LINES], 256, "%s", line);
    g_tail_n++;
    if (g_logfile) { fprintf(g_logfile, "[%u] %s\n", tm_thread_id(), line); fflush(g_logfile); }
    pthread_mutex_unlock(&g_mu);
}
static void status_sink(const char *line) {
    pthread_mutex_lock(&g_mu);
    snprintf(g_status, sizeof g_status, "%s", line);
    pthread_mutex_unlock(&g_mu);
}

void tm_dxvk_log(int level, const char *line) {
    if (!line || !*line) return;
    int prio = level >= 3 ? ANDROID_LOG_ERROR : level == 2 ? ANDROID_LOG_WARN : ANDROID_LOG_INFO;
    __android_log_print(prio, "DXVK", "%s", line);
    if (level >= 2) {
        pthread_mutex_lock(&g_mu);
        if (g_logfile) { fprintf(g_logfile, "[dxvk] %s\n", line); fflush(g_logfile); }
        pthread_mutex_unlock(&g_mu);
    }
}

static void log_host_addr(const char *what, uintptr_t a) {
    Dl_info di; memset(&di, 0, sizeof di);
    if (a && dladdr((void *)a, &di) && di.dli_fname) {
        const char *base = strrchr(di.dli_fname, '/');
        TM_ERR("host %s %p = %s+%#lx (nearest exported symbol %s+%#lx)", what, (void *)a, base ? base + 1 : di.dli_fname,
               (unsigned long)(a - (uintptr_t)di.dli_fbase), di.dli_sname ? di.dli_sname : "?",
               di.dli_saddr ? (unsigned long)(a - (uintptr_t)di.dli_saddr) : 0ul);
    } else {
        uintptr_t start = 0;
        uint32_t gva = a ? ac_jit_guest_for_host(a, &start) : 0;
        if (gva) {
            TM_ERR("host %s %p in JIT code: compiled guest function %08X + host offset %#lx", what, (void *)a, gva,
                   (unsigned long)(a - start));
            /* the arm64 words around it (24 before, 4 after), to read the faulting access */
            char words[24 * 9 + 8 * 9 + 8]; int n = 0;
            const uint32_t *w = (const uint32_t *)(a & ~(uintptr_t)3);
            for (int i = -24; i <= 4; i++) {
                if ((uintptr_t)(w + i) < start) continue;
                n += snprintf(words + n, sizeof words - n, i == 0 ? " [%08x]" : " %08x", w[i]);
                if (n > (int)sizeof words - 12) break;
            }
            TM_ERR("host %s code:%s", what, words);
        }
        else
            TM_ERR("host %s %p (JIT code or anonymous memory)", what, (void *)a);
    }
}

static void on_signal(int sig, siginfo_t *si, void *uc) {
    uintptr_t a = (uintptr_t)si->si_addr, b = (uintptr_t)g_mem_base;
    char msg[256];
    uint32_t fn = tm_cpu_bound() ? g_cur_func : 0;
    if (a >= b && a < b + 0x100000000ull)
        snprintf(msg, sizeof msg, "signal %d at guest address %08X in guest function %08X", sig, (unsigned)(a - b), fn);
    else
        snprintf(msg, sizeof msg, "signal %d at host address %p in guest function %08X", sig, si->si_addr, fn);
    status_sink(msg);
    TM_ERR("CRASH: %s", msg);
#if defined(__aarch64__)
    if (uc) {
        ucontext_t *u = (ucontext_t *)uc;
        log_host_addr("pc", (uintptr_t)u->uc_mcontext.pc);
        log_host_addr("lr", (uintptr_t)u->uc_mcontext.regs[30]);
        TM_ERR("host x0=%llx x1=%llx x2=%llx x3=%llx x4=%llx x5=%llx sp=%llx",
               (unsigned long long)u->uc_mcontext.regs[0], (unsigned long long)u->uc_mcontext.regs[1],
               (unsigned long long)u->uc_mcontext.regs[2], (unsigned long long)u->uc_mcontext.regs[3],
               (unsigned long long)u->uc_mcontext.regs[4], (unsigned long long)u->uc_mcontext.regs[5],
               (unsigned long long)u->uc_mcontext.sp);
    }
#endif
    tm_dump_state(msg);
    sleep(30);
    _exit(128 + sig);
}

static void fatal_hold(const char *why) {
    (void)why;
    for (;;) pause();
}

extern const char *acGetVulkanDriverSummary(void);
extern void acLoadCustomVulkanDriver(const char *tempDir);
extern void acMarkVulkanBootOk(void);
extern void acLoadFrameGen(const char *userDir, const char *tempDir);
void tm_user32_set_screen(int w, int h);

/* Settings that outlive a launch: <user dir>/env.txt, one NAME=VALUE per line ('#' starts a
 * comment). Read in nativeStart before anything looks at the environment, so that a switch of
 * the runtime or of the JIT (TM_PARALLEL_JIT, AC_JIT_STRONGMEM, BSR_LANG, ...) can be kept on a
 * device without an intent extra on every start. A line of the file wins over the launcher and
 * over the "env" extra. */
static char g_env_file_note[512];
static void load_env_file(const char *user_dir) {
    char ep[1100]; snprintf(ep, sizeof ep, "%s/env.txt", user_dir);
    FILE *f = fopen(ep, "r");
    if (!f) return;
    char line[1024]; size_t used = 0; int n = 0;
    while (fgets(line, sizeof line, f)) {
        char *k = line;
        while (*k == ' ' || *k == '\t') k++;
        char *e = k + strlen(k);
        while (e > k && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!*k || *k == '#') continue;
        char *eq = strchr(k, '=');
        if (!eq || eq == k) continue;
        *eq = 0;
        setenv(k, eq + 1, 1);
        __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "env.txt %s=%s", k, eq + 1);
        int w = snprintf(g_env_file_note + used, sizeof g_env_file_note - used, "%s%s=%s", n ? " " : "", k, eq + 1);
        if (w > 0 && (size_t)w < sizeof g_env_file_note - used) used += (size_t)w;
        n++;
    }
    fclose(f);
}

static void *boot(void *arg) {
    (void)arg;
    tm_path_set_roots(g_paths[1], g_paths[2], g_paths[3]);
    /* Remove stale UE2.5 Running.ini lock so forced closes never trigger a safe-mode dialog. */
    char run_ini[1200];
    snprintf(run_ini, sizeof run_ini, "%s/Users/Player/AppData/Roaming/BioshockHD/Bioshock/Running.ini", g_paths[2]);
    unlink(run_ini);
    /* Enable controller support by default in Bioshock.ini (PC Default.ini ships UseController=False)
     * so Android handheld gamepads and the on-screen TouchPad work out of the box. */
    {
        char bini[1200];
        snprintf(bini, sizeof bini, "%s/Users/Player/AppData/Roaming/BioshockHD/Bioshock/Bioshock.ini", g_paths[2]);
        FILE *fp = fopen(bini, "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            long sz = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            if (sz > 0 && sz < 512 * 1024) {
                char *buf = (char *)malloc((size_t)sz + 1);
                if (buf) {
                    size_t nr = fread(buf, 1, (size_t)sz, fp);
                    buf[nr] = 0;
                    fclose(fp); fp = NULL;
                    char *hit = strstr(buf, "UseController=False");
                    if (hit) {
                        FILE *wf = fopen(bini, "wb");
                        if (wf) {
                            char *p = buf;
                            while ((hit = strstr(p, "UseController=False")) != NULL) {
                                fwrite(p, 1, (size_t)(hit - p), wf);
                                fwrite("UseController=True", 1, 18, wf);
                                p = hit + 19;
                            }
                            fwrite(p, 1, strlen(p), wf);
                            fclose(wf);
                        }
                    }
                    free(buf);
                }
            }
            if (fp) fclose(fp);
        }
    }

    char lp[1100]; snprintf(lp, sizeof lp, "%s/bioshockremastered.log", g_paths[2]);
    g_logfile = fopen(lp, "w");
    TM_INFO("%s", acGetVulkanDriverSummary());
    if (g_env_file_note[0]) TM_INFO("env.txt: %s", g_env_file_note);
    int r = tm_run(g_paths[0]);
    tm_status("Guest entry returned %d", r);
    TM_INFO("Guest entry returned %d — exiting cleanly for restart", r);
    fflush(stdout); fflush(stderr);
    if (g_logfile) fflush(g_logfile);
    _exit(0);
    return NULL;
}

static void rumble_init(JNIEnv *env, jclass c);
void tm_wsi_set_render_size(uint32_t w, uint32_t h);

JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeStart(
    JNIEnv *env, jclass c, jstring exe, jstring game, jstring user, jstring temp) {
    (void)c;
    jstring s[4] = { exe, game, user, temp };
    for (int i = 0; i < 4; i++) {
        const char *u = (*env)->GetStringUTFChars(env, s[i], NULL);
        snprintf(g_paths[i], 1024, "%s", u);
        (*env)->ReleaseStringUTFChars(env, s[i], u);
    }
    load_env_file(g_paths[2]);
    const char *er = getenv("BSR_RES");
    if (er && *er) {
        int rw = 0, rh = 0;
        if (sscanf(er, "%dx%d", &rw, &rh) == 2 && rw >= 320 && rh >= 240) {
            tm_user32_set_screen(rw, rh);
            tm_wsi_set_render_size((uint32_t)rw, (uint32_t)rh);
        }
    }
    char marker[1100], fb[1100];
    snprintf(marker, sizeof marker, "%s/.vk_boot_pending", g_paths[2]);
    snprintf(fb, sizeof fb, "%s/.vk_boot_fallback", g_paths[2]);
    setenv("BSR_VK_BOOT_MARKER", marker, 1);
    setenv("BSR_VK_FALLBACK_MARKER", fb, 1);
    acLoadCustomVulkanDriver(g_paths[3]);

    char cache_dir[1100];
    snprintf(cache_dir, sizeof cache_dir, "%s/dxvk_cache", g_paths[2]);
    setenv("DXVK_LOG_PATH", g_paths[2], 1);
    setenv("DXVK_STATE_CACHE_PATH", cache_dir, 1);
    if (!getenv("DXVK_CONFIG_FILE")) {
        char cp[1100]; snprintf(cp, sizeof cp, "%s/dxvk-bsr.conf", g_paths[2]);
        FILE *cf = fopen(cp, "w");
        if (cf) {
            fputs("d3d11.invariantPosition = True\nd3d11.floatControls = False\nd3d11.maxFrameLatency = 2\ndxvk.numCompilerThreads = 2\n", cf);
            fclose(cf);
            setenv("DXVK_CONFIG_FILE", cp, 1);
        }
    }
    {
        char ep[1100]; snprintf(ep, sizeof ep, "%s/stderr.log", g_paths[2]);
        if (freopen(ep, "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 0);
    }
    acLoadFrameGen(g_paths[2], g_paths[3]);
    tm_log_sink = log_sink;
    tm_status_sink = status_sink;
    rumble_init(env, c);
    tm_fatal_hook = fatal_hold;
    if (getenv("TM_TRACE")) tm_log_level = TM_LOG_TRACE;
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGFPE, &sa, NULL);
    pthread_attr_t a; pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256u << 20);
    pthread_t t; pthread_create(&t, &a, boot, NULL);
    pthread_attr_destroy(&a);
}

JNIEXPORT jstring JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeStatus(JNIEnv *env, jclass c) {
    (void)c;
    pthread_mutex_lock(&g_mu);
    jstring r = (*env)->NewStringUTF(env, g_status);
    pthread_mutex_unlock(&g_mu);
    return r;
}

JNIEXPORT jstring JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeLogTail(JNIEnv *env, jclass c) {
    (void)c;
    static char buf[TAIL_LINES * 258];
    pthread_mutex_lock(&g_mu);
    size_t k = 0;
    int start = g_tail_n > TAIL_LINES ? g_tail_n - TAIL_LINES : 0;
    for (int i = start; i < g_tail_n; i++) k += (size_t)snprintf(buf + k, sizeof buf - k, "%s\n", g_tail[i % TAIL_LINES]);
    buf[k] = 0;
    pthread_mutex_unlock(&g_mu);
    return (*env)->NewStringUTF(env, buf);
}

/* ---- presentation target + input ---- */
void *tm_wsi_set_window(ANativeWindow *window);
uint32_t tm_gfx_present_count(void);
void tm_user32_set_fill(int on);

JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeSetSurface(JNIEnv *env, jclass c, jobject surface) {
    (void)c;
    ANativeWindow *w = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (w) {
        int ww = ANativeWindow_getWidth(w), hh = ANativeWindow_getHeight(w);
        const char *er = getenv("BSR_RES");
        int rw = ww, rh = hh;
        if (er && *er) { int tw = 0, th = 0; if (sscanf(er, "%dx%d", &tw, &th) == 2 && tw >= 320 && th >= 240) { rw = tw; rh = th; } }
        ANativeWindow_setBuffersGeometry(w, rw, rh, WINDOW_FORMAT_RGBA_8888);
        tm_user32_set_screen(rw, rh);
        tm_wsi_set_render_size((uint32_t)rw, (uint32_t)rh);
        tm_user32_set_fill(1);
        __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "surface %dx%d (render %dx%d)", ww, hh, rw, rh);
        int32_t (*set_rate)(ANativeWindow *, float, int8_t) =
            (int32_t (*)(ANativeWindow *, float, int8_t))dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
        const char *hz = getenv("TM_REFRESH_HZ");
        float rate = hz && *hz ? (float)atof(hz) : 60.0f;
        if (set_rate && rate > 0) set_rate(w, rate, 0);
    }
    tm_wsi_set_window(w);
    if (w) ANativeWindow_release(w);
}

int tm_saves_written(void);
JNIEXPORT jint JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeSavesWritten(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    return tm_saves_written();
}

JNIEXPORT jint JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativePresentCount(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    uint32_t n = tm_gfx_present_count();
    if (n > 0 && !g_boot_ok_marked) {
        g_boot_ok_marked = 1;
        acMarkVulkanBootOk();
    }
    return (jint)n;
}

JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativePad(
    JNIEnv *env, jclass c, jint index, jboolean connected, jint buttons, jint lt, jint rt, jint lx, jint ly, jint rx, jint ry) {
    (void)env; (void)c;
    tm_input_pad_slot(index, connected ? 1 : 0, (uint32_t)buttons, lt, rt, lx, ly, rx, ry);
}

static JavaVM *g_vm;
static jclass g_activity_class;
static jmethodID g_on_rumble;
static pthread_key_t g_jni_key;
static void jni_detach(void *p) { (void)p; if (g_vm) (*g_vm)->DetachCurrentThread(g_vm); }
static void rumble_sink(int pad, int low, int high) {
    if (!g_vm || !g_on_rumble) return;
    JNIEnv *e = NULL;
    if ((*g_vm)->GetEnv(g_vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_vm)->AttachCurrentThread(g_vm, &e, NULL) != JNI_OK) return;
        pthread_setspecific(g_jni_key, (void *)1);
    }
    (*e)->CallStaticVoidMethod(e, g_activity_class, g_on_rumble, pad, low, high);
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionClear(e);
}
static void rumble_init(JNIEnv *env, jclass c) {
    if (g_vm) return;
    (*env)->GetJavaVM(env, &g_vm);
    g_activity_class = (jclass)(*env)->NewGlobalRef(env, c);
    g_on_rumble = (*env)->GetStaticMethodID(env, c, "onRumble", "(III)V");
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); g_on_rumble = NULL; }
    pthread_key_create(&g_jni_key, jni_detach);
    tm_rumble_sink = rumble_sink;
}

__attribute__((weak)) void tm_gfx_set_max_fps(int fps);
JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeSetMaxFps(JNIEnv *env, jclass c, jint fps) {
    (void)env; (void)c;
    if (tm_gfx_set_max_fps) tm_gfx_set_max_fps(fps);
}

JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeMouse(JNIEnv *env, jclass c, jfloat nx, jfloat ny, jint buttons, jint wheel) {
    (void)env; (void)c;
    tm_input_mouse(nx, ny, buttons, wheel);
}

__attribute__((weak)) void tm_input_mouse_delta(int dx, int dy);
JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeLookDelta(JNIEnv *env, jclass c, jfloat dx, jfloat dy) {
    (void)env; (void)c;
    if (tm_input_mouse_delta) tm_input_mouse_delta((int)dx, (int)dy);
}

JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeKey(JNIEnv *env, jclass c, jint vk, jboolean down) {
    (void)env; (void)c;
    tm_input_key(vk, down ? 1 : 0);
}

void tm_wsi_pause(int paused, int wait_ms);
void tm_audio_pause(int paused);
JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativePause(JNIEnv *env, jclass c, jboolean paused) {
    (void)env; (void)c;
    __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "%s", paused ? "pause" : "resume");
    tm_wsi_pause(paused ? 1 : 0, 500);
    tm_audio_pause(paused ? 1 : 0);
}

JNIEXPORT void JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeSetEnv(JNIEnv *env, jclass c, jstring k, jstring v) {
    (void)c;
    const char *ks = (*env)->GetStringUTFChars(env, k, NULL), *vs = (*env)->GetStringUTFChars(env, v, NULL);
    setenv(ks, vs, 1);
    __android_log_print(ANDROID_LOG_INFO, "BioShockRemastered", "env %s=%s", ks, vs);
    (*env)->ReleaseStringUTFChars(env, k, ks); (*env)->ReleaseStringUTFChars(env, v, vs);
}

JNIEXPORT jboolean JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeIsLazyJit(JNIEnv *env, jclass c) {
    (void)env; (void)c;
#if defined(AC_LAZY_JIT) && !defined(AC_AOT_BUNDLE)
    return JNI_TRUE;
#else
    return JNI_FALSE;
#endif
}

JNIEXPORT jlongArray JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeJitStats(JNIEnv *env, jclass c) {
    (void)c;
    jlong vals[2] = { 0, 0 };
#ifdef AC_LAZY_JIT
    uint64_t comp = 0, cached = 0;
    ac_jit_stats(&comp, &cached);
    vals[0] = (jlong)comp;
    vals[1] = (jlong)cached;
#endif
    jlongArray arr = (*env)->NewLongArray(env, 2);
    if (arr) (*env)->SetLongArrayRegion(env, arr, 0, 2, vals);
    return arr;
}

JNIEXPORT jint JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeClearJitCache(JNIEnv *env, jclass c, jstring dir) {
    (void)c;
#ifdef AC_LAZY_JIT
    const char *ds = (*env)->GetStringUTFChars(env, dir, NULL);
    int n = ac_jit_clear_cache(ds);
    (*env)->ReleaseStringUTFChars(env, dir, ds);
    return (jint)n;
#else
    (void)env; (void)dir;
    return 0;
#endif
}

JNIEXPORT jstring JNICALL Java_ch_plum_bioshockremastered_MainActivity_nativeVulkanDriverSummary(JNIEnv *env, jclass c) {
    (void)c;
    return (*env)->NewStringUTF(env, acGetVulkanDriverSummary());
}
