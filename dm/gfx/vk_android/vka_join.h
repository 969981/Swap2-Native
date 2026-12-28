// Draws in a row that differ only in where their vertex uniform buffers start, made one instanced draw (vka_draw.c "Joined draws", DM_VK_JOIN): the vertex shader's side.
// Such draws are an object's copies: the same mesh, shaders, state and textures, each with its own constants. The rewritten vertex module takes those buffers (the moved
// ones) through their device addresses, which it reads from a table with a row per draw, by its instance number. The table is bound where the first moved buffer was, so
// the set layout stays the shader's own. Entry k of a row (moved buffer k of the list) is {address low, address high, bytes, 0}.
//
// The library's vertex modules reach a uniform buffer in one way: OpAccessChain var, 0, row, component into struct { vec4 rows[] }, then OpLoad of the scalar. A constant
// row becomes one read of the whole row at the start of main, kept in a private variable (a buffer has 0-24 of them); a row computed in the shader stays where it is, and
// reads 0 past the buffer's bytes, as the descriptor would give. A constant row past them is the caller's to check (vka_join_info.need). InstanceIndex, which a single draw
// of one instance reads as its first instance, becomes BaseInstance. A module with anything else at those variables is refused and its draws stay apart.
// Pure C, no Vulkan (dm/host/tests/t_android_join.c). The idea is Evenwake's (GPL-3.0, no code of it here)
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { VKA_JOIN_BUFS = 4, VKA_JOIN_ROWS = 64 };   // moved buffers a module can take; constant rows it reads up front (more: refused)
enum { VKA_JOIN_ENTRY = 16 };                     // bytes of a table entry
typedef struct { uint32_t need[VKA_JOIN_BUFS]; int rows, dyn; } vka_join_info;   // need: bytes the constant rows reach in each moved buffer; rows read up front; loads at computed rows

typedef struct { uint32_t *w; size_t n, cap; int bad; } vjn_buf;
static inline void vjn_put(vjn_buf *b, uint32_t op, const uint32_t *a, uint32_t n) {
    if (b->n + n + 1 > b->cap) { size_t c = (b->n + n + 1) * 2; uint32_t *w = realloc(b->w, c * 4); if (!w) { b->bad = 1; return; } b->w = w; b->cap = c; }
    b->w[b->n++] = (n + 1) << 16 | op; if (n) memcpy(b->w + b->n, a, n * 4); b->n += n;
}
#define VJN(b, op, ...) vjn_put(b, op, (const uint32_t[]){__VA_ARGS__}, sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
// The module's own type (not a pointer or aggregate, which may repeat) of these operands, else a new one in b
static inline uint32_t vjn_type(const uint32_t *w, size_t end, vjn_buf *b, uint32_t *next, uint32_t op, uint32_t x, uint32_t y, uint32_t n) {
    for (size_t i = 5; i < end; i += w[i] >> 16) if (w[i] == ((n + 2) << 16 | op) && (n < 1 || w[i + 2] == x) && (n < 2 || w[i + 3] == y)) return w[i + 1];
    uint32_t id = (*next)++, a[3] = {id, x, y}; vjn_put(b, op, a, n + 1); return id;
}

