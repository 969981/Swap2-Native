// The vertex shader's side of joined draws (dm/gfx/vk_android/vka_join.h) on a module made here in the library's form: the moved buffers read through the table, the others
// left alone, InstanceIndex made the first instance; what it cannot rewrite refused. With arguments, a tool: t_android_join <in.spv> <out.spv> <binding,...> writes the
// rewritten module (for spirv-val), or t_android_join -n <in.spv ...> counts the modules of a library it takes, each with every uniform binding named vp_c*
#include <stdio.h>
#include "../../gfx/vk_android/vka_join.h"

static uint32_t *load(const char *p, size_t *nw) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f); uint32_t *w = malloc((size_t)n + 4); *nw = fread(w, 4, (size_t)n / 4, f); fclose(f); return w;
}
static int count(const uint32_t *w, size_t nw, uint32_t op) { int k = 0; for (size_t i = 5; i < nw; i += w[i] >> 16) k += (w[i] & 0xffff) == op; return k; }
static int nbad;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); nbad++; } } while (0)

static uint32_t M[512]; static size_t mn;
#define I(op, ...) do { const uint32_t x_[] = {__VA_ARGS__}; uint32_t n_ = sizeof x_ / 4; M[mn++] = (n_ + 1) << 16 | (op); memcpy(M + mn, x_, sizeof x_); mn += n_; } while (0)
#define I0(op) (M[mn++] = 1u << 16 | (op))
// ids: 1 void, 2 fn type, 3 float, 4 vec4, 5 uint, 6 n4096, 7 rows, 8 block, 9 ptr block, 10 ubo A (binding 1), 11 ubo B (binding 2), 12 ptr float, 13 int, 14 ptr in int, 15 InstanceIndex,
// 16..19 constants 0 3 5 1, 20 main, 22.. body; 40 VertexIndex
static void module(int odd) {
    static const uint32_t main_[] = {0x6e69616d, 0};   // "main"
    mn = 0; const uint32_t hd[5] = {0x07230203, 0x00010300, 0, 64, 0}; memcpy(M, hd, sizeof hd); mn = 5;
    I(17, 1); I(14, 0, 1); I(15, 0, 20, main_[0], main_[1], 15, 40);
    I(71, 7, 6, 16); I(71, 8, 2); I(72, 8, 0, 35, 0); I(71, 10, 34, 0); I(71, 10, 33, 1); I(71, 11, 34, 0); I(71, 11, 33, 2); I(71, 15, 11, 43); I(71, 40, 11, 42);
    I(19, 1); I(33, 2, 1); I(22, 3, 32); I(23, 4, 3, 4); I(21, 5, 32, 0); I(43, 5, 6, 4096); I(28, 7, 4, 6); I(30, 8, 7); I(32, 9, 2, 8); I(59, 9, 10, 2); I(59, 9, 11, 2); I(32, 12, 2, 3); I(21, 13, 32, 1);
    I(32, 14, 1, 13); I(59, 14, 15, 1); I(43, 13, 16, 0); I(43, 13, 17, 3); I(43, 13, 18, 5); I(43, 13, 19, 1); I(59, 14, 40, 1);
    I(54, 1, 20, 0, 2); I(248, 21);
    I(61, 13, 22, 15); I(61, 13, 23, 40);
    I(65, 12, 24, 10, 16, 17, 19); I(61, 3, 25, 24);                 // A[3].y
    I(65, 12, 26, 10, 16, 18, 16); I(61, 3, 27, 26);                 // A[5].x
    I(65, 12, 28, 10, 16, 23, 16); I(61, 3, 29, 28);                 // A[vertex].x
    I(65, 12, 30, 11, 16, 17, 16); I(61, 3, 31, 30);                 // B[3].x
    if (odd) { I(83, 9, 32, 10); }                                   // a copy of A's pointer: another form
    I0(253); I0(56);
}
int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "-n")) {
        int ok = 0, no = 0, dyn = 0; long rows = 0;
        for (int i = 2; i < argc; i++) {
            size_t nw = 0; uint32_t *w = load(argv[i], &nw), b[VKA_JOIN_BUFS]; int nb = 0;
            for (size_t q = 5; q < nw && nb < VKA_JOIN_BUFS; q += w[q] >> 16) if ((w[q] & 0xffff) == 5 && !strncmp((const char *)(w + q + 2), "vp_c", 4)) {
                for (size_t j = 5; j < nw; j += w[j] >> 16) if (w[j] == (4u << 16 | 71) && w[j + 1] == w[q + 1] && w[j + 2] == 33) { b[nb++] = w[j + 3]; break; } }
            size_t on = 0; vka_join_info in; const char *why = ""; uint32_t *o = nb ? vka_join_spv(w, nw, b, nb, &on, &in, &why) : NULL;
            if (o) { ok++; rows += in.rows; dyn += in.dyn > 0; char p[1024]; snprintf(p, sizeof p, "%s.join", argv[i]); FILE *f = fopen(p, "wb"); fwrite(o, 4, on, f); fclose(f); } else { no++; printf("%s: %s\n", argv[i], nb ? why : "no buffer"); }
            free(o); free(w);
        }
        printf("%d taken (%.1f rows each, %d with computed rows), %d refused\n", ok, ok ? (double)rows / ok : 0.0, dyn, no); return 0;
    }
    if (argc > 3) {
        size_t nw = 0, on = 0; uint32_t *w = load(argv[1], &nw), b[VKA_JOIN_BUFS]; int nb = 0; char *q = argv[3];
        while (*q && nb < VKA_JOIN_BUFS) { b[nb++] = (uint32_t)strtoul(q, &q, 10); if (*q == ',') q++; }
        vka_join_info in; const char *why; uint32_t *o = vka_join_spv(w, nw, b, nb, &on, &in, &why);
        if (!o) { printf("refused: %s\n", why); return 1; }
        FILE *f = fopen(argv[2], "wb"); fwrite(o, 4, on, f); fclose(f); printf("%d rows, %d computed, first buffer needs %u bytes\n", in.rows, in.dyn, in.need[0]); free(o); free(w); return 0;
    }
    size_t on = 0; vka_join_info in; const char *why; const uint32_t a[1] = {1}, ab[2] = {1, 2}, none[1] = {7};
    module(0);
    uint32_t *o = vka_join_spv(M, mn, a, 1, &on, &in, &why);
    CHECK(o); if (!o) { printf("%s\n", why); return 1; }
    CHECK(in.rows == 2 && in.dyn == 1 && in.need[0] == 96 && in.need[1] == 0);
    CHECK(count(o, on, 120) == 2 && count(o, on, 130) == 1);          // the rows' base and the computed row's; one instance number
    CHECK(count(o, on, 169) == 2);                                    // the computed row kept inside, its value zero past the end
    int vb = 0, chains = 0; uint32_t ii = 15, bi = 0, loads_ii = 0;
    for (size_t i = 5; i < on; i += o[i] >> 16) { if (o[i] == (4u << 16 | 71) && o[i + 2] == 11 && o[i + 3] == 4425) bi = o[i + 1]; if (o[i] == (4u << 16 | 14 >> 0)) vb = 1; }
    for (size_t i = 5; i < on; i += o[i] >> 16) { if ((o[i] & 0xffff) == 61) loads_ii += o[i + 3] == ii; if ((o[i] & 0xffff) == 65) chains += o[i + 3] == 11; if ((o[i] & 0xffff) == 14) vb = o[i + 1] == 5348; }
    CHECK(bi && loads_ii == 1 && chains == 1 && vb);                  // only the table's row number reads InstanceIndex; B is read as it was
    if (argc == 2) { FILE *f = fopen(argv[1], "wb"); fwrite(o, 4, on, f); fclose(f); }
    // the result is itself in order: every instruction whole, the bound past every new id
    size_t i = 5; while (i < on && o[i] >> 16) i += o[i] >> 16;
    CHECK(i == on && o[3] > 64);
    free(o);
    o = vka_join_spv(M, mn, ab, 2, &on, &in, &why); CHECK(o && in.rows == 3 && in.need[1] == 64 && count(o, on, 120) == 3); free(o);
    CHECK(!vka_join_spv(M, mn, none, 1, &on, &in, &why) && why);
    CHECK(!vka_join_spv(M, mn - 3, a, 1, &on, &in, &why));
    module(1); CHECK(!vka_join_spv(M, mn, a, 1, &on, &in, &why) && strstr(why, "another way"));
    o = vka_join_spv(M, mn, ab + 1, 1, &on, &in, &why); CHECK(o); free(o);   // (the odd use is of the other buffer)
    printf(nbad ? "%d FAILED\n" : "t_android_join: ok\n", nbad); return nbad != 0;
}
