// S2NFG (Swap2 Neural Frame Generation): our own frame generation, the game's frames pre-aligned by the GPU with the game's own scene depth and camera, a small INT8
// network on the Snapdragon NPU for what the alignment gets wrong, the frame composed by the GPU at the full size with the HUD from the newest real frame. After ANVIL
// (arXiv 2603.26835: codec motion vectors as the prior, a residual network on the NPU); the prior here is the camera (vka_npu_cam, the scene camera block agl's games
// have: vka_ndsr.c k_tsr_cam), the depth reprojection after LASRecompAndroid's runtime/nvn/vulkan/framegen.c (an idea, its code is not here). The network runs in
// S2NSR's NPU helper (android/s2nsr/s2nsr_helper.c, the :npu process: QNN is never loaded here), its own graph beside S2NSR's (s2nsr_proto.h version 2).
// Per game frame:
//   replay thread, at agl's NDSR dispatch (vka_ndsr.c, any NDSR mode): the scene depth into a record at the work size (fsr/s2nfg_cap.comp), with the camera
//     (vka_s2nfg_capture); the present's fill stamps the frame with the newest record (vka_s2nfg_stamp, vka_present.c), so the present thread knows its depth and camera
//   present thread, in frame generation's command buffer (vka_framegen.c vka_fg_frame, DM_S2NFG=1 in place of LSFG's chain): the window texture's crop copied into one
//     of two images of our own (the newest real frame and the one before), then (fsr/s2nfg.comp PASS 0) both pre-aligned to the generated frame's time at the work
//     size and packed into buffer A (an AHardwareBuffer the NPU reads; vka_s2nfg_record)
//   present thread, once that is done (vka_s2nfg_finish): the helper runs the network from A into B (another AHardwareBuffer), then PASS 1 composes the generated
//     frame at the full size into our output image, which the present shows like LSFG's
// The generated frame's camera: interpolation (DM_S2NFG_MODE=1) halfway between the two real frames' view-projections, shown before the newest real frame (a frame of
// latency, as LSFG); extrapolation (the default, DM_S2NFG_MODE=0) half a step past the newest one, shown after it (no latency added: the newest real frame is shown at
// once, the generated one while the game makes its next). The matrices are combined linearly (as LAS's), exact for a camera that moves without turning.
// Switches: DM_S2NFG=1 (live): on (frame generation's pacing and display settings, DM_LSFG_MULT/TARGET, as LSFG's; no Lossless.dll needed; DM_LSFG not needed);
// DM_S2NFG_MODE 0|1 (live); DM_S2NFG_SIZE=<w>x<h> (the network's work size, default 640x360, read once); DM_S2NFG_WEIGHTS (the trained network, default
// <DM_VK_NDSR_NPU_DIR>/s2nfg-<title ID>.nfgw, else s2nfg.nfgw there; none: no network, the GPU's alignment alone);
// DM_S2NFG_DUMP=<count> (live: ctl.txt "env DM_S2NFG_DUMP=<n>" starts n more where the player stands): training frames for fsr/s2nfg_train.py instead of generated ones: every real frame's picture and depth at the work size with its
// camera, into DM_S2NFG_DUMP_DIR (default DM_TEMP/s2nfgdump) as nfg-<record>.bin (the format: s2nfg_train.py), at most <count>; run it with frame generation's
// pacing showing every game frame (no generated ones come while it dumps).
// DM_S2NFG_NPU=0: never the NPU (the alignment alone; live once the network runs); DM_S2NFG_STRENGTH (live, 1): the residual's weight; DM_S2NFG_HUD_MOVE (live, 2: full-size
// pixels) and DM_S2NFG_HUD_DIFF (live, 0.02): the HUD test; DM_S2NFG_DEBUG (live): 1 the HUD mask, 2 the confidence, 3 the alignment alone, 4 the real frame again,
// 5 the guard and the filled holes, 6 where the network shows the newest real frame in place; DM_S2NFG_GUARD (live, 1): the newest real frame
// in place where the alignment cannot be trusted (fsr/s2nfg.comp guard_k; the network's input either way). DM_S2NFG_NEAR (live, 6; 0 off): the depth nearer than
// this many near planes is taken from around it (fsr/s2nfg_cap.comp: the character the game hides from a close camera but leaves in the depth).
// The log: the session and the network's build, then every 300 generated frames the NPU's time, the waits and the frames without a generated one (and why).
// Needs a camera (the game's build in k_tsr_cam) and NX_LSFG (the pacer). The NPU is optional: it runs only with trained weights, or with DM_S2NFG_NPU=1 without them (the
// stand-in, to measure its cost), through the NPU helper (DM_VK_NDSR_NPU_SOCK). Without it, or when the helper cannot run, the generated frame is the GPU's alignment with
// the guard, on any phone: no weights better than that exist yet (2026-12-18).
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_npu.h"
#include "vka_s2nfg.h"
#include "vk_android.h"
#include "game_profile.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "vka_fd_alias.h"
#include "vka_ahb_alias.h"
#include "vka_s2nfg_spv.h"
#include "s2nsr_proto.h"

static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

typedef struct { int32_t wsz[2], dsz[2]; float cut, far_d; int32_t rev, pad; } cap_pc;   // fsr/s2nfg_cap.comp's
enum { NREC = 12 };   // the records the replay may be ahead of the present by (vka_present.c PQ = 8, and two the present holds)
typedef struct {
    VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSet set; int inited;   // the depth at the work size (R32F)
    uint64_t id; vka_m4 vp; int zo, yup;   // its frame's record (0: none yet) and camera
    _Atomic int busy;                      // read by generated frames in flight: not written over
} rec_t;
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; uint32_t w, h; int inited, swz; } fin_t;   // a real frame's picture (RGBA8 UNORM, its bytes as they are)

// The composition's push constants (fsr/s2nfg.comp Pc)
typedef struct { float r0[16], r1[16], rnp[16]; int32_t wsz[2], fsz[2], yup, swz, dbg, guard; float prior, strength, hudmove, huddiff, zinf; int32_t zo; } nfg_pc;
_Static_assert(sizeof(nfg_pc) == 248, "nfg_pc");

