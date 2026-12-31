// S2NSR (Swap2-Neural Super Resolution), our upscaler on the Hexagon NPU in agl's NDSR slot (DM_VK_NDSR=npu, or s2nsr): the GPU's side. Qualcomm's QNN runtime, which
// runs the network, is proprietary, so it is never loaded in this process: the NPU helper (android/s2nsr/s2nsr_helper.c, libs2nsr.so in the app's :npu process,
// started by the launcher: S2nsrService) builds and runs the networks, and this file talks to it over a Unix socket (s2nsr_proto.h, DM_VK_NDSR_NPU_SOCK). After
// GameNative's FSR 4.1 Lite on the NPU (an idea only: Winlator-NeuralScale is GPL-3.0; nothing of it is here) and the feasibility probe of 2026-12-05 on a POCO F7
// Ultra (Snapdragon 8 Elite, Hexagon v79): QNN's HTP backend runs an INT8 network of 18 GMAC at 1536x864 in 1.9 ms, but a resize by 4/3 on the NPU costs 7 ms, so the
// NPU works at the input's size only and gives a correction (a residual, in the sqrt domain the light upscaler's input has); the GPU does the upscale and adds it.
// The frame, at the NDSR dispatch (fsr/ndsr_npu.comp):
//   GPU: the input packed as RGBA8 into buffer A (an AHardwareBuffer the NPU reads too: its dma-buf sent to the helper once, registered with QNN as ION memory, no copy), event E1 set
//   host: a worker thread sees E1 and asks the helper to run the network from A into buffer B (another AHardwareBuffer); on its answer it sets event E2
//   GPU: EASU plus a residual into a work image, copied into the network's output; event E3 set (diagnostics). The residual:
//     default: the newest one the NPU has finished (an earlier frame's, usually the one before): the GPU never waits for the NPU, the NPU runs beside the GPU's next
//       work; on motion it is reprojected by the camera (DM_VK_NDSR_NPU_WARP)
//     DM_VK_NDSR_NPU_WAIT=1: this frame's own: the GPU waits for E2 (vkCmdWaitEvents, HOST stage, as the replay's gate events do, vka_exec.c) and idles for the NPU's time
// Four slots (A, B, E1-E3, a descriptor set): a slot is free once the worker is done with it, the GPU is past its submission and past every frame that read its B
// (vka_rp_post_done), and it is not the newest result; a frame with no free slot runs EASU. The worker serves whichever pending slot's E1 comes first (the queue scheduler
// may run a later-recorded command buffer first).
// The network (the helper's): a fixed sharpening of the input, or with DM_VK_NDSR_NPU_NET = s | m | l a stand-in body of the probe's sizes (4.6 / 18 / 52 GMAC) whose
// result is zero (cost only); or, when its weights file is there, the trained network (fsr/ndsr_npu_train.py, from DM_VK_NDSR_DUMP's pairs of agl's own network):
// 3x3 convolutions at the input's size to a residual on a 2x grid, added by the GPU to a bicubic upscale (fsr/ndsr_npu.comp PASS 2).
// Switches (read when the network is built, once per process): DM_VK_NDSR_NPU_SOCK = the helper's socket (the launcher sets it); DM_VK_NDSR_NPU_DIR = QNN's libraries'
// folder for the helper (default $TMPDIR/qnn, where the launcher unpacks them: S2nsr.java); DM_VK_NDSR_NPU_NET = sharpen (default) | s | m | l; DM_VK_NDSR_NPU_SHARP = the
// sharpening amount (0.5); DM_VK_NDSR_NPU_STRENGTH = the residual's weight in the output (1); DM_VK_NDSR_NPU_POWER = burst (default: the NPU held at its top clock) |
// turbo | nom | svs (that clock, asleep between frames) | default (QNN's DCVS); DM_VK_NDSR_NPU_WEIGHTS = the trained network's file (default
// <DM_VK_NDSR_NPU_DIR>/ndsr-<title ID>.ndsw, else ndsr.ndsw there); DM_VK_NDSR_NPU_WAIT = 1: the GPU waits for each frame's own result; DM_VK_NDSR_NPU_SIZE = one network
// of that size (default: the first input's, a larger one built when the input grows). The log: the build (its time), then the NPU's time and the GPU's wait every 300 frames
#include "vka_npu.h"
#include "game_profile.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "vka_fd_alias.h"
#include "vka_ahb_alias.h"
#include "vka_dlss.h"
#include "vka_ndsr.h"
#include "vka_ndsr_npu_spv.h"
#include "s2nsr_proto.h"

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

