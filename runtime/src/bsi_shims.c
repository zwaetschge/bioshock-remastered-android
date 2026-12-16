/*
 * bsi_shims.c - Clean-room Win32 shims for Unreal Engine Win32 D3D11:
 *   - steam_api.dll (offline clean-room Steamworks SDK, AppID 8870, local Saves/)
 *   - msvcp140.dll (33 C++14 mutex / perf counter / iostream / throw helpers)
 *   - d3d9.dll (D3DPERF_* + minimal Direct3DCreate9 adapter probe stub)
 *   - d3dx11_43.dll (D3DX11CheckVersion)
 *   - nvcuda.dll (CUDA_ERROR_NO_DEVICE -> clean CPU APEX Clothing fallback)
 *   - crypt32.dll, advapi32.dll crypto/HwProfile, comctl32.dll, secur32.dll,
 *     imm32.dll, shlwapi.dll, rpcrt4.dll, psapi.dll, powrprof.dll, faultrep.dll,
 *     dbghelp.dll, ole32/oleaut32, kernel32/user32/gdi32/ws2_32 UE3 extras
 */
#define _GNU_SOURCE
#include "tmrt.h"
#include "tmcom.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>

/* ---------------------------------------------------------------- helpers */
static uint32_t make_vtable_obj(const char *iface, const char *const *names, const tm_shim_fn *fns, int count) {
    uint32_t vt = tm_galloc((uint32_t)count * 4u);
    uint32_t obj = tm_galloc(16);
    for (int i = 0; i < count; i++) {
        tm_shim_def d = { iface, names[i], fns[i] };
        tm_register_shims(&d, 1);
        wr32(vt + (uint32_t)i * 4u, tm_import_va(iface, names[i], 0));
    }
    wr32(obj, vt);
    return obj;
}

static void shim_ret0_0(void) { RET(0, 0); }
static void shim_ret0_1(void) { RET(0, 1); }
static void shim_ret0_2(void) { RET(0, 2); }
static void shim_ret0_3(void) { RET(0, 3); }
static void shim_ret0_4(void) { RET(0, 4); }
static void shim_ret0_5(void) { RET(0, 5); }
static void shim_ret0_6(void) { RET(0, 6); }
static void shim_ret0_7(void) { RET(0, 7); }
static void shim_ret0_8(void) { RET(0, 8); }
static void shim_ret0_9(void) { RET(0, 9); }
static void shim_ret1_0(void) { RET(1, 0); }
static void shim_ret1_1(void) { RET(1, 1); }
static void shim_ret1_2(void) { RET(1, 2); }
static void shim_ret1_3(void) { RET(1, 3); }
static void shim_ret1_4(void) { RET(1, 4); }
static void shim_ret1_5(void) { RET(1, 5); }
static void shim_ret1_7(void) { RET(1, 7); }
static void shim_ret1_10(void){ RET(1, 10); }
static void shim_retc0(void)  { RETC(0); }
#ifndef RETC64
#define RETC64(v) do { uint64_t _r64 = (uint64_t)(v); g_eax = (uint32_t)_r64; g_edx = (uint32_t)(_r64 >> 32); g_esp += 4u; return; } while (0)
#endif

/* ---------------------------------------------------------------- MSVCP140.dll */
/* MSVC 14 _Mtx_t in-situ mutex (48 bytes on x86-32). We store a host pthread_mutex_t* in a side table. */
#define BSI_MAX_MTX 2048
static pthread_mutex_t g_mtx_table_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t guest_va; pthread_mutex_t mu; int used; } g_mtx_slots[BSI_MAX_MTX];

static pthread_mutex_t *mtx_get(uint32_t gva, int create) {
    if (!gva) return NULL;
    pthread_mutex_lock(&g_mtx_table_mu);
    for (int i = 0; i < BSI_MAX_MTX; i++) {
        if (g_mtx_slots[i].used && g_mtx_slots[i].guest_va == gva) {
            pthread_mutex_unlock(&g_mtx_table_mu);
            return &g_mtx_slots[i].mu;
        }
    }
    if (create) {
        for (int i = 0; i < BSI_MAX_MTX; i++) {
            if (!g_mtx_slots[i].used) {
                pthread_mutexattr_t a;
                pthread_mutexattr_init(&a);
                pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
                pthread_mutex_init(&g_mtx_slots[i].mu, &a);
                pthread_mutexattr_destroy(&a);
                g_mtx_slots[i].guest_va = gva;
                g_mtx_slots[i].used = 1;
                pthread_mutex_unlock(&g_mtx_table_mu);
                return &g_mtx_slots[i].mu;
            }
        }
    }
    pthread_mutex_unlock(&g_mtx_table_mu);
    return NULL;
}

static void shim__Mtx_init_in_situ(void) {
    uint32_t m = ARG(0);
    if (m) { memset(G2H(m), 0, 48); mtx_get(m, 1); }
    RETC(0);
}
static void shim__Mtx_destroy_in_situ(void) {
    uint32_t m = ARG(0);
    if (m) {
        pthread_mutex_lock(&g_mtx_table_mu);
        for (int i = 0; i < BSI_MAX_MTX; i++) {
            if (g_mtx_slots[i].used && g_mtx_slots[i].guest_va == m) {
                pthread_mutex_destroy(&g_mtx_slots[i].mu);
                g_mtx_slots[i].used = 0;
                break;
            }
        }
        pthread_mutex_unlock(&g_mtx_table_mu);
    }
    RETC(0);
}
static void shim__Mtx_lock(void) {
    pthread_mutex_t *mu = mtx_get(ARG(0), 1);
    if (mu) {
        if (pthread_mutex_trylock(mu) != 0) {
            TM_BLOCKING_BEGIN();
            pthread_mutex_lock(mu);
            TM_BLOCKING_END();
        }
    }
    RETC(0); /* _Thrd_success */
}
static void shim__Mtx_unlock(void) {
    pthread_mutex_t *mu = mtx_get(ARG(0), 0);
    if (mu) pthread_mutex_unlock(mu);
    RETC(0);
}
static void shim__Query_perf_counter(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ticks = (uint64_t)ts.tv_sec * 10000000ull + (uint64_t)ts.tv_nsec / 100ull;
    RETC64(ticks);
}
static void shim__Query_perf_frequency(void) {
    RETC64(10000000ull);
}
static void shim_msvcp_throw_fatal(void) {
    TM_WARN("MSVCP140 throw helper invoked from %08X (arg0=%08X)", g_cur_func, ARG(0));
    RETC(0);
}
/* __thiscall iostream/streambuf/ios stubs (return this or 0/count) */
static void shim_this_ret0_0(void) { RET(0, 0); }
static void shim_this_ret0_1(void) { RET(0, 1); }
static void shim_this_ret0_2(void) { RET(0, 2); }
static void shim_this_ret_this_0(void) { RET(g_ecx, 0); }
static void shim_this_ret_this_1(void) { RET(g_ecx, 1); }
static void shim_this_ret_this_2(void) { RET(g_ecx, 2); }
static void shim_this_ret_this_3(void) { RET(g_ecx, 3); }
static void shim_this_sputc(void) { RET(ARG(0), 1); }
static void shim_this_sputn(void) {
    /* __int64 __thiscall sputn(const char *s, __int64 count): ARG(0)=s, ARG(1)=cnt_lo, ARG(2)=cnt_hi */
    uint64_t cnt = (uint64_t)ARG(1) | ((uint64_t)ARG(2) << 32);
    g_eax = (uint32_t)cnt;
    g_edx = (uint32_t)(cnt >> 32);
    g_esp += 4u + 3u * 4u;
}
static void shim_this_xsgetn(void) {
    g_eax = 0; g_edx = 0;
    g_esp += 4u + 3u * 4u;
}
static void shim_this_showmanyc(void) {
    g_eax = 0; g_edx = 0;
    g_esp += 4u;
}

/* ---------------------------------------------------------------- nvcuda.dll */
static void shim_cuda_nodev_2(void) { RET(100, 2); } /* CUDA_ERROR_NO_DEVICE */
static void shim_cuda_nodev_3(void) { RET(100, 3); }

/* ---------------------------------------------------------------- d3d9.dll + d3dx11_43.dll */
/* The game renders via D3D11; it only imports Direct3DCreate9 & D3DPERF_*
 * (for adapter/VRAM telemetry & profiler markers). Provide a clean IDirect3D9 probe stub. */
static void shim_D3DPERF_BeginEvent(void) { RET(0, 2); }
static void shim_D3DPERF_EndEvent(void)   { RET(0, 0); }
static void shim_D3DX11CheckVersion(void) { RET(1, 2); }