static struct {
    pthread_mutex_t mu;               // the records (their ids and cameras), the state
    _Atomic int state;                // 0 not started, 1 building, 2 ready, -1 failed
    char fail[256];
    uint32_t ww, wh;                  // the work size (the network's)
    // the helper
    int ctl, exe; int npu, trained; char wfile[400];   // npu: the network runs (else the GPU's alignment alone, in buffers of our own)
    vka_fd_memory a, b; size_t abytes, bbytes;
    // the GPU's objects
    VkDescriptorSetLayout cdsl, mdsl; VkPipelineLayout cpl, mpl; VkPipeline cap, pre, comp; VkDescriptorPool pool; VkSampler nearest, linear;
    VkDescriptorSet mset[2][2];       // [parity][0 the alignment, 1 the composition]
    rec_t rec[NREC]; _Atomic uint64_t rec_last; uint64_t rec_n;
    fin_t fin[2]; int fi;             // fin[fi]: the newest real frame's picture
    uint64_t prev_rec;                // the record of fin[fi ^ 1]'s frame (0: none)
    vka_img *out;                     // the generated frame (a vka_img: the present shows it as it shows LSFG's)
    VkCommandPool cpool; VkCommandBuffer ccb[2]; VkFence cfence[2]; int crec[2][2]; int par;   // the composition's command buffers, the records each one read
    // the frame pending: its alignment recorded in frame generation's command buffer, the network and the composition still to come
    int pend; VkFence pfence; nfg_pc pc; int prN, prP;
    // numbers since the last log
    uint64_t gens, nogen[6]; double npu_ms, npu_max, wait_ms, fin_ms; uint64_t npu_fail;
    // the training dump (DM_S2NFG_DUMP): a work-size copy of the picture, a host buffer for it and the depth, the frame waiting for its submission
    int dump_left, dump_n, dpend, dump_req; char dump_dir[256]; VkImage dimg; VkDeviceMemory dmem; VkImageView dview; int dinit; VkBuffer hb; VkDeviceMemory hmem; void *hmap;
    uint64_t did; vka_m4 dvp; int dzo, dyup, dswz;
} S = {.mu = PTHREAD_MUTEX_INITIALIZER, .ctl = -1, .exe = -1};

// On: the launcher's choice made while the game runs (nxhost_framegen_s2nfg), else DM_S2NFG
static _Atomic int g_live = -1;
void nxhost_framegen_s2nfg(int on) { if (atomic_exchange(&g_live, on != 0) != (on != 0)) VLOG("frame generation: the generator is %s", on ? "S2NFG" : "LSFG"); }
int vka_s2nfg_on(void) { int l = atomic_load_explicit(&g_live, memory_order_relaxed); return l >= 0 ? l : VKA_ENV("DM_S2NFG", 0) > 0; }

// ---------- the helper (as vka_npu.c's: its socket, a request and its reply) ----------
static int helper_connect(const char *name) {
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    size_t n = strlen(name); if (n > sizeof a.sun_path - 2) n = sizeof a.sun_path - 2;
    memcpy(a.sun_path + 1, name, n);
    socklen_t al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
    for (double t0 = ms_now(); ms_now() - t0 < 10000; usleep(50000)) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        if (!connect(fd, (struct sockaddr *)&a, al)) return fd;
        close(fd);
    }
    return -1;
}
static int helper_ask(int fd, void *msg, size_t n, const int *fds, int nfd, s2_reply *r) {
    ((s2_hdr *)msg)->proto = S2NSR_PROTO;
    struct iovec iov = {msg, n};
    char cbuf[CMSG_SPACE(sizeof(int) * 2)]; memset(cbuf, 0, sizeof cbuf);
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1};
    if (nfd) {
        mh.msg_control = cbuf; mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfd);
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfd);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfd);
    }
    if (sendmsg(fd, &mh, MSG_NOSIGNAL) != (ssize_t)n) { snprintf(S.fail, sizeof S.fail, "the NPU helper's connection failed (errno %d)", errno); return 0; }
    for (;;) {
        union { s2_hdr h; s2_reply r; s2_log l; } m;
        ssize_t k = recv(fd, &m, sizeof m, 0);
        if (k < (ssize_t)sizeof m.h) { snprintf(S.fail, sizeof S.fail, "the NPU helper's process ended (S2nsrService: its log is in the system log, tag s2nsr)"); return 0; }
        if (m.h.type == S2_LOG) { m.l.text[sizeof m.l.text - 1] = 0; if (m.l.red) VRED("S2NFG helper: %s", m.l.text); else VLOG("S2NFG helper: %s", m.l.text); continue; }
        *r = m.r; r->text[sizeof r->text - 1] = 0; r->provider[sizeof r->provider - 1] = 0; r->power[sizeof r->power - 1] = 0;
        return 1;
    }
}