enum { NSLOT = S2_NSLOT };
typedef struct {
    vka_fd_memory a, b;  // A and B (their dma-bufs registered with each of the helper's networks)
    VkEvent e1, e2, e3; VkDescriptorSet set;
    int used;            // recorded at least once (E3 says when the GPU is past it)
    int pending;         // recorded, its E1 not yet answered by the worker
    int inflight;        // its submission not yet done on the GPU (vka_rp_post_done clears it)
    int readers;         // the frames in flight whose compose pass reads its B (the default mode)
    uint64_t seq;        // the frame it was recorded in (N.seq)
    int gi;              // the network its A was packed for (N.G: A and B are laid out at that network's width)
    uint32_t iw, ih;     // that frame's input size (the trained network's residual of another size is sampled at its own size; the untrained one's is not used)
    float jit[2];        // that frame's jitter (vka_npu_dlss), in its input's texels
    int cam; vka_m4 vp;  // that frame's camera (vka_npu_cam), for the reprojection of its residual into a later frame
    double t_rec;        // when the frame was recorded (the worker's numbers, its 2 s limit)
} slot_t;
// A network the helper built for inputs up to w x h (in a QNN context of its own, with every slot's A and B registered for its shapes)
enum { NGRAPH = S2_NGRAPH };
typedef struct { int built; uint32_t w, h; } graph_t;
static struct {
    pthread_mutex_t mu;
    int state;                       // 0 not started, 1 building, 2 ready, -1 failed
    char fail[256];
    uint32_t w, h;                   // the current network's input size (G[gi]): inputs up to it run, in its top-left corner
    uint32_t cw, ch; size_t bytes, bbytes;   // the buffers' capacity (the largest network possible), the bytes of A and of B (4 per texel; 16 for the trained network's 2x2 sub-pixels)
    int fixed;                       // DM_VK_NDSR_NPU_SIZE: one network of that size, no larger one built
    graph_t G[NGRAPH]; int gi, ng, growing, nogrow;   // the networks built (G[gi] the current one; the older ones freed by the worker once no slot needs them)
    int trained;                     // the helper builds the trained network (DM_VK_NDSR_NPU_WEIGHTS): the compose pass is PASS 2
    char wfile[400];
    int ctl, exe;                    // the helper's control and exec connections (s2nsr_proto.h)
    pthread_mutex_t ctl_mu;          // one control request at a time (the build, a larger network)
    slot_t s[NSLOT]; unsigned next, npend;
    int wait;                        // DM_VK_NDSR_NPU_WAIT: the GPU waits for this frame's result
    int ndsr;                        // agl's NDSR slot has asked for the network: the DLSS slot gets none
    uint64_t seq; int latest; uint64_t latest_seq;   // the frames recorded; the slot with the newest finished result (-1: none) and its frame
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pack, compose; VkDescriptorPool pool; VkSampler smp;
    PFN_vkGetEventStatus get_ev; PFN_vkResetEvent reset_ev; PFN_vkCmdSetEvent cmd_set_ev;
    vka_dlss_wimg wimg;
    float strength;
    pthread_cond_t cv;               // the worker's wake-up: a slot recorded
    // numbers since the last log
    uint64_t frames, frames_base, skipped, late, nores, age, aged, warped; double npu_ms, wait_ms, npu_max;
    int warp;                        // DM_VK_NDSR_NPU_WARP (default 1): reproject an earlier frame's residual by the camera's motion (the trained network)
} N = {.mu = PTHREAD_MUTEX_INITIALIZER, .ctl_mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .latest = -1, .ctl = -1, .exe = -1};

// ---------- the helper: its socket, a request and its reply ----------
// A connection to the helper's abstract socket; the launcher started the helper's process as the game started, so it may still be coming up: tried for 10 s
static int helper_connect(const char *name) {
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    size_t n = strlen(name); if (n > sizeof a.sun_path - 2) n = sizeof a.sun_path - 2;
    memcpy(a.sun_path + 1, name, n);
    socklen_t al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
    for (double t0 = now_ms(); now_ms() - t0 < 10000; usleep(50000)) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        if (!connect(fd, (struct sockaddr *)&a, al)) return fd;
        close(fd);
    }
    return -1;
}
// A request (with descriptors when fds), then its reply; the helper's log lines that come first go to the log. 0: the connection failed (N.fail says so)
static int helper_ask(int fd, void *msg, size_t n, const int *fds, int nfd, s2_reply *r) {
    ((s2_hdr *)msg)->proto = S2NSR_PROTO;
    struct iovec iov = {msg, n};
    char cbuf[CMSG_SPACE(sizeof(int) * 2 * NSLOT)]; memset(cbuf, 0, sizeof cbuf);
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1};
    if (nfd) {
        mh.msg_control = cbuf; mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfd);
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfd);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfd);
    }
    if (sendmsg(fd, &mh, MSG_NOSIGNAL) != (ssize_t)n) { snprintf(N.fail, sizeof N.fail, "the NPU helper's connection failed (errno %d)", errno); return 0; }
    for (;;) {
        union { s2_hdr h; s2_reply r; s2_log l; } m;
        ssize_t k = recv(fd, &m, sizeof m, 0);
        if (k < (ssize_t)sizeof m.h) { snprintf(N.fail, sizeof N.fail, "the NPU helper's process ended (S2nsrService: its log is in the system log, tag s2nsr)"); return 0; }
        if (m.h.type == S2_LOG) { m.l.text[sizeof m.l.text - 1] = 0; if (m.l.red) VRED("S2NSR helper: %s", m.l.text); else VLOG("S2NSR helper: %s", m.l.text); continue; }
        *r = m.r; r->text[sizeof r->text - 1] = 0; r->provider[sizeof r->provider - 1] = 0; r->power[sizeof r->power - 1] = 0;
        return 1;
    }
}

static void *worker(void *arg);

