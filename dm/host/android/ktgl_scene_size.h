// Included by loader.c while guest text and read-only data are still writable.
#include "../../games/0400A3A01EE4C000/scene_size.h"

enum { KTGL_SCENE_PAGE = 0x4000, KTGL_TONEMAP_SLOT = 0x80 };

static unsigned ktgl_scene_width(const module_t *m) {
    if (m->nro || strcmp(m->name, "main") || strcmp(DM_GAME_ID, KTGL_SCENE_TITLE) ||
        strcmp(m->build_id, KTGL_SCENE_BUILD)) return 0;
    const char *enable = getenv("DM_KTGL_SCENE_SIZE"), *size = getenv("DM_WINDOW_SIZE");
    unsigned w, h;
    char extra;
    if (!enable || strcmp(enable, "1") || !size || sscanf(size, "%ux%u%c", &w, &h, &extra) != 2 ||
        w < KTGL_NATIVE_W / 2 || w >= KTGL_NATIVE_W || w % KTGL_STEP_W ||
        h != w / KTGL_STEP_W * KTGL_STEP_H) return 0;
    const union { float f; uint32_t u; } wf = {.f = w}, hf = {.f = h};
    return ((wf.u | hf.u) & 0xffff) ? 0 : w; // the replacement movz holds the high half of each float
}

static uint32_t ktgl_branch(uint64_t from, uint64_t to) {
    int64_t delta = (int64_t)to - (int64_t)from;
    if ((delta & 3) || delta < -(1LL << 27) || delta >= (1LL << 27)) return 0;
    return 0x14000000 | ((uint32_t)(delta / 4) & 0x03ffffff);
}

static int ktgl_scene_apply(module_t *m, uint64_t stub, unsigned width) {
    unsigned height = width / KTGL_STEP_W * KTGL_STEP_H;
    const union { float f; uint32_t u; } wf = {.f = width}, hf = {.f = height};
    const unsigned values[] = {width, height, wf.u >> 16, hf.u >> 16};
    const unsigned count = sizeof ktgl_scene_sites / sizeof ktgl_scene_sites[0];
    uint32_t replacements[sizeof ktgl_scene_sites / sizeof ktgl_scene_sites[0]];
    if (KTGL_SCENE_TABLE + 8 * KTGL_SCENE_LEVELS > m->size) return 0;
    uint32_t *w = (uint32_t *)(m->base + KTGL_SCENE_TABLE), *h = w + KTGL_SCENE_LEVELS;
    static const uint32_t upscale[] = {2560, 3840, 7680};
    for (unsigned i = 0; i < KTGL_SCENE_LEVELS; i++) {
        unsigned original = i <= KTGL_FIRST_FULL_LEVEL ? KTGL_NATIVE_W / 2 + i * KTGL_STEP_W :
                            upscale[i - KTGL_FIRST_FULL_LEVEL - 1];
        if (w[i] != original || h[i] != original / KTGL_STEP_W * KTGL_STEP_H) return 0;
    }
    for (unsigned i = 0; i < count; i++) {
        uint32_t off = ktgl_scene_sites[i].offset, word = ktgl_scene_sites[i].replacement;
        enum ktgl_scene_value kind = ktgl_scene_sites[i].value;
        if (off + 4 > m->text_end || *(const uint32_t *)(m->base + off) != ktgl_scene_sites[i].expected) {
            LOG("KTGL scene size: main+%#x failed its original-word check", off);
            return 0;
        }
        if (kind < SCENE_FIXED) word |= values[kind] << 5;
        if (kind == SCENE_OFFSCREEN) word = ktgl_branch(off, stub);
        if (kind == SCENE_TONEMAP) word = ktgl_branch(off, stub + KTGL_TONEMAP_SLOT);
        if (!word) return 0;
        replacements[i] = word;
    }
    uint32_t *offscreen = (uint32_t *)(m->base + stub);
    uint32_t *tonemap = (uint32_t *)(m->base + stub + KTGL_TONEMAP_SLOT);
    unsigned off_last = sizeof ktgl_offscreen_code / 4 - 1, tone_last = sizeof ktgl_tonemap_code / 4 - 1;
    uint32_t off_return = ktgl_branch(stub + off_last * 4, KTGL_OFFSCREEN_RETURN);
    uint32_t tone_return = ktgl_branch(stub + KTGL_TONEMAP_SLOT + tone_last * 4, KTGL_TONEMAP_RETURN);
    if (!off_return || !tone_return) return 0;
    memcpy(offscreen, ktgl_offscreen_code, sizeof ktgl_offscreen_code);
    memcpy(tonemap, ktgl_tonemap_code, sizeof ktgl_tonemap_code);
    offscreen[6] |= width << 5;
    offscreen[7] |= height << 5;
    offscreen[off_last] = off_return;
    tonemap[0] |= values[SCENE_WF] << 5;
    tonemap[10] |= values[SCENE_HF] << 5;
    tonemap[tone_last] = tone_return;
    __builtin___clear_cache((char *)offscreen, (char *)(tonemap + tone_last + 1));
    if (mprotect(offscreen, KTGL_SCENE_PAGE, PROT_READ | PROT_EXEC)) return 0;
    // Keep the original level lists. Scale their sizes relative to the new full scene,
    // rounding to 32x18. The four full-size reference levels must agree with the targets.
    unsigned denominator = KTGL_NATIVE_W * KTGL_STEP_W;
    for (unsigned i = 0; i < KTGL_SCENE_LEVELS; i++) {
        w[i] = i < KTGL_FIRST_FULL_LEVEL ? (w[i] * width + denominator / 2) / denominator * KTGL_STEP_W : width;
        h[i] = w[i] / KTGL_STEP_W * KTGL_STEP_H;
    }
    for (unsigned i = 0; i < count; i++) {
        uint8_t *site = m->base + ktgl_scene_sites[i].offset;
        *(uint32_t *)site = replacements[i];
        __builtin___clear_cache((char *)site, (char *)site + 4);
    }
    LOG("KTGL scene size: %ux%u render targets, dynamic levels and viewport, off-screen and tone-map routines", width, height);
    return 1;
}

static int ktgl_scene_start(module_t *m, size_t stub, unsigned width) {
    if (!width) return 0;
    if (ktgl_scene_apply(m, stub, width)) return 1;
    munmap(m->base + stub, KTGL_SCENE_PAGE);
    LOG("[RED] KTGL scene size: patch refused; using the dynamic resolution cap");
    return 0;
}
