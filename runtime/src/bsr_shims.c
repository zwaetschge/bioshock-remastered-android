/*
 * bsr_shims.c - Clean-room Win32 shims specific to BioShock Remastered (BioshockHD.exe + fmodex.dll):
 *   - KERNEL32: GetWindowsDirectoryW, GetSystemDirectoryW, SetThreadExecutionState,
 *     lstrcmpA/W, GlobalAddAtomW/DeleteAtom/Free, MulDiv, ExpandEnvironmentStringsW,
 *     CreateProcessA/W, GetExitCodeProcess, OpenEventA, CreateWaitableTimerA/SetWaitableTimer,
 *     FindFirstFileExA
 *   - USER32: SetProp/GetProp/RemoveProp A/W, EnumDisplaySettingsW/ExW, ChangeDisplaySettingsExW,
 *     MapVirtualKeyW, GetMessageTime, ValidateRect, SetMenu, FlashWindow, FindWindowExA,
 *     CharLowerBuffA, RawInput stubs, CreateIconIndirect, WaitMessage, keybd_event
 *   - GDI32 / MSIMG32 / ADVAPI32 / ole32 / WINMM / MSACM32 / WSOCK32 extras for fmodex.dll & BioshockHD.exe
 */
#define _GNU_SOURCE
#include "tmrt.h"
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>
#include <time.h>

extern void tm_user32_get_screen(int *w, int *h);
static uint32_t bsr_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000ull);
}

/* ---- KERNEL32 ---- */
static void bsr_GetWindowsDirectoryW(void) {
    uint32_t buf = ARG(0), cap = ARG(1);
    const char *s = "C:\\Windows";
    uint32_t n = (uint32_t)strlen(s);
    if (buf && cap > n) { tm_u2w(s, buf, cap); RET(n, 2); }
    RET(n + 1, 2);
}
static void bsr_GetSystemDirectoryW(void) {
    uint32_t buf = ARG(0), cap = ARG(1);
    const char *s = "C:\\Windows\\System32";
    uint32_t n = (uint32_t)strlen(s);
    if (buf && cap > n) { tm_u2w(s, buf, cap); RET(n, 2); }
    RET(n + 1, 2);
}
static void bsr_SetThreadExecutionState(void) { RET(0x80000000u, 1); }
static void bsr_lstrcmpA(void) {
    const char *a = ARGS(0), *b = ARGS(1);
    if (!a) a = ""; if (!b) b = "";
    int r = strcmp(a, b);
    RET((uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0), 2);
}
static void bsr_lstrcmpW(void) {
    uint32_t a = ARG(0), b = ARG(1);
    if (!a && !b) RET(0, 2);
    if (!a) RET((uint32_t)-1, 2);
    if (!b) RET(1, 2);
    for (uint32_t i = 0;; i++) {
        uint16_t ca = rd16(a + i * 2u), cb = rd16(b + i * 2u);
        if (ca != cb) RET((uint32_t)(ca < cb ? -1 : 1), 2);
        if (!ca) RET(0, 2);
    }
}
static uint16_t g_next_atom = 0xC001u;
static void bsr_GlobalAddAtomW(void) { RET(g_next_atom++, 1); }
static void bsr_GlobalDeleteAtom(void) { RET(0, 1); }
static void bsr_GlobalFree(void) { RET(0, 1); }
static void bsr_MulDiv(void) {
    int64_t a = (int32_t)ARG(0), b = (int32_t)ARG(1), d = (int32_t)ARG(2);
    if (!d) RET((uint32_t)-1, 3);
    int64_t num = a * b;
    int64_t r = (num >= 0) ? (num + d / 2) / d : (num - d / 2) / d;
    RET((uint32_t)(int32_t)r, 3);
}
static void bsr_ExpandEnvironmentStringsW(void) {
    uint32_t src = ARG(0), dst = ARG(1), cap = ARG(2);
    char s[1024]; tm_w2u(src, s, sizeof s);
    uint32_t n = (uint32_t)strlen(s) + 1;
    if (dst && cap >= n) tm_u2w(s, dst, cap);
    RET(n, 3);
}
static void bsr_CreateProcessA(void) { RET(0, 10); }
static void bsr_CreateProcessW(void) { RET(0, 10); }
static void bsr_GetExitCodeProcess(void) { if (ARG(1)) wr32(ARG(1), 0); RET(1, 2); }
static void bsr_OpenEventA(void) { RET(0, 3); }
static void bsr_CreateWaitableTimerA(void) { RET(0x55440001u, 3); }
static void bsr_SetWaitableTimer(void) { RET(1, 6); }

/* ---- USER32 window properties (SetProp/GetProp/RemoveProp A/W) ---- */
typedef struct { uint32_t hwnd; char name[96]; uint32_t val; int used; } bsr_prop_t;
static bsr_prop_t g_props[256];
static pthread_mutex_t g_prop_mu = PTHREAD_MUTEX_INITIALIZER;