static void d3d9_qi(void) { uint32_t pp = ARG(2); if (pp) wr32(pp, ARG(0)); RET(0, 3); }
static void d3d9_addref(void) { RET(1, 1); }
static void d3d9_release(void) { RET(0, 1); }
static void d3d9_get_adapter_count(void) { RET(1, 1); }
static void d3d9_get_adapter_ident(void) {
    uint32_t dst = ARG(3);
    if (dst) {
        memset(G2H(dst), 0, 1100);
        strcpy((char *)G2H(dst + 0), "dxvk-vulkan.dll");
        strcpy((char *)G2H(dst + 512), "DXVK Vulkan Adapter");
        wr32(dst + 1068, 0x10DEu); /* VendorId */
        wr32(dst + 1072, 0x1B80u); /* DeviceId */
    }
    RET(0, 4);
}
extern void tm_user32_get_screen(int *w, int *h);
static const int g_d3d9_std_modes[][2] = {
    {640, 480}, {800, 600}, {960, 720}, {1024, 768}, {1280, 960}, {1440, 1080}, {1600, 1200},
    {1080, 720}, {1440, 960},
    {1152, 720}, {1280, 800}, {1440, 900}, {1920, 1200},
    {960, 540}, {1280, 720}, {1600, 900}, {1920, 1080}
};
static uint32_t d3d9_collect_modes(int out_modes[][2], uint32_t cap) {
    int sw = 1280, sh = 720;
    tm_user32_get_screen(&sw, &sh);
    if (sw < 320 || sh < 240) { sw = 1280; sh = 720; }
    uint32_t n = 0;
    if (n < cap) { out_modes[n][0] = sw; out_modes[n][1] = sh; n++; }
    for (size_t k = 0; k < sizeof(g_d3d9_std_modes) / sizeof(g_d3d9_std_modes[0]) && n < cap; k++) {
        int mw = g_d3d9_std_modes[k][0], mh = g_d3d9_std_modes[k][1];
        if (mw == sw && mh == sh) continue;
        if (mw > sw || mh > sh) continue;
        out_modes[n][0] = mw; out_modes[n][1] = mh; n++;
    }
    return n;
}
static void d3d9_get_adapter_mode_count(void) {
    int m[24][2];
    RET(d3d9_collect_modes(m, 24), 3);
}
static void d3d9_enum_adapter_modes(void) {
    uint32_t idx = ARG(3), out = ARG(4);
    int m[24][2];
    uint32_t cnt = d3d9_collect_modes(m, 24);
    if (idx >= cnt) RET(0x8876086Cu, 5); /* D3DERR_INVALIDCALL */
    if (out) { wr32(out + 0, (uint32_t)m[idx][0]); wr32(out + 4, (uint32_t)m[idx][1]); wr32(out + 8, 60); wr32(out + 12, 22); }
    RET(0, 5);
}
static void d3d9_get_adapter_display_mode(void) {
    uint32_t out = ARG(2);
    int sw = 1280, sh = 720;
    tm_user32_get_screen(&sw, &sh);
    if (sw < 320 || sh < 240) { sw = 1280; sh = 720; }
    if (out) { wr32(out + 0, (uint32_t)sw); wr32(out + 4, (uint32_t)sh); wr32(out + 8, 60); wr32(out + 12, 22); }
    RET(0, 3);
}
static void d3d9_get_adapter_monitor(void) { RET(1, 2); }
static void d3d9_get_device_caps(void) {
    uint32_t out = ARG(3);
    if (out) {
        memset(G2H(out), 0, 304);
        wr32(out + 0, 1); /* D3DDEVTYPE_HAL */
        wr32(out + 124, 4096); /* MaxTextureWidth */
        wr32(out + 128, 4096); /* MaxTextureHeight */
        wr32(out + 196, 0xFFFE0300u); /* VertexShaderVersion 3.0 */
        wr32(out + 204, 0xFFFF0300u); /* PixelShaderVersion 3.0 */
    }
    RET(0, 4);
}
static void d3d9_fail_create(void) { RET(0x8876086Cu, 7); } /* D3DERR_INVALIDCALL */

static uint32_t g_d3d9_stub_obj = 0;
static void shim_Direct3DCreate9(void) {
    if (!g_d3d9_stub_obj) {
        static const char *names[17] = {
            "QI", "AddRef", "Release", "RegisterSoftwareDevice",
            "GetAdapterCount", "GetAdapterIdentifier", "GetAdapterModeCount",
            "EnumAdapterModes", "GetAdapterDisplayMode", "CheckDeviceType",
            "CheckDeviceFormat", "CheckDeviceMultiSampleType", "CheckDepthStencilMatch",
            "CheckDeviceFormatConversion", "GetDeviceCaps", "GetAdapterMonitor",
            "CreateDevice"
        };
        static const tm_shim_fn fns[17] = {
            d3d9_qi, d3d9_addref, d3d9_release, shim_ret0_2,
            d3d9_get_adapter_count, d3d9_get_adapter_ident, d3d9_get_adapter_mode_count,
            d3d9_enum_adapter_modes, d3d9_get_adapter_display_mode, shim_ret0_6,
            shim_ret0_7, shim_ret0_7, shim_ret0_6,
            shim_ret0_5, d3d9_get_device_caps, d3d9_get_adapter_monitor,
            d3d9_fail_create
        };
        g_d3d9_stub_obj = make_vtable_obj("d3d9_probe.iface", names, fns, 17);
    }
    RET(g_d3d9_stub_obj, 1);
}

/* ---------------------------------------------------------------- ADVAPI32 / CRYPT32 / Secur32 / RPCRT4 */
static uint32_t g_crypt_prov = 0x56000001u;
static uint32_t g_crypt_hash_id = 0x56100001u;
typedef struct { uint32_t handle; uint32_t alg; uint32_t h1, h2, h3, h4; uint32_t len; } bsi_hash_t;
static bsi_hash_t g_hashes[64];

static void shim_CryptAcquireContextA(void) {
    uint32_t out = ARG(0);
    if (out) wr32(out, g_crypt_prov++);
    RET(1, 5);
}
static void shim_CryptReleaseContext(void) { RET(1, 2); }
static void shim_CryptGenRandom(void) {
    uint32_t len = ARG(1), buf = ARG(2);
    if (buf && len) {
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd >= 0) {
            ssize_t r = read(fd, G2H(buf), len);
            (void)r;
            close(fd);
        } else {
            uint8_t *p = (uint8_t *)G2H(buf);
            for (uint32_t i = 0; i < len; i++) p[i] = (uint8_t)(rand() & 0xFF);
        }
    }
    RET(1, 3);
}
static void shim_CryptCreateHash(void) {
    uint32_t alg = ARG(1), out = ARG(4);
    uint32_t h = g_crypt_hash_id++;
    bsi_hash_t *s = &g_hashes[h & 63];
    s->handle = h; s->alg = alg;
    s->h1 = 0x67452301u; s->h2 = 0xEFCDAB89u; s->h3 = 0x98BADCFEu; s->h4 = 0x10325476u;
    s->len = 0;
    if (out) wr32(out, h);
    RET(1, 5);
}
static void shim_CryptHashData(void) {
    uint32_t h = ARG(0), data = ARG(1), len = ARG(2);
    bsi_hash_t *s = &g_hashes[h & 63];
    if (s->handle == h && data && len) {
        const uint8_t *p = (const uint8_t *)G2H(data);
        for (uint32_t i = 0; i < len; i++) {
            s->h1 = (s->h1 ^ p[i]) * 16777619u;
            s->h2 = (s->h2 + p[i]) * 2654435761u;
            s->h3 ^= (s->h1 >> 7) ^ (s->h2 << 5);
            s->h4 += s->h3 ^ (uint32_t)i;
        }
        s->len += len;
    }
    RET(1, 4);
}
static void shim_CryptGetHashParam(void) {
    uint32_t h = ARG(0), param = ARG(1), data = ARG(2), plen = ARG(3);
    bsi_hash_t *s = &g_hashes[h & 63];
    if (param == 4) { /* HP_HASHSIZE */
        uint32_t sz = (s->alg == 0x8004) ? 20u : 16u;
        if (data && plen && rd32(plen) >= 4) wr32(data, sz);
        if (plen) wr32(plen, 4);
        RET(1, 5);
    }
    uint32_t sz = (s->alg == 0x8004) ? 20u : 16u;
    if (data && plen && rd32(plen) >= sz) {
        wr32(data + 0, s->h1); wr32(data + 4, s->h2);
        wr32(data + 8, s->h3); wr32(data + 12, s->h4);
        if (sz >= 20) wr32(data + 16, s->h1 ^ s->h4);
    }
    if (plen) wr32(plen, sz);
    RET(1, 5);
}
static void shim_CryptDestroyHash(void) { RET(1, 1); }
static void shim_GetCurrentHwProfileA(void) {
    uint32_t out = ARG(0);
    if (out) {
        memset(G2H(out), 0, 124);
        wr32(out, 1); /* DOCKINFO_UNDOCKED */
        strcpy((char *)G2H(out + 4), "{84000000-0000-0000-0000-000000000001}");
        strcpy((char *)G2H(out + 43), "Android");
    }
    RET(1, 1);
}
static void shim_GetUserNameW(void) {
    uint32_t buf = ARG(0), plen = ARG(1);
    const char *nm = "Player";
    uint32_t n = (uint32_t)strlen(nm) + 1;
    if (buf && plen && rd32(plen) >= n) {
        for (uint32_t i = 0; i < n; i++) wr16(buf + i * 2u, (uint16_t)(unsigned char)nm[i]);
        wr32(plen, n);
        RET(1, 2);
    }
    if (plen) wr32(plen, n);
    RET(0, 2);
}
static void shim_GetUserNameExA(void) {
    uint32_t buf = ARG(1), plen = ARG(2);
    const char *nm = "Player";
    uint32_t n = (uint32_t)strlen(nm);
    if (buf && plen && rd32(plen) > n) {
        memcpy(G2H(buf), nm, n + 1);
        wr32(plen, n);
        RET(1, 3);
    }
    if (plen) wr32(plen, n + 1);
    RET(0, 3);
}
static void shim_RegCreateKeyExW(void) {
    uint32_t phk = ARG(7), pdisp = ARG(8);
    if (phk) wr32(phk, 0x55100001u);
    if (pdisp) wr32(pdisp, 1);
    RET(0, 9);
}
static void shim_RegSetValueExW(void) { RET(0, 6); }
static void shim_RegDeleteValueW(void) { RET(0, 2); }
static void shim_RegQueryInfoKeyW(void) {
    for (int i = 3; i <= 10; i++) { uint32_t p = ARG(i); if (p) wr32(p, 0); }
    RET(0, 12);
}

