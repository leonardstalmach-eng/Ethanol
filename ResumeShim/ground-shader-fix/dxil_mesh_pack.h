#ifndef DXIL_MESH_PACK_H
#define DXIL_MESH_PACK_H

/*
 * dxil_mesh_pack.h — Bit-exact in-RAM DXIL mesh shader output packer, lossless
 * PS-ISG1 dead-channel zeroer / dead-element pruner, and optional Pass B retry
 * helper for Apple Silicon Metal (D3DMetal 3.0 / libmetalirconverter.dylib).
 *
 * Problem solved:
 *   1. Apple's libmetalirconverter emits Metal `struct vertex_out_t` fields in
 *      DXIL output-signature `elemID` order (0..N-1). Interleaved `float3` +
 *      `float` outputs insert 12 B Metal alignment padding per split scalar,
 *      inflating 28,672 B vertex outputs into 34,816 B / 35,840 B and failing
 *      Apple Silicon Metal's 32,768 B mesh output limit.
 *   2. Newly streamed 20-21 output terrain/surface mesh shaders can still sit at
 *      34,304 B even after sorting, AND ~161 complex MS+PS pipelines crash
 *      Apple's MTLCompilerService (`AGXCompilerCore` / `libLLVM.dylib`
 *      `llvm::RegAllocBase::allocatePhysRegs()`) on high live register pressure.
 *
 * Solution:
 *   - Pass A (`trim_level == 0`, 100% lossless):
 *       * If `ps_dxbc` is supplied, parses PS `ISG1` (`(SemanticName, SemanticIndex)`
 *         -> element-relative `ReadWriteMask`).
 *       * Prunes completely unread non-SV MS output elements (`ps_rw == 0` or absent
 *         from PS `ISG1`), deleting their void `storeVertexOutput` calls cleanly.
 *       * Shrinks trailing unread components on live non-SV elements (e.g. float4
 *         where PS only reads `.xy` -> float2) when the target `cols` MD value exists,
 *         dropping out-of-range component stores.
 *       * Zeroes interior unread scalar channels (`val -> 0.0f / 0i32`) so Metal
 *         LLVM DCE eliminates dead computation subgraphs BEFORE `RegAllocBase`.
 *       * Sorts remaining outputs (`SV_*` first, then `float4 -> float3 -> float2 -> float`)
 *         in `OSG1`, DXIL `METADATA_BLOCK`, and `FUNCTION_BLOCK` `storeVertexOutput` calls.
 *   - Pass B (`trim_level == 1` or `2`, optional fallback ONLY if Pass A still
 *     yields `pso->isNoOp == 1`):
 *       * Also zeroes `storeVertexOutput` values on the `trim_level` highest-index
 *         secondary `TEXCOORD >= 10` elements (falling back to `TEXCOORD >= 5` if none
 *         `>= 10` exist; NEVER touches `SV_*`, `COLOR*`, or `TEXCOORD0..4`), keeping
 *         elements declared for safe Metal linkage while relieving `RegAllocBase`.
 *
 * Properties:
 *   - 100% backward compatible via `dxil_pack_mesh_outputs(...)` (`ps_dxbc = NULL`).
 *   - Pure C11, zero external dependencies, 0 warnings under `-Wall -Wextra -Werror`,
 *     ~0.1-0.2 ms per shader, zero disk writes.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- Little-endian & string helpers ---------- */

static inline uint32_t dmp_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void dmp_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline int dmp_popcnt4(uint8_t m) {
    int c = 0;
    for (int i = 0; i < 4; ++i) c += (m >> i) & 1;
    return c;
}

static inline int dmp_ctz4(uint8_t m) {
    for (int i = 0; i < 4; ++i) {
        if ((m >> i) & 1u) return i;
    }
    return 0;
}

static inline int dmp_highest_bit4(uint8_t m) {
    for (int i = 3; i >= 0; --i) {
        if ((m >> i) & 1u) return i;
    }
    return -1;
}

