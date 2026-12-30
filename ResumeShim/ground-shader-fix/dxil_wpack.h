#ifndef DXIL_WPACK_H
#define DXIL_WPACK_H

/*
 * dxil_wpack.h — Thread-safe, 100% lossless linked MS+PS spare-lane packer
 * for >32,768 B Apple Silicon Metal mesh pipelines.
 *
 * Problem solved:
 *   Metal's `sizeof(float3) == 16` (`alignof == 16`) wastes 4 B/vertex on
 *   every `float3` output, and `libmetalirconverter.dylib` allocates
 *   `SV_ClipDistance0` twice (`air.clip_distance[4]` + `user(sv_clipdistance0)`
 *   = 32 B total) even when clip planes 1..3 are literal 0.0f and unread in PS.
 *   As a result, 21-output terrain/surface MS+PS pipelines still sit at
 *   33,792-34,304 B even after Pass A sorting + dead-element pruning.
 *
 * Lossless solution (`dxil_wpack_ms_ps`):
 *   1. Inspects MS `FUNCTION_BLOCK` + `METADATA_BLOCK` to determine each
 *      output's single writing basic block (`elem_bb`), DXIL `interpMode`, and
 *      whether `SV_ClipDistance` planes 1..3 strictly store literal `0.0f`.
 *   2. Within each basic block (strictly same-BB donor -> host, required by
 *      `libmetalirconverter.dylib` LazyLinker), packs compatible non-SV `float`
 *      donors (`float1`, `float3`, `float2`) with identical `interpMode` into:
 *        (a) spare `.w` (`col=3`) lanes of same-BB `float3` (`mask=0x7`) hosts,
 *        (b) PS-unread scalar lanes on same-BB `float4` (`mask=0xF`) hosts.
 *   3. Losslessly shrinks `SV_ClipDistance` `4 -> 1` ONLY when PS `rw == 0`
 *      AND every MS `col >= 1` store is verified to be literal constant `0.0f`,
 *      tail-sorting the resulting 1-comp `SV_ClipDistance` next to `float2`
 *      so alignment padding drops to 0 B.
 *   4. Rewrites BOTH MS (`OSG1` + DXIL MD + `storeVertexOutput`) and PS
 *      (`ISG1` + DXIL MD + `loadInput`), then runs `dxil_sink_mesh_stores()`
 *      on the rewritten MS so all stores are BB-sunk and `col=0..3` sorted.
 *
 * Properties:
 *   - 100% thread-safe / reentrant: zero mutable static/global state; all
 *     buffers are stack- or heap-allocated per call. Caller frees `*ms_out`
 *     and `*ps_out`.
 *   - Pure C11, zero external dependencies, 0 warnings under
 *     `x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -Werror` and clang.
 */

#include "dxil_mesh_pack.h"
#include "dxil_store_sink.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char     name[48];
    uint32_t sem_idx;
    uint32_t sv;
    uint32_t ct;
    uint32_t reg;
    uint8_t  mask;
    uint8_t  rw;
    int      ncomps;
    int      start_col;
} dwp_sig_elem_t;

typedef struct {
    int host_ms_idx;
    int host_col;    /* 0..3 (3 for float3 .w, or PS-unread col on float4) */
    int is_expand4;  /* 1 if host is float3 expanding 3->4, 0 if reusing dead lane on float4 */
    int bb;
    int interp;
    int used;
} dwp_slot_t;

typedef struct {
    int drop;
    int expand_to4;
    int shrink_to1;
    int dead_slot_mask; /* bitmask of cols on this host overwritten by a donor */
    int map_elem[4];    /* per orig col 0..3 -> new elemID */
    int map_col[4];     /* per orig col 0..3 -> new col 0..3 */
} dwp_shader_map_t;

static inline int dwp_parse_sig_chunk(
    const uint8_t *dxbc,
    size_t len,
    const char *tag4,
    dwp_sig_elem_t *out,
    int max_out
) {
    if (!dxbc || len < 36 || memcmp(dxbc, "DXBC", 4) != 0) return -1;
    uint32_t nc = dmp_rd32(dxbc + 28);
    if (nc == 0 || nc > 32 || 32u + (size_t)nc * 4u > len) return -1;
    for (uint32_t i = 0; i < nc; ++i) {
        uint32_t off = dmp_rd32(dxbc + 32u + (size_t)i * 4u);
        if ((size_t)off + 8u > len) return -1;
        uint32_t csz = dmp_rd32(dxbc + off + 4u);
        if ((size_t)off + 8u + (size_t)csz > len) return -1;
        if (memcmp(dxbc + off, tag4, 4) == 0) {
            const uint8_t *sig = dxbc + off + 8u;
            if (csz < 8u) return -1;
            uint32_t cnt = dmp_rd32(sig);
            if (cnt == 0 || (int)cnt > max_out || 8u + (size_t)cnt * 32u > csz) return -1;
            for (uint32_t j = 0; j < cnt; ++j) {
                const uint8_t *e = sig + 8u + (size_t)j * 32u;
                uint32_t noff = dmp_rd32(e + 4u);
                if (noff >= csz) return -1;
                size_t k = 0;
                while (noff + k < csz && sig[noff + k] != 0 && k < 47) {
                    out[j].name[k] = (char)sig[noff + k];
                    k++;
                }
                out[j].name[k] = 0;
                out[j].sem_idx   = dmp_rd32(e + 8u);
                out[j].sv        = dmp_rd32(e + 12u);
                out[j].ct        = dmp_rd32(e + 16u);
                out[j].reg       = dmp_rd32(e + 20u);
                out[j].mask      = e[24];
                out[j].rw        = e[25];
                out[j].ncomps    = dmp_popcnt4(e[24]);
                out[j].start_col = dmp_ctz4(e[24]);
            }
            return (int)cnt;
        }
    }
    return -1;
}

/*
 * Inspect MS DXIL module:
 *  - elem_bb[i]: single BB writing OSG1 elem i, or -1 if never/multi-BB.
 *  - elem_interp[i]: decoded DXIL interpMode (i8 value from MDNode f5), or -1.
 *  - elem_clip_tail_zero[i]: 1 iff EVERY storeVertexOutput with col >= 1 for
 *    elem i writes literal constant 0.0f (proves SV_ClipDistance 4->1 lossless).
 */