// The passes' push constants (fsr/ndsr_npu.comp Pc). rsz: the size of the input the residual read was made from; warp 1: r (row-major) takes this frame's clip point
// (NDC x, y, the depth as stored, 1) to that frame's (vka_tsr_reproj), and yup is NDC y's direction
typedef struct { int32_t isz[2], osz[2], enc; float strength; int32_t stride, warp, rsz[2], yup, peak; float r[16], jit[4]; } npu_pc;
_Static_assert(sizeof(npu_pc) == 128, "npu_pc");
// G[gi]'s network for inputs up to G[gi].w x G[gi].h, built by the helper (its compile takes seconds). On the build threads; *layers: the trained network's layer count
static int make_graph(int gi, uint32_t *layers, uint32_t *nops, double *gmac, double *ms) {
    s2_graph m; memset(&m, 0, sizeof m); m.h.type = S2_GRAPH; m.gi = gi; m.w = N.G[gi].w; m.hgt = N.G[gi].h;
    s2_reply r;
    pthread_mutex_lock(&N.ctl_mu);
    int ok = helper_ask(N.ctl, &m, sizeof m, NULL, 0, &r);
    pthread_mutex_unlock(&N.ctl_mu);
    if (!ok) return 0;
    if (!r.ok) { snprintf(N.fail, sizeof N.fail, "%s", r.text); return 0; }
    *layers = r.layers; *nops = r.nops; *gmac = r.gmac; *ms = r.ms;
    return 1;
}
// The build, on a thread of its own: the helper's session (QNN's libraries, the device at its clock), the GPU's buffers, events and pipelines, the buffers sent to the
// helper, the first network
static int build(void) {
    double t0 = now_ms();
    char sock[128], v[64];
    s2_hello hm; memset(&hm, 0, sizeof hm); hm.h.type = S2_HELLO;
    if (!vka_env_str("DM_VK_NDSR_NPU_SOCK", sock, sizeof sock)) { snprintf(N.fail, sizeof N.fail, "no NPU helper (DM_VK_NDSR_NPU_SOCK: the launcher starts it where S2NSR is offered)"); return 0; }
    const char *tmp = getenv("TMPDIR");
    if (!vka_env_str("DM_VK_NDSR_NPU_DIR", hm.libdir, sizeof hm.libdir)) snprintf(hm.libdir, sizeof hm.libdir, "%s/qnn", tmp ? tmp : ".");
    snprintf(hm.power, sizeof hm.power, "burst"); vka_env_str("DM_VK_NDSR_NPU_POWER", hm.power, sizeof hm.power);
    hm.net = 0; if (vka_env_str("DM_VK_NDSR_NPU_NET", v, sizeof v) && (v[0] == 's' || v[0] == 'm' || v[0] == 'l') && strcmp(v, "sharpen")) hm.net = v[0];
    hm.sharp = (float)VKA_ENVF("DM_VK_NDSR_NPU_SHARP", 0.5);
    N.strength = (float)VKA_ENVF("DM_VK_NDSR_NPU_STRENGTH", 1.0);
    N.wait = VKA_ENV("DM_VK_NDSR_NPU_WAIT", 0) != 0;
    N.warp = VKA_ENV("DM_VK_NDSR_NPU_WARP", 1) != 0;
    // The trained network when its weights are there: DM_VK_NDSR_NPU_WEIGHTS, default <the libraries' folder>/ndsr-<title ID>.ndsw (a network trained on this game's
    // pairs: one trained on another game's can do worse than bicubic), else ndsr.ndsw there (fsr/ndsr_npu_train.py); else the stand-in
    if (!vka_env_str("DM_VK_NDSR_NPU_WEIGHTS", N.wfile, sizeof N.wfile)) {
        snprintf(N.wfile, sizeof N.wfile, "%s/ndsr-%s.ndsw", hm.libdir, DM_GAME_ID ? DM_GAME_ID : "");
        if (!DM_GAME_ID || access(N.wfile, R_OK)) snprintf(N.wfile, sizeof N.wfile, "%s/ndsr.ndsw", hm.libdir);
    }
    snprintf(hm.weights, sizeof hm.weights, "%s", N.wfile);
    N.ctl = helper_connect(sock);
    if (N.ctl < 0) { snprintf(N.fail, sizeof N.fail, "the NPU helper (S2nsrService, socket %s) did not answer in 10 s", sock); return 0; }
    s2_reply hr;
    if (!helper_ask(N.ctl, &hm, sizeof hm, NULL, 0, &hr)) return 0;
    if (!hr.ok) { snprintf(N.fail, sizeof N.fail, "%s", hr.text); return 0; }
    N.trained = hr.trained;
    // The GPU side: the AHardwareBuffers (A, B per slot) at the capacity, the events, the descriptors, the two pipelines
    N.bytes = (size_t)N.cw * N.ch * 4; N.bbytes = N.bytes * (N.trained ? 4 : 1);
    vka_ahb_fns f; char why[200];
    if (!vka_ahb_load(vk.vkGetDeviceProcAddr, V.dev, &f)) { snprintf(N.fail, sizeof N.fail, "the driver gives no hardware buffer import (VK_ANDROID_external_memory_android_hardware_buffer)"); return 0; }
    N.get_ev = (PFN_vkGetEventStatus)vk.vkGetDeviceProcAddr(V.dev, "vkGetEventStatus"); N.reset_ev = (PFN_vkResetEvent)vk.vkGetDeviceProcAddr(V.dev, "vkResetEvent");
    N.cmd_set_ev = (PFN_vkCmdSetEvent)vk.vkGetDeviceProcAddr(V.dev, "vkCmdSetEvent");
    if (!N.get_ev || !N.reset_ev || !N.cmd_set_ev || !vk.vkSetEvent || !vk.vkCreateEvent || !vk.vkCmdWaitEvents) { snprintf(N.fail, sizeof N.fail, "the driver gives no event calls"); return 0; }
    for (int i = 0; i < NSLOT; i++) {
        slot_t *s = &N.s[i];
        if (vka_ahb_create(&f, NULL, V.pd, V.dev, N.bytes, 0, VKA_AHB_CPU_OFTEN, &s->a, why, sizeof why) || vka_ahb_create(&f, NULL, V.pd, V.dev, N.bbytes, 0, VKA_AHB_CPU_OFTEN, &s->b, why, sizeof why)) {
            snprintf(N.fail, sizeof N.fail, "a hardware buffer for the NPU: %s", why); return 0; }
        VkEventCreateInfo ei = {VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        if (vk.vkCreateEvent(V.dev, &ei, NULL, &s->e1) || vk.vkCreateEvent(V.dev, &ei, NULL, &s->e2) || vk.vkCreateEvent(V.dev, &ei, NULL, &s->e3)) { snprintf(N.fail, sizeof N.fail, "vkCreateEvent failed"); return 0; }
    }
    VkDescriptorSetLayoutBinding lb[5] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};   // (4: the scene depth, for the reprojection; the input when there is none)
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = lb};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(npu_pc)};
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * NSLOT}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * NSLOT}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, NSLOT}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = NSLOT, .poolSizeCount = 3, .pPoolSizes = ps};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &N.dsl) || vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &N.pool) || vk.vkCreateSampler(V.dev, &si, NULL, &N.smp)) {
        snprintf(N.fail, sizeof N.fail, "the descriptors' objects were not made"); return 0; }
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &N.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vk.vkCreatePipelineLayout(V.dev, &pli, NULL, &N.pl)) { snprintf(N.fail, sizeof N.fail, "the pipeline layout was not made"); return 0; }
    VkDescriptorSetLayout ls[NSLOT]; VkDescriptorSet sets[NSLOT]; for (int i = 0; i < NSLOT; i++) ls[i] = N.dsl;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = N.pool, .descriptorSetCount = NSLOT, .pSetLayouts = ls};
    if (vk.vkAllocateDescriptorSets(V.dev, &ai, sets)) { snprintf(N.fail, sizeof N.fail, "the descriptor sets were not made"); return 0; }
    for (int i = 0; i < NSLOT; i++) N.s[i].set = sets[i];
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_ndsr_npu, .pCode = vka_ndsr_npu}; VkShaderModule m = VK_NULL_HANDLE;
    if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &m)) { snprintf(N.fail, sizeof N.fail, "the passes' shader module was not made"); return 0; }
    for (int pass = 0; pass < 2; pass++) {
        int32_t sv = pass == 1 && N.trained ? 2 : pass; VkSpecializationMapEntry se = {0, 0, 4}; VkSpecializationInfo spi = {1, &se, 4, &sv};   // (the compose pass: PASS 2 for the trained network)
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = N.pl,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main", .pSpecializationInfo = &spi}};
        if (vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, pass ? &N.compose : &N.pack)) { vk.vkDestroyShaderModule(V.dev, m, NULL); snprintf(N.fail, sizeof N.fail, "the passes' pipelines were not made"); return 0; }
    }
    vk.vkDestroyShaderModule(V.dev, m, NULL);
    int fds[2 * NSLOT]; for (int i = 0; i < NSLOT; i++) { fds[i] = N.s[i].a.fd; fds[NSLOT + i] = N.s[i].b.fd; }
    s2_bufs bm; memset(&bm, 0, sizeof bm); bm.h.type = S2_BUFS; bm.nslot = NSLOT; bm.abytes = N.bytes; bm.bbytes = N.bbytes;
    s2_reply br;
    if (!helper_ask(N.ctl, &bm, sizeof bm, fds, 2 * NSLOT, &br)) return 0;
    if (!br.ok) { snprintf(N.fail, sizeof N.fail, "%s", br.text); return 0; }
    uint32_t tl = 0, nops = 0; double gmac = 0, gt = 0;
    if (!make_graph(0, &tl, &nops, &gmac, &gt)) return 0;
    N.G[0].built = 1;
    N.exe = helper_connect(sock);
    s2_hdr am = {S2_ATTACH, S2NSR_PROTO}; s2_reply ar;
    if (N.exe < 0 || !helper_ask(N.exe, &am, sizeof am, NULL, 0, &ar) || !ar.ok) { if (N.exe < 0) snprintf(N.fail, sizeof N.fail, "the NPU helper's exec connection was refused"); return 0; }
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, worker, NULL)) { snprintf(N.fail, sizeof N.fail, "the NPU worker thread was not started"); return 0; }
    pthread_setname_np(th, "vk-npu");
    char what[480]; if (N.trained) snprintf(what, sizeof what, "trained, %u layers from %s, bicubic plus a 2x residual", tl, N.wfile);
    else snprintf(what, sizeof what, "%s", hm.net == 's' ? "sharpen + body s" : hm.net == 'm' ? "sharpen + body m" : hm.net == 'l' ? "sharpen + body l" : "sharpen");
    VLOG("S2NSR on the NPU (DM_VK_NDSR=npu or s2nsr): in its own process (S2nsrService), QNN %s API %u.%u, the network built for %ux%u (%s): %s, %u ops, %.2f GMAC, compiled on the phone in %.0f ms, %s power; "
         "%d slots of %zu + %zu bytes in hardware buffers the GPU and the NPU share (inputs up to %ux%u); ready %.0f ms after the first NDSR dispatch",
         hr.provider, hr.api_major, hr.api_minor, N.w, N.h, N.fixed ? "DM_VK_NDSR_NPU_SIZE" : "this input, a larger one built if the input grows",
         what, nops, gmac, gt, hr.power, NSLOT, N.bytes, N.bbytes, N.cw, N.ch, now_ms() - t0);
    return 1;
}

