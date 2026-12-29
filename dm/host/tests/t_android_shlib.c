// The Android Vulkan replay's shader library reader and binding walker (dm/gfx/vk_android/vka_shlib.c, vka_bind.c), on the Mac: a library built here by hand (header checks,
// lookups, a raw and a zstd module, refusals), the walker against hand-made NVN state, and, when it is on this machine, the real Donkey Kong Bananza library: every entry's
// records walked, modules decompressed. The real library is game-derived and private: DM_VK_SHLIB=<path to dmsh_vk.lib> names it (the work folder's
// android-shaders/lib/v-<DMSH_VK_CHAIN>/dmsh_vk.lib); without it that part is skipped. DM_VK_SHLIB_ALL=1 decompresses every module (about 1.7 GB of SPIR-V) instead of a sample
#include "../../gfx/vk_android/vka_shlib.h"
#include "../../gfx/vk_android/vka_bind.h"
#include "../../gfx/nvn/dmsh_chain.h"
#include "../../gfx/nvn/dmsh_chain_vk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------- A library made here ----------
static const uint8_t ZMOD[] = {   // zstd -19 of 64 words: the SPIR-V header (0x07230203, 0x00010300, 0, 1, 0), then 3 i for i < 59
    0x28,0xb5,0x2f,0xfd,0x64,0x00,0x00,0xad,0x03,0x00,0x22,0x0f,0x1b,0x1c,0x50,0xdb,0x66,0x50,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,
    0xeb,0xbe,0xef,0xfb,0x09,0x52,0xcb,0x14,0xdf,0x5d,0xf7,0xdc,0x71,0xbf,0xdd,0xf6,0xda,0x69,0x9f,0x5d,0xf6,0xd8,0x61,0x7f,0xdd,0xf5,0xd6,0x59,0x5f,0x5d,0xf5,0xd4,0x51,0x3f,
    0xdd,0xf4,0xd2,0x49,0x1f,0x5d,0xf4,0xd0,0x41,0xff,0xdc,0xf3,0xce,0x39,0xdf,0x5c,0xf3,0xcc,0x31,0xbf,0xdc,0xf2,0xca,0x29,0x9f,0x5c,0xf2,0xc8,0x21,0x7f,0xdc,0xf1,0xc6,0x17,
    0x57,0x3c,0x71,0xc4,0x0f,0x37,0xbc,0x70,0xc2,0x07,0x0f,0xfc,0xeb,0xf5,0xbe,0x02,0x06,0xe0,0x0b,0x02,0x00,0x60,0xb1,0x05,0xb8,0x26,0xcc,0x02,0x7b};

typedef struct { uint8_t *p; size_t n; } img_t;
static void put_str(char f[16], const char *s) { memset(f, 0, 16); memcpy(f, s, strlen(s) < 16 ? strlen(s) : 16); }
static img_t make_lib(void) {
    enum { NE = 2, NB = 3, NM = 2 };
    size_t eo = 128, bo = eo + NE * 64, mo = bo + NB * 24, blo = (mo + NM * 16 + 15) & ~(size_t)15;
    size_t raw = 20, zo = 32, c1o = (zo + sizeof ZMOD + 15) & ~(size_t)15, blob = c1o + 16;
    img_t L = {calloc(1, blo + blob), blo + blob};
    dmsh_vk_header *h = (dmsh_vk_header *)L.p;
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION;
    put_str(h->chain, DMSH_CHAIN); put_str(h->vk_chain, DMSH_VK_CHAIN); put_str(h->game, "0100000000001000"); put_str(h->inputs, "test");
    h->entry_count = NE; h->entry_off = (uint32_t)eo; h->bind_count = NB; h->bind_off = (uint32_t)bo; h->mod_count = NM; h->mod_off = (uint32_t)mo; h->blob_off = blo; h->blob_size = blob;
    dmsh_vk_entry *e = (dmsh_vk_entry *)(L.p + eo);
    e[0] = (dmsh_vk_entry){.key = 0x0011223344556677ull, .stage = DMSH_VK_STAGE_VS, .mod_count = 1, .mod = 0, .bind = 0, .bind_count = 1, .vin_mask = 3, .flags = DMSH_VK_F_GL_DEPTH};
    e[1] = (dmsh_vk_entry){.key = 0xa011223344556677ull, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 1, .bind = 1, .bind_count = 2, .c1_off = (uint32_t)c1o, .c1_len = 16, .fout_mask = 1};
    dmsh_vk_bind *b = (dmsh_vk_bind *)(L.p + bo);
    b[0] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = 6, .binding = 0, .count = 1, .reg = 0, .soff = 0xFFFF};
    b[1] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 4 * 64, .count = 1, .reg = 1, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 1, .dim = 1, .soff = 0};
    b[2] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_C1, .desc = 6, .binding = 4 * 64 + 1, .count = 1, .reg = -1, .soff = 0xFFFF};
    dmsh_vk_module *m = (dmsh_vk_module *)(L.p + mo);
    m[0] = (dmsh_vk_module){.off = 0, .size = (uint32_t)raw, .stored = (uint32_t)raw, .codec = DMSH_VK_CODEC_RAW};
    m[1] = (dmsh_vk_module){.off = (uint32_t)zo, .size = 256, .stored = sizeof ZMOD, .codec = DMSH_VK_CODEC_ZSTD};
    uint32_t hdr[5] = {0x07230203u, 0x00010300u, 0, 1, 0}; memcpy(L.p + blo, hdr, sizeof hdr);
    memcpy(L.p + blo + zo, ZMOD, sizeof ZMOD);
    for (int i = 0; i < 16; i++) L.p[blo + c1o + i] = (uint8_t)(0x40 + i);
    return L;
}