static void prop_key_a(uint32_t p, char *out, size_t cap) {
    if (p < 0x10000u) snprintf(out, cap, "#%u", p);
    else snprintf(out, cap, "%s", (const char *)G2H(p));
}
static void prop_key_w(uint32_t p, char *out, size_t cap) {
    if (p < 0x10000u) snprintf(out, cap, "#%u", p);
    else tm_w2u(p, out, cap);
}
static uint32_t prop_set(uint32_t hwnd, const char *key, uint32_t val) {
    pthread_mutex_lock(&g_prop_mu);
    int free_i = -1;
    for (int i = 0; i < 256; i++) {
        if (g_props[i].used && g_props[i].hwnd == hwnd && !strcasecmp(g_props[i].name, key)) {
            g_props[i].val = val; pthread_mutex_unlock(&g_prop_mu); return 1;
        }
        if (!g_props[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        g_props[free_i].used = 1; g_props[free_i].hwnd = hwnd;
        snprintf(g_props[free_i].name, sizeof g_props[free_i].name, "%s", key);
        g_props[free_i].val = val;
        pthread_mutex_unlock(&g_prop_mu); return 1;
    }
    pthread_mutex_unlock(&g_prop_mu); return 0;
}
static uint32_t prop_get(uint32_t hwnd, const char *key) {
    pthread_mutex_lock(&g_prop_mu);
    for (int i = 0; i < 256; i++) {
        if (g_props[i].used && g_props[i].hwnd == hwnd && !strcasecmp(g_props[i].name, key)) {
            uint32_t v = g_props[i].val; pthread_mutex_unlock(&g_prop_mu); return v;
        }
    }
    pthread_mutex_unlock(&g_prop_mu); return 0;
}
static uint32_t prop_rem(uint32_t hwnd, const char *key) {
    pthread_mutex_lock(&g_prop_mu);
    for (int i = 0; i < 256; i++) {
        if (g_props[i].used && g_props[i].hwnd == hwnd && !strcasecmp(g_props[i].name, key)) {
            uint32_t v = g_props[i].val; g_props[i].used = 0; pthread_mutex_unlock(&g_prop_mu); return v;
        }
    }
    pthread_mutex_unlock(&g_prop_mu); return 0;
}
static void bsr_SetPropA(void) { char k[96]; prop_key_a(ARG(1), k, sizeof k); RET(prop_set(ARG(0), k, ARG(2)), 3); }
static void bsr_SetPropW(void) { char k[96]; prop_key_w(ARG(1), k, sizeof k); RET(prop_set(ARG(0), k, ARG(2)), 3); }
static void bsr_GetPropA(void) { char k[96]; prop_key_a(ARG(1), k, sizeof k); RET(prop_get(ARG(0), k), 2); }
static void bsr_GetPropW(void) { char k[96]; prop_key_w(ARG(1), k, sizeof k); RET(prop_get(ARG(0), k), 2); }
static void bsr_RemovePropA(void) { char k[96]; prop_key_a(ARG(1), k, sizeof k); RET(prop_rem(ARG(0), k), 2); }
static void bsr_RemovePropW(void) { char k[96]; prop_key_w(ARG(1), k, sizeof k); RET(prop_rem(ARG(0), k), 2); }

/* ---- USER32 display / misc ---- */
static void bsr_enum_display_settings_w(int nargs) {
    uint32_t mode = ARG(1), dm = ARG(2);
    if (!dm) RET(0, nargs);
    int sw = 1280, sh = 720; tm_user32_get_screen(&sw, &sh);
    if (sw < 320 || sh < 240) { sw = 1280; sh = 720; }
    static const int modes[][2] = {
        {640, 480}, {800, 600}, {960, 720}, {1024, 768}, {1280, 960}, {1440, 1080}, {1600, 1200},
        {1080, 720}, {1440, 960},
        {1152, 720}, {1280, 800}, {1440, 900}, {1920, 1200},
        {960, 540}, {1280, 720}, {1600, 900}, {1920, 1080}
    };
    int mw = sw, mh = sh;
    if (mode != 0xFFFFFFFFu && mode != 0xFFFFFFFEu) {
        if (mode == 0) {
            mw = sw; mh = sh;
        } else {
            uint32_t n = 1;
            int found = 0;
            for (size_t k = 0; k < sizeof(modes) / sizeof(modes[0]); k++) {
                if (modes[k][0] == sw && modes[k][1] == sh) continue;
                if (modes[k][0] > sw || modes[k][1] > sh) continue;
                if (n++ == mode) { mw = modes[k][0]; mh = modes[k][1]; found = 1; break; }
            }
            if (!found) RET(0, nargs);
        }
    }
    /* DEVMODEW: dmSize at +68 (220), dmFields at +72, dmBitsPerPel at +168, dmPelsWidth at +172, dmPelsHeight at +176, dmDisplayFrequency at +184 */
    wr16(dm + 68, 220);
    wr32(dm + 72, 0x001C0000u | 0x00400000u);
    wr32(dm + 168, 32);
    wr32(dm + 172, (uint32_t)mw);
    wr32(dm + 176, (uint32_t)mh);
    wr32(dm + 184, 60);
    RET(1, nargs);
}
static void bsr_EnumDisplaySettingsW(void) { bsr_enum_display_settings_w(3); }
static void bsr_EnumDisplaySettingsExW(void) { bsr_enum_display_settings_w(4); }
static void bsr_ChangeDisplaySettingsExW(void) { RET(0, 5); }
static void bsr_MapVirtualKeyW(void) {
    uint32_t code = ARG(0), map = ARG(1);
    if (map == 2) RET(code, 2); /* MAPVK_VK_TO_CHAR */
    RET(code, 2);
}
static void bsr_GetMessageTime(void) { RET(bsr_now_ms(), 0); }
static void bsr_ValidateRect(void) { RET(1, 2); }
static void bsr_SetMenu(void) { RET(1, 2); }
static void bsr_FlashWindow(void) { RET(0, 2); }
static void bsr_FindWindowExA(void) { RET(0, 4); }
static void bsr_CreateIconIndirect(void) { RET(0x55550001u, 1); }
static void bsr_SetLayeredWindowAttributes(void) { RET(1, 4); }
static void bsr_GetLayeredWindowAttributes(void) { RET(0, 4); }
static void bsr_GetRawInputDeviceList(void) { if (ARG(1)) wr32(ARG(1), 0); RET(0, 3); }
static void bsr_GetRawInputDeviceInfoA(void) { RET(0, 4); }
static void bsr_GetRawInputData(void) { RET((uint32_t)-1, 5); }
static void bsr_CreateDialogParamA(void) { RET(0, 5); }
static void bsr_CreateDialogParamW(void) { RET(0, 5); }
static void bsr_GetDlgItem(void) { RET(0, 2); }
static void bsr_UnregisterHotKey(void) { RET(1, 2); }
static void bsr_WaitMessage(void) { RET(1, 0); }
static void bsr_keybd_event(void) { RET(0, 4); }
static void bsr_CharLowerBuffA(void) {
    uint32_t p = ARG(0), n = ARG(1);
    if (p) {
        char *s = (char *)G2H(p);
        for (uint32_t i = 0; i < n; i++) s[i] = (char)tolower((unsigned char)s[i]);
    }
    RET(n, 2);
}

/* ---- GDI32 / MSIMG32 / ADVAPI32 / ole32 / WINMM / MSACM32 / WSOCK32 ---- */
static void bsr_CreateDCW(void) { RET(0x55660001u, 4); }
static void bsr_TransparentBlt(void) { RET(1, 11); }
static void bsr_RegEnumKeyA(void) { RET(259u /* ERROR_NO_MORE_ITEMS */, 4); }
static void bsr_PropVariantClear(void) { if (ARG(0)) memset(G2H(ARG(0)), 0, 16); RET(0, 1); }
static void bsr_waveOutGetNumDevs(void) { RET(0, 0); } /* force FMOD Ex to DirectSound8! */
static void bsr_waveInGetNumDevs(void) { RET(0, 0); }
static void bsr_waveOutGetDevCapsW(void) { RET(2 /* MMSYSERR_BADDEVICEID */, 3); }
static void bsr_waveOutGetPosition(void) { RET(5 /* MMSYSERR_INVALHANDLE */, 3); }
static void bsr_waveInFail2(void) { RET(5, 2); }
static void bsr_waveInFail1(void) { RET(5, 1); }
static void bsr_waveInFail3(void) { RET(5, 3); }
static void bsr_waveInFail6(void) { RET(5, 6); }
static void bsr_mciSendCommandA(void) { RET(1, 4); }
static void bsr_acmFail(void) { RET(512 /* ACMERR_NOTPOSSIBLE */, 5); }
static void bsr_acmOpen(void) { RET(512, 8); }
static void bsr_acmSize(void) { RET(512, 4); }
static void bsr_acmPrep(void) { RET(512, 3); }
static void bsr_wsock_noop1(void) { RET(0, 1); }
static void bsr_wsock_noop5(void) { RET(0, 5); }

/* ---- UCRT extras for BioshockHD.exe ---- */
#ifndef RETC64
#define RETC64(v) do { uint64_t _r = (uint64_t)(v); g_eax = (uint32_t)_r; g_edx = (uint32_t)(_r >> 32); g_esp += 4u; return; } while (0)
#endif
static double bsr_arg_f64(int idx) {
    uint64_t u = (uint64_t)ARG(idx) | ((uint64_t)ARG(idx + 1) << 32);
    double d; memcpy(&d, &u, 8); return d;
}
static float bsr_arg_f32(int idx) {
    uint32_t u = ARG(idx);
    float f; memcpy(&f, &u, 4); return f;
}
static void bsr_ret_st0(double d) {
    fp_push_impl(g_st, &g_fp_top, d);
    g_esp += 4u;
}
static void bsr_wcspbrk(void) {
    uint32_t s = ARG(0), acc = ARG(1);
    if (!s || !acc) RETC(0);
    for (uint32_t p = s;; p += 2) {
        uint16_t ch = rd16(p);
        if (!ch) RETC(0);
        for (uint32_t q = acc; rd16(q); q += 2) {
            if (rd16(q) == ch) RETC(p);
        }
    }
}
static __thread uint32_t t_wcstok_next;
static void bsr_wcstok(void) {
    uint32_t s = ARG(0), delim = ARG(1);
    if (!s) s = t_wcstok_next;
    if (!s || !delim) RETC(0);
    while (rd16(s)) {
        int is_d = 0;
        for (uint32_t q = delim; rd16(q); q += 2) if (rd16(q) == rd16(s)) { is_d = 1; break; }
        if (!is_d) break;
        s += 2;
    }
    if (!rd16(s)) { t_wcstok_next = 0; RETC(0); }
    uint32_t tok = s;
    while (rd16(s)) {
        int is_d = 0;
        for (uint32_t q = delim; rd16(q); q += 2) if (rd16(q) == rd16(s)) { is_d = 1; break; }
        if (is_d) { wr16(s, 0); t_wcstok_next = s + 2; RETC(tok); }
        s += 2;
    }
    t_wcstok_next = 0;
    RETC(tok);
}
static void bsr_wcsupr(void) {
    uint32_t s = ARG(0);
    if (s) {
        for (uint32_t p = s; rd16(p); p += 2) {
            uint16_t ch = rd16(p);
            if (ch >= 'a' && ch <= 'z') wr16(p, ch - 32);
        }
    }
    RETC(s);
}
static void bsr_strtoull(void) {
    const char *s = ARGS(0);
    uint32_t ep = ARG(1);
    int base = (int)ARG(2);
    char *end = NULL;
    unsigned long long v = s ? strtoull(s, &end, base) : 0ull;
    if (ep && s) wr32(ep, end ? (ARG(0) + (uint32_t)(end - s)) : ARG(0));
    RETC64(v);
}
static void bsr_atoll(void) {
    const char *s = ARGS(0);
    RETC64(s ? (uint64_t)strtoll(s, NULL, 10) : 0ull);
}
static void bsr_fmin(void) { bsr_ret_st0(fmin(bsr_arg_f64(0), bsr_arg_f64(2))); }
static void bsr_fmax(void) { bsr_ret_st0(fmax(bsr_arg_f64(0), bsr_arg_f64(2))); }
static void bsr_fminf(void) { bsr_ret_st0((double)fminf(bsr_arg_f32(0), bsr_arg_f32(1))); }
static void bsr_fmaxf(void) { bsr_ret_st0((double)fmaxf(bsr_arg_f32(0), bsr_arg_f32(1))); }
static void bsr_log2f(void) { bsr_ret_st0((double)log2f(bsr_arg_f32(0))); }
static void bsr_copysign(void) { bsr_ret_st0(copysign(bsr_arg_f64(0), bsr_arg_f64(2))); }
static void bsr_strtime(void) {
    uint32_t dst = ARG(0);
    if (dst) {
        time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
        snprintf((char *)G2H(dst), 9, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    }
    RETC(dst);
}
static void bsr_strdate(void) {
    uint32_t dst = ARG(0);
    if (dst) {
        time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
        snprintf((char *)G2H(dst), 9, "%02d/%02d/%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_year % 100);
    }
    RETC(dst);
}
static void bsr_wstrtime(void) {
    uint32_t dst = ARG(0);
    if (dst) {
        time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
        char b[16]; snprintf(b, sizeof b, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
        tm_u2w(b, dst, 9);
    }
    RETC(dst);
}
static void bsr_wstrdate(void) {
    uint32_t dst = ARG(0);
    if (dst) {
        time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
        char b[16]; snprintf(b, sizeof b, "%02d/%02d/%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_year % 100);
        tm_u2w(b, dst, 9);
    }
    RETC(dst);
}
static void bsr_time32(void) {
    uint32_t now = (uint32_t)time(NULL);
    if (ARG(0)) wr32(ARG(0), now);
    RETC(now);
}
static void bsr_gmtime32(void) {
    static uint32_t g_tm_va = 0;
    if (!g_tm_va) g_tm_va = tm_galloc(64);
    time_t t = ARG(0) ? (time_t)(int32_t)rd32(ARG(0)) : time(NULL);
    struct tm tm; gmtime_r(&t, &tm);
    wr32(g_tm_va + 0, (uint32_t)tm.tm_sec); wr32(g_tm_va + 4, (uint32_t)tm.tm_min);
    wr32(g_tm_va + 8, (uint32_t)tm.tm_hour); wr32(g_tm_va + 12, (uint32_t)tm.tm_mday);
    wr32(g_tm_va + 16, (uint32_t)tm.tm_mon); wr32(g_tm_va + 20, (uint32_t)tm.tm_year);
    wr32(g_tm_va + 24, (uint32_t)tm.tm_wday); wr32(g_tm_va + 28, (uint32_t)tm.tm_yday);
    wr32(g_tm_va + 32, (uint32_t)tm.tm_isdst);
    RETC(g_tm_va);
}
static void bsr_mktime32(void) {
    uint32_t p = ARG(0);
    if (!p) RETC((uint32_t)-1);
    struct tm tm; memset(&tm, 0, sizeof tm);
    tm.tm_sec = (int)rd32(p + 0); tm.tm_min = (int)rd32(p + 4); tm.tm_hour = (int)rd32(p + 8);
    tm.tm_mday = (int)rd32(p + 12); tm.tm_mon = (int)rd32(p + 16); tm.tm_year = (int)rd32(p + 20);
    tm.tm_isdst = (int)rd32(p + 32);
    RETC((uint32_t)mktime(&tm));
}
static void bsr_heapchk(void) { RETC((uint32_t)-2 /* _HEAPOK */); }
extern void bsr_shim_D3DCompile(void);
extern void bsr_shim_D3DReflect(void);
static void bsr_d3dcompiler_fail7(void) {
    /* D3DPreprocess(pSrcData, SrcDataSize, pSourceName, pDefines, pInclude, ppCodeText, ppErrorMsgs) */
    if (ARG(5)) wr32(ARG(5), 0);
    if (ARG(6)) wr32(ARG(6), 0);
    TM_WARN("D3DPreprocess(size=%u) -> E_FAIL", ARG(1));
    RET(0x80004005u, 7);
}

/* ---- GDI32 / SHELL32 / COMDLG32 / COMCTL32 / OLEAUT32 / IMM32 ---- */
static uint32_t g_gdi_hdl = 0x55700001u;
static void bsr_gdi_CreateDIBitmap(void) { RET(g_gdi_hdl++, 6); }
static void bsr_gdi_CreateFontW(void) { RET(g_gdi_hdl++, 14); }
static void bsr_gdi_CreateSolidBrush(void) { RET(g_gdi_hdl++, 1); }
static void bsr_gdi_CreatePen(void) { RET(g_gdi_hdl++, 3); }
static void bsr_gdi_CreateBitmap(void) { RET(g_gdi_hdl++, 5); }
static void bsr_gdi_CreateRectRgn(void) { RET(g_gdi_hdl++, 4); }
static void bsr_gdi_CreateDIBSection(void) {
    uint32_t bmi = ARG(1), ppv = ARG(3);
    int32_t w = bmi ? (int32_t)rd32(bmi + 4) : 32;
    int32_t h = bmi ? (int32_t)rd32(bmi + 8) : 32;
    if (w < 0) w = -w; if (h < 0) h = -h;
    if (w < 1 || w > 4096) w = 32;
    if (h < 1 || h > 4096) h = 32;
    uint32_t pixels = tm_galloc((uint32_t)w * (uint32_t)h * 4u);
    if (ppv) wr32(ppv, pixels);
    RET(g_gdi_hdl++, 6);
}
static void bsr_gdi_GetObjectA(void) {
    uint32_t cb = ARG(1), buf = ARG(2);
    if (buf && cb >= 24) {
        memset(G2H(buf), 0, cb);
        wr32(buf + 4, 343);  /* bmWidth */
        wr32(buf + 8, 82);   /* bmHeight */
        wr32(buf + 12, 343 * 4);
        wr16(buf + 16, 1);
        wr16(buf + 18, 32);
    }
    RET(cb < 24 ? cb : 24, 3);
}
static void bsr_gdi_PatBlt(void) { RET(1, 6); }
static void bsr_gdi_BitBlt(void) { RET(1, 9); }
static void bsr_gdi_GetPixel(void) { RET(0, 3); }
static void bsr_gdi_LineTo(void) { RET(1, 3); }
static void bsr_gdi_Rectangle(void) { RET(1, 5); }
static void bsr_gdi_SetBkColor(void) { RET(0, 2); }
static void bsr_gdi_SetBkMode(void) { RET(1, 2); }
static void bsr_gdi_SetTextColor(void) { RET(0, 2); }
static void bsr_gdi_MoveToEx(void) { if (ARG(3)) { wr32(ARG(3), 0); wr32(ARG(3) + 4, 0); } RET(1, 4); }
static void bsr_gdi_ExtTextOutA(void) { RET(1, 8); }
static void bsr_gdi_TextOutW(void) { RET(1, 5); }
static void bsr_gdi_GetTextExtentPoint32(void) {
    uint32_t len = ARG(2), sz = ARG(3);
    if (sz) { wr32(sz, len * 8u); wr32(sz + 4, 16u); }
    RET(1, 4);
}
static void bsr_gdi_GetDeviceGammaRamp(void) {
    uint32_t p = ARG(1);
    if (p) {
        for (int ch = 0; ch < 3; ch++)
            for (int i = 0; i < 256; i++) wr16(p + (uint32_t)(ch * 256 + i) * 2u, (uint16_t)(i << 8));
    }
    RET(1, 2);
}
static void bsr_gdi_SetDeviceGammaRamp(void) { RET(1, 2); }
static void bsr_gdi_ChoosePixelFormat(void) { RET(1, 2); }
static void bsr_gdi_SetPixelFormat(void) { RET(1, 3); }
static void bsr_gdi_DescribePixelFormat(void) { RET(1, 4); }
static void bsr_gdi_SwapBuffers(void) { RET(1, 1); }
static void bsr_ret0_0(void) { RET(0, 0); }
static void bsr_ret0_1(void) { RET(0, 1); }
static void bsr_ret0_2(void) { RET(0, 2); }
static void bsr_ret0_3(void) { RET(0, 3); }
static void bsr_ret0_4(void) { RET(0, 4); }
static void bsr_ret0_5(void) { RET(0, 5); }
static void bsr_ret0_6(void) { RET(0, 6); }
static void bsr_ret0_7(void) { RET(0, 7); }
static void bsr_ret1_1(void) { RET(1, 1); }
static void bsr_ret1_2(void) { RET(1, 2); }
static void bsr_ret1_3(void) { RET(1, 3); }
static void bsr_ret1_4(void) { RET(1, 4); }
static uint32_t g_reg_msg = 0xC100u;
static void bsr_RegisterWindowMessage(void) { RET(g_reg_msg++, 1); }
static void bsr_GetClassInfoEx(void) {
    /* Return 0 (not registered yet) so UE registers its own window class cleanly */
    RET(0, 3);
}
uint32_t tm_call_wndproc(uint32_t proc, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
static void bsr_CallWindowProcA(void) {
    uint32_t wp = ARG(0), hw = ARG(1), msg = ARG(2), w = ARG(3), l = ARG(4);
    if (wp >= 0x10000u && (wp < TM_SHIM_BASE || wp >= TM_SHIM_BASE + TM_SHIM_MAX * TM_SHIM_STRIDE)) {
        uint32_t r = tm_call_wndproc(wp, hw, msg, w, l);
        RET(r, 5);
    }
    RET(0, 5);
}
static void bsr_GetWindowTextA(void) {
    uint32_t buf = ARG(1), cap = ARG(2);
    const char *s = "BioShock";
    if (buf && cap > 1) {
        size_t n = strlen(s); if (n >= cap) n = cap - 1;
        memcpy(G2H(buf), s, n); wr8(buf + (uint32_t)n, 0);
        RET((uint32_t)n, 3);
    }
    RET(0, 3);
}
static void bsr_GetKeyNameTextW(void) {
    uint32_t buf = ARG(1), cap = ARG(2);
    if (buf && cap > 1) { tm_u2w("Key", buf, cap); RET(3, 3); }
    RET(0, 3);
}
static void bsr_MsgWaitForMultipleObjects(void) {
    /* MsgWaitForMultipleObjects(nCount, pHandles, fWaitAll, dwMilliseconds, dwWakeMask) */
    uint32_t cnt = ARG(0), ms = ARG(3);
    if (cnt == 0 && ms > 0 && ms != 0xFFFFFFFFu) {
        struct timespec ts = { (time_t)(ms / 1000u), (long)((ms % 1000u) * 1000000u) };
        nanosleep(&ts, NULL);
    }
    RET(cnt /* WAIT_OBJECT_0 + nCount = message available */, 5);
}
static void bsr_SHGetSpecialFolderPathW(void) {
    uint32_t buf = ARG(1), csidl = ARG(2) & 0xFFu;
    const char *p = (csidl == 0x1Au /* CSIDL_APPDATA */)
        ? "C:\\Users\\Player\\AppData\\Roaming"
        : "C:\\Users\\Player\\Documents";
    if (buf) tm_u2w(p, buf, 260);
    RET(1, 4);
}
static void bsr_CreatePopupMenu(void) { RET(0x55900001u, 0); }
static void bsr_GetSysColorBrush(void) { RET(0x55910001u, 1); }
static void bsr_BeginDeferWindowPos(void) { RET(0x55920001u, 1); }
static void bsr_RtlGetDeviceFamilyInfoEnum(void) {
    uint32_t puap = ARG(0), pfam = ARG(1), pform = ARG(2);
    if (puap) { wr32(puap, 0); wr32(puap + 4, 0); }
    if (pfam) wr32(pfam, 3u /* DEVICEFAMILYINFOENUM_DESKTOP */);
    if (pform) wr32(pform, 0u);
    RET(0, 3);
}
static void bsr_imm_CreateContext(void) { RET(0x55800001u, 0); }
static void bsr_imm_GetContext(void) { RET(0x55800001u, 1); }
static void bsr_imm_ReleaseContext(void) { RET(1, 2); }
static void bsr_imm_AssociateContext(void) { RET(0x55800001u, 2); }
static void bsr_imm_GetCompositionStringW(void) { RET(0, 4); }
static void bsr_LoadIconA(void) { RET(0x55550002u, 2); }
static void bsr_SendMessageA(void) { RET(0, 4); }
static void bsr_OpenFile(void) { RET(0xFFFFFFFFu /* HFILE_ERROR */, 3); }
static void bsr_FindFirstFileExA(void) { RET(0xFFFFFFFFu /* INVALID_HANDLE_VALUE */, 6); }
static void bsr_ole_SysAllocString(void) {
    uint32_t s = ARG(0);
    if (!s) RET(0, 1);
    uint32_t n = 0;
    while (rd16(s + n * 2u)) n++;
    uint32_t b = tm_galloc(4 + (n + 1) * 2u);
    if (!b) RET(0, 1);
    wr32(b, n * 2u);
    memcpy(G2H(b + 4), G2H(s), (n + 1) * 2u);
    RET(b + 4, 1);
}
static void bsr_ole_SysFreeString(void) { RET(0, 1); }

static const tm_shim_def bsr_shims[] = {
    /* KERNEL32 */
    { "kernel32.dll", "GetWindowsDirectoryW", bsr_GetWindowsDirectoryW },
    { "kernel32.dll", "GetSystemDirectoryW", bsr_GetSystemDirectoryW },
    { "kernel32.dll", "SetThreadExecutionState", bsr_SetThreadExecutionState },
    { "kernel32.dll", "lstrcmpA", bsr_lstrcmpA },
    { "kernel32.dll", "lstrcmpW", bsr_lstrcmpW },
    { "kernel32.dll", "GlobalAddAtomW", bsr_GlobalAddAtomW },
    { "kernel32.dll", "GlobalDeleteAtom", bsr_GlobalDeleteAtom },
    { "kernel32.dll", "GlobalFree", bsr_GlobalFree },
    { "kernel32.dll", "MulDiv", bsr_MulDiv },
    { "kernel32.dll", "ExpandEnvironmentStringsW", bsr_ExpandEnvironmentStringsW },
    { "kernel32.dll", "CreateProcessA", bsr_CreateProcessA },
    { "kernel32.dll", "CreateProcessW", bsr_CreateProcessW },
    { "kernel32.dll", "GetExitCodeProcess", bsr_GetExitCodeProcess },
    { "kernel32.dll", "OpenEventA", bsr_OpenEventA },
    { "kernel32.dll", "CreateWaitableTimerA", bsr_CreateWaitableTimerA },
    { "kernel32.dll", "SetWaitableTimer", bsr_SetWaitableTimer },

    /* USER32 */
    { "user32.dll", "SetPropA", bsr_SetPropA },
    { "user32.dll", "SetPropW", bsr_SetPropW },
    { "user32.dll", "GetPropA", bsr_GetPropA },
    { "user32.dll", "GetPropW", bsr_GetPropW },
    { "user32.dll", "RemovePropA", bsr_RemovePropA },
    { "user32.dll", "RemovePropW", bsr_RemovePropW },
    { "user32.dll", "EnumDisplaySettingsW", bsr_EnumDisplaySettingsW },
    { "user32.dll", "EnumDisplaySettingsExW", bsr_EnumDisplaySettingsExW },
    { "user32.dll", "ChangeDisplaySettingsExW", bsr_ChangeDisplaySettingsExW },
    { "user32.dll", "MapVirtualKeyW", bsr_MapVirtualKeyW },
    { "user32.dll", "GetMessageTime", bsr_GetMessageTime },
    { "user32.dll", "ValidateRect", bsr_ValidateRect },
    { "user32.dll", "SetMenu", bsr_SetMenu },
    { "user32.dll", "FlashWindow", bsr_FlashWindow },
    { "user32.dll", "FindWindowExA", bsr_FindWindowExA },
    { "user32.dll", "CreateIconIndirect", bsr_CreateIconIndirect },
    { "user32.dll", "SetLayeredWindowAttributes", bsr_SetLayeredWindowAttributes },
    { "user32.dll", "GetLayeredWindowAttributes", bsr_GetLayeredWindowAttributes },
    { "user32.dll", "GetRawInputDeviceList", bsr_GetRawInputDeviceList },
    { "user32.dll", "GetRawInputDeviceInfoA", bsr_GetRawInputDeviceInfoA },
    { "user32.dll", "GetRawInputData", bsr_GetRawInputData },
    { "user32.dll", "CreateDialogParamA", bsr_CreateDialogParamA },
    { "user32.dll", "CreateDialogParamW", bsr_CreateDialogParamW },
    { "user32.dll", "GetDlgItem", bsr_GetDlgItem },
    { "user32.dll", "UnregisterHotKey", bsr_UnregisterHotKey },
    { "user32.dll", "WaitMessage", bsr_WaitMessage },
    { "user32.dll", "keybd_event", bsr_keybd_event },
    { "user32.dll", "CharLowerBuffA", bsr_CharLowerBuffA },

    /* GDI32 / MSIMG32 / ADVAPI32 / ole32 */
    { "gdi32.dll", "CreateDCW", bsr_CreateDCW },
    { "msimg32.dll", "TransparentBlt", bsr_TransparentBlt },
    { "advapi32.dll", "RegEnumKeyA", bsr_RegEnumKeyA },
    { "ole32.dll", "PropVariantClear", bsr_PropVariantClear },

    /* WINMM / MSACM32 / WSOCK32 (fmodex.dll) */
    { "winmm.dll", "waveOutGetNumDevs", bsr_waveOutGetNumDevs },
    { "winmm.dll", "waveInGetNumDevs", bsr_waveInGetNumDevs },
    { "winmm.dll", "waveOutGetDevCapsW", bsr_waveOutGetDevCapsW },
    { "winmm.dll", "waveOutGetPosition", bsr_waveOutGetPosition },
    { "winmm.dll", "waveInGetDevCapsA", bsr_waveOutGetDevCapsW },
    { "winmm.dll", "waveInGetDevCapsW", bsr_waveOutGetDevCapsW },
    { "winmm.dll", "waveInOpen", bsr_waveInFail6 },
    { "winmm.dll", "waveInClose", bsr_waveInFail1 },
    { "winmm.dll", "waveInStart", bsr_waveInFail1 },
    { "winmm.dll", "waveInReset", bsr_waveInFail1 },
    { "winmm.dll", "waveInPrepareHeader", bsr_waveInFail3 },
    { "winmm.dll", "waveInUnprepareHeader", bsr_waveInFail3 },
    { "winmm.dll", "waveInAddBuffer", bsr_waveInFail3 },
    { "winmm.dll", "mciSendCommandA", bsr_mciSendCommandA },
    { "msacm32.dll", "acmFormatSuggest", bsr_acmFail },
    { "msacm32.dll", "acmStreamOpen", bsr_acmOpen },
    { "msacm32.dll", "acmStreamSize", bsr_acmSize },
    { "msacm32.dll", "acmStreamPrepareHeader", bsr_acmPrep },
    { "msacm32.dll", "acmStreamUnprepareHeader", bsr_acmPrep },
    { "msacm32.dll", "acmStreamConvert", bsr_acmPrep },
    { "wsock32.dll", "#103", bsr_wsock_noop5 },
    { "wsock32.dll", "#108", bsr_wsock_noop1 },

    /* UCRT extras */
    { "msvcr100.dll", "wcspbrk", bsr_wcspbrk },
    { "msvcr100.dll", "wcstok", bsr_wcstok },
    { "msvcr100.dll", "_wcsupr", bsr_wcsupr },
    { "msvcr100.dll", "strtoull", bsr_strtoull },
    { "msvcr100.dll", "atoll", bsr_atoll },
    { "msvcr100.dll", "fmin", bsr_fmin },
    { "msvcr100.dll", "fmax", bsr_fmax },
    { "msvcr100.dll", "fminf", bsr_fminf },
    { "msvcr100.dll", "fmaxf", bsr_fmaxf },
    { "msvcr100.dll", "log2f", bsr_log2f },
    { "msvcr100.dll", "_copysign", bsr_copysign },
    { "msvcr100.dll", "_strtime", bsr_strtime },
    { "msvcr100.dll", "_strdate", bsr_strdate },
    { "msvcr100.dll", "_wstrtime", bsr_wstrtime },
    { "msvcr100.dll", "_wstrdate", bsr_wstrdate },
    { "msvcr100.dll", "_time32", bsr_time32 },
    { "msvcr100.dll", "_gmtime32", bsr_gmtime32 },
    { "msvcr100.dll", "_mktime32", bsr_mktime32 },
    { "msvcr100.dll", "_heapchk", bsr_heapchk },
    { "d3dcompiler_43.dll", "D3DReflect", bsr_shim_D3DReflect },
    { "d3dcompiler_43.dll", "D3DPreprocess", bsr_d3dcompiler_fail7 },
    { "d3dcompiler_43.dll", "D3DCompile", bsr_shim_D3DCompile },

    /* GDI32 */
    { "gdi32.dll", "CreateDIBitmap", bsr_gdi_CreateDIBitmap },
    { "gdi32.dll", "CreateFontW", bsr_gdi_CreateFontW },
    { "gdi32.dll", "CreateSolidBrush", bsr_gdi_CreateSolidBrush },
    { "gdi32.dll", "CreatePen", bsr_gdi_CreatePen },
    { "gdi32.dll", "CreateBitmap", bsr_gdi_CreateBitmap },
    { "gdi32.dll", "CreateRectRgn", bsr_gdi_CreateRectRgn },
    { "gdi32.dll", "CreateDIBSection", bsr_gdi_CreateDIBSection },
    { "gdi32.dll", "GetObjectA", bsr_gdi_GetObjectA },
    { "gdi32.dll", "PatBlt", bsr_gdi_PatBlt },
    { "gdi32.dll", "BitBlt", bsr_gdi_BitBlt },
    { "gdi32.dll", "GetPixel", bsr_gdi_GetPixel },
    { "gdi32.dll", "LineTo", bsr_gdi_LineTo },
    { "gdi32.dll", "Rectangle", bsr_gdi_Rectangle },
    { "gdi32.dll", "SetBkColor", bsr_gdi_SetBkColor },
    { "gdi32.dll", "SetBkMode", bsr_gdi_SetBkMode },
    { "gdi32.dll", "SetTextColor", bsr_gdi_SetTextColor },
    { "gdi32.dll", "MoveToEx", bsr_gdi_MoveToEx },
    { "gdi32.dll", "ExtTextOutA", bsr_gdi_ExtTextOutA },
    { "gdi32.dll", "TextOutW", bsr_gdi_TextOutW },
    { "gdi32.dll", "GetTextExtentPoint32A", bsr_gdi_GetTextExtentPoint32 },
    { "gdi32.dll", "GetTextExtentPoint32W", bsr_gdi_GetTextExtentPoint32 },
    { "gdi32.dll", "GetDeviceGammaRamp", bsr_gdi_GetDeviceGammaRamp },
    { "gdi32.dll", "SetDeviceGammaRamp", bsr_gdi_SetDeviceGammaRamp },
    { "gdi32.dll", "ChoosePixelFormat", bsr_gdi_ChoosePixelFormat },
    { "gdi32.dll", "SetPixelFormat", bsr_gdi_SetPixelFormat },
    { "gdi32.dll", "DescribePixelFormat", bsr_gdi_DescribePixelFormat },
    { "gdi32.dll", "SwapBuffers", bsr_gdi_SwapBuffers },

    /* SHELL32 / COMDLG32 / COMCTL32 / OLEAUT32 / IMM32 */
    { "shell32.dll", "DragFinish", bsr_ret0_1 },
    { "shell32.dll", "DragAcceptFiles", bsr_ret0_2 },
    { "shell32.dll", "DragQueryFileW", bsr_ret0_4 },
    { "shell32.dll", "DragQueryPoint", bsr_ret0_2 },
    { "shell32.dll", "Shell_NotifyIconA", bsr_ret1_2 },
    { "shell32.dll", "Shell_NotifyIconW", bsr_ret1_2 },
    { "shell32.dll", "SHGetSpecialFolderPathW", bsr_SHGetSpecialFolderPathW },
    { "user32.dll", "GetClassInfoExA", bsr_GetClassInfoEx },
    { "user32.dll", "GetClassInfoExW", bsr_GetClassInfoEx },
    { "user32.dll", "RegisterWindowMessageA", bsr_RegisterWindowMessage },
    { "user32.dll", "RegisterWindowMessageW", bsr_RegisterWindowMessage },
    { "user32.dll", "CallWindowProcA", bsr_CallWindowProcA },
    { "user32.dll", "GetWindowTextA", bsr_GetWindowTextA },
    { "user32.dll", "GetKeyNameTextW", bsr_GetKeyNameTextW },
    { "user32.dll", "MsgWaitForMultipleObjects", bsr_MsgWaitForMultipleObjects },
    { "user32.dll", "CreatePopupMenu", bsr_CreatePopupMenu },
    { "user32.dll", "DestroyMenu", bsr_ret1_1 },
    { "user32.dll", "AppendMenuW", bsr_ret1_4 },
    { "user32.dll", "CheckMenuItem", bsr_ret0_3 },
    { "user32.dll", "GetMenu", bsr_ret0_1 },
    { "user32.dll", "GetMenuItemCount", bsr_ret0_1 },
    { "user32.dll", "GetMenuItemInfoA", bsr_ret0_4 },
    { "user32.dll", "GetMenuItemInfoW", bsr_ret0_4 },
    { "user32.dll", "SetMenuItemInfoA", bsr_ret1_4 },
    { "user32.dll", "SetMenuItemInfoW", bsr_ret1_4 },
    { "user32.dll", "InsertMenuItemA", bsr_ret1_4 },
    { "user32.dll", "GetMenuState", bsr_ret0_3 },
    { "user32.dll", "GetSubMenu", bsr_ret0_2 },
    { "user32.dll", "LoadMenuA", bsr_ret0_2 },
    { "user32.dll", "LoadMenuW", bsr_ret0_2 },
    { "user32.dll", "TrackPopupMenu", bsr_ret0_7 },
    { "user32.dll", "AttachThreadInput", bsr_ret1_3 },
    { "user32.dll", "BeginDeferWindowPos", bsr_BeginDeferWindowPos },
    { "user32.dll", "EndDeferWindowPos", bsr_ret1_1 },
    { "user32.dll", "CreateDialogIndirectParamA", bsr_ret0_5 },
    { "user32.dll", "DialogBoxParamA", bsr_ret0_5 },
    { "user32.dll", "DialogBoxParamW", bsr_ret0_5 },
    { "user32.dll", "EndDialog", bsr_ret1_2 },
    { "user32.dll", "DefMDIChildProcA", bsr_ret0_4 },
    { "user32.dll", "DefMDIChildProcW", bsr_ret0_4 },
    { "user32.dll", "DrawEdge", bsr_ret1_4 },
    { "user32.dll", "DrawFocusRect", bsr_ret1_2 },
    { "user32.dll", "DrawIcon", bsr_ret1_4 },
    { "user32.dll", "DrawTextA", bsr_ret0_5 },
    { "user32.dll", "DrawTextW", bsr_ret0_5 },
    { "user32.dll", "DrawTextExA", bsr_ret0_6 },
    { "user32.dll", "DrawTextExW", bsr_ret0_6 },
    { "user32.dll", "EnumChildWindows", bsr_ret1_3 },
    { "user32.dll", "FillRect", bsr_ret1_3 },
    { "user32.dll", "FrameRect", bsr_ret1_3 },
    { "user32.dll", "GetClassLongW", bsr_ret0_2 },
    { "user32.dll", "SetClassLongA", bsr_ret0_3 },
    { "user32.dll", "SetClassLongW", bsr_ret0_3 },
    { "user32.dll", "GetDlgCtrlID", bsr_ret0_1 },
    { "user32.dll", "GetParent", bsr_ret0_1 },
    { "user32.dll", "SetParent", bsr_ret0_2 },
    { "user32.dll", "GetSysColor", bsr_ret0_1 },
    { "user32.dll", "GetSysColorBrush", bsr_GetSysColorBrush },
    { "user32.dll", "GetUpdateRect", bsr_ret0_3 },
    { "user32.dll", "MessageBeep", bsr_ret1_1 },
    { "user32.dll", "RedrawWindow", bsr_ret1_4 },
    { "user32.dll", "SendMessageTimeoutW", bsr_ret0_7 },
    { "user32.dll", "SetKeyboardState", bsr_ret1_1 },
    { "comdlg32.dll", "ChooseColorA", bsr_ret0_1 },
    { "comdlg32.dll", "GetSaveFileNameA", bsr_ret0_1 },
    { "comctl32.dll", "_TrackMouseEvent", bsr_ret1_1 },
    { "comctl32.dll", "#17", bsr_ret0_0 }, /* InitCommonControls(void) - 0 args! */
    { "oleaut32.dll", "#2", bsr_ole_SysAllocString },
    { "oleaut32.dll", "#6", bsr_ole_SysFreeString },
    { "imm32.dll", "ImmCreateContext", bsr_imm_CreateContext },
    { "imm32.dll", "ImmGetContext", bsr_imm_GetContext },
    { "imm32.dll", "ImmReleaseContext", bsr_imm_ReleaseContext },
    { "imm32.dll", "ImmAssociateContext", bsr_imm_AssociateContext },
    { "imm32.dll", "ImmGetCompositionStringW", bsr_imm_GetCompositionStringW },
    { "imm32.dll", "ImmDestroyContext", bsr_ret1_1 },
    { "user32.dll", "LoadIconA", bsr_LoadIconA },
    { "user32.dll", "SendMessageA", bsr_SendMessageA },
    { "kernel32.dll", "OpenFile", bsr_OpenFile },
    { "kernel32.dll", "FindFirstFileExA", bsr_FindFirstFileExA },
    { "ntdll.dll", "RtlGetDeviceFamilyInfoEnum", bsr_RtlGetDeviceFamilyInfoEnum },
};

void bsr_shims_register(void) {
    tm_register_shims(bsr_shims, sizeof bsr_shims / sizeof bsr_shims[0]);
}