static void *build_thread(void *arg) {
    (void)arg;
    int ok = build();
    pthread_mutex_lock(&N.mu);
    N.state = ok ? 2 : -1;
    if (!ok) VRED("S2NSR on the NPU (DM_VK_NDSR=npu or s2nsr): %s: another upscaler instead", N.fail);
    pthread_mutex_unlock(&N.mu);
    return NULL;
}
// A larger network, G[arg], for an input that outgrew the current one (the game's dynamic resolution): built beside the running one, then made current. The residuals of
// the older network are laid out at its width, so the first frames after the switch have none; the worker frees the older network once no slot needs it
static void *grow_thread(void *arg) {
    int gi = (int)(intptr_t)arg; uint32_t tl = 0, nops = 0; double gmac = 0, gt = 0, t = now_ms();
    int ok = make_graph(gi, &tl, &nops, &gmac, &gt);
    pthread_mutex_lock(&N.mu);
    N.growing = 0;
    if (ok) {
        N.G[gi].built = 1; N.ng++; N.gi = gi; N.w = N.G[gi].w; N.h = N.G[gi].h; N.latest = -1;
        VLOG("S2NSR on the NPU: the network rebuilt for inputs up to %ux%u in %.0f ms (%.2f GMAC)", N.w, N.h, now_ms() - t, gmac);
    } else { N.nogrow = 1; VRED("S2NSR on the NPU: a network for inputs up to %ux%u was not built: %s; larger inputs get FSR 1 EASU", N.G[gi].w, N.G[gi].h, N.fail); }
    pthread_mutex_unlock(&N.mu);
    return NULL;
}
// The worker: an older network no pending slot was packed for is freed (the helper drops its buffers' registrations, then its context)
static void free_old_graphs(void) {
    for (int g = 0; g < NGRAPH; g++) {
        pthread_mutex_lock(&N.mu);
        int busy = g == N.gi || !N.G[g].built || N.growing;
        for (int i = 0; i < NSLOT && !busy; i++) if (N.s[i].pending && N.s[i].gi == g) busy = 1;
        pthread_mutex_unlock(&N.mu);
        if (busy) continue;
        s2_exec m; memset(&m, 0, sizeof m); m.h.type = S2_FREE; m.gi = g; s2_reply r;
        if (!helper_ask(N.exe, &m, sizeof m, NULL, 0, &r) || !r.ok) VRED_ONCE("S2NSR on the NPU: an older network was not freed: %s", N.fail);
        pthread_mutex_lock(&N.mu); N.G[g].built = 0; N.ng--; pthread_mutex_unlock(&N.mu);
    }
}