/* ---------------------------------------------------------------- KERNEL32 / USER32 / GDI32 / MISC extras */
static void shim_CallNtPowerInformation(void) {
    uint32_t out_buf = ARG(3), out_len = ARG(4);
    if (out_buf && out_len) memset(G2H(out_buf), 0, out_len);
    RET(0, 5);
}
static void shim_GetProcessMemoryInfo(void) {
    uint32_t pmc = ARG(1), cb = ARG(2);
    if (pmc && cb >= 40) {
        memset(G2H(pmc), 0, cb);
        wr32(pmc + 0, cb);
        wr32(pmc + 12, 256u * 1024u * 1024u); /* WorkingSetSize */
        wr32(pmc + 32, 256u * 1024u * 1024u); /* PagefileUsage */
    }
    RET(1, 3);
}
static void shim_UuidCreate(void) {
    uint32_t u = ARG(0);
    static uint32_t seq = 1;
    if (u) {
        wr32(u + 0, 0x12345678u ^ seq++);
        wr32(u + 4, 0x9ABCDEF0u);
        wr32(u + 8, 0x11223344u);
        wr32(u + 12, 0x55667788u);
    }
    RET(0, 1);
}
static void shim_UuidToStringA(void) {
    uint32_t u = ARG(0), out = ARG(1);
    char buf[64];
    if (u) {
        snprintf(buf, sizeof buf, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 rd32(u), rd16(u + 4), rd16(u + 6),
                 rd8(u + 8), rd8(u + 9), rd8(u + 10), rd8(u + 11),
                 rd8(u + 12), rd8(u + 13), rd8(u + 14), rd8(u + 15));
    } else {
        strcpy(buf, "00000000-0000-0000-0000-000000000000");
    }
    if (out) wr32(out, tm_gstrdup(buf));
    RET(0, 2);
}
static void shim_RpcStringFreeA(void) {
    uint32_t p = ARG(0);
    if (p) wr32(p, 0);
    RET(0, 1);
}
static void shim_TaskDialog(void) {
    uint32_t pnBtn = ARG(7);
    if (pnBtn) wr32(pnBtn, 1); /* IDOK */
    RET(0, 8);
}
static void shim_PathFindFileNameW(void) {
    uint32_t p = ARG(0);
    if (!p) RET(0, 1);
    uint32_t last = p;
    for (uint32_t q = p; ; q += 2) {
        uint16_t c = rd16(q);
        if (!c) break;
        if (c == '\\' || c == '/') last = q + 2;
    }
    RET(last, 1);
}
static void shim_PathMatchSpecW(void) {
    char s[512], pat[256];
    tm_w2u(ARG(0), s, sizeof s);
    tm_w2u(ARG(1), pat, sizeof pat);
    if (!strcmp(pat, "*") || !strcmp(pat, "*.*")) RET(1, 2);
    /* simple suffix/glob match */
    if (pat[0] == '*') {
        size_t sl = strlen(s), pl = strlen(pat + 1);
        RET((sl >= pl && !strcasecmp(s + sl - pl, pat + 1)) ? 1u : 0u, 2);
    }
    RET(!strcasecmp(s, pat) ? 1u : 0u, 2);
}
static void shim_PathRemoveBlanksW(void) {
    uint32_t p = ARG(0);
    if (p) {
        size_t len = tm_wcslen(p);
        while (len > 0 && (rd16(p + (uint32_t)(len - 1) * 2u) == ' ' || rd16(p + (uint32_t)(len - 1) * 2u) == '\t'))
            wr16(p + (uint32_t)(--len) * 2u, 0);
    }
    RET(0, 1);
}
static void shim_InitializeCriticalSectionEx(void) {
    uint32_t cs = ARG(0);
    if (cs) memset(G2H(cs), 0, 24);
    RET(1, 3);
}
static void shim_GetLocaleInfoEx(void) {
    uint32_t lctype = ARG(1), buf = ARG(2), cch = ARG(3);
    const char *val = (lctype & 0xFFFF) == 0x000E ? "." : "en-US";
    uint32_t n = (uint32_t)strlen(val) + 1;
    if (buf && cch >= n) {
        for (uint32_t i = 0; i < n; i++) wr16(buf + i * 2u, (uint16_t)(unsigned char)val[i]);
    }
    RET(n, 4);
}
static void shim_InterlockedCompareExchange64(void) {
    /* __stdcall LONG64 InterlockedCompareExchange64(volatile LONG64 *dst, LONG64 exch, LONG64 cmp) */
    uint32_t dst = ARG(0);
    uint64_t exch = (uint64_t)ARG(1) | ((uint64_t)ARG(2) << 32);
    uint64_t cmp  = (uint64_t)ARG(3) | ((uint64_t)ARG(4) << 32);
    uint64_t old = 0;
    if (dst) {
        memcpy(&old, G2H(dst), 8);
        if (old == cmp) memcpy(G2H(dst), &exch, 8);
    }
    g_eax = (uint32_t)old;
    g_edx = (uint32_t)(old >> 32);
    g_esp += 4u + 5u * 4u;
}
/* Win32 Singly Linked Lists (SLIST_HEADER = 8 bytes on x86: Next @ +0, Depth @ +4, Sequence @ +6) */
static void shim_InitializeSListHead(void) {
    uint32_t h = ARG(0);
    if (h) { wr32(h, 0); wr32(h + 4, 0); }
    RET(0, 1);
}
static void shim_InterlockedPushEntrySList(void) {
    uint32_t h = ARG(0), entry = ARG(1);
    uint32_t old = 0;
    if (h && entry) {
        old = rd32(h);
        wr32(entry, old);
        wr32(h, entry);
        wr16(h + 4, (uint16_t)(rd16(h + 4) + 1));
        wr16(h + 6, (uint16_t)(rd16(h + 6) + 1));
    }
    RET(old, 2);
}
static void shim_InterlockedPopEntrySList(void) {
    uint32_t h = ARG(0), head = 0;
    if (h) {
        head = rd32(h);
        if (head) {
            wr32(h, rd32(head));
            uint16_t d = rd16(h + 4);
            if (d > 0) wr16(h + 4, (uint16_t)(d - 1));
            wr16(h + 6, (uint16_t)(rd16(h + 6) + 1));
        }
    }
    RET(head, 1);
}
static void shim_InterlockedFlushSList(void) {
    uint32_t h = ARG(0), head = 0;
    if (h) {
        head = rd32(h);
        wr32(h, 0);
        wr16(h + 4, 0);
        wr16(h + 6, (uint16_t)(rd16(h + 6) + 1));
    }
    RET(head, 1);
}
static void shim_VerSetConditionMask(void) {
    /* ULONGLONG __stdcall VerSetConditionMask(ULONGLONG mask, DWORD type, BYTE cond) */
    uint64_t mask = (uint64_t)ARG(0) | ((uint64_t)ARG(1) << 32);
    uint32_t type = ARG(2), cond = ARG(3) & 7u;
    for (int bit = 0; bit < 8; bit++) {
        if (type & (1u << bit)) mask |= (uint64_t)cond << (bit * 3);
    }
    g_eax = (uint32_t)mask;
    g_edx = (uint32_t)(mask >> 32);
    g_esp += 4u + 4u * 4u;
}
static void shim_VerifyVersionInfo(void) { RET(1, 4); }
static void shim_SetThreadIdealProcessor(void) { RET(0, 2); }
static void shim_GetComputerNameW(void) {
    uint32_t buf = ARG(0), plen = ARG(1);
    const char *nm = "ANDROID";
    uint32_t n = (uint32_t)strlen(nm);
    if (buf && plen && rd32(plen) > n) {
        for (uint32_t i = 0; i <= n; i++) wr16(buf + i * 2u, (uint16_t)(unsigned char)nm[i]);
        wr32(plen, n);
        RET(1, 2);
    }
    if (plen) wr32(plen, n + 1);
    RET(0, 2);
}
static void shim_GetComputerNameA(void) {
    uint32_t buf = ARG(0), plen = ARG(1);
    const char *nm = "ANDROID";
    uint32_t n = (uint32_t)strlen(nm);
    if (buf && plen && rd32(plen) > n) {
        memcpy(G2H(buf), nm, n + 1);
        wr32(plen, n);
        RET(1, 2);
    }
    if (plen) wr32(plen, n + 1);
    RET(0, 2);
}
static uint32_t g_next_mutex_h = 0x55200001u;
static void shim_CreateMutexW(void) { RET(g_next_mutex_h++, 3); }
static void shim_FormatMessageW(void) {
    uint32_t flags = ARG(0), buf = ARG(4), sz = ARG(5);
    const char *msg = "Error";
    if (flags & 0x0100u) {
        uint32_t s = tm_gwstrdup_utf8(msg);
        if (buf) wr32(buf, s);
        RET(5, 7);
    }
    if (buf && sz > 5) {
        for (uint32_t i = 0; i <= 5; i++) wr16(buf + i * 2u, (uint16_t)(unsigned char)msg[i]);
        RET(5, 7);
    }
    RET(0, 7);
}
static void shim_RtlCaptureContext(void) {
    uint32_t ctx = ARG(0);
    if (ctx) {
        memset(G2H(ctx), 0, 0x2CC);
        wr32(ctx + 0xB4, g_ebp);
        wr32(ctx + 0xC4, g_esp + 8);
    }
    RET(0, 1);
}
static void shim_RtlCaptureStackBackTrace(void) { RET(0, 4); }
static void shim_GetConsoleScreenBufferInfo(void) {
    uint32_t out = ARG(1);
    if (out) { memset(G2H(out), 0, 22); wr16(out + 0, 80); wr16(out + 2, 25); wr16(out + 14, 79); wr16(out + 16, 24); }
    RET(1, 2);
}
static void shim_CreateFileMappingA(void) {
    static uint32_t fm_h = 0x55300001u;
    RET(fm_h++, 6);
}
static void shim_GetFullPathNameA(void) {
    const char *src = ARGS(0); uint32_t n = ARG(1), buf = ARG(2), fp = ARG(3);
    if (!src) RET(0, 4);
    uint32_t len = (uint32_t)strlen(src);
    if (buf && n > len) {
        memcpy(G2H(buf), src, len + 1);
        if (fp) {
            const char *s = strrchr(src, '\\');
            if (!s) s = strrchr(src, '/');
            wr32(fp, s ? buf + (uint32_t)(s - src + 1) : buf);
        }
        RET(len, 4);
    }
    RET(len + 1, 4);
}
static void shim_MoveFileExA(void) {
    const char *a = ARGS(0), *b = ARGS(1);
    if (!a || !b) RET(0, 3);
    char ha[2048], hb[2048];
    tm_path_to_host(a, ha, sizeof ha);
    tm_path_to_host(b, hb, sizeof hb);
    RET(rename(ha, hb) == 0 ? 1u : 0u, 3);
}
static void shim_LocalAlloc(void) {
    uint32_t flags = ARG(0), sz = ARG(1);
    uint32_t p = tm_heap_alloc(tm_heap_process(), (flags & 0x40u) ? 8u : 0u, sz ? sz : 1u);
    RET(p, 2);
}
static void shim_GetEnvironmentVariableA(void) {
    const char *nm = ARGS(0); uint32_t buf = ARG(1), sz = ARG(2);
    if (!nm) { tm_set_last_error(203); RET(0, 3); }
    const char *val = getenv(nm);
    if (!val) { tm_set_last_error(203); RET(0, 3); }
    uint32_t len = (uint32_t)strlen(val);
    if (buf && sz > len) { memcpy(G2H(buf), val, len + 1); RET(len, 3); }
    RET(len + 1, 3);
}
extern uint32_t tm_wait_multiple(uint32_t n, const uint32_t *hs, int all, uint32_t ms);
static void shim_WaitForMultipleObjectsEx(void) {
    /* (DWORD nCount, const HANDLE *lpHandles, BOOL bWaitAll, DWORD dwMilliseconds, BOOL bAlertable) */
    uint32_t n = ARG(0), arr = ARG(1), hs[64];
    for (uint32_t i = 0; i < n && i < 64; i++) hs[i] = rd32(arr + 4u * i);
    uint32_t r = tm_wait_multiple(n, hs, ARG(2) != 0, ARG(3));
    RET(r, 5);
}
static void shim_PtInRect(void) {
    uint32_t prc = ARG(0);
    int32_t px = (int32_t)ARG(1), py = (int32_t)ARG(2);
    if (!prc) RET(0, 3);
    int32_t l = (int32_t)rd32(prc + 0), t = (int32_t)rd32(prc + 4);
    int32_t r = (int32_t)rd32(prc + 8), b = (int32_t)rd32(prc + 12);
    RET((px >= l && px < r && py >= t && py < b) ? 1u : 0u, 3);
}
static void shim_WindowFromPoint(void) { RET(0x00010001u, 2); }
static void shim_ShellExecuteA(void) { RET(33, 6); }

