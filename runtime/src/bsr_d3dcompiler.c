/*
 * bsr_d3dcompiler.c - Clean-room minimal DXBC SM4.0 shader assembler, ID3DBlob,
 * and universal DXBC RDEF/ISGN/OSGN parser for D3DReflect (ID3D11ShaderReflection).
 *
 * Covers BioShock Remastered's 6 inline 2D/Bink/Flash HLSL shaders
 * (VSMain/PSMain, VSMainBitmapFill/PSMainBitmapFill, VSMainColorFill/PSMainColorFill)
 * plus full reflection for all precompiled 3D DXBC shaders in ShaderCache.pcs11.
 */
#define _GNU_SOURCE
#include "tmrt.h"
#include "tmcom.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static uint32_t u32le(const uint8_t *p) {
    uint32_t v; memcpy(&v, p, 4); return v;
}

/* ---- Guest COM ID3DBlob (IUnknown + GetBufferPointer + GetBufferSize) ---- */
typedef struct {
    uint32_t data_va;
    uint32_t size;
} bsr_blob_t;

static void blob_qi(void) {
    uint32_t o = ARG(0), ppv = ARG(2);
    tm_com_addref(o);
    if (ppv) wr32(ppv, o);
    RET(0, 3);
}
static void blob_addref(void) { RET(tm_com_addref(ARG(0)), 1); }
static void blob_dtor(void *h) { free(h); }
static void blob_release(void) { RET(tm_com_release(ARG(0), blob_dtor), 1); }
static void blob_get_ptr(void) {
    bsr_blob_t *b = (bsr_blob_t *)tm_com_host(ARG(0));
    RET(b ? b->data_va : 0, 1);
}
static void blob_get_size(void) {
    bsr_blob_t *b = (bsr_blob_t *)tm_com_host(ARG(0));
    RET(b ? b->size : 0, 1);
}
static tm_shim_fn g_blob_vtbl[5] = { blob_qi, blob_addref, blob_release, blob_get_ptr, blob_get_size };
static tm_com_class g_blob_cls = { "ID3DBlob", 5, g_blob_vtbl, 0, 0, 0, 0 };

static uint32_t make_blob(const void *bytes, uint32_t size) {
    static int cls_inited = 0;
    if (!cls_inited) { tm_com_class_init(&g_blob_cls); cls_inited = 1; }
    uint32_t data_va = tm_galloc(size ? size : 16);
    if (!data_va) return 0;
    if (size && bytes) memcpy(G2H(data_va), bytes, size);
    bsr_blob_t *b = (bsr_blob_t *)calloc(1, sizeof *b);
    b->data_va = data_va;
    b->size = size;
    return tm_com_new(&g_blob_cls, b);
}

/* ---- Minimal DXBC container + SM4.0 bytecode + RDEF builder ---- */
typedef struct {
    const char *semantic;
    uint32_t index;
    uint32_t sysval;    /* 0=None, 1=SV_Position, 64=SV_Target */
    uint32_t reg;
    uint32_t mask;      /* bitmask 0xF=xyzw, 0x3=xy */
    uint32_t rw_mask;   /* read/write mask */
} sgn_elem_t;

typedef struct {
    const char *name;
    uint32_t start_offset;
    uint32_t size;
} rdef_var_spec_t;

typedef struct {
    const char *name;
    uint32_t type; /* 0=CBUFFER, 2=TEXTURE, 3=SAMPLER */
    uint32_t dim;  /* 0=NA, 4=TEX2D */
    uint32_t bind_point;
} rdef_res_spec_t;

static uint32_t build_sgn_chunk(uint8_t *out, const sgn_elem_t *elems, uint32_t count) {
    uint32_t str_off = 8 + count * 24;
    uint32_t pos = str_off;
    uint32_t name_offs[16];
    for (uint32_t i = 0; i < count; i++) {
        name_offs[i] = pos;
        uint32_t len = (uint32_t)strlen(elems[i].semantic) + 1;
        memcpy(out + pos, elems[i].semantic, len);
        pos += len;
    }
    while (pos & 3u) out[pos++] = 0xAB;
    uint32_t hdr[2] = { count, 8 };
    memcpy(out, hdr, 8);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t rec[6] = {
            name_offs[i],
            elems[i].index,
            elems[i].sysval,
            3u, /* Float32 */
            elems[i].reg,
            (elems[i].mask & 0xFu) | ((elems[i].rw_mask & 0xFu) << 8)
        };
        memcpy(out + 8 + i * 24, rec, 24);
    }
    return pos;
}

static uint32_t build_rdef_chunk(uint8_t *out, uint32_t prog_type,
                                 const rdef_var_spec_t *vars, uint32_t nvars, uint32_t cb_size,
                                 const rdef_res_spec_t *res, uint32_t nres) {
    /* Minimal SM4.0 RDEF chunk (28-byte header, optional 1 $Globals cbuffer, bound resources) */
    uint32_t has_cb = nvars > 0 ? 1u : 0u;
    uint32_t pos = 28;
    uint32_t cb_off = has_cb ? pos : 0;
    if (has_cb) pos += 24;
    uint32_t var_off = has_cb ? pos : 0;
    if (has_cb) pos += nvars * 24;
    uint32_t rb_off = nres ? pos : 0;
    pos += nres * 32;

    uint32_t cb_name_off = 0, creator_off = 0;
    uint32_t var_name_off[16], res_name_off[16];
    if (has_cb) {
        cb_name_off = pos;
        memcpy(out + pos, "$Globals", 9); pos += 9;
        for (uint32_t i = 0; i < nvars; i++) {
            var_name_off[i] = pos;
            uint32_t l = (uint32_t)strlen(vars[i].name) + 1;
            memcpy(out + pos, vars[i].name, l); pos += l;
        }
    }
    for (uint32_t i = 0; i < nres; i++) {
        res_name_off[i] = pos;
        uint32_t l = (uint32_t)strlen(res[i].name) + 1;
        memcpy(out + pos, res[i].name, l); pos += l;
    }
    creator_off = pos;
    memcpy(out + pos, "PlumDXBC", 9); pos += 9;
    while (pos & 3u) out[pos++] = 0;

    uint32_t target = ((prog_type ? 0xFFFEu : 0xFFFFu) << 16) | 0x0400u; /* vs_4_0 / ps_4_0 */
    uint32_t hdr[7] = { has_cb, cb_off, nres, rb_off, target, 0, creator_off };
    memcpy(out, hdr, 28);

    if (has_cb) {
        uint32_t cbr[6] = { cb_name_off, nvars, var_off, cb_size, 0, 0 };
        memcpy(out + cb_off, cbr, 24);
        for (uint32_t i = 0; i < nvars; i++) {
            uint32_t vr[6] = { var_name_off[i], vars[i].start_offset, vars[i].size, 2u /* USED */, 0, 0 };
            memcpy(out + var_off + i * 24, vr, 24);
        }
    }
    for (uint32_t i = 0; i < nres; i++) {
        uint32_t rr[8] = {
            res_name_off[i], res[i].type,
            res[i].type == 2u ? 5u : 0u, /* ReturnType: 5=FLOAT */
            res[i].dim, 0, res[i].bind_point, 1, 0
        };
        memcpy(out + rb_off + i * 32, rr, 32);
    }
    return pos;
}