// ---------- The worker: waits for the frames' E1, has the helper run the network, sets E2 ----------
// Any pending slot, whichever E1 comes first: the host's queue scheduler may hand a later-recorded command buffer to the GPU first, and an earlier one may wait behind a
// gate that opens only once the GPU is past the later one (which waits for its own E2): taking the slots in their recording order deadlocked there
static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&N.mu);
        while (!N.npend) pthread_cond_wait(&N.cv, &N.mu);
        pthread_mutex_unlock(&N.mu);
        for (unsigned spin = 0;;) {
            int any = 0, did = 0;
            for (int i = 0; i < NSLOT; i++) {
                slot_t *s = &N.s[i];
                pthread_mutex_lock(&N.mu); int p = s->pending; double t_rec = s->t_rec; int gi = s->gi; pthread_mutex_unlock(&N.mu);
                if (!p) continue;
                any = 1;
                VkResult r = N.get_ev(V.dev, s->e1);
                int seen = r == VK_EVENT_SET;
                if (!seen && r >= 0 && !vka_hung() && now_ms() - t_rec <= 2000) continue;   // (a frame that never comes, its command buffer dropped: E2 is set anyway)
                double t1 = now_ms(), ex = 0;
                if (seen) {
                    s2_exec m; memset(&m, 0, sizeof m); m.h.type = S2_EXEC; m.gi = gi; m.slot = i; s2_reply r;
                    if (!helper_ask(N.exe, &m, sizeof m, NULL, 0, &r)) VRED_ONCE("S2NSR on the NPU: %s: the frames keep stale residuals", N.fail);
                    else if (!r.ok) VRED_ONCE("S2NSR on the NPU: the run failed (QNN error %llu %s): the frame has a stale residual", (unsigned long long)r.err, r.text);
                    ex = now_ms() - t1;
                }
                if (vk.vkSetEvent(V.dev, s->e2)) VRED_ONCE("NPU: vkSetEvent failed");
                did = 1;
                pthread_mutex_lock(&N.mu);
                s->pending = 0; N.npend--;
                if (!seen) N.late++;
                else if (N.latest < 0 || s->seq > N.latest_seq) { N.latest = i; N.latest_seq = s->seq; }   // (B holds this frame's result now)
                N.frames++; N.npu_ms += ex; N.wait_ms += t1 - t_rec; if (ex > N.npu_max) N.npu_max = ex;
                if (N.frames == 1 || N.frames == 30 || N.frames % 300 == 0) {
                    double n = (double)(N.frames - N.frames_base);   // (the averages: over the frames since the last line)
                    char age[160];
                    if (N.wait) snprintf(age, sizeof age, "the GPU waits for each frame's result (DM_VK_NDSR_NPU_WAIT)");
                    else snprintf(age, sizeof age, "the residual used %.2f frames old on average (%llu reprojected), %llu frames without one", N.aged ? (double)N.age / (double)N.aged : 0.0,
                          (unsigned long long)N.warped, (unsigned long long)N.nores);
                    VLOG("S2NSR on the NPU: %llu frames: the network %.2f ms average (%.2f max); the GPU reached it %.2f ms after the frame was recorded; %llu not reached in 2 s, %llu frames without a free slot (EASU); %s",
                         (unsigned long long)N.frames, N.npu_ms / n, N.npu_max, N.wait_ms / n, (unsigned long long)N.late, (unsigned long long)N.skipped, age);
                    N.npu_ms = N.wait_ms = N.npu_max = 0; N.frames_base = N.frames;
                }
                pthread_mutex_unlock(&N.mu);
            }
            if (did && N.ng > 1) free_old_graphs();
            if (!any) break;
            if (did) spin = 0;
            else if (++spin > 200) usleep(spin > 2000 ? 200 : 20);
        }
    }
    return NULL;
}

