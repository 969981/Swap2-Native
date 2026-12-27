// A compute workgroup over the device's invocation limit run in parts (dm/gfx/vk_android/vka_cssplit.h), on a Vulkan device: workgroups of 1,024 invocations of several
// shapes, cut to the device's limit and to 512, 256 and 128, dispatched directly and indirectly. Each invocation writes its place in the group at its LocalInvocationIndex
// and counts itself there, so every place must hold the right coordinates and a count of 1: none missing, none run twice, the index and the coordinates of one invocation.
// With an argument "whole" the uncut workgroup runs too on a device under it, without and then with a barrier (invalid usage: what the driver does is printed, not judged;
// it may hang the GPU). VK_DRIVER=<file> runs on that driver library (PanVK, Turnip) instead of the system's. Not part of `make run` (it needs a Vulkan driver). On a phone, as the shell
// user:
//   <ndk>/toolchains/llvm/prebuilt/<host>/bin/aarch64-linux-android33-clang -O1 -g -Wall -o t_android_cssplit_vk t_android_cssplit_vk.c
//   adb push t_android_cssplit_vk /data/local/tmp/ && adb shell /data/local/tmp/t_android_cssplit_vk
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#include "../../gfx/vk_android/vka_cssplit.h"

#define CK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "%s: %d\n", #x, r_); return -1; } } while (0)
enum { GX = 3, GY = 2, INV = 1024, WORDS = 2 * INV * GX * GY, BYTES = WORDS * 4 + 16 };   // the last 16 bytes: the indirect dispatch's group counts
/* #version 450
   layout(local_size_x = 32, local_size_y = 32, local_size_z = 1) in;
   layout(set = 0, binding = 0) buffer B { uint d[]; };
   void main() {
       uint at = 2u * (1024u * (gl_WorkGroupID.x + 3u * gl_WorkGroupID.y) + gl_LocalInvocationIndex);
       d[at] = gl_LocalInvocationID.x | gl_LocalInvocationID.y << 10 | gl_LocalInvocationID.z << 20;
       atomicAdd(d[at + 1u], 1u);
   }   (without glslang's unused WorkgroupSize constant, as the library's modules) */