static uint32_t build_dxbc(uint8_t *out, uint32_t prog_type,
                           const sgn_elem_t *in_e, uint32_t in_n,
                           const sgn_elem_t *out_e, uint32_t out_n,
                           const uint32_t *shdr_dwords, uint32_t shdr_n,
                           const rdef_var_spec_t *vars, uint32_t nvars, uint32_t cb_size,
                           const rdef_res_spec_t *res, uint32_t nres) {
    uint8_t rdef[512], isgn[512], osgn[512];
    uint32_t rdef_sz = build_rdef_chunk(rdef, prog_type, vars, nvars, cb_size, res, nres);
    uint32_t isgn_sz = build_sgn_chunk(isgn, in_e, in_n);
    uint32_t osgn_sz = build_sgn_chunk(osgn, out_e, out_n);
    uint32_t shdr_sz = shdr_n * 4u;

    uint32_t hdr_sz = 32 + 4 * 4;
    uint32_t off0 = hdr_sz;
    uint32_t off1 = off0 + 8 + rdef_sz;
    uint32_t off2 = off1 + 8 + isgn_sz;
    uint32_t off3 = off2 + 8 + osgn_sz;
    uint32_t total = off3 + 8 + shdr_sz;

    memset(out, 0, hdr_sz);
    memcpy(out + 0, "DXBC", 4);
    uint32_t one = 1, nchunks = 4;
    memcpy(out + 20, &one, 4);
    memcpy(out + 24, &total, 4);
    memcpy(out + 28, &nchunks, 4);
    memcpy(out + 32, &off0, 4);
    memcpy(out + 36, &off1, 4);
    memcpy(out + 40, &off2, 4);
    memcpy(out + 44, &off3, 4);

    memcpy(out + off0, "RDEF", 4); memcpy(out + off0 + 4, &rdef_sz, 4); memcpy(out + off0 + 8, rdef, rdef_sz);
    memcpy(out + off1, "ISGN", 4); memcpy(out + off1 + 4, &isgn_sz, 4); memcpy(out + off1 + 8, isgn, isgn_sz);
    memcpy(out + off2, "OSGN", 4); memcpy(out + off2 + 4, &osgn_sz, 4); memcpy(out + off2 + 8, osgn, osgn_sz);
    memcpy(out + off3, "SHDR", 4); memcpy(out + off3 + 4, &shdr_sz, 4); memcpy(out + off3 + 8, shdr_dwords, shdr_sz);
    return total;
}

/* SM4.0 token helpers */
#define OP_ADD          0u
#define OP_DIV          14u
#define OP_MAD          50u
#define OP_MAX          52u
#define OP_MOV          54u
#define OP_RET          62u
#define OP_SAMPLE       69u
#define OP_DCL_RES      88u
#define OP_DCL_CB       89u
#define OP_DCL_SMP      90u
#define OP_DCL_IN       95u
#define OP_DCL_IN_PS    98u
#define OP_DCL_OUT      101u
#define OP_DCL_OUT_SIV  103u
#define OP_DCL_TEMPS    104u
#define OP_DCL_GFLAGS   106u

#define TOK(op, len, ctrl)       (((op) & 0x7FFu) | (((ctrl) & 0x1FFFu) << 11) | (((len) & 0x7Fu) << 24))
#define TOK_SAT(op, len, ctrl)   (TOK((op), (len), (ctrl)) | (1u << 13))

#define SWIZ(x,y,z,w)   (((x)&3u) | (((y)&3u)<<2) | (((z)&3u)<<4) | (((w)&3u)<<6))
#define SWIZ_XYZW       SWIZ(0,1,2,3)
#define SWIZ_XXXX       SWIZ(0,0,0,0)
#define SWIZ_YYYY       SWIZ(1,1,1,1)
#define SWIZ_ZZZZ       SWIZ(2,2,2,2)
#define SWIZ_WWWW       SWIZ(3,3,3,3)

#define DST_REG(type, mask)        (2u | (0u<<2) | (((mask)&0xFu)<<4) | ((type)<<12) | (1u<<20))
#define SRC_REG(type, swz)         (2u | (1u<<2) | (((swz)&0xFFu)<<4) | ((type)<<12) | (1u<<20))
#define SRC_REG_NEG(type, swz)     (SRC_REG((type), (swz)) | (1u<<31))
#define EXT_NEG                    (1u | (1u<<6))
#define SRC_CB(swz)                (2u | (1u<<2) | (((swz)&0xFFu)<<4) | (8u<<12) | (2u<<20))
#define DCL_CB_OP()                (2u | (1u<<2) | (SWIZ_XYZW<<4) | (8u<<12) | (2u<<20))
#define REG_T(swz)                 (2u | (1u<<2) | (((swz)&0xFFu)<<4) | (7u<<12) | (1u<<20))
#define REG_T_DCL()                (0u | (7u<<12) | (1u<<20))
#define REG_S()                    (0u | (6u<<12) | (1u<<20))
#define IMM4()                     (2u | (4u<<12))