// ---------- The frame ----------
// The completion thread: the GPU is past a submission that recorded slot (a & 0xff) (bit 8 clear) or read its B (bit 8 set)
static void slot_done(uint64_t a) {
    pthread_mutex_lock(&N.mu);
    slot_t *s = &N.s[(a & 0xff) % NSLOT];
    if (a & 0x100) s->readers--; else s->inflight = 0;
    pthread_mutex_unlock(&N.mu);
}
int vka_npu_run(VkCommandBuffer cb, VkImageView in_view, uint32_t iw, uint32_t ih, int enc, vka_img *oi, uint32_t olv, int ow, int oh, const vka_npu_cam *cam, vka_npu_dlss *dlss, char *why, size_t whyn) {
    pthread_mutex_lock(&N.mu);
    int st = N.state, r = 0;
    if (!dlss) N.ndsr = 1;
    else if (N.ndsr) { snprintf(why, whyn, "the NPU network serves the game's NDSR slot"); goto out; }
    if (st == 0) {   // the first NDSR dispatch: the network is built for its input's size, on a thread (EASU meanwhile)
        // The network's size: this input's, rounded up to 8 (the NPU's time and power go with the texels: Zelda's 976x549 in a 1536x864 graph took 44 GMAC, in
        // 976x552 18); a smaller input (the game's dynamic resolution) runs in its top-left corner, a larger one has a larger graph built (grow_thread). The buffers
        // hold the largest graph: agl's light upscaler takes up to 3/4 of the output (Zelda: 1536x864 for 2048x1152), or this input. DM_VK_NDSR_NPU_SIZE=<w>x<h>:
        // one graph of that size (and buffers), none larger; <w>x<h>+: the first one that size, larger ones as the input grows
        char sz[32]; unsigned zw = 0, zh = 0;
        if (vka_env_str("DM_VK_NDSR_NPU_SIZE", sz, sizeof sz)) sscanf(sz, "%ux%u", &zw, &zh);
        int start = zw && zh && strchr(sz, '+');   // (<w>x<h>+: the first network that size, larger ones built as the input grows: a test of the growth)
        N.fixed = zw && zh && !start;
        N.w = zw && zh ? zw : iw; N.h = zw && zh ? zh : ih;
        if (N.w < iw && !start) N.w = iw;
        if (N.h < ih && !start) N.h = ih;
        N.w = (N.w + 7) & ~7u; N.h = (N.h + 7) & ~7u;
        N.cw = N.fixed ? N.w : (((uint32_t)ow * 3 / 4 > N.w ? (uint32_t)ow * 3 / 4 : N.w) + 7) & ~7u;
        N.ch = N.fixed ? N.h : (((uint32_t)oh * 3 / 4 > N.h ? (uint32_t)oh * 3 / 4 : N.h) + 7) & ~7u;
        N.G[0].w = N.w; N.G[0].h = N.h; N.gi = 0; N.ng = 1;
        N.state = 1;   // one build: the next dispatches wait for it (two builds at once would share the graph's tensor names)
        pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, build_thread, NULL)) { N.state = -1; snprintf(N.fail, sizeof N.fail, "the build thread was not started"); }
        else { pthread_setname_np(th, "vk-npu-build"); VLOG("S2NSR on the NPU (DM_VK_NDSR=npu or s2nsr): building the network for inputs up to %ux%u (this one %ux%u -> %dx%d; the slot's other upscaler until it is ready)", N.w, N.h, iw, ih, ow, oh); }
        snprintf(why, whyn, "the NPU network is being built"); goto out;
    }
    if (st == 1) { snprintf(why, whyn, "the NPU network is being built"); goto out; }
    if (st < 0) { snprintf(why, whyn, "%s", N.fail); goto out; }
    if (iw > N.w || ih > N.h) {   // a larger network for it (at least 1/4 larger each way it grew, up to the buffers' size), EASU until it is ready
        int gi = -1; for (int g = 0; g < NGRAPH && gi < 0; g++) if (g != N.gi && !N.G[g].built) gi = g;   // (a place the worker has freed)
        if (!N.fixed && !N.growing && !N.nogrow && gi >= 0 && iw <= N.cw && ih <= N.ch) {
            uint32_t nw = N.w, nh = N.h;
            if (iw > nw) { nw = iw > nw + nw / 4 ? iw : nw + nw / 4; }
            if (ih > nh) { nh = ih > nh + nh / 4 ? ih : nh + nh / 4; }
            nw = (nw + 7) & ~7u; nh = (nh + 7) & ~7u; if (nw > N.cw) nw = N.cw; if (nh > N.ch) nh = N.ch;
            N.G[gi].w = nw; N.G[gi].h = nh; N.growing = 1;
            pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&th, &at, grow_thread, (void *)(intptr_t)gi)) { N.growing = 0; N.nogrow = 1; }
            else { pthread_setname_np(th, "vk-npu-build"); VLOG("S2NSR on the NPU: the input %ux%u outgrew the network's %ux%u: building one for %ux%u (FSR 1 EASU until it is ready)", iw, ih, N.w, N.h, nw, nh); }
        }
        snprintf(why, whyn, "the input is %ux%u, larger than the %ux%u the NPU network was built for", iw, ih, N.w, N.h); goto out; }
    if (!vka_dlss_ready()) { snprintf(why, whyn, "the DLSS stand-in's copy is not ready"); goto out; }
    // A free slot: the worker done with it (also one it abandoned: no E1 in 2 s), the GPU past its submission and the frames that read its B, not the newest result
    slot_t *s = NULL; int si = 0;
    for (int k = 0; k < NSLOT && !s; k++) {
        int j = (int)((N.next + (unsigned)k) % NSLOT); slot_t *c = &N.s[j];
        if (!c->pending && !c->inflight && !c->readers && j != N.latest) { s = c; si = j; }
    }
    if (!s) {
        s = &N.s[N.next % NSLOT];
        N.skipped++; snprintf(why, whyn, "every NPU slot is still in flight");
        static double last; double t = now_ms();
        if (t - last > 2000) { last = t;
            // (each append stops at the buffer's end: snprintf returns the length it wanted, and an offset past the end made the next size negative, which
            // FORTIFY aborts on: Star Fox, 2026-12-06, when c was 96 bytes for 4 x 40)
            char b[256]; size_t o = 0;
            for (int i = 0; i < NSLOT && o < sizeof b; i++) o += (size_t)snprintf(b + o, sizeof b - o, " [%d: used %d, E1 %d E2 %d E3 %d]", i, N.s[i].used,
                                                               N.get_ev(V.dev, N.s[i].e1) == VK_EVENT_SET, N.get_ev(V.dev, N.s[i].e2) == VK_EVENT_SET, N.get_ev(V.dev, N.s[i].e3) == VK_EVENT_SET);
            char c[256]; size_t oc = 0;
            for (int i = 0; i < NSLOT && oc < sizeof c; i++) oc += (size_t)snprintf(c + oc, sizeof c - oc, " [%d: pending %d, in flight %d, readers %d]", i, N.s[i].pending, N.s[i].inflight, N.s[i].readers);
            VLOG("S2NSR on the NPU: no free slot (%llu frames so far):%s;%s; newest result %d", (unsigned long long)N.skipped, b, c, N.latest);
        }
        goto out; }
    if (!vka_dlss_wimg_get(cb, &N.wimg, (uint32_t)ow, (uint32_t)oh)) { snprintf(why, whyn, "the NPU path's work image was not made"); goto out; }
    N.reset_ev(V.dev, s->e1); N.reset_ev(V.dev, s->e2); N.reset_ev(V.dev, s->e3);   // (the GPU is past this slot: its E3 is set, or it never ran)
    // The residual the compose pass reads: this frame's own (DM_VK_NDSR_NPU_WAIT), or the newest finished one of this input size (none: EASU alone, strength 0)
    // The trained network's residual of another input size is sampled at its own size (the game's dynamic resolution); the untrained one's only at this size
    int ri = si; float strength = N.strength;
    if (!N.wait) {
        ri = N.latest;
        if (ri < 0 || N.s[ri].gi != N.gi || (!N.trained && (N.s[ri].iw != iw || N.s[ri].ih != ih))) { ri = -1; strength = 0; N.nores++; }
        else { N.age += N.seq + 1 - N.s[ri].seq; N.aged++; }
    }
    slot_t *rs = ri >= 0 ? &N.s[ri] : s;
    npu_pc pc = {{(int32_t)iw, (int32_t)ih}, {ow, oh}, enc, strength, (int32_t)N.w, 0, {(int32_t)iw, (int32_t)ih}, 1, 0, {0}, {0}};
    s->jit[0] = dlss ? dlss->jit[0] : 0; s->jit[1] = dlss ? dlss->jit[1] : 0;
    if (ri >= 0) { pc.rsz[0] = (int32_t)rs->iw; pc.rsz[1] = (int32_t)rs->ih; }
    pc.jit[0] = s->jit[0]; pc.jit[1] = s->jit[1]; pc.jit[2] = rs->jit[0]; pc.jit[3] = rs->jit[1]; pc.peak = dlss && dlss->peak;
    // The reprojection: the residual was made from an earlier frame (the default mode); with both frames' cameras and this frame's depth, each output pixel's point
    // is taken into that frame and the residual sampled where the point was (as the temporal path's motion, fsr/ndsr_tsr.comp). Only the camera's motion: what moves
    // by itself (Link, the NPCs) keeps the residual where it was
    VkImageView dview = in_view;
    if (N.trained && N.warp && ri >= 0 && ri != si && cam && cam->have && cam->depth && rs->cam && vka_tsr_reproj(&cam->vp, &rs->vp, cam->zero_one, pc.r)) {
        pc.warp = 1; pc.yup = cam->yup; dview = cam->depth; N.warped++;
    }
    // The DLSS slot: the game's own motion vectors, one frame's, times the residual's age in frames
    if (N.trained && N.warp && ri >= 0 && ri != si && dlss && dlss->motion) {
        float age = (float)(N.seq + 1 - rs->seq);
        pc.warp = 2; pc.r[0] = dlss->mvs[0] * age; pc.r[1] = dlss->mvs[1] * age; dview = dlss->motion; N.warped++;
    }
    VkDescriptorImageInfo ii = {N.smp, in_view, VK_IMAGE_LAYOUT_GENERAL}, oii = {VK_NULL_HANDLE, N.wimg.view, VK_IMAGE_LAYOUT_GENERAL}, di = {N.smp, dview, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo ba = {s->a.buf, 0, N.bytes}, bb = {rs->b.buf, 0, N.bbytes};
    VkWriteDescriptorSet w[5] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &ba},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bb},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &oii},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di}};
    vk.vkUpdateDescriptorSets(V.dev, 5, w, 0, NULL);
    vka_barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.pack);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.pl, 0, 1, &s->set, 0, NULL);
    vk.vkCmdPushConstants(cb, N.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, (iw + 7) / 8, (ih + 7) / 8, 1);
    // A's bytes out of the GPU's caches before E1 (the NPU reads the dma-buf: the host domain is the nearest the API names). The events the host reads (E1, E3) are set
    // at the draw-indirect stage after a barrier into it: the barrier drains the work, and the set is then the command processor's own write (Turnip: CP_MEM_WRITE after
    // a wait for idle, not an RB_DONE_TS), so the host sees it as soon as the GPU is there
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    // vkCmdSetEvent is not in the vk table, so it does not go through the replay's encoder (vka_enc.c, the vk-enc thread): the calls deferred so far made first, so
    // it lands in order (without this the sets went into the command buffer early or not at all: no E1, and the GPU hung waiting for E2)
    vka_enc_sync();
    N.cmd_set_ev(cb, s->e1, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
    // DM_VK_NDSR_NPU_WAIT: this frame's result: E2 is set by the worker (HOST stage), and B's bytes made visible to the compose pass. Otherwise an earlier result, its
    // bytes written by the NPU before this frame was recorded (so before its submission)
    if (N.wait) {
        VkMemoryBarrier mw = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_MEMORY_READ_BIT};
        vk.vkCmdWaitEvents(cb, 1, &s->e2, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 1, &mw, 0, NULL, 0, NULL);
    }
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.compose);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.pl, 0, 1, &s->set, 0, NULL);
    vk.vkCmdPushConstants(cb, N.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, ((uint32_t)ow + 7) / 8, ((uint32_t)oh + 7) / 8, 1);
    vka_barrier(cb);
    if (dlss) dlss->out = N.wimg.view;
    else {
        vka_tex_own(oi, cb);
        if (!vka_dlss_scale(cb, N.wimg.view, 0, 0, ow, oh, (uint32_t)ow, (uint32_t)oh, oi, olv, 0, 0, ow, oh, 0)) VRED_ONCE("S2NSR on the NPU: the copy into the network's output did not run");
        vka_img_written(oi);
    }
    VkMemoryBarrier me = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &me, 0, NULL, 0, NULL);
    vka_enc_sync();
    N.cmd_set_ev(cb, s->e3, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);   // (as E1; only the no-free-slot line reads it)
    s->used = 1; s->pending = 1; N.npend++; s->inflight = 1; s->t_rec = now_ms(); s->seq = ++N.seq; s->iw = iw; s->ih = ih; s->gi = N.gi;
    s->cam = cam && cam->have; if (s->cam) s->vp = cam->vp;
    vka_rp_post_done(slot_done, (uint64_t)si);   // (the submission's own completion: vka_fence_last() + 1 here is not always its fence)
    if (!N.wait && ri >= 0) { N.s[ri].readers++; vka_rp_post_done(slot_done, 0x100 | (uint64_t)ri); }
    N.next = (unsigned)si + 1;
    pthread_cond_signal(&N.cv);
    r = 1;
out:
    pthread_mutex_unlock(&N.mu);
    return r;
}