static void test_made(void) {
    img_t I = make_lib(); vka_shlib L; char err[256];
    CHECK(vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, DMSH_VK_CHAIN, "0100000000001000", NULL, err, sizeof err), "made library refused: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, "000000000000", DMSH_VK_CHAIN, NULL, NULL, err, sizeof err) && strstr(err, "translator chain"), "chain mismatch: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, NULL, err, sizeof err) && strstr(err, "Vulkan chain"), "vk chain mismatch: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, DMSH_VK_CHAIN, "040074A01BF12000", NULL, err, sizeof err) && strstr(err, "game"), "game mismatch: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n - 1, NULL, NULL, NULL, NULL, err, sizeof err), "a cut file passed");
    // Another version is taken by the ABI its header records (an older library while the delta update runs), only with that exact ABI; one without the field never
    dmsh_vk_header *H = (dmsh_vk_header *)I.p;
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, DMSH_VK_ABI, err, sizeof err) && strstr(err, "ABI none"), "a library without abi taken by ABI: %s", err);
    memcpy(H->abi, DMSH_VK_ABI, sizeof H->abi);
    CHECK(vka_shlib_check(&L, I.p, I.n, "000000000000", "000000000000", "0100000000001000", DMSH_VK_ABI, err, sizeof err) && L.by_abi, "same ABI refused: %s", err);
    CHECK(vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, DMSH_VK_CHAIN, NULL, DMSH_VK_ABI, err, sizeof err) && !L.by_abi, "own version marked by_abi");
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, NULL, err, sizeof err), "another version taken without an ABI asked");
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, "0123456789ab", err, sizeof err) && strstr(err, "Vulkan chain"), "another ABI taken: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", "040074A01BF12000", DMSH_VK_ABI, err, sizeof err) && strstr(err, "game"), "same ABI, other game taken: %s", err);
    memcpy(H->abi, "674db0a4ff79", 12);
    CHECK(vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, "623c0a2f1e8a", err, sizeof err) && L.by_abi, "audited pre-mesh ABI refused: %s", err);
    dmsh_vk_entry *legacy_e=(dmsh_vk_entry *)(I.p+H->entry_off);
    legacy_e[0].flags |= DMSH_VK_F_MESH_FALLBACK;
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, "623c0a2f1e8a", err, sizeof err), "legacy ABI accepted mesh metadata");
    legacy_e[0].flags &= ~DMSH_VK_F_MESH_FALLBACK;
    dmsh_vk_module *legacy_m=(dmsh_vk_module *)(I.p+H->mod_off);
    legacy_m[0].variant=DMSH_VK_MOD_MESH_COMPUTE;
    CHECK(!vka_shlib_check(&L, I.p, I.n, DMSH_CHAIN, "000000000000", NULL, "623c0a2f1e8a", err, sizeof err), "legacy ABI accepted a new variant");
    legacy_m[0].variant=DMSH_VK_MOD_BASE;
    memset(H->abi, 0, sizeof H->abi);
    vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err);
    uint8_t md[8] = {0xa0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    const dmsh_vk_entry *fs = vka_shlib_find(&L, vka_shlib_key(md)), *vs = vka_shlib_find(&L, 0x0011223344556677ull);
    CHECK(fs && fs->stage == DMSH_VK_STAGE_FS && vs && vs->stage == DMSH_VK_STAGE_VS, "lookup");
    CHECK(!vka_shlib_find(&L, 0x0011223344556676ull) && !vka_shlib_find(&L, 0xffffffffffffffffull) && !vka_shlib_find(&L, 0), "lookup of absent keys");
    size_t nb = 0; uint32_t *w = vka_shlib_spirv(&L, vka_shlib_module(&L, vs, DMSH_VK_MOD_BASE), &nb, err, sizeof err);
    CHECK(w && nb == 20 && w[0] == 0x07230203u, "raw module: %s", err); free(w);
    w = vka_shlib_spirv(&L, vka_shlib_module(&L, fs, DMSH_VK_MOD_BASE), &nb, err, sizeof err);
    CHECK(w && nb == 256 && w[0] == 0x07230203u && w[5] == 0 && w[63] == 3 * 58, "zstd module: %s", err); free(w);
    CHECK(!vka_shlib_module(&L, fs, 1), "variant 1 does not exist");
    const uint8_t *c1 = vka_shlib_c1(&L, fs); CHECK(c1 && c1[0] == 0x40 && c1[15] == 0x4f, "c1 bytes");
    // A zstd module whose recorded size is wrong is refused, not overrun
    dmsh_vk_module bad = *vka_shlib_module(&L, fs, 0); bad.size = 128;
    w = vka_shlib_spirv(&L, &bad, &nb, err, sizeof err); CHECK(!w, "a short destination was accepted"); free(w);
    // Out-of-order entries are refused
    dmsh_vk_entry *e = (dmsh_vk_entry *)(I.p + 128); uint64_t k = e[0].key; e[0].key = e[1].key + 1;
    CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err) && strstr(err, "order"), "order: %s", err);
    e[0].key = k;
    // NVN2 task and mesh entries (stages 6 and 7) are accepted; a stage past them is refused
    e[0].stage = DMSH_VK_STAGE_TS; CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err), "task entry refused: %s", err);
    e[0].stage = DMSH_VK_STAGE_MS; CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err), "mesh entry refused: %s", err);
    e[0].stage = DMSH_VK_STAGE_MS + 1; CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err) && strstr(err, "stage"), "stage 8 accepted: %s", err);
    e[0].stage = DMSH_VK_STAGE_VS;
    // Offsets past 4 GiB (Pokemon Pokopia's 9.8 GB blob) take their high bits from c1_off_hi / off_hi; in this small file they point past the blob and are refused
    dmsh_vk_module *mm = (dmsh_vk_module *)(I.p + 128 + 2 * 64 + 3 * 24);
    mm[1].off_hi = 1;
    CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err) && strstr(err, "past the blob"), "module high offset bits ignored: %s", err);
    CHECK(vka_shlib_mod_off(&mm[1]) == (1ull << 32 | mm[1].off), "module offset %llx", (unsigned long long)vka_shlib_mod_off(&mm[1]));
    mm[1].off_hi = 0;
    e[1].c1_off_hi = 2;
    CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err) && strstr(err, "c1 bytes past the blob"), "c1 high offset bits ignored: %s", err);
    CHECK(vka_shlib_c1_off(&e[1]) == (2ull << 32 | e[1].c1_off), "c1 offset %llx", (unsigned long long)vka_shlib_c1_off(&e[1]));
    e[1].c1_off_hi = 0;
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err), "library refused after the high bits were cleared: %s", err);
    free(I.p);
}

// ---------- The walker ----------
static uint8_t g_mem[4096];   // "guest memory" at address 0x10000 for the read callback
static int rd(void *ctx, uint64_t a, void *out, size_t n) { (void)ctx; if (a < 0x10000 || a + n > 0x10000 + sizeof g_mem) return 0; memcpy(out, g_mem + (a - 0x10000), n); return 1; }
static int slot0_known(int id) { return id == 300; }   // (the pool slot 0 case: a texture registered at host ID 300 only)