typedef struct { uint32_t w[256]; uint32_t n; } sh_buf;

/* The Steam build's 2D shaders add a `Brightness` constant (cb0) to the colour; the GOG build
   (VC++ 2012 exe) has the older HLSL without it, never fills cb0 and binds no constant buffer for
   PSMain/PSMainColorFill, so the add read whatever was bound: black Bink movies, a white menu
   backdrop, white letterbox bars. Set from the HLSL source by bsr_shim_D3DCompile. */
static int g_hlsl_brightness = 1;
/* `add_sat dst, src, Brightness`: the operand is cb0[0].<c> (3 dwords) or l(0.0) (2 dwords). */
static uint32_t brightness_len(void) { return g_hlsl_brightness ? 3u : 2u; }

static void sh_init(sh_buf *b, uint32_t prog_type) {
    b->w[0] = (prog_type << 16) | 0x40u;
    b->w[1] = 0;
    b->n = 2;
}
static void sh_u(sh_buf *b, uint32_t v) { if (b->n < 256) b->w[b->n++] = v; }
static void sh_f(sh_buf *b, float f) { uint32_t u; memcpy(&u, &f, 4); sh_u(b, u); }
static void sh_end(sh_buf *b) { sh_u(b, TOK(OP_RET, 1, 0)); b->w[1] = b->n; }
static void sh_brightness(sh_buf *b, uint32_t swz) {
    if (g_hlsl_brightness) { sh_u(b, SRC_CB(swz)); sh_u(b, 0); sh_u(b, 0); }
    else { sh_u(b, 1u | (4u << 12)); sh_f(b, 0.0f); }
}

/* 1. VSMain */
static uint32_t emit_VSMain(uint8_t *out) {
    static const sgn_elem_t in_e[] = {
        { "POSITION", 0, 0, 0, 0xF, 0x3 },
        { "TEXCOORD", 0, 0, 1, 0x3, 0x3 },
    };
    static const sgn_elem_t out_e[] = {
        { "SV_Position", 0, 1, 0, 0xF, 0x0 },
        { "TEXCOORD",    0, 0, 1, 0x3, 0xC },
    };
    sh_buf s; sh_init(&s, 1);
    sh_u(&s, TOK(OP_DCL_GFLAGS, 1, 1));
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT_SIV, 4, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 0); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 0); sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 0);
    sh_u(&s, TOK(OP_MOV, 8, 0)); sh_u(&s, DST_REG(2, 0xC)); sh_u(&s, 0);
    sh_u(&s, IMM4()); sh_f(&s, 0.0f); sh_f(&s, 0.0f); sh_f(&s, 0.0f); sh_f(&s, 1.0f);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 1); sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 1);
    sh_end(&s);
    return build_dxbc(out, 1, in_e, 2, out_e, 2, s.w, s.n, NULL, 0, 0, NULL, 0);
}

/* 2. PSMain */
static uint32_t emit_PSMain(uint8_t *out) {
    static const sgn_elem_t in_e[] = {
        { "SV_Position", 0, 1, 0, 0xF, 0x0 },
        { "TEXCOORD",    0, 0, 1, 0x3, 0x3 },
    };
    static const sgn_elem_t out_e[] = { { "SV_Target", 0, 64, 0, 0xF, 0x0 } };
    static const rdef_var_spec_t vars[] = { { "Brightness", 0, 4 } };
    static const rdef_res_spec_t res[] = {
        { "$Globals", 0, 0, 0 },
        { "TextureSampler", 3, 0, 0 },
        { "Tex0", 2, 4, 0 },
    };
    sh_buf s; sh_init(&s, 0);
    sh_u(&s, TOK(OP_DCL_GFLAGS, 1, 1));
    sh_u(&s, TOK(OP_DCL_CB, 4, 0)); sh_u(&s, DCL_CB_OP()); sh_u(&s, 0); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_SMP, 3, 0)); sh_u(&s, REG_S()); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_RES, 4, 3)); sh_u(&s, REG_T_DCL()); sh_u(&s, 0); sh_u(&s, 0x5555u);
    sh_u(&s, TOK(OP_DCL_IN_PS, 3, 2)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_TEMPS, 2, 0)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_SAMPLE, 9, 0));
    sh_u(&s, DST_REG(0, 0xF)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 1);
    sh_u(&s, REG_T(SWIZ_XYZW)); sh_u(&s, 0);
    sh_u(&s, REG_S()); sh_u(&s, 0);
    sh_u(&s, TOK_SAT(OP_ADD, 5 + brightness_len(), 0));
    sh_u(&s, DST_REG(2, 0x7)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ(0,1,2,0))); sh_u(&s, 0);
    sh_brightness(&s, SWIZ_XXXX);
    sh_u(&s, TOK(OP_MOV, 5, 0));
    sh_u(&s, DST_REG(2, 0x8)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ_WWWW)); sh_u(&s, 0);
    sh_end(&s);
    return build_dxbc(out, 0, in_e, 2, out_e, 1, s.w, s.n, vars, 1, 16, res, 3);
}