// ---------- images ----------
static int image(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImage *img, VkDeviceMemory *mem, VkImageView *view) {
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, *img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, *img, *mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = *img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, view);
    if (r) {
        VRED("S2NFG: an image of %ux%u (VkFormat %d): %d", w, h, f, r);
        if (*img) vk.vkDestroyImage(V.dev, *img, NULL);
        if (*mem) vk.vkFreeMemory(V.dev, *mem, NULL);
        *img = VK_NULL_HANDLE; *mem = VK_NULL_HANDLE; *view = VK_NULL_HANDLE;
        return 0;
    }
    return 1;
}
static void image_free(VkImage *img, VkDeviceMemory *mem, VkImageView *view) {
    if (*view) vk.vkDestroyImageView(V.dev, *view, NULL);
    if (*img) vk.vkDestroyImage(V.dev, *img, NULL);
    if (*mem) vk.vkFreeMemory(V.dev, *mem, NULL);
    *img = VK_NULL_HANDLE; *mem = VK_NULL_HANDLE; *view = VK_NULL_HANDLE;
}
static void to_general(VkCommandBuffer cb, VkImage img) {   // a new image's first use: its contents undefined, GENERAL from here on
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
// The generated frame as a vka_img (as vka_framegen.c fg_image), so the present shows it and keeps it alive while it reads it
static vka_img *out_image(uint32_t w, uint32_t h) {
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->serial = 0xF6100000ull; im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.width = w; im->d.height = h;
    im->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->w = w; im->h = h; im->depth = im->layers = im->levels = im->samples = 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = im->f.vk, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    if (r) { VRED("S2NFG: the output image %ux%u: %d", w, h, r); vka_tex_drop(im); return NULL; }
    return im;
}
static VkImageView out_view;   // the output's storage view (its own: the present makes its own views of it)

// ---------- the training dump (DM_S2NFG_DUMP) ----------
// The dump's folder group-writable and its files readable by all, so adb's shell (in ext_data_rw, the group of the app's files folder on Android's shared storage) can pull
// and delete them on a nearly full phone: the process umask (027) takes the group's write away, and a file made in a folder without set-group-ID (a chmod of the folder drops
// it; the process may not chown to ext_data_rw) gets the app's own group (2026-12-18: 1,000 frames adb could neither read nor delete). "All" is still only the app and its
// group: the files folder above is 2770. dump_init puts any file an earlier run left right too
static void dump_share(const char *path, int dir) { chmod(path, dir ? 0770 : 0664); }
static void dump_init(int count) {
    if (!vka_env_str("DM_S2NFG_DUMP_DIR", S.dump_dir, sizeof S.dump_dir)) { const char *t = getenv("DM_TEMP"); snprintf(S.dump_dir, sizeof S.dump_dir, "%s/s2nfgdump", t && *t ? t : "."); }
    mkdir(S.dump_dir, 0770); dump_share(S.dump_dir, 1);
    DIR *dd = opendir(S.dump_dir);
    for (struct dirent *de; dd && (de = readdir(dd));) if (de->d_name[0] != '.') { char f[400]; snprintf(f, sizeof f, "%s/%s", S.dump_dir, de->d_name); dump_share(f, 0); }
    if (dd) closedir(dd);
    size_t n = (size_t)S.ww * S.wh * 8;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &S.hb);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, S.hb, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);   // (coherent: no invalidate)
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &S.hmem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, S.hb, S.hmem, 0);
    if (!r) r = vk.vkMapMemory(V.dev, S.hmem, 0, VK_WHOLE_SIZE, 0, &S.hmap);
    if (r || !image(VK_FORMAT_R8G8B8A8_UNORM, S.ww, S.wh, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &S.dimg, &S.dmem, &S.dview)) {
        VRED("S2NFG: the training dump's buffers were not made (%d): no dump", r); return; }
    S.dump_left = count;
    VLOG("S2NFG: DM_S2NFG_DUMP: %d training frames into %s (no generated frames while it dumps)", count, S.dump_dir);
}
// The frame's picture (scaled to the work size) and its depth record into the host buffer, in frame generation's command buffer
static void dump_record(VkCommandBuffer cb, fin_t *cur, rec_t *rn) {
    if (!S.dinit) { to_general(cb, S.dimg); S.dinit = 1; }
    vka_barrier(cb);
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)cur->w, (int32_t)cur->h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)S.ww, (int32_t)S.wh, 1}}};
    vk.vkCmdBlitImage(cb, cur->img, VK_IMAGE_LAYOUT_GENERAL, S.dimg, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    vka_barrier(cb);
    VkBufferImageCopy c0 = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {S.ww, S.wh, 1}}, c1 = c0;
    c1.bufferOffset = (VkDeviceSize)S.ww * S.wh * 4;
    vk.vkCmdCopyImageToBuffer(cb, S.dimg, VK_IMAGE_LAYOUT_GENERAL, S.hb, 1, &c0);
    vk.vkCmdCopyImageToBuffer(cb, rn->img, VK_IMAGE_LAYOUT_GENERAL, S.hb, 1, &c1);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    S.did = rn->id; S.dvp = rn->vp; S.dzo = rn->zo; S.dyup = rn->yup; S.dswz = cur->swz; S.dpend = 1;
}
// Once the frame's submission is done: the file (present thread; it is a diagnostic, so the wait is not hidden)
static void dump_write(VkFence fence) {
    S.dpend = 0;
    for (VkResult w; !vka_hung() && (w = vk.vkWaitForFences(V.dev, 1, &fence, VK_TRUE, 100000000ull)) == VK_TIMEOUT;) {}
    if (vka_hung()) return;
    char path[400]; snprintf(path, sizeof path, "%s/nfg-%08llu.bin", S.dump_dir, (unsigned long long)S.did);
    FILE *f = fopen(path, "wb");
    if (!f) { VRED("S2NFG: the training frame %s was not written (errno %d): the dump stops", path, errno); S.dump_left = 0; return; }
    int32_t hd[6] = {(int32_t)S.ww, (int32_t)S.wh, S.dzo, S.dyup, S.dswz, (int32_t)S.did};
    fwrite("NFGD", 1, 4, f); uint32_t ver = 2; fwrite(&ver, 4, 1, f); fwrite(hd, 4, 6, f);
    double m[16]; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) m[i * 4 + j] = S.dvp.m[i][j];
    fwrite(m, 8, 16, f); fwrite(S.hmap, 1, (size_t)S.ww * S.wh * 8, f); fclose(f); dump_share(path, 0);
    S.dump_n++; S.dump_left--;
    if (S.dump_n == 1 || S.dump_n % 100 == 0 || !S.dump_left) VLOG("S2NFG: %d training frames written to %s%s", S.dump_n, S.dump_dir, S.dump_left ? "" : " (the dump is done: generated frames from here on)");
}