static inline char dmp_toupper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static inline int dmp_strieq(const char *a, const char *b) {
    while (*a && *b) {
        if (dmp_toupper(*a) != dmp_toupper(*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

/* ---------- Bitstream reader / writer ---------- */

typedef struct {
    const uint8_t *data;
    size_t total_bits;
    size_t bit;
    int err;
} dmp_br_t;

static inline uint64_t dmp_br_read(dmp_br_t *br, int n) {
    if (n <= 0) return 0;
    if (br->bit + (size_t)n > br->total_bits) { br->err = 1; return 0; }
    uint64_t res = 0;
    int shift = 0;
    while (n > 0) {
        size_t bi = br->bit >> 3;
        int b = (int)(br->bit & 7u);
        int take = 8 - b;
        if (take > n) take = n;
        uint64_t mask = (1ULL << take) - 1ULL;
        res |= (((uint64_t)br->data[bi] >> b) & mask) << shift;
        br->bit += (size_t)take;
        shift += take;
        n -= take;
    }
    return res;
}

static inline uint64_t dmp_br_vbr(dmp_br_t *br, int w) {
    uint64_t res = 0;
    int shift = 0;
    uint64_t cont = 1ULL << (w - 1);
    uint64_t low = cont - 1ULL;
    for (int iter = 0; iter < 16; ++iter) {
        uint64_t piece = dmp_br_read(br, w);
        if (br->err) return 0;
        res |= (piece & low) << shift;
        if (!(piece & cont)) return res;
        shift += (w - 1);
    }
    br->err = 1;
    return 0;
}

static inline void dmp_br_align32(dmp_br_t *br) {
    size_t rem = br->bit & 31u;
    if (rem) br->bit += 32u - rem;
}

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t bit;
    int err;
} dmp_bw_t;

static inline int dmp_bw_ensure(dmp_bw_t *bw, size_t need_bytes) {
    if (need_bytes <= bw->cap) return 1;
    size_t ncap = bw->cap ? bw->cap * 2u : 4096u;
    while (ncap < need_bytes) ncap *= 2u;
    uint8_t *nb = (uint8_t *)realloc(bw->buf, ncap);
    if (!nb) { bw->err = 1; return 0; }
    memset(nb + bw->cap, 0, ncap - bw->cap);
    bw->buf = nb;
    bw->cap = ncap;
    return 1;
}

static inline void dmp_bw_write(dmp_bw_t *bw, uint64_t val, int n) {
    if (bw->err || n <= 0) return;
    if (!dmp_bw_ensure(bw, ((bw->bit + (size_t)n + 7u) >> 3) + 4u)) return;
    while (n > 0) {
        size_t bi = bw->bit >> 3;
        int b = (int)(bw->bit & 7u);
        int take = 8 - b;
        if (take > n) take = n;
        uint8_t mask = (uint8_t)((1u << take) - 1u);
        bw->buf[bi] |= (uint8_t)((val & mask) << b);
        val >>= take;
        bw->bit += (size_t)take;
        n -= take;
    }
}

static inline void dmp_bw_vbr(dmp_bw_t *bw, uint64_t val, int w) {
    uint64_t cont = 1ULL << (w - 1);
    uint64_t low = cont - 1ULL;
    for (;;) {
        uint64_t chunk = val & low;
        val >>= (w - 1);
        if (val) dmp_bw_write(bw, chunk | cont, w);
        else { dmp_bw_write(bw, chunk, w); return; }
    }
}

static inline void dmp_bw_align32(dmp_bw_t *bw) {
    size_t rem = bw->bit & 31u;
    if (rem) dmp_bw_write(bw, 0, (int)(32u - rem));
}

static inline void dmp_bw_copy_bits(dmp_bw_t *bw, const uint8_t *src, size_t start_bit, size_t end_bit) {
    if (bw->err || end_bit <= start_bit) return;
    if (((start_bit | end_bit | bw->bit) & 7u) == 0) {
        size_t nbytes = (end_bit - start_bit) >> 3;
        if (!dmp_bw_ensure(bw, (bw->bit >> 3) + nbytes + 4u)) return;
        memcpy(bw->buf + (bw->bit >> 3), src + (start_bit >> 3), nbytes);
        bw->bit += nbytes * 8u;
        return;
    }
    size_t pos = start_bit;
    while (pos < end_bit) {
        size_t rem = end_bit - pos;
        int n = (rem > 32u) ? 32 : (int)rem;
        uint64_t r = 0;
        int sh = 0, left = n;
        size_t p = pos;
        while (left > 0) {
            size_t bi = p >> 3;
            int b = (int)(p & 7u);
            int take = 8 - b;
            if (take > left) take = left;
            r |= (((uint64_t)src[bi] >> b) & ((1ULL << take) - 1ULL)) << sh;
            p += (size_t)take; sh += take; left -= take;
        }
        dmp_bw_write(bw, r, n);
        pos += (size_t)n;
    }
}

/* ---------- LLVM 3.7 Bitcode Abbrev & Record helpers ---------- */

#define DMP_MAX_ABBREVS 64
#define DMP_MAX_ABBREV_OPS 32
#define DMP_MAX_REC_VALS 128

typedef struct {
    uint8_t kind; /* 0=LIT, 1=Fixed, 2=VBR, 3=Array, 4=Char6, 5=Blob */
    uint8_t arg;
} dmp_ab_op_t;

typedef struct {
    int nops;
    dmp_ab_op_t ops[DMP_MAX_ABBREV_OPS];
} dmp_abbrev_t;

typedef struct {
    int count; /* next id = 4 + count */
    dmp_abbrev_t items[DMP_MAX_ABBREVS];
} dmp_ab_table_t;

static inline int dmp_read_abbrev(dmp_br_t *br, dmp_ab_table_t *tbl) {
    uint64_t nops = dmp_br_vbr(br, 5);
    if (br->err || nops > DMP_MAX_ABBREV_OPS || tbl->count >= DMP_MAX_ABBREVS) {
        br->err = 1;
        return 0;
    }
    dmp_abbrev_t *ab = &tbl->items[tbl->count++];
    ab->nops = (int)nops;
    for (int i = 0; i < (int)nops; ++i) {
        uint64_t is_lit = dmp_br_read(br, 1);
        if (is_lit) {
            ab->ops[i].kind = 0;
            ab->ops[i].arg = (uint8_t)dmp_br_vbr(br, 8);
        } else {
            uint64_t enc = dmp_br_read(br, 3);
            ab->ops[i].kind = (uint8_t)enc;
            ab->ops[i].arg = (enc == 1 || enc == 2) ? (uint8_t)dmp_br_vbr(br, 5) : 0;
        }
    }
    return !br->err;
}

typedef struct {
    uint64_t rc;
    int nvals;
    int is_unabbrev;
    int last_is_char6;
    uint64_t vals[DMP_MAX_REC_VALS];
} dmp_rec_t;

static inline int dmp_read_record(dmp_br_t *br, uint64_t code, const dmp_ab_table_t *tbl, dmp_rec_t *rec) {
    rec->nvals = 0;
    rec->last_is_char6 = 0;
    if (code == 3) {
        rec->is_unabbrev = 1;
        rec->rc = dmp_br_vbr(br, 6);
        uint64_t nops = dmp_br_vbr(br, 6);
        for (uint64_t i = 0; i < nops; ++i) {
            uint64_t v = dmp_br_vbr(br, 6);
            if (rec->nvals < DMP_MAX_REC_VALS) rec->vals[rec->nvals++] = v;
        }
        return !br->err;
    }
    rec->is_unabbrev = 0;
    int idx = (int)code - 4;
    if (idx < 0 || idx >= tbl->count) { br->err = 1; return 0; }
    const dmp_abbrev_t *ab = &tbl->items[idx];
    uint64_t raw[DMP_MAX_REC_VALS + 1];
    int nraw = 0;
    for (int i = 0; i < ab->nops; ++i) {
        uint8_t k = ab->ops[i].kind, a = ab->ops[i].arg;
        if (k == 0) {
            if (nraw <= DMP_MAX_REC_VALS) raw[nraw++] = a;
        } else if (k == 1) {
            uint64_t v = dmp_br_read(br, a);
            if (nraw <= DMP_MAX_REC_VALS) raw[nraw++] = v;
        } else if (k == 2) {
            uint64_t v = dmp_br_vbr(br, a);
            if (nraw <= DMP_MAX_REC_VALS) raw[nraw++] = v;
        } else if (k == 3) {
            uint64_t cnt = dmp_br_vbr(br, 6);
            if (i + 1 >= ab->nops) { br->err = 1; return 0; }
            uint8_t ek = ab->ops[i + 1].kind, ea = ab->ops[i + 1].arg;
            if (ek == 4) rec->last_is_char6 = 1;
            for (uint64_t j = 0; j < cnt; ++j) {
                uint64_t v = (ek == 1) ? dmp_br_read(br, ea)
                           : (ek == 2) ? dmp_br_vbr(br, ea)
                           : dmp_br_read(br, 6);
                if (nraw <= DMP_MAX_REC_VALS) raw[nraw++] = v;
            }
            i++;
        } else if (k == 4) {
            uint64_t v = dmp_br_read(br, 6);
            if (nraw <= DMP_MAX_REC_VALS) raw[nraw++] = v;
        } else if (k == 5) {
            uint64_t cnt = dmp_br_vbr(br, 6);
            dmp_br_align32(br);
            br->bit += (size_t)cnt * 8u;
            dmp_br_align32(br);
        }
        if (br->err) return 0;
    }
    if (nraw <= 0) { br->err = 1; return 0; }
    rec->rc = raw[0];
    rec->nvals = nraw - 1;
    for (int i = 0; i < rec->nvals; ++i) rec->vals[i] = raw[i + 1];
    return 1;
}

static inline char dmp_char6(uint64_t c) {
    if (c < 26) return (char)('a' + c);
    if (c < 52) return (char)('A' + (c - 26));
    if (c < 62) return (char)('0' + (c - 52));
    return (c == 62) ? '.' : '_';
}

static inline int64_t dmp_svbr(uint64_t v) {
    return (v & 1ULL) ? -(int64_t)(v >> 1) : (int64_t)(v >> 1);
}

/* ---------- PS ISG1 Signature Parser ---------- */

#define DMP_MAX_OSG 32

typedef struct {
    char name[48];
    uint32_t sidx;
    uint32_t sv;
    uint8_t rel_rw_mask; /* element-relative read mask (bits 0..3) */
} dmp_ps_in_t;

static inline int dmp_parse_ps_isg1(
    const uint8_t *ps_dxbc,
    size_t ps_len,
    dmp_ps_in_t *out_ins,
    int max_ins
) {
    if (!ps_dxbc || ps_len < 32u || memcmp(ps_dxbc, "DXBC", 4) != 0) return -1;
    uint32_t n_chunks = dmp_rd32(ps_dxbc + 28u);
    if (n_chunks == 0 || n_chunks > 32u || 32u + (size_t)n_chunks * 4u > ps_len) return -1;

    const uint8_t *isg = NULL;
    uint32_t isg_sz = 0;
    for (uint32_t i = 0; i < n_chunks; ++i) {
        uint32_t off = dmp_rd32(ps_dxbc + 32u + (size_t)i * 4u);
        if ((size_t)off + 8u > ps_len) return -1;
        uint32_t sz = dmp_rd32(ps_dxbc + off + 4u);
        if ((size_t)off + 8u + (size_t)sz > ps_len) return -1;
        if (memcmp(ps_dxbc + off, "ISG1", 4) == 0) {
            isg = ps_dxbc + off + 8u;
            isg_sz = sz;
            break;
        }
    }
    if (!isg || isg_sz < 8u) return -1;

    uint32_t cnt = dmp_rd32(isg);
    if (8u + (size_t)cnt * 32u > isg_sz) return -1;

    int out_cnt = 0;
    for (uint32_t j = 0; j < cnt && out_cnt < max_ins; ++j) {
        const uint8_t *e = isg + 8u + (size_t)j * 32u;
        uint32_t noff = dmp_rd32(e + 4u);
        uint32_t sidx = dmp_rd32(e + 8u);
        uint32_t sv   = dmp_rd32(e + 12u);
        uint8_t mask  = e[24];
        uint8_t rw    = e[25];
        if (noff >= isg_sz) continue;

        dmp_ps_in_t *dst = &out_ins[out_cnt++];
        size_t k = 0;
        while (noff + k < isg_sz && isg[noff + k] != 0 && k < sizeof(dst->name) - 1u) {
            dst->name[k] = (char)isg[noff + k];
            k++;
        }
        dst->name[k] = '\0';
        dst->sidx = sidx;
        dst->sv = sv;
        int sc = dmp_ctz4(mask);
        dst->rel_rw_mask = (uint8_t)((rw >> sc) & 0xFu);
    }
    return out_cnt;
}

/* ---------- Core Paired Mesh Output Packer ---------- */

typedef struct {
    int orig_idx;
    char name[48];
    uint32_t sidx;
    uint32_t sv;
    uint8_t orig_mask;
    int orig_ncomps;
    int keep;           /* 1 = kept in OSG1/MDNode, 0 = pruned */
    int eff_ncomps;     /* <= orig_ncomps (shrunk if trailing components unread) */
    uint8_t live_mask;  /* element-relative bits (0..eff_ncomps-1) that are live */
    int force_zero;     /* Pass B: zero all storeVertexOutput values while keeping declared */
} dmp_osg_elem_t;

typedef struct {
    int used;
    int nvals;
    uint64_t vals[DMP_MAX_OSG];
} dmp_md_node_t;

static inline int dxil_pack_mesh_outputs_for_ps(
    const void *ms_dxbc_v,
    size_t ms_len,
    const void *ps_dxbc_v,
    size_t ps_len,
    int trim_level,
    uint8_t **out_buf,
    size_t *out_len,
    int *out_calls_patched,
    int *out_dead_zeroed,
    int *out_elems_pruned
) {
    const uint8_t *dxbc_in = (const uint8_t *)ms_dxbc_v;
    const uint8_t *ps_dxbc = (const uint8_t *)ps_dxbc_v;

    if (out_calls_patched) *out_calls_patched = 0;
    if (out_dead_zeroed)   *out_dead_zeroed   = 0;
    if (out_elems_pruned)  *out_elems_pruned  = 0;
    if (!dxbc_in || ms_len < 32u || !out_buf || !out_len) return 0;
    *out_buf = NULL;
    *out_len = 0;
    if (trim_level < 0) trim_level = 0;

    if (memcmp(dxbc_in, "DXBC", 4) != 0) return 0;
    uint32_t n_chunks = dmp_rd32(dxbc_in + 28u);
    if (n_chunks == 0 || n_chunks > 32u || 32u + (size_t)n_chunks * 4u > ms_len) return 0;

    int idx_osg = -1, idx_dxil = -1, idx_psv = -1;
    uint32_t coffs[32], csizes[32];
    for (uint32_t i = 0; i < n_chunks; ++i) {
        uint32_t off = dmp_rd32(dxbc_in + 32u + (size_t)i * 4u);
        if ((size_t)off + 8u > ms_len) return 0;
        uint32_t sz = dmp_rd32(dxbc_in + off + 4u);
        if ((size_t)off + 8u + (size_t)sz > ms_len) return 0;
        coffs[i] = off;
        csizes[i] = sz;
        if (memcmp(dxbc_in + off, "OSG1", 4) == 0) idx_osg = (int)i;
        else if (memcmp(dxbc_in + off, "DXIL", 4) == 0) idx_dxil = (int)i;
        else if (memcmp(dxbc_in + off, "PSV0", 4) == 0) idx_psv = (int)i;
    }
    if (idx_osg < 0 || idx_dxil < 0 || idx_psv < 0) return 0;

    /* Verify Mesh Shader (PSVShaderKind::Mesh == 13) */
    const uint8_t *psv = dxbc_in + coffs[idx_psv] + 8u;
    if (csizes[idx_psv] <= 28u || psv[28] != 13u) return 0;

    /* Parse MS OSG1 */
    const uint8_t *osg = dxbc_in + coffs[idx_osg] + 8u;
    uint32_t osg_sz = csizes[idx_osg];
    if (osg_sz < 8u) return 0;
    uint32_t cnt = dmp_rd32(osg);
    if (cnt < 1u || cnt > DMP_MAX_OSG || 8u + (size_t)cnt * 32u > osg_sz) return 0;

    /* Parse paired PS ISG1 (if provided) */
    dmp_ps_in_t ps_ins[DMP_MAX_OSG];
    int ps_in_cnt = (ps_dxbc && ps_len >= 32u)
                  ? dmp_parse_ps_isg1(ps_dxbc, ps_len, ps_ins, DMP_MAX_OSG)
                  : -1;
    int has_ps = (ps_in_cnt >= 0);

    dmp_osg_elem_t elems[DMP_MAX_OSG];
    int elems_pruned = 0;
    int want_any_zero = 0;

    for (uint32_t j = 0; j < cnt; ++j) {
        const uint8_t *e = osg + 8u + (size_t)j * 32u;
        uint32_t noff = dmp_rd32(e + 4u);
        uint32_t sidx = dmp_rd32(e + 8u);
        uint32_t sv   = dmp_rd32(e + 12u);
        uint8_t mask  = e[24];
        int nc = dmp_popcnt4(mask);
        if (nc < 1) nc = 1;

        dmp_osg_elem_t *el = &elems[j];
        memset(el, 0, sizeof(*el));
        el->orig_idx = (int)j;
        el->sidx = sidx;
        el->sv = sv;
        el->orig_mask = mask;
        el->orig_ncomps = nc;
        el->keep = 1;
        el->eff_ncomps = nc;
        el->live_mask = (uint8_t)((1u << nc) - 1u);

        if (noff < osg_sz) {
            size_t k = 0;
            while (noff + k < osg_sz && osg[noff + k] != 0 && k < sizeof(el->name) - 1u) {
                el->name[k] = (char)osg[noff + k];
                k++;
            }
            el->name[k] = '\0';
        }

        if (sv == 0 && has_ps) {
            uint8_t rel_rw = 0;
            for (int p = 0; p < ps_in_cnt; ++p) {
                if (ps_ins[p].sv == 0 && ps_ins[p].sidx == sidx &&
                    dmp_strieq(ps_ins[p].name, el->name)) {
                    rel_rw |= ps_ins[p].rel_rw_mask;
                }
            }
            rel_rw &= (uint8_t)((1u << nc) - 1u);
            if (rel_rw == 0) {
                el->keep = 0;
                el->eff_ncomps = 0;
                el->live_mask = 0;
                elems_pruned++;
            } else {
                el->live_mask = rel_rw;
                int hi = dmp_highest_bit4(rel_rw);
                if (hi >= 0 && hi + 1 < nc) {
                    el->eff_ncomps = hi + 1; /* tent. shrink; confirmed once cols_md[] parsed */
                }
                if (rel_rw != (uint8_t)((1u << nc) - 1u)) {
                    want_any_zero = 1;
                }
            }
        }
    }

    /* Pass B (optional retry): zero highest-index secondary TEXCOORD >= 10 (fallback >= 5) */
    if (trim_level > 0) {
        int left = trim_level;
        for (int min_idx = 10; min_idx >= 5 && left > 0; min_idx -= 5) {
            while (left > 0) {
                int best_j = -1;
                uint32_t best_sidx = 0;
                for (uint32_t j = 0; j < cnt; ++j) {
                    if (!elems[j].keep || elems[j].sv != 0 || elems[j].force_zero) continue;
                    if (!dmp_strieq(elems[j].name, "TEXCOORD")) continue;
                    if (elems[j].sidx < (uint32_t)min_idx) continue;
                    if (best_j < 0 || elems[j].sidx > best_sidx) {
                        best_j = (int)j;
                        best_sidx = elems[j].sidx;
                    }
                }
                if (best_j < 0) break;
                elems[best_j].force_zero = 1;
                elems[best_j].live_mask = 0;
                want_any_zero = 1;
                left--;
            }
        }
    }

    /* Extract DXIL LLVM 3.7 bitcode */
    const uint8_t *dxil = dxbc_in + coffs[idx_dxil] + 8u;
    uint32_t dxil_sz = csizes[idx_dxil];
    if (dxil_sz < 28u) return 0;
    uint32_t bc_sz = dmp_rd32(dxil + 20u);
    if (24u + (size_t)bc_sz > dxil_sz || bc_sz < 16u) return 0;
    const uint8_t *bc = dxil + 24u;
    if (bc[0] != 'B' || bc[1] != 'C' || bc[2] != 0xC0 || bc[3] != 0xDE) return 0;

    /* Dynamic tracking tables */
    int type_cap = 256, type_cnt = 0;
    uint8_t *type_rc = (uint8_t *)malloc((size_t)type_cap);
    int *type_arg0 = (int *)malloc((size_t)type_cap * sizeof(int));
    int *type_arg1 = (int *)malloc((size_t)type_cap * sizeof(int));
    int *type_arg2 = (int *)malloc((size_t)type_cap * sizeof(int));

    int gv_cap = 1024, gv_cnt = 0;
    uint8_t *func_is_void = (uint8_t *)calloc((size_t)gv_cap, 1);
    uint8_t *func_store_kind = (uint8_t *)calloc((size_t)gv_cap, 1); /* 1=f32, 2=i32, 3=other */

    int md_cap = 2048;
    dmp_md_node_t *md_nodes = (dmp_md_node_t *)calloc((size_t)md_cap, sizeof(dmp_md_node_t));

    int i32_const_vid[DMP_MAX_OSG];
    int i8_const_vid[4];
    for (int j = 0; j < DMP_MAX_OSG; ++j) i32_const_vid[j] = -1;
    for (int j = 0; j < 4; ++j) i8_const_vid[j] = -1;
    int f32_zero_vid = -1, i32_zero_vid = -1;

    dmp_bw_t mw = {0}, fw = {0}, out_bc = {0};
    int ret = 0;

    if (!type_rc || !type_arg0 || !type_arg1 || !type_arg2 ||
        !func_is_void || !func_store_kind || !md_nodes) goto cleanup;

    {
        dmp_br_t br = { bc, (size_t)bc_sz * 8u, 32u, 0 };
        if (dmp_br_read(&br, 2) != 1 || dmp_br_vbr(&br, 8) != 8) goto cleanup;
        int mod_aw = (int)dmp_br_vbr(&br, 4);
        dmp_br_align32(&br);
        size_t mod_len_pos = br.bit;
        uint32_t mod_blen = (uint32_t)dmp_br_read(&br, 32);
        size_t mod_body_start = br.bit;
        size_t mod_end = mod_body_start + (size_t)mod_blen * 32u;
        if (br.err || mod_end > br.total_bits) goto cleanup;

        int void_ty = -1, f32_ty = -1, i32_ty = -1, i8_ty = -1;
        int md_found = 0, md_aw = 0;
        size_t md_len_pos = 0, md_start = 0, md_end = 0;
        int fblk_found = 0, faw = 0;
        size_t flen_pos = 0, fstart = 0, fend = 0;

        dmp_ab_table_t mod_ab;
        mod_ab.count = 0;
        dmp_rec_t rec;

        while (br.bit < mod_end && !br.err) {
            uint64_t code = dmp_br_read(&br, mod_aw);
            if (code == 0) { dmp_br_align32(&br); break; }
            else if (code == 1) {
                uint64_t sbid = dmp_br_vbr(&br, 8);
                int saw = (int)dmp_br_vbr(&br, 4);
                dmp_br_align32(&br);
                size_t slen_pos = br.bit;
                uint32_t sblen = (uint32_t)dmp_br_read(&br, 32);
                size_t sstart = br.bit;
                size_t send = sstart + (size_t)sblen * 32u;
                if (br.err || send > mod_end) goto cleanup;

                if (sbid == 17) { /* TYPE_BLOCK */
                    dmp_ab_table_t sab; sab.count = 0;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc != 1 && rec.rc != 19) {
                                if (type_cnt >= type_cap) {
                                    type_cap *= 2;
                                    type_rc   = (uint8_t *)realloc(type_rc, (size_t)type_cap);
                                    type_arg0 = (int *)realloc(type_arg0, (size_t)type_cap * sizeof(int));
                                    type_arg1 = (int *)realloc(type_arg1, (size_t)type_cap * sizeof(int));
                                    type_arg2 = (int *)realloc(type_arg2, (size_t)type_cap * sizeof(int));
                                    if (!type_rc || !type_arg0 || !type_arg1 || !type_arg2) goto cleanup;
                                }
                                if (rec.rc == 2 && void_ty < 0) void_ty = type_cnt;
                                else if (rec.rc == 3 && f32_ty < 0) f32_ty = type_cnt;
                                else if (rec.rc == 7 && rec.nvals >= 1) {
                                    if (rec.vals[0] == 32 && i32_ty < 0) i32_ty = type_cnt;
                                    else if (rec.vals[0] == 8 && i8_ty < 0) i8_ty = type_cnt;
                                }
                                type_rc[type_cnt]   = (uint8_t)rec.rc;
                                type_arg0[type_cnt] = (rec.nvals > 0) ? (int)rec.vals[0] : 0;
                                type_arg1[type_cnt] = (rec.nvals > 1) ? (int)rec.vals[1] : 0;
                                type_arg2[type_cnt] = (rec.nvals > 2) ? (int)rec.vals[2] : 0;
                                type_cnt++;
                            }
                        }
                    }
                } else if (sbid == 11) { /* CONSTANTS_BLOCK */
                    dmp_ab_table_t sab; sab.count = 0;
                    int cur_ty = -1;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc == 1 && rec.nvals >= 1) {
                                cur_ty = (int)rec.vals[0];
                            } else {
                                if (gv_cnt >= gv_cap) {
                                    int ncap = gv_cap * 2;
                                    uint8_t *fv = (uint8_t *)realloc(func_is_void, (size_t)ncap);
                                    uint8_t *fs = (uint8_t *)realloc(func_store_kind, (size_t)ncap);
                                    if (!fv || !fs) goto cleanup;
                                    memset(fv + gv_cap, 0, (size_t)(ncap - gv_cap));
                                    memset(fs + gv_cap, 0, (size_t)(ncap - gv_cap));
                                    func_is_void = fv; func_store_kind = fs; gv_cap = ncap;
                                }
                                if (cur_ty == i32_ty) {
                                    if (rec.rc == 4 && rec.nvals >= 1) {
                                        int64_t iv = dmp_svbr(rec.vals[0]);
                                        if (iv >= 0 && iv < (int64_t)cnt) i32_const_vid[iv] = gv_cnt;
                                        if (iv == 0 && i32_zero_vid < 0) i32_zero_vid = gv_cnt;
                                    } else if (rec.rc == 2) {
                                        i32_const_vid[0] = gv_cnt;
                                        if (i32_zero_vid < 0) i32_zero_vid = gv_cnt;
                                    }
                                } else if (cur_ty == i8_ty) {
                                    if (rec.rc == 4 && rec.nvals >= 1) {
                                        int64_t iv = dmp_svbr(rec.vals[0]);
                                        if (iv >= 0 && iv < 4) i8_const_vid[iv] = gv_cnt;
                                    } else if (rec.rc == 2) {
                                        i8_const_vid[0] = gv_cnt;
                                    }
                                } else if (cur_ty == f32_ty && f32_zero_vid < 0) {
                                    if (rec.rc == 2 || (rec.rc == 6 && rec.nvals >= 1 && rec.vals[0] == 0)) {
                                        f32_zero_vid = gv_cnt;
                                    }
                                }
                                gv_cnt++;
                            }
                        }
                    }
                } else if (sbid == 14) { /* VALUE_SYMTAB_BLOCK */
                    dmp_ab_table_t sab; sab.count = 0;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc == 1 && rec.nvals >= 2) {
                                int vid = (int)rec.vals[0];
                                char nm[128];
                                int nlen = rec.nvals - 1;
                                if (nlen > 127) nlen = 127;
                                for (int k = 0; k < nlen; ++k) {
                                    nm[k] = (!rec.is_unabbrev && rec.last_is_char6)
                                          ? dmp_char6(rec.vals[k + 1])
                                          : (char)rec.vals[k + 1];
                                }
                                nm[nlen] = '\0';
                                if (vid >= 0 && vid < gv_cnt &&
                                    (strstr(nm, "storeVertexOutput") != NULL || strstr(nm, "storeOutput") != NULL)) {
                                    if (strstr(nm, ".f32") != NULL) func_store_kind[vid] = 1;
                                    else if (strstr(nm, ".i32") != NULL) func_store_kind[vid] = 2;
                                    else func_store_kind[vid] = 3;
                                }
                            }
                        }
                    }
                } else if (sbid == 15 && !md_found) { /* first METADATA_BLOCK */
                    md_found = 1;
                    md_aw = saw; md_len_pos = slen_pos; md_start = sstart; md_end = send;
                    dmp_ab_table_t sab; sab.count = 0;
                    int md_idx = 0;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc == 3) {
                                if (md_idx >= md_cap) {
                                    int ncap = md_cap * 2;
                                    while (ncap <= md_idx) ncap *= 2;
                                    dmp_md_node_t *nn = (dmp_md_node_t *)realloc(md_nodes, (size_t)ncap * sizeof(dmp_md_node_t));
                                    if (!nn) goto cleanup;
                                    memset(nn + md_cap, 0, (size_t)(ncap - md_cap) * sizeof(dmp_md_node_t));
                                    md_nodes = nn; md_cap = ncap;
                                }
                                if (rec.nvals <= DMP_MAX_OSG) {
                                    md_nodes[md_idx].used = 1;
                                    md_nodes[md_idx].nvals = rec.nvals;
                                    for (int k = 0; k < rec.nvals; ++k) md_nodes[md_idx].vals[k] = rec.vals[k];
                                }
                            }
                            if (rec.rc != 7 && rec.rc != 10) md_idx++;
                        }
                    }
                } else if (sbid == 12 && !fblk_found) { /* FUNCTION_BLOCK */
                    fblk_found = 1;
                    faw = saw; flen_pos = slen_pos; fstart = sstart; fend = send;
                }
                br.bit = send;
            } else if (code == 2) {
                dmp_read_abbrev(&br, &mod_ab);
            } else if (dmp_read_record(&br, code, &mod_ab, &rec)) {
                if (rec.rc == 7 || rec.rc == 8 || rec.rc == 9) {
                    if (gv_cnt >= gv_cap) {
                        int ncap = gv_cap * 2;
                        uint8_t *fv = (uint8_t *)realloc(func_is_void, (size_t)ncap);
                        uint8_t *fs = (uint8_t *)realloc(func_store_kind, (size_t)ncap);
                        if (!fv || !fs) goto cleanup;
                        memset(fv + gv_cap, 0, (size_t)(ncap - gv_cap));
                        memset(fs + gv_cap, 0, (size_t)(ncap - gv_cap));
                        func_is_void = fv; func_store_kind = fs; gv_cap = ncap;
                    }
                    if (rec.rc == 8 && rec.nvals >= 1) {
                        int tid = (int)rec.vals[0];
                        if (tid >= 0 && tid < type_cnt) {
                            int ftid = (type_rc[tid] == 10) ? type_arg0[tid] : tid;
                            if (ftid >= 0 && ftid < type_cnt) {
                                int ret_ty = (type_rc[ftid] == 21) ? type_arg1[ftid] : type_arg2[ftid];
                                if (ret_ty == void_ty) func_is_void[gv_cnt] = 1;
                            }
                        }
                    }
                    gv_cnt++;
                }
            }
        }
        if (br.err || !md_found || !fblk_found || md_end > flen_pos) goto cleanup;

        /* Find output-signature MDNode (cnt children, each an 11-element MDNode) */
        int target_md = -1;
        for (int idx = 0; idx < md_cap; ++idx) {
            if (!md_nodes[idx].used || md_nodes[idx].nvals != (int)cnt) continue;
            int all11 = 1;
            for (uint32_t k = 0; k < cnt; ++k) {
                uint64_t cv = md_nodes[idx].vals[k];
                if (cv == 0 || (int)(cv - 1) >= md_cap ||
                    !md_nodes[cv - 1].used || md_nodes[cv - 1].nvals != 11) {
                    all11 = 0; break;
                }
            }
            if (all11) { target_md = idx; break; }
        }
        if (target_md < 0) goto cleanup;

        const dmp_md_node_t *sig = &md_nodes[target_md];
        uint64_t orig_f0[DMP_MAX_OSG];
        uint64_t cols_md[5] = {0, 0, 0, 0, 0};
        for (uint32_t j = 0; j < cnt; ++j) {
            const dmp_md_node_t *em = &md_nodes[sig->vals[j] - 1];
            orig_f0[j] = em->vals[0];
            int nc = elems[j].orig_ncomps;
            if (nc >= 1 && nc <= 4 && cols_md[nc] == 0) {
                cols_md[nc] = em->vals[7];
            }
        }

        /* Confirm element shrinking only when a valid cols_md[eff_ncomps] exists in module */
        int any_shrunk = 0;
        for (uint32_t j = 0; j < cnt; ++j) {
            if (!elems[j].keep) continue;
            if (elems[j].eff_ncomps < elems[j].orig_ncomps) {
                if (elems[j].eff_ncomps >= 1 && elems[j].eff_ncomps <= 4 &&
                    cols_md[elems[j].eff_ncomps] != 0) {
                    any_shrunk = 1;
                } else {
                    elems[j].eff_ncomps = elems[j].orig_ncomps;
                }
            }
        }

        /* Build sorted list of kept elements (SV first, then descending eff_ncomps 4->3->2->1) */
        int new_to_old[DMP_MAX_OSG], old_to_new[DMP_MAX_OSG];
        int keep_cnt = 0;
        for (uint32_t j = 0; j < cnt; ++j) {
            old_to_new[j] = -1;
            if (elems[j].keep) new_to_old[keep_cnt++] = (int)j;
        }
        if (keep_cnt == 0) goto cleanup;

        for (int i = 1; i < keep_cnt; ++i) {
            int cur = new_to_old[i];
            int cur_sv_rank = (elems[cur].sv != 0) ? 0 : 1;
            int cur_nc = elems[cur].eff_ncomps;
            int k = i - 1;
            while (k >= 0) {
                int prev = new_to_old[k];
                int prev_sv_rank = (elems[prev].sv != 0) ? 0 : 1;
                int prev_nc = elems[prev].eff_ncomps;
                int prev_after = (prev_sv_rank > cur_sv_rank) ||
                                 (prev_sv_rank == cur_sv_rank && prev_nc < cur_nc);
                if (!prev_after) break;
                new_to_old[k + 1] = prev;
                k--;
            }
            new_to_old[k + 1] = cur;
        }

        int order_changed = (keep_cnt != (int)cnt);
        for (int ni = 0; ni < keep_cnt; ++ni) {
            old_to_new[new_to_old[ni]] = ni;
            if (new_to_old[ni] != ni) order_changed = 1;
        }

        if (!order_changed && !any_shrunk && !elems_pruned && !want_any_zero) {
            goto cleanup; /* nothing to optimize */
        }

        /* Verify needed i32 constants exist for every kept new elemID */
        for (int ni = 0; ni < keep_cnt; ++ni) {
            if (i32_const_vid[ni] < 0) goto cleanup;
        }

        /* Rewrite METADATA_BLOCK (sig MDNode list + each kept elem's f0 & optional shrunk f7) */
        int need_md_rewrite = (order_changed || any_shrunk || elems_pruned > 0);
        if (need_md_rewrite) {
            dmp_br_t mbr = { bc, (size_t)bc_sz * 8u, md_start, 0 };
            dmp_ab_table_t mab; mab.count = 0;
            int mi = 0;
            while (mbr.bit < md_end && !mbr.err && !mw.err) {
                size_t rstart = mbr.bit;
                uint64_t sc = dmp_br_read(&mbr, md_aw);
                if (sc == 0) {
                    dmp_bw_write(&mw, 0, md_aw);
                    dmp_bw_align32(&mw);
                    dmp_br_align32(&mbr);
                    break;
                } else if (sc == 2) {
                    if (!dmp_read_abbrev(&mbr, &mab)) goto cleanup;
                    dmp_bw_copy_bits(&mw, bc, rstart, mbr.bit);
                } else {
                    if (!dmp_read_record(&mbr, sc, &mab, &rec)) goto cleanup;
                    size_t rend = mbr.bit;
                    int handled = 0;
                    if (rec.rc == 3 && mi == target_md) {
                        dmp_bw_write(&mw, 3, md_aw);
                        dmp_bw_vbr(&mw, 3, 6);
                        dmp_bw_vbr(&mw, (uint64_t)keep_cnt, 6);
                        for (int ni = 0; ni < keep_cnt; ++ni) {
                            dmp_bw_vbr(&mw, sig->vals[new_to_old[ni]], 6);
                        }
                        handled = 1;
                    } else if (rec.rc == 3 && rec.nvals == 11) {
                        /* Check if this MDNode is one of the MS output signature elements */
                        int oi = -1;
                        for (uint32_t j = 0; j < cnt; ++j) {
                            if ((int)(sig->vals[j] - 1) == mi) { oi = (int)j; break; }
                        }
                        if (oi >= 0 && old_to_new[oi] >= 0) {
                            int ni = old_to_new[oi];
                            rec.vals[0] = orig_f0[ni];
                            if (elems[oi].eff_ncomps < elems[oi].orig_ncomps) {
                                rec.vals[7] = cols_md[elems[oi].eff_ncomps];
                            }
                            dmp_bw_write(&mw, 3, md_aw);
                            dmp_bw_vbr(&mw, 3, 6);
                            dmp_bw_vbr(&mw, 11, 6);
                            for (int k = 0; k < 11; ++k) dmp_bw_vbr(&mw, rec.vals[k], 6);
                            handled = 1;
                        }
                    }
                    if (!handled) dmp_bw_copy_bits(&mw, bc, rstart, rend);
                    if (rec.rc != 7 && rec.rc != 10) mi++;
                }
            }
            if (mbr.err || mw.err) goto cleanup;
        }

        /* Rewrite FUNCTION_BLOCK: drop pruned/out-of-range stores, zero dead channels, remap elemID */
        dmp_br_t fbr = { bc, (size_t)bc_sz * 8u, fstart, 0 };
        dmp_ab_table_t fab; fab.count = 0;
        int cur_vid = gv_cnt;
        int calls_patched = 0, dead_zeroed = 0;

        while (fbr.bit < fend && !fbr.err && !fw.err) {
            size_t rstart = fbr.bit;
            uint64_t sc = dmp_br_read(&fbr, faw);
            if (sc == 0) {
                dmp_bw_write(&fw, 0, faw);
                dmp_bw_align32(&fw);
                dmp_br_align32(&fbr);
                break;
            } else if (sc == 1) {
                uint64_t sbid = dmp_br_vbr(&fbr, 8);
                int saw = (int)dmp_br_vbr(&fbr, 4);
                dmp_br_align32(&fbr);
                uint32_t sblen = (uint32_t)dmp_br_read(&fbr, 32);
                size_t send = fbr.bit + (size_t)sblen * 32u;
                dmp_bw_write(&fw, 1, faw);
                dmp_bw_vbr(&fw, sbid, 8);
                dmp_bw_vbr(&fw, (uint64_t)saw, 4);
                dmp_bw_align32(&fw);
                dmp_bw_write(&fw, sblen, 32);
                dmp_bw_copy_bits(&fw, bc, fbr.bit, send);
                fbr.bit = send;
            } else if (sc == 2) {
                if (!dmp_read_abbrev(&fbr, &fab)) goto cleanup;
                dmp_bw_copy_bits(&fw, bc, rstart, fbr.bit);
            } else {
                if (!dmp_read_record(&fbr, sc, &fab, &rec)) goto cleanup;
                size_t rend = fbr.bit;
                int handled = 0;
                int callee_vid = -1;
                if (rec.rc == 34 && rec.nvals >= 4) {
                    int callee_i = ((rec.vals[1] >> 15) & 1ULL) ? 3 : 2;
                    if (callee_i + 5 < rec.nvals) {
                        callee_vid = cur_vid - (int)rec.vals[callee_i];
                        if (callee_vid >= 0 && callee_vid < gv_cnt && func_store_kind[callee_vid]) {
                            int skind = func_store_kind[callee_vid];
                            int elem_vid = cur_vid - (int)rec.vals[callee_i + 2];
                            int old_id = -1;
                            for (uint32_t k = 0; k < cnt; ++k) {
                                if (i32_const_vid[k] == elem_vid) { old_id = (int)k; break; }
                            }
                            if (old_id >= 0) {
                                int col_vid = cur_vid - (int)rec.vals[callee_i + 4];
                                int col_idx = -1;
                                for (int c = 0; c < 4; ++c) {
                                    if (i8_const_vid[c] == col_vid) { col_idx = c; break; }
                                }
                                if (!elems[old_id].keep) {
                                    /* Pruned element -> drop void store call completely */
                                    handled = 1;
                                    calls_patched++;
                                    dead_zeroed++;
                                } else if (col_idx >= elems[old_id].eff_ncomps) {
                                    /* Shrunk trailing component -> drop void store call */
                                    handled = 1;
                                    calls_patched++;
                                    dead_zeroed++;
                                } else {
                                    int new_id = old_to_new[old_id];
                                    int do_zero = 0;
                                    if (elems[old_id].force_zero) {
                                        do_zero = 1;
                                    } else if (col_idx >= 0 && ((elems[old_id].live_mask >> col_idx) & 1u) == 0) {
                                        do_zero = 1;
                                    }
                                    int zero_vid = (skind == 1) ? f32_zero_vid
                                                 : (skind == 2) ? i32_zero_vid : -1;
                                    int mod_this = (new_id != old_id) || (do_zero && zero_vid >= 0);
                                    if (mod_this) {
                                        if (new_id != old_id) {
                                            rec.vals[callee_i + 2] = (uint64_t)(cur_vid - i32_const_vid[new_id]);
                                        }
                                        if (do_zero && zero_vid >= 0) {
                                            rec.vals[callee_i + 5] = (uint64_t)(cur_vid - zero_vid);
                                            dead_zeroed++;
                                        }
                                        dmp_bw_write(&fw, 3, faw);
                                        dmp_bw_vbr(&fw, rec.rc, 6);
                                        dmp_bw_vbr(&fw, (uint64_t)rec.nvals, 6);
                                        for (int k = 0; k < rec.nvals; ++k) dmp_bw_vbr(&fw, rec.vals[k], 6);
                                        calls_patched++;
                                        handled = 1;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!handled) dmp_bw_copy_bits(&fw, bc, rstart, rend);

                if (rec.rc == 34) {
                    if (callee_vid < 0 && rec.nvals >= 3) {
                        int callee_i = ((rec.vals[1] >> 15) & 1ULL) ? 3 : 2;
                        if (callee_i < rec.nvals) callee_vid = cur_vid - (int)rec.vals[callee_i];
                    }
                    if (!(callee_vid >= 0 && callee_vid < gv_cnt && func_is_void[callee_vid])) {
                        cur_vid++;
                    }
                } else if (rec.rc != 1 && rec.rc != 10 && rec.rc != 11 && rec.rc != 12 &&
                           rec.rc != 14 && rec.rc != 24 && rec.rc != 35 && rec.rc != 36 &&
                           rec.rc != 37 && rec.rc != 41 && rec.rc != 44 && rec.rc != 46) {
                    cur_vid++;
                }
            }
        }
        if (fbr.err || fw.err || calls_patched == 0) goto cleanup;

        /* Reassemble LLVM bitcode */
        size_t fw_bytes = (fw.bit + 7u) >> 3;
        if ((fw_bytes & 3u) != 0) goto cleanup;

        if (need_md_rewrite) {
            size_t mw_bytes = (mw.bit + 7u) >> 3;
            if ((mw_bytes & 3u) != 0) goto cleanup;
            dmp_bw_copy_bits(&out_bc, bc, 0, md_len_pos);
            dmp_bw_write(&out_bc, (uint64_t)(mw_bytes / 4u), 32);
            dmp_bw_copy_bits(&out_bc, mw.buf, 0, mw_bytes * 8u);
            dmp_bw_copy_bits(&out_bc, bc, md_end, flen_pos);
        } else {
            dmp_bw_copy_bits(&out_bc, bc, 0, flen_pos);
        }
        dmp_bw_write(&out_bc, (uint64_t)(fw_bytes / 4u), 32);
        dmp_bw_copy_bits(&out_bc, fw.buf, 0, fw_bytes * 8u);
        dmp_bw_copy_bits(&out_bc, bc, fend, (size_t)bc_sz * 8u);
        dmp_bw_align32(&out_bc);
        if (out_bc.err) goto cleanup;

        size_t new_bc_sz = out_bc.bit >> 3;
        dmp_wr32(out_bc.buf + (mod_len_pos >> 3), (uint32_t)((out_bc.bit - mod_body_start) / 32u));

        /* Rebuild DXIL chunk + OSG1 chunk + DXBC container */
        size_t new_dxil_sz = (24u + new_bc_sz + 3u) & ~(size_t)3u;
        size_t hdr_sz = 32u + (size_t)n_chunks * 4u;
        size_t total_sz = hdr_sz;
        for (uint32_t i = 0; i < n_chunks; ++i) {
            total_sz += 8u + ((int)i == idx_dxil ? new_dxil_sz : (size_t)csizes[i]);
        }

        uint8_t *out = (uint8_t *)calloc(1, total_sz);
        if (!out) goto cleanup;
        memcpy(out, "DXBC", 4);
        dmp_wr32(out + 20u, 1u);
        dmp_wr32(out + 24u, (uint32_t)total_sz);
        dmp_wr32(out + 28u, n_chunks);

        size_t wpos = hdr_sz;
        for (uint32_t i = 0; i < n_chunks; ++i) {
            dmp_wr32(out + 32u + (size_t)i * 4u, (uint32_t)wpos);
            memcpy(out + wpos, dxbc_in + coffs[i], 4u);
            if ((int)i == idx_dxil) {
                dmp_wr32(out + wpos + 4u, (uint32_t)new_dxil_sz);
                memcpy(out + wpos + 8u, dxil, 24u);
                dmp_wr32(out + wpos + 8u + 4u, (uint32_t)(new_dxil_sz / 4u));
                dmp_wr32(out + wpos + 8u + 20u, (uint32_t)new_bc_sz);
                memcpy(out + wpos + 8u + 24u, out_bc.buf, new_bc_sz);
                wpos += 8u + new_dxil_sz;
            } else if ((int)i == idx_osg) {
                dmp_wr32(out + wpos + 4u, csizes[i]);
                memcpy(out + wpos + 8u, osg, csizes[i]);
                dmp_wr32(out + wpos + 8u, (uint32_t)keep_cnt);
                for (int ni = 0; ni < keep_cnt; ++ni) {
                    int oi = new_to_old[ni];
                    uint8_t *dst_e = out + wpos + 8u + 8u + (size_t)ni * 32u;
                    memcpy(dst_e, osg + 8u + (size_t)oi * 32u, 32u);
                    if (elems[oi].eff_ncomps < elems[oi].orig_ncomps) {
                        int sc = dmp_ctz4(elems[oi].orig_mask);
                        uint8_t nm = (uint8_t)(((1u << elems[oi].eff_ncomps) - 1u) << sc);
                        dst_e[24] = nm;
                        dst_e[25] = (uint8_t)((~nm) & 0xFu);
                    }
                }
                wpos += 8u + (size_t)csizes[i];
            } else {
                dmp_wr32(out + wpos + 4u, csizes[i]);
                memcpy(out + wpos + 8u, dxbc_in + coffs[i] + 8u, csizes[i]);
                wpos += 8u + (size_t)csizes[i];
            }
        }

        *out_buf = out;
        *out_len = total_sz;
        if (out_calls_patched) *out_calls_patched = calls_patched;
        if (out_dead_zeroed)   *out_dead_zeroed   = dead_zeroed;
        if (out_elems_pruned)  *out_elems_pruned  = elems_pruned;
        ret = 1;
    }

cleanup:
    free(type_rc); free(type_arg0); free(type_arg1); free(type_arg2);
    free(func_is_void); free(func_store_kind);
    free(md_nodes); free(mw.buf); free(fw.buf); free(out_bc.buf);
    return ret;
}

/* Backward-compatible wrapper (MS-only alignment sorting, ps_dxbc = NULL, trim_level = 0) */
static inline int dxil_pack_mesh_outputs(
    const uint8_t *dxbc_in,
    size_t in_len,
    uint8_t **out_buf,
    size_t *out_len,
    int *out_calls_patched
) {
    return dxil_pack_mesh_outputs_for_ps(
        dxbc_in, in_len, NULL, 0, 0,
        out_buf, out_len, out_calls_patched, NULL, NULL
    );
}

#ifdef __cplusplus
}
#endif

#endif /* DXIL_MESH_PACK_H */