/* USER32 / GDI32 / OLE32 extras */
static uint32_t g_capture_hwnd = 0;
static void shim_CallWindowProcW(void) {
    uint32_t proc = ARG(0), hwnd = ARG(1), msg = ARG(2), wp = ARG(3), lp = ARG(4);
    uint32_t r = proc ? tm_call_guest(proc, 4, hwnd, msg, wp, lp) : 0;
    RET(r, 5);
}
static void shim_SetActiveWindow(void) { RET(ARG(0), 1); }
static void shim_GetCapture(void)      { RET(g_capture_hwnd, 0); }
static void shim_SetCapture(void)      { uint32_t prev = g_capture_hwnd; g_capture_hwnd = ARG(0); RET(prev, 1); }
static void shim_ReleaseCapture(void)  { g_capture_hwnd = 0; RET(1, 0); }
static void shim_GetClipCursor(void) {
    uint32_t r = ARG(0);
    if (r) { wr32(r + 0, 0); wr32(r + 4, 0); wr32(r + 8, 1280); wr32(r + 12, 720); }
    RET(1, 1);
}
static void shim_MapWindowPoints(void) { RET(0, 4); }
static void shim_GetMessageW(void) {
    uint32_t m = ARG(0);
    if (m) memset(G2H(m), 0, 28);
    RET(0, 4);
}
static void shim_GetWindowPlacement(void) {
    uint32_t wp = ARG(1);
    if (wp) {
        memset(G2H(wp), 0, 44);
        wr32(wp + 0, 44); wr32(wp + 8, 1);
        wr32(wp + 36, 1280); wr32(wp + 40, 720);
    }
    RET(1, 2);
}
static void shim_GetCursorInfo(void) {
    uint32_t ci = ARG(0);
    if (ci) {
        memset(G2H(ci), 0, 20);
        wr32(ci + 0, 20); wr32(ci + 4, 1); /* CURSOR_SHOWING */
        wr32(ci + 12, 640); wr32(ci + 16, 360);
    }
    RET(1, 1);
}
static void shim_GetKeyboardLayoutNameW(void) {
    uint32_t buf = ARG(0);
    const char *s = "00000409";
    if (buf) for (int i = 0; i <= 8; i++) wr16(buf + (uint32_t)i * 2u, (uint16_t)(unsigned char)s[i]);
    RET(1, 1);
}
static void shim_EnumDisplayDevicesW(void) {
    uint32_t dev_num = ARG(1), out = ARG(2);
    if (dev_num != 0 || !out) RET(0, 4);
    uint32_t cb = rd32(out);
    if (cb >= 840) {
        memset(G2H(out + 4), 0, cb - 4);
        const char *dn = "\\\\.\\DISPLAY1";
        const char *ds = "DXVK Vulkan Display";
        for (size_t i = 0; i <= strlen(dn); i++) wr16(out + 4 + (uint32_t)i * 2u, (uint16_t)(unsigned char)dn[i]);
        for (size_t i = 0; i <= strlen(ds); i++) wr16(out + 68 + (uint32_t)i * 2u, (uint16_t)(unsigned char)ds[i]);
        wr32(out + 324, 5); /* DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | PRIMARY_DEVICE */
    }
    RET(1, 4);
}
static void shim_GetAncestor(void) { RET(ARG(0), 2); }
static void shim_GetObjectW(void) {
    uint32_t sz = ARG(1), buf = ARG(2);
    if (buf && sz) memset(G2H(buf), 0, sz);
    RET(sz, 3);
}
static void shim_CreateFontIndirectW(void) { RET(0x55400001u, 1); }
static void shim_StringFromGUID2(void) {
    uint32_t guid = ARG(0), buf = ARG(1), cch = ARG(2);
    if (!guid || !buf || cch < 39) RET(0, 3);
    char s[48];
    snprintf(s, sizeof s, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             rd32(guid), rd16(guid + 4), rd16(guid + 6),
             rd8(guid + 8), rd8(guid + 9), rd8(guid + 10), rd8(guid + 11),
             rd8(guid + 12), rd8(guid + 13), rd8(guid + 14), rd8(guid + 15));
    for (int i = 0; i <= 38; i++) wr16(buf + (uint32_t)i * 2u, (uint16_t)(unsigned char)s[i]);
    RET(39, 3);
}
static void shim_inet_pton(void) {
    int af = (int)ARG(0); const char *src = ARGS(1); uint32_t dst = ARG(2);
    if (!src || !dst) RET(0, 3);
    int r = inet_pton(af == 23 ? AF_INET6 : AF_INET, src, G2H(dst));
    RET((uint32_t)r, 3);
}
static void shim_WSACreateEvent(void) {
    static uint32_t ev = 0x55500001u;
    RET(ev++, 0);
}
static void shim_WSACloseEvent(void) { RET(1, 1); }
static void shim_WSAIoctl(void) { RET(0xFFFFFFFFu, 9); } /* SOCKET_ERROR */

/* ---------------------------------------------------------------- steam_api.dll (BioShock Remastered, AppID 409710) */
static void bsi_saves_dir(char *out, size_t cap) {
    const char *env = getenv("BSR_SAVES_DIR");
    if (env && *env) snprintf(out, cap, "%s", env);
    else snprintf(out, cap, "%s/Saves", g_user_dir);
    mkdir(out, 0755);
}
static void bsi_save_path(const char *name, char *out, size_t cap) {
    char base[1024];
    bsi_saves_dir(base, sizeof base);
    const char *p = name ? name : "save.bin";
    while (*p == '/' || *p == '\\') p++;
    snprintf(out, cap, "%s/%s", base, p);
    for (char *c = out + strlen(base) + 1; *c; c++) {
        if (*c == '\\') *c = '/';
        if (*c == '/') { *c = 0; mkdir(out, 0755); *c = '/'; }
    }
}

static uint32_t g_steam_user_obj = 0, g_steam_friends_obj = 0, g_steam_utils_obj = 0;
static uint32_t g_steam_mm_obj = 0, g_steam_stats_obj = 0, g_steam_apps_obj = 0;
static uint32_t g_steam_net_obj = 0, g_steam_rs_obj = 0, g_steam_client_obj = 0;
static uint32_t g_steam_gs_obj = 0, g_steam_generic_obj = 0;
static uint32_t g_steam_ctx_counter = 1;

static void st_this_0_0(void) { RET(0, 0); }
static void st_this_0_1(void) { RET(0, 1); }
static void st_this_0_2(void) { RET(0, 2); }
static void st_this_0_3(void) { RET(0, 3); }
static void st_this_0_4(void) { RET(0, 4); }
static void st_this_1_0(void) { RET(1, 0); }
static void st_this_1_1(void) { RET(1, 1); }
static void st_this_1_2(void) { RET(1, 2); }
static void st_this_1_3(void) { RET(1, 3); }
static void st_this_64_0_0(void) { g_eax = 0; g_edx = 0; g_esp += 4u; }
static void st_this_64_0_1(void) { g_eax = 0; g_edx = 0; g_esp += 8u; }
static void st_this_64_0_2(void) { g_eax = 0; g_edx = 0; g_esp += 12u; }
static void st_this_64_0_3(void) { g_eax = 0; g_edx = 0; g_esp += 16u; }

static void st_this_steamid_sret(void) {
    /* MSVC x86 CSteamID struct return (8 bytes) via hidden sret pointer ARG(0) */
    uint32_t sret = ARG(0);
    if (sret) { wr32(sret, 0x00000001u); wr32(sret + 4, 0x01100001u); }
    RET(sret, 1);
}
static void st_this_persona(void) {
    static uint32_t s = 0;
    if (!s) s = tm_gstrdup("Player");
    RET(s, 0);
}
static void st_this_lang(void) {
    static uint32_t s = 0;
    if (!s) {
        const char *lang = getenv("BSR_LANG");
        s = tm_gstrdup((lang && *lang) ? lang : "english");
    }
    RET(s, 0);
}
static void st_this_empty_str_0(void) {
    static uint32_t s = 0;
    if (!s) s = tm_gstrdup("");
    RET(s, 0);
}
static void st_this_empty_str_1(void) {
    static uint32_t s = 0;
    if (!s) s = tm_gstrdup("");
    RET(s, 1);
}
static void st_this_appid(void) { RET(409710u, 0); } /* BioShock Remastered Steam AppID */
static void st_this_country(void) {
    static uint32_t s = 0;
    if (!s) s = tm_gstrdup("US");
    RET(s, 0);
}
static void st_this_install_dir(void) {
    uint32_t buf = ARG(1), cap = ARG(2);
    const char *p = "C:\\BioShockRemastered";
    uint32_t n = (uint32_t)strlen(p);
    if (buf && cap > n) memcpy(G2H(buf), p, n + 1);
    RET(n, 3);
}
static void st_this_user_data_folder(void) {
    uint32_t buf = ARG(0), cap = ARG(1);
    const char *p = "C:\\Users\\Player\\Documents\\BioshockHD\\BioShock\\SaveGames";
    uint32_t n = (uint32_t)strlen(p);
    if (buf && cap > n) memcpy(G2H(buf), p, n + 1);
    RET(1, 2);
}

