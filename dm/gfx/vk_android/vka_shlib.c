// The Vulkan shader library reader (vka_shlib.h). Every offset in the file is checked once at open, so lookups afterwards index the tables without further checks
#include "vka_shlib.h"
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// zstd's decompressor (dm/third_party/zstd/zstddeclib.c, linked beside this file): the two calls used
size_t ZSTD_decompress(void *dst, size_t dst_cap, const void *src, size_t src_size);
unsigned ZSTD_isError(size_t code);
const char *ZSTD_getErrorName(size_t code);

static int fail(char *err, size_t n, const char *fmt, ...) {
    if (err && n) { va_list ap; va_start(ap, fmt); vsnprintf(err, n, fmt, ap); va_end(ap); }
    return 0;
}
void vka_shlib_str(const char field[16], char out[17]) { memcpy(out, field, 16); out[16] = 0; }
static int str_is(const char field[16], const char *want) { char s[17]; vka_shlib_str(field, s); return !strcmp(s, want); }

int vka_shlib_check(vka_shlib *L, const void *base, size_t size, const char *chain, const char *vk_chain, const char *game, const char *abi, char *err, size_t errn) {
    memset(L, 0, sizeof *L);
    if (!base || size < sizeof(dmsh_vk_header)) return fail(err, errn, "%zu bytes: shorter than the header", size);
    const dmsh_vk_header *h = base; char s[17];
    if (h->magic != DMSH_VK_LIB_MAGIC) return fail(err, errn, "magic %#x, not a Vulkan shader library", h->magic);
    if (h->version != DMSH_VK_LIB_VERSION) return fail(err, errn, "library format %u, this host reads %u", h->version, DMSH_VK_LIB_VERSION);
    // Another version is taken only by the ABI the header records (12 characters, no NUL; zero in a library made before the field): what this host reads of it is the same
    int by_abi = 0;
    // This audited extension only adds module variants 5/6, auxiliary bindings and
    // a new opt-in flag. Existing structs, offsets, variants 0..4 and flag meanings
    // are identical. Read old libraries during their delta update; never relabel
    // the new shader chain as the old one or accept arbitrary ABI mismatches.
    int mesh_base_abi = abi && !strcmp(abi, "623c0a2f1e8a") && !memcmp(h->abi, "674db0a4ff79", 12);
    if ((chain && !str_is(h->chain, chain)) || (vk_chain && !str_is(h->vk_chain, vk_chain))) {
        by_abi = mesh_base_abi || (abi && strlen(abi) == sizeof h->abi && !memcmp(h->abi, abi, sizeof h->abi));
        char a[13]; memcpy(a, h->abi, 12); a[12] = 0; for (int i = 0; i < 12; i++) if (a[i] < 32 || a[i] > 126) { a[0] = 0; break; }
        if (!by_abi && chain && !str_is(h->chain, chain)) { vka_shlib_str(h->chain, s); return fail(err, errn, "translator chain %s, this host has %s (library ABI %s, this host's %s)", s, chain, *a ? a : "none", abi ? abi : "not asked"); }
        if (!by_abi) { vka_shlib_str(h->vk_chain, s); return fail(err, errn, "Vulkan chain %s, this host has %s (library ABI %s, this host's %s)", s, vk_chain, *a ? a : "none", abi ? abi : "not asked"); }
    }
    if (game && !str_is(h->game, game)) { vka_shlib_str(h->game, s); return fail(err, errn, "built for game %s, this is %s", s, game); }
    uint64_t sz = size;
    if ((uint64_t)h->entry_off + (uint64_t)h->entry_count * sizeof(dmsh_vk_entry) > sz || (h->entry_off & 7)) return fail(err, errn, "entry table out of the file");
    if ((uint64_t)h->bind_off + (uint64_t)h->bind_count * sizeof(dmsh_vk_bind) > sz || (h->bind_off & 7)) return fail(err, errn, "binding table out of the file");
    if ((uint64_t)h->mod_off + (uint64_t)h->mod_count * sizeof(dmsh_vk_module) > sz || (h->mod_off & 7)) return fail(err, errn, "module table out of the file");
    if (h->blob_off > sz || h->blob_size > sz - h->blob_off) return fail(err, errn, "blob out of the file");
    const uint8_t *b = base;
    L->base = b; L->size = size; L->h = h; L->by_abi = by_abi;
    L->ent = (const dmsh_vk_entry *)(b + h->entry_off); L->bind = (const dmsh_vk_bind *)(b + h->bind_off); L->mod = (const dmsh_vk_module *)(b + h->mod_off); L->blob = b + h->blob_off;
    for (uint32_t i = 0; i < h->entry_count; i++) {
        const dmsh_vk_entry *e = &L->ent[i];
        if (mesh_base_abi && (e->flags & DMSH_VK_F_MESH_FALLBACK)) return fail(err, errn, "legacy ABI claims mesh fallback metadata");
        if (i && e->key <= L->ent[i - 1].key) return fail(err, errn, "entry %u (key %016llx) out of order", i, (unsigned long long)e->key);
        if ((uint64_t)e->bind + e->bind_count > h->bind_count) return fail(err, errn, "entry %016llx: bindings past the table", (unsigned long long)e->key);
        if ((uint64_t)e->mod + e->mod_count > h->mod_count || !e->mod_count) return fail(err, errn, "entry %016llx: modules past the table", (unsigned long long)e->key);
        if (vka_shlib_c1_off(e) + e->c1_len > h->blob_size) return fail(err, errn, "entry %016llx: c1 bytes past the blob", (unsigned long long)e->key);
        if (e->stage > DMSH_VK_STAGE_MS) return fail(err, errn, "entry %016llx: stage %u", (unsigned long long)e->key, e->stage);
    }
    for (uint32_t i = 0; i < h->mod_count; i++) {
        const dmsh_vk_module *m = &L->mod[i];
        if (mesh_base_abi && m->variant > DMSH_VK_MOD_SHUFFLE_LDS) return fail(err, errn, "legacy ABI claims a new module variant");
        if (vka_shlib_mod_off(m) + m->stored > h->blob_size) return fail(err, errn, "module %u past the blob", i);
        if (m->codec != DMSH_VK_CODEC_RAW && m->codec != DMSH_VK_CODEC_ZSTD) return fail(err, errn, "module %u: codec %u", i, m->codec);
        if (m->size & 3 || m->size < 20 || (m->codec == DMSH_VK_CODEC_RAW && m->stored != m->size)) return fail(err, errn, "module %u: %u bytes of SPIR-V, %u stored", i, m->size, m->stored);
    }
    return 1;
}