static void test_walk(void) {
    static vka_bstate s; memset(&s, 0, sizeof s);
    s.ubo[1][0] = (vka_range){0x10000, 256}; s.ubo[1][2] = (vka_range){0x10100, 64};
    s.ssbo[1][3] = (vka_range){0x20040, 128}; s.ssbo[1][4] = (vka_range){0x20010, 16};
    s.tex[1][1] = 7 | 3u << 20; s.tex[1][DMSH_SEPTEX_SLOT0 + 2] = 9; s.samp[1][5] = 11u << 20; s.img[1][2] = 13;
    s.tex_base = 100; s.samp_base = 200; s.base_instance = 61; s.samples = 4;
    uint32_t h = 5 | 6u << 20; memcpy(g_mem + 0x10, &h, 4);   // a handle in uniform slot 0 at byte 0x10
    uint64_t sa = 0x30000; memcpy(g_mem + 0x20, &sa, 8);
    dmsh_vk_bind b[] = {
        {.kind = DMSH_VK_KIND_CBUF, .desc = 6, .binding = 256, .count = 1, .reg = 2, .soff = 0xFFFF},
        {.kind = DMSH_VK_KIND_CBUF, .desc = 6, .binding = 257, .count = 1, .reg = 9, .soff = 0xFFFF},   // not bound
        {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 258, .count = 1, .reg = 1, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 1, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 259, .count = 1, .reg = DMSH_SEPTEX_SLOT0 + 2, .skind = DMSH_VK_KIND_SAMP, .sreg = 5, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 260, .count = 1, .reg = 0, .off = 0x10, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 0x10, .dim = 1},
        {.kind = DMSH_VK_KIND_SBUF, .desc = 7, .binding = 261, .count = 1, .reg = 3, .flags = DMSH_VK_BF_RW},
        {.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .binding = 262, .count = 1, .reg = 0, .off = 0x20},
        {.kind = DMSH_VK_KIND_IMG, .desc = 3, .binding = 263, .count = 1, .reg = 2, .flags = DMSH_VK_BF_RW},
        {.kind = DMSH_VK_KIND_DRVCB, .desc = 6, .binding = 264, .count = 1, .reg = 0},
        {.kind = DMSH_VK_KIND_TEX_C2A, .desc = 1, .binding = 265, .count = 3, .off = DMSH_C2_TEX, .skind = DMSH_VK_KIND_SAMP_C2A, .soff = DMSH_C2_SAMP + 8 * 5, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX_POOL, .desc = 2, .binding = 0, .set = 1},
        {.kind = DMSH_VK_KIND_SUPPORT, .desc = 6, .binding = 266, .count = 1, .reg = -1},
    };
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_FS, .bind_count = sizeof b / sizeof *b};
    vka_res r[32]; char why[200] = ""; int pool = 0;
    int n = vka_walk(&s, 1, &e, b, 0, 64, rd, NULL, r, 32, &pool, why, sizeof why);
    CHECK(n == 13, "walk: %d results (%s)", n, why);
    if (n == 13) {
        CHECK(r[0].what == VKA_R_BUF && r[0].addr == 0x10100 && r[0].size == 64 && r[0].binding == 256, "cbuf 2");
        CHECK(r[1].what == VKA_R_NULL, "unbound cbuf reads null");
        CHECK(r[2].what == VKA_R_TEX && r[2].tid == 7 && r[2].sid == 3, "combined slot 1: %d/%d", r[2].tid, r[2].sid);
        CHECK(r[3].what == VKA_R_TEX && r[3].tid == 9 && r[3].sid == 11, "separate texture 2 + sampler 5: %d/%d", r[3].tid, r[3].sid);
        CHECK(r[4].what == VKA_R_TEX && r[4].tid == 105 && r[4].sid == 206, "handle in a uniform buffer takes the pool bases: %d/%d", r[4].tid, r[4].sid);
        CHECK(r[5].what == VKA_R_BUF && r[5].addr == 0x20040 && r[5].size == 128, "storage buffer");
        CHECK(r[6].what == VKA_R_BUF && r[6].addr == 0x30000 && r[6].size == 0, "storage buffer address from a uniform buffer");
        CHECK(r[7].what == VKA_R_IMG && r[7].tid == 13, "image slot 2");
        CHECK(r[8].what == VKA_R_DRV && r[8].bank == 0, "c0");
        CHECK(r[9].what == VKA_R_NULL && r[10].what == VKA_R_TEX && r[10].tid == 7 && r[10].sid == (3 | 11) && r[10].elem == 1 && r[11].what == VKA_R_NULL,
              "c2 array: %d %d/%d %d", r[9].what, r[10].tid, r[10].sid, r[11].what);
        CHECK(r[12].what == VKA_R_SUPPORT, "support");
        CHECK(pool, "a pool record marks the draw as using set 1");
    }
    // An image whose handle the game keeps in its uniform buffer (DMSH_VK_KIND_IMG_UBO; Unreal Engine 5 on the Switch 2, Yoshi's compute shaders: c[3]): a storage image of
    // the handle's texture ID with the pool base, as tex_ubo's; a zero handle binds nothing (Banana Native ebb5dd96)
    {
        uint32_t ih = 17 | 4u << 20; memcpy(g_mem + 0x88, &ih, 4);
        static vka_bstate cs; memcpy(&cs, &s, sizeof cs); cs.ubo[5][0] = (vka_range){0x10000, 256};
        dmsh_vk_bind ib[] = {{.kind = DMSH_VK_KIND_IMG_UBO, .desc = 3, .binding = 8, .count = 1, .reg = 0, .off = 0x88, .flags = DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC, .dim = 2},
                             {.kind = DMSH_VK_KIND_IMG_UBO, .desc = 3, .binding = 9, .count = 1, .reg = 0, .off = 0x8c, .flags = DMSH_VK_BF_RW, .dim = 2}};
        dmsh_vk_entry ei = {.stage = DMSH_VK_STAGE_CS, .bind_count = 2};
        int ni = vka_walk(&cs, 5, &ei, ib, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(ni == 2 && r[0].what == VKA_R_IMG && r[0].tid == 117 && (r[0].flags & DMSH_VK_BF_ATOMIC) && r[1].what == VKA_R_NULL,
              "image handle in a uniform buffer: %d, what %d tid %d, then %d (%s)", ni, ni > 0 ? r[0].what : -1, ni > 0 ? r[0].tid : -1, ni > 1 ? r[1].what : -1, why);
    }
    // A storage buffer address in an NVN2 push / stage constant root table (c[25]: sbuf_ubo reg 22), as Resident Evil Requiem's SDF compute shaders keep it
    // (80d9e67517c9dc1f: its work counter at c[25] + 64): read from the replay's push bytes, compute's for stage 5 and the graphics stages' otherwise; it bound
    // nothing before (every reg past 15 read as 0), a null descriptor whose atomics never counted, and the dispatch never ended
    {
        static vka_bstate ps; memset(&ps, 0, sizeof ps);
        uint64_t ca = 0x4a0001040ull, ga = 0x4b0000080ull, cb = 0x4c0000000ull;
        memcpy(ps.push[1][1] + 64, &ca, 8); memcpy(ps.push[1][1] + 48, &cb, 8); memcpy(ps.push[0][1] + 64, &ga, 8);
        dmsh_vk_bind pb[] = {{.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .binding = 4, .count = 1, .reg = 22, .off = 64, .flags = DMSH_VK_BF_RW},
                             {.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .binding = 5, .count = 1, .reg = 22, .off = 48},
                             {.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .binding = 6, .count = 1, .reg = 22, .off = 96},
                             {.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .binding = 7, .count = 1, .reg = 22, .off = DMSH_PUSH_SIZE - 4}};
        dmsh_vk_entry pe = {.stage = DMSH_VK_STAGE_CS, .bind_count = 4};
        int pn = vka_walk(&ps, 5, &pe, pb, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(pn == 4 && r[0].what == VKA_R_BUF && r[0].addr == (ca & ~(uint64_t)(DMSH_VK_SSBO_ALIGN - 1)) && r[1].what == VKA_R_BUF && r[1].addr == cb
              && r[2].what == VKA_R_NULL && r[3].what == VKA_R_NULL,
              "storage buffer address in push root table c[25]: %d, %d %#llx, %d %#llx, %d, %d (%s)", pn, pn > 0 ? r[0].what : -1, pn > 0 ? (unsigned long long)r[0].addr : 0ull,
              pn > 1 ? r[1].what : -1, pn > 1 ? (unsigned long long)r[1].addr : 0ull, pn > 2 ? r[2].what : -1, pn > 3 ? r[3].what : -1, why);
        dmsh_vk_entry pf = {.stage = DMSH_VK_STAGE_FS, .bind_count = 1};
        pn = vka_walk(&ps, 1, &pf, pb, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(pn == 1 && r[0].what == VKA_R_BUF && r[0].addr == ga, "the graphics stages' push table: %d %#llx (%s)", pn, pn > 0 ? (unsigned long long)r[0].addr : 0ull, why);
    }
    {   // Sampler ID 0 in a handle that is not empty: pool slot 0, NVN's reserved sampler (VKA_SAMP_ZERO); an empty handle stays unbound (upstream nxnative 8e06d235)
        static vka_bstate z; memset(&z, 0, sizeof z);
        z.ubo[1][0] = (vka_range){0x10000, 256}; z.tex[1][3] = 8; z.samp_base = 200;
        uint32_t zh = 5; memcpy(g_mem + 0x30, &zh, 4);   // a handle in uniform slot 0 at byte 0x30 with texture 5 and no sampler bits
        dmsh_vk_bind zb[] = {
            {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 258, .count = 1, .reg = 3, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 3, .dim = 1},
            {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 259, .count = 1, .reg = 4, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 4, .dim = 1},
            {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 260, .count = 1, .reg = 0, .off = 0x30, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 0x30, .dim = 1},
            {.kind = DMSH_VK_KIND_SAMP_ID, .desc = 0, .binding = 261, .count = 1, .reg = 0, .dim = 1},
        };
        dmsh_vk_entry ze = {.stage = DMSH_VK_STAGE_FS, .bind_count = sizeof zb / sizeof *zb};
        vka_res zr[8]; char zwhy[200] = "";
        int zn = vka_walk(&z, 1, &ze, zb, 0, 64, rd, NULL, zr, 8, NULL, zwhy, sizeof zwhy);
        CHECK(zn == 4, "reserved sampler walk: %d results (%s)", zn, zwhy);
        if (zn == 4) {
            CHECK(zr[0].what == VKA_R_TEX && zr[0].tid == 8 && zr[0].sid == VKA_SAMP_ZERO, "texture 8 with sampler ID 0 takes the reserved sampler: %d/%d", zr[0].tid, zr[0].sid);
            CHECK(zr[1].what == VKA_R_NULL, "an empty combined handle stays unbound");
            CHECK(zr[2].what == VKA_R_TEX && zr[2].tid == 5 && zr[2].sid == VKA_SAMP_ZERO, "a uniform handle with sampler ID 0 takes the reserved sampler, not the pool base: %d/%d", zr[2].tid, zr[2].sid);
            CHECK(zr[3].what == VKA_R_TEX && zr[3].sid == VKA_SAMP_ZERO, "a shader's constant sampler ID 0 is the reserved sampler: %d", zr[3].sid);
        }
    }
    {   // Texture ID 0 in a handle that is not empty: the bound pool's slot 0 when a texture is registered there (upstream nxnative 9f0aa5475f), only for a pool past the
        // first (base above 0: ID 0 of the replay's table is "none"); an empty handle, HANDLE_NONE and an unregistered slot 0 stay unbound
        static vka_bstate p; memset(&p, 0, sizeof p);
        p.ubo[1][0] = (vka_range){0x10000, 256}; p.tex_base = 300; p.tex_known = slot0_known;
        p.tex[1][1] = 2u << 20;          // a bound handle of slot 0 with sampler 2 (bind_handles left the 0 without the base)
        p.tex[1][2] = 0xffffffffu;       // HANDLE_NONE
        p.tex[1][3] = 0;                 // empty
        uint32_t ph = 3u << 20; memcpy(g_mem + 0x40, &ph, 4);   // a uniform handle of slot 0 with sampler 3
        uint32_t pn = 0xffffffffu; memcpy(g_mem + 0x44, &pn, 4);
        dmsh_vk_bind pb[] = {
            {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 1, .count = 1, .reg = 1, .dim = 1},
            {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 2, .count = 1, .reg = 2, .dim = 1},
            {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 3, .count = 1, .reg = 3, .dim = 1},
            {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 4, .count = 1, .reg = 0, .off = 0x40, .dim = 1},
            {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 5, .count = 1, .reg = 0, .off = 0x44, .dim = 1},
        };
        dmsh_vk_entry pe = {.stage = DMSH_VK_STAGE_FS, .bind_count = sizeof pb / sizeof *pb};
        vka_res pr[8]; char pwhy[200] = "";
        int pn_ = vka_walk(&p, 1, &pe, pb, 0, 64, rd, NULL, pr, 8, NULL, pwhy, sizeof pwhy);
        CHECK(pn_ == 5 && pr[0].what == VKA_R_TEX && pr[0].tid == 300 && pr[1].what == VKA_R_NULL && pr[2].what == VKA_R_NULL && pr[3].what == VKA_R_TEX && pr[3].tid == 300
              && pr[4].what == VKA_R_NULL, "slot 0 of a second pool: %d, %d/%d %d %d %d/%d %d (%s)", pn_, pr[0].what, pr[0].tid, pr[1].what, pr[2].what, pr[3].what, pr[3].tid, pr[4].what, pwhy);
        p.tex_base = 400;   // nothing registered at its slot 0
        pn_ = vka_walk(&p, 1, &pe, pb, 0, 64, rd, NULL, pr, 8, NULL, pwhy, sizeof pwhy);
        CHECK(pn_ == 5 && pr[0].what == VKA_R_NULL && pr[3].what == VKA_R_NULL, "an unregistered slot 0 stays unbound: %d %d", pr[0].what, pr[3].what);
        p.tex_base = 0;     // the first pool: ID 0 is "none" (open)
        pn_ = vka_walk(&p, 1, &pe, pb, 0, 64, rd, NULL, pr, 8, NULL, pwhy, sizeof pwhy);
        CHECK(pn_ == 5 && pr[0].what == VKA_R_NULL && pr[3].what == VKA_R_NULL, "the first pool's slot 0: none (%d %d)", pr[0].what, pr[3].what);
        p.tex_base = 300; p.tex_known = NULL;
        pn_ = vka_walk(&p, 1, &pe, pb, 0, 64, rd, NULL, pr, 8, NULL, pwhy, sizeof pwhy);
        CHECK(pn_ == 5 && pr[0].what == VKA_R_NULL && pr[3].what == VKA_R_NULL, "no registration known: none (%d %d)", pr[0].what, pr[3].what);
    }
    {   // A texture and its sampler in two words of a uniform buffer (TEX_UBO + SAMP_UBO at another word): the shader ORs a separate texture handle and a separate sampler
        // handle in either order, so each ID comes from its own word, or from the other word when its own has none (vka_bind.c ubo_pair_ids; FINAL FANTASY VII REBIRTH's
        // tonemap 971bb236477c35ae: the sampler word at byte 64 is the "texture" word of its three interface layers, which read as unbound, a black frame)
        static vka_bstate q; memset(&q, 0, sizeof q);
        q.ubo[1][0] = (vka_range){0x10200, 256}; q.ubo[1][2] = (vka_range){0x10300, 64}; q.tex_base = 100; q.samp_base = 200;
        const uint32_t T = 7, S = 9u << 20, NONE = 0xffffffffu;
        vka_res qr[4]; char qwhy[200] = ""; dmsh_vk_entry qe = {.stage = DMSH_VK_STAGE_FS, .bind_count = 1};
        #define PAIR(w0, w1, sreg_, soff_) do { uint32_t a_ = (w0), b_ = (w1); memset(g_mem + 0x200, 0, 0x140); memcpy(g_mem + 0x200 + 8, &a_, 4); \
            memcpy(g_mem + ((sreg_) == 2 ? 0x300 : 0x200) + (soff_), &b_, 4); \
            dmsh_vk_bind pb_ = {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 300, .count = 1, .reg = 0, .off = 8, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = (sreg_), .soff = (soff_), .dim = 1}; \
            qr[0] = (vka_res){0}; int n_ = vka_walk(&q, 1, &qe, &pb_, 0, 64, rd, NULL, qr, 4, NULL, qwhy, sizeof qwhy); CHECK(n_ == 1, "pair walk: %d (%s)", n_, qwhy); } while (0)
        PAIR(T, S, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == 209, "pair, texture word first: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(S, T, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == 209, "pair, sampler word first: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(0, T, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == VKA_SAMP_ZERO, "pair, empty word first: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(T, 0, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == 0, "pair, empty sampler word: as before: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(S, 0, 0, 64); CHECK(qr[0].what == VKA_R_NULL, "pair, a sampler and nothing: no texture: %d %d", qr[0].what, qr[0].tid);
        PAIR(NONE, T, 0, 64); CHECK(qr[0].what == VKA_R_NULL, "pair, all ones first: none: %d %d", qr[0].what, qr[0].tid);
        PAIR(T, NONE, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == 0, "pair, all ones as the sampler word: as before: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(S, NONE, 0, 64); CHECK(qr[0].what == VKA_R_NULL, "pair, a sampler and all ones: none: %d %d", qr[0].what, qr[0].tid);
        PAIR(5 | 6u << 20, 8 | 2u << 20, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 105 && qr[0].sid == 202, "pair of combined handles: each word its own field, as before: %d/%d", qr[0].tid, qr[0].sid);
        PAIR(0, 8 | 2u << 20, 0, 64); CHECK(qr[0].what == VKA_R_NULL, "masked pair, no texture and a combined handle as the sampler word: no texture, as before: %d %d", qr[0].what, qr[0].tid);
        PAIR(5 | 6u << 20, 0, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 105 && qr[0].sid == 0, "masked pair, a combined handle and an empty sampler word: no sampler, as before: %d/%d", qr[0].tid, qr[0].sid);
        PAIR(5 | 6u << 20, 7, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 105 && qr[0].sid == VKA_SAMP_ZERO, "masked pair, a combined handle and a texture handle: the reserved sampler, as before: %d/%d", qr[0].tid, qr[0].sid);
        PAIR(S, 8 | 2u << 20, 0, 64); CHECK(qr[0].what == VKA_R_NULL, "a sampler handle and a combined handle: no texture, as before: %d %d", qr[0].what, qr[0].tid);
        PAIR(S, T, 2, 16); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == 209, "pair across two uniform slots, sampler word first: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(S, T, 2, 64); CHECK(qr[0].what == VKA_R_NULL, "pair whose other word lies past the bound size: none: %d %d", qr[0].what, qr[0].tid);
        q.tex_base = 300; q.tex_known = slot0_known;   // a pool past the first with a texture at its slot 0: the other word's ID wins over slot 0
        PAIR(S, T, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 307 && qr[0].sid == 209, "pair, sampler word first, slot 0 registered: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        PAIR(S, 0, 0, 64); CHECK(qr[0].what == VKA_R_TEX && qr[0].tid == 300 && qr[0].sid == 209, "pair, a sampler and nothing, slot 0 registered: slot 0, and the sampler: %d %d/%d", qr[0].what, qr[0].tid, qr[0].sid);
        q.tex_base = 100; q.tex_known = NULL;
        {   // the tonemap's layout: one sampler word at byte 64, texture words at 8 and 32; records (8, 64) and (64, 32)
            memset(g_mem + 0x200, 0, 0x140); uint32_t t1 = 7, t2 = 12, sw = 9u << 20; memcpy(g_mem + 0x208, &t1, 4); memcpy(g_mem + 0x220, &t2, 4); memcpy(g_mem + 0x240, &sw, 4);
            dmsh_vk_bind tb[] = {
                {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 300, .count = 1, .reg = 0, .off = 8, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 64, .dim = 1},
                {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 301, .count = 1, .reg = 0, .off = 64, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 32, .dim = 1},
                {.kind = DMSH_VK_KIND_SAMP_UBO, .desc = 0, .binding = 302, .count = 1, .reg = 0, .off = 8},                              // a sampler on its own at a texture word: not a pair
                {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 303, .count = 1, .reg = 0, .off = 64, .skind = DMSH_VK_KIND_SAMP_ID, .sreg = 4, .dim = 1},   // a constant sampler: not a pair
            };
            dmsh_vk_entry te = {.stage = DMSH_VK_STAGE_FS, .bind_count = 4};
            int tn = vka_walk(&q, 1, &te, tb, 0, 64, rd, NULL, qr, 4, NULL, qwhy, sizeof qwhy);
            CHECK(tn == 4 && qr[0].what == VKA_R_TEX && qr[0].tid == 107 && qr[0].sid == 209 && qr[1].what == VKA_R_TEX && qr[1].tid == 112 && qr[1].sid == 209,
                  "one sampler word shared by pairs in both orders: %d, %d/%d %d/%d (%s)", tn, qr[0].tid, qr[0].sid, qr[1].tid, qr[1].sid, qwhy);
            CHECK(tn == 4 && qr[2].what == VKA_R_TEX && qr[2].tid == 0 && qr[2].sid == VKA_SAMP_ZERO, "a sampler on its own reads its own word only: %d %d/%d", qr[2].what, qr[2].tid, qr[2].sid);
            CHECK(tn == 4 && qr[3].what == VKA_R_NULL, "a texture word with a constant sampler reads its own word only: %d %d", qr[3].what, qr[3].tid);
        }
        #undef PAIR
    }
    // A storage buffer off the device's alignment is refused (SHADERS.md open problem 2)
    dmsh_vk_bind un = {.kind = DMSH_VK_KIND_SBUF, .desc = 7, .binding = 256, .count = 1, .reg = 4};
    dmsh_vk_entry e1 = {.stage = DMSH_VK_STAGE_FS, .bind_count = 1};
    n = vka_walk(&s, 1, &e1, &un, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == VKA_WALK_REFUSE && strstr(why, "aligned"), "unaligned storage buffer, library without ssbo_align: %d %s", n, why);
    n = vka_walk(&s, 1, &e1, &un, 0, 16, rd, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].addr == 0x20010, "the same buffer on a 16-byte device");
    n = vka_walk(&s, 1, &e1, &un, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why);   // a library built with ssbo_align: bound rounded down, the range grown
    CHECK(n == 1 && r[0].addr == 0x20000 && r[0].size == 32, "storage buffer rounded down to ssbo_align: %#llx +%llu", (unsigned long long)r[0].addr, (unsigned long long)r[0].size);
    // Shared memory past the device's limit (DMSH_VK_KIND_SHARED_SPILL): the record's slice bytes come back as the size; a record without them is refused
    dmsh_vk_bind sp = {.kind = DMSH_VK_KIND_SHARED_SPILL, .desc = 7, .binding = 3, .count = 1, .flags = DMSH_VK_BF_RW, .reg = -1, .bytes = 49152};
    dmsh_vk_entry ec = {.stage = DMSH_VK_STAGE_CS, .bind_count = 1, .shared = 0};
    n = vka_walk(&s, 5, &ec, &sp, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].what == VKA_R_SHARED_SPILL && r[0].size == 49152 && r[0].binding == 3, "shared memory spill: %d what %d size %llu (%s)", n, n > 0 ? r[0].what : -1, n > 0 ? (unsigned long long)r[0].size : 0ull, why);
    sp.bytes = 0;
    CHECK(vka_walk(&s, 5, &ec, &sp, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why) == VKA_WALK_REFUSE, "shared memory spill without slice bytes refused");
    dmsh_vk_bind unk = {.kind = DMSH_VK_KIND_UNKNOWN, .binding = 256};
    CHECK(vka_walk(&s, 1, &e1, &unk, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why) == VKA_WALK_REFUSE, "unknown kind refused");

    // Driver segments
    static uint8_t d[DMSH_DRV_SIZE];
    vka_drv_fill(&s, 1, 0, 0, d);
    uint64_t a; uint32_t sz, bi; float ps;
    memcpy(&a, d + DMSH_C0_SSBO_PS + 16 * 3, 8); memcpy(&sz, d + DMSH_C0_SSBO_PS + 16 * 3 + 8, 4); CHECK(a == 0x20040 && sz == 128, "c0 pixel storage table");
    memcpy(&bi, d + DMSH_C0_BASE_INSTANCE, 4); memcpy(&ps, d + DMSH_C0_POINT_SIZE, 4); CHECK(bi == 61 && ps == 2047.0f, "c0 base instance / point size");
    CHECK(d[DMSH_C0_SAMPLE_TABLE] == 0x26 && d[DMSH_C0_SAMPLE_TABLE + 3] == 0xEA, "4-sample table");
    s.ubo[5][7] = (vka_range){0xabc00, 144}; s.dispatch[0] = 3; s.dispatch[1] = 4; s.dispatch[2] = 5;
    vka_drv_fill(&s, 5, 0, 0, d);
    memcpy(&a, d + DMSH_C0_CS_UBO + 16 * 7, 8); uint32_t dz; memcpy(&dz, d + DMSH_C0_DISPATCH + 8, 4); CHECK(a == 0xabc00 && dz == 5, "c0 compute tables");
    static const uint8_t zero12[12]; CHECK(!memcmp(d + DMSH_C0_DISPATCH_NVN2, zero12, 12), "NVN1 compute: c0 + 4..0xF stay 0");
    s.nvn2 = 1; vka_drv_fill(&s, 5, 0, 0, d);
    uint32_t g[3], g200[3], c00; memcpy(g, d + DMSH_C0_DISPATCH_NVN2, 12); memcpy(g200, d + DMSH_C0_DISPATCH, 12); memcpy(&c00, d, 4);
    CHECK(g[0] == 3 && g[1] == 4 && g[2] == 5 && g200[0] == 3 && g200[2] == 5 && c00 == 0, "NVN2 compute: counts at c0 + 4 and 0x200, c0 + 0 stays 0: %u,%u,%u", g[0], g[1], g[2]);
    vka_drv_fill(&s, 1, 0, 0, d); memcpy(g, d + DMSH_C0_DISPATCH_NVN2, 12); CHECK(!memcmp(g, zero12, 12), "NVN2 pixel stage: no counts at c0 + 4");
    s.nvn2 = 0;
    vka_drv_fill(&s, 1, 2, 0, d);
    uint32_t w; memcpy(&w, d + DMSH_C2_TEX + 8, 4); CHECK(w == (7 | 3u << 20), "c2 combined slot 1");
    memcpy(&w, d + DMSH_C2_IMG + 16, 4); CHECK(w == 13, "c2 image slot 2");
    memcpy(&w, d + DMSH_C2_SAMP + 40, 4); CHECK(w == 11u << 20, "c2 sampler slot 5");
    s.tex[1][1] = 107 | 203u << 20;
    vka_drv_fill(&s, 1, 2, 1, d); memcpy(&w, d + DMSH_C2_TEX + 8, 4); CHECK(w == (7 | 3u << 20), "c2 of a pool reader holds the game's own IDs: %#x", w);
    s.push[0][0][4] = 0x5a; vka_drv_fill(&s, 0, DMSH_PUSH_BANK, 0, d); CHECK(d[4] == 0x5a && vka_drv_size(DMSH_PUSH_BANK) == DMSH_PUSH_SIZE, "push block slot 0");
    s.push[0][3][8] = 0xa7; vka_drv_fill(&s, 0, DMSH_PUSH_BANK + 3, 0, d); CHECK(d[8] == 0xa7 && d[4] == 0 && vka_drv_size(DMSH_PUSH_BANK + 3) == DMSH_PUSH_SIZE, "push block graphics slot 3");
    s.push[1][7][12] = 0x3c; vka_drv_fill(&s, 5, DMSH_PUSH_BANK + 7, 0, d); CHECK(d[12] == 0x3c && d[8] == 0 && vka_drv_size(DMSH_PUSH_BANK + 7) == DMSH_PUSH_SIZE, "push block compute slot 7");
    static uint8_t sup[65536]; vka_support_fill(sup, sizeof sup); float one; memcpy(&one, sup + 192 + 16 * 72, 4); CHECK(one == 1.0f && sup[0] == 0, "support buffer");
    CHECK(vka_vk_stage(1) == DMSH_VK_STAGE_FS && vka_vk_stage(2) == DMSH_VK_STAGE_GS && vka_nvn_stage(DMSH_VK_STAGE_TCS) == 3 && vka_nvn_stage(vka_vk_stage(4)) == 4, "stage maps");
    CHECK(vka_vk_stage(6) == DMSH_VK_STAGE_TS && vka_vk_stage(7) == DMSH_VK_STAGE_MS && vka_nvn_stage(DMSH_VK_STAGE_TS) == 6 && vka_nvn_stage(DMSH_VK_STAGE_MS) == 7
          && vka_vk_stage(8) == -1 && vka_nvn_stage(8) == -1 && VKA_NSTAGE == 8, "task / mesh stage maps");
    for (int st = 0; st < VKA_NSTAGE; st++) CHECK(vka_nvn_stage(vka_vk_stage(st)) == st, "stage map round trip %d", st);
    // NVN2 task and mesh stages: their storage buffer tables at c0 0x670 and 0x770 (the task table's last row ends where the mesh table starts), the graphics words beside them
    for (int r = 0; r < 16; r++) { s.ssbo[6][r] = (vka_range){0x60000 + 0x100 * (uint64_t)r, 0x40 + (uint64_t)r}; s.ssbo[7][r] = (vka_range){0x70000 + 0x100 * (uint64_t)r, 0x80 + (uint64_t)r}; }
    vka_drv_fill(&s, 6, 0, 0, d);
    memcpy(&a, d + DMSH_C0_SSBO_TS + 16 * 15, 8); memcpy(&sz, d + DMSH_C0_SSBO_TS + 16 * 15 + 8, 4); CHECK(a == 0x60f00 && sz == 0x4f, "c0 task storage table: %#llx %u", (unsigned long long)a, sz);
    memcpy(&a, d + DMSH_C0_SSBO_MS, 8); memcpy(&bi, d + DMSH_C0_BASE_INSTANCE, 4); CHECK(a == 0 && bi == 61, "task stage: no mesh table, base instance");
    vka_drv_fill(&s, 7, 0, 0, d);
    memcpy(&a, d + DMSH_C0_SSBO_MS + 16 * 2, 8); memcpy(&sz, d + DMSH_C0_SSBO_MS + 16 * 2 + 8, 4); CHECK(a == 0x70200 && sz == 0x82, "c0 mesh storage table");
    memcpy(&a, d + DMSH_C0_SSBO_TS, 8); CHECK(a == 0, "mesh stage: no task table");
    // A 3D mesh draw's first-dimension count: the mesh stage's c0 + 0x8e0 only, outside both storage tables, 0 for every other draw
    memcpy(&w, d + VKA_C0_MESH_GROUPS_X, 4); CHECK(w == 0, "mesh stage of a draw that is not 3D: no count: %#x", w);
    s.mesh_x = 37; vka_drv_fill(&s, 7, 0, 0, d); memcpy(&w, d + VKA_C0_MESH_GROUPS_X, 4); CHECK(w == 37, "3D mesh draw: the first dimension's count at c0 + 0x8e0: %u", w);
    memcpy(&a, d + DMSH_C0_SSBO_MS + 16 * 15, 8); CHECK(a == 0x70f00, "the count leaves the mesh storage table as it was");
    s.mesh_x = 0xffffffffu; vka_drv_fill(&s, 7, 0, 0, d); memcpy(&w, d + VKA_C0_MESH_GROUPS_X, 4); CHECK(w == 0xffffffffu, "indirect 3D mesh draw: all ones");
    for (int st = 0; st < 7; st++) { vka_drv_fill(&s, st, 0, 0, d); memcpy(&w, d + VKA_C0_MESH_GROUPS_X, 4); CHECK(w == 0, "stage %d: no mesh count: %#x", st, w); }
    CHECK(VKA_C0_MESH_GROUPS_X >= DMSH_C0_SSBO_MS + 16 * DMSH_C0_SSBO_SLOTS && VKA_C0_MESH_GROUPS_X + 4 <= DMSH_DRV_SIZE, "the count's word inside the segment, past the mesh table");
    s.mesh_x = 0; vka_drv_fill(&s, 7, 0, 0, d);
    CHECK(DMSH_C0_SSBO_TS + 16 * DMSH_C0_SSBO_SLOTS <= DMSH_C0_SSBO_MS && DMSH_C0_SSBO_MS + 16 * DMSH_C0_SSBO_SLOTS <= DMSH_DRV_SIZE, "task / mesh tables inside the segment");
    CHECK(vka_walk(&s, 7, &e1, &un, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why) == 1, "walk of a mesh-stage shader");
    CHECK(vka_walk(&s, 8, &e1, &un, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why) == VKA_WALK_REFUSE, "NVN stage 8 refused");
}

// ---------- The real library ----------
static int rd_zero(void *ctx, uint64_t a, void *out, size_t n) { (void)ctx; (void)a; memset(out, 0, n); return 1; }
static void test_real(void) {
    const char *p = getenv("DM_VK_SHLIB");
    if (!p || access(p, R_OK)) { printf("t_android_shlib: no real library (DM_VK_SHLIB=%s): skipped\n", p ? p : "unset"); return; }
    vka_shlib L; char err[256];
    if (!vka_shlib_open(&L, p, DMSH_CHAIN, DMSH_VK_CHAIN, NULL, NULL, err, sizeof err)) { CHECK(0, "real library refused: %s", err); return; }
    char game[17]; vka_shlib_str(L.h->game, game);
    int all = getenv("DM_VK_SHLIB_ALL") != NULL;
    static vka_bstate s; memset(&s, 0, sizeof s);   // every slot bound, at 256-byte aligned addresses
    for (int st = 0; st < VKA_NSTAGE; st++) {
        for (int r = 0; r < 16; r++) { s.ubo[st][r] = (vka_range){0x80000000ull + (uint64_t)(st * 16 + r) * 0x10000, 0x10000}; s.ssbo[st][r] = (vka_range){0x90000000ull + (uint64_t)(st * 16 + r) * 0x10000, 0x1000}; }
        for (int r = 0; r < VKA_NTEX; r++) s.tex[st][r] = (uint64_t)(1 + r) | (uint64_t)(1 + r % 64) << 20;
        for (int r = 0; r < 128; r++) s.samp[st][r] = (uint64_t)(1 + r % 64) << 20;
        for (int r = 0; r < 32; r++) s.img[st][r] = 300 + r;
    }
    s.samples = 1;
    unsigned n = L.h->entry_count, refused = 0, nvpass = 0, decoded = 0, maxd[8] = {0}, nts = 0, nms = 0, nprim = 0, nmsg = 0; uint64_t spv = 0;
    static vka_res res[4096];
    for (unsigned i = 0; i < n; i++) {
        const dmsh_vk_entry *e = &L.ent[i];
        CHECK(vka_shlib_find(&L, e->key) == e, "lookup of entry %u", i);
        int nvn = vka_nvn_stage(e->stage);
        char why[200] = ""; int pool = 0;
        int k = vka_walk(&s, nvn, e, vka_shlib_binds(&L, e), L.h->ssbo_align, 64, rd_zero, NULL, res, 4096, &pool, why, sizeof why);
        if (k < 0) { refused++; if (refused < 4) printf("  %016llx refused: %s\n", (unsigned long long)e->key, why); continue; }
        CHECK(nvn >= 0, "%016llx: stage %u", (unsigned long long)e->key, e->stage);
        if (nvn < 0) continue;
        if ((unsigned)k > maxd[e->stage]) maxd[e->stage] = (unsigned)k;
        nts += e->stage == DMSH_VK_STAGE_TS; nms += e->stage == DMSH_VK_STAGE_MS; nprim += (e->flags & DMSH_VK_F_MESH_PRIM) != 0;
        nmsg += e->stage >= DMSH_VK_STAGE_TS && (e->flags & DMSH_VK_F_SUBGROUP);
        // (the build sets it on a pixel shader that reads per-primitive inputs and on a mesh shader that writes per-primitive outputs: vk_android_build.py)
        if (e->flags & DMSH_VK_F_MESH_PRIM) CHECK(e->stage == DMSH_VK_STAGE_FS || e->stage == DMSH_VK_STAGE_MS, "%016llx: per-primitive values on stage %u", (unsigned long long)e->key, e->stage);
        if (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS) CHECK(e->local[0] && e->local[0] * e->local[1] * e->local[2] <= 256, "%016llx: workgroup %ux%ux%u", (unsigned long long)e->key, e->local[0], e->local[1], e->local[2]);
        // set-0 ranges: compute the vertex range, task the tess control range, mesh the vertex range (dmsh_abi_vk.h)
        int lo = e->stage == DMSH_VK_STAGE_CS || e->stage == DMSH_VK_STAGE_MS ? 0 : e->stage == DMSH_VK_STAGE_TS ? DMSH_VK_STAGE_TCS * DMSH_VK_STAGE_BINDINGS : e->stage * DMSH_VK_STAGE_BINDINGS;
        for (int j = 0; j < k; j++) {
            CHECK(res[j].binding >= lo && res[j].binding < lo + DMSH_VK_STAGE_BINDINGS, "%016llx: binding %u outside stage %u's range", (unsigned long long)e->key, res[j].binding, e->stage);
            CHECK(res[j].what != VKA_R_NULL || res[j].desc == 6 /* a uniform slot past what the state binds */, "%016llx binding %u reads nothing with every slot bound (desc %u)",
                  (unsigned long long)e->key, res[j].binding, res[j].desc);
            if (res[j].what == VKA_R_TEX) CHECK(res[j].desc == 1 || res[j].desc == 2 || res[j].desc == 0, "texture result in descriptor type %u", res[j].desc);
            if (res[j].what == VKA_R_BUF) CHECK(res[j].desc == 6 || res[j].desc == 7, "buffer result in descriptor type %u", res[j].desc);
        }
        if (e->flags & DMSH_VK_F_NV_PASSTHROUGH) nvpass++;
        if (all || i % 97 == 0 || e->stage == DMSH_VK_STAGE_GS || e->stage == DMSH_VK_STAGE_CS || e->stage >= DMSH_VK_STAGE_TS || (e->flags & DMSH_VK_F_MESH_PRIM)) {
            const dmsh_vk_module *m = vka_shlib_module(&L, e, DMSH_VK_MOD_BASE);
            CHECK(m != NULL, "%016llx has no base module", (unsigned long long)e->key);
            size_t nb = 0; uint32_t *w = m ? vka_shlib_spirv(&L, m, &nb, err, sizeof err) : NULL;
            CHECK(w != NULL, "%016llx: %s", (unsigned long long)e->key, err);
            if (w) { decoded++; spv += nb; }
            free(w);
        }
    }
    unsigned nvar[DMSH_VK_MOD_SHUFFLE_LDS + 1] = {0}, nalpha = 0; for (unsigned i = 0; i < L.h->mod_count; i++) if (L.mod[i].variant <= DMSH_VK_MOD_SHUFFLE_LDS) nvar[L.mod[i].variant]++;
    for (unsigned i = 0; i < n; i++) nalpha += (L.ent[i].flags & DMSH_VK_F_ALPHA_TEST) != 0;
    printf("t_android_shlib: subgroup_size %u, ssbo_align %u; modules base %u uint %u uint_mixed %u dual %u shuffle_lds %u; %u alpha-test shaders\n", L.h->subgroup_size, L.h->ssbo_align, nvar[0], nvar[1], nvar[2], nvar[3], nvar[DMSH_VK_MOD_SHUFFLE_LDS], nalpha);
    printf("t_android_shlib: real library %s (game %s): %u entries, %u walked (%u refused), %u NV passthrough, most descriptors per stage vs %u gs %u fs %u cs %u ts %u ms %u; %u task, %u mesh (%u with subgroup operations), %u with per-primitive values; %u modules decompressed (%.1f MB of SPIR-V)\n",
           p, game, n, n - refused, refused, nvpass, maxd[0], maxd[3], maxd[4], maxd[5], maxd[6], maxd[7], nts, nms, nmsg, nprim, decoded, spv / 1e6);
    CHECK(refused == 0, "%u entries refused with every slot bound and aligned", refused);
    CHECK(nmsg == nts + nms, "%u of %u task / mesh shaders with subgroup operations (the phone has them in both stages: a change here is worth a look)", nmsg, nts + nms);
    for (unsigned i = 0; i < n; i++) {   // every variant module decompresses, and a mixed module comes with its targets
        const dmsh_vk_entry *e = &L.ent[i];
        if (e->uint_mask) CHECK(vka_shlib_module(&L, e, DMSH_VK_MOD_UINT_MIXED) != NULL, "%016llx has uint_mask %#x and no mixed module", (unsigned long long)e->key, e->uint_mask);
        for (unsigned m = 1; m < e->mod_count; m++) { size_t nb; uint32_t *w = vka_shlib_spirv(&L, &L.mod[e->mod + m], &nb, err, sizeof err); CHECK(w != NULL, "%016llx variant: %s", (unsigned long long)e->key, err); free(w); }
    }
    vka_shlib_close(&L);
}

// The entry hash of the pipeline cache's stamp (vka_pso.c, vka_pckeep.h): the same for an entry whose bytes are the same in another library, wherever they lie and
// whatever its header says (a restamped library, a delta update's reused entry); another for a changed module or c1 byte
static void test_entry_hash(void) {
    img_t I = make_lib(); vka_shlib L; char err[256];
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err), "made library refused: %s", err);
    uint64_t h0 = vka_shlib_entry_hash(&L, &L.ent[0]), h1 = vka_shlib_entry_hash(&L, &L.ent[1]);
    CHECK(h0 && h1 && h0 != h1, "entry hashes %llx %llx", (unsigned long long)h0, (unsigned long long)h1);
    // Restamped: another header (inputs, ABI), the same entries
    img_t R = {malloc(I.n), I.n}; memcpy(R.p, I.p, I.n); dmsh_vk_header *rh = (dmsh_vk_header *)R.p; put_str(rh->inputs, "restamped"); memset(rh->abi, '7', sizeof rh->abi);
    vka_shlib LR; CHECK(vka_shlib_check(&LR, R.p, R.n, NULL, NULL, NULL, NULL, err, sizeof err), "restamped library refused: %s", err);
    CHECK(vka_shlib_entry_hash(&LR, &LR.ent[0]) == h0 && vka_shlib_entry_hash(&LR, &LR.ent[1]) == h1, "a restamped library changed the entry hashes");
    // Moved: the blob's bytes 16 further on (module and c1 offsets with them)
    const dmsh_vk_header *h = (const dmsh_vk_header *)I.p; size_t blo = (size_t)h->blob_off, blob = (size_t)h->blob_size;
    img_t M = {calloc(1, I.n + 16), I.n + 16}; memcpy(M.p, I.p, blo); memcpy(M.p + blo + 16, I.p + blo, blob);
    dmsh_vk_header *mh = (dmsh_vk_header *)M.p; mh->blob_size += 16;
    dmsh_vk_module *mm = (dmsh_vk_module *)(M.p + mh->mod_off); for (uint32_t i = 0; i < mh->mod_count; i++) mm[i].off += 16;
    dmsh_vk_entry *me = (dmsh_vk_entry *)(M.p + mh->entry_off); me[1].c1_off += 16;
    vka_shlib LM; CHECK(vka_shlib_check(&LM, M.p, M.n, NULL, NULL, NULL, NULL, err, sizeof err), "moved library refused: %s", err);
    CHECK(vka_shlib_entry_hash(&LM, &LM.ent[0]) == h0 && vka_shlib_entry_hash(&LM, &LM.ent[1]) == h1, "moving the blob changed the entry hashes");
    // Changed: one byte of the pixel shader's stored module, then one of its c1 bytes; the vertex shader stays
    size_t zo = (size_t)((const dmsh_vk_module *)(I.p + h->mod_off))[1].off;
    R.p[blo + zo + 20] ^= 1;
    CHECK(vka_shlib_entry_hash(&LR, &LR.ent[1]) != h1 && vka_shlib_entry_hash(&LR, &LR.ent[0]) == h0, "a changed module byte");
    R.p[blo + zo + 20] ^= 1; R.p[blo + ((const dmsh_vk_entry *)(I.p + h->entry_off))[1].c1_off] ^= 1;
    CHECK(vka_shlib_entry_hash(&LR, &LR.ent[1]) != h1, "a changed c1 byte");
    free(I.p); free(R.p); free(M.p);
}

// One entry as a library of its own (vka_shlib_extract: what a shader of the run-time layer keeps, so no shader points into a layer file a newer one replaces): the same entry
// hash, bindings, c1 bytes and modules, the header's translator answers, and a copy that outlives the library it came from
static void test_extract(void) {
    img_t I = make_lib(); vka_shlib L; char err[256];
    dmsh_vk_header *H = (dmsh_vk_header *)I.p; H->subgroup_size = 64; H->ssbo_align = 16;
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err), "made library refused: %s", err);
    for (uint32_t i = 0; i < L.h->entry_count; i++) {
        const dmsh_vk_entry *e = &L.ent[i]; uint64_t h = vka_shlib_entry_hash(&L, e);
        vka_shlib X; CHECK(vka_shlib_extract(&X, &L, e, err, sizeof err), "entry %u not extracted: %s", i, err);
        if (!X.h) continue;
        CHECK(X.mapped == 2 && X.h->entry_count == 1 && X.h->subgroup_size == 64 && X.h->ssbo_align == 16, "extracted header");
        const dmsh_vk_entry *xe = vka_shlib_find(&X, e->key);
        CHECK(xe == &X.ent[0] && xe->stage == e->stage && xe->bind_count == e->bind_count && xe->mod_count == e->mod_count, "extracted entry");
        CHECK(vka_shlib_entry_hash(&X, xe) == h, "entry hash %llx, extracted %llx", (unsigned long long)h, (unsigned long long)vka_shlib_entry_hash(&X, xe));
        CHECK(!memcmp(vka_shlib_binds(&X, xe), vka_shlib_binds(&L, e), e->bind_count * sizeof(dmsh_vk_bind)), "bindings");
        CHECK(e->c1_len == xe->c1_len && (!e->c1_len || !memcmp(vka_shlib_c1(&X, xe), vka_shlib_c1(&L, e), e->c1_len)), "c1 bytes");
        size_t na = 0, nb = 0; uint32_t *wa = vka_shlib_spirv(&L, vka_shlib_module(&L, e, DMSH_VK_MOD_BASE), &na, err, sizeof err);
        memset(I.p + H->blob_off, 0xee, (size_t)H->blob_size);   // the library's bytes gone (a replaced layer unmapped): the copy stands alone
        uint32_t *wb = vka_shlib_spirv(&X, vka_shlib_module(&X, xe, DMSH_VK_MOD_BASE), &nb, err, sizeof err);
        CHECK(wa && wb && na == nb && !memcmp(wa, wb, na), "module words: %s", err);
        free(wa); free(wb);
        vka_shlib_close(&X); CHECK(!X.h, "closed");
        free(I.p); I = make_lib(); H = (dmsh_vk_header *)I.p; H->subgroup_size = 64; H->ssbo_align = 16; vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, NULL, err, sizeof err);
    }
    free(I.p);
}

int main(void) {
    test_entry_hash(); test_extract();
    test_made();
    test_walk();
    test_real();
    if (g_fail) { printf("t_android_shlib: %d failures\n", g_fail); return 1; }
    printf("t_android_shlib: ok\n");
    return 0;
}