/* ISteamRemoteStorage backed by local $BSI_SAVES_DIR */
static void st_rs_file_write(void) {
    const char *fn = ARGS(0); uint32_t data = ARG(1), sz = ARG(2);
    if (!fn || (!data && sz)) RET(0, 3);
    char path[1200]; bsi_save_path(fn, path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) RET(0, 3);
    if (sz) fwrite(G2H(data), 1, sz, f);
    fclose(f);
    TM_INFO("[steam] RemoteStorage::FileWrite('%s', %u bytes)", fn, sz);
    RET(1, 3);
}
static void st_rs_file_read(void) {
    const char *fn = ARGS(0); uint32_t data = ARG(1), sz = ARG(2);
    if (!fn || !data || !sz) RET(0, 3);
    char path[1200]; bsi_save_path(fn, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) RET(0, 3);
    size_t n = fread(G2H(data), 1, sz, f);
    fclose(f);
    RET((uint32_t)n, 3);
}
static void st_rs_file_delete(void) {
    const char *fn = ARGS(0);
    if (!fn) RET(0, 1);
    char path[1200]; bsi_save_path(fn, path, sizeof path);
    RET(unlink(path) == 0 ? 1u : 0u, 1);
}
static void st_rs_file_exists(void) {
    const char *fn = ARGS(0);
    if (!fn) RET(0, 1);
    char path[1200]; bsi_save_path(fn, path, sizeof path);
    struct stat st;
    RET((stat(path, &st) == 0 && S_ISREG(st.st_mode)) ? 1u : 0u, 1);
}
static void st_rs_file_size(void) {
    const char *fn = ARGS(0);
    if (!fn) RET(0, 1);
    char path[1200]; bsi_save_path(fn, path, sizeof path);
    struct stat st;
    RET((stat(path, &st) == 0 && S_ISREG(st.st_mode)) ? (uint32_t)st.st_size : 0u, 1);
}
static void st_rs_file_timestamp(void) {
    const char *fn = ARGS(0);
    int64_t ts = 0;
    if (fn) {
        char path[1200]; bsi_save_path(fn, path, sizeof path);
        struct stat st;
        if (stat(path, &st) == 0) ts = (int64_t)st.st_mtime;
    }
    g_eax = (uint32_t)ts;
    g_edx = (uint32_t)((uint64_t)ts >> 32);
    g_esp += 8u;
}
static void st_rs_get_file_count(void) {
    char base[1024]; bsi_saves_dir(base, sizeof base);
    DIR *d = opendir(base);
    uint32_t cnt = 0;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) if (de->d_name[0] != '.') cnt++;
        closedir(d);
    }
    RET(cnt, 0);
}
static void st_rs_get_file_name_and_size(void) {
    uint32_t idx = ARG(0), psz = ARG(1);
    static uint32_t g_fn_buf = 0;
    if (!g_fn_buf) g_fn_buf = tm_galloc(512);
    char base[1024]; bsi_saves_dir(base, sizeof base);
    DIR *d = opendir(base);
    uint32_t cur = 0;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            if (cur == idx) {
                char full[1200]; snprintf(full, sizeof full, "%s/%s", base, de->d_name);
                struct stat st;
                if (psz) wr32(psz, stat(full, &st) == 0 ? (uint32_t)st.st_size : 0u);
                strncpy((char *)G2H(g_fn_buf), de->d_name, 511);
                wr8(g_fn_buf + 511, 0);
                closedir(d);
                RET(g_fn_buf, 2);
            }
            cur++;
        }
        closedir(d);
    }
    if (psz) wr32(psz, 0);
    wr8(g_fn_buf, 0);
    RET(g_fn_buf, 2);
}
static void st_rs_get_quota64(void) {
    uint32_t ptot = ARG(0), pavail = ARG(1);
    uint64_t q = 64ull * 1024ull * 1024ull;
    if (ptot) memcpy(G2H(ptot), &q, 8);
    if (pavail) memcpy(G2H(pavail), &q, 8);
    RET(1, 2);
}
static uint32_t g_steam_cb_stats_recv = 0;
static uint32_t g_steam_cb_stats_stored = 0;
static int g_steam_pending_stats_recv = 0;
static int g_steam_pending_stats_stored = 0;
static uint32_t g_steam_cb_buf = 0;

static void st_stats_req_current(void) {
    g_steam_pending_stats_recv = 1;
    TM_INFO("[steam] ISteamUserStats::RequestCurrentStats() -> 1");
    RET(1, 0);
}
static void st_stats_store(void) {
    g_steam_pending_stats_stored = 1;
    RET(1, 0);
}
static void st_stats_get_stat(void) { uint32_t out = ARG(1); if (out) wr32(out, 0); RET(1, 2); }
static void st_stats_get_ach(void)  { uint32_t out = ARG(1); if (out) wr8(out, 0); RET(1, 2); }
static void st_client_get_user(void) { RET(g_steam_user_obj, 3); }
static void st_client_get_gs(void)   { RET(g_steam_gs_obj, 3); }
static void st_client_get_friends(void) { RET(g_steam_friends_obj, 3); }
static void st_client_get_utils(void) { RET(g_steam_utils_obj, 2); }
static void st_client_get_mm(void)   { RET(g_steam_mm_obj, 3); }
static void st_client_get_stats(void){ RET(g_steam_stats_obj, 3); }
static void st_client_get_apps(void) { RET(g_steam_apps_obj, 3); }
static void st_client_get_net(void)  { RET(g_steam_net_obj, 3); }
static void st_client_get_rs(void)   { RET(g_steam_rs_obj, 3); }
static void st_client_get_generic(void) { RET(g_steam_generic_obj, 3); }

static uint32_t make_filled_iface(const char *iface, int nslots,
                                  const int *ov_idx, const tm_shim_fn *ov_fn, int nov) {
    static char namebuf[128][32];
    const char *names[128];
    tm_shim_fn fns[128];
    if (nslots > 128) nslots = 128;
    for (int i = 0; i < nslots; i++) {
        snprintf(namebuf[i], sizeof namebuf[i], "slot_%d", i);
        names[i] = namebuf[i];
        fns[i] = st_this_0_0;
    }
    for (int i = 0; i < nov; i++) {
        if (ov_idx[i] >= 0 && ov_idx[i] < nslots) fns[ov_idx[i]] = ov_fn[i];
    }
    return make_vtable_obj(iface, names, fns, nslots);
}

static void init_steam_objects(void) {
    if (g_steam_user_obj) return;
    /* ISteamUser */
    {
        const int idx[] = { 0, 1, 2, 6 };
        const tm_shim_fn fn[] = { st_this_1_0, st_this_1_0, st_this_steamid_sret, st_this_user_data_folder };
        g_steam_user_obj = make_filled_iface("steam_user.iface", 32, idx, fn, 4);
    }
    /* ISteamApps */
    {
        const int idx[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 15, 16, 17, 19, 20, 21 };
        const tm_shim_fn fn[] = {
            st_this_1_0, st_this_0_0, st_this_0_0, st_this_1_0, st_this_lang,
            st_this_lang, st_this_1_1, st_this_1_1, st_this_0_1, st_this_0_1,
            st_this_0_0, st_this_0_2, st_this_1_1, st_this_0_1, st_this_0_1,
            st_this_0_3, st_this_steamid_sret, st_this_install_dir, st_this_1_1
        };
        g_steam_apps_obj = make_filled_iface("steam_apps.iface", 36, idx, fn, 19);
    }
    /* ISteamFriends */
    {
        const int idx[] = { 0, 1, 2, 3, 4, 34, 35, 36, 37, 42 };
        const tm_shim_fn fn[] = {
            st_this_persona, st_this_64_0_1, st_this_1_0, st_this_0_1, st_this_0_2,
            st_this_0_2, st_this_0_1, st_this_1_2, st_this_0_0, st_this_1_2
        };
        g_steam_friends_obj = make_filled_iface("steam_friends.iface", 64, idx, fn, 10);
    }
    /* ISteamUserStats (STEAMUSERSTATS_INTERFACE_VERSION011) */
    {
        const int idx[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 21 };
        const tm_shim_fn fn[] = {
            st_stats_req_current, st_stats_get_stat, st_stats_get_stat, st_this_1_2, st_this_1_2,
            st_this_1_3, st_stats_get_ach, st_this_1_1, st_this_1_1, st_this_1_3,
            st_stats_store, st_this_0_1, st_this_empty_str_1,
            st_this_1_3, st_this_0_0, st_this_empty_str_1, st_this_1_1
        };
        g_steam_stats_obj = make_filled_iface("steam_stats.iface", 48, idx, fn, 17);
    }
    /* ISteamUtils (0..26, incl. slot 16 SetWarningMessageHook(1 arg), slot 18/19) */
    {
        const int idx[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21 };
        const tm_shim_fn fn[] = {
            st_this_0_0, st_this_0_0, st_this_country, st_this_0_3, st_this_0_3,
            st_this_0_0, st_this_0_0, st_this_0_1, st_this_0_1, st_this_appid,
            st_this_0_1, st_this_0_2, st_this_0_4, st_this_0_0, st_this_0_0,
            st_this_0_0, st_this_0_1, st_this_0_0, st_this_0_0, st_this_0_0,
            st_this_0_1, st_this_0_0
        };
        g_steam_utils_obj = make_filled_iface("steam_utils.iface", 36, idx, fn, 22);
    }
    /* ISteamRemoteStorage (SDK 1.35+ / v012-014: slot 20 is GetQuota(uint64*, uint64*)) */
    {
        const int idx[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22 };
        const tm_shim_fn fn[] = {
            st_rs_file_write, st_rs_file_read, st_this_64_0_3, st_this_64_0_3, st_this_1_3,
            st_this_1_1, st_rs_file_delete, st_this_64_0_1, st_this_1_2, st_this_64_0_1,
            st_this_64_0_2, st_this_0_4, st_this_64_0_3, st_rs_file_exists, st_rs_file_exists,
            st_rs_file_size, st_rs_file_timestamp, st_this_0_1, st_rs_get_file_count,
            st_rs_get_file_name_and_size, st_rs_get_quota64, st_this_1_0, st_this_1_0
        };
        g_steam_rs_obj = make_filled_iface("steam_rs.iface", 56, idx, fn, 23);
    }
    g_steam_mm_obj = make_filled_iface("steam_mm.iface", 48, NULL, NULL, 0);
    {
        /* ISteamNetworking006: slot 7 (0x1c) = AllowP2PPacketRelay(bool bAllow) -> 1 arg */
        const int idx[] = { 7 };
        const tm_shim_fn fn[] = { st_this_1_1 };
        g_steam_net_obj = make_filled_iface("steam_net.iface", 32, idx, fn, 1);
    }
    g_steam_gs_obj = make_filled_iface("steam_gs.iface", 40, NULL, NULL, 0);
    {
        const int idx[] = { 7 };
        const tm_shim_fn fn[] = { st_this_0_1 };
        g_steam_generic_obj = make_filled_iface("steam_generic.iface", 48, idx, fn, 1);
    }
    /* ISteamClient (slots match ISteamClient012..020) */
    {
        const int idx[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25 };
        const tm_shim_fn fn[] = {
            st_this_1_0, st_this_1_1, st_this_1_1, st_this_1_2, st_this_0_2,
            st_client_get_user, st_client_get_gs, st_this_0_1, st_client_get_friends, st_client_get_utils,
            st_client_get_mm, st_client_get_generic, st_client_get_stats, st_client_get_generic, st_client_get_apps,
            st_client_get_net, st_client_get_rs, st_client_get_generic, st_this_0_0, st_this_0_0,
            st_this_0_1, st_this_0_0, st_client_get_generic, st_client_get_generic, st_client_get_generic, st_client_get_generic
        };
        g_steam_client_obj = make_filled_iface("steam_client.iface", 40, idx, fn, 26);
    }
}