/* 3. VSMainBitmapFill */
static uint32_t emit_VSMainBitmapFill(uint8_t *out) {
    static const sgn_elem_t in_e[] = {
        { "POSITION", 0, 0, 0, 0xF, 0x3 },
        { "TEXCOORD", 0, 0, 1, 0x3, 0x3 },
        { "COLOR",    0, 0, 2, 0xF, 0xF },
        { "COLOR",    1, 0, 3, 0xF, 0xF },
    };
    static const sgn_elem_t out_e[] = {
        { "SV_POSITION", 0, 1, 0, 0xF, 0x0 },
        { "TEXCOORD",    0, 0, 1, 0x3, 0xC },
        { "COLOR",       0, 0, 2, 0xF, 0x0 },
        { "COLOR",       1, 0, 3, 0xF, 0x0 },
    };
    sh_buf s; sh_init(&s, 1);
    sh_u(&s, TOK(OP_DCL_GFLAGS, 1, 1));
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0xF)); sh_u(&s, 2);
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0xF)); sh_u(&s, 3);
    sh_u(&s, TOK(OP_DCL_OUT_SIV, 4, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 0); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 2);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 3);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 0); sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 0);
    sh_u(&s, TOK(OP_MOV, 8, 0)); sh_u(&s, DST_REG(2, 0xC)); sh_u(&s, 0);
    sh_u(&s, IMM4()); sh_f(&s, 0.0f); sh_f(&s, 0.0f); sh_f(&s, 0.0f); sh_f(&s, 1.0f);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 1); sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 1);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 2); sh_u(&s, SRC_REG(1, SWIZ_XYZW)); sh_u(&s, 2);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 3); sh_u(&s, SRC_REG(1, SWIZ_XYZW)); sh_u(&s, 3);
    sh_end(&s);
    return build_dxbc(out, 1, in_e, 4, out_e, 4, s.w, s.n, NULL, 0, 0, NULL, 0);
}

/* 4. PSMainBitmapFill */
static uint32_t emit_PSMainBitmapFill(uint8_t *out) {
    static const sgn_elem_t in_e[] = {
        { "SV_POSITION", 0, 1, 0, 0xF, 0x0 },
        { "TEXCOORD",    0, 0, 1, 0x3, 0x3 },
        { "COLOR",       0, 0, 2, 0xF, 0xF },
        { "COLOR",       1, 0, 3, 0xF, 0xF },
    };
    static const sgn_elem_t out_e[] = { { "SV_Target", 0, 64, 0, 0xF, 0x0 } };
    static const rdef_var_spec_t vars[] = {
        { "ColorSelect", 0, 4 },
        { "EnablePreMultipliedAlphaCorrection", 4, 4 },
        { "Brightness", 8, 4 },
    };
    static const rdef_res_spec_t res[] = {
        { "$Globals", 0, 0, 0 },
        { "TextureSampler", 3, 0, 0 },
        { "Tex0", 2, 4, 0 },
    };
    sh_buf s; sh_init(&s, 0);
    sh_u(&s, TOK(OP_DCL_GFLAGS, 1, 1));
    sh_u(&s, TOK(OP_DCL_CB, 4, 0)); sh_u(&s, DCL_CB_OP()); sh_u(&s, 0); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_SMP, 3, 0)); sh_u(&s, REG_S()); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_RES, 4, 3)); sh_u(&s, REG_T_DCL()); sh_u(&s, 0); sh_u(&s, 0x5555u);
    sh_u(&s, TOK(OP_DCL_IN_PS, 3, 2)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_IN_PS, 3, 2)); sh_u(&s, DST_REG(1, 0xF)); sh_u(&s, 2);
    sh_u(&s, TOK(OP_DCL_IN_PS, 3, 2)); sh_u(&s, DST_REG(1, 0xF)); sh_u(&s, 3);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_TEMPS, 2, 0)); sh_u(&s, 2);
    sh_u(&s, TOK(OP_SAMPLE, 9, 0));
    sh_u(&s, DST_REG(0, 0xF)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 1);
    sh_u(&s, REG_T(SWIZ_XYZW)); sh_u(&s, 0);
    sh_u(&s, REG_S()); sh_u(&s, 0);
    sh_u(&s, TOK(OP_MAX, 8, 0));
    sh_u(&s, DST_REG(0, 0x1)); sh_u(&s, 1);
    sh_u(&s, SRC_REG(0, SWIZ_WWWW)); sh_u(&s, 0);
    sh_u(&s, SRC_CB(SWIZ_YYYY)); sh_u(&s, 0); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DIV, 7, 0));
    sh_u(&s, DST_REG(0, 0x7)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ(0,1,2,0))); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ_XXXX)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_ADD, 8, 0));
    sh_u(&s, DST_REG(0, 0xF)); sh_u(&s, 1);
    sh_u(&s, SRC_REG(0, SWIZ_WWWW)); sh_u(&s, 0);
    sh_u(&s, SRC_REG_NEG(0, SWIZ_XYZW)); sh_u(&s, EXT_NEG); sh_u(&s, 0);
    sh_u(&s, TOK(OP_MAD, 10, 0));
    sh_u(&s, DST_REG(0, 0xF)); sh_u(&s, 0);
    sh_u(&s, SRC_CB(SWIZ_XXXX)); sh_u(&s, 0); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ_XYZW)); sh_u(&s, 1);
    sh_u(&s, SRC_REG(0, SWIZ_XYZW)); sh_u(&s, 0);
    sh_u(&s, TOK(OP_MAD, 9, 0));
    sh_u(&s, DST_REG(0, 0xF)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ_XYZW)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(1, SWIZ_XYZW)); sh_u(&s, 2);
    sh_u(&s, SRC_REG(1, SWIZ_XYZW)); sh_u(&s, 3);
    sh_u(&s, TOK_SAT(OP_ADD, 5 + brightness_len(), 0));
    sh_u(&s, DST_REG(2, 0x7)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ(0,1,2,0))); sh_u(&s, 0);
    sh_brightness(&s, SWIZ_ZZZZ);
    sh_u(&s, TOK(OP_MOV, 5, 0));
    sh_u(&s, DST_REG(2, 0x8)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(0, SWIZ_WWWW)); sh_u(&s, 0);
    sh_end(&s);
    return build_dxbc(out, 0, in_e, 4, out_e, 1, s.w, s.n, vars, 3, 16, res, 3);
}