int vka_shlib_open(vka_shlib *L, const char *path, const char *chain, const char *vk_chain, const char *game, const char *abi, char *err, size_t errn) {
    memset(L, 0, sizeof *L);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(err, errn, "cannot open %s", path);
    struct stat st;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(dmsh_vk_header)) { close(fd); return fail(err, errn, "%s: no header", path); }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return fail(err, errn, "%s: mmap failed", path);
    if (!vka_shlib_check(L, p, (size_t)st.st_size, chain, vk_chain, game, abi, err, errn)) { munmap(p, (size_t)st.st_size); return 0; }
    L->mapped = 1;
    return 1;
}
// (the empty library, one entry as a library of its own, and an entry's hash: from Banana Native, MIT)
int vka_shlib_empty(vka_shlib *L, dmsh_vk_header *h, const char *chain, const char *vk_chain, const char *game, const char *abi, uint16_t sg, uint16_t sa, char *err, size_t errn) {
    memset(L, 0, sizeof *L); memset(h, 0, sizeof *h);
    const char *from[3] = {chain, vk_chain, game}; char *to[3] = {h->chain, h->vk_chain, h->game};
    for (int i = 0; i < 3; i++) if (from[i]) { size_t n = strlen(from[i]); if (n > 16) return fail(err, errn, "header string %s is longer than 16 characters", from[i]); memcpy(to[i], from[i], n); }
    if (abi) { if (strlen(abi) != sizeof h->abi) return fail(err, errn, "ABI %s is not %zu characters", abi, sizeof h->abi); memcpy(h->abi, abi, sizeof h->abi); }
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION; h->subgroup_size = sg; h->ssbo_align = sa;
    h->blob_off = sizeof *h;   // (entry, binding and module tables: no records, at offset 0; an empty blob after the header)
    return vka_shlib_check(L, h, sizeof *h, chain, vk_chain, game, NULL, err, errn);
}
int vka_shlib_extract(vka_shlib *out, const vka_shlib *L, const dmsh_vk_entry *e, char *err, size_t errn) {
    memset(out, 0, sizeof *out);
    if (!L || !L->h || !e) return fail(err, errn, "no entry");
    // Layout: header, the entry, its bindings, its module records (each table 8-aligned: the records are 64, 24 and 16 bytes), then the blob (16-aligned): c1 bytes, modules
    size_t eo = sizeof(dmsh_vk_header), bo = eo + sizeof(dmsh_vk_entry), mo = bo + (size_t)e->bind_count * sizeof(dmsh_vk_bind), blo = (mo + (size_t)e->mod_count * sizeof(dmsh_vk_module) + 15) & ~(size_t)15;
    uint64_t blob = e->c1_len ? ((uint64_t)e->c1_len + 15) & ~15ull : 0;
    for (unsigned i = 0; i < e->mod_count; i++) blob += ((uint64_t)L->mod[e->mod + i].stored + 15) & ~15ull;
    if (blob > (1ull << 31)) return fail(err, errn, "entry %016llx: %llu blob bytes", (unsigned long long)e->key, (unsigned long long)blob);
    uint8_t *b = calloc(1, blo + (size_t)blob);
    if (!b) return fail(err, errn, "entry %016llx: %zu bytes not allocated", (unsigned long long)e->key, blo + (size_t)blob);
    dmsh_vk_header *h = (dmsh_vk_header *)b; *h = *L->h;
    h->entry_count = 1; h->entry_off = (uint32_t)eo; h->bind_count = e->bind_count; h->bind_off = (uint32_t)bo; h->mod_count = e->mod_count; h->mod_off = (uint32_t)mo;
    h->blob_off = blo; h->blob_size = blob;
    dmsh_vk_entry *ne = (dmsh_vk_entry *)(b + eo); *ne = *e; ne->bind = 0; ne->mod = 0; ne->c1_off = 0; ne->c1_off_hi = 0;
    if (e->bind_count) memcpy(b + bo, L->bind + e->bind, (size_t)e->bind_count * sizeof(dmsh_vk_bind));
    uint64_t o = 0;
    if (e->c1_len) { memcpy(b + blo, vka_shlib_c1(L, e), e->c1_len); o = ((uint64_t)e->c1_len + 15) & ~15ull; }
    dmsh_vk_module *nm = (dmsh_vk_module *)(b + mo);
    for (unsigned i = 0; i < e->mod_count; i++) {
        const dmsh_vk_module *m = &L->mod[e->mod + i];
        nm[i] = *m; nm[i].off = (uint32_t)o; nm[i].off_hi = (uint16_t)(o >> 32);
        memcpy(b + blo + o, L->blob + vka_shlib_mod_off(m), m->stored);
        o += ((uint64_t)m->stored + 15) & ~15ull;
    }
    if (!vka_shlib_check(out, b, blo + (size_t)blob, NULL, NULL, NULL, NULL, err, errn)) { free(b); memset(out, 0, sizeof *out); return 0; }
    out->mapped = 2; out->by_abi = L->by_abi;
    return 1;
}
void vka_shlib_close(vka_shlib *L) {
    if (L->mapped == 2 && L->base) free((void *)L->base);
    else if (L->mapped && L->base) munmap((void *)L->base, L->size);
    memset(L, 0, sizeof *L);
}

