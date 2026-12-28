// Targeted on-device Vulkan replay tests for GPU-written tiled 2D color mip chains
// (DM_VK_MIP_COPY_SELFTEST=1). Included by vka_selftest.c.
// Covers:
//  1. Explicit GPU buffer copy (OP_COPY_B2B) + same-submission readback + padding preservation + immutable staging across source overwrite
//  2. Tracked CPU publication (vka_tex_writeback) + CPU memcpy + destination readback + padding preservation
//  3. Older read-only alias over GPU-written mip storage (re-uploads after writeback)
//  4. Intervening CPU edit & reuse of a parked GPU-written image after CPU edit
//  5. Negative guards: partial range copy, ambiguous competing GPU writers, newer GPU buffer clear over source
#include "../tex/nvn_deswizzle.h"
#include "../nvn/nvn_dirty.h"
void dm_guest_write_prepare(void *addr, size_t len);

static void mip_st_init(tex_t *t, uint8_t *mem, uint32_t w, uint32_t h, uint32_t levels, int fmt, uint32_t flags) {
    memset(t, 0, sizeof *t);
    t->magic = MAGIC('T', 'E', 'X', 0);
    t->d.target = NVN_TEXTURE_TARGET_2D;
    t->d.format = fmt;
    t->d.flags = flags;
    t->d.width = w;
    t->d.height = h;
    t->d.depth = 1;
    t->d.levels = levels;
    t->d.gob_order = 2;   // Switch 2 GOB order
    nvn_tex_layout(&t->d, &t->L);
    t->mem = mem;
    t->serial = nvn_new_serial();
    mtl_tex_init(t);
}

static uint8_t *mip_st_paint_levels(uint8_t *p, const tex_t *t, const uint8_t colors[][2]) {
    p_scissor all = {0, 0, 1 << 16, 1 << 16};
    p = rec(p, OP_SCISSOR, &all, sizeof all);
    for (uint32_t l = 0; l < t->d.levels; l++) {
        p_set_rt rt; memset(&rt, 0, sizeof rt);
        rt.n = 1; rt.color[0] = t;
        rt.has_cview[0] = 1; rt.cview[0].set_levels = 1; rt.cview[0].base_level = (uint8_t)l; rt.cview[0].nlevels = 1;
        p_clear_color cc = {0, 0xf, {colors[l][0] / 255.0f, colors[l][1] / 255.0f, 0.0f, 1.0f}};
        p = rec(p, OP_SET_RT, &rt, sizeof rt);
        p = rec(p, OP_CLEAR_COLOR, &cc, sizeof cc);
    }
    return p;
}

static uint8_t *mip_st_read_levels(uint8_t *p, const tex_t *t, uint8_t *rb_base, uint32_t stride_each) {
    for (uint32_t l = 0; l < t->d.levels; l++) {
        uint32_t mw = t->d.width >> l ? t->d.width >> l : 1;
        uint32_t mh = t->d.height >> l ? t->d.height >> l : 1;
        p_copy_b2t rd; memset(&rd, 0, sizeof rd);
        rd.src = (uintptr_t)(rb_base + (size_t)l * stride_each);
        rd.tex = t;
        rd.has_view = 1; rd.view.set_levels = 1; rd.view.base_level = (uint8_t)l; rd.view.nlevels = 1;
        rd.r = (NVNcopyRegion){0, 0, 0, (int)mw, (int)mh, 1};
        p = rec(p, OP_COPY_T2B, &rd, sizeof rd);
    }
    return p;
}

static int mip_st_check_oracle(const char *tag, const tex_t *t, const uint8_t *actual, const uint8_t colors[][2], uint8_t pad) {
    uint8_t *oracle = malloc(t->L.size);
    uint8_t *lin = malloc((size_t)t->d.width * t->d.height * 2);
    if (!oracle || !lin) { free(oracle); free(lin); return 1; }
    memset(oracle, pad, t->L.size);
    for (uint32_t l = 0; l < t->d.levels; l++) {
        uint32_t mw = t->d.width >> l ? t->d.width >> l : 1;
        uint32_t mh = t->d.height >> l ? t->d.height >> l : 1;
        for (uint32_t i = 0; i < mw * mh; i++) { lin[2 * i] = colors[l][0]; lin[2 * i + 1] = colors[l][1]; }
        if (nvn_swizzle(&t->d, l, 0, lin, mw * 2, oracle)) { free(oracle); free(lin); return 1; }
    }
    int bad = memcmp(actual, oracle, t->L.size) != 0;
    if (bad) {
        size_t first = 0;
        while (first < t->L.size && actual[first] == oracle[first]) first++;
        VRED("mip_selftest %s: guest storage mismatch at +%#zx: got %02x want %02x", tag, first, actual[first], oracle[first]);
    }
    free(oracle); free(lin);
    return bad;
}