/* 5. VSMainColorFill */
static uint32_t emit_VSMainColorFill(uint8_t *out) {
    static const sgn_elem_t in_e[] = {
        { "POSITION", 0, 0, 0, 0xF, 0x3 },
        { "TEXCOORD", 0, 0, 1, 0x3, 0x0 },
        { "COLOR",    0, 0, 2, 0xF, 0xF },
        { "COLOR",    1, 0, 3, 0xF, 0x0 },
    };
    static const sgn_elem_t out_e[] = {
        { "SV_POSITION", 0, 1, 0, 0xF, 0x0 },
        { "COLOR",       0, 0, 1, 0xF, 0x0 },
    };
    sh_buf s; sh_init(&s, 1);
    sh_u(&s, TOK(OP_DCL_GFLAGS, 1, 1));
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0x3)); sh_u(&s, 0);
    sh_u(&s, TOK(OP_DCL_IN, 3, 0)); sh_u(&s, DST_REG(1, 0xF)); sh_u(&s, 2);
    sh_u(&s, TOK(OP_DCL_OUT_SIV, 4, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 0); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0x3)); sh_u(&s, 0); sh_u(&s, SRC_REG(1, SWIZ(0,1,0,0))); sh_u(&s, 0);
    sh_u(&s, TOK(OP_MOV, 8, 0)); sh_u(&s, DST_REG(2, 0xC)); sh_u(&s, 0);
    sh_u(&s, IMM4()); sh_f(&s, 0.0f); sh_f(&s, 0.0f); sh_f(&s, 0.0f); sh_f(&s, 1.0f);
    sh_u(&s, TOK(OP_MOV, 5, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 1); sh_u(&s, SRC_REG(1, SWIZ_XYZW)); sh_u(&s, 2);
    sh_end(&s);
    return build_dxbc(out, 1, in_e, 4, out_e, 2, s.w, s.n, NULL, 0, 0, NULL, 0);
}

/* 6. PSMainColorFill */
static uint32_t emit_PSMainColorFill(uint8_t *out) {
    static const sgn_elem_t in_e[] = {
        { "SV_POSITION", 0, 1, 0, 0xF, 0x0 },
        { "COLOR",       0, 0, 1, 0xF, 0xF },
    };
    static const sgn_elem_t out_e[] = { { "SV_Target", 0, 64, 0, 0xF, 0x0 } };
    static const rdef_var_spec_t vars[] = { { "Brightness", 0, 4 } };
    static const rdef_res_spec_t res[] = { { "$Globals", 0, 0, 0 } };
    sh_buf s; sh_init(&s, 0);
    sh_u(&s, TOK(OP_DCL_GFLAGS, 1, 1));
    sh_u(&s, TOK(OP_DCL_CB, 4, 0)); sh_u(&s, DCL_CB_OP()); sh_u(&s, 0); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_IN_PS, 3, 2)); sh_u(&s, DST_REG(1, 0xF)); sh_u(&s, 1);
    sh_u(&s, TOK(OP_DCL_OUT, 3, 0)); sh_u(&s, DST_REG(2, 0xF)); sh_u(&s, 0);
    sh_u(&s, TOK_SAT(OP_ADD, 5 + brightness_len(), 0));
    sh_u(&s, DST_REG(2, 0x7)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(1, SWIZ(0,1,2,0))); sh_u(&s, 1);
    sh_brightness(&s, SWIZ_XXXX);
    sh_u(&s, TOK(OP_MOV, 5, 0));
    sh_u(&s, DST_REG(2, 0x8)); sh_u(&s, 0);
    sh_u(&s, SRC_REG(1, SWIZ_WWWW)); sh_u(&s, 1);
    sh_end(&s);
    return build_dxbc(out, 0, in_e, 2, out_e, 1, s.w, s.n, vars, 1, 16, res, 1);
}

void bsr_shim_D3DCompile(void) {
    const char *entry = ARGS(5), *target = ARGS(6);
    uint32_t ppCode = ARG(9), ppErr = ARG(10);
    if (ppCode) wr32(ppCode, 0);
    if (ppErr) wr32(ppErr, 0);
    uint8_t dxbc[2048];
    uint32_t sz = 0;
    {
        /* D3DCompile(pSrcData, SrcDataSize, ...): look for the Brightness constant in the HLSL */
        uint32_t src = ARG(0), len = ARG(1);
        int found = 0;
        if (src && len > 10 && len < (1u << 20)) {
            const char *h = (const char *)G2H(src);
            for (uint32_t i = 0; i + 10 <= len && !found; i++)
                if (h[i] == 'B' && !memcmp(h + i, "Brightness", 10)) found = 1;
        }
        g_hlsl_brightness = found;
    }
    if (entry) {
        if (!strcmp(entry, "VSMain")) sz = emit_VSMain(dxbc);
        else if (!strcmp(entry, "PSMain")) sz = emit_PSMain(dxbc);
        else if (!strcmp(entry, "VSMainBitmapFill")) sz = emit_VSMainBitmapFill(dxbc);
        else if (!strcmp(entry, "PSMainBitmapFill")) sz = emit_PSMainBitmapFill(dxbc);
        else if (!strcmp(entry, "VSMainColorFill")) sz = emit_VSMainColorFill(dxbc);
        else if (!strcmp(entry, "PSMainColorFill")) sz = emit_PSMainColorFill(dxbc);
    }
    if (sz > 0) {
        uint32_t blob = make_blob(dxbc, sz);
        if (ppCode) wr32(ppCode, blob);
        TM_INFO("D3DCompile(%s, %s) -> OK (%u bytes DXBC%s)", entry ? entry : "?", target ? target : "?", sz,
                g_hlsl_brightness ? "" : ", HLSL without Brightness");
        RET(0, 11);
    }
    TM_WARN("D3DCompile(entry=%s, target=%s, size=%u) -> E_FAIL", entry ? entry : "?", target ? target : "?", ARG(1));
    RET(0x80004005u, 11);
}

/* ============================================================================
 * Clean-room D3DReflect (ID3D11ShaderReflection + ConstantBuffer + Variable)
 * Parses ISGN / OSGN / RDEF directly out of any DXBC blob.
 * ============================================================================ */
typedef struct {
    uint32_t name_va;
    uint32_t semantic_index;
    uint32_t reg;
    uint32_t sysval;
    uint32_t comp_type;
    uint8_t  mask;
    uint8_t  rw_mask;
    uint32_t stream;
} refl_param_t;