static inline int dwp_analyze_ms(
    const uint8_t *dxbc,
    size_t len,
    int ms_cnt,
    int *elem_bb,
    int *elem_interp,
    int *elem_clip_tail_zero
) {
    for (int i = 0; i < ms_cnt; ++i) {
        elem_bb[i] = -2;
        elem_interp[i] = -1;
        elem_clip_tail_zero[i] = 1;
    }
    if (!dxbc || len < 36 || memcmp(dxbc, "DXBC", 4) != 0) return 0;
    uint32_t nc = dmp_rd32(dxbc + 28);
    if (nc == 0 || nc > 32 || 32u + (size_t)nc * 4u > len) return 0;

    const uint8_t *dxil = NULL;
    uint32_t dxil_sz = 0;
    for (uint32_t i = 0; i < nc; ++i) {
        uint32_t off = dmp_rd32(dxbc + 32u + (size_t)i * 4u);
        if ((size_t)off + 8u > len) return 0;
        uint32_t csz = dmp_rd32(dxbc + off + 4u);
        if ((size_t)off + 8u + (size_t)csz > len) return 0;
        if (memcmp(dxbc + off, "DXIL", 4) == 0) { dxil = dxbc + off + 8u; dxil_sz = csz; break; }
    }
    if (!dxil || dxil_sz < 28u) return 0;
    uint32_t bc_sz = dmp_rd32(dxil + 20u);
    if (24u + (size_t)bc_sz > dxil_sz || bc_sz < 8u) return 0;
    const uint8_t *bc = dxil + 24u;
    if (bc[0] != 'B' || bc[1] != 'C' || bc[2] != 0xC0 || bc[3] != 0xDE) return 0;

    int tc = 0, tcap = 256, gv = 0, gcap = 1024, md_cap = 1024;
    uint8_t *trc = (uint8_t *)malloc((size_t)tcap);
    int *t0 = (int *)malloc((size_t)tcap * sizeof(int));
    int *t1 = (int *)malloc((size_t)tcap * sizeof(int));
    int *t2 = (int *)malloc((size_t)tcap * sizeof(int));
    uint8_t *fv = (uint8_t *)calloc((size_t)gcap, 1);
    uint8_t *ft = (uint8_t *)calloc((size_t)gcap, 1);
    uint8_t *is_f32_zero = (uint8_t *)calloc((size_t)gcap, 1);
    int *gv_int = (int *)malloc((size_t)gcap * sizeof(int));
    dmp_md_node_t *md_nodes = (dmp_md_node_t *)calloc((size_t)md_cap, sizeof(dmp_md_node_t));
    int *md_val = (int *)malloc((size_t)md_cap * sizeof(int));
    int ok = 0;

    if (!trc || !t0 || !t1 || !t2 || !fv || !ft || !is_f32_zero || !gv_int || !md_nodes || !md_val)
        goto done;
    for (int i = 0; i < gcap; ++i) gv_int[i] = -1;
    for (int i = 0; i < md_cap; ++i) md_val[i] = -1;

    {
        int i32c[DMP_MAX_OSG]; for (int i = 0; i < DMP_MAX_OSG; ++i) i32c[i] = -1;
        int i8c[4] = {-1, -1, -1, -1};
        int void_ty = -1, f32_ty = -1, i32_ty = -1, i8_ty = -1;
        int faw = 0; size_t fs = 0, fe = 0;

        dmp_br_t br = { bc, (size_t)bc_sz * 8u, 32u, 0 };
        if (dmp_br_read(&br, 2) != 1 || dmp_br_vbr(&br, 8) != 8) goto done;
        int maw = (int)dmp_br_vbr(&br, 4); dmp_br_align32(&br);
        uint32_t mblen = (uint32_t)dmp_br_read(&br, 32);
        size_t mend = br.bit + (size_t)mblen * 32u;
        if (br.err || mend > br.total_bits) goto done;

        dmp_ab_table_t mab; mab.count = 0; dmp_rec_t rec;
        int md_found = 0;

        while (br.bit < mend && !br.err) {
            uint64_t code = dmp_br_read(&br, maw);
            if (code == 0) { dmp_br_align32(&br); break; }
            if (code == 1) {
                uint64_t sb = dmp_br_vbr(&br, 8); int sw = (int)dmp_br_vbr(&br, 4); dmp_br_align32(&br);
                uint32_t bl = (uint32_t)dmp_br_read(&br, 32);
                size_t ss = br.bit, se = ss + (size_t)bl * 32u;
                if (br.err || se > mend) goto done;
                if (sb == 17) {
                    dmp_ab_table_t sab; sab.count = 0;
                    while (br.bit < se && !br.err) {
                        uint64_t sc = dmp_br_read(&br, sw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec) && rec.rc != 1 && rec.rc != 19) {
                            if (tc >= tcap) {
                                int n = tcap * 2;
                                uint8_t *ntr = (uint8_t *)realloc(trc, (size_t)n);
                                int *n0 = (int *)realloc(t0, (size_t)n * sizeof(int));
                                int *n1 = (int *)realloc(t1, (size_t)n * sizeof(int));
                                int *n2 = (int *)realloc(t2, (size_t)n * sizeof(int));
                                if (!ntr || !n0 || !n1 || !n2) {
                                    if (ntr) trc = ntr;
                                    if (n0) t0 = n0;
                                    if (n1) t1 = n1;
                                    if (n2) t2 = n2;
                                    goto done;
                                }
                                trc = ntr; t0 = n0; t1 = n1; t2 = n2; tcap = n;
                            }
                            if (rec.rc == 2 && void_ty < 0) void_ty = tc;
                            else if (rec.rc == 3 && f32_ty < 0) f32_ty = tc;
                            else if (rec.rc == 7 && rec.nvals >= 1) {
                                if (rec.vals[0] == 32 && i32_ty < 0) i32_ty = tc;
                                else if (rec.vals[0] == 8 && i8_ty < 0) i8_ty = tc;
                            }
                            trc[tc] = (uint8_t)rec.rc;
                            t0[tc] = rec.nvals > 0 ? (int)rec.vals[0] : 0;
                            t1[tc] = rec.nvals > 1 ? (int)rec.vals[1] : 0;
                            t2[tc] = rec.nvals > 2 ? (int)rec.vals[2] : 0;
                            tc++;
                        }
                    }
                } else if (sb == 11) {
                    dmp_ab_table_t sab; sab.count = 0; int cty = -1;
                    while (br.bit < se && !br.err) {
                        uint64_t sc = dmp_br_read(&br, sw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc == 1 && rec.nvals >= 1) cty = (int)rec.vals[0];
                            else {
                                if (gv >= gcap) {
                                    int n = gcap * 2;
                                    uint8_t *nfv = (uint8_t *)realloc(fv, (size_t)n);
                                    uint8_t *nft = (uint8_t *)realloc(ft, (size_t)n);
                                    uint8_t *nfz = (uint8_t *)realloc(is_f32_zero, (size_t)n);
                                    int *ngi = (int *)realloc(gv_int, (size_t)n * sizeof(int));
                                    if (!nfv || !nft || !nfz || !ngi) {
                                        if (nfv) fv = nfv;
                                        if (nft) ft = nft;
                                        if (nfz) is_f32_zero = nfz;
                                        if (ngi) gv_int = ngi;
                                        goto done;
                                    }
                                    memset(nfv + gcap, 0, (size_t)(n - gcap));
                                    memset(nft + gcap, 0, (size_t)(n - gcap));
                                    memset(nfz + gcap, 0, (size_t)(n - gcap));
                                    for (int k = gcap; k < n; ++k) ngi[k] = -1;
                                    fv = nfv; ft = nft; is_f32_zero = nfz; gv_int = ngi; gcap = n;
                                }
                                if (cty == i32_ty) {
                                    int v = -1;
                                    if (rec.rc == 4 && rec.nvals >= 1) v = (int)dmp_svbr(rec.vals[0]);
                                    else if (rec.rc == 2) v = 0;
                                    gv_int[gv] = v;
                                    if (v >= 0 && v < DMP_MAX_OSG) i32c[v] = gv;
                                } else if (cty == i8_ty) {
                                    int v = -1;
                                    if (rec.rc == 4 && rec.nvals >= 1) v = (int)dmp_svbr(rec.vals[0]);
                                    else if (rec.rc == 2) v = 0;
                                    gv_int[gv] = v;
                                    if (v >= 0 && v < 4) i8c[v] = gv;
                                } else if (cty == f32_ty) {
                                    if (rec.rc == 2 || (rec.rc == 6 && rec.nvals >= 1 && (rec.vals[0] == 0ULL || rec.vals[0] == 0x80000000ULL))) {
                                        is_f32_zero[gv] = 1;
                                    }
                                }
                                gv++;
                            }
                        }
                    }
                } else if (sb == 14) {
                    dmp_ab_table_t sab; sab.count = 0;
                    while (br.bit < se && !br.err) {
                        uint64_t sc = dmp_br_read(&br, sw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec) && rec.rc == 1 && rec.nvals >= 2) {
                            int vid = (int)rec.vals[0]; char nm[128]; int nl = rec.nvals - 1; if (nl > 127) nl = 127;
                            for (int k = 0; k < nl; ++k) nm[k] = (!rec.is_unabbrev && rec.last_is_char6) ? dmp_char6(rec.vals[k+1]) : (char)rec.vals[k+1];
                            nm[nl] = 0;
                            if (vid >= 0 && vid < gv && strstr(nm, "storeVertexOutput")) ft[vid] = 1;
                        }
                    }
                } else if (sb == 15 && !md_found) {
                    md_found = 1;
                    dmp_ab_table_t sab; sab.count = 0; int mi = 0;
                    while (br.bit < se && !br.err) {
                        uint64_t sc = dmp_br_read(&br, sw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (mi >= md_cap) {
                                int n = md_cap * 2; while (n <= mi) n *= 2;
                                dmp_md_node_t *nm = (dmp_md_node_t *)realloc(md_nodes, (size_t)n * sizeof(dmp_md_node_t));
                                int *nv = (int *)realloc(md_val, (size_t)n * sizeof(int));
                                if (!nm || !nv) {
                                    if (nm) md_nodes = nm;
                                    if (nv) md_val = nv;
                                    goto done;
                                }
                                memset(nm + md_cap, 0, (size_t)(n - md_cap) * sizeof(dmp_md_node_t));
                                for (int k = md_cap; k < n; ++k) nv[k] = -1;
                                md_nodes = nm; md_val = nv; md_cap = n;
                            }
                            if (rec.rc == 2 && rec.nvals >= 2 && (int)rec.vals[1] < gv) {
                                md_val[mi] = gv_int[rec.vals[1]];
                            } else if (rec.rc == 3 && rec.nvals <= DMP_MAX_OSG) {
                                md_nodes[mi].used = 1; md_nodes[mi].nvals = rec.nvals;
                                for (int k = 0; k < rec.nvals; ++k) md_nodes[mi].vals[k] = rec.vals[k];
                            }
                            if (rec.rc != 7 && rec.rc != 10) mi++;
                        }
                    }
                } else if (sb == 12 && !fs) { faw = sw; fs = ss; fe = se; }
                br.bit = se;
            } else if (code == 2) dmp_read_abbrev(&br, &mab);
            else if (dmp_read_record(&br, code, &mab, &rec) && (rec.rc == 7 || rec.rc == 8 || rec.rc == 9)) {
                if (gv >= gcap) {
                    int n = gcap * 2;
                    uint8_t *nfv = (uint8_t *)realloc(fv, (size_t)n);
                    uint8_t *nft = (uint8_t *)realloc(ft, (size_t)n);
                    uint8_t *nfz = (uint8_t *)realloc(is_f32_zero, (size_t)n);
                    int *ngi = (int *)realloc(gv_int, (size_t)n * sizeof(int));
                    if (!nfv || !nft || !nfz || !ngi) {
                        if (nfv) fv = nfv;
                        if (nft) ft = nft;
                        if (nfz) is_f32_zero = nfz;
                        if (ngi) gv_int = ngi;
                        goto done;
                    }
                    memset(nfv + gcap, 0, (size_t)(n - gcap));
                    memset(nft + gcap, 0, (size_t)(n - gcap));
                    memset(nfz + gcap, 0, (size_t)(n - gcap));
                    for (int k = gcap; k < n; ++k) ngi[k] = -1;
                    fv = nfv; ft = nft; is_f32_zero = nfz; gv_int = ngi; gcap = n;
                }
                if (rec.rc == 8 && rec.nvals >= 1) {
                    int tid = (int)rec.vals[0];
                    if (tid >= 0 && tid < tc) {
                        int ftid = (trc[tid] == 10) ? t0[tid] : tid;
                        if (ftid >= 0 && ftid < tc) {
                            int rty = (trc[ftid] == 21) ? t1[ftid] : t2[ftid];
                            if (rty == void_ty) fv[gv] = 1;
                        }
                    }
                }
                gv++;
            }
        }
        if (br.err || !fs) goto done;

        /* Decode interpMode (f5) for each MS signature element */
        for (int idx = 0; idx < md_cap; ++idx) {
            if (!md_nodes[idx].used || md_nodes[idx].nvals != ms_cnt) continue;
            int all11 = 1;
            for (int k = 0; k < ms_cnt; ++k) {
                uint64_t cv = md_nodes[idx].vals[k];
                if (cv == 0 || (int)(cv - 1) >= md_cap || !md_nodes[cv - 1].used || md_nodes[cv - 1].nvals != 11) {
                    all11 = 0; break;
                }
            }
            if (all11) {
                for (int k = 0; k < ms_cnt; ++k) {
                    uint64_t f5 = md_nodes[md_nodes[idx].vals[k] - 1].vals[5];
                    if (f5 > 0 && (int)(f5 - 1) < md_cap) elem_interp[k] = md_val[f5 - 1];
                }
                break;
            }
        }

        /* Scan FUNCTION_BLOCK for per-element BB and literal-0.0f tail check */
        dmp_br_t fbr = { bc, (size_t)bc_sz * 8u, fs, 0 }; dmp_ab_table_t fab; fab.count = 0;
        int cv = gv, bb = 0;
        while (fbr.bit < fe && !fbr.err) {
            uint64_t sc = dmp_br_read(&fbr, faw);
            if (sc == 0) { dmp_br_align32(&fbr); break; }
            if (sc == 1) {
                uint64_t sb = dmp_br_vbr(&fbr, 8); int sw = (int)dmp_br_vbr(&fbr, 4); dmp_br_align32(&fbr);
                uint32_t bl = (uint32_t)dmp_br_read(&fbr, 32);
                size_t ss = fbr.bit, se = ss + (size_t)bl * 32u;
                if (fbr.err || se > fe) goto done;
                if (sb == 11) {
                    dmp_br_t cbr = { bc, (size_t)bc_sz * 8u, ss, 0 }; dmp_ab_table_t cab; cab.count = 0; dmp_rec_t cr;
                    while (cbr.bit < se && !cbr.err) {
                        uint64_t cc = dmp_br_read(&cbr, sw);
                        if (cc == 0) { dmp_br_align32(&cbr); break; }
                        else if (cc == 2) dmp_read_abbrev(&cbr, &cab);
                        else if (dmp_read_record(&cbr, cc, &cab, &cr) && cr.rc != 1) cv++;
                    }
                }
                fbr.bit = se;
            } else if (sc == 2) dmp_read_abbrev(&fbr, &fab);
            else if (dmp_read_record(&fbr, sc, &fab, &rec)) {
                int cl = -1;
                if (rec.rc == 34 && rec.nvals >= 4) {
                    int ci = ((rec.vals[1] >> 15) & 1ULL) ? 3 : 2;
                    if (ci < rec.nvals) cl = cv - (int)rec.vals[ci];
                    if (cl >= 0 && cl < gv && ft[cl] && ci + 5 < rec.nvals) {
                        int ev   = cv - (int)rec.vals[ci + 2];
                        int colv = cv - (int)rec.vals[ci + 4];
                        int valv = cv - (int)rec.vals[ci + 5];
                        for (int k = 0; k < ms_cnt; ++k) {
                            if (i32c[k] == ev) {
                                if (elem_bb[k] == -2) elem_bb[k] = bb;
                                else if (elem_bb[k] != bb) elem_bb[k] = -1;
                                if (colv != i8c[0]) {
                                    if (!(valv >= 0 && valv < gv && is_f32_zero[valv])) {
                                        elem_clip_tail_zero[k] = 0;
                                    }
                                }
                                break;
                            }
                        }
                    }
                    if (!(cl >= 0 && cl < gv && fv[cl])) cv++;
                } else {
                    if (rec.rc == 10 || rec.rc == 11 || rec.rc == 12 || rec.rc == 14 ||
                        rec.rc == 37 || rec.rc == 41 || rec.rc == 46) bb++;
                    if (rec.rc != 1 && rec.rc != 10 && rec.rc != 11 && rec.rc != 12 &&
                        rec.rc != 14 && rec.rc != 24 && rec.rc != 35 && rec.rc != 36 &&
                        rec.rc != 37 && rec.rc != 41 && rec.rc != 44 && rec.rc != 46) cv++;
                }
            }
        }
        if (!fbr.err) ok = 1;
    }