static const uint32_t SPV[] = {
    0x7230203, 0x10300, 0x70000, 0x39, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47, 0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1,
    0x8000f, 0x5, 0x4, 0x6e69616d, 0x0, 0xd, 0x19, 0x24, 0x60010, 0x4, 0x11, 0x20, 0x20, 0x1, 0x40047, 0xd,
    0xb, 0x1a, 0x40047, 0x19, 0xb, 0x1d, 0x40047, 0x1d, 0x6, 0x4, 0x30047, 0x1e, 0x2, 0x50048, 0x1e, 0x0,
    0x23, 0x0, 0x40047, 0x20, 0x21, 0x0, 0x40047, 0x20, 0x22, 0x0, 0x40047, 0x24, 0xb, 0x1b, 0x20013, 0x2,
    0x30021, 0x3, 0x2, 0x40015, 0x6, 0x20, 0x0, 0x4002b, 0x6, 0x9, 0x2, 0x4002b, 0x6, 0xa, 0x400, 0x40017,
    0xb, 0x6, 0x3, 0x40020, 0xc, 0x1, 0xb, 0x4003b, 0xc, 0xd, 0x1, 0x4002b, 0x6, 0xe, 0x0, 0x40020,
    0xf, 0x1, 0x6, 0x4002b, 0x6, 0x12, 0x3, 0x4002b, 0x6, 0x13, 0x1, 0x4003b, 0xf, 0x19, 0x1, 0x3001d,
    0x1d, 0x6, 0x3001e, 0x1e, 0x1d, 0x40020, 0x1f, 0xc, 0x1e, 0x4003b, 0x1f, 0x20, 0xc, 0x40015, 0x21, 0x20,
    0x1, 0x4002b, 0x21, 0x22, 0x0, 0x4003b, 0xc, 0x24, 0x1, 0x4002b, 0x21, 0x29, 0xa, 0x4002b, 0x21, 0x2e,
    0x14, 0x40020, 0x31, 0xc, 0x6, 0x4002b, 0x6, 0x37, 0x20, 0x6002c, 0xb, 0x38, 0x37, 0x37, 0x13, 0x50036,
    0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x50041, 0xf, 0x10, 0xd, 0xe, 0x4003d, 0x6, 0x11, 0x10, 0x50041,
    0xf, 0x14, 0xd, 0x13, 0x4003d, 0x6, 0x15, 0x14, 0x50084, 0x6, 0x16, 0x12, 0x15, 0x50080, 0x6, 0x17,
    0x11, 0x16, 0x50084, 0x6, 0x18, 0xa, 0x17, 0x4003d, 0x6, 0x1a, 0x19, 0x50080, 0x6, 0x1b, 0x18, 0x1a,
    0x50084, 0x6, 0x1c, 0x9, 0x1b, 0x50041, 0xf, 0x25, 0x24, 0xe, 0x4003d, 0x6, 0x26, 0x25, 0x50041, 0xf,
    0x27, 0x24, 0x13, 0x4003d, 0x6, 0x28, 0x27, 0x500c4, 0x6, 0x2a, 0x28, 0x29, 0x500c5, 0x6, 0x2b, 0x26,
    0x2a, 0x50041, 0xf, 0x2c, 0x24, 0x9, 0x4003d, 0x6, 0x2d, 0x2c, 0x500c4, 0x6, 0x2f, 0x2d, 0x2e, 0x500c5,
    0x6, 0x30, 0x2b, 0x2f, 0x60041, 0x31, 0x32, 0x20, 0x22, 0x1c, 0x3003e, 0x32, 0x30, 0x50080, 0x6, 0x34,
    0x1c, 0x13, 0x60041, 0x31, 0x35, 0x20, 0x22, 0x34, 0x700ea, 0x6, 0x36, 0x35, 0x13, 0xe, 0x13, 0x100fd,
    0x10038,
};
/* the same with workgroup memory and a barrier: shared uint s[1024]; s[i] = 7u * i + gl_WorkGroupID.x; barrier(); d[at] = s[(i + 512u) & 1023u]; */
static const uint32_t SPV_BAR[] = {
    0x7230203, 0x10300, 0x70000, 0x42, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47, 0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1,
    0x7000f, 0x5, 0x4, 0x6e69616d, 0x0, 0xa, 0x11, 0x60010, 0x4, 0x11, 0x20, 0x20, 0x1, 0x40047, 0xa, 0xb,
    0x1d, 0x40047, 0x11, 0xb, 0x1a, 0x40047, 0x2c, 0x6, 0x4, 0x30047, 0x2d, 0x2, 0x50048, 0x2d, 0x0, 0x23,
    0x0, 0x40047, 0x2f, 0x21, 0x0, 0x40047, 0x2f, 0x22, 0x0, 0x20013, 0x2, 0x30021, 0x3, 0x2, 0x40015, 0x6,
    0x20, 0x0, 0x40020, 0x9, 0x1, 0x6, 0x4003b, 0x9, 0xa, 0x1, 0x4002b, 0x6, 0xd, 0x2, 0x4002b, 0x6,
    0xe, 0x400, 0x40017, 0xf, 0x6, 0x3, 0x40020, 0x10, 0x1, 0xf, 0x4003b, 0x10, 0x11, 0x1, 0x4002b, 0x6,
    0x12, 0x0, 0x4002b, 0x6, 0x15, 0x3, 0x4002b, 0x6, 0x16, 0x1, 0x4001c, 0x1f, 0x6, 0xe, 0x40020, 0x20,
    0x4, 0x1f, 0x4003b, 0x20, 0x21, 0x4, 0x4002b, 0x6, 0x23, 0x7, 0x40020, 0x29, 0x4, 0x6, 0x4002b, 0x6,
    0x2b, 0x108, 0x3001d, 0x2c, 0x6, 0x3001e, 0x2d, 0x2c, 0x40020, 0x2e, 0xc, 0x2d, 0x4003b, 0x2e, 0x2f, 0xc,
    0x40015, 0x30, 0x20, 0x1, 0x4002b, 0x30, 0x31, 0x0, 0x4002b, 0x6, 0x34, 0x200, 0x4002b, 0x6, 0x36, 0x3ff,
    0x40020, 0x3a, 0xc, 0x6, 0x4002b, 0x6, 0x40, 0x20, 0x6002c, 0xf, 0x41, 0x40, 0x40, 0x16, 0x50036, 0x2,
    0x4, 0x0, 0x3, 0x200f8, 0x5, 0x4003d, 0x6, 0xb, 0xa, 0x50041, 0x9, 0x13, 0x11, 0x12, 0x4003d, 0x6,
    0x14, 0x13, 0x50041, 0x9, 0x17, 0x11, 0x16, 0x4003d, 0x6, 0x18, 0x17, 0x50084, 0x6, 0x19, 0x15, 0x18,
    0x50080, 0x6, 0x1a, 0x14, 0x19, 0x50084, 0x6, 0x1b, 0xe, 0x1a, 0x50080, 0x6, 0x1d, 0x1b, 0xb, 0x50084,
    0x6, 0x1e, 0xd, 0x1d, 0x50084, 0x6, 0x25, 0x23, 0xb, 0x50080, 0x6, 0x28, 0x25, 0x14, 0x50041, 0x29,
    0x2a, 0x21, 0xb, 0x3003e, 0x2a, 0x28, 0x400e0, 0xd, 0xd, 0x2b, 0x50080, 0x6, 0x35, 0xb, 0x34, 0x500c7,
    0x6, 0x37, 0x35, 0x36, 0x50041, 0x29, 0x38, 0x21, 0x37, 0x4003d, 0x6, 0x39, 0x38, 0x60041, 0x3a, 0x3b,
    0x2f, 0x31, 0x1e, 0x3003e, 0x3b, 0x39, 0x50080, 0x6, 0x3d, 0x1e, 0x16, 0x60041, 0x3a, 0x3e, 0x2f, 0x31,
    0x3d, 0x700ea, 0x6, 0x3f, 0x3e, 0x16, 0x12, 0x16, 0x100fd, 0x10038,
};
#define FNS(X) X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory) X(vkBeginCommandBuffer) X(vkBindBufferMemory) \
    X(vkCmdBindDescriptorSets) X(vkCmdBindPipeline) X(vkCmdDispatch) X(vkCmdDispatchIndirect) X(vkCmdPipelineBarrier) X(vkCreateBuffer) \
    X(vkCreateCommandPool) X(vkCreateComputePipelines) X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreateDevice) X(vkCreateInstance) \
    X(vkCreatePipelineLayout) X(vkCreateShaderModule) X(vkDestroyPipeline) X(vkDestroyShaderModule) X(vkEndCommandBuffer) \
    X(vkEnumeratePhysicalDevices) X(vkFreeCommandBuffers) X(vkGetBufferMemoryRequirements) X(vkGetDeviceQueue) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkMapMemory) X(vkQueueSubmit) X(vkQueueWaitIdle) \
    X(vkUpdateDescriptorSets)
