// The first CPU map of a pool's memory on a driver that forgets it. A pool's pages are placed as: map the new memory anywhere (vkMapMemory), copy the bytes in, unmap, map again
// at the pool's address. Qualcomm's 891.17 leaves the first map in the process at vkUnmapMemory, forgets it at the placed one, and its vkFreeMemory takes down only the last: a
// second view of every pool stays, and holds the pool's memory for the process's life once the pool is gone (POCO F7 Ultra; docs/reference/memory.md). So the host takes the first
// map down itself, once the placed one stands (vka_keepmap_drop): before it, a vkFreeMemory after a failed placed map would take down the same address a second time.
// The first map must be a vkMapMemory: memory whose first map is a placed one gets a map of the driver's own beside it, at an address the driver tells nobody
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static inline int vka_maps_dev_at(uintptr_t a) {   // 1 = the page at a is mapped to a file or a device, 0 = unmapped or anonymous (a reservation), -1 = not known
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return -1;
    char l[512]; int r = 0;
    while (fgets(l, sizeof l, f)) {
        unsigned long lo, hi, off, ino; char pr[8], dev[16], path[256] = "";
        if (sscanf(l, "%lx-%lx %7s %lx %15s %lu %255s", &lo, &hi, pr, &off, dev, &ino, path) >= 6 && a >= lo && a < hi) { r = path[0] == '/' || !strncmp(path, "anon_inode:", 11); break; }
    }
    fclose(f); return r;
}
static inline size_t vka_keepmap_len(VkDeviceSize n) { size_t pg = (size_t)sysconf(_SC_PAGESIZE); return ((size_t)n + pg - 1) & ~(pg - 1); }
// The whole of m (n bytes, its allocation size) mapped at a range reserved here for it; NULL = not mapped (the range given back)
static void *vka_keepmap_place(const vka_fns *f, VkDevice dev, VkDeviceMemory m, VkDeviceSize n, size_t align) {
    size_t pg = (size_t)sysconf(_SC_PAGESIZE), al = align > pg ? align : pg, len = vka_keepmap_len(n), res = len + al - pg;
    uint8_t *b = mmap(NULL, res, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); if (b == MAP_FAILED) return NULL;
    uint8_t *at = (uint8_t *)(((uintptr_t)b + al - 1) & ~(uintptr_t)(al - 1)); void *q = NULL;
    if (at > b) munmap(b, (size_t)(at - b));
    if (at + len < b + res) munmap(at + len, (size_t)(b + res - at - len));
    VkMemoryMapPlacedInfoEXT pi = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = at};
    VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pi, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT, .memory = m, .size = VK_WHOLE_SIZE};
    if (!f->vkMapMemory2KHR(dev, &mi, &q) && q == at) return at;
    if (q) f->vkUnmapMemory(dev, m); else munmap(at, len);
    return NULL;
}
// The host's own first map, dropped: p from vkMapMemory of the whole memory (n bytes, its allocation size), after vkUnmapMemory and with the placed map made
static void vka_keepmap_drop(void *p, VkDeviceSize n) { munmap(p, vka_keepmap_len(n)); }
// 1 = the driver forgets the first map: a small memory taken through a placement's steps leaves it behind even after vkFreeMemory. (A driver that only keeps it until the free
// answers 0: it takes the map down itself, and unmapped here as well the address could be another thread's by then.) Twice the same answer, since the look is not atomic.
// type: a host-visible memory type
static int vka_keepmap_probe(const vka_fns *f, VkDevice dev, uint32_t type, size_t align) {
    enum { SZ = 1 << 20 };
    for (int k = 0; k < 2; k++) {
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = SZ, .memoryTypeIndex = type}; VkDeviceMemory m; void *p = NULL; int left = 0;
        if (type == UINT32_MAX || f->vkAllocateMemory(dev, &ai, NULL, &m)) return 0;
        if (!f->vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, &p) && p) {
            *(volatile char *)p = 1; int seen = vka_maps_dev_at((uintptr_t)p) == 1;
            f->vkUnmapMemory(dev, m); left = seen && vka_keepmap_place(f, dev, m, SZ, align) != NULL;
        }
        f->vkFreeMemory(dev, m, NULL);
        if (!left || vka_maps_dev_at((uintptr_t)p) != 1) return 0;
        vka_keepmap_drop(p, SZ);
    }
    return 1;
}