typedef struct {
    uint32_t name_va;
    uint32_t start_offset;
    uint32_t size;
    uint32_t flags;
    uint32_t guest_obj;
} refl_var_t;

typedef struct {
    uint32_t name_va;
    uint32_t type;
    uint32_t size;
    uint32_t flags;
    refl_var_t *vars;
    uint32_t nvars;
    uint32_t guest_obj;
} refl_cb_t;

typedef struct {
    uint32_t name_va;
    uint32_t type;
    uint32_t bind_point;
    uint32_t bind_count;
    uint32_t flags;
    uint32_t ret_type;
    uint32_t dim;
    uint32_t num_samples;
} refl_res_t;

typedef struct {
    uint32_t dxbc_va;
    uint32_t dxbc_sz;
    uint32_t version;
    uint32_t creator_va;
    refl_param_t *in_params;  uint32_t nin;
    refl_param_t *out_params; uint32_t nout;
    refl_cb_t    *cbs;        uint32_t ncbs;
    refl_res_t   *res;        uint32_t nres;
} refl_shader_t;

static uint32_t gstrdup(const char *s) {
    if (!s) s = "";
    uint32_t n = (uint32_t)strlen(s) + 1;
    uint32_t va = tm_galloc(n);
    if (va) memcpy(G2H(va), s, n);
    return va;
}

/* ---- ID3D11ShaderReflectionVariable (not IUnknown: slot 0 = GetDesc) ---- */
static void var_GetDesc(void) {
    refl_var_t *v = (refl_var_t *)tm_com_host(ARG(0));
    uint32_t d = ARG(1);
    if (!v || !d) RET(0x80004005u, 2);
    memset(G2H(d), 0, 36);
    wr32(d + 0, v->name_va);
    wr32(d + 4, v->start_offset);
    wr32(d + 8, v->size);
    wr32(d + 12, v->flags);
    wr32(d + 20, 0xFFFFFFFFu); /* StartTexture */
    wr32(d + 28, 0xFFFFFFFFu); /* StartSampler */
    RET(0, 2);
}
static void var_stub1(void) { RET(0, 1); }
static void var_stub2(void) { RET(0, 2); }
static tm_shim_fn g_var_vtbl[4] = { var_GetDesc, var_stub1, var_stub1, var_stub2 };
static tm_com_class g_var_cls = { "ID3D11ShaderReflectionVariable", 4, g_var_vtbl, 0, 0, 0, 0 };

/* ---- ID3D11ShaderReflectionConstantBuffer (not IUnknown: slot 0 = GetDesc) ---- */
static void cb_GetDesc(void) {
    refl_cb_t *c = (refl_cb_t *)tm_com_host(ARG(0));
    uint32_t d = ARG(1);
    if (!c || !d) RET(0x80004005u, 2);
    memset(G2H(d), 0, 20);
    wr32(d + 0, c->name_va);
    wr32(d + 4, c->type);
    wr32(d + 8, c->nvars);
    wr32(d + 12, c->size);
    wr32(d + 16, c->flags);
    RET(0, 2);
}
static void cb_GetVarByIndex(void) {
    refl_cb_t *c = (refl_cb_t *)tm_com_host(ARG(0));
    uint32_t idx = ARG(1);
    if (!c || idx >= c->nvars) RET(0, 2);
    RET(c->vars[idx].guest_obj, 2);
}
static void cb_GetVarByName(void) {
    refl_cb_t *c = (refl_cb_t *)tm_com_host(ARG(0));
    const char *nm = ARGS(1);
    if (c && nm) {
        for (uint32_t i = 0; i < c->nvars; i++) {
            const char *vn = c->vars[i].name_va ? (const char *)G2H(c->vars[i].name_va) : "";
            if (!strcmp(vn, nm)) RET(c->vars[i].guest_obj, 2);
        }
    }
    RET(0, 2);
}
static tm_shim_fn g_cb_vtbl[3] = { cb_GetDesc, cb_GetVarByIndex, cb_GetVarByName };
static tm_com_class g_cb_cls = { "ID3D11ShaderReflectionConstantBuffer", 3, g_cb_vtbl, 0, 0, 0, 0 };

/* ---- ID3D11ShaderReflection (IUnknown + methods) ---- */
static void refl_qi(void) {
    uint32_t o = ARG(0), ppv = ARG(2);
    tm_com_addref(o);
    if (ppv) wr32(ppv, o);
    RET(0, 3);
}
static void refl_addref(void) { RET(tm_com_addref(ARG(0)), 1); }
static void refl_dtor(void *h) {
    refl_shader_t *r = (refl_shader_t *)h;
    if (!r) return;
    if (r->creator_va) tm_gfree(r->creator_va);
    for (uint32_t i = 0; i < r->nin; i++)
        if (r->in_params[i].name_va) tm_gfree(r->in_params[i].name_va);
    free(r->in_params);
    for (uint32_t i = 0; i < r->nout; i++)
        if (r->out_params[i].name_va) tm_gfree(r->out_params[i].name_va);
    free(r->out_params);
    for (uint32_t i = 0; i < r->ncbs; i++) {
        for (uint32_t j = 0; j < r->cbs[i].nvars; j++) {
            if (r->cbs[i].vars[j].guest_obj) tm_com_release(r->cbs[i].vars[j].guest_obj, NULL);
            if (r->cbs[i].vars[j].name_va) tm_gfree(r->cbs[i].vars[j].name_va);
        }
        free(r->cbs[i].vars);
        if (r->cbs[i].guest_obj) tm_com_release(r->cbs[i].guest_obj, NULL);
        if (r->cbs[i].name_va) tm_gfree(r->cbs[i].name_va);
    }
    free(r->cbs);
    for (uint32_t i = 0; i < r->nres; i++)
        if (r->res[i].name_va) tm_gfree(r->res[i].name_va);
    free(r->res);
    free(r);
}
static void refl_release(void) { RET(tm_com_release(ARG(0), refl_dtor), 1); }