// ---------- the build (a thread of its own: the helper compiles the network in seconds) ----------
// A buffer the GPU alone uses in place of a shared one (no NPU): mapped, for its first contents
static int own_buffer(size_t n, vka_fd_memory *m) {
    memset(m, 0, sizeof *m); m->fd = -1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &m->buf);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, m->buf, &mr);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, hv | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, hv, 0);
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &m->mem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, m->buf, m->mem, 0);
    if (!r) r = vk.vkMapMemory(V.dev, m->mem, 0, VK_WHOLE_SIZE, 0, &m->mapped);
    if (!r) return 1;
    if (m->buf) vk.vkDestroyBuffer(V.dev, m->buf, NULL);
    if (m->mem) vk.vkFreeMemory(V.dev, m->mem, NULL);
    memset(m, 0, sizeof *m); m->fd = -1;
    snprintf(S.fail, sizeof S.fail, "a buffer of %zu bytes was not made (%d)", n, r);
    return 0;
}
// The network on the NPU: the helper's session, the shared buffers, the graph, the exec connection. 0: S.fail says why (S.a and S.b may be made: usable without the NPU)
static int npu_build(const char *sock, const char *libdir, double t0) {
    char v[64];
    s2_hello hm; memset(&hm, 0, sizeof hm); hm.h.type = S2_HELLO;
    snprintf(hm.libdir, sizeof hm.libdir, "%s", libdir);
    snprintf(hm.power, sizeof hm.power, "burst"); vka_env_str("DM_VK_NDSR_NPU_POWER", hm.power, sizeof hm.power);
    hm.sharp = (float)VKA_ENVF("DM_VK_NDSR_NPU_SHARP", 0.5);
    vka_env_str("DM_VK_NDSR_NPU_WEIGHTS", hm.weights, sizeof hm.weights);   // (S2NSR's, as its own HELLO sends them: whichever session comes first sets them up)
    if (vka_env_str("DM_VK_NDSR_NPU_NET", v, sizeof v) && (v[0] == 's' || v[0] == 'm' || v[0] == 'l') && strcmp(v, "sharpen")) hm.net = v[0];
    S.ctl = helper_connect(sock);
    if (S.ctl < 0) { snprintf(S.fail, sizeof S.fail, "the NPU helper (S2nsrService, socket %s) did not answer in 10 s", sock); return 0; }
    s2_reply hr;
    if (!helper_ask(S.ctl, &hm, sizeof hm, NULL, 0, &hr)) return 0;
    if (!hr.ok) { snprintf(S.fail, sizeof S.fail, "%s", hr.text); return 0; }
    // The buffers the GPU and the NPU share: A (8 bytes a work texel), B (4)
    vka_ahb_fns f; char why[200];
    if (!vka_ahb_load(vk.vkGetDeviceProcAddr, V.dev, &f)) { snprintf(S.fail, sizeof S.fail, "the driver gives no hardware buffer import (VK_ANDROID_external_memory_android_hardware_buffer)"); return 0; }
    if (vka_ahb_create(&f, NULL, V.pd, V.dev, S.abytes, 0, VKA_AHB_CPU_OFTEN, &S.a, why, sizeof why) || vka_ahb_create(&f, NULL, V.pd, V.dev, S.bbytes, 0, VKA_AHB_CPU_OFTEN, &S.b, why, sizeof why)) {
        snprintf(S.fail, sizeof S.fail, "a hardware buffer for the NPU: %s", why); return 0; }
    // The helper: the buffers, the network, the exec connection
    int fds[2] = {S.a.fd, S.b.fd};
    s2_fg_bufs bm; memset(&bm, 0, sizeof bm); bm.h.type = S2_FG_BUFS; bm.abytes = S.abytes; bm.bbytes = S.bbytes;
    s2_reply br;
    if (!helper_ask(S.ctl, &bm, sizeof bm, fds, 2, &br)) return 0;
    if (!br.ok) { snprintf(S.fail, sizeof S.fail, "%s", br.text); return 0; }
    s2_fg_graph gm; memset(&gm, 0, sizeof gm); gm.h.type = S2_FG_GRAPH; gm.w = S.ww; gm.hgt = S.wh; snprintf(gm.weights, sizeof gm.weights, "%s", S.wfile);
    s2_reply gr;
    if (!helper_ask(S.ctl, &gm, sizeof gm, NULL, 0, &gr)) return 0;
    if (!gr.ok) { snprintf(S.fail, sizeof S.fail, "the network: %s", gr.text); return 0; }
    S.trained = gr.trained;
    S.exe = helper_connect(sock);
    s2_hdr am = {S2_ATTACH, S2NSR_PROTO}; s2_reply ar;
    if (S.exe < 0 || !helper_ask(S.exe, &am, sizeof am, NULL, 0, &ar) || !ar.ok) { if (S.exe < 0) snprintf(S.fail, sizeof S.fail, "the NPU helper's exec connection was refused"); return 0; }
    VLOG("S2NFG (DM_S2NFG=1): QNN %s API %u.%u, %s power; the network %s at %ux%u: %u layers, %u ops, %.2f GMAC, compiled on the phone in %.0f ms; ready %.0f ms after the first frame",
         hr.provider, hr.api_major, hr.api_minor, hr.power, S.trained ? "trained" : "stand-in (no weights: its output zero, the GPU's alignment alone)", S.ww, S.wh,
         gr.layers, gr.nops, gr.gmac, gr.ms, ms_now() - t0);
    if (S.trained) VLOG("S2NFG: weights %s", S.wfile);
    return 1;
}
static int build(void) {
    double t0 = ms_now();
    char sock[128] = "", libdir[400], v[64];
    if (V.props.limits.maxPushConstantsSize < sizeof(nfg_pc)) { snprintf(S.fail, sizeof S.fail, "the GPU's push constants hold %u bytes, the passes need %zu", V.props.limits.maxPushConstantsSize, sizeof(nfg_pc)); return 0; }
    S.ww = 640; S.wh = 360;
    if (vka_env_str("DM_S2NFG_SIZE", v, sizeof v)) { unsigned w = 0, h = 0; if (sscanf(v, "%ux%u", &w, &h) == 2 && w >= 64 && h >= 64 && w <= 1920 && h <= 1088) { S.ww = w; S.wh = h; } }
    S.ww = (S.ww + 7) & ~7u; S.wh = (S.wh + 7) & ~7u;   // (two stride-2 layers and their up-adds: a multiple of 4; 8 for the GPU's groups)
    S.abytes = (size_t)S.ww * S.wh * 8; S.bbytes = (size_t)S.ww * S.wh * 4;
    // The network: only with trained weights, or asked for without them (DM_S2NFG_NPU=1); its output would be zero otherwise, NPU time and power for nothing
    const char *tmp = getenv("TMPDIR");
    if (!vka_env_str("DM_VK_NDSR_NPU_DIR", libdir, sizeof libdir)) snprintf(libdir, sizeof libdir, "%s/qnn", tmp ? tmp : ".");
    if (!vka_env_str("DM_S2NFG_WEIGHTS", S.wfile, sizeof S.wfile)) {
        snprintf(S.wfile, sizeof S.wfile, "%s/s2nfg-%s.nfgw", libdir, DM_GAME_ID ? DM_GAME_ID : "");
        if (!DM_GAME_ID || access(S.wfile, R_OK)) snprintf(S.wfile, sizeof S.wfile, "%s/s2nfg.nfgw", libdir);
    }
    int ask = VKA_ENV("DM_S2NFG_NPU", -1);
    if (ask > 0 || (ask < 0 && !access(S.wfile, R_OK))) {
        if (!vka_env_str("DM_VK_NDSR_NPU_SOCK", sock, sizeof sock)) snprintf(S.fail, sizeof S.fail, "no NPU helper (DM_VK_NDSR_NPU_SOCK: the launcher starts it where S2NSR is offered for the game)");
        else S.npu = npu_build(sock, libdir, t0);
        if (!S.npu) {
            VRED("S2NFG: the network does not run (%s): the GPU's alignment alone", S.fail);
            if (S.exe >= 0) { close(S.exe); S.exe = -1; }
            if (S.ctl >= 0) { close(S.ctl); S.ctl = -1; }
            S.fail[0] = 0; S.trained = 0;
        }
    }
    if ((!S.a.buf && !own_buffer(S.abytes, &S.a)) || (!S.b.buf && !own_buffer(S.bbytes, &S.b))) return 0;
    memset(S.b.mapped, 0x80, S.bbytes);   // (a residual of zero, the blend at its prior: DM_S2NFG_NPU=0, or a run that failed)
    memset(S.a.mapped, 0, S.abytes);      // (the HUD mask starts empty: PASS 0 keeps it in A from frame to frame)
    // The descriptors and pipelines: the capture's (0 the depth, 1 the record) and the alignment's and composition's (fsr/s2nfg.comp)
    VkDescriptorSetLayoutBinding cb_[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutBinding mb_[7];
    for (int i = 0; i < 7; i++) mb_[i] = (VkDescriptorSetLayoutBinding){(uint32_t)i, i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i < 6 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo cli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = cb_}, mli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 7, .pBindings = mb_};
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, NREC + 16}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, NREC + 4}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NREC + 4, .poolSizeCount = 3, .pPoolSizes = ps};
    VkSamplerCreateInfo sn = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0}, sl = sn;
    sl.magFilter = sl.minFilter = VK_FILTER_LINEAR;
    if (vk.vkCreateDescriptorSetLayout(V.dev, &cli, NULL, &S.cdsl) || vk.vkCreateDescriptorSetLayout(V.dev, &mli, NULL, &S.mdsl) || vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &S.pool) ||
        vk.vkCreateSampler(V.dev, &sn, NULL, &S.nearest) || vk.vkCreateSampler(V.dev, &sl, NULL, &S.linear)) { snprintf(S.fail, sizeof S.fail, "the descriptors' objects were not made"); return 0; }
    VkPushConstantRange cpr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cap_pc)}, mpr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(nfg_pc)};
    VkPipelineLayoutCreateInfo cpli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &S.cdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &cpr};
    VkPipelineLayoutCreateInfo mpli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &S.mdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &mpr};
    if (vk.vkCreatePipelineLayout(V.dev, &cpli, NULL, &S.cpl) || vk.vkCreatePipelineLayout(V.dev, &mpli, NULL, &S.mpl)) { snprintf(S.fail, sizeof S.fail, "the pipeline layouts were not made"); return 0; }
    VkDescriptorSetLayout ls[NREC + 4]; VkDescriptorSet sets[NREC + 4];
    for (int i = 0; i < NREC + 4; i++) ls[i] = i < NREC ? S.cdsl : S.mdsl;
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = S.pool, .descriptorSetCount = NREC + 4, .pSetLayouts = ls};
    if (vk.vkAllocateDescriptorSets(V.dev, &dai, sets)) { snprintf(S.fail, sizeof S.fail, "the descriptor sets were not made"); return 0; }
    for (int i = 0; i < NREC; i++) S.rec[i].set = sets[i];
    for (int i = 0; i < 4; i++) S.mset[i >> 1][i & 1] = sets[NREC + i];
    struct { const uint32_t *code; size_t n; VkPipelineLayout pl; int32_t pass; VkPipeline *out; } pp[3] = {
        {vka_s2nfg_cap, sizeof vka_s2nfg_cap, S.cpl, 0, &S.cap}, {vka_s2nfg, sizeof vka_s2nfg, S.mpl, 0, &S.pre}, {vka_s2nfg, sizeof vka_s2nfg, S.mpl, 1, &S.comp}};
    for (int i = 0; i < 3; i++) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = pp[i].n, .pCode = pp[i].code}; VkShaderModule m = VK_NULL_HANDLE;
        if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &m)) { snprintf(S.fail, sizeof S.fail, "a shader module was not made"); return 0; }
        VkSpecializationMapEntry se = {0, 0, 4}; VkSpecializationInfo spi = {1, &se, 4, &pp[i].pass};
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pp[i].pl,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main", .pSpecializationInfo = i ? &spi : NULL}};
        VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, pp[i].out);
        vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) { snprintf(S.fail, sizeof S.fail, "a pipeline was not made (%d)", r); return 0; }
    }
    for (int i = 0; i < NREC; i++)
        if (!image(VK_FORMAT_R32_SFLOAT, S.ww, S.wh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &S.rec[i].img, &S.rec[i].mem, &S.rec[i].view)) { snprintf(S.fail, sizeof S.fail, "the depth records were not made"); return 0; }
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2};
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    if (vk.vkCreateCommandPool(V.dev, &cpi, NULL, &S.cpool) || (cai.commandPool = S.cpool, vk.vkAllocateCommandBuffers(V.dev, &cai, S.ccb)) ||
        vk.vkCreateFence(V.dev, &fci, NULL, &S.cfence[0]) || vk.vkCreateFence(V.dev, &fci, NULL, &S.cfence[1])) { snprintf(S.fail, sizeof S.fail, "the composition's command buffers were not made"); return 0; }
    for (int p = 0; p < 2; p++) S.crec[p][0] = S.crec[p][1] = -1;
    if (!S.npu) VLOG("S2NFG: the GPU's alignment alone at %ux%u, no network (no trained weights%s); ready %.0f ms after the first frame", S.ww, S.wh, ask == 0 ? ", DM_S2NFG_NPU=0" : "", ms_now() - t0);
    return 1;
}
static void *build_thread(void *arg) {
    (void)arg;
    int ok = build();
    if (!ok) VRED("S2NFG (DM_S2NFG=1): %s: no generated frames", S.fail);
    atomic_store(&S.state, ok ? 2 : -1);
    return NULL;
}
static int ready(void) {   // the build started on the first call; 1 once it is done
    int st = atomic_load(&S.state);
    if (st == 0) {
        int exp = 0;
        if (atomic_compare_exchange_strong(&S.state, &exp, 1)) {
            pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&th, &at, build_thread, NULL)) { atomic_store(&S.state, -1); VRED("S2NFG: the build thread was not started"); }
            else { pthread_setname_np(th, "vk-nfg-build"); VLOG("S2NFG (DM_S2NFG=1): building"); }
        }
        return 0;
    }
    return st == 2;
}
int vka_s2nfg_status(char *buf, int n) { int st = atomic_load(&S.state); if (buf && n > 0) snprintf(buf, (size_t)n, "%s", st < 0 ? S.fail : st == 2 ? "ready" : "building"); return st; }

