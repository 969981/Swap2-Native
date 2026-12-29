// vka_selftest.c: nvnCommandBufferDrawTexture (vka_exec.c draw_tex) from a linear texture built without a stride, whose rows are padded (nvn_tex_linear_stride): a 33x8 RGBA8
// texture whose texels name themselves, drawn at 10 pixels a texel, again upside down, and once under a scissor; single pixels are read back. A row taken as packed (132 bytes, not
// 160) shows as the wrong x in every row but the first. DM_VK_DRAWTEX_SELFTEST=0 leaves it out
static int drawtex_selftest(tex_t *t, uint8_t *mem) {
    enum { W = 33, H = 8, ROW = 160 };
    uint8_t *px = mem, *rb = mem + 65536;
#define TEXEL(x, y) (0xff800000u | (uint32_t)(y) << 8 | (uint32_t)(x))
    memset(px, 0x11, ROW * H);   // (the padding: no texel has these bytes)
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { uint32_t v = TEXEL(x, y); memcpy(px + ROW * y + 4 * x, &v, 4); }
    tex_t s; memset(&s, 0, sizeof s);
    s.magic = MAGIC('T', 'E', 'X', 0); s.d.target = NVN_TEXTURE_TARGET_2D; s.d.format = NVN_FORMAT_RGBA8; s.d.flags = NVN_TEXTURE_FLAGS_LINEAR; s.d.width = W; s.d.height = H; s.d.depth = 1; s.d.levels = 1;
    nvn_tex_layout(&s.d, &s.L); s.mem = px; s.serial = nvn_new_serial(); mtl_tex_init(&s); mtl_tex_cpu_written(&s); mtl_reg_tex(301, &s, NULL);
    samp_par sp; memset(&sp, 0, sizeof sp); sp.minf = NVN_MIN_FILTER_NEAREST; sp.magf = NVN_MAG_FILTER_NEAREST; sp.ws = sp.wt = sp.wr = NVN_WRAP_MODE_CLAMP_TO_EDGE; sp.lod_max = 1000; sp.aniso = 1; mtl_reg_samp(6, &sp);
    p_set_rt rt; memset(&rt, 0, sizeof rt); rt.n = 1; rt.color[0] = t;
    p_scissor all = {0, 0, 1 << 16, 1 << 16}, part = {100, 500, 55, 1 << 16}; p_clear_color cc = {0, 0xf, {0, 0, 1, 1}};
    p_draw_tex a = {301 | 6ull << 20, {100, 200, 430, 280}, {0, 0, W, H}}, b = {301 | 6ull << 20, {100, 300, 430, 380}, {0, H, W, 0}}, c = {301 | 6ull << 20, {100, 500, 430, 580}, {0, 0, W, H}};
    const uint32_t BLUE = 0xffff0000u; const struct { int x, y; uint32_t want; const char *tag; } k[] = {
        {105, 205, TEXEL(0, 0), "first texel"}, {425, 275, TEXEL(32, 7), "last texel"}, {155, 235, TEXEL(5, 3), "texel (5,3)"}, {99, 205, BLUE, "left of it"}, {430, 205, BLUE, "right of it"}, {105, 280, BLUE, "past its last row"},
        {155, 305, TEXEL(5, 7), "upside down, first row"}, {155, 375, TEXEL(5, 0), "upside down, last row"}, {154, 505, TEXEL(5, 0), "inside the scissor"}, {155, 505, BLUE, "outside the scissor"}};
    enum { N = sizeof k / sizeof *k };
    uint8_t *cmd = malloc(4096), *p = cmd;
    p = rec(p, OP_SET_RT, &rt, sizeof rt); p = rec(p, OP_SCISSOR, &all, sizeof all); p = rec(p, OP_CLEAR_COLOR, &cc, sizeof cc);
    p = rec(p, OP_DRAW_TEX, &a, sizeof a); p = rec(p, OP_DRAW_TEX, &b, sizeof b); p = rec(p, OP_SCISSOR, &part, sizeof part); p = rec(p, OP_DRAW_TEX, &c, sizeof c); p = rec(p, OP_SCISSOR, &all, sizeof all);
    for (int i = 0; i < N; i++) { p_copy_b2t r; memset(&r, 0, sizeof r); r.src = (uintptr_t)rb + 16 * i; r.tex = t; r.r = (NVNcopyRegion){k[i].x, k[i].y, 0, 1, 1, 1}; p = rec(p, OP_COPY_T2B, &r, sizeof r); }
    p = rec(p, OP_END, NULL, 0);
    mtl_sub_begin(); mtl_exec(cmd); int bad = !mtl_wait(mtl_sub_commit(), 2000000000ull);
    if (bad) VRED("selftest: DrawTexture: fence timed out");
    for (int i = 0; i < N; i++) {
        uint32_t v; memcpy(&v, rb + 16 * i, 4);
        if (v != k[i].want) { bad++; VRED("selftest: DrawTexture: %s, pixel (%d,%d): %08x (want %08x)", k[i].tag, k[i].x, k[i].y, v, k[i].want); }
    }
    VLOG("selftest: DrawTexture from a linear texture without a stride (%d of %d pixels right): %s", N - (bad > N ? N : bad), (int)N, bad ? "FAILED" : "passed");
#undef TEXEL
    mtl_finish(); mtl_tex_release(&s); free(cmd);
    return bad != 0;
}