#define X(f) static PFN_##f f;
FNS(X)
#undef X
// Android's hardware/hardware.h and hwvulkan.h (not in the NDK), as far as a driver library is opened with them
typedef struct hw_dev { uint32_t tag, version; void *module; uint64_t reserved[12]; int (*close)(struct hw_dev *); void *enum_ext, *create_instance; PFN_vkGetInstanceProcAddr gipa; } hw_dev;
typedef struct hw_mod { uint32_t tag; uint16_t api, hal; const char *id, *name, *author; struct { int (*open)(const struct hw_mod *, const char *, hw_dev **); } *methods; } hw_mod;
static PFN_vkGetInstanceProcAddr driver(void) {   // the driver VK_DRIVER names, else the system's loader
    const char *f = getenv("VK_DRIVER"); void *h = dlopen(f ? f : "libvulkan.so", RTLD_NOW); if (!h) { fprintf(stderr, "%s\n", dlerror()); return NULL; }
    PFN_vkGetInstanceProcAddr g = (PFN_vkGetInstanceProcAddr)dlsym(h, f ? "vk_icdGetInstanceProcAddr" : "vkGetInstanceProcAddr"); if (g) return g;
    hw_mod *m = dlsym(h, "HMI"); hw_dev *d = NULL;
    if (!m || m->methods->open(m, "vk0", &d) || !d) { fprintf(stderr, "%s: no Vulkan driver\n", f); return NULL; }
    return d->gipa;
}
static VkDevice dev; static VkPhysicalDevice pd; static VkQueue q; static uint32_t qf; static VkPhysicalDeviceProperties pr;
static VkBuffer buf; static VkDeviceMemory mem; static uint32_t *map;
static VkDescriptorSetLayout sl; static VkPipelineLayout pl; static VkDescriptorSet ds; static VkCommandPool cp;