// ---------- the capture (replay thread, agl's NDSR dispatch) ----------
// The stored depth at <planes> times the near plane's distance (what is nearer is left out: the character the game hides from a close camera), from the view-projection
// alone: clip z = al w + be, so the depth is al + be / w. No perspective in it, or planes 0: nothing is nearer
static void near_cut(const vka_m4 *vp, int zo, double planes, cap_pc *pc) {
    const double *z = vp->m[2], *w = vp->m[3]; double ww = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
    pc->rev = 0; pc->cut = -1e30f; pc->far_d = 1;
    if (!(ww > 1e-12)) return;
    double al = (z[0] * w[0] + z[1] * w[1] + z[2] * w[2]) / ww, be = z[3] - al * w[3]; int rev = be > 0;
    pc->rev = rev; if (rev) pc->cut = 1e30f;
    if (!(planes > 1)) return;
    double wn = be / ((rev ? 1.0 : zo ? 0.0 : -1.0) - al);
    if (!(wn > 0) || !isfinite(wn)) return;
    double c = al + be / (planes * wn), f = al + be / (100 * planes * wn);
    pc->cut = (float)(zo ? c : 0.5 * c + 0.5); pc->far_d = (float)(zo ? f : 0.5 * f + 0.5);
}
void vka_s2nfg_capture(VkCommandBuffer cb, const vka_npu_cam *cam, uint32_t dw, uint32_t dh) {
    if (!vka_s2nfg_on() || !ready() || !cam || !cam->have || !cam->depth) return;
    pthread_mutex_lock(&S.mu);
    // The next record not read by a generated frame in flight (at most 4 are: two compositions of two records each). A busy one is passed over, not waited for: its
    // id is skipped, so the next frame does not ask for it again (it stayed busy until a generated frame released it, and none came without new records)
    uint64_t id = S.rec_n + 1; rec_t *r = &S.rec[id % NREC];
    for (int k = 0; k < NREC && atomic_load(&r->busy); k++) { id++; r = &S.rec[id % NREC]; }
    if (atomic_load(&r->busy)) { pthread_mutex_unlock(&S.mu); static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("S2NFG: every depth record is read by a generated frame: this frame has none"); return; }
    S.rec_n = id; r->id = 0;   // (written: not usable until the record below is done)
    VkDescriptorImageInfo di = {S.nearest, cam->depth, VK_IMAGE_LAYOUT_GENERAL}, oi = {VK_NULL_HANDLE, r->view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = r->set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = r->set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &oi}};
    vk.vkUpdateDescriptorSets(V.dev, 2, w, 0, NULL);
    vka_barrier(cb);
    if (!r->inited) { to_general(cb, r->img); r->inited = 1; }
    cap_pc pc = {{(int32_t)S.ww, (int32_t)S.wh}, {(int32_t)dw, (int32_t)dh}, 0, 0, 0, 0};
    near_cut(&cam->vp, cam->zero_one, VKA_ENVF("DM_S2NFG_NEAR", 6.0), &pc);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.cap);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.cpl, 0, 1, &r->set, 0, NULL);
    vk.vkCmdPushConstants(cb, S.cpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, (S.ww + 7) / 8, (S.wh + 7) / 8, 1);
    vka_barrier(cb);
    r->vp = cam->vp; r->zo = cam->zero_one; r->yup = cam->yup; r->id = id;
    atomic_store(&S.rec_last, id);
    pthread_mutex_unlock(&S.mu);
}
uint64_t vka_s2nfg_stamp(void) { return atomic_load(&S.rec_last); }