static uint32_t steam_iface_by_name(const char *ver) {
    init_steam_objects();
    TM_INFO("[steam] iface request: '%s'", ver ? ver : "(null)");
    if (!ver) return g_steam_generic_obj;
    if (!strncasecmp(ver, "SteamClient", 11)) return g_steam_client_obj;
    if (!strncasecmp(ver, "SteamUserStats", 14)) return g_steam_stats_obj;
    if (!strncasecmp(ver, "SteamUser", 9)) return g_steam_user_obj;
    if (!strncasecmp(ver, "SteamFriends", 12)) return g_steam_friends_obj;
    if (!strncasecmp(ver, "SteamUtils", 10)) return g_steam_utils_obj;
    if (!strncasecmp(ver, "SteamMatchMaking", 16)) return g_steam_mm_obj;
    if (!strncasecmp(ver, "SteamApps", 9) || !strncasecmp(ver, "STEAMAPPS", 9)) return g_steam_apps_obj;
    if (!strncasecmp(ver, "SteamNetworking", 15)) return g_steam_net_obj;
    if (!strncasecmp(ver, "STEAMREMOTESTORAGE", 18) || !strncasecmp(ver, "SteamRemoteStorage", 18)) return g_steam_rs_obj;
    if (!strncasecmp(ver, "SteamGameServer", 15)) return g_steam_gs_obj;
    TM_INFO("[steam] interface '%s' -> generic stub", ver);
    return g_steam_generic_obj;
}

static void shim_SteamAPI_Init(void) {
    init_steam_objects();
    TM_INFO("[steam] SteamAPI_Init() -> 1 (offline AppID 409710)");
    RETC(1);
}
static void shim_SteamAPI_Shutdown(void) { RETC(0); }
static void shim_SteamAPI_RunCallbacks(void) {
    if (g_steam_pending_stats_recv && g_steam_cb_stats_recv) {
        g_steam_pending_stats_recv = 0;
        if (!g_steam_cb_buf) g_steam_cb_buf = tm_heap_alloc(tm_heap_process(), 8, 64);
        uint32_t vt = rd32(g_steam_cb_stats_recv);
        uint32_t run1 = vt ? rd32(vt + 4) : 0; /* MSVC CCallbackBase slot 1: Run(void*) */
        if (run1 && g_steam_cb_buf) {
            wr32(g_steam_cb_buf + 0, 409710u); wr32(g_steam_cb_buf + 4, 0u);
            wr32(g_steam_cb_buf + 8, 1u);    wr32(g_steam_cb_buf + 12, 0u);
            wr32(g_steam_cb_buf + 16, 0x00001337u); wr32(g_steam_cb_buf + 20, 0x01100001u);
            TM_INFO("[steam] Dispatching UserStatsReceived_t (1101) to cb=%08X run=%08X", g_steam_cb_stats_recv, run1);
            tm_call_guest_this(run1, g_steam_cb_stats_recv, 1, g_steam_cb_buf);
        }
    }
    if (g_steam_pending_stats_stored && g_steam_cb_stats_stored) {
        g_steam_pending_stats_stored = 0;
        if (!g_steam_cb_buf) g_steam_cb_buf = tm_heap_alloc(tm_heap_process(), 8, 64);
        uint32_t vt = rd32(g_steam_cb_stats_stored);
        uint32_t run1 = vt ? rd32(vt + 4) : 0;
        if (run1 && g_steam_cb_buf) {
            wr32(g_steam_cb_buf + 0, 409710u); wr32(g_steam_cb_buf + 4, 0u);
            wr32(g_steam_cb_buf + 8, 1u);    wr32(g_steam_cb_buf + 12, 0u);
            tm_call_guest_this(run1, g_steam_cb_stats_stored, 1, g_steam_cb_buf);
        }
    }
    RETC(0);
}
static void shim_SteamAPI_RegisterCallback(void) {
    uint32_t cb = ARG(0); int id = (int)ARG(1);
    TM_INFO("[steam] RegisterCallback(cb=%08X, id=%d)", cb, id);
    if (id == 1101) g_steam_cb_stats_recv = cb;
    else if (id == 1102) g_steam_cb_stats_stored = cb;
    RETC(0);
}
static void shim_SteamAPI_UnregisterCallback(void) {
    uint32_t cb = ARG(0);
    if (cb == g_steam_cb_stats_recv) g_steam_cb_stats_recv = 0;
    if (cb == g_steam_cb_stats_stored) g_steam_cb_stats_stored = 0;
    RETC(0);
}
static void shim_SteamAPI_RegisterCallResult(void) {
    TM_INFO("[steam] RegisterCallResult(cb=%08X, call=%08X:%08X)", ARG(0), ARG(2), ARG(1));
    RETC(0);
}
static void shim_SteamAPI_UnregisterCallResult(void) { RETC(0); }
static void shim_SteamAPI_GetHSteamUser(void) { RETC(1); }
static void shim_SteamAPI_WriteMiniDump(void) { RETC(0); }
static void shim_SteamAPI_SetMiniDumpComment(void) { RETC(0); }
static void shim_SteamInternal_CreateInterface(void) {
    const char *ver = ARGS(0);
    RETC(steam_iface_by_name(ver));
}
static void shim_SteamInternal_FindOrCreateUserInterface(void) {
    const char *ver = ARGS(1);
    RETC(steam_iface_by_name(ver));
}
static void shim_SteamInternal_FindOrCreateGameServerInterface(void) {
    const char *ver = ARGS(1);
    RETC(steam_iface_by_name(ver));
}
static void shim_SteamInternal_ContextInit(void) {
    /* pContextInitData: [0]=pFn(void *pCtx), [4]=counter, [8..]=ctx */
    uint32_t data = ARG(0);
    if (!data) RETC(0);
    init_steam_objects();
    uint32_t pfn = rd32(data + 0);
    uint32_t cnt = rd32(data + 4);
    uint32_t ctx = data + 8;
    if (cnt != g_steam_ctx_counter) {
        wr32(data + 4, g_steam_ctx_counter);
        if (pfn) tm_call_guest(pfn, 1, ctx);
    }
    RETC(ctx);
}
static void shim_SteamInternal_GameServer_Init(void) { RETC(0); }
static void shim_SteamGameServer_Shutdown(void) { RETC(0); }
static void shim_SteamGameServer_RunCallbacks(void) { RETC(0); }
static void shim_SteamGameServer_BSecure(void) { RETC(0); }
static void shim_SteamGameServer_GetHSteamUser(void) { RETC(1); }
static void shim_SteamGameServer_GetSteamID(void) { RETC64(0x0110000100000001ull); }

/* ---------------------------------------------------------------- GOG build: common.dll + Galaxy.dll
 * The GOG BioshockHD.exe takes its Steam API (SteamAPI_Init, SteamUser(), SteamApps(), ...) from
 * GOG's common.dll, which the JIT runs as a lifted module (it sits next to the exe). Its methods
 * read state it builds itself; GOG Galaxy is only reached through the Galaxy.dll imports below,
 * and every Galaxy interface call of common.dll is guarded by a "signed in" flag that stays
 * false because SteamAPI_Init is replaced (no Galaxy sign-in, no 10 s wait for it). What is left:
 * ProcessData (called unguarded), and Apps()->GetCurrentGameLanguage for the game language. */