static void refl_GetDesc(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    uint32_t d = ARG(1);
    if (!r || !d) RET(0x80004005u, 2);
    memset(G2H(d), 0, 152);
    wr32(d + 0, r->version);
    wr32(d + 4, r->creator_va);
    wr32(d + 12, r->ncbs);
    wr32(d + 16, r->nres);
    wr32(d + 20, r->nin);
    wr32(d + 24, r->nout);
    RET(0, 2);
}
static void refl_GetCBByIndex(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    uint32_t idx = ARG(1);
    if (!r || idx >= r->ncbs) RET(0, 2);
    RET(r->cbs[idx].guest_obj, 2);
}
static void refl_GetCBByName(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    const char *nm = ARGS(1);
    if (r && nm) {
        for (uint32_t i = 0; i < r->ncbs; i++) {
            const char *cn = r->cbs[i].name_va ? (const char *)G2H(r->cbs[i].name_va) : "";
            if (!strcmp(cn, nm)) RET(r->cbs[i].guest_obj, 2);
        }
    }
    RET(0, 2);
}
static void write_res_desc(uint32_t d, const refl_res_t *rr) {
    memset(G2H(d), 0, 32);
    wr32(d + 0, rr->name_va);
    wr32(d + 4, rr->type);
    wr32(d + 8, rr->bind_point);
    wr32(d + 12, rr->bind_count);
    wr32(d + 16, rr->flags);
    wr32(d + 20, rr->ret_type);
    wr32(d + 24, rr->dim);
    wr32(d + 28, rr->num_samples);
}
static void refl_GetResBindDesc(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    uint32_t idx = ARG(1), d = ARG(2);
    if (!r || !d || idx >= r->nres) RET(0x80070057u, 3);
    write_res_desc(d, &r->res[idx]);
    RET(0, 3);
}
static void write_sig_param(uint32_t d, const refl_param_t *p) {
    memset(G2H(d), 0, 28);
    wr32(d + 0, p->name_va);
    wr32(d + 4, p->semantic_index);
    wr32(d + 8, p->reg);
    wr32(d + 12, p->sysval);
    wr32(d + 16, p->comp_type);
    wr8(d + 20, p->mask);
    wr8(d + 21, p->rw_mask);
    wr32(d + 24, p->stream);
}
static void refl_GetInputParam(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    uint32_t idx = ARG(1), d = ARG(2);
    if (!r || !d || idx >= r->nin) RET(0x80070057u, 3);
    write_sig_param(d, &r->in_params[idx]);
    RET(0, 3);
}
static void refl_GetOutputParam(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    uint32_t idx = ARG(1), d = ARG(2);
    if (!r || !d || idx >= r->nout) RET(0x80070057u, 3);
    write_sig_param(d, &r->out_params[idx]);
    RET(0, 3);
}
static void refl_GetPatchParam(void) { RET(0x80070057u, 3); }
static void refl_GetVarByName(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    const char *nm = ARGS(1);
    if (r && nm) {
        for (uint32_t c = 0; c < r->ncbs; c++) {
            for (uint32_t v = 0; v < r->cbs[c].nvars; v++) {
                const char *vn = r->cbs[c].vars[v].name_va ? (const char *)G2H(r->cbs[c].vars[v].name_va) : "";
                if (!strcmp(vn, nm)) RET(r->cbs[c].vars[v].guest_obj, 2);
            }
        }
    }
    RET(0, 2);
}
static void refl_GetResBindByName(void) {
    refl_shader_t *r = (refl_shader_t *)tm_com_host(ARG(0));
    const char *nm = ARGS(1); uint32_t d = ARG(2);
    if (r && nm && d) {
        for (uint32_t i = 0; i < r->nres; i++) {
            const char *rn = r->res[i].name_va ? (const char *)G2H(r->res[i].name_va) : "";
            if (!strcmp(rn, nm)) { write_res_desc(d, &r->res[i]); RET(0, 3); }
        }
    }
    RET(0x80070057u, 3);
}
static void refl_ret0_1(void) { RET(0, 1); }
static void refl_ret0_2(void) { RET(0, 2); }
static void refl_ret0_4(void) { RET(0, 4); }
static tm_shim_fn g_refl_vtbl[22] = {
    refl_qi, refl_addref, refl_release,
    refl_GetDesc, refl_GetCBByIndex, refl_GetCBByName, refl_GetResBindDesc,
    refl_GetInputParam, refl_GetOutputParam, refl_GetPatchParam,
    refl_GetVarByName, refl_GetResBindByName,
    refl_ret0_1, refl_ret0_1, refl_ret0_1, refl_ret0_1, refl_ret0_1, refl_ret0_1,
    refl_ret0_4, refl_ret0_1, refl_ret0_2, refl_ret0_1
};
static tm_com_class g_refl_cls = { "ID3D11ShaderReflection", 22, g_refl_vtbl, 0, 0, 0, 0 };

static void parse_sgn(const uint8_t *chunk, uint32_t csz, int has_stream, int has_prec,
                      refl_param_t **out_arr, uint32_t *out_n) {
    if (csz < 8) return;
    uint32_t n = u32le(chunk);
    if (n > 64) n = 64;
    uint32_t rec_sz = 24u + (has_stream ? 4u : 0u) + (has_prec ? 4u : 0u);
    if (8 + n * rec_sz > csz) return;
    refl_param_t *arr = (refl_param_t *)calloc(n ? n : 1, sizeof *arr);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = chunk + 8 + i * rec_sz;
        uint32_t o = 0;
        if (has_stream) { arr[i].stream = u32le(e + o); o += 4; }
        uint32_t name_off = u32le(e + o); o += 4;
        arr[i].name_va = (name_off < csz) ? gstrdup((const char *)(chunk + name_off)) : gstrdup("");
        arr[i].semantic_index = u32le(e + o); o += 4;
        arr[i].sysval = u32le(e + o); o += 4;
        arr[i].comp_type = u32le(e + o); o += 4;
        arr[i].reg = u32le(e + o); o += 4;
        uint32_t m = u32le(e + o);
        arr[i].mask = (uint8_t)(m & 0xFu);
        arr[i].rw_mask = (uint8_t)((m >> 8) & 0xFu);
    }
    *out_arr = arr;
    *out_n = n;
}