uint64_t vka_shlib_key(const uint8_t md[8]) { uint64_t k = 0; for (int i = 0; i < 8; i++) k = k << 8 | md[i]; return k; }

const dmsh_vk_entry *vka_shlib_find(const vka_shlib *L, uint64_t key) {
    if (!L->h) return NULL;
    uint32_t lo = 0, hi = L->h->entry_count;
    while (lo < hi) {
        uint32_t m = lo + (hi - lo) / 2; uint64_t k = L->ent[m].key;
        if (k == key) return &L->ent[m];
        if (k < key) lo = m + 1; else hi = m;
    }
    return NULL;
}
const dmsh_vk_module *vka_shlib_module(const vka_shlib *L, const dmsh_vk_entry *e, int variant) {
    for (unsigned i = 0; i < e->mod_count; i++) if (L->mod[e->mod + i].variant == variant) return &L->mod[e->mod + i];
    return NULL;
}

static uint64_t eh_mix(const void *p, size_t n, uint64_t h) {   // 8 bytes a step (the stored modules of a game's shaders are tens of MB)
    const uint8_t *b = p; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
uint64_t vka_shlib_entry_hash(const vka_shlib *L, const dmsh_vk_entry *e) {
    dmsh_vk_entry z = *e; z.mod = 0; z.bind = 0; z.c1_off = 0; z.c1_off_hi = 0;
    uint64_t h = eh_mix("DMVKPC1", 8, 1469598103934665603ull);
    h = eh_mix(&z, sizeof z, h);
    h = eh_mix(L->bind + e->bind, (size_t)e->bind_count * sizeof(dmsh_vk_bind), h);
    if (e->c1_len) h = eh_mix(vka_shlib_c1(L, e), e->c1_len, h);
    for (unsigned i = 0; i < e->mod_count; i++) {
        dmsh_vk_module m = L->mod[e->mod + i]; const uint8_t *src = L->blob + vka_shlib_mod_off(&m);
        m.off = 0; m.off_hi = 0;
        h = eh_mix(&m, sizeof m, h); h = eh_mix(src, m.stored, h);
    }
    h ^= h >> 32;
    return h ? h : 1;
}
uint32_t *vka_shlib_spirv(const vka_shlib *L, const dmsh_vk_module *m, size_t *nbytes, char *err, size_t errn) {
    uint32_t *w = malloc(m->size);
    if (!w) { fail(err, errn, "%u bytes for a module", m->size); return NULL; }
    const uint8_t *src = L->blob + vka_shlib_mod_off(m);
    if (m->codec == DMSH_VK_CODEC_RAW) memcpy(w, src, m->size);
    else {
        size_t r = ZSTD_decompress(w, m->size, src, m->stored);
        if (ZSTD_isError(r) || r != m->size) { fail(err, errn, "zstd: %s (%zu of %u bytes)", ZSTD_isError(r) ? ZSTD_getErrorName(r) : "short frame", ZSTD_isError(r) ? 0 : r, m->size); free(w); return NULL; }
    }
    if (w[0] != 0x07230203u) { fail(err, errn, "not SPIR-V (first word %#x)", w[0]); free(w); return NULL; }
    if (nbytes) *nbytes = m->size;
    return w;
}