static void gog_galaxy_void(void) { RETC(0); }
static void gog_galaxy_null(void) { RETC(0); }
/* IApps slot 2: const char *GetCurrentGameLanguage(ProductID) - thiscall, 64-bit argument. */
static void gog_apps_language(void) {
    static uint32_t s = 0;
    if (!s) {
        const char *lang = getenv("BSR_LANG");
        s = tm_gstrdup((lang && *lang) ? lang : "english");
    }
    RET(s, 2);
}
static void gog_galaxy_Apps(void) {
    static uint32_t obj = 0;
    if (!obj) {
        const int idx[] = { 2 };
        const tm_shim_fn fn[] = { gog_apps_language };
        obj = make_filled_iface("galaxy_apps.iface", 8, idx, fn, 1);
    }
    RETC(obj);
}
static void gog_SteamAPI_Init(void) {
    TM_INFO("[steam] common.dll SteamAPI_Init() -> 1 (GOG build, Galaxy offline)");
    RETC(1);
}
/* Called once the lifted modules are in: a host shim registered now wins over the lifted export. */
void tm_after_lifted_modules(void) {
    if (!tm_module_handle("common.dll")) return;
    static const tm_shim_def post[] = {
        { "common.dll", "SteamAPI_Init", gog_SteamAPI_Init },
    };
    tm_register_shims(post, sizeof post / sizeof post[0]);
}

/* ---------------------------------------------------------------- OLEAUT32 ordinals */
static void shim_oleaut_SysAllocString(void) {
    uint32_t src = ARG(0);
    if (!src) RET(0, 1);
    size_t n = tm_wcslen(src);
    uint32_t raw = tm_galloc((uint32_t)(4 + (n + 1) * 2));
    wr32(raw, (uint32_t)(n * 2));
    memcpy(G2H(raw + 4), G2H(src), (n + 1) * 2);
    RET(raw + 4, 1);
}
static void shim_oleaut_SysFreeString(void) { RET(0, 1); }