// The module w (nw words) with the uniform buffers at set 0, bindings bind[0..nb) read through the table bound at bind[0]: malloc'd, *out_nw words. NULL: *why says what refused it
static inline uint32_t *vka_join_spv(const uint32_t *w, size_t nw, const uint32_t *bind, int nb, size_t *out_nw, vka_join_info *info, const char **why) {
    enum { CapInt64 = 11, CapDrawParameters = 4427, CapPhys = 5347, SCUniform = 2, SCInput = 1, SCPrivate = 6, SCPhys = 5349, BIInstanceIndex = 43, BIBaseInstance = 4425 };
    enum { FL_VAR = 1, FL_CHAIN = 2, FL_II = 4 };
    *out_nw = 0; memset(info, 0, sizeof *info); *why = "not SPIR-V";
    if (nw < 5 || w[0] != 0x07230203u || nb < 1 || nb > VKA_JOIN_BUFS) return NULL;
    const uint32_t bound = w[3]; if (bound > 1u << 22) return NULL;
    // def[id]: the word after its defining instruction's (0 none); fl[id]: what it is; no[id]: which moved buffer
    uint32_t *def = calloc((size_t)bound, 4); uint8_t *fl = calloc(bound, 1), *no = calloc(bound, 1); vjn_buf o = {0}, g = {0}, h = {0};
    uint32_t *ret = NULL;
    #define VJN_FAIL(s) do { *why = (s); goto out; } while (0)
    if (!def || !fl || !no) VJN_FAIL("no memory");
    uint32_t next = bound, entry = 0, var[VKA_JOIN_BUFS] = {0}, set0[VKA_JOIN_BUFS] = {0}, ii = 0, bi = 0; size_t i_fn = 0, i_dec = 0, i_ext = 0; int has_int64 = 0, has_dp = 0, has_phys = 0, has_ext = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *a = w + i + 1;
        if (!n || i + n > nw) VJN_FAIL("cut short");
        if (op != 17 && !i_ext) i_ext = i;                                      // after the capabilities
        if ((op == 71 || op == 72) && !i_dec) i_dec = i;
        if (op == 54 && !i_fn) i_fn = i;
        if (op == 17) { has_int64 |= a[0] == CapInt64; has_dp |= a[0] == CapDrawParameters; has_phys |= a[0] == CapPhys; }
        else if (op == 10) has_ext |= !strncmp((const char *)a, "SPV_KHR_physical_storage_buffer", (n - 1) * 4);
        else if (op == 15) { if (a[0] != 0 || entry) VJN_FAIL("not one vertex entry point"); entry = a[1]; }
        else if (op == 71 && n >= 4 && a[1] == 33) { for (int k = 0; k < nb; k++) if (a[2] == bind[k]) { if (a[0] >= bound) VJN_FAIL("an id past the bound"); fl[a[0]] |= FL_VAR; no[a[0]] = (uint8_t)k; } }
        else if (op == 71 && n >= 4 && a[1] == 11 && a[2] == BIInstanceIndex) ii = a[0];
        else if (op == 71 && n >= 4 && a[1] == 11 && a[2] == BIBaseInstance) bi = a[0];
        else if (op >= 19 && op <= 39 && n >= 2 && a[0] < bound) def[a[0]] = (uint32_t)i + 1;   // types
        else if ((op == 43 || op == 59) && n >= 4 && a[1] < bound) def[a[1]] = (uint32_t)i + 1;
        i += n;
    }
    if (!i_fn || !i_dec || !entry) VJN_FAIL("no function, decoration or entry point");
    for (size_t i = 5; i < i_fn; i += w[i] >> 16) if ((w[i] & 0xffff) == 71 && (w[i] >> 16) >= 4 && w[i + 2] == 34 && w[i + 1] < bound && (fl[w[i + 1]] & FL_VAR) && w[i + 3] == 0) set0[no[w[i + 1]]] = w[i + 1];
    #define VJN_DEF(id) ((id) < bound && def[id] ? w + def[id] : NULL)          // its operands
    #define VJN_OP(p) ((p)[-1] & 0xffff)
    uint32_t vec[VKA_JOIN_BUFS], sty[VKA_JOIN_BUFS];                              // each buffer's row type and struct type
    memset(fl, 0, bound);
    for (int k = 0; k < nb; k++) {
        const uint32_t *v = VJN_DEF(set0[k]), *p, *s, *ar;
        if (!v || VJN_OP(v) != 59 || v[2] != SCUniform || !(p = VJN_DEF(v[0])) || VJN_OP(p) != 32 || !(s = VJN_DEF(p[2])) || VJN_OP(s) != 30 || s[-1] >> 16 != 3 || !(ar = VJN_DEF(s[1])) || (VJN_OP(ar) != 28 && VJN_OP(ar) != 29))
            VJN_FAIL("a moved binding is not a uniform buffer of rows");
        const uint32_t *vt = VJN_DEF(ar[1]); if (!vt || VJN_OP(vt) != 23 || vt[2] != 4) VJN_FAIL("a uniform buffer whose rows are not four components");
        var[k] = set0[k]; vec[k] = ar[1]; sty[k] = p[2]; fl[var[k]] = FL_VAR; no[var[k]] = (uint8_t)k;
    }
    if (ii) { if (ii >= bound || !VJN_DEF(ii)) VJN_FAIL("InstanceIndex is not a variable of its own"); fl[ii] |= FL_II; }
    if (bi && (bi >= bound || !VJN_DEF(bi))) VJN_FAIL("BaseInstance is not a variable of its own");
    if (ii && bi && VJN_DEF(ii)[0] != VJN_DEF(bi)[0]) VJN_FAIL("InstanceIndex and BaseInstance of two types");
    // The uses: chains of the one form, loads of what they give; the constant rows collected
    struct { uint32_t k, row, id; } rows[VKA_JOIN_ROWS]; int nr = 0;
    uint32_t *crow = calloc(bound, 4); if (!crow) VJN_FAIL("no memory");         // crow[chain]: its row's index in rows + 1 | component << 16, 0 = computed
    for (size_t i = i_fn; i < nw; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *a = w + i + 1;
        if ((op == 65 || op == 66) && n >= 4 && a[2] < bound && (fl[a[2]] & FL_VAR)) {
            const uint32_t *c0 = n == 7 ? VJN_DEF(a[3]) : NULL, *r = n == 7 ? VJN_DEF(a[4]) : NULL, *c = n == 7 ? VJN_DEF(a[5]) : NULL, *pt = VJN_DEF(a[0]), *t = pt ? VJN_DEF(pt[2]) : NULL; uint32_t k = no[a[2]];
            if (n != 7 || !c0 || VJN_OP(c0) != 43 || c0[2] || !t || (VJN_OP(t) != 21 && VJN_OP(t) != 22) || t[1] != 32) { free(crow); VJN_FAIL("a uniform buffer reached in another form"); }
            fl[a[1]] = FL_CHAIN; no[a[1]] = (uint8_t)k;
            if (r && VJN_OP(r) == 43 && c && VJN_OP(c) == 43 && c[2] < 4) {
                if (r[2] >= 4096) { free(crow); VJN_FAIL("a constant row past a uniform buffer's range"); }
                int q = 0; while (q < nr && (rows[q].k != k || rows[q].row != r[2])) q++;
                if (q == nr) { if (nr == VKA_JOIN_ROWS) { free(crow); VJN_FAIL("too many constant rows"); } rows[nr].k = k; rows[nr].row = r[2]; rows[nr++].id = 0; }
                crow[a[1]] = ((uint32_t)q + 1) | c[2] << 16; if ((r[2] + 1) * 16 > info->need[k]) info->need[k] = (r[2] + 1) * 16;
            } else info->dyn++;
        }
    }
    // Any other use refuses the module (literals that happen to equal an id refuse it too in the instructions that take ids; those without literals of that size are common)
    for (size_t i = i_fn; i < nw; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *a = w + i + 1;
        for (uint32_t q = 0; q < n - 1; q++) if (a[q] < bound && fl[a[q]]) {
            uint8_t f = fl[a[q]];
            if ((f & FL_VAR) && (op == 65 || op == 66) && q >= 2) { if (q == 2) continue; free(crow); VJN_FAIL("a uniform buffer's variable as an index"); }
            if ((f & FL_CHAIN) && (((op == 65 || op == 66) && q == 1) || (op == 61 && q == 2 && n == 4))) continue;
            if ((f & FL_II) && op == 61 && q == 2) continue;
            if (op == 12 && q == 3) continue;                                    // an extended instruction's number
            if (op == 81 && q >= 3) continue; if (op == 82 && q >= 4) continue; if (op == 79 && q >= 4) continue;   // member and component numbers
            if ((op == 246 || op == 247) && q + 1 == n - 1) continue;            // a loop's or selection's control
            if (op == 251 && q >= 2) continue;                                   // a switch's literals
            if (op == 8) continue;                                               // OpLine
            if (op == 61 && q == 3) continue;                                    // memory operands
            free(crow); VJN_FAIL("a uniform buffer or InstanceIndex used in another way");
        }
    }
    // New types, constants and variables, before the first function (g); the reads of the table and the rows, at the start of main (h)
    uint32_t uint_t = vjn_type(w, i_fn, &g, &next, 21, 32, 0, 2), ulong_t = vjn_type(w, i_fn, &g, &next, 21, 64, 0, 2), int_t = ii ? VJN_DEF(VJN_DEF(ii)[0])[2] : bi ? VJN_DEF(VJN_DEF(bi)[0])[2] : vjn_type(w, i_fn, &g, &next, 21, 32, 1, 2);
    uint32_t bool_t = vjn_type(w, i_fn, &g, &next, 20, 0, 0, 0), v2_t = vjn_type(w, i_fn, &g, &next, 23, uint_t, 2, 2), v4_t = vjn_type(w, i_fn, &g, &next, 23, uint_t, 4, 2);
    uint32_t cn[6]; { static const uint32_t cv[6] = {0, 1, 2, 3, 4, 4096}; for (int q = 0; q < 6; q++) { cn[q] = next++; VJN(&g, 43, uint_t, cn[q], cv[q]); } }
    uint32_t cnb = next++; VJN(&g, 43, uint_t, cnb, (uint32_t)nb);
    uint32_t pin_t = ii ? VJN_DEF(ii)[0] : bi ? VJN_DEF(bi)[0] : 0, new_ii = 0, new_bi = 0;
    if (!pin_t) { pin_t = next++; VJN(&g, 32, pin_t, SCInput, int_t); }
    if (!ii) { ii = new_ii = next++; VJN(&g, 59, pin_t, ii, SCInput); }
    if (!bi) { bi = new_bi = next++; VJN(&g, 59, pin_t, bi, SCInput); }
    uint32_t tarr = next++, tst = next++, tpt = next++, tvar = next++, tv4 = next++;
    VJN(&g, 28, tarr, v4_t, cn[5]); VJN(&g, 30, tst, tarr); VJN(&g, 32, tpt, SCUniform, tst); VJN(&g, 32, tv4, SCUniform, v4_t); VJN(&g, 59, tpt, tvar, SCUniform);
    uint32_t pu = next++, pl = next++; VJN(&g, 32, pu, SCPrivate, uint_t); VJN(&g, 32, pl, SCPrivate, ulong_t);
    uint32_t vaddr[VKA_JOIN_BUFS], vrows[VKA_JOIN_BUFS], pst[VKA_JOIN_BUFS], pvec[VKA_JOIN_BUFS], prow[VKA_JOIN_BUFS];
    for (int k = 0; k < nb; k++) {
        vaddr[k] = next++; vrows[k] = next++; VJN(&g, 59, pl, vaddr[k], SCPrivate); VJN(&g, 59, pu, vrows[k], SCPrivate);
        pst[k] = pvec[k] = prow[k] = 0;
        for (int q = 0; q < k; q++) { if (sty[q] == sty[k]) pst[k] = pst[q]; if (vec[q] == vec[k]) { pvec[k] = pvec[q]; prow[k] = prow[q]; } }
        if (!pst[k]) { pst[k] = next++; VJN(&g, 32, pst[k], SCPhys, sty[k]); }
        if (!pvec[k]) { pvec[k] = next++; prow[k] = next++; VJN(&g, 32, pvec[k], SCPhys, vec[k]); VJN(&g, 32, prow[k], SCPrivate, vec[k]); }
    }
    uint32_t crows[VKA_JOIN_ROWS];
    for (int q = 0; q < nr; q++) { rows[q].id = next++; crows[q] = next++; VJN(&g, 59, prow[rows[q].k], rows[q].id, SCPrivate); VJN(&g, 43, uint_t, crows[q], rows[q].row); }
    uint32_t i0 = next++, b0 = next++, di = next++, du = next++, at = next++;
    VJN(&h, 61, int_t, i0, ii); VJN(&h, 61, int_t, b0, bi); VJN(&h, 130, int_t, di, i0, b0);
    if (int_t == uint_t) du = di; else VJN(&h, 124, uint_t, du, di);
    VJN(&h, 132, uint_t, at, du, cnb);
    for (int k = 0; k < nb; k++) {
        uint32_t ix = at, c = next++, e = next++, lo = next++, ad = next++, by = next++, rn = next++;
        if (k) { ix = next++; VJN(&h, 128, uint_t, ix, at, cn[k]); }
        VJN(&h, 65, tv4, c, tvar, cn[0], ix); VJN(&h, 61, v4_t, e, c); VJN(&h, 79, v2_t, lo, e, e, 0, 1); VJN(&h, 124, ulong_t, ad, lo); VJN(&h, 62, vaddr[k], ad);
        VJN(&h, 81, uint_t, by, e, 2); VJN(&h, 194, uint_t, rn, by, cn[4]); VJN(&h, 62, vrows[k], rn);
        int any = 0; for (int q = 0; q < nr; q++) any |= rows[q].k == (uint32_t)k;
        if (!any) continue;
        uint32_t bp = next++; VJN(&h, 120, pst[k], bp, ad);
        for (int q = 0; q < nr; q++) if (rows[q].k == (uint32_t)k) { uint32_t rc = next++, rv = next++; VJN(&h, 65, pvec[k], rc, bp, cn[0], crows[q]); VJN(&h, 61, vec[k], rv, rc, 2, 16); VJN(&h, 62, rows[q].id, rv); }
    }
    // Pointer types and zeros of the scalars read at computed rows
    struct { uint32_t t, p, z; } sc[4]; int ns = 0;
    for (size_t i = i_fn; i < nw && info->dyn; i += w[i] >> 16) if ((w[i] & 0xffff) == 61 && w[i + 3] < bound && (fl[w[i + 3]] & FL_CHAIN) && !crow[w[i + 3]]) {
        int q = 0; while (q < ns && sc[q].t != w[i + 1]) q++;
        if (q < ns) continue;
        if (ns == 4) { free(crow); VJN_FAIL("too many scalar types"); }
        sc[ns].t = w[i + 1]; sc[ns].p = next++; sc[ns].z = next++; VJN(&g, 32, sc[ns].p, SCPhys, sc[ns].t); VJN(&g, 46, sc[ns].t, sc[ns].z); ns++;
    }
    uint32_t *chk = calloc(bound, 4); if (!chk) { free(crow); VJN_FAIL("no memory"); }   // chk[chain]: "its row is inside the buffer"
    // The module written again
    for (int q = 0; q < 5; q++) { if (o.n + 1 > o.cap) { o.w = malloc((nw + 1024) * 4); o.cap = nw + 1024; if (!o.w) { free(crow); free(chk); VJN_FAIL("no memory"); } } o.w[o.n++] = w[q]; }
    int in_entry = 0;   // 1 in main before its first instruction past the variables, 2 after
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *a = w + i + 1;
        if (i == i_ext) {
            if (!has_int64) VJN(&o, 17, CapInt64);
            if (!has_dp) VJN(&o, 17, CapDrawParameters);
            if (!has_phys) VJN(&o, 17, CapPhys);
            if (!has_ext) { uint32_t s[8] = {0}; memcpy(s, "SPV_KHR_physical_storage_buffer", 31); vjn_put(&o, 10, s, 8); }
        }
        if (i == i_dec) {
            VJN(&o, 71, tarr, 6, 16); VJN(&o, 71, tst, 2); VJN(&o, 72, tst, 0, 35, 0); VJN(&o, 71, tvar, 34, 0); VJN(&o, 71, tvar, 33, bind[0]);
            if (new_ii) VJN(&o, 71, new_ii, 11, BIInstanceIndex);
            if (new_bi) VJN(&o, 71, new_bi, 11, BIBaseInstance);
        }
        if (i == i_fn) { if (g.bad) break; for (size_t q = 0; q < g.n; q += g.w[q] >> 16) vjn_put(&o, g.w[q] & 0xffff, g.w + q + 1, (g.w[q] >> 16) - 1); }
        if (op == 54) in_entry = a[1] == entry;
        if (in_entry == 1 && op != 54 && op != 55 && op != 248 && op != 59 && op != 8 && op != 317) {
            if (h.bad) break;
            for (size_t q = 0; q < h.n; q += h.w[q] >> 16) vjn_put(&o, h.w[q] & 0xffff, h.w + q + 1, (h.w[q] >> 16) - 1);
            in_entry = 2;
        }
        if (op == 14) { VJN(&o, 14, SCPhys - 1, a[1]); continue; }                 // PhysicalStorageBuffer64
        if (op == 15) {
            uint32_t *e = malloc((n + 1) * 4), m = n - 1; if (!e) { o.bad = 1; break; }
            memcpy(e, a, m * 4); if (new_ii) e[m++] = new_ii; if (new_bi) e[m++] = new_bi;
            vjn_put(&o, op, e, m); free(e); continue;
        }
        if ((op == 65 || op == 66) && n == 7 && a[2] < bound && (fl[a[2]] & FL_VAR)) {
            uint32_t k = no[a[1]]; if (crow[a[1]]) continue;                        // (read at the start of main)
            uint32_t ad = next++, bp = next++, rn = next++, ru = next++;
            VJN(&o, 61, ulong_t, ad, vaddr[k]); VJN(&o, 120, pst[k], bp, ad);
            VJN(&o, 124, uint_t, ru, a[4]); VJN(&o, 61, uint_t, rn, vrows[k]); chk[a[1]] = next++; VJN(&o, 176, bool_t, chk[a[1]], ru, rn);
            uint32_t z = next++; VJN(&o, 169, uint_t, z, chk[a[1]], ru, cn[0]);        // (a row past the buffer: row 0 read, its value left out below)
            uint32_t p = 0, t = VJN_DEF(a[0])[2]; for (int q = 0; q < ns; q++) if (sc[q].t == t) p = sc[q].p;
            if (!p) { o.bad = 2; break; }
            VJN(&o, op, p, a[1], bp, a[3], z, a[5]);
            continue;
        }
        if (op == 61 && a[2] < bound && (fl[a[2]] & FL_CHAIN)) {
            uint32_t c = a[2], q = crow[c];
            if (q) {   // the row read up front, one component of it
                uint32_t v = next++, x = (q & 0xffff) - 1;
                VJN(&o, 61, vec[rows[x].k], v, rows[x].id); VJN(&o, 81, a[0], a[1], v, q >> 16);
            } else {
                uint32_t v = next++, z = 0; for (int s = 0; s < ns; s++) if (sc[s].t == a[0]) z = sc[s].z;
                VJN(&o, 61, a[0], v, c, 2, 4); VJN(&o, 169, a[0], a[1], chk[c], v, z);
            }
            continue;
        }
        if (op == 61 && a[2] < bound && (fl[a[2]] & FL_II)) { vjn_put(&o, op, a, n - 1); if (!o.bad) o.w[o.n - n + 3] = bi; continue; }
        vjn_put(&o, op, a, n - 1);
    }
    free(crow); free(chk);
    if (o.bad || g.bad || h.bad || in_entry == 1) VJN_FAIL("not written again");
    o.w[3] = next; info->rows = nr; ret = o.w; *out_nw = o.n; o.w = NULL; *why = NULL;
out:
    free(def); free(fl); free(no); free(o.w); free(g.w); free(h.w);
    return ret;
    #undef VJN_FAIL
    #undef VJN_DEF
    #undef VJN_OP
}
#undef VJN
