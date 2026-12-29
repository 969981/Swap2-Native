// vka_selftest.c: what a memory's CPU maps leave behind on this driver (vka_keepmap.h). Each case takes N blocks through the same steps, frees them, then looks up every address
// that was mapped in /proc/self/maps and reads the phone's available memory: a driver may leave the map, the memory, or both. Steps: m vkMapMemory, u vkUnmapMemory, p vkMapMemory2
// at a range reserved for it, k the first map taken down by us, r vkUnmapMemory2 with VK_MEMORY_UNMAP_RESERVE_BIT_EXT (the range's munmap after vkFreeMemory, as the host does:
// Qualcomm's vkFreeMemory unmaps that address again). "fd" is the exported alias (vka_fd_alias.h). Where a first map was, pages of ours stand during the free, as another thread's
// could. Only the steps the host uses for its pools on this driver can fail the test; the others say what the driver does. 891.17 gives memory back a while after vkFreeMemory, and the rest
// of the phone moves the number too: read once it holds still, over three rounds of blocks
static long unmap_avail_mb(void) {
    FILE *f = fopen("/proc/meminfo", "r"); if (!f) return -1;
    char l[128]; long kb = -1; while (fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld", &kb) == 1) break;
    fclose(f); return kb < 0 ? -1 : kb >> 10;
}
typedef struct { VkDeviceMemory m; void *at[4], *mine; int n; vka_fd_memory fd; } unmap_blk;
static int unmap_step(unmap_blk *b, const char *c, VkDeviceSize sz) {
    void *q = NULL; VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, .flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT, .memory = b->m};
    if (*c == 'u') { vk.vkUnmapMemory(V.dev, b->m); return 1; }
    if (*c == 'r') return !vk.vkUnmapMemory2KHR(V.dev, &ui);
    if (*c == 'k') { vka_keepmap_drop(b->at[0], sz); uint8_t *l = b->at[b->n - 1]; return l[0] == 7 && l[sz - 1] == 7; }   // (the placed map still holds the bytes)
    if (*c == 'p') q = vka_keepmap_place(&vk, V.dev, b->m, sz, (size_t)V.placed_align); else if (vk.vkMapMemory(V.dev, b->m, 0, VK_WHOLE_SIZE, 0, &q)) q = NULL;
    if (!q) return 0;
    int ok = !b->n || (((uint8_t *)q)[0] == 7 && ((uint8_t *)q)[sz - 1] == 7);   // (a later map: the bytes written through the first)
    b->at[b->n++] = q; memset(q, 7, sz); return ok;
}
// The system's available memory once it holds still (another program's exit gives gigabytes back over seconds, which hid a driver that kept 128 MiB)
static long unmap_quiet_mb(void) {
    long a = unmap_avail_mb();
    for (int k = 0, still = 0; k < 40 && still < 3; k++) { usleep(500000); long b = unmap_avail_mb(); still = labs(b - a) <= 12 ? still + 1 : 0; a = b; }
    return a;
}
static int unmap_selftest(void) {
    enum { N = 8, ROUNDS = 3 }; const VkDeviceSize sz = 16u << 20; int bad = 0;
    uint32_t t = vka_mem_type(~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0); if (t == UINT32_MAX) return 0;
    static const char *const seq[] = {"mu", "fd", "mupr", "mupkr"}; const char *host = V.placed ? V.map_kept ? "mupkr" : "mupr" : V.fd_alias == 1 ? "fd" : "";
    for (size_t k = 0; k < sizeof seq / sizeof *seq; k++) {
        const char *s = seq[k]; int fd = !strcmp(s, "fd"), ok = 0, left = 0, mine = 0, lost = 0;
        if ((strchr(s, 'p') && !V.placed) || (strchr(s, 'r') && !V.unmap_reserve) || (strchr(s, 'k') && !V.map_kept)) continue;
        long a0 = unmap_quiet_mb(), a1 = a0;
        for (int round = 0; round < ROUNDS; round++) {
            unmap_blk b[N]; memset(b, 0, sizeof b);
            for (int i = 0; i < N; i++) {
                if (fd) {   // as a pool on it: the driver's own map, ours of the descriptor, the driver's taken down at the end
                    if (vka_fd_create(&vk, V.pd, V.dev, &V.memp, sz, 0, &b[i].fd)) continue;
                    void *q = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, b[i].fd.fd, 0);
                    b[i].at[b[i].n++] = b[i].fd.mapped; if (q != MAP_FAILED) { memset(q, 7, sz); munmap(q, sz); ok++; }
                    continue;
                }
                VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = sz, .memoryTypeIndex = t}; int r = 1;
                if (vk.vkAllocateMemory(V.dev, &ai, NULL, &b[i].m)) { b[i].m = VK_NULL_HANDLE; continue; }
                for (const char *c = s; *c && r; c++) r = unmap_step(&b[i], c, sz);
                ok += r;
            }
            if (!round) a1 = unmap_avail_mb();
            for (int i = 0; i < N; i++) if (b[i].n == 2 && vka_maps_dev_at((uintptr_t)b[i].at[0]) == 0) {
                void *o = mmap(b[i].at[0], sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
                if (o == b[i].at[0]) { b[i].mine = o; mine++; } else if (o != MAP_FAILED) munmap(o, sz);
            }
            for (int i = 0; i < N; i++) { if (b[i].fd.mem) vka_fd_destroy(&vk, V.dev, &b[i].fd); if (b[i].m) vk.vkFreeMemory(V.dev, b[i].m, NULL); }
            for (int i = 0; i < N; i++) {
                unsigned char v;
                if (b[i].mine) { lost += mincore(b[i].mine, 4096, &v) != 0; munmap(b[i].mine, sz); }
                for (int j = b[i].mine != NULL; j < b[i].n; j++) if (vka_maps_dev_at((uintptr_t)b[i].at[j]) == 1) left++;
                if (s[strlen(s) - 1] == 'r' && b[i].n) munmap(b[i].at[b[i].n - 1], sz);
            }
        }
        long a2 = unmap_quiet_mb(), held = a0 - a2, used = ROUNDS * N * 16;
        int f = !strcmp(s, host) && (ok != ROUNDS * N || left || lost || held > used / 3); bad += f;
        VLOG("selftest: CPU maps, steps %-5s%s: %d of %d blocks of 16 MiB right; after vkFreeMemory %d addresses still mapped, %d of %d other mappings lost; available memory %ld MB, %ld with %d of them, %ld after all (%ld of %ld held): %s",
             s, !strcmp(s, host) ? " (the host's pools)" : "", ok, ROUNDS * N, left, lost, mine, a0, a1, N, a2, held, used, f ? "FAILED" : left || lost || held > used / 3 ? "the driver leaves something" : "clean");
    }
    VLOG("selftest: a memory's first CPU map is %s (vka_keepmap.h)", V.map_kept ? "taken down by the host" : "the driver's to take down");
    return !bad;
}