/* ---------------------------------------------------------------- registration */
static const tm_shim_def bsi_shims[] = {
    /* steam_api.dll (offline Steam API shims) */
    TM_SHIM("steam_api.dll", SteamAPI_Init),
    TM_SHIM("steam_api.dll", SteamAPI_Shutdown),
    TM_SHIM("steam_api.dll", SteamAPI_RunCallbacks),
    TM_SHIM("steam_api.dll", SteamAPI_RegisterCallback),
    TM_SHIM("steam_api.dll", SteamAPI_UnregisterCallback),
    TM_SHIM("steam_api.dll", SteamAPI_RegisterCallResult),
    TM_SHIM("steam_api.dll", SteamAPI_UnregisterCallResult),
    TM_SHIM("steam_api.dll", SteamAPI_GetHSteamUser),
    TM_SHIM("steam_api.dll", SteamAPI_WriteMiniDump),
    TM_SHIM("steam_api.dll", SteamAPI_SetMiniDumpComment),
    TM_SHIM("steam_api.dll", SteamInternal_CreateInterface),
    TM_SHIM("steam_api.dll", SteamInternal_FindOrCreateUserInterface),
    TM_SHIM("steam_api.dll", SteamInternal_FindOrCreateGameServerInterface),
    TM_SHIM("steam_api.dll", SteamInternal_ContextInit),
    TM_SHIM("steam_api.dll", SteamInternal_GameServer_Init),
    TM_SHIM("steam_api.dll", SteamGameServer_Shutdown),
    TM_SHIM("steam_api.dll", SteamGameServer_RunCallbacks),
    TM_SHIM("steam_api.dll", SteamGameServer_BSecure),
    TM_SHIM("steam_api.dll", SteamGameServer_GetHSteamUser),
    TM_SHIM("steam_api.dll", SteamGameServer_GetSteamID),
    /* Galaxy.dll, as imported by GOG's common.dll */
    { "galaxy.dll", "?ProcessData@api@galaxy@@YAXXZ", gog_galaxy_void },
    { "galaxy.dll", "?Init@api@galaxy@@YAXABUInitOptions@12@@Z", gog_galaxy_void },
    { "galaxy.dll", "?Shutdown@api@galaxy@@YAXXZ", gog_galaxy_void },
    { "galaxy.dll", "?Apps@api@galaxy@@YAPAVIApps@12@XZ", gog_galaxy_Apps },
    { "galaxy.dll", "?User@api@galaxy@@YAPAVIUser@12@XZ", gog_galaxy_null },
    { "galaxy.dll", "?Stats@api@galaxy@@YAPAVIStats@12@XZ", gog_galaxy_null },
    { "galaxy.dll", "?Friends@api@galaxy@@YAPAVIFriends@12@XZ", gog_galaxy_null },
    { "galaxy.dll", "?ListenerRegistrar@api@galaxy@@YAPAVIListenerRegistrar@12@XZ", gog_galaxy_null },

    /* MSVCP140.dll (all 33 imports) */
    TM_SHIM("msvcp140.dll", _Mtx_init_in_situ),
    TM_SHIM("msvcp140.dll", _Mtx_destroy_in_situ),
    TM_SHIM("msvcp140.dll", _Mtx_lock),
    TM_SHIM("msvcp140.dll", _Mtx_unlock),
    TM_SHIM("msvcp140.dll", _Query_perf_counter),
    TM_SHIM("msvcp140.dll", _Query_perf_frequency),
    { "msvcp140.dll", "?_Xbad_alloc@std@@YAXXZ", shim_msvcp_throw_fatal },
    { "msvcp140.dll", "?_Xlength_error@std@@YAXPBD@Z", shim_msvcp_throw_fatal },
    { "msvcp140.dll", "?_Xout_of_range@std@@YAXPBD@Z", shim_msvcp_throw_fatal },
    { "msvcp140.dll", "?_Throw_C_error@std@@YAXH@Z", shim_msvcp_throw_fatal },
    { "msvcp140.dll", "?uncaught_exception@std@@YA_NXZ", shim_retc0 },
    { "msvcp140.dll", "?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEXXZ", shim_this_ret0_0 },
    { "msvcp140.dll", "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@I@Z", shim_this_ret_this_1 },
    { "msvcp140.dll", "?flush@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@XZ", shim_this_ret_this_0 },
    { "msvcp140.dll", "?setbuf@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEPAV12@PAD_J@Z", shim_this_ret_this_3 },
    { "msvcp140.dll", "?imbue@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEXABVlocale@2@@Z", shim_this_ret0_1 },
    { "msvcp140.dll", "?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ", shim_this_ret0_0 },
    { "msvcp140.dll", "?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ", shim_this_ret0_0 },
    { "msvcp140.dll", "?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JXZ", shim_this_showmanyc },
    { "msvcp140.dll", "?sync@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ", shim_this_ret0_0 },
    { "msvcp140.dll", "?uflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ", shim_this_ret0_0 },
    { "msvcp140.dll", "?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPAD_J@Z", shim_this_xsgetn },
    { "msvcp140.dll", "?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPBD_J@Z", shim_this_sputn },
    { "msvcp140.dll", "?_Pninc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEPADXZ", shim_this_ret0_0 },
    { "msvcp140.dll", "??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAE@XZ", shim_this_ret_this_0 },
    { "msvcp140.dll", "??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAE@XZ", shim_this_ret0_0 },
    { "msvcp140.dll", "?sputc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHD@Z", shim_this_sputc },
    { "msvcp140.dll", "?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAE_JPBD_J@Z", shim_this_sputn },
    { "msvcp140.dll", "??0?$basic_ios@DU?$char_traits@D@std@@@std@@IAE@XZ", shim_this_ret_this_0 },
    { "msvcp140.dll", "??1?$basic_ios@DU?$char_traits@D@std@@@std@@UAE@XZ", shim_this_ret0_0 },
    { "msvcp140.dll", "?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QAEXH_N@Z", shim_this_ret0_2 },
    { "msvcp140.dll", "??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z", shim_this_ret_this_2 },
    { "msvcp140.dll", "??1?$basic_iostream@DU?$char_traits@D@std@@@std@@UAE@XZ", shim_this_ret0_0 },

    /* d3d9.dll & d3dx11_43.dll */
    TM_SHIM("d3d9.dll", Direct3DCreate9),
    TM_SHIM("d3d9.dll", D3DPERF_BeginEvent),
    TM_SHIM("d3d9.dll", D3DPERF_EndEvent),
    TM_SHIM("d3dx11_43.dll", D3DX11CheckVersion),

    /* nvcuda.dll (APEX GPU cloth -> CPU fallback) */
    { "nvcuda.dll", "cuGraphicsMapResources",   shim_cuda_nodev_3 },
    { "nvcuda.dll", "cuGraphicsUnmapResources", shim_cuda_nodev_3 },

    /* CRYPT32.dll (all 16 offline certificate stubs) */
    { "crypt32.dll", "CertFreeCertificateChainEngine",   shim_ret0_1 },
    { "crypt32.dll", "CertEnumCertificatesInStore",      shim_ret0_2 },
    { "crypt32.dll", "CertCloseStore",                   shim_ret1_2 },
    { "crypt32.dll", "CertFindCertificateInStore",       shim_ret0_6 },
    { "crypt32.dll", "CertOpenStore",                    shim_ret0_5 },
    { "crypt32.dll", "CertFreeCertificateContext",       shim_ret1_1 },
    { "crypt32.dll", "CryptStringToBinaryA",             shim_ret0_7 },
    { "crypt32.dll", "CertFreeCertificateChain",         shim_ret0_1 },
    { "crypt32.dll", "CertGetCertificateChain",          shim_ret0_8 },
    { "crypt32.dll", "PFXImportCertStore",               shim_ret0_3 },
    { "crypt32.dll", "CryptQueryObject",                 shim_ret0_9 },
    { "crypt32.dll", "CryptDecodeObjectEx",              shim_ret0_7 },
    { "crypt32.dll", "CertAddCertificateContextToStore", shim_ret0_4 },
    { "crypt32.dll", "CertFindExtension",                shim_ret0_3 },
    { "crypt32.dll", "CertGetNameStringA",               shim_ret0_6 },
    { "crypt32.dll", "CertCreateCertificateChainEngine", shim_ret0_2 },

    /* ADVAPI32.dll */
    TM_SHIM("advapi32.dll", CryptAcquireContextA),
    TM_SHIM("advapi32.dll", CryptReleaseContext),
    TM_SHIM("advapi32.dll", CryptCreateHash),
    TM_SHIM("advapi32.dll", CryptHashData),
    TM_SHIM("advapi32.dll", CryptGetHashParam),
    TM_SHIM("advapi32.dll", CryptDestroyHash),
    TM_SHIM("advapi32.dll", CryptGenRandom),
    TM_SHIM("advapi32.dll", GetCurrentHwProfileA),
    TM_SHIM("advapi32.dll", GetUserNameW),
    TM_SHIM("advapi32.dll", RegCreateKeyExW),
    TM_SHIM("advapi32.dll", RegSetValueExW),
    TM_SHIM("advapi32.dll", RegDeleteValueW),
    TM_SHIM("advapi32.dll", RegQueryInfoKeyW),

    /* Secur32 / COMCTL32 / IMM32 / SHLWAPI / RPCRT4 / PSAPI / POWRPROF / faultrep / dbghelp */
    TM_SHIM("secur32.dll", GetUserNameExA),
    { "comctl32.dll", "#345", shim_TaskDialog },
    { "imm32.dll", "ImmAssociateContext", shim_ret0_2 },
    TM_SHIM("shlwapi.dll", PathFindFileNameW),
    TM_SHIM("shlwapi.dll", PathMatchSpecW),
    TM_SHIM("shlwapi.dll", PathRemoveBlanksW),
    TM_SHIM("rpcrt4.dll", UuidCreate),
    TM_SHIM("rpcrt4.dll", UuidToStringA),
    TM_SHIM("rpcrt4.dll", RpcStringFreeA),
    TM_SHIM("psapi.dll", GetProcessMemoryInfo),
    TM_SHIM("powrprof.dll", CallNtPowerInformation),
    { "faultrep.dll", "ReportFault", shim_ret0_2 },
    { "dbghelp.dll", "SymInitialize",          shim_ret1_3 },
    { "dbghelp.dll", "SymSetOptions",          shim_ret0_1 },
    { "dbghelp.dll", "SymGetOptions",          shim_ret0_0 },
    { "dbghelp.dll", "SymSetSearchPath",       shim_ret1_2 },
    { "dbghelp.dll", "SymLoadModule64",        shim_ret0_7 },
    { "dbghelp.dll", "SymGetModuleInfo64",     shim_ret0_4 },
    { "dbghelp.dll", "SymGetModuleBase64",     shim_ret0_3 },
    { "dbghelp.dll", "SymFunctionTableAccess64", shim_ret0_3 },
    { "dbghelp.dll", "SymGetSymFromAddr64",    shim_ret0_5 },
    { "dbghelp.dll", "SymGetLineFromAddr64",   shim_ret0_5 },
    { "dbghelp.dll", "StackWalk64",            shim_ret0_9 },
    { "dbghelp.dll", "MiniDumpWriteDump",      shim_ret1_7 },

    /* OLEAUT32 ordinals + OLE32 extras */
    { "oleaut32.dll", "#2", shim_oleaut_SysAllocString },
    { "oleaut32.dll", "#6", shim_oleaut_SysFreeString },
    TM_SHIM("ole32.dll", StringFromGUID2),
    { "ole32.dll", "CoSetProxyBlanket", shim_ret0_8 },

    /* WS2_32 extras */
    TM_SHIM("ws2_32.dll", inet_pton),
    TM_SHIM("ws2_32.dll", WSACreateEvent),
    TM_SHIM("ws2_32.dll", WSACloseEvent),
    TM_SHIM("ws2_32.dll", WSAIoctl),

    /* KERNEL32 extras */
    TM_SHIM("kernel32.dll", InitializeCriticalSectionEx),
    TM_SHIM("kernel32.dll", GetLocaleInfoEx),
    TM_SHIM("kernel32.dll", InterlockedCompareExchange64),
    TM_SHIM("kernel32.dll", InitializeSListHead),
    TM_SHIM("kernel32.dll", InterlockedPushEntrySList),
    TM_SHIM("kernel32.dll", InterlockedPopEntrySList),
    TM_SHIM("kernel32.dll", InterlockedFlushSList),
    TM_SHIM("kernel32.dll", VerSetConditionMask),
    { "kernel32.dll", "VerifyVersionInfoW", shim_VerifyVersionInfo },
    { "kernel32.dll", "VerifyVersionInfoA", shim_VerifyVersionInfo },
    TM_SHIM("kernel32.dll", SetThreadIdealProcessor),
    TM_SHIM("kernel32.dll", GetComputerNameW),
    TM_SHIM("kernel32.dll", GetComputerNameA),
    TM_SHIM("kernel32.dll", CreateMutexW),
    TM_SHIM("kernel32.dll", FormatMessageW),
    TM_SHIM("kernel32.dll", RtlCaptureContext),
    TM_SHIM("kernel32.dll", RtlCaptureStackBackTrace),
    TM_SHIM("kernel32.dll", GetConsoleScreenBufferInfo),
    TM_SHIM("kernel32.dll", CreateFileMappingA),
    TM_SHIM("kernel32.dll", GetFullPathNameA),
    TM_SHIM("kernel32.dll", MoveFileExA),
    TM_SHIM("kernel32.dll", LocalAlloc),
    TM_SHIM("kernel32.dll", GetEnvironmentVariableA),
    TM_SHIM("kernel32.dll", WaitForMultipleObjectsEx),
    { "kernel32.dll", "DisableThreadLibraryCalls",  shim_ret1_1 },
    { "kernel32.dll", "TerminateThread",            shim_ret1_2 },
    TM_SHIM("shell32.dll", ShellExecuteA),
    TM_SHIM("user32.dll", PtInRect),
    TM_SHIM("user32.dll", WindowFromPoint),
    { "user32.dll", "EnumWindows",                  shim_ret1_2 },
    { "kernel32.dll", "GetConsoleWindow",           shim_ret0_0 },
    { "kernel32.dll", "SetConsoleScreenBufferSize", shim_ret1_2 },
    { "kernel32.dll", "SetConsoleTextAttribute",    shim_ret1_2 },
    { "kernel32.dll", "SetConsoleTitleW",           shim_ret1_1 },
    { "kernel32.dll", "AllocConsole",               shim_ret1_0 },
    { "kernel32.dll", "FreeConsole",                shim_ret1_0 },
    { "kernel32.dll", "FindResourceW",              shim_ret0_3 },
    { "kernel32.dll", "LoadResource",               shim_ret0_2 },
    { "kernel32.dll", "LockResource",               shim_ret0_1 },
    { "kernel32.dll", "SizeofResource",             shim_ret0_2 },
    { "kernel32.dll", "OpenEventW",                 shim_ret0_3 },
    { "kernel32.dll", "DebugBreak",                 shim_ret0_0 },

    /* USER32 extras */
    TM_SHIM("user32.dll", CallWindowProcW),
    TM_SHIM("user32.dll", SetActiveWindow),
    TM_SHIM("user32.dll", GetCapture),
    TM_SHIM("user32.dll", SetCapture),
    TM_SHIM("user32.dll", ReleaseCapture),
    TM_SHIM("user32.dll", GetClipCursor),
    TM_SHIM("user32.dll", MapWindowPoints),
    TM_SHIM("user32.dll", GetMessageW),
    TM_SHIM("user32.dll", GetWindowPlacement),
    TM_SHIM("user32.dll", GetCursorInfo),
    TM_SHIM("user32.dll", GetKeyboardLayoutNameW),
    TM_SHIM("user32.dll", EnumDisplayDevicesW),
    TM_SHIM("user32.dll", GetAncestor),
    { "user32.dll", "SetWindowPlacement",           shim_ret1_2 },
    { "user32.dll", "RegisterRawInputDevices",      shim_ret1_3 },
    { "user32.dll", "RegisterDeviceNotificationW",  shim_ret1_3 },
    { "user32.dll", "UnregisterDeviceNotification", shim_ret1_1 },
    { "user32.dll", "PostThreadMessageW",           shim_ret1_4 },
    { "user32.dll", "PostMessageW",                 shim_ret1_4 },
    { "user32.dll", "SetWindowsHookExW",            shim_ret0_4 },
    { "user32.dll", "UnhookWindowsHookEx",          shim_ret1_1 },
    { "user32.dll", "CallNextHookEx",               shim_ret0_4 },
    { "user32.dll", "InvalidateRect",               shim_ret1_3 },
    { "user32.dll", "DrawStateW",                   shim_ret1_10 },
    { "user32.dll", "DestroyIcon",                  shim_ret1_1 },
    { "user32.dll", "IsZoomed",                     shim_ret0_1 },
    { "user32.dll", "DeleteMenu",                   shim_ret1_3 },
    { "user32.dll", "GetSystemMenu",                shim_ret0_2 },
    { "user32.dll", "IsWindowEnabled",              shim_ret1_1 },
    { "user32.dll", "EnableWindow",                 shim_ret1_2 },
    { "user32.dll", "SendInput",                    shim_ret0_3 },
    { "user32.dll", "OpenClipboard",                shim_ret0_1 },
    { "user32.dll", "CloseClipboard",               shim_ret1_0 },
    { "user32.dll", "EmptyClipboard",               shim_ret1_0 },
    { "user32.dll", "GetClipboardData",             shim_ret0_1 },
    { "user32.dll", "SetClipboardData",             shim_ret0_2 },

    /* GDI32 extras */
    TM_SHIM("gdi32.dll", GetObjectW),
    TM_SHIM("gdi32.dll", CreateFontIndirectW),
    { "gdi32.dll", "SetBkColor",                    shim_ret0_2 },
    { "gdi32.dll", "SetBkMode",                     shim_ret1_2 },
    { "gdi32.dll", "SetTextColor",                  shim_ret0_2 },
    { "gdi32.dll", "TextOutW",                      shim_ret1_5 },
};

void ac_game_register(void) {}

void bsi_shims_register(void) {
    tm_register_shims(bsi_shims, sizeof bsi_shims / sizeof bsi_shims[0]);
}