// ---------- the present thread ----------
static void fin_free(fin_t *f) { image_free(&f->img, &f->mem, &f->view); f->w = f->h = 0; f->inited = 0; }
// The reprojection from a source frame's clip space (vp) to the generated frame's (g), as fsr/s2nfg.comp takes it
static int reproj(const vka_m4 *vp, const vka_m4 *g, int zo, float out[16]) { return vka_tsr_reproj(vp, g, zo, out); }
enum { NG_OFF, NG_NOREC, NG_NOPREV, NG_SIZE, NG_CAM, NG_FMT };   // why a frame has no generated one (S.nogen)

// The records a finished composition read, released (present thread): as soon as its fence is signalled, not at the next composition of its parity, which may never
// come once generation stops (the records stayed busy, and with them the slots the replay's captures need)
static void release_done(void) {
    for (int p = 0; p < 2; p++) {
        if (S.crec[p][0] < 0 && S.crec[p][1] < 0) continue;
        if (vk.vkWaitForFences(V.dev, 1, &S.cfence[p], VK_TRUE, 0) != VK_SUCCESS) continue;
        for (int k = 0; k < 2; k++) if (S.crec[p][k] >= 0) { atomic_fetch_sub(&S.rec[S.crec[p][k]].busy, 1); S.crec[p][k] = -1; }
    }
}