static int init(void) {
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    PFN_vkGetInstanceProcAddr g = driver(); if (!g) return -1;
    vkCreateInstance = (PFN_vkCreateInstance)g(NULL, "vkCreateInstance");
    VkInstance inst; CK(vkCreateInstance(&ic, NULL, &inst));
#define X(f) if (!f && !(f = (PFN_##f)g(inst, #f))) { fprintf(stderr, "no " #f "\n"); return -1; }
    FNS(X)
#undef X
    uint32_t n = 1; VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd); if (r < 0 || !n) { fprintf(stderr, "no Vulkan device\n"); return -1; }
    vkGetPhysicalDeviceProperties(pd, &pr);
    printf("t_android_cssplit_vk: %s, driver %#x, at most %u invocations a workgroup, sizes %u x %u x %u\n", pr.deviceName, pr.driverVersion, pr.limits.maxComputeWorkGroupInvocations,
           pr.limits.maxComputeWorkGroupSize[0], pr.limits.maxComputeWorkGroupSize[1], pr.limits.maxComputeWorkGroupSize[2]);
    uint32_t nq = 8; VkQueueFamilyProperties qp[8]; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (qf = 0; qf < nq && !(qp[qf].queueFlags & VK_QUEUE_COMPUTE_BIT); qf++) {}
    float pri = 1; VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &pri};
    VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc};
    CK(vkCreateDevice(pd, &dc, NULL, &dev)); vkGetDeviceQueue(dev, qf, 0, &q);
    VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = BYTES, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
    CK(vkCreateBuffer(dev, &bc, NULL, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t t = 0, want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (t < mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & want) == want)) t++;
    VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    CK(vkAllocateMemory(dev, &ma, NULL, &mem)); CK(vkBindBufferMemory(dev, buf, mem, 0)); CK(vkMapMemory(dev, mem, 0, BYTES, 0, (void **)&map));
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b}; CK(vkCreateDescriptorSetLayout(dev, &lc, NULL, &sl));
    VkPipelineLayoutCreateInfo pc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &sl}; CK(vkCreatePipelineLayout(dev, &pc, NULL, &pl));
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo dpc = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    VkDescriptorPool dp; CK(vkCreateDescriptorPool(dev, &dpc, NULL, &dp));
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &sl}; CK(vkAllocateDescriptorSets(dev, &da, &ds));
    VkDescriptorBufferInfo bi = {buf, 0, WORDS * 4};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
    vkUpdateDescriptorSets(dev, 1, &wr, 0, NULL);
    VkCommandPoolCreateInfo cpc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf}; CK(vkCreateCommandPool(dev, &cpc, NULL, &cp));
    return 0;
}
// The words' dispatch of GX x GY groups in parts (one pipeline each, as vka_pso.c cs_obtain and vka_draw.c vka_dispatch); bar: SPV_BAR. The places wrong, -1 = a Vulkan
// call failed
static int run(const uint32_t *w, size_t nw, const uint32_t l[3], uint32_t parts, uint32_t step, int ind, int bar) {
    memset(map, 0, BYTES); map[WORDS] = GX; map[WORDS + 1] = GY; map[WORDS + 2] = 1;
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = w};
    VkShaderModule mod; CK(vkCreateShaderModule(dev, &mc, NULL, &mod));
    VkPipeline p[VKCS_PARTS_MAX];
    for (uint32_t i = 0; i < parts; i++) {
        uint32_t from = i * step; VkSpecializationMapEntry me = {VKCS_SPEC_FIRST, 0, 4}; VkSpecializationInfo si = {1, &me, 4, &from};
        VkComputePipelineCreateInfo cc = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main", .pSpecializationInfo = parts > 1 ? &si : NULL}};
        CK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cc, NULL, &p[i]));
    }
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb; CK(vkAllocateCommandBuffers(dev, &ca, &cb));
    VkCommandBufferBeginInfo bb = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CK(vkBeginCommandBuffer(cb, &bb));
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    for (uint32_t i = 0; i < parts; i++) {
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p[i]);
        if (ind) vkCmdDispatchIndirect(cb, buf, WORDS * 4); else vkCmdDispatch(cb, GX, GY, 1);
    }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    CK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); CK(vkQueueWaitIdle(q));
    vkFreeCommandBuffers(dev, cp, 1, &cb); for (uint32_t i = 0; i < parts; i++) vkDestroyPipeline(dev, p[i], NULL);
    vkDestroyShaderModule(dev, mod, NULL);
    int bad = 0, shown = 0;
    for (uint32_t i = 0; i < INV * GX * GY; i++) {
        uint32_t k = i % INV, want = bar ? 7 * ((k + 512) % INV) + i / INV % GX : k % l[0] | k / l[0] % l[1] << 10 | k / (l[0] * l[1]) << 20;
        if (map[2 * i] == want && map[2 * i + 1] == 1) continue;
        if (!bad++ && !shown++) printf("    group %u place %u: %#x run %u times, %#x once expected\n", i / INV, k, map[2 * i], map[2 * i + 1], want);
    }
    return bad;
}
int main(int argc, char **argv) {
    if (init()) return 2;
    static const uint32_t shapes[4][3] = {{32, 32, 1}, {1024, 1, 1}, {16, 16, 4}, {64, 16, 1}};
    const uint32_t *lim = pr.limits.maxComputeWorkGroupSize; uint32_t limits[4] = {pr.limits.maxComputeWorkGroupInvocations, 512, 256, 128};
    uint32_t w[sizeof SPV / 4]; size_t nw = sizeof SPV / 4, at = 0; memcpy(w, SPV, sizeof SPV);
    for (size_t i = 5; i < nw; i += w[i] >> 16) if ((w[i] & 0xffff) == 16 && w[i + 2] == 17) at = i + 3;
    int fails = 0, runs = 0;
    for (int s = 0; s < 4; s++) {
        const uint32_t *l = shapes[s]; memcpy(w + at, l, 12);
        for (int k = 0; k < 4; k++) {
            if (k && limits[k] >= limits[0]) continue;   // (the device's own limit is the first)
            int axis; uint32_t n = vkcs_parts(l, limits[k], lim, &axis); size_t on = 0; const char *why = "no cut fits"; uint32_t *o = NULL;
            if (n > 1) o = vkcs_split(w, nw, n, axis, &on, &why);
            // (nothing to cut in the last dimension when the others alone are over: 16x16x4 at 128)
            if (n != 1 && !o) { int bad = n || l[0] * l[1] * l[2] / l[axis] <= limits[k]; printf("  %ux%ux%u at %u: not cut (%s): %s\n", l[0], l[1], l[2], limits[k], why, bad ? "FAIL" : "ok"); fails += bad; continue; }
            for (int ind = 0; ind < 2; ind++) {
                int bad = run(o ? o : w, o ? on : nw, l, n, o ? l[axis] / n : 0, ind, 0); runs++; fails += bad != 0;
                printf("  %ux%ux%u at %u: %u part%s%s: %s (%d wrong)\n", l[0], l[1], l[2], limits[k], n, n == 1 ? "" : "s", ind ? ", indirect" : "", bad ? "FAIL" : "ok", bad);
                if (bad < 0) return 1;
            }
            free(o);
        }
    }
    if (limits[0] >= INV) { int bad = run(SPV_BAR, sizeof SPV_BAR / 4, shapes[0], 1, 0, 0, 1); runs++; fails += bad != 0; printf("  32x32x1 with a barrier: %s (%d wrong)\n", bad ? "FAIL" : "ok", bad); }
    if (argc > 1 && !strcmp(argv[1], "whole") && limits[0] < INV) {
        int bad = 0;
        for (int s = 0; s < 4 && bad >= 0; s++) {
            memcpy(w + at, shapes[s], 12); printf("  %ux%ux%u uncut, over the limit (invalid usage):\n", shapes[s][0], shapes[s][1], shapes[s][2]); fflush(stdout);
            bad = run(w, nw, shapes[s], 1, 0, 0, 0); printf("    %d places wrong\n", bad);
        }
        if (bad >= 0) { printf("  32x32x1 uncut with a barrier (invalid usage):\n"); fflush(stdout); printf("    %d places wrong\n", run(SPV_BAR, sizeof SPV_BAR / 4, shapes[0], 1, 0, 0, 1)); }
    }
    printf("t_android_cssplit_vk: %d runs, %d failed\n", runs, fails);
    return fails != 0;
}