static void parse_rdef(const uint8_t *chunk, uint32_t csz, refl_shader_t *r) {
    if (csz < 28) return;
    uint32_t cb_n = u32le(chunk + 0), cb_off = u32le(chunk + 4);
    uint32_t rb_n = u32le(chunk + 8), rb_off = u32le(chunk + 12);
    uint32_t target = u32le(chunk + 16);
    uint32_t creator_off = u32le(chunk + 24);
    r->version = target;
    r->creator_va = (creator_off < csz) ? gstrdup((const char *)(chunk + creator_off)) : gstrdup("");
    uint32_t major = (target >> 8) & 0xFFu;
    uint32_t var_rec_sz = (major >= 5) ? 40u : 24u;
    if (cb_n > 32) cb_n = 32;
    if (cb_n && cb_off + cb_n * 24 <= csz) {
        r->cbs = (refl_cb_t *)calloc(cb_n, sizeof(refl_cb_t));
        r->ncbs = cb_n;
        for (uint32_t i = 0; i < cb_n; i++) {
            const uint8_t *c = chunk + cb_off + i * 24;
            uint32_t noff = u32le(c + 0), vn = u32le(c + 4), voff = u32le(c + 8);
            r->cbs[i].name_va = (noff < csz) ? gstrdup((const char *)(chunk + noff)) : gstrdup("");
            r->cbs[i].size = u32le(c + 12);
            r->cbs[i].flags = u32le(c + 16);
            r->cbs[i].type = u32le(c + 20);
            r->cbs[i].guest_obj = tm_com_new(&g_cb_cls, &r->cbs[i]);
            if (vn > 256) vn = 256;
            if (vn && voff + vn * var_rec_sz <= csz) {
                r->cbs[i].vars = (refl_var_t *)calloc(vn, sizeof(refl_var_t));
                r->cbs[i].nvars = vn;
                for (uint32_t j = 0; j < vn; j++) {
                    const uint8_t *v = chunk + voff + j * var_rec_sz;
                    uint32_t vnoff = u32le(v + 0);
                    r->cbs[i].vars[j].name_va = (vnoff < csz) ? gstrdup((const char *)(chunk + vnoff)) : gstrdup("");
                    r->cbs[i].vars[j].start_offset = u32le(v + 4);
                    r->cbs[i].vars[j].size = u32le(v + 8);
                    r->cbs[i].vars[j].flags = u32le(v + 12);
                    r->cbs[i].vars[j].guest_obj = tm_com_new(&g_var_cls, &r->cbs[i].vars[j]);
                }
            }
        }
    }
    if (rb_n > 128) rb_n = 128;
    if (rb_n && rb_off + rb_n * 32 <= csz) {
        r->res = (refl_res_t *)calloc(rb_n, sizeof(refl_res_t));
        r->nres = rb_n;
        for (uint32_t i = 0; i < rb_n; i++) {
            const uint8_t *b = chunk + rb_off + i * 32;
            uint32_t noff = u32le(b + 0);
            r->res[i].name_va = (noff < csz) ? gstrdup((const char *)(chunk + noff)) : gstrdup("");
            r->res[i].type = u32le(b + 4);
            r->res[i].ret_type = u32le(b + 8);
            r->res[i].dim = u32le(b + 12);
            r->res[i].num_samples = u32le(b + 16);
            r->res[i].bind_point = u32le(b + 20);
            r->res[i].bind_count = u32le(b + 24);
            r->res[i].flags = u32le(b + 28);
        }
    }
}

void bsr_shim_D3DReflect(void) {
    /* D3DReflect(pSrcData, SrcDataSize, pInterface, ppReflector) */
    static int cls_inited = 0;
    if (!cls_inited) {
        tm_com_class_init(&g_var_cls);
        tm_com_class_init(&g_cb_cls);
        tm_com_class_init(&g_refl_cls);
        cls_inited = 1;
    }
    uint32_t src_va = ARG(0), sz = ARG(1), ppRefl = ARG(3);
    if (ppRefl) wr32(ppRefl, 0);
    if (!src_va || sz < 32) RET(0x80070057u, 4);
    const uint8_t *buf = (const uint8_t *)G2H(src_va);
    if (memcmp(buf, "DXBC", 4) != 0) RET(0x80070057u, 4);
    uint32_t nchunks = u32le(buf + 28);
    if (nchunks > 64 || 32 + nchunks * 4 > sz) RET(0x80070057u, 4);

    refl_shader_t *r = (refl_shader_t *)calloc(1, sizeof *r);
    r->dxbc_va = src_va;
    r->dxbc_sz = sz;
    for (uint32_t i = 0; i < nchunks; i++) {
        uint32_t off = u32le(buf + 32 + i * 4);
        if (off + 8 > sz) continue;
        const uint8_t *tag = buf + off;
        uint32_t csz = u32le(buf + off + 4);
        if (off + 8 + csz > sz) continue;
        const uint8_t *data = buf + off + 8;
        if (!memcmp(tag, "ISGN", 4)) parse_sgn(data, csz, 0, 0, &r->in_params, &r->nin);
        else if (!memcmp(tag, "ISG1", 4)) parse_sgn(data, csz, 1, 1, &r->in_params, &r->nin);
        else if (!memcmp(tag, "OSGN", 4)) parse_sgn(data, csz, 0, 0, &r->out_params, &r->nout);
        else if (!memcmp(tag, "OSG5", 4)) parse_sgn(data, csz, 1, 0, &r->out_params, &r->nout);
        else if (!memcmp(tag, "OSG1", 4)) parse_sgn(data, csz, 1, 1, &r->out_params, &r->nout);
        else if (!memcmp(tag, "RDEF", 4)) parse_rdef(data, csz, r);
    }
    uint32_t obj = tm_com_new(&g_refl_cls, r);
    if (ppRefl) wr32(ppRefl, obj);
    RET(0, 4);
}