done:
    free(trc); free(t0); free(t1); free(t2);
    free(fv); free(ft); free(is_f32_zero); free(gv_int);
    free(md_nodes); free(md_val);
    for (int i = 0; i < ms_cnt; ++i) if (elem_bb[i] == -2) elem_bb[i] = -1;
    return ok;
}

static inline int dwp_rewrite_shader(
    const uint8_t *dxbc_in,
    size_t in_len,
    int is_ps,
    int orig_cnt,
    const dwp_shader_map_t *smap,
    const int *new_to_old,
    int keep_cnt,
    uint8_t **out_buf,
    size_t *out_len
) {
    *out_buf = NULL; *out_len = 0;
    if (!dxbc_in || in_len < 36 || memcmp(dxbc_in, "DXBC", 4) != 0) return -1;
    uint32_t n_chunks = dmp_rd32(dxbc_in + 28);
    if (n_chunks == 0 || n_chunks > 32 || 32u + (size_t)n_chunks * 4u > in_len) return -1;

    uint32_t coffs[32], csizes[32];
    int idx_dxil = -1, idx_sig = -1;
    const char *sig_tag = is_ps ? "ISG1" : "OSG1";
    for (uint32_t i = 0; i < n_chunks; ++i) {
        uint32_t off = dmp_rd32(dxbc_in + 32u + (size_t)i * 4u);
        if ((size_t)off + 8u > in_len) return -1;
        uint32_t csz = dmp_rd32(dxbc_in + off + 4u);
        if ((size_t)off + 8u + (size_t)csz > in_len) return -1;
        coffs[i] = off; csizes[i] = csz;
        if (memcmp(dxbc_in + off, "DXIL", 4) == 0) idx_dxil = (int)i;
        else if (memcmp(dxbc_in + off, sig_tag, 4) == 0) idx_sig = (int)i;
    }
    if (idx_dxil < 0 || idx_sig < 0 || csizes[idx_dxil] < 28u) return -1;

    const uint8_t *sig_chunk = dxbc_in + coffs[idx_sig] + 8u;
    const uint8_t *dxil = dxbc_in + coffs[idx_dxil] + 8u;
    uint32_t bc_sz = dmp_rd32(dxil + 20u);
    if (24u + (size_t)bc_sz > csizes[idx_dxil] || bc_sz < 8u) return -1;
    const uint8_t *bc = dxil + 24u;

    int type_cap = 256, type_cnt = 0;
    uint8_t *type_rc = (uint8_t *)malloc((size_t)type_cap);
    int *type_arg0 = (int *)malloc((size_t)type_cap * sizeof(int));
    int *type_arg1 = (int *)malloc((size_t)type_cap * sizeof(int));
    int *type_arg2 = (int *)malloc((size_t)type_cap * sizeof(int));
    int gv_cap = 1024, gv_cnt = 0;
    uint8_t *func_is_void = (uint8_t *)calloc((size_t)gv_cap, 1);
    uint8_t *func_target  = (uint8_t *)calloc((size_t)gv_cap, 1);
    int has_unsupported_eval = 0;
    int i32_const_vid[DMP_MAX_OSG]; for (int i = 0; i < DMP_MAX_OSG; ++i) i32_const_vid[i] = -1;
    int i8_const_vid[4] = {-1, -1, -1, -1};
    int md_cap = 1024;
    dmp_md_node_t *md_nodes = (dmp_md_node_t *)calloc((size_t)md_cap, sizeof(dmp_md_node_t));
    dmp_bw_t mw = {0}, fw = {0}, out_bc = {0};
    int ret = -1;

    if (!type_rc || !type_arg0 || !type_arg1 || !type_arg2 ||
        !func_is_void || !func_target || !md_nodes) goto cleanup;

    {
        dmp_br_t br = { bc, (size_t)bc_sz * 8u, 32u, 0 };
        if (dmp_br_read(&br, 2) != 1 || dmp_br_vbr(&br, 8) != 8) goto cleanup;
        int mod_aw = (int)dmp_br_vbr(&br, 4); dmp_br_align32(&br);
        size_t mod_len_pos = br.bit;
        uint32_t mod_blen = (uint32_t)dmp_br_read(&br, 32);
        size_t mod_body_start = br.bit, mod_end = mod_body_start + (size_t)mod_blen * 32u;
        if (br.err || mod_end > br.total_bits) goto cleanup;

        int void_ty = -1, i32_ty = -1, i8_ty = -1;
        int md_found = 0, md_aw = 0; size_t md_len_pos = 0, md_start = 0, md_end = 0;
        int fblk_found = 0, faw = 0; size_t flen_pos = 0, fstart = 0, fend = 0;
        dmp_ab_table_t mod_ab; mod_ab.count = 0; dmp_rec_t rec;

        while (br.bit < mod_end && !br.err) {
            uint64_t code = dmp_br_read(&br, mod_aw);
            if (code == 0) { dmp_br_align32(&br); break; }
            else if (code == 1) {
                uint64_t sbid = dmp_br_vbr(&br, 8); int saw = (int)dmp_br_vbr(&br, 4); dmp_br_align32(&br);
                size_t slen_pos = br.bit; uint32_t sblen = (uint32_t)dmp_br_read(&br, 32);
                size_t sstart = br.bit, send = sstart + (size_t)sblen * 32u;
                if (br.err || send > mod_end) goto cleanup;
                if (sbid == 17) {
                    dmp_ab_table_t sab; sab.count = 0;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec) && rec.rc != 1 && rec.rc != 19) {
                            if (type_cnt >= type_cap) {
                                int n = type_cap * 2;
                                uint8_t *tr = (uint8_t *)realloc(type_rc, (size_t)n);
                                int *a0 = (int *)realloc(type_arg0, (size_t)n * sizeof(int));
                                int *a1 = (int *)realloc(type_arg1, (size_t)n * sizeof(int));
                                int *a2 = (int *)realloc(type_arg2, (size_t)n * sizeof(int));
                                if (!tr || !a0 || !a1 || !a2) {
                                    if (tr) type_rc = tr;
                                    if (a0) type_arg0 = a0;
                                    if (a1) type_arg1 = a1;
                                    if (a2) type_arg2 = a2;
                                    goto cleanup;
                                }
                                type_rc = tr; type_arg0 = a0; type_arg1 = a1; type_arg2 = a2; type_cap = n;
                            }
                            if (rec.rc == 2 && void_ty < 0) void_ty = type_cnt;
                            else if (rec.rc == 7 && rec.nvals >= 1) {
                                if (rec.vals[0] == 32 && i32_ty < 0) i32_ty = type_cnt;
                                else if (rec.vals[0] == 8 && i8_ty < 0) i8_ty = type_cnt;
                            }
                            type_rc[type_cnt] = (uint8_t)rec.rc;
                            type_arg0[type_cnt] = rec.nvals > 0 ? (int)rec.vals[0] : 0;
                            type_arg1[type_cnt] = rec.nvals > 1 ? (int)rec.vals[1] : 0;
                            type_arg2[type_cnt] = rec.nvals > 2 ? (int)rec.vals[2] : 0;
                            type_cnt++;
                        }
                    }
                } else if (sbid == 11) {
                    dmp_ab_table_t sab; sab.count = 0; int cur_ty = -1;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc == 1 && rec.nvals >= 1) cur_ty = (int)rec.vals[0];
                            else {
                                if (gv_cnt >= gv_cap) {
                                    int n = gv_cap * 2;
                                    uint8_t *fv = (uint8_t *)realloc(func_is_void, (size_t)n);
                                    uint8_t *ft = (uint8_t *)realloc(func_target, (size_t)n);
                                    if (!fv || !ft) {
                                        if (fv) func_is_void = fv;
                                        if (ft) func_target = ft;
                                        goto cleanup;
                                    }
                                    memset(fv + gv_cap, 0, (size_t)(n - gv_cap));
                                    memset(ft + gv_cap, 0, (size_t)(n - gv_cap));
                                    func_is_void = fv; func_target = ft; gv_cap = n;
                                }
                                if (cur_ty == i32_ty) {
                                    if (rec.rc == 4 && rec.nvals >= 1) { int64_t iv = dmp_svbr(rec.vals[0]); if (iv >= 0 && iv < DMP_MAX_OSG) i32_const_vid[iv] = gv_cnt; }
                                    else if (rec.rc == 2) i32_const_vid[0] = gv_cnt;
                                } else if (cur_ty == i8_ty) {
                                    if (rec.rc == 4 && rec.nvals >= 1) { int64_t iv = dmp_svbr(rec.vals[0]); if (iv >= 0 && iv < 4) i8_const_vid[iv] = gv_cnt; }
                                    else if (rec.rc == 2) i8_const_vid[0] = gv_cnt;
                                }
                                gv_cnt++;
                            }
                        }
                    }
                } else if (sbid == 14) {
                    dmp_ab_table_t sab; sab.count = 0;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec) && rec.rc == 1 && rec.nvals >= 2) {
                            int vid = (int)rec.vals[0]; char nm[128]; int nl = rec.nvals - 1; if (nl > 127) nl = 127;
                            for (int k = 0; k < nl; ++k) nm[k] = (!rec.is_unabbrev && rec.last_is_char6) ? dmp_char6(rec.vals[k+1]) : (char)rec.vals[k+1];
                            nm[nl] = 0;
                            if (vid >= 0 && vid < gv_cnt) {
                                if (!is_ps && strstr(nm, "storeVertexOutput")) func_target[vid] = 1;
                                if (is_ps && strstr(nm, "loadInput")) func_target[vid] = 1;
                                if (is_ps && (strstr(nm, "evalSampleIndex") || strstr(nm, "evalSnapped") || strstr(nm, "evalCentroid")))
                                    has_unsupported_eval = 1;
                            }
                        }
                    }
                } else if (sbid == 15 && !md_found) {
                    md_found = 1; md_aw = saw; md_len_pos = slen_pos; md_start = sstart; md_end = send;
                    dmp_ab_table_t sab; sab.count = 0; int mi = 0;
                    while (br.bit < send && !br.err) {
                        uint64_t sc = dmp_br_read(&br, saw);
                        if (sc == 0) { dmp_br_align32(&br); break; }
                        else if (sc == 2) dmp_read_abbrev(&br, &sab);
                        else if (dmp_read_record(&br, sc, &sab, &rec)) {
                            if (rec.rc == 3) {
                                if (mi >= md_cap) {
                                    int n = md_cap * 2; while (n <= mi) n *= 2;
                                    dmp_md_node_t *nm = (dmp_md_node_t *)realloc(md_nodes, (size_t)n * sizeof(dmp_md_node_t));
                                    if (!nm) goto cleanup;
                                    memset(nm + md_cap, 0, (size_t)(n - md_cap) * sizeof(dmp_md_node_t));
                                    md_nodes = nm; md_cap = n;
                                }
                                if (rec.nvals <= DMP_MAX_OSG) {
                                    md_nodes[mi].used = 1; md_nodes[mi].nvals = rec.nvals;
                                    for (int k = 0; k < rec.nvals; ++k) md_nodes[mi].vals[k] = rec.vals[k];
                                }
                            }
                            if (rec.rc != 7 && rec.rc != 10) mi++;
                        }
                    }
                } else if (sbid == 12 && !fblk_found) {
                    fblk_found = 1; faw = saw; flen_pos = slen_pos; fstart = sstart; fend = send;
                }
                br.bit = send;
            } else if (code == 2) dmp_read_abbrev(&br, &mod_ab);
            else if (dmp_read_record(&br, code, &mod_ab, &rec) && (rec.rc == 7 || rec.rc == 8 || rec.rc == 9)) {
                if (gv_cnt >= gv_cap) {
                    int n = gv_cap * 2;
                    uint8_t *fv = (uint8_t *)realloc(func_is_void, (size_t)n);
                    uint8_t *ft = (uint8_t *)realloc(func_target, (size_t)n);
                    if (!fv || !ft) {
                        if (fv) func_is_void = fv;
                        if (ft) func_target = ft;
                        goto cleanup;
                    }
                    memset(fv + gv_cap, 0, (size_t)(n - gv_cap));
                    memset(ft + gv_cap, 0, (size_t)(n - gv_cap));
                    func_is_void = fv; func_target = ft; gv_cap = n;
                }
                if (rec.rc == 8 && rec.nvals >= 1) {
                    int tid = (int)rec.vals[0];
                    if (tid >= 0 && tid < type_cnt) {
                        int ftid = (type_rc[tid] == 10) ? type_arg0[tid] : tid;
                        if (ftid >= 0 && ftid < type_cnt) {
                            int rty = (type_rc[ftid] == 21) ? type_arg1[ftid] : type_arg2[ftid];
                            if (rty == void_ty) func_is_void[gv_cnt] = 1;
                        }
                    }
                }
                gv_cnt++;
            }
        }
        if (br.err || !md_found || !fblk_found || md_end > flen_pos || has_unsupported_eval || i8_const_vid[3] < 0) goto cleanup;

        int target_md = -1;
        for (int idx = 0; idx < md_cap; ++idx) {
            if (!md_nodes[idx].used || md_nodes[idx].nvals != orig_cnt) continue;
            int all11 = 1;
            for (int k = 0; k < orig_cnt; ++k) {
                uint64_t cv = md_nodes[idx].vals[k];
                if (cv == 0 || (int)(cv - 1) >= md_cap || !md_nodes[cv - 1].used || md_nodes[cv - 1].nvals != 11) {
                    all11 = 0; break;
                }
            }
            if (all11) { target_md = idx; break; }
        }
        if (target_md < 0) goto cleanup;

        const dmp_md_node_t *sig = &md_nodes[target_md];
        uint64_t orig_f0[DMP_MAX_OSG], cols4_md = 0, cols1_md = 0;
        for (int j = 0; j < orig_cnt; ++j) {
            const dmp_md_node_t *em = &md_nodes[sig->vals[j] - 1];
            orig_f0[j] = em->vals[0];
            int ncc = dmp_popcnt4(sig_chunk[8u + (size_t)j * 32u + 24u]);
            if (ncc == 4 && cols4_md == 0) cols4_md = em->vals[7];
            if (ncc == 1 && cols1_md == 0) cols1_md = em->vals[7];
        }
        if (cols4_md == 0) goto cleanup;
        for (int ni = 0; ni < keep_cnt; ++ni) if (i32_const_vid[ni] < 0) goto cleanup;

        /* Rewrite METADATA_BLOCK */
        {
            dmp_br_t mbr = { bc, (size_t)bc_sz * 8u, md_start, 0 }; dmp_ab_table_t mab; mab.count = 0; int mi = 0;
            while (mbr.bit < md_end && !mbr.err && !mw.err) {
                size_t rstart = mbr.bit; uint64_t sc = dmp_br_read(&mbr, md_aw);
                if (sc == 0) { dmp_bw_write(&mw, 0, md_aw); dmp_bw_align32(&mw); dmp_br_align32(&mbr); break; }
                else if (sc == 2) { if (!dmp_read_abbrev(&mbr, &mab)) goto cleanup; dmp_bw_copy_bits(&mw, bc, rstart, mbr.bit); }
                else {
                    if (!dmp_read_record(&mbr, sc, &mab, &rec)) goto cleanup;
                    size_t rend = mbr.bit; int handled = 0;
                    if (rec.rc == 3 && mi == target_md) {
                        dmp_bw_write(&mw, 3, md_aw); dmp_bw_vbr(&mw, 3, 6); dmp_bw_vbr(&mw, (uint64_t)keep_cnt, 6);
                        for (int ni = 0; ni < keep_cnt; ++ni) dmp_bw_vbr(&mw, sig->vals[new_to_old[ni]], 6);
                        handled = 1;
                    } else if (rec.rc == 3 && rec.nvals == 11) {
                        int oi = -1;
                        for (int j = 0; j < orig_cnt; ++j) if ((int)(sig->vals[j] - 1) == mi) { oi = j; break; }
                        if (oi >= 0 && !smap[oi].drop) {
                            rec.vals[0] = orig_f0[smap[oi].map_elem[0]];
                            if (smap[oi].expand_to4) rec.vals[7] = cols4_md;
                            else if (smap[oi].shrink_to1 && cols1_md != 0) rec.vals[7] = cols1_md;
                            dmp_bw_write(&mw, 3, md_aw); dmp_bw_vbr(&mw, 3, 6); dmp_bw_vbr(&mw, 11, 6);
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

        /* Rewrite FUNCTION_BLOCK */
        {
            dmp_br_t fbr = { bc, (size_t)bc_sz * 8u, fstart, 0 }; dmp_ab_table_t fab; fab.count = 0;
            int cur_vid = gv_cnt;
            while (fbr.bit < fend && !fbr.err && !fw.err) {
                size_t rstart = fbr.bit; uint64_t sc = dmp_br_read(&fbr, faw);
                if (sc == 0) { dmp_bw_write(&fw, 0, faw); dmp_bw_align32(&fw); dmp_br_align32(&fbr); break; }
                else if (sc == 1) {
                    uint64_t sbid = dmp_br_vbr(&fbr, 8); int saw = (int)dmp_br_vbr(&fbr, 4); dmp_br_align32(&fbr);
                    uint32_t sblen = (uint32_t)dmp_br_read(&fbr, 32); size_t ss = fbr.bit, se = ss + (size_t)sblen * 32u;
                    if (fbr.err || se > fend) goto cleanup;
                    if (sbid == 11) {
                        dmp_br_t cbr = { bc, (size_t)bc_sz * 8u, ss, 0 }; dmp_ab_table_t cab; cab.count = 0; dmp_rec_t cr;
                        while (cbr.bit < se && !cbr.err) {
                            uint64_t cc = dmp_br_read(&cbr, saw);
                            if (cc == 0) { dmp_br_align32(&cbr); break; }
                            else if (cc == 2) dmp_read_abbrev(&cbr, &cab);
                            else if (dmp_read_record(&cbr, cc, &cab, &cr) && cr.rc != 1) cur_vid++;
                        }
                    }
                    dmp_bw_write(&fw, 1, faw); dmp_bw_vbr(&fw, sbid, 8); dmp_bw_vbr(&fw, (uint64_t)saw, 4);
                    dmp_bw_align32(&fw); dmp_bw_write(&fw, sblen, 32); dmp_bw_copy_bits(&fw, bc, ss, se);
                    fbr.bit = se;
                } else if (sc == 2) {
                    if (!dmp_read_abbrev(&fbr, &fab)) goto cleanup;
                    dmp_bw_copy_bits(&fw, bc, rstart, fbr.bit);
                } else {
                    if (!dmp_read_record(&fbr, sc, &fab, &rec)) goto cleanup;
                    size_t rend = fbr.bit; int handled = 0, callee_vid = -1;
                    if (rec.rc == 34 && rec.nvals >= 4) {
                        int ci = ((rec.vals[1] >> 15) & 1ULL) ? 3 : 2;
                        if (ci + 4 < rec.nvals) {
                            callee_vid = cur_vid - (int)rec.vals[ci];
                            if (callee_vid >= 0 && callee_vid < gv_cnt && func_target[callee_vid]) {
                                int elem_vid = cur_vid - (int)rec.vals[ci + 2];
                                int col_vid  = cur_vid - (int)rec.vals[ci + 4];
                                int oi = -1, col = -1;
                                for (int k = 0; k < orig_cnt; ++k) if (i32_const_vid[k] == elem_vid) { oi = k; break; }
                                for (int c = 0; c < 4; ++c) if (i8_const_vid[c] == col_vid) { col = c; break; }
                                if (oi >= 0 && col >= 0) {
                                    if (!is_ps && (((smap[oi].dead_slot_mask >> col) & 1) || (smap[oi].shrink_to1 && col >= 1))) {
                                        handled = 1;
                                    } else {
                                        int new_id  = smap[oi].map_elem[col];
                                        int new_col = smap[oi].map_col[col];
                                        if (new_id >= 0 && (new_id != oi || new_col != col)) {
                                            rec.vals[ci + 2] = (uint64_t)(cur_vid - i32_const_vid[new_id]);
                                            rec.vals[ci + 4] = (uint64_t)(cur_vid - i8_const_vid[new_col]);
                                            dmp_bw_write(&fw, 3, faw);
                                            dmp_bw_vbr(&fw, rec.rc, 6);
                                            dmp_bw_vbr(&fw, (uint64_t)rec.nvals, 6);
                                            for (int k = 0; k < rec.nvals; ++k) dmp_bw_vbr(&fw, rec.vals[k], 6);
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
                            int ci = ((rec.vals[1] >> 15) & 1ULL) ? 3 : 2;
                            if (ci < rec.nvals) callee_vid = cur_vid - (int)rec.vals[ci];
                        }
                        if (!(callee_vid >= 0 && callee_vid < gv_cnt && func_is_void[callee_vid])) cur_vid++;
                    } else if (rec.rc != 1 && rec.rc != 10 && rec.rc != 11 && rec.rc != 12 &&
                               rec.rc != 14 && rec.rc != 24 && rec.rc != 35 && rec.rc != 36 &&
                               rec.rc != 37 && rec.rc != 41 && rec.rc != 44 && rec.rc != 46) {
                        cur_vid++;
                    }
                }
            }
            if (fbr.err || fw.err) goto cleanup;
        }

        size_t mw_bytes = (mw.bit + 7u) >> 3, fw_bytes = (fw.bit + 7u) >> 3;
        if ((mw_bytes & 3u) != 0 || (fw_bytes & 3u) != 0) goto cleanup;

        dmp_bw_copy_bits(&out_bc, bc, 0, md_len_pos);
        dmp_bw_write(&out_bc, (uint64_t)(mw_bytes / 4u), 32);
        dmp_bw_copy_bits(&out_bc, mw.buf, 0, mw_bytes * 8u);
        dmp_bw_copy_bits(&out_bc, bc, md_end, flen_pos);
        dmp_bw_write(&out_bc, (uint64_t)(fw_bytes / 4u), 32);
        dmp_bw_copy_bits(&out_bc, fw.buf, 0, fw_bytes * 8u);
        dmp_bw_copy_bits(&out_bc, bc, fend, (size_t)bc_sz * 8u);
        dmp_bw_align32(&out_bc);
        if (out_bc.err) goto cleanup;

        size_t new_bc_sz = out_bc.bit >> 3;
        dmp_wr32(out_bc.buf + (mod_len_pos >> 3), (uint32_t)((out_bc.bit - mod_body_start) / 32u));

        size_t new_dxil_sz = (24u + new_bc_sz + 3u) & ~(size_t)3u;
        size_t hdr_sz = 32u + (size_t)n_chunks * 4u, total_sz = hdr_sz;
        for (uint32_t i = 0; i < n_chunks; ++i)
            total_sz += 8u + ((int)i == idx_dxil ? new_dxil_sz : (size_t)csizes[i]);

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
            } else if ((int)i == idx_sig) {
                dmp_wr32(out + wpos + 4u, csizes[i]);
                memcpy(out + wpos + 8u, sig_chunk, csizes[i]);
                dmp_wr32(out + wpos + 8u, (uint32_t)keep_cnt);
                for (int ni = 0; ni < keep_cnt; ++ni) {
                    int oi = new_to_old[ni];
                    uint8_t *dst_e = out + wpos + 8u + 8u + (size_t)ni * 32u;
                    memcpy(dst_e, sig_chunk + 8u + (size_t)oi * 32u, 32u);
                    if (smap[oi].expand_to4) {
                        dst_e[24] = 0x0Fu;
                        dst_e[25] = is_ps ? (uint8_t)(dst_e[25] | 0x08u) : 0x00u;
                    } else if (smap[oi].shrink_to1 && cols1_md != 0) {
                        dst_e[24] = 0x01u;
                        dst_e[25] = is_ps ? 0x00u : 0x0Eu;
                    }
                    if (is_ps && smap[oi].dead_slot_mask) {
                        dst_e[25] |= (uint8_t)smap[oi].dead_slot_mask;
                    }
                }
                wpos += 8u + (size_t)csizes[i];
            } else {
                dmp_wr32(out + wpos + 4u, csizes[i]);
                memcpy(out + wpos + 8u, dxbc_in + coffs[i] + 8u, csizes[i]);
                wpos += 8u + (size_t)csizes[i];
            }
        }
        *out_buf = out; *out_len = total_sz;
        ret = 1;
    }

cleanup:
    free(type_rc); free(type_arg0); free(type_arg1); free(type_arg2);
    free(func_is_void); free(func_target); free(md_nodes);
    free(mw.buf); free(fw.buf); free(out_bc.buf);
    return ret;
}

/*
 * Thread-safe linked MS+PS `.w` + dead-lane packer (with integrated
 * `dxil_sink_mesh_stores()` on the resulting MS).
 *
 * Returns:
 *   1 if both `*ms_out` and `*ps_out` were rewritten (caller frees BOTH),
 *   0 if no packing candidates found / unchanged,
 *  -1 on error.
 */
static inline int dxil_wpack_ms_ps(
    const uint8_t *ms_in, size_t ms_len,
    const uint8_t *ps_in, size_t ps_len,
    uint8_t **ms_out, size_t *ms_out_len,
    uint8_t **ps_out, size_t *ps_out_len,
    int *out_donors_absorbed
) {
    if (!ms_out || !ms_out_len || !ps_out || !ps_out_len) return -1;
    *ms_out = NULL; *ms_out_len = 0;
    *ps_out = NULL; *ps_out_len = 0;
    if (out_donors_absorbed) *out_donors_absorbed = 0;

    dwp_sig_elem_t ms_sig[DMP_MAX_OSG], ps_sig[DMP_MAX_OSG];
    int ms_cnt = dwp_parse_sig_chunk(ms_in, ms_len, "OSG1", ms_sig, DMP_MAX_OSG);
    int ps_cnt = dwp_parse_sig_chunk(ps_in, ps_len, "ISG1", ps_sig, DMP_MAX_OSG);
    if (ms_cnt <= 0 || ps_cnt <= 0) return 0;

    int elem_bb[DMP_MAX_OSG], elem_interp[DMP_MAX_OSG], elem_clip_tail_zero[DMP_MAX_OSG];
    if (!dwp_analyze_ms(ms_in, ms_len, ms_cnt, elem_bb, elem_interp, elem_clip_tail_zero)) return 0;

    int ms_to_ps[DMP_MAX_OSG];
    for (int i = 0; i < ms_cnt; ++i) {
        ms_to_ps[i] = -1;
        for (int j = 0; j < ps_cnt; ++j) {
            if (dmp_strieq(ms_sig[i].name, ps_sig[j].name) && ms_sig[i].sem_idx == ps_sig[j].sem_idx) {
                ms_to_ps[i] = j; break;
            }
        }
    }

    /* Collect spare lanes per (BB, interpMode): float3 spare .w and float4 PS-unread lanes */
    dwp_slot_t slots[128];
    int n_slots = 0;
    for (int i = 0; i < ms_cnt; ++i) {
        int pi = ms_to_ps[i];
        if (ms_sig[i].sv != 0 || ms_sig[i].ct != 3 || elem_bb[i] < 0 || elem_interp[i] < 0) continue;
        if (pi < 0 || ps_sig[pi].ct != 3) continue;
        if (ms_sig[i].mask == 0x7u && ps_sig[pi].mask == 0x7u && n_slots < 128) {
            dwp_slot_t s = { i, 3, 1, elem_bb[i], elem_interp[i], 0 };
            slots[n_slots++] = s;
        } else if (ms_sig[i].mask == 0xFu && ps_sig[pi].mask == 0xFu) {
            for (int c = 0; c < 4; ++c) {
                if (((ps_sig[pi].rw >> c) & 1u) == 0 && n_slots < 128) {
                    dwp_slot_t s = { i, c, 0, elem_bb[i], elem_interp[i], 0 };
                    slots[n_slots++] = s;
                }
            }
        }
    }
    if (n_slots == 0) return 0;

    int is_donor[DMP_MAX_OSG] = {0}, is_host_used[DMP_MAX_OSG] = {0};
    int expand4[DMP_MAX_OSG] = {0}, dead_mask[DMP_MAX_OSG] = {0}, shrink1[DMP_MAX_OSG] = {0};
    int donor_host[DMP_MAX_OSG][4], donor_col[DMP_MAX_OSG][4];
    int absorbed = 0;

    /* Priority: float1 (1c), then float3 (3c -> saves 16B/vtx), then float2 (2c);
       STRICTLY same-BB AND identical DXIL interpMode! */
    static const int order[3] = { 1, 3, 2 };
    for (int oi = 0; oi < 3; ++oi) {
        int want_nc = order[oi];
        for (int idx_i = 0; idx_i < ms_cnt; ++idx_i) {
            int i = (want_nc == 3) ? (ms_cnt - 1 - idx_i) : idx_i;
            if (is_donor[i] || is_host_used[i] || elem_bb[i] < 0 || elem_interp[i] < 0) continue;
            int pi = ms_to_ps[i];
            if (ms_sig[i].sv != 0 || ms_sig[i].ct != 3 || ms_sig[i].ncomps != want_nc) continue;
            if (pi < 0 || ps_sig[pi].ct != 3 || ps_sig[pi].ncomps != want_nc) continue;
            int chosen[4], nc_found = 0;
            for (int s = 0; s < n_slots && nc_found < want_nc; ++s) {
                if (slots[s].used || slots[s].bb != elem_bb[i] || slots[s].interp != elem_interp[i]) continue;
                int hi = slots[s].host_ms_idx;
                if (hi == i || is_donor[hi]) continue;
                chosen[nc_found++] = s;
            }
            if (nc_found < want_nc) continue;
            is_donor[i] = 1;
            for (int c = 0; c < want_nc; ++c) {
                int s = chosen[c];
                slots[s].used = 1;
                int hi = slots[s].host_ms_idx;
                is_host_used[hi] = 1;
                if (slots[s].is_expand4) expand4[hi] = 1;
                else dead_mask[hi] |= (1 << slots[s].host_col);
                donor_host[i][c] = hi;
                donor_col[i][c]  = slots[s].host_col;
            }
            absorbed++;
        }
    }

    /* Check lossless SV_ClipDistance 4->1 shrink (ONLY if cols 1..3 verified literal 0.0f & PS rw == 0) */
    int any_clip_shrink = 0;
    for (int i = 0; i < ms_cnt; ++i) {
        int pi = ms_to_ps[i];
        if (ms_sig[i].sv == 2 && ms_sig[i].mask == 0xFu && elem_clip_tail_zero[i] &&
            (pi < 0 || ps_sig[pi].rw == 0)) {
            shrink1[i] = 1;
            any_clip_shrink = 1;
        }
    }
    if (absorbed == 0 && !any_clip_shrink) return 0;

    dwp_shader_map_t ms_map[DMP_MAX_OSG], ps_map[DMP_MAX_OSG];
    int ms_new_to_old[DMP_MAX_OSG], ms_old_to_new[DMP_MAX_OSG], ms_keep = 0;
    for (int i = 0; i < ms_cnt; ++i) {
        ms_old_to_new[i] = -1;
        if (!is_donor[i]) ms_new_to_old[ms_keep++] = i;
    }
    /* Sort kept MS outputs: SV_Position (sv==1) first, then descending effective
       width (4->3->2->1) so 1-comp SV_ClipDistance packs tightly at tail next to float2! */
    for (int i = 1; i < ms_keep; ++i) {
        int cur = ms_new_to_old[i];
        int cur_pos = (ms_sig[cur].sv == 1) ? 0 : 1;
        int cur_nc  = expand4[cur] ? 4 : (shrink1[cur] ? 1 : ms_sig[cur].ncomps);
        int k = i - 1;
        while (k >= 0) {
            int pr = ms_new_to_old[k];
            int pr_pos = (ms_sig[pr].sv == 1) ? 0 : 1;
            int pr_nc  = expand4[pr] ? 4 : (shrink1[pr] ? 1 : ms_sig[pr].ncomps);
            if (!(pr_pos > cur_pos || (pr_pos == cur_pos && pr_nc < cur_nc))) break;
            ms_new_to_old[k + 1] = pr;
            k--;
        }
        ms_new_to_old[k + 1] = cur;
    }
    for (int ni = 0; ni < ms_keep; ++ni) ms_old_to_new[ms_new_to_old[ni]] = ni;

    for (int i = 0; i < ms_cnt; ++i) {
        ms_map[i].drop = is_donor[i];
        ms_map[i].expand_to4 = expand4[i];
        ms_map[i].shrink_to1 = shrink1[i];
        ms_map[i].dead_slot_mask = dead_mask[i];
        for (int c = 0; c < 4; ++c) {
            if (is_donor[i] && c < ms_sig[i].ncomps) {
                ms_map[i].map_elem[c] = ms_old_to_new[donor_host[i][c]];
                ms_map[i].map_col[c]  = donor_col[i][c];
            } else {
                ms_map[i].map_elem[c] = ms_old_to_new[i];
                ms_map[i].map_col[c]  = c;
            }
        }
    }

    int ps_is_donor[DMP_MAX_OSG] = {0}, ps_exp[DMP_MAX_OSG] = {0}, ps_sh1[DMP_MAX_OSG] = {0}, ps_dm[DMP_MAX_OSG] = {0};
    int ps_dhost[DMP_MAX_OSG][4], ps_dcol[DMP_MAX_OSG][4];
    for (int i = 0; i < ms_cnt; ++i) {
        int pi = ms_to_ps[i]; if (pi < 0) continue;
        if (is_donor[i]) {
            ps_is_donor[pi] = 1;
            for (int c = 0; c < ms_sig[i].ncomps; ++c) {
                ps_dhost[pi][c] = ms_to_ps[donor_host[i][c]];
                ps_dcol[pi][c]  = donor_col[i][c];
            }
        }
        if (expand4[i]) ps_exp[pi] = 1;
        if (shrink1[i]) ps_sh1[pi] = 1;
        if (dead_mask[i]) ps_dm[pi] = dead_mask[i];
    }

    int ps_new_to_old[DMP_MAX_OSG], ps_old_to_new[DMP_MAX_OSG], ps_keep = 0;
    for (int j = 0; j < ps_cnt; ++j) {
        ps_old_to_new[j] = -1;
        if (!ps_is_donor[j]) { ps_old_to_new[j] = ps_keep; ps_new_to_old[ps_keep++] = j; }
    }
    for (int j = 0; j < ps_cnt; ++j) {
        ps_map[j].drop = ps_is_donor[j];
        ps_map[j].expand_to4 = ps_exp[j];
        ps_map[j].shrink_to1 = ps_sh1[j];
        ps_map[j].dead_slot_mask = ps_dm[j];
        for (int c = 0; c < 4; ++c) {
            if (ps_is_donor[j] && c < ps_sig[j].ncomps) {
                ps_map[j].map_elem[c] = ps_old_to_new[ps_dhost[j][c]];
                ps_map[j].map_col[c]  = ps_dcol[j][c];
            } else {
                ps_map[j].map_elem[c] = ps_old_to_new[j];
                ps_map[j].map_col[c]  = c;
            }
        }
    }

    uint8_t *raw_ms = NULL, *raw_ps = NULL;
    size_t raw_ms_len = 0, raw_ps_len = 0;
    if (dwp_rewrite_shader(ms_in, ms_len, 0, ms_cnt, ms_map, ms_new_to_old, ms_keep, &raw_ms, &raw_ms_len) != 1)
        return -1;
    if (dwp_rewrite_shader(ps_in, ps_len, 1, ps_cnt, ps_map, ps_new_to_old, ps_keep, &raw_ps, &raw_ps_len) != 1) {
        free(raw_ms);
        return -1;
    }

    /* Always sink + sort MS storeVertexOutput calls so packed col=3 follows col=0..2
       in the same BB and libmetalirconverter emits 100% valid AIR SSA. */
    uint8_t *sunk_ms = NULL;
    size_t sunk_ms_len = 0;
    int sunk_cnt = 0;
    int sr = dxil_sink_mesh_stores(raw_ms, raw_ms_len, &sunk_ms, &sunk_ms_len, &sunk_cnt);
    if (sr == 1) {
        free(raw_ms);
        *ms_out = sunk_ms;
        *ms_out_len = sunk_ms_len;
    } else if (sr == 0) {
        *ms_out = raw_ms;
        *ms_out_len = raw_ms_len;
    } else {
        free(raw_ms);
        free(raw_ps);
        return -1;
    }
    *ps_out = raw_ps;
    *ps_out_len = raw_ps_len;
    if (out_donors_absorbed) *out_donors_absorbed = absorbed;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* DXIL_WPACK_H */