static int mip_st_check_readback(const char *tag, const tex_t *t, const uint8_t *rb_base, uint32_t stride_each, const uint8_t colors[][2]) {
    for (uint32_t l = 0; l < t->d.levels; l++) {
        uint32_t mw = t->d.width >> l ? t->d.width >> l : 1;
        uint32_t mh = t->d.height >> l ? t->d.height >> l : 1;
        const uint8_t *b = rb_base + (size_t)l * stride_each;
        for (uint32_t i = 0; i < mw * mh; i++) {
            if (b[2 * i] != colors[l][0] || b[2 * i + 1] != colors[l][1]) {
                VRED("mip_selftest %s: level %u texel %u got (%02x,%02x) want (%02x,%02x)", tag, l, i, b[2 * i], b[2 * i + 1], colors[l][0], colors[l][1]);
                return 1;
            }
        }
    }
    return 0;
}

static int mip_selftest(uint8_t *area) {
    int bad = 0;
    uint8_t *cmd = malloc(32768);
    if (!cmd) return 1;
    uint64_t q = nvn_new_serial();
    mtl_queue_activate(q);

    // Register 4 MiB of our test area with the dirty tracker so intervening CPU edits are tracked as in a real pool.
    nvn_dirty_add_range(area, 4u << 20);

    static const uint8_t C1[5][2] = {{0x21, 0x81}, {0x32, 0x92}, {0x43, 0xa3}, {0x54, 0xb4}, {0x65, 0xc5}};
    static const uint8_t C2[5][2] = {{0xee, 0x11}, {0xdd, 0x22}, {0xcc, 0x33}, {0xbb, 0x44}, {0xaa, 0x55}};
    static const uint8_t C3[5][2] = {{0x12, 0x34}, {0x23, 0x45}, {0x34, 0x56}, {0x45, 0x67}, {0x56, 0x78}};
    const uint8_t PAD = 0xa5;
    const uint32_t RB_STRIDE = 4096;

    // ---- Test 1: Positive explicit GPU copy + same-submission readback + source overwrite + padding preservation ----
    {
        uint8_t *src_mem = area + 0x000000;
        uint8_t *dst_mem = area + 0x040000;
        uint8_t *rb_mem  = area + 0x080000;
        tex_t src, dst;
        mip_st_init(&src, src_mem, 20, 20, 5, 0x0d /* RG8 */, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        mip_st_init(&dst, dst_mem, 20, 20, 5, 0x0d /* RG8 */, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        memset(src_mem, PAD, src.L.size);
        memset(dst_mem, 0x3c, dst.L.size);
        memset(rb_mem, 0, RB_STRIDE * 5);

        uint8_t *p = cmd;
        p = mip_st_paint_levels(p, &src, C1);
        uint64_t b2b[3] = {(uintptr_t)src_mem, (uintptr_t)dst_mem, src.L.size};
        p = rec(p, OP_COPY_B2B, b2b, sizeof b2b);
        // Immediately overwrite src with C2 in the SAME submission to prove staging immutability!
        p = mip_st_paint_levels(p, &src, C2);
        // Sample/read dst in the SAME submission!
        p = mip_st_read_levels(p, &dst, rb_mem, RB_STRIDE);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f = mtl_sub_commit();
        int ok = mtl_wait(f, 2000000000ull);
        int fail = !ok || mip_st_check_readback("T1-same-sub", &dst, rb_mem, RB_STRIDE, C1)
                       || mip_st_check_oracle("T1-dst-bytes", &dst, dst_mem, C1, PAD);
        VLOG("mip_selftest T1 (GPU copy + same-sub read + immutable staging + padding): %s", fail ? "FAILED" : "passed");
        bad += fail;
        mtl_tex_release(&dst); mtl_tex_release(&src);
    }

    // ---- Test 2: Tracked CPU publication + CPU memcpy + destination readback + padding preservation ----
    {
        uint8_t *src_mem = area + 0x100000;
        uint8_t *dst_mem = area + 0x140000;
        uint8_t *rb_mem  = area + 0x180000;
        tex_t src, dst;
        mip_st_init(&src, src_mem, 20, 20, 5, 0x0d, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        memset(src_mem, PAD, src.L.size);
        memset(dst_mem, 0x00, src.L.size);
        memset(rb_mem, 0, RB_STRIDE * 5);

        uint8_t *p = cmd;
        p = mip_st_paint_levels(p, &src, C3);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f1 = mtl_sub_commit();
        int ok1 = mtl_wait(f1, 2000000000ull);
        int fail = !ok1 || mip_st_check_oracle("T2-src-wb", &src, src_mem, C3, PAD);

        // Guest CPU copies storage bytes to dst_mem and creates a new texture over dst_mem.
        memcpy(dst_mem, src_mem, src.L.size);
        mip_st_init(&dst, dst_mem, 20, 20, 5, 0x0d, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        mtl_tex_cpu_written(&dst);
        p = cmd;
        p = mip_st_read_levels(p, &dst, rb_mem, RB_STRIDE);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f2 = mtl_sub_commit();
        int ok2 = mtl_wait(f2, 2000000000ull);
        fail |= !ok2 || mip_st_check_readback("T2-cpu-copy-read", &dst, rb_mem, RB_STRIDE, C3);
        VLOG("mip_selftest T2 (CPU writeback + CPU memcpy + padding): %s", fail ? "FAILED" : "passed");
        bad += fail;
        mtl_tex_release(&dst); mtl_tex_release(&src);
    }

    // ---- Test 3: Older read-only alias over GPU-written storage ----
    {
        uint8_t *mem = area + 0x200000;
        uint8_t *rb_mem = area + 0x240000;
        tex_t ro, wr;
        // R16_UINT (0x08) vs RG8_UNORM (0x0d): incompatible VkFormats -> separate vka_img over same storage!
        mip_st_init(&ro, mem, 20, 20, 5, 0x08 /* R16UI */, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        mip_st_init(&wr, mem, 20, 20, 5, 0x0d /* RG8 */, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        memset(mem, 0x11, ro.L.size);
        mtl_tex_cpu_written(&ro);
        memset(rb_mem, 0, RB_STRIDE * 5);

        // Sub 1: touch older read-only alias so it is live (!gpu_owned) with 0x1111
        uint8_t *p = cmd;
        p = mip_st_read_levels(p, &ro, rb_mem, RB_STRIDE);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f1 = mtl_sub_commit();
        int ok1 = mtl_wait(f1, 2000000000ull);

        // Sub 2: paint wr (RG8) on GPU -> writeback publishes to mem and marks GW_OPAQUE
        p = cmd;
        p = mip_st_paint_levels(p, &wr, C1);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f2 = mtl_sub_commit();
        int ok2 = mtl_wait(f2, 2000000000ull);

        // Sub 3: read older read-only alias ro again -> must see C1 bytes!
        memset(rb_mem, 0, RB_STRIDE * 5);
        p = cmd;
        p = mip_st_read_levels(p, &ro, rb_mem, RB_STRIDE);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f3 = mtl_sub_commit();
        int ok3 = mtl_wait(f3, 2000000000ull);
        int fail = !ok1 || !ok2 || !ok3 || mip_st_check_readback("T3-older-ro-alias", &ro, rb_mem, RB_STRIDE, C1);
        VLOG("mip_selftest T3 (older read-only alias refreshed after writeback): %s", fail ? "FAILED" : "passed");
        bad += fail;
        mtl_tex_release(&wr); mtl_tex_release(&ro);
    }

    // ---- Test 4: Intervening CPU edit & reuse of a parked image after CPU edit ----
    {
        uint8_t *mem = area + 0x280000;
        uint8_t *rb_mem = area + 0x2c0000;
        tex_t src, revived;
        mip_st_init(&src, mem, 20, 20, 5, 0x0d, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        memset(mem, PAD, src.L.size);
        memset(rb_mem, 0, RB_STRIDE * 5);

        uint8_t *p = cmd;
        p = mip_st_paint_levels(p, &src, C1);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f1 = mtl_sub_commit();
        int ok1 = mtl_wait(f1, 2000000000ull);

        // Finalize src -> image is parked in g_park!
        mtl_tex_release(&src);

        // CPU edits level 0 in place (preserving GPU-painted levels 1..4)!
        // Use dm_guest_write_prepare since SelftestActivity does not install crash_install()'s SIGSEGV handler;
        // prep_write unprotects and stamps the tracked pages identically to a guest store fault.
        uint8_t lin0[20 * 20 * 2];
        for (int i = 0; i < 20 * 20; i++) { lin0[2 * i] = 0x99; lin0[2 * i + 1] = 0xdd; }
        dm_guest_write_prepare(mem, src.L.size);
        nvn_swizzle(&src.d, 0, 0, lin0, 20 * 2, mem);

        // New texture over the same storage & shape must NOT revive stale parked level 0,
        // and must preserve GPU-painted levels 1..4!
        mip_st_init(&revived, mem, 20, 20, 5, 0x0d, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        p = cmd;
        p = mip_st_read_levels(p, &revived, rb_mem, RB_STRIDE);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f2 = mtl_sub_commit();
        int ok2 = mtl_wait(f2, 2000000000ull);
        uint8_t want[5][2]; memcpy(want, C1, sizeof want); want[0][0] = 0x99; want[0][1] = 0xdd;
        int fail = !ok1 || !ok2 || mip_st_check_readback("T4-parked-cpu-edit", &revived, rb_mem, RB_STRIDE, want);
        VLOG("mip_selftest T4 (parked image invalidated by intervening CPU edit, other mips kept): %s", fail ? "FAILED" : "passed");
        bad += fail;
        mtl_tex_release(&revived);
    }

    // ---- Test 5: Negative guards (partial range, competing GPU writers, newer GPU buffer clear) ----
    {
        uint8_t *src_mem = area + 0x300000;
        uint8_t *dst_mem = area + 0x340000;
        tex_t src;
        mip_st_init(&src, src_mem, 20, 20, 5, 0x0d, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        memset(src_mem, 0x77, src.L.size);
        memset(dst_mem, 0x44, src.L.size);

        // 5a: Partial range copy (first 512 bytes only) -> must not clobber beyond 512 bytes
        uint8_t *p = cmd;
        p = mip_st_paint_levels(p, &src, C1);
        uint64_t partial[3] = {(uintptr_t)src_mem, (uintptr_t)dst_mem, 512};
        p = rec(p, OP_COPY_B2B, partial, sizeof partial);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f1 = mtl_sub_commit();
        int ok1 = mtl_wait(f1, 2000000000ull);
        int fail_a = !ok1 || dst_mem[512] != 0x44 || dst_mem[src.L.size - 1] != 0x44;
        // 5b: Newer GPU buffer clear over src_mem before OP_COPY_B2B -> dst must get the clear value 0x12345678
        p = cmd;
        p = mip_st_paint_levels(p, &src, C1);
        p_clear_buf clr = {(uintptr_t)src_mem, src.L.size, 0x12345678u, 0};
        p = rec(p, OP_CLEAR_BUF, &clr, sizeof clr);
        uint64_t whole[3] = {(uintptr_t)src_mem, (uintptr_t)dst_mem, src.L.size};
        p = rec(p, OP_COPY_B2B, whole, sizeof whole);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f2 = mtl_sub_commit();
        int ok2 = mtl_wait(f2, 2000000000ull);
        uint32_t w0 = 0, wlast = 0;
        memcpy(&w0, dst_mem, 4); memcpy(&wlast, dst_mem + src.L.size - 4, 4);
        int fail_b = !ok2 || w0 != 0x12345678u || wlast != 0x12345678u;
        if (fail_b) VRED("mip_selftest T5 newer-clear: submission %s, the copy's first word %08x and last %08x (want 12345678)", ok2 ? "done" : "NOT done in 2 s", w0, wlast);
        // 5c: Ambiguous competing GPU-written overlap (two live GPU-written images at src_mem) -> fallback to raw buffer copy
        tex_t rival;
        mip_st_init(&rival, src_mem, 16, 16, 4, 0x0d, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
        dm_guest_write_prepare(src_mem, src.L.size);
        dm_guest_write_prepare(dst_mem, src.L.size);
        memset(src_mem, 0x66, src.L.size);
        memset(dst_mem, 0x00, src.L.size);
        p = cmd;
        p = mip_st_paint_levels(p, &src, C1);
        p = mip_st_paint_levels(p, &rival, C2);
        p = rec(p, OP_COPY_B2B, whole, sizeof whole);
        p = rec(p, OP_END, NULL, 0);
        mtl_sub_begin(); mtl_exec(cmd); uint64_t f3 = mtl_sub_commit();
        int ok3 = mtl_wait(f3, 2000000000ull);
        // Because src and rival both overlap src_mem as live GPU writers, both mip_copy and writeback must reject!
        int fail_c = !ok3 || dst_mem[0] != 0x66 || dst_mem[src.L.size - 1] != 0x66;
        VLOG("mip_selftest T5 (negative guards: partial=%s, newer-clear=%s, ambiguous=%s)",
             fail_a ? "FAILED" : "ok", fail_b ? "FAILED" : "ok", fail_c ? "FAILED" : "ok");
        bad += fail_a + fail_b + fail_c;
        mtl_tex_release(&rival); mtl_tex_release(&src);
    }

    mtl_finish();
    nvn_dirty_remove_range(area);
    free(cmd);
    VLOG("mip_selftest: %s (%d failures)", bad ? "FAILED" : "ALL PASSED", bad);
    return bad;
}