int vka_s2nfg_record(VkCommandBuffer cb, vka_img *im, int cx, int cy, int cw, int ch, uint64_t stamp, int want, vka_img **gen, int *after) {
    *gen = NULL; *after = 0;
    if (!ready() || cw <= 0 || ch <= 0) return 0;
    release_done();
    // The window texture's bytes as they are into our image: a copy for the 32-bit RGBA / BGRA layouts (B and R swapped in the shader), a blit for any other format
    VkFormat wf = im->f.vk; int swz = 0, raw = 0;
    switch (wf) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: raw = 1; break;
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: raw = 1; swz = 1; break;
    default: break;
    }
    VkFormatProperties fp = {0}; vk.vkGetPhysicalDeviceFormatProperties(V.pd, wf, &fp);
    if (!im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->samples != 1 || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !(fp.optimalTilingFeatures & (raw ? VK_FORMAT_FEATURE_TRANSFER_SRC_BIT : VK_FORMAT_FEATURE_BLIT_SRC_BIT))) {
        VRED_ONCE("S2NFG: the window texture (VkFormat %d) cannot be copied: no generated frames", wf); S.nogen[NG_FMT]++; return 0; }
    S.fi ^= 1; fin_t *cur = &S.fin[S.fi], *prv = &S.fin[S.fi ^ 1];
    if (cur->w != (uint32_t)cw || cur->h != (uint32_t)ch) {
        vka_queue_idle();   // (the image may still be read by an earlier generated frame)
        fin_free(cur);
        if (!image(VK_FORMAT_R8G8B8A8_UNORM, (uint32_t)cw, (uint32_t)ch, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &cur->img, &cur->mem, &cur->view)) return 0;
        cur->w = (uint32_t)cw; cur->h = (uint32_t)ch;
    }
    if (!S.out || S.out->w != (uint32_t)cw || S.out->h != (uint32_t)ch) {
        vka_queue_idle();
        if (out_view) { vk.vkDestroyImageView(V.dev, out_view, NULL); out_view = VK_NULL_HANDLE; }
        if (S.out) { vka_tex_drop(S.out); S.out = NULL; }
        if (!(S.out = out_image((uint32_t)cw, (uint32_t)ch))) return 0;
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = S.out->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (vk.vkCreateImageView(V.dev, &vi, NULL, &out_view)) { vka_tex_drop(S.out); S.out = NULL; return 0; }
        to_general(cb, S.out->img);
    }
    if (!cur->inited) { to_general(cb, cur->img); cur->inited = 1; }
    vka_barrier(cb);   // the replay's writes to the window texture, earlier generated frames' reads of our images
    if (raw) {
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {cx, cy, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)cw, (uint32_t)ch, 1}};
        vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, cur->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else {
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {cw, ch, 1}}};
        vk.vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, cur->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    }
    cur->swz = swz;
    // The records of this frame (the fill's stamp) and the one before
    pthread_mutex_lock(&S.mu);
    rec_t *rn = stamp ? &S.rec[stamp % NREC] : NULL, *rp = S.prev_rec ? &S.rec[S.prev_rec % NREC] : NULL;
    if (rn && rn->id != stamp) rn = NULL;
    if (rp && rp->id != S.prev_rec) rp = NULL;
    int why = !want ? NG_OFF : !rn ? NG_NOREC : !rp || rp == rn || !prv->inited ? NG_NOPREV : prv->w != cur->w || prv->h != cur->h || prv->swz != cur->swz ? NG_SIZE : -1;
    nfg_pc pc; memset(&pc, 0, sizeof pc);
    int mode = VKA_ENV("DM_S2NFG_MODE", 0) != 0;
    if (why < 0) {
        vka_m4 g;
        for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++)
            g.m[i][j] = mode ? 0.5 * (rn->vp.m[i][j] + rp->vp.m[i][j]) : rn->vp.m[i][j] + 0.5 * (rn->vp.m[i][j] - rp->vp.m[i][j]);
        if (rn->zo != rp->zo || !reproj(&rn->vp, &g, rn->zo, pc.r0) || !reproj(&rp->vp, &g, rp->zo, pc.r1) || !reproj(&rn->vp, &rp->vp, rn->zo, pc.rnp)) why = NG_CAM;
    }
    if (why < 0) {   // (the stored depth at infinity: clip z = al w + be, as near_cut)
        const double *z = rn->vp.m[2], *w = rn->vp.m[3]; double al = (z[0] * w[0] + z[1] * w[1] + z[2] * w[2]) / (w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        pc.zinf = (float)(rn->zo ? al : 0.5 * al + 0.5); pc.zo = rn->zo;
    }
    S.prev_rec = rn ? rn->id : 0;
    // DM_S2NFG_DUMP=<n>: n training frames, live (ctl.txt "env DM_S2NFG_DUMP=<n>" starts one where the player stands; a new n starts another, 0 stops it)
    int dreq = VKA_ENV("DM_S2NFG_DUMP", 0);
    if (dreq != S.dump_req) { S.dump_req = dreq; if (dreq <= 0) S.dump_left = 0; else if (!S.hb) dump_init(dreq); else { S.dump_left = dreq; VLOG("S2NFG: DM_S2NFG_DUMP: %d more training frames into %s", dreq, S.dump_dir); } }
    if (S.dump_left > 0) { if (rn && !S.dpend) dump_record(cb, cur, rn); pthread_mutex_unlock(&S.mu); return 0; }   // (DM_S2NFG_DUMP: real frames only)
    if (why >= 0) {
        S.nogen[why]++;
        pthread_mutex_unlock(&S.mu);
        static uint64_t calls, gens_then;   // (every 600 game frames without a generated one: why, so a stop shows in the log)
        if (++calls % 600 == 0) { if (S.gens == gens_then) VLOG("S2NFG: no generated frame in the last 600 game frames (%llu so far): not asked %llu, no record %llu, no previous %llu, another size %llu, no camera %llu",
            (unsigned long long)S.gens, (unsigned long long)S.nogen[NG_OFF], (unsigned long long)S.nogen[NG_NOREC], (unsigned long long)S.nogen[NG_NOPREV], (unsigned long long)S.nogen[NG_SIZE], (unsigned long long)S.nogen[NG_CAM]); gens_then = S.gens; }
        return 0;
    }
    atomic_fetch_add(&rn->busy, 1); atomic_fetch_add(&rp->busy, 1);
    S.prN = (int)(rn - S.rec); S.prP = (int)(rp - S.rec);
    pthread_mutex_unlock(&S.mu);
    pc.wsz[0] = (int32_t)S.ww; pc.wsz[1] = (int32_t)S.wh; pc.fsz[0] = cw; pc.fsz[1] = ch; pc.yup = rn->yup; pc.swz = swz;
    // (DM_S2NFG_GUARD: on with trained weights too: the first ones, which got the guard as an input to decide from, drew Link twice without it when the camera turned)
    pc.dbg = VKA_ENV("DM_S2NFG_DEBUG", 0); pc.guard = VKA_ENV("DM_S2NFG_GUARD", 1) != 0; pc.prior = mode ? 0.5f : 0.0f; pc.strength = (float)VKA_ENVF("DM_S2NFG_STRENGTH", 1.0);
    pc.hudmove = (float)VKA_ENVF("DM_S2NFG_HUD_MOVE", 2.0); pc.huddiff = (float)VKA_ENVF("DM_S2NFG_HUD_DIFF", 0.02);
    // The alignment (PASS 0) into A, made visible to the NPU (the host domain is the nearest the API names)
    S.par ^= 1;
    VkDescriptorSet set = S.mset[S.par][0];
    VkDescriptorImageInfo ii[4] = {{S.linear, cur->view, VK_IMAGE_LAYOUT_GENERAL}, {S.linear, prv->view, VK_IMAGE_LAYOUT_GENERAL},
                                   {S.nearest, rn->view, VK_IMAGE_LAYOUT_GENERAL}, {S.nearest, rp->view, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo ba = {S.a.buf, 0, S.abytes}, bb = {S.b.buf, 0, S.bbytes};
    VkDescriptorImageInfo oi = {VK_NULL_HANDLE, out_view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[7];
    for (int k = 0; k < 2; k++) {   // (both of this parity's sets: the composition's reads the same)
        for (int i = 0; i < 7; i++) w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S.mset[S.par][k], .dstBinding = (uint32_t)i, .descriptorCount = 1,
            .descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i < 6 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = i < 4 ? &ii[i] : i == 6 ? &oi : NULL, .pBufferInfo = i == 4 ? &ba : i == 5 ? &bb : NULL};
        if (k == 1) {   // (the composition: its descriptors are written now, the set's last use, two frames back, is done: cfence[par] is waited for before its next use)
            for (VkResult r; !vka_hung() && (r = vk.vkWaitForFences(V.dev, 1, &S.cfence[S.par], VK_TRUE, 100000000ull)) == VK_TIMEOUT;) {}
        }
        vk.vkUpdateDescriptorSets(V.dev, 7, w, 0, NULL);
    }
    vka_barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.pre);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.mpl, 0, 1, &set, 0, NULL);
    vk.vkCmdPushConstants(cb, S.mpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, (S.ww + 7) / 8, (S.wh + 7) / 8, 1);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    S.pc = pc; S.pend = 1;
    *gen = S.out; *after = !mode;
    return 1;
}
void vka_s2nfg_submitted(VkFence fence, int ok) {
    if (S.dpend) { if (ok) dump_write(fence); else S.dpend = 0; }
    if (!S.pend) return;
    if (ok) { S.pfence = fence; return; }
    S.pend = 0; atomic_fetch_sub(&S.rec[S.prN].busy, 1); atomic_fetch_sub(&S.rec[S.prP].busy, 1);
}
int vka_s2nfg_pending(void) { return S.pend; }

int vka_s2nfg_finish(void) {
    if (!S.pend) return 0;
    S.pend = 0;
    double t0 = ms_now();
    // The alignment done on the GPU (A written), bounded as frame generation's own waits
    for (VkResult w; !vka_hung() && (w = vk.vkWaitForFences(V.dev, 1, &S.pfence, VK_TRUE, 100000000ull)) == VK_TIMEOUT;) {}
    double t1 = ms_now();
    int ok = !vka_hung();
    // The network: A into B. DM_S2NFG_NPU=0: skipped, B set to the zero residual (turned off live, it would keep the last run's)
    double npu = 0;
    if (ok && S.npu && VKA_ENV("DM_S2NFG_NPU", 1)) {
        s2_hdr m = {S2_FG_EXEC, S2NSR_PROTO}; s2_reply r;
        if (!helper_ask(S.exe, &m, sizeof m, NULL, 0, &r) || !r.ok) {
            S.npu_fail++;
            if (S.npu_fail <= 4) VRED("S2NFG: the network's run failed (%s): the frame has the GPU's alignment alone", S.fail[0] ? S.fail : r.text);
            memset(S.b.mapped, 0x80, S.bbytes);
        } else npu = r.ms;
    } else if (ok && S.npu) memset(S.b.mapped, 0x80, S.bbytes);   // (no network at all: B is never written after the build)
    double t2 = ms_now();
    // The composition (PASS 1) at the full size into the output, on the queue behind everything before (the presents of the earlier generated frames read the output)
    int p = S.par; VkCommandBuffer cb = S.ccb[p];
    for (VkResult w; ok && !vka_hung() && (w = vk.vkWaitForFences(V.dev, 1, &S.cfence[p], VK_TRUE, 100000000ull)) == VK_TIMEOUT;) {}
    for (int k = 0; k < 2; k++) if (S.crec[p][k] >= 0) { atomic_fetch_sub(&S.rec[S.crec[p][k]].busy, 1); S.crec[p][k] = -1; }   // (the composition two frames back is done)
    if (ok) {
        vk.vkResetFences(V.dev, 1, &S.cfence[p]);
        vk.vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vk.vkBeginCommandBuffer(cb, &bi);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.comp);
        vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.mpl, 0, 1, &S.mset[p][1], 0, NULL);
        vk.vkCmdPushConstants(cb, S.mpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof S.pc, &S.pc);
        vk.vkCmdDispatch(cb, ((uint32_t)S.pc.fsz[0] + 7) / 8, ((uint32_t)S.pc.fsz[1] + 7) / 8, 1);
        VkMemoryBarrier me = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &me, 0, NULL, 0, NULL);
        vk.vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        pthread_mutex_lock(&V.qmu);
        VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, S.cfence[p]);
        pthread_mutex_unlock(&V.qmu);
        if (r) {
            ok = 0; VRED_ONCE("S2NFG: the composition's submission: %d", r);
            vk.vkDestroyFence(V.dev, S.cfence[p], NULL); VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT}; vk.vkCreateFence(V.dev, &fci, NULL, &S.cfence[p]);
        }
    }
    if (ok) { S.crec[p][0] = S.prN; S.crec[p][1] = S.prP; }   // (released once this composition is done)
    else { atomic_fetch_sub(&S.rec[S.prN].busy, 1); atomic_fetch_sub(&S.rec[S.prP].busy, 1); }
    double t3 = ms_now();
    if (ok) {
        S.gens++; S.npu_ms += npu; if (npu > S.npu_max) S.npu_max = npu; S.wait_ms += t1 - t0; S.fin_ms += t3 - t0;
        if (S.gens == 1 || S.gens % 300 == 0) {
            double n = S.gens == 1 ? 1 : 300;
            VLOG("S2NFG: %llu generated frames (%s, %s): the NPU %.2f ms a frame on average (%.2f at most), the wait for the GPU's alignment %.2f ms, the generated frame ready "
                 "%.2f ms after the real one was handed on; game frames without one since: no record %llu, no previous %llu, another size %llu, no camera %llu; %llu NPU runs failed",
                 (unsigned long long)S.gens, S.pc.prior > 0.25f ? "interpolation" : "extrapolation", S.trained ? "trained network" : S.npu ? "stand-in network" : "no network", S.npu_ms / n, S.npu_max, S.wait_ms / n, S.fin_ms / n,
                 (unsigned long long)S.nogen[NG_NOREC], (unsigned long long)S.nogen[NG_NOPREV], (unsigned long long)S.nogen[NG_SIZE], (unsigned long long)S.nogen[NG_CAM], (unsigned long long)S.npu_fail);
            S.npu_ms = S.npu_max = S.wait_ms = S.fin_ms = 0; memset(S.nogen, 0, sizeof S.nogen);
        }
    }
    (void)t2;
    return ok;
}
#endif
